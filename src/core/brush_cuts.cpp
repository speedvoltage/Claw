#include "brush_cuts.h"
#include "brush_partition.h"
#include "brush_vertices.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <numeric>
#include <span>
#include <utility>

namespace claw
{
    namespace
    {
        using FaceIndex = std::optional<std::size_t>;
        using FaceSources = std::span<const FaceIndex>;

        enum class Side
        {
            Behind,
            On,
            Beyond
        };
        enum class CutOperation
        {
            Split,
            Clip,
            Subtract
        };

        constexpr double PLANE_ROUNDOFF = 32 * std::numeric_limits<double>::epsilon();
        constexpr double VOLUME_TOLERANCE = 1e-8;

        bool Usable( const CBrush &Brush )
        {
            return Brush.Faces().size() >= 4 && Brush.Vertices().size() >= 4 &&
                   std::isfinite( Brush.Volume() ) && Brush.Volume() > 0;
        }

        bool Axial( Vec3 vecNormal )
        {
            return ( vecNormal.dblX != 0 ) + ( vecNormal.dblY != 0 ) + ( vecNormal.dblZ != 0 ) == 1;
        }

        std::optional<Plane_t> ScaledPlane( Plane_t Plane )
        {
            const auto vecNormal = Plane.vecNormal;
            const auto dblLargest = std::max( { std::abs( vecNormal.dblX ), std::abs( vecNormal.dblY ), std::abs( vecNormal.dblZ ) } );

            if ( !IsFinite( vecNormal ) || !std::isfinite( Plane.dblDistance ) || dblLargest == 0 )
                return {};

            Plane_t Scaled;

            if ( Axial( vecNormal ) )
            {
                Scaled = { { vecNormal.dblX / dblLargest, vecNormal.dblY / dblLargest, vecNormal.dblZ / dblLargest }, Plane.dblDistance / dblLargest };
            }
            else
            {
                const int iAdjust = -std::ilogb( dblLargest ) - 1;
                Scaled = { { std::scalbn( vecNormal.dblX, iAdjust ), std::scalbn( vecNormal.dblY, iAdjust ), std::scalbn( vecNormal.dblZ, iAdjust ) },
                           std::scalbn( Plane.dblDistance, iAdjust ) };
            }

            return std::isfinite( Scaled.dblDistance ) && ( Plane.dblDistance == 0 || Scaled.dblDistance != 0 )
                       ? std::optional{ Scaled }
                       : std::nullopt;
        }

        double SignedDistance( Plane_t Plane, Vec3 vecPoint )
        {
            const auto vecN = Plane.vecNormal;

            return std::fma( vecN.dblX, vecPoint.dblX, std::fma( vecN.dblY, vecPoint.dblY, std::fma( vecN.dblZ, vecPoint.dblZ, -Plane.dblDistance ) ) );
        }

        double ExtentRoundoff( const CBrush &Brush, Plane_t Plane )
        {
            const auto vecExtent = Brush.Bounds().vecMaxs - Brush.Bounds().vecMins;

            return PLANE_ROUNDOFF * std::abs( Plane.vecNormal.dblX * vecExtent.dblX ) + PLANE_ROUNDOFF * std::abs( Plane.vecNormal.dblY * vecExtent.dblY ) + PLANE_ROUNDOFF * std::abs( Plane.vecNormal.dblZ * vecExtent.dblZ );
        }

        std::optional<Side> Classify( Plane_t Plane, Vec3 vecPoint, double dblConstructionError = 0 )
        {
            const auto vecN = Plane.vecNormal;
            const double dblResidual = SignedDistance( Plane, vecPoint );

            if ( !std::isfinite( dblResidual ) )
                return {};

            const double dblTolerance = dblConstructionError + ( Axial( vecN ) ? 0 : PLANE_ROUNDOFF * std::abs( Plane.dblDistance ) + PLANE_ROUNDOFF * std::abs( vecN.dblX * vecPoint.dblX ) + PLANE_ROUNDOFF * std::abs( vecN.dblY * vecPoint.dblY ) + PLANE_ROUNDOFF * std::abs( vecN.dblZ * vecPoint.dblZ ) );

            if ( dblResidual < -dblTolerance )
                return Side::Behind;

            if ( dblResidual > dblTolerance )
                return Side::Beyond;

            return Side::On;
        }

