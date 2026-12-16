#include "terrain.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <map>
#include <numeric>
#include <set>
#include <tuple>

namespace pble
{
    std::optional<std::vector<CBrush>> BuildSurfaceTerrain( const TerrainPatch_t &Patch, const CBrush &SourceValue );

    namespace
    {
        using Index = std::size_t;
        using Indices = std::vector<Index>;

        bool Valid( const TerrainPatch_t &Patch )
        {
            const auto &[vecLo, vecHi] = Patch.Bounds;

            if ( Patch.iCells < 1 || Patch.iCells > MAX_TERRAIN_CELLS || !IsFinite( vecLo ) || !IsFinite( vecHi ) || !IsFinite( vecHi - vecLo ) || vecLo.dblX >= vecHi.dblX || vecLo.dblY >= vecHi.dblY || vecLo.dblZ >= vecHi.dblZ )
                return false;

            const auto iStride = static_cast<std::size_t>( Patch.iCells + 1 );

            if ( !Patch.Positions.empty() && ( Patch.Positions.size() != iStride * iStride ||
                                               !std::ranges::all_of( Patch.Positions, []( Vec2_t vecP )
                                                                     {
                                                                         return std::isfinite( vecP.dblX ) && std::isfinite( vecP.dblY );
                                                                     } ) ) )
                return false;

            return Patch.Heights.size() == iStride * iStride && std::ranges::all_of( Patch.Heights, [&]( double dblZ )
                                                                                     {
                                                                                         return std::isfinite( dblZ - vecLo.dblZ ) && dblZ > vecLo.dblZ;
                                                                                     } );
        }

        Vec2_t Position( const TerrainPatch_t &Patch, Index iLoopIndex )
        {
            if ( !Patch.Positions.empty() )
                return Patch.Positions[iLoopIndex];

            const Index iStride = Patch.iCells + 1;
            const auto &[vecLo, vecHi] = Patch.Bounds;

            return { std::lerp( vecLo.dblX, vecHi.dblX, double( iLoopIndex % iStride ) / Patch.iCells ),
                     std::lerp( vecLo.dblY, vecHi.dblY, double( iLoopIndex / iStride ) / Patch.iCells ) };
        }

        double Turn( Vec2_t vecA, Vec2_t vecB, Vec2_t vecC )
        {
            return ( vecB.dblX - vecA.dblX ) * ( vecC.dblY - vecA.dblY ) - ( vecB.dblY - vecA.dblY ) * ( vecC.dblX - vecA.dblX );
        }

        struct BoundaryEdge_t
        {
            Vec2_t vecA;
            Vec2_t vecB;
            unsigned iSide;
        };

