#include "cordon.h"

#include "core/brush_cuts.h"
#include "core/entity_editing.h"
#include "core/map_path_camera.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace pble
{
    namespace
    {
        struct CordonError_t : std::runtime_error
        {
            using std::runtime_error::runtime_error;
        };

        using Axis = double Vec3::*;
        constexpr std::array<Axis, 3> AXES{ &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ };

        bool Inside( Vec3 vecPoint, Bounds_t Bounds )
        {
            return std::ranges::all_of( AXES, [&]( Axis pAxis )
                                        {
                                            return Bounds.vecMins.*pAxis <= vecPoint.*pAxis && vecPoint.*pAxis <= Bounds.vecMaxs.*pAxis;
                                        } );
        }

        bool Outside( Bounds_t First, Bounds_t Second )
        {
            return std::ranges::any_of( AXES, [&]( Axis pAxis )
                                        {
                                            return First.vecMaxs.*pAxis <= Second.vecMins.*pAxis || First.vecMins.*pAxis >= Second.vecMaxs.*pAxis;
                                        } );
        }

        bool CompilerCoordinate( Vec3 vecPoint )
        {
            constexpr auto MAX_COORDINATE = double( std::numeric_limits<float>::max() );

            return std::ranges::all_of( AXES, [&]( Axis pAxis )
                                        {
                                            return std::abs( vecPoint.*pAxis ) <= MAX_COORDINATE;
                                        } );
        }

        bool Representable( Bounds_t Bounds )
        {
            return CompilerCoordinate( Bounds.vecMins ) && CompilerCoordinate( Bounds.vecMaxs ) && std::ranges::all_of( AXES, [&]( Axis pAxis )
                                                                                                                        {
                                                                                                                            const auto dblMin = Bounds.vecMins.*pAxis;
                                                                                                                            const auto dblMax = Bounds.vecMaxs.*pAxis;

                                                                                                                            return static_cast<float>( dblMin ) < static_cast<float>( dblMax );
                                                                                                                        } );
        }

        bool SegmentIntersects( Vec3 vecFrom, Vec3 vecTo, Bounds_t Bounds )
        {
            double dblEntry = 0;
            double dblExit = 1;

            for ( const auto pAxis : AXES )
            {
                const double dblStart = vecFrom.*pAxis;
                const double dblEnd = vecTo.*pAxis;
                const double dblMin = Bounds.vecMins.*pAxis;
                const double dblMax = Bounds.vecMaxs.*pAxis;

                if ( ( dblStart < dblMin && dblEnd < dblMin ) || ( dblStart > dblMax && dblEnd > dblMax ) )
                    return false;

                if ( dblStart == dblEnd )
                    continue;

                const auto dblFirst = ( dblMin - dblStart ) / ( dblEnd - dblStart );
                const auto dblSecond = ( dblMax - dblStart ) / ( dblEnd - dblStart );
                dblEntry = std::max( dblEntry, std::min( dblFirst, dblSecond ) );
                dblExit = std::min( dblExit, std::max( dblFirst, dblSecond ) );

                if ( dblEntry > dblExit )
                    return false;
            }

            return true;
        }

        bool SolidMaterial( std::string_view strMaterial )
        {
            if ( strMaterial.empty() || strMaterial.size() > 15 || strMaterial.starts_with( '!' ) || strMaterial.starts_with( '*' ) )
                return false;

            std::string strUpper;

            for ( const auto iCharacter : strMaterial )
            {
                if ( iCharacter < '!' || iCharacter > '~' || std::string_view{ "\"/\\{}()[]" }.find( iCharacter ) != std::string_view::npos )
                    return false;

                strUpper.push_back( iCharacter >= 'a' && iCharacter <= 'z' ? char( iCharacter - 'a' + 'A' ) : iCharacter );
            }

            constexpr std::array<std::string_view, 7> NON_SEALING{
                "CLIP", "ORIGIN", "HINT", "SKIP", "BEVEL", "BEVELBRUSH", "TRIGGER" };

            return std::ranges::find( NON_SEALING, strUpper ) == NON_SEALING.end();
        }

        template <typename Value, typename Predicate>
        void retain( std::vector<Value> &Values, Predicate fnKeep )
        {
            auto Output = Values.begin();

            for ( auto Current = Values.begin(); Current != Values.end(); ++Current )
            {
                if ( fnKeep( *Current ) )
                {
                    if ( Output != Current )
                        *Output = std::move( *Current );

                    ++Output;
                }
            }

            Values.erase( Output, Values.end() );
        }

        class CCordon
        {
        public:
            CCordon( Bounds_t Interior, double dblThickness, std::string_view strMaterial )
                : m_Interior( Interior ), m_Outer{ Interior.vecMins - Vec3{ dblThickness, dblThickness, dblThickness },
                                                   Interior.vecMaxs + Vec3{ dblThickness, dblThickness, dblThickness } }
            {
                if ( !std::isfinite( dblThickness ) || dblThickness <= 0 || !Representable( m_Interior ) || !Representable( m_Outer ) )
                    throw CordonError_t( "The cordon requires finite ordered bounds and a positive wall thickness." );

                for ( const auto pAxis : AXES )
                {
                    if ( !( static_cast<float>( m_Outer.vecMins.*pAxis ) < static_cast<float>( m_Interior.vecMins.*pAxis ) && static_cast<float>( m_Interior.vecMaxs.*pAxis ) < static_cast<float>( m_Outer.vecMaxs.*pAxis ) ) )
                    {
                        throw CordonError_t( "The cordon wall thickness collapses at compiler coordinate precision." );
                    }
                }

                if ( !SolidMaterial( strMaterial ) )
                    throw CordonError_t( "Choose a solid material for the cordon walls." );

                m_strMaterial = strMaterial;
            }

            void Apply( MapFile_t &Detached )
            {
                if ( Detached.RMF )
                {
                    auto &Paths = Detached.RMF->Paths;

                    if ( Paths.size() > MAX_MAP_OBJECTS )
                        throw CordonError_t( "The cordon exceeds the map path limit." );

                    std::erase_if( Paths, [this]( const MapPath_t &Path )
                                   {
                                       return OutsidePath( Path );
                                   } );
                }

                ClipObjects( Detached.Objects, 0 );
                auto Span = m_Outer;

                for ( const auto pAxis : AXES )
                {
                    auto Lower = Span;
                    Lower.vecMaxs.*pAxis = m_Interior.vecMins.*pAxis;
                    AddWall( Detached.Objects, Lower );

                    auto Upper = Span;
                    Upper.vecMins.*pAxis = m_Interior.vecMaxs.*pAxis;
                    AddWall( Detached.Objects, Upper );

                    Span.vecMins.*pAxis = m_Interior.vecMins.*pAxis;
                    Span.vecMaxs.*pAxis = m_Interior.vecMaxs.*pAxis;
                }
            }

        private:
            bool OutsidePath( const MapPath_t &Path )
            {
                if ( Path.Nodes.size() > MAX_MAP_OBJECTS - m_iPathNodes )
                    throw CordonError_t( "The cordon exceeds the map path node limit." );

                m_iPathNodes += Path.Nodes.size();

                if ( Path.Nodes.empty() )
                    return true;

                const auto Topology = static_cast<MapPathTopology>( Path.iType );

                if ( Topology < MapPathTopology::OneWay || Topology > MapPathTopology::PingPong )
                    throw CordonError_t( "The cordon encountered an unknown path direction for \"" + Path.strName + "\"." );

                bool bOutside = false;

                for ( const auto &Node : Path.Nodes )
                {
                    if ( !CompilerCoordinate( Node.vecPosition ) )
                        throw CordonError_t( "The cordon encountered an invalid node position in path \"" + Path.strName + "\"." );

                    if ( !Inside( Node.vecPosition, m_Interior ) )
                        bOutside = true;
                }

                return bOutside;
            }

            void CountInput()
            {
                if ( ++m_iInputObjects > MAX_MAP_OBJECTS )
                    throw CordonError_t( "The cordon exceeds the map object limit." );
            }

            void CountOutput()
            {
                if ( ++m_iOutputObjects > MAX_MAP_OBJECTS )
                    throw CordonError_t( "The cordon and its walls exceed the map object limit." );
            }

            void ClipObjects( std::vector<MapObject_t> &Objects, std::size_t iDepth )
            {
                retain( Objects, [&]( MapObject_t &Object )
                        {
                            CountInput();
                            bool bKeep;

                            if ( auto *pSolid = std::get_if<MapSolid_t>( &Object.Data ) )
                            {
                                bKeep = ClipSolid( *pSolid );
                            }
                            else if ( auto *pEntity = std::get_if<MapEntity_t>( &Object.Data ) )
                            {
                                bKeep = ClipEntity( *pEntity );
                            }
                            else
                            {
                                auto &Group = std::get<MapGroup_t>( Object.Data );

                                if ( iDepth == MAX_MAP_GROUP_DEPTH )
                                    throw CordonError_t( "The cordon exceeds the editor group depth limit." );

                                ClipObjects( Group.Objects, iDepth + 1 );
                                bKeep = !Group.Objects.empty();
                            }

                            if ( bKeep )
                                CountOutput();

                            return bKeep;
                        } );
            }

            bool ClipEntity( MapEntity_t &Entity )
            {
                if ( Entity.IsPoint() )
                {
                    const auto Origin = EntityOrigin( Entity );

                    if ( !Origin )
                        throw CordonError_t( "The cordon encountered an invalid origin on a " + Entity.strClassName + " entity." );

                    return Inside( *Origin, m_Interior );
                }

                retain( Entity.Solids, [this]( MapSolid_t &Solid )
                        {
                            CountInput();

                            if ( !ClipSolid( Solid ) )
                                return false;

                            CountOutput();

                            return true;
                        } );

                return !Entity.IsPoint();
            }

            bool ClipSolid( MapSolid_t &Solid )
            {
                auto *pBrush = std::get_if<CBrush>( &Solid.Geometry );

                if ( !pBrush || pBrush->Faces().size() < 4 || pBrush->Vertices().size() < 4 || !std::isfinite( pBrush->Volume() ) || pBrush->Volume() <= 0 )
                    throw CordonError_t( "Cordon export requires a detached snapshot with valid brush geometry." );

                if ( !Solid.FaceFields.empty() && Solid.FaceFields.size() != pBrush->Faces().size() )
                    throw CordonError_t( "A brush has stored face data that no longer matches its geometry." );

                if ( Outside( pBrush->Bounds(), m_Interior ) )
                    return false;

                for ( const auto pAxis : AXES )
                {
                    if ( pBrush->Bounds().vecMins.*pAxis < m_Interior.vecMins.*pAxis )
                    {
                        Vec3 vecNormal;
                        vecNormal.*pAxis = -1;

                        if ( !ClipPlane( Solid, *pBrush, { vecNormal, -( m_Interior.vecMins.*pAxis ) } ) )
                            return false;
                    }

                    if ( pBrush->Bounds().vecMaxs.*pAxis > m_Interior.vecMaxs.*pAxis )
                    {
                        Vec3 vecNormal;
                        vecNormal.*pAxis = 1;

                        if ( !ClipPlane( Solid, *pBrush, { vecNormal, m_Interior.vecMaxs.*pAxis } ) )
                            return false;
                    }
                }

                if ( !Representable( pBrush->Bounds() ) || !Inside( pBrush->Bounds().vecMins, m_Interior ) || !Inside( pBrush->Bounds().vecMaxs, m_Interior ) )
                    throw CordonError_t( "A retained cordon brush cannot be represented inside the region at compiler precision." );

                return true;
            }

            bool ClipPlane( MapSolid_t &Solid, CBrush &Brush, Plane_t Plane )
            {
                const auto iFaces = std::min( Brush.Faces().size() + 1, CBrush::MAX_FACES );
                const auto iWork = 2 * iFaces * iFaces * iFaces;

                if ( iWork > MAX_MAP_PLANE_WORK - m_iPlaneWork )
                    throw CordonError_t( "The cordon exceeds the brush reconstruction limit." );

                m_iPlaneWork += iWork;

                auto Split = SplitBrush( Brush, Plane );

                if ( !Split )
                    throw CordonError_t( "A brush crossing the cordon could not be clipped into valid geometry." );

                if ( !Split->Behind )
                    return false;

                auto &Fragment = *Split->Behind;

                if ( !Solid.FaceFields.empty() )
                {
                    std::vector<MapFaceFields_t> Fields;
                    Fields.reserve( Fragment.SourceFaces.size() );

                    for ( const auto SourceValue : Fragment.SourceFaces )
                    {
                        Fields.push_back( SourceValue ? Solid.FaceFields.at( *SourceValue ) : MapFaceFields_t{} );
                    }

                    Solid.FaceFields = std::move( Fields );
                }

                Brush = std::move( Fragment.Brush );

                return true;
            }

            void AddWall( std::vector<MapObject_t> &Objects, Bounds_t Wall )
            {
                CountOutput();
                auto Brush = CBrush::FromBox( Wall.vecMins, Wall.vecMaxs );

                if ( !Brush )
                    throw CordonError_t( "The cordon bounds cannot form sealing walls." );

                Brush = Brush->WithTextureName( m_strMaterial );

                if ( !Brush )
                    throw CordonError_t( "The cordon material cannot be applied to the sealing walls." );

                Objects.push_back( { MapSolid_t{ std::move( *Brush ), {}, {} } } );
            }

            Bounds_t m_Interior;
            Bounds_t m_Outer;
            std::string m_strMaterial;
            std::size_t m_iInputObjects{};
            std::size_t m_iOutputObjects{};
            std::size_t m_iPathNodes{};
            std::size_t m_iPlaneWork{};
        };
    }

    bool TouchesCordon( Bounds_t Bounds, Bounds_t Region )
    {
        return std::ranges::all_of( AXES, [&]( Axis pAxis )
                                    {
                                        return Bounds.vecMaxs.*pAxis >= Region.vecMins.*pAxis && Bounds.vecMins.*pAxis <= Region.vecMaxs.*pAxis;
                                    } );
    }

    bool TouchesCordon( Vec3 vecFrom, Vec3 vecTo, Bounds_t Region )
    {
        return SegmentIntersects( vecFrom, vecTo, Region );
    }

    bool TouchesCordon( const CBrush &Brush, Bounds_t Region )
    {
        if ( !TouchesCordon( Brush.Bounds(), Region ) )
            return false;

        if ( std::ranges::any_of( Brush.Vertices(), [&]( Vec3 vecVertex )
                                  {
                                      return Inside( vecVertex, Region );
                                  } ) )
            return true;

        for ( const auto &Face : Brush.Faces() )
        {
            for ( std::size_t iLoopIndex = 0; iLoopIndex < Face.Winding.size(); ++iLoopIndex )
            {
                const auto iA = Face.Winding[iLoopIndex];
                const auto iB = Face.Winding[( iLoopIndex + 1 ) % Face.Winding.size()];

                if ( iA < iB && SegmentIntersects( Brush.Vertices()[iA], Brush.Vertices()[iB], Region ) )
                    return true;
            }
        }

        for ( int iCorner = 0; iCorner < 8; ++iCorner )
        {
            const Vec3 vecStart{ iCorner & 1 ? Region.vecMaxs.dblX : Region.vecMins.dblX, iCorner & 2 ? Region.vecMaxs.dblY : Region.vecMins.dblY,
                                 iCorner & 4 ? Region.vecMaxs.dblZ : Region.vecMins.dblZ };

            for ( std::size_t iThirdIndex = 0; iThirdIndex < AXES.size(); ++iThirdIndex )
            {
                if ( iCorner & ( 1 << iThirdIndex ) )
                    continue;

                Vec3 vecEnd = vecStart;
                vecEnd.*AXES[iThirdIndex] = Region.vecMaxs.*AXES[iThirdIndex];
                double dblEntry = 0;
                double dblExit = 1;

                for ( const auto &Face : Brush.Faces() )
                {
                    const double dblA = Dot( vecStart, Face.Plane.vecNormal ) - Face.Plane.dblDistance;
                    const double dblB = Dot( vecEnd, Face.Plane.vecNormal ) - Face.Plane.dblDistance;

                    if ( dblA > 0 && dblB > 0 )
                    {
                        dblExit = -1;

                        break;
                    }

                    if ( dblA > 0 )
                        dblEntry = std::max( dblEntry, dblA / ( dblA - dblB ) );

                    if ( dblB > 0 )
                        dblExit = std::min( dblExit, dblA / ( dblA - dblB ) );
                }

                if ( dblEntry <= dblExit )
                    return true;
            }
        }

        return false;
    }

    MapResult<MapFile_t> CordonMap( MapFile_t Detached, Bounds_t Interior, double dblWallThickness, std::string_view strWallMaterial )
    {
        try
        {
            CCordon( Interior, dblWallThickness, strWallMaterial ).Apply( Detached );

            return Detached;
        }
        catch ( const CordonError_t &Error )
        {
            return MapFileError_t{ Error.what() };
        }
    }
}