        std::optional<std::vector<Side>> ClassifyVertices( const CBrush &Brush, Plane_t Plane )
        {
            const double dblConstructionError = ExtentRoundoff( Brush, Plane );
            std::vector<Side> Sides;
            Sides.reserve( Brush.Vertices().size() );

            for ( const auto vecPoint : Brush.Vertices() )
            {
                const auto SideValue = Classify( Plane, vecPoint, dblConstructionError );

                if ( !SideValue )
                    return {};

                Sides.push_back( *SideValue );
            }

            if ( Axial( Plane.vecNormal ) )
            {
                for ( const auto &Face : Brush.Faces() )
                {
                    if ( !Axial( Face.Plane.vecNormal ) || Dot( Face.Plane.vecNormal, Plane.vecNormal ) == 0 )
                        continue;

                    for ( const auto iLoopIndex : Face.Winding )
                    {
                        const auto vecPoint = Brush.Vertices()[iLoopIndex];

                        if ( Sides[iLoopIndex] == Side::On && SignedDistance( Face.Plane, vecPoint ) == 0 )
                            Sides[iLoopIndex] = *Classify( Plane, vecPoint );
                    }
                }
            }

            return Sides;
        }

        Plane_t Reversed( Plane_t Plane )
        {
            return { Plane.vecNormal * -1, -Plane.dblDistance };
        }

        std::string_view SelectedMaterial( const CBrush &Brush, std::string_view strMaterial )
        {
            if ( !strMaterial.empty() )
                return strMaterial;

            const auto Found = std::ranges::find_if( Brush.Faces(), []( const BrushFace_t &Face )
                                                     {
                                                         return !Face.Texture.strName.empty();
                                                     } );

            return Found == Brush.Faces().end() ? std::string_view{} : std::string_view( Found->Texture.strName );
        }

        BrushFragment_t Unchanged( const CBrush &Brush, FaceSources SourceFaces )
        {
            BrushFragment_t Fragment{ Brush, {} };

            if ( !SourceFaces.empty() )
            {
                Fragment.SourceFaces.assign( SourceFaces.begin(), SourceFaces.end() );
            }
            else
            {
                Fragment.SourceFaces.reserve( Brush.Faces().size() );

                for ( std::size_t iLoopIndex = 0; iLoopIndex < Brush.Faces().size(); ++iLoopIndex )
                    Fragment.SourceFaces.push_back( iLoopIndex );
            }

            return Fragment;
        }

        bool EqualVolume( double dblActual, double dblExpected )
        {
            return std::isfinite( dblActual ) && std::abs( dblActual - dblExpected ) <= VOLUME_TOLERANCE * dblExpected;
        }

        bool InsideOtherPlanes( const CBrush &Brush, const CBrush &Boundary, std::size_t iSharedFace )
        {
            for ( std::size_t i = 0; i < Boundary.Faces().size(); ++i )
            {
                if ( i == iSharedFace )
                    continue;

                const auto &Plane = Boundary.Faces()[i].Plane;
                const double dblError = ExtentRoundoff( Brush, Plane ) + ExtentRoundoff( Boundary, Plane );

                for ( const auto vecVertex : Brush.Vertices() )
                {
                    const auto Position = Classify( Plane, vecVertex, dblError );

                    if ( !Position || *Position == Side::Beyond )
                        return false;
                }
            }

            return true;
        }

        bool StrictlyBehind( const CBrush &Brush, Plane_t Plane )
        {
            const auto Equation = ScaledPlane( Plane );

            if ( !Equation )
                return false;

            return std::ranges::all_of( Brush.Vertices(), [&]( Vec3 vecPoint )
                                        {
                                            return Classify( *Equation, vecPoint ) == Side::Behind;
                                        } );
        }