        constexpr std::array<Vec3, 4> DIRECTIONS{ { { 0, -1, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { -1, 0, 0 } } };

        std::vector<BoundaryEdge_t> BoundaryEdges( const TerrainPatch_t &Patch )
        {
            std::vector<BoundaryEdge_t> Edges;
            const Index nCount = Patch.iCells;
            const Index iStride = nCount + 1;
            const auto fnAppend = [&]( Index iA, Index iB, unsigned iSide )
            {
                Edges.push_back( { Position( Patch, iA ), Position( Patch, iB ), iSide } );
            };

            for ( Index iLoopIndex = 0; iLoopIndex < nCount; ++iLoopIndex )
                fnAppend( iLoopIndex, iLoopIndex + 1, 0 );

            for ( Index iLoopIndex = 0; iLoopIndex < nCount; ++iLoopIndex )
                fnAppend( nCount + iLoopIndex * iStride, nCount + ( iLoopIndex + 1 ) * iStride, 1 );

            for ( Index iLoopIndex = nCount; iLoopIndex > 0; --iLoopIndex )
                fnAppend( iLoopIndex + nCount * iStride, iLoopIndex - 1 + nCount * iStride, 2 );

            for ( Index iLoopIndex = nCount; iLoopIndex > 0; --iLoopIndex )
                fnAppend( iLoopIndex * iStride, ( iLoopIndex - 1 ) * iStride, 3 );

            return Edges;
        }

        bool Intersects( const BoundaryEdge_t &E, const BoundaryEdge_t &F )
        {
            const auto fnDisjoint = []( double dblA, double dblB, double dblC, double dblD )
            {
                return std::max( dblA, dblB ) < std::min( dblC, dblD ) || std::max( dblC, dblD ) < std::min( dblA, dblB );
            };

            if ( fnDisjoint( E.vecA.dblX, E.vecB.dblX, F.vecA.dblX, F.vecB.dblX ) || fnDisjoint( E.vecA.dblY, E.vecB.dblY, F.vecA.dblY, F.vecB.dblY ) )
                return false;

            const auto fnSameSide = []( double dblA, double dblB )
            {
                return ( dblA < 0 && dblB < 0 ) || ( dblA > 0 && dblB > 0 );
            };

            return !fnSameSide( Turn( E.vecA, E.vecB, F.vecA ), Turn( E.vecA, E.vecB, F.vecB ) ) && !fnSameSide( Turn( F.vecA, F.vecB, E.vecA ), Turn( F.vecA, F.vecB, E.vecB ) );
        }

        bool SimpleOutline( const std::vector<BoundaryEdge_t> &Edges )
        {
            for ( Index iLoopIndex = 0; iLoopIndex < Edges.size(); ++iLoopIndex )
            {
                const auto &E = Edges[iLoopIndex];
                const auto &Next = Edges[( iLoopIndex + 1 ) % Edges.size()];

                if ( Turn( E.vecA, E.vecB, Next.vecB ) == 0 &&
                     ( E.vecB.dblX - E.vecA.dblX ) * ( Next.vecB.dblX - E.vecB.dblX ) + ( E.vecB.dblY - E.vecA.dblY ) * ( Next.vecB.dblY - E.vecB.dblY ) <= 0 )
                    return false;

                for ( Index iInnerIndex = iLoopIndex + 2; iInnerIndex < Edges.size(); ++iInnerIndex )
                    if ( ( iLoopIndex != 0 || iInnerIndex + 1 != Edges.size() ) && Intersects( E, Edges[iInnerIndex] ) )
                        return false;
            }

            return true;
        }

        unsigned BoundaryMask( const std::vector<BoundaryEdge_t> &Edges, Vec2_t vecA, Vec2_t vecB, double dblTolerance )
        {
            const double dblDx = vecB.dblX - vecA.dblX;
            const double dblDy = vecB.dblY - vecA.dblY;
            const double dblLength = std::hypot( dblDx, dblDy );

            if ( dblLength <= dblTolerance )
                return 0;

            const auto fnAlong = [&]( Vec2_t vecP )
            {
                return ( ( vecP.dblX - vecA.dblX ) * dblDx + ( vecP.dblY - vecA.dblY ) * dblDy ) / dblLength;
            };

            unsigned iResult{};

            for ( const auto &E : Edges )
            {
                if ( std::abs( Turn( vecA, vecB, E.vecA ) ) > dblTolerance * dblLength || std::abs( Turn( vecA, vecB, E.vecB ) ) > dblTolerance * dblLength )
                    continue;

                if ( std::min( dblLength, fnAlong( E.vecB ) ) - std::max( 0.0, fnAlong( E.vecA ) ) > dblTolerance )
                    iResult |= 1U << E.iSide;
            }

            return iResult;
        }

        struct Cap_t
        {
            double dblDx;
            double dblDy;
            double dblOffset;

            double Height( Vec2_t vecP ) const
            {
                return dblOffset + dblDx * vecP.dblX + dblDy * vecP.dblY;
            }
        };

        struct Region_t
        {
            Indices Triangles;
            Indices Outline;
            Indices Caps;

            Index FaceCount() const
            {
                return Outline.size() + Caps.size() + 1;
            }
        };

        TextureProjection_t ProjectTexture( TextureProjection_t Texture, Vec3 vecNormal )
        {
            if ( !Texture.ValidForNormal( vecNormal ) )
            {
                const auto Axes = TextureProjection_t::ForNormal( vecNormal );
                Texture.vecUAxis = Axes.vecUAxis;
                Texture.vecVAxis = Axes.vecVAxis;
            }

            return Texture;
        }

        class CTerrainMesh
        {
        public:
            CTerrainMesh( const TerrainPatch_t &Patch, const CBrush &SourceValue )
                : m_Patch( Patch ), m_Source( SourceValue ), m_Points( TerrainVertices( Patch ) ), m_Triangles( TerrainTriangles( Patch ) ),
                  m_Perimeter( BoundaryEdges( Patch ) )
            {
                std::map<std::pair<Index, Index>, Index> Edges;
                const auto [dblLow, dblHigh] = std::ranges::minmax( Patch.Heights );
                m_dblTolerance = 32 * std::numeric_limits<double>::epsilon() * std::max( { 1.0, std::abs( dblLow ), std::abs( dblHigh ), dblHigh - dblLow } );

                if ( !Patch.Positions.empty() && !SimpleOutline( m_Perimeter ) )
                    return;

                for ( Index iLoopIndex = 0; iLoopIndex < m_Triangles.size(); ++iLoopIndex )
                {
                    const auto &T = m_Triangles[iLoopIndex];
                    const auto vecA = Grid( T[0] );
                    const auto vecB = Grid( T[1] );
                    const auto vecC = Grid( T[2] );
                    const double dblArea = Turn( vecA, vecB, vecC );

                    if ( !std::isfinite( dblArea ) || dblArea <= 0 )
                        return;

                    m_Areas.push_back( dblArea );
                    const double dblU = Patch.Heights[T[1]] - Patch.Heights[T[0]];
                    const double dblV = Patch.Heights[T[2]] - Patch.Heights[T[0]];
                    const double dblDx = ( dblU * ( vecC.dblY - vecA.dblY ) - dblV * ( vecB.dblY - vecA.dblY ) ) / dblArea;
                    const double dblDy = ( dblV * ( vecB.dblX - vecA.dblX ) - dblU * ( vecC.dblX - vecA.dblX ) ) / dblArea;
                    const Cap_t Cap{ dblDx, dblDy, Patch.Heights[T[0]] - dblDx * vecA.dblX - dblDy * vecA.dblY };

                    if ( !std::isfinite( Cap.dblOffset ) || !std::isfinite( dblDx ) || !std::isfinite( dblDy ) )
                        return;

                    const auto Found = std::ranges::find_if( m_Caps, [&]( const Cap_t &Other )
                                                             {
                                                                 return std::abs( Cap.dblDx - Other.dblDx ) * Patch.iCells + std::abs( Cap.dblDy - Other.dblDy ) * Patch.iCells + std::abs( Cap.dblOffset - Other.dblOffset ) <= m_dblTolerance;
                                                             } );

                    m_TriangleCaps.push_back( static_cast<Index>( Found - m_Caps.begin() ) );

                    if ( Found == m_Caps.end() )
                        m_Caps.push_back( Cap );

                    for ( Index iE = 0; iE < T.size(); ++iE )
                    {
                        auto [It, bInserted] = Edges.emplace( std::minmax( T[iE], T[( iE + 1 ) % 3] ), iLoopIndex );

                        if ( !bInserted )
                            m_Neighbors.emplace_back( It->second, iLoopIndex );
                    }
                }
            }

            std::optional<std::vector<CBrush>> Brushes() const
            {
                if ( m_TriangleCaps.size() != m_Triangles.size() )
                    return {};

                Indices All( m_Triangles.size() );
                std::iota( All.begin(), All.end(), Index{} );

                if ( const auto Whole = Region( All ) )
                    if ( auto Brush = MakeBrush( *Whole ) )
                        return std::vector<CBrush>{ std::move( *Brush ) };

                std::vector<Region_t> Regions;

                for ( const auto iLoopIndex : All )
                {
                    auto Panel = Region( { iLoopIndex } );

                    if ( !Panel )
                        return {};

                    Regions.push_back( std::move( *Panel ) );
                }

                Indices Owners = All;

                while ( MergePass( Regions, Owners ) )
                {
                }

                std::vector<CBrush> ResultValue;

                for ( const auto &Panel : Regions )
                {
                    if ( Panel.Triangles.empty() )
                        continue;

                    if ( auto Brush = MakeBrush( Panel ) )
                    {
                        ResultValue.push_back( std::move( *Brush ) );

                        continue;
                    }

                    for ( const Index iLoopIndex : Panel.Triangles )
                    {
                        const auto Single = Region( { iLoopIndex } );
                        auto Brush = MakeBrush( *Single );

                        if ( !Brush )
                            return {};

                        ResultValue.push_back( std::move( *Brush ) );
                    }
                }

                return ResultValue;
            }

        private:
            Vec2_t Grid( Index iIndex ) const
            {
                const Index iStride = m_Patch.iCells + 1;

                if ( m_Patch.Positions.empty() )
                    return { double( iIndex % iStride ), double( iIndex / iStride ) };

                const auto &[vecLo, vecHi] = m_Patch.Bounds;
                const auto vecP = m_Patch.Positions[iIndex];

                return { ( vecP.dblX - vecLo.dblX ) / ( vecHi.dblX - vecLo.dblX ) * m_Patch.iCells, ( vecP.dblY - vecLo.dblY ) / ( vecHi.dblY - vecLo.dblY ) * m_Patch.iCells };
            }

            Indices Outline( Indices Vertices ) const
            {
                if ( !m_Patch.Positions.empty() )
                    std::ranges::sort( Vertices, {}, [&]( Index iLoopIndex )
                                       {
                                           return std::pair{ m_Points[iLoopIndex].dblY, m_Points[iLoopIndex].dblX };
                                       } );

                Indices Hull;
                const auto fnHalf = [&]( auto First, auto Last )
                {
                    const auto iStart = Hull.size();

                    for ( ; First != Last; ++First )
                    {
                        while ( Hull.size() >= iStart + 2 && Turn( Grid( Hull[Hull.size() - 2] ), Grid( Hull.back() ), Grid( *First ) ) <= 0 )
                            Hull.pop_back();

                        Hull.push_back( *First );
                    }

                    Hull.pop_back();
                };

                fnHalf( Vertices.begin(), Vertices.end() );
                fnHalf( Vertices.rbegin(), Vertices.rend() );

                return Hull;
            }

            std::optional<Region_t> Region( Indices Faces ) const
            {
                Indices Vertices;
                Indices Caps;
                double dblSurfaceArea = 0;

                for ( const auto iT : Faces )
                {
                    Vertices.insert( Vertices.end(), m_Triangles[iT].begin(), m_Triangles[iT].end() );
                    Caps.push_back( m_TriangleCaps[iT] );
                    dblSurfaceArea += m_Areas[iT];
                }

                const auto fnDistinct = []( Indices &IDs )
                {
                    std::ranges::sort( IDs );
                    IDs.erase( std::unique( IDs.begin(), IDs.end() ), IDs.end() );
                };

                fnDistinct( Vertices );
                fnDistinct( Caps );
                auto Boundary = Outline( Vertices );
                double dblTwiceArea = 0;

                for ( Index iThirdIndex = 1; iThirdIndex + 1 < Boundary.size(); ++iThirdIndex )
                    dblTwiceArea += Turn( Grid( Boundary.front() ), Grid( Boundary[iThirdIndex] ), Grid( Boundary[iThirdIndex + 1] ) );

                if ( std::abs( dblTwiceArea - dblSurfaceArea ) > 32 * std::numeric_limits<double>::epsilon() * dblSurfaceArea * Faces.size() ||
                     Caps.size() + Boundary.size() + 1 > CBrush::MAX_FACES )
                    return {};

                if ( !m_Patch.Positions.empty() )
                {
                    for ( Index iLoopIndex = 0; iLoopIndex < Boundary.size(); ++iLoopIndex )
                    {
                        if ( std::popcount( SideMask( Boundary[iLoopIndex], Boundary[( iLoopIndex + 1 ) % Boundary.size()] ) ) > 1 )
                            return {};
                    }
                }

                for ( const auto iCap : Caps )
                    for ( const auto iV : Vertices )
                        if ( m_Patch.Heights[iV] - m_Caps[iCap].Height( Grid( iV ) ) > m_dblTolerance )
                            return {};

                return Region_t{ std::move( Faces ), std::move( Boundary ), std::move( Caps ) };
            }

            bool MergePass( std::vector<Region_t> &Regions, Indices &Owners ) const
            {
                struct Candidate_t
                {
                    Index iA;
                    Index iB;
                    int iSaved;
                    Region_t Joined;
                };

                std::set<std::pair<Index, Index>> Adjacent;

                for ( const auto &[iA, iB] : m_Neighbors )
                    if ( Owners[iA] != Owners[iB] )
                        Adjacent.emplace( std::minmax( Owners[iA], Owners[iB] ) );

                std::vector<Candidate_t> Candidates;

                for ( const auto &[iLoopIndex, iInnerIndex] : Adjacent )
                {
                    const auto &A = Regions[iLoopIndex];
                    const auto &B = Regions[iInnerIndex];
                    auto Faces = A.Triangles;
                    Faces.insert( Faces.end(), B.Triangles.begin(), B.Triangles.end() );

                    if ( auto Merged = Region( std::move( Faces ) ) )
                    {
                        const int iSaved = static_cast<int>( A.FaceCount() + B.FaceCount() ) - static_cast<int>( Merged->FaceCount() );
                        Candidates.push_back( { iLoopIndex, iInnerIndex, iSaved, std::move( *Merged ) } );
                    }
                }

                if ( Candidates.empty() )
                    return false;

                std::ranges::sort( Candidates, {}, []( const Candidate_t &C )
                                   {
                                       return std::tuple{ -C.iSaved, C.Joined.Caps.size(), C.iA, C.iB };
                                   } );

                std::vector<bool> Used( Regions.size() );

                for ( auto &C : Candidates )
                {
                    if ( Used[C.iA] || Used[C.iB] )
                        continue;

                    Used[C.iA] = Used[C.iB] = true;

                    for ( const auto iT : Regions[C.iB].Triangles )
                        Owners[iT] = C.iA;

                    Regions[C.iA] = std::move( C.Joined );
                    Regions[C.iB] = {};
                }

                return true;
            }

            TextureProjection_t Texture( Vec3 vecDirection, Vec3 vecNormal ) const
            {
                const auto Face = std::ranges::max_element( m_Source.Faces(), {}, [&]( const BrushFace_t &Candidate )
                                                            {
                                                                return Dot( Candidate.Plane.vecNormal, vecDirection );
                                                            } );

                return ProjectTexture( Face->Texture, vecNormal );
            }

            unsigned SideMask( Index iFrom, Index iTo ) const
            {
                const auto vecA = m_Points[iFrom];
                const auto vecB = m_Points[iTo];
                const double dblScale = std::max( { 1.0, std::abs( vecA.dblX ), std::abs( vecA.dblY ), std::abs( vecB.dblX ), std::abs( vecB.dblY ) } );

                return BoundaryMask( m_Perimeter, { vecA.dblX, vecA.dblY }, { vecB.dblX, vecB.dblY }, 64 * std::numeric_limits<double>::epsilon() * dblScale );
            }

            std::optional<CBrush> MakeBrush( const Region_t &Panel ) const
            {
                const auto &[vecLo, vecHi] = m_Patch.Bounds;
                std::vector<FacePlane_t> Planes;
                Planes.reserve( Panel.FaceCount() );
                const Vec3 vecDown{ 0, 0, -1 };
                Planes.push_back( { { vecDown, -vecLo.dblZ }, Texture( vecDown, vecDown ) } );

                for ( const auto iID : Panel.Caps )
                {
                    const auto &Cap = m_Caps[iID];
                    const Vec3 vecNormal{ -Cap.dblDx * m_Patch.iCells / ( vecHi.dblX - vecLo.dblX ), -Cap.dblDy * m_Patch.iCells / ( vecHi.dblY - vecLo.dblY ), 1 };
                    Planes.push_back( { { vecNormal, Dot( vecNormal, { vecLo.dblX, vecLo.dblY, Cap.dblOffset } ) }, Texture( { 0, 0, 1 }, vecNormal ) } );
                }

                for ( Index iLoopIndex = 0; iLoopIndex < Panel.Outline.size(); ++iLoopIndex )
                {
                    const auto vecA = m_Points[Panel.Outline[iLoopIndex]];
                    const auto vecB = m_Points[Panel.Outline[( iLoopIndex + 1 ) % Panel.Outline.size()]];
                    const Vec3 vecNormal{ vecB.dblY - vecA.dblY, vecA.dblX - vecB.dblX, 0 };
                    const auto iMask = SideMask( Panel.Outline[iLoopIndex], Panel.Outline[( iLoopIndex + 1 ) % Panel.Outline.size()] );
                    const auto vecDirection = std::has_single_bit( iMask ) ? DIRECTIONS[std::countr_zero( iMask )] : vecNormal;
                    Planes.push_back( { { vecNormal, Dot( vecNormal, vecA ) }, iMask ? Texture( vecDirection, vecNormal ) : TerrainSplitTexture( vecNormal ) } );
                }

                return CBrush::FromPlanes( Planes );
            }

            const TerrainPatch_t &m_Patch;
            const CBrush &m_Source;
            std::vector<Vec3> m_Points;
            std::vector<TerrainTriangle> m_Triangles;
            std::vector<BoundaryEdge_t> m_Perimeter;
            std::vector<double> m_Areas;
            std::vector<Cap_t> m_Caps;
            Indices m_TriangleCaps;
            std::vector<std::pair<Index, Index>> m_Neighbors;
            double m_dblTolerance{};
        };
    }

    std::vector<Vec3> TerrainVertices( const TerrainPatch_t &Patch )
    {
        if ( !Valid( Patch ) )
            return {};

        std::vector<Vec3> Points;
        Points.reserve( Patch.Heights.size() );

        for ( Index iLoopIndex = 0; iLoopIndex < Patch.Heights.size(); ++iLoopIndex )
        {
            const auto vecXY = Position( Patch, iLoopIndex );
            Points.push_back( { vecXY.dblX, vecXY.dblY, Patch.Heights[iLoopIndex] } );
        }

        return Points;
    }

    std::vector<TerrainTriangle> TerrainTriangles( const TerrainPatch_t &Patch )
    {
        if ( !Valid( Patch ) )
            return {};

        const Index iStride = static_cast<Index>( Patch.iCells + 1 );
        std::vector<TerrainTriangle> Triangles;
        Triangles.reserve( 2 * Patch.iCells * Patch.iCells );

        for ( int iY = 0; iY < Patch.iCells; ++iY )
        {
            for ( int iX = 0; iX < Patch.iCells; ++iX )
            {
                const Index iA = iY * iStride + iX;
                const Index iB = iA + 1;
                const Index iD = iA + iStride;
                const Index iC = iD + 1;

                if ( ( iX + iY ) % 2 == 0 )
                {
                    Triangles.push_back( { iA, iB, iC } );
                    Triangles.push_back( { iA, iC, iD } );
                }
                else
                {
                    Triangles.push_back( { iA, iB, iD } );
                    Triangles.push_back( { iB, iC, iD } );
                }
            }
        }

        return Triangles;
    }