        TextureProjection_t CapProjection( Vec3 vecNormal, std::string_view strMaterial )
        {
            auto Texture = TextureProjection_t::ForNormal( vecNormal );
            Texture.strName = strMaterial;

            return Texture;
        }

        std::optional<PlaneContact> SupportingContact( CBrush &Whole, std::span<const Side> VertexSides,
                                                       CutOperation OperationValue, std::string_view strMaterial )
        {
            if ( std::ranges::find( VertexSides, Side::On ) == VertexSides.end() )
                return PlaneContact::Separate;

            for ( std::size_t iLoopIndex = 0; iLoopIndex < Whole.Faces().size(); ++iLoopIndex )
            {
                const auto &Face = Whole.Faces()[iLoopIndex];

                if ( !std::ranges::all_of( Face.Winding, [&]( auto Vertex )
                                           {
                                               return VertexSides[Vertex] == Side::On;
                                           } ) )
                    continue;

                if ( OperationValue == CutOperation::Clip )
                {
                    auto Texture = CapProjection( Face.Plane.vecNormal, strMaterial );

                    if ( Face.Texture != Texture )
                    {
                        auto Updated = Whole.WithFaceTextures( std::array{ FaceTextureChange_t{ iLoopIndex, std::move( Texture ) } } );

                        if ( !Updated )
                            return {};

                        Whole = std::move( *Updated );
                    }
                }

                return PlaneContact::CoincidentFace;
            }

            return PlaneContact::Touching;
        }

        using Edge = std::pair<std::size_t, std::size_t>;

        struct CutSection_t
        {
            std::vector<Vec3> Vertices;
            std::map<Edge, std::size_t> Crossings;
        };

        CutSection_t CutSection( const CBrush &Brush, Plane_t Plane, std::span<const Side> Sides )
        {
            CutSection_t SectionValue;

            for ( const auto &Face : Brush.Faces() )
            {
                for ( std::size_t iLoopIndex = 0; iLoopIndex < Face.Winding.size(); ++iLoopIndex )
                {
                    const auto iStart = Face.Winding[iLoopIndex];
                    const auto iEnd = Face.Winding[( iLoopIndex + 1 ) % Face.Winding.size()];

                    if ( iStart >= iEnd || Sides[iStart] == Sides[iEnd] || Sides[iStart] == Side::On || Sides[iEnd] == Side::On )
                        continue;

                    auto vecA = Brush.Vertices()[iStart];
                    auto vecB = Brush.Vertices()[iEnd];
                    double dblDa = std::abs( SignedDistance( Plane, vecA ) );
                    double dblDb = std::abs( SignedDistance( Plane, vecB ) );

                    if ( dblDa > dblDb )
                    {
                        std::swap( vecA, vecB );
                        std::swap( dblDa, dblDb );
                    }

                    const double dblRatio = dblDa / dblDb;
                    const double dblT = dblRatio / ( 1 + dblRatio );
                    Vec3 vecPoint{ std::lerp( vecA.dblX, vecB.dblX, dblT ), std::lerp( vecA.dblY, vecB.dblY, dblT ), std::lerp( vecA.dblZ, vecB.dblZ, dblT ) };

                    if ( Axial( Plane.vecNormal ) )
                    {
                        if ( Plane.vecNormal.dblX != 0 )
                            vecPoint.dblX = Plane.dblDistance / Plane.vecNormal.dblX;
                        else if ( Plane.vecNormal.dblY != 0 )
                            vecPoint.dblY = Plane.dblDistance / Plane.vecNormal.dblY;
                        else
                            vecPoint.dblZ = Plane.dblDistance / Plane.vecNormal.dblZ;
                    }

                    SectionValue.Crossings.emplace( Edge{ iStart, iEnd }, SectionValue.Vertices.size() );
                    SectionValue.Vertices.push_back( vecPoint );
                }
            }

            return SectionValue;
        }