    std::optional<std::vector<CBrush>> BuildTerrainBrushes( const TerrainPatch_t &Patch, const CBrush &SourceValue )
    {
        if ( !Patch.Surface.empty() )
            return BuildSurfaceTerrain( Patch, SourceValue );

        if ( !Valid( Patch ) || SourceValue.Faces().empty() )
            return {};

        return CTerrainMesh( Patch, SourceValue ).Brushes();
    }

    TextureProjection_t TerrainSplitTexture( Vec3 vecNormal )
    {
        auto Texture = TextureProjection_t::ForNormal( vecNormal );
        Texture.strName = "SOLIDHINT";

        return Texture;
    }

    std::optional<TextureProjection_t> TerrainSourceProjection( Vec3 vecLogicalNormal, std::span<const BrushFace_t *const> Faces, bool bSurface )
    {
        if ( Faces.empty() )
            return {};

        auto Fallback = Faces.front()->Texture;
        const auto Axes = TextureProjection_t::ForNormal( vecLogicalNormal );
        Fallback.vecUAxis = Axes.vecUAxis;
        Fallback.vecVAxis = Axes.vecVAxis;
        std::vector<const TextureProjection_t *> Candidates;

        for ( const BrushFace_t *pFace : Faces )
        {
            const auto &Texture = pFace->Texture;
            const auto Defaults = TextureProjection_t::ForNormal( pFace->Plane.vecNormal );

            if ( Texture.vecUAxis != Defaults.vecUAxis || Texture.vecVAxis != Defaults.vecVAxis )
            {
                Candidates = { &Texture };

                break;
            }

            if ( std::ranges::none_of( Candidates, [&]( const TextureProjection_t *pP )
                                       {
                                           return pP->vecUAxis == Texture.vecUAxis && pP->vecVAxis == Texture.vecVAxis;
                                       } ) )
                Candidates.push_back( &Texture );
        }

        Candidates.push_back( &Fallback );

        for ( const TextureProjection_t *pTexture : Candidates )
        {
            if ( ( bSurface || pTexture->ValidForNormal( vecLogicalNormal ) ) && std::ranges::all_of( Faces, [&]( const BrushFace_t *pFace )
                                                                                                      {
                                                                                                          return ProjectTexture( *pTexture, pFace->Plane.vecNormal ) == pFace->Texture;
                                                                                                      } ) )
                return *pTexture;
        }

        return {};
    }