        std::optional<BrushFragment_t> Clipped( const CBrush &Brush, FaceSources SourceFaces, std::span<const Side> VertexSides,
                                                const CutSection_t &SectionValue, Side Keep, Plane_t Cap, std::string_view strCutMaterial )
        {
            auto Vertices = SectionValue.Vertices;
            std::vector<std::size_t> CapWinding( Vertices.size() );
            std::iota( CapWinding.begin(), CapWinding.end(), std::size_t{} );
            std::vector<std::size_t> IndicesValue( VertexSides.size() );

            for ( std::size_t iLoopIndex = 0; iLoopIndex < VertexSides.size(); ++iLoopIndex )
            {
                if ( VertexSides[iLoopIndex] != Keep && VertexSides[iLoopIndex] != Side::On )
                    continue;

                IndicesValue[iLoopIndex] = Vertices.size();

                if ( VertexSides[iLoopIndex] == Side::On )
                    CapWinding.push_back( Vertices.size() );

                Vertices.push_back( Brush.Vertices()[iLoopIndex] );
            }

            std::vector<BrushFace_t> Faces;
            std::vector<FaceIndex> KeptFaces;

            for ( std::size_t iLoopIndex = 0; iLoopIndex < Brush.Faces().size(); ++iLoopIndex )
            {
                const auto &Face = Brush.Faces()[iLoopIndex];

                if ( std::ranges::none_of( Face.Winding, [&]( auto Vertex )
                                           {
                                               return VertexSides[Vertex] == Keep;
                                           } ) )
                    continue;

                auto &Winding = Faces.emplace_back( BrushFace_t{ Face.Plane, Face.Texture, {} } ).Winding;

                for ( std::size_t iInnerIndex = 0; iInnerIndex < Face.Winding.size(); ++iInnerIndex )
                {
                    const auto iStart = Face.Winding[iInnerIndex];
                    const auto iEnd = Face.Winding[( iInnerIndex + 1 ) % Face.Winding.size()];

                    if ( VertexSides[iStart] == Keep || VertexSides[iStart] == Side::On )
                        Winding.push_back( IndicesValue[iStart] );

                    if ( const auto Crossed = SectionValue.Crossings.find( std::minmax( iStart, iEnd ) ); Crossed != SectionValue.Crossings.end() )
                        Winding.push_back( Crossed->second );
                }

                KeptFaces.push_back( SourceFaces.empty() ? FaceIndex{ iLoopIndex } : SourceFaces[iLoopIndex] );
            }

            Faces.push_back( { Cap, CapProjection( Cap.vecNormal, strCutMaterial ), std::move( CapWinding ) } );
            auto ResultValue = CBrush::FromStoredHull( Vertices, Faces );

            if ( !ResultValue )
                return {};

            KeptFaces.emplace_back();

            return BrushFragment_t{ std::move( *ResultValue ), std::move( KeptFaces ) };
        }

        std::optional<BrushFragment_t> IntersectHalfSpaces( const CBrush &Brush, FaceSources SourceFaces, Plane_t Boundary,
                                                            std::string_view strCutMaterial )
        {
            std::vector<FacePlane_t> Definitions;

            for ( const auto &Face : Brush.Faces() )
                Definitions.push_back( { Face.Plane, Face.Texture } );

            Definitions.push_back( { Boundary, CapProjection( Boundary.vecNormal, strCutMaterial ) } );
            HalfSpaceIntersection_t Intersection;
            auto Hull = CBrush::FromHalfSpaces( Definitions, Intersection );

            if ( !Hull || std::ranges::binary_search( Intersection.Redundant, Brush.Faces().size() ) )
                return {};

            std::vector<FaceIndex> Kept;
            auto Faces = Hull->Faces();

            for ( std::size_t iLoopIndex = 0; iLoopIndex < Definitions.size(); ++iLoopIndex )
            {
                if ( std::ranges::binary_search( Intersection.Redundant, iLoopIndex ) )
                    continue;

                Faces[Kept.size()].Plane = Definitions[iLoopIndex].Plane;
                FaceIndex Original;

                if ( iLoopIndex < Brush.Faces().size() )
                    Original = SourceFaces.empty() ? FaceIndex{ iLoopIndex } : SourceFaces[iLoopIndex];

                Kept.push_back( Original );
            }

            auto Restored = CBrush::FromStoredHull( Hull->Vertices(), Faces );

            if ( !Restored )
                return {};

            return BrushFragment_t{ std::move( *Restored ), std::move( Kept ) };
        }

        std::optional<BrushSplit_t> Split( const CBrush &Brush, FaceSources SourceFaces, Plane_t Plane, std::string_view strCutMaterial,
                                           CutOperation OperationValue = CutOperation::Split )
        {
            const auto Equation = ScaledPlane( Plane );

            if ( !Equation )
                return {};

            const auto VertexSides = ClassifyVertices( Brush, *Equation );

            if ( !VertexSides )
                return {};

            const bool bBehind = std::ranges::find( *VertexSides, Side::Behind ) != VertexSides->end();
            const bool bBeyond = std::ranges::find( *VertexSides, Side::Beyond ) != VertexSides->end();

            if ( bBehind != bBeyond )
            {
                auto Whole = Unchanged( Brush, SourceFaces );
                const auto Contact = SupportingContact( Whole.Brush, *VertexSides, OperationValue, strCutMaterial );

                if ( !Contact )
                    return {};

                return bBehind ? BrushSplit_t{ std::move( Whole ), {}, *Contact } : BrushSplit_t{ {}, std::move( Whole ), *Contact };
            }

            if ( !bBehind )
                return {};

            const auto Cap = OperationValue == CutOperation::Subtract ? std::optional{ Plane } : Plane.Unit();

            if ( !Cap )
                return {};

            const auto SectionValue = CutSection( Brush, *Equation, *VertexSides );
            auto First = Clipped( Brush, SourceFaces, *VertexSides, SectionValue, Side::Behind, *Cap, strCutMaterial );
            auto Second = Clipped( Brush, SourceFaces, *VertexSides, SectionValue, Side::Beyond, Reversed( *Cap ), strCutMaterial );

            if ( ( OperationValue == CutOperation::Subtract || Brush.HasSubdividedFaces() ) && ( !First || !Second ) )
            {
                if ( !First )
                    First = IntersectHalfSpaces( Brush, SourceFaces, *Cap, strCutMaterial );

                if ( !Second )
                    Second = IntersectHalfSpaces( Brush, SourceFaces, Reversed( *Cap ), strCutMaterial );
            }

            if ( !First || !Second || !EqualVolume( First->Brush.Volume() + Second->Brush.Volume(), Brush.Volume() ) )
                return {};

            return BrushSplit_t{ std::move( First ), std::move( Second ), PlaneContact::Crossing };
        }

        bool BoundsDisjoint( const Bounds_t &First, const Bounds_t &Second )
        {
            return First.vecMaxs.dblX <= Second.vecMins.dblX || Second.vecMaxs.dblX <= First.vecMins.dblX ||
                   First.vecMaxs.dblY <= Second.vecMins.dblY || Second.vecMaxs.dblY <= First.vecMins.dblY ||
                   First.vecMaxs.dblZ <= Second.vecMins.dblZ || Second.vecMaxs.dblZ <= First.vecMins.dblZ;
        }

        bool SeparatedByFace( const CBrush &Brush, const CBrush &Other )
        {
            for ( const auto &Face : Brush.Faces() )
            {
                const auto Equation = ScaledPlane( Face.Plane );

                if ( !Equation )
                    continue;

                bool bBeyond = false;
                const double dblConstructionError = Axial( Equation->vecNormal ) ? 0 : ExtentRoundoff( Other, *Equation );
                const bool bExterior = std::ranges::all_of( Other.Vertices(), [&]( Vec3 vecVertex )
                                                            {
                                                                const auto SideValue = Classify( *Equation, vecVertex, dblConstructionError );
                                                                bBeyond |= SideValue == Side::Beyond;

                                                                return SideValue && *SideValue != Side::Behind;
                                                            } );

                if ( bExterior && bBeyond )
                    return true;
            }

            return false;
        }