    std::optional<Vec3> TerrainBoundaryDirection( const TerrainPatch_t &Patch, const CBrush &Brush, const BrushFace_t &Face )
    {
        if ( Patch.iCells < 1 || Patch.iCells > MAX_TERRAIN_CELLS || Face.Winding.empty() || std::abs( Face.Plane.vecNormal.dblZ ) > 1e-8 )
            return {};

        const Index iStride = Patch.iCells + 1;

        if ( !Patch.Positions.empty() && Patch.Positions.size() != iStride * iStride )
            return {};

        const Vec3 vecTangent{ -Face.Plane.vecNormal.dblY, Face.Plane.vecNormal.dblX, 0 };
        const auto [Min, Max] = std::ranges::minmax_element( Face.Winding, {}, [&]( Index iLoopIndex )
                                                             {
                                                                 return Dot( vecTangent, Brush.Vertices()[iLoopIndex] );
                                                             } );

        const auto vecA = Brush.Vertices()[*Min];
        const auto vecB = Brush.Vertices()[*Max];
        const auto iMask = BoundaryMask( BoundaryEdges( Patch ), { vecA.dblX, vecA.dblY }, { vecB.dblX, vecB.dblY }, 0.002 );

        if ( std::has_single_bit( iMask ) )
            return DIRECTIONS[std::countr_zero( iMask )];

        return {};
    }
}