        std::vector<Vec3> EdgeDirections( const CBrush &Brush )
        {
            std::vector<Vec3> Directions;
            Directions.reserve( Brush.Vertices().size() + Brush.Faces().size() - 2 );

            for ( const auto &Face : Brush.Faces() )
            {
                for ( std::size_t iEdge = 0; iEdge < Face.Winding.size(); ++iEdge )
                {
                    const auto iStart = Face.Winding[iEdge];
                    const auto iEnd = Face.Winding[( iEdge + 1 ) % Face.Winding.size()];

                    if ( iStart < iEnd )
                    {
                        const auto Scaled = ScaledPlane( { Brush.Vertices()[iEnd] - Brush.Vertices()[iStart], 0 } );

                        if ( Scaled )
                            Directions.push_back( Scaled->vecNormal );
                    }
                }
            }

            return Directions;
        }

        std::optional<std::pair<double, double>> ProjectedBounds( const CBrush &Brush, Vec3 vecOrigin, Vec3 vecAxis )
        {
            double dblLow = std::numeric_limits<double>::infinity();
            double dblHigh = -dblLow;

            for ( const auto vecPoint : Brush.Vertices() )
            {
                const auto vecDelta = vecPoint - vecOrigin;
                const auto dblProjected = Dot( vecAxis, vecDelta );
                const auto dblError = PLANE_ROUNDOFF * std::abs( vecAxis.dblX * vecDelta.dblX ) + PLANE_ROUNDOFF * std::abs( vecAxis.dblY * vecDelta.dblY ) + PLANE_ROUNDOFF * std::abs( vecAxis.dblZ * vecDelta.dblZ );

                if ( !std::isfinite( dblProjected ) || !std::isfinite( dblError ) )
                    return {};

                dblLow = std::min( dblLow, dblProjected - dblError );
                dblHigh = std::max( dblHigh, dblProjected + dblError );
            }

            return std::pair{ dblLow, dblHigh };
        }

        bool SeparatedByEdges( const CBrush &Brush, const CBrush &Other )
        {
            const auto First = EdgeDirections( Brush );
            const auto Second = EdgeDirections( Other );
            const auto vecOrigin = Brush.Vertices().front();

            for ( const auto vecA : First )
            {
                for ( const auto vecB : Second )
                {
                    const auto AxisValue = ScaledPlane( { Cross( vecA, vecB ), 0 } );

                    if ( !AxisValue )
                        continue;

                    const auto FirstBounds = ProjectedBounds( Brush, vecOrigin, AxisValue->vecNormal );
                    const auto SecondBounds = ProjectedBounds( Other, vecOrigin, AxisValue->vecNormal );

                    if ( FirstBounds && SecondBounds && ( FirstBounds->second < SecondBounds->first || SecondBounds->second < FirstBounds->first ) )
                        return true;
                }
            }

            return false;
        }

        std::optional<std::vector<BrushFragment_t>> Subtract( const BrushFragment_t &SourceValue, const CBrush &Cutter,
                                                              std::vector<Plane_t> RemainingPlanes, std::string_view strCutMaterial )
        {
            const auto &Brush = SourceValue.Brush;

            if ( BoundsDisjoint( Brush.Bounds(), Cutter.Bounds() ) || SeparatedByFace( Cutter, Brush ) || SeparatedByFace( Brush, Cutter ) )
                return std::vector<BrushFragment_t>{ SourceValue };

            auto Remainder = SourceValue;
            std::vector<BrushFragment_t> Fragments;
            Fragments.reserve( Cutter.Faces().size() );

            auto Next = RemainingPlanes.begin();

            while ( !RemainingPlanes.empty() )
            {
                if ( Next == RemainingPlanes.end() )
                {
                    if ( SeparatedByFace( Remainder.Brush, Cutter ) || SeparatedByEdges( Remainder.Brush, Cutter ) )
                        return std::vector<BrushFragment_t>{ SourceValue };

                    return {};
                }

                auto PiecesValue = Split( Remainder.Brush, Remainder.SourceFaces, *Next, strCutMaterial, CutOperation::Subtract );

                if ( !PiecesValue )
                {
                    ++Next;

                    continue;
                }

                if ( !PiecesValue->Behind )
                    return std::vector<BrushFragment_t>{ SourceValue };

                const bool bNarrowed = PiecesValue->Beyond.has_value();

                if ( bNarrowed )
                    Fragments.push_back( std::move( *PiecesValue->Beyond ) );

                Remainder = std::move( *PiecesValue->Behind );
                Next = RemainingPlanes.erase( Next );

                if ( bNarrowed )
                    Next = RemainingPlanes.begin();
            }

            double dblPartition = Remainder.Brush.Volume();

            for ( const auto &Fragment : Fragments )
                dblPartition += Fragment.Brush.Volume();

            if ( !EqualVolume( dblPartition, Brush.Volume() ) )
                return {};

            return Fragments;
        }

        std::optional<CBrush> OffsetHull( const CBrush &Brush, double dblDelta )
        {
            std::vector<FacePlane_t> Planes;
            Planes.reserve( Brush.Faces().size() );

            for ( const auto &Face : Brush.Faces() )
            {
                const auto vecN = Face.Plane.vecNormal;
                const double dblDistance = std::fma( dblDelta, std::hypot( vecN.dblX, vecN.dblY, vecN.dblZ ), Face.Plane.dblDistance );

                if ( !std::isfinite( dblDistance ) || dblDistance == Face.Plane.dblDistance )
                    return {};

                Planes.push_back( { { vecN, dblDistance }, dblDelta > 0 ? Face.Texture : TextureProjection_t::ForNormal( vecN ) } );
            }

            auto Rebuilt = CBrush::FromPlanes( Planes );

            if ( Rebuilt || dblDelta > 0 )
                return Rebuilt;

            auto Inner = Brush;

            for ( const auto &Face : Planes )
            {
                auto PiecesValue = Split( Inner, {}, Face.Plane, {} );

                if ( !PiecesValue || !PiecesValue->Behind )
                    return {};

                Inner = std::move( PiecesValue->Behind->Brush );
            }

            return Inner;
        }
    }

    std::optional<BrushSplit_t> partition::SplitFragment( const BrushFragment_t &SourceValue, Plane_t Plane, std::string_view strMaterial )
    {
        return Split( SourceValue.Brush, SourceValue.SourceFaces, Plane, strMaterial, CutOperation::Subtract );
    }

    bool partition::Separated( const CBrush &First, const CBrush &Second )
    {
        return BoundsDisjoint( First.Bounds(), Second.Bounds() ) || SeparatedByFace( First, Second ) || SeparatedByFace( Second, First ) || SeparatedByEdges( First, Second );
    }

    std::optional<std::vector<BrushFragment_t>> partition::SubtractConvex( const BrushFragment_t &SourceValue, const CBrush &Cutter,
                                                                           std::vector<Plane_t> Planes, std::string_view strMaterial )
    {
        return Subtract( SourceValue, Cutter, std::move( Planes ), strMaterial );
    }

    std::optional<BrushFragment_t> MergeExtrusion( const CBrush &Source, std::size_t iFace, const CBrush &Prism )
    {
        if ( !Usable( Source ) || !Usable( Prism ) || iFace >= Source.Faces().size() )
            return {};

        // Peter: The prism starts with the reversed base and the translated cap. Only the mating planes may cut the other solid.
        if ( !InsideOtherPlanes( Prism, Source, iFace ) || !InsideOtherPlanes( Source, Prism, 0 ) )
            return {};

        const std::array Brushes{ &Source, &Prism };
        auto Merged = MergeBrushes( Brushes );
        const double dblVolume = Source.Volume() + Prism.Volume();

        if ( !Merged || !std::isfinite( dblVolume ) || !EqualVolume( Merged->Brush.Volume(), dblVolume ) )
            return {};

        return Merged;
    }

    std::optional<BrushSplit_t> SplitBrush( const CBrush &Brush, Plane_t Plane, std::string_view strCutMaterial )
    {
        if ( !Usable( Brush ) )
            return {};

        return Split( Brush, {}, Plane, SelectedMaterial( Brush, strCutMaterial ) );
    }

    std::optional<BrushSplit_t> ClipBrush( const CBrush &Brush, Plane_t Plane )
    {
        if ( !Usable( Brush ) )
            return {};

        return Split( Brush, {}, Plane, Brush.Faces().front().Texture.strName, CutOperation::Clip );
    }

    std::optional<std::vector<BrushFragment_t>> SubtractBrush( const CBrush &Brush, const CBrush &Cutter,
                                                               std::string_view strCutMaterial )
    {
        if ( !Usable( Brush ) || !Usable( Cutter ) )
            return {};

        std::vector<Plane_t> Planes;

        for ( const auto &Face : Cutter.Faces() )
            Planes.push_back( Face.Plane );

        return Subtract( Unchanged( Brush, {} ), Cutter, std::move( Planes ), SelectedMaterial( Brush, strCutMaterial ) );
    }

    std::optional<std::vector<BrushFragment_t>> HollowBrush( const CBrush &Brush, double dblSignedThickness,
                                                             std::string_view strCutMaterial )
    {
        if ( !Usable( Brush ) || !std::isfinite( dblSignedThickness ) || dblSignedThickness == 0 )
            return {};

        const auto Shifted = OffsetHull( Brush, -dblSignedThickness );

        if ( !Shifted )
            return {};

        const auto &Outer = dblSignedThickness > 0 ? Brush : *Shifted;
        const auto &Inner = dblSignedThickness > 0 ? *Shifted : Brush;

        if ( Inner.Volume() >= Outer.Volume() || !std::ranges::all_of( Outer.Faces(), [&]( const BrushFace_t &Face )
                                                                       {
                                                                           return StrictlyBehind( Inner, Face.Plane );
                                                                       } ) )
        {
            return {};
        }

        const auto strMaterial = SelectedMaterial( Brush, strCutMaterial );
        std::vector<BrushFragment_t> Walls;
        double dblVolume = 0;

        for ( std::size_t iLoopIndex = 0; iLoopIndex < Outer.Faces().size(); ++iLoopIndex )
        {
            const auto &Face = Outer.Faces()[iLoopIndex];
            const auto Unit = Face.Plane.Unit().value();
            const Plane_t Cavity{ Unit.vecNormal * -1, std::abs( dblSignedThickness ) - Unit.dblDistance };
            std::vector<FacePlane_t> Boundaries{ { Face.Plane, Face.Texture }, { Cavity, CapProjection( Cavity.vecNormal, strMaterial ) } };

            for ( std::size_t iInnerIndex = 0; iInnerIndex < Outer.Faces().size(); ++iInnerIndex )
            {
                if ( iLoopIndex == iInnerIndex )
                    continue;

                const auto Other = Outer.Faces()[iInnerIndex].Plane.Unit().value();
                const Plane_t Bisector{ Other.vecNormal - Unit.vecNormal, Other.dblDistance - Unit.dblDistance };
                Boundaries.push_back( { Bisector, CapProjection( Bisector.vecNormal, strMaterial ) } );
            }

            HalfSpaceIntersection_t Intersection;
            auto Wall = CBrush::FromHalfSpaces( Boundaries, Intersection );

            if ( !Wall || std::ranges::binary_search( Intersection.Redundant, std::size_t{ 0 } ) )
                return {};

            std::vector<FaceIndex> Sources( Wall->Faces().size() );
            Sources.front() = iLoopIndex;
            dblVolume += Wall->Volume();
            Walls.push_back( { std::move( *Wall ), std::move( Sources ) } );
        }

        if ( !EqualVolume( dblVolume + Inner.Volume(), Outer.Volume() ) )
            return {};

        return Walls;
    }
}
