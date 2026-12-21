#include "terrain_sewing.h"
#include "terrain_topology.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <numeric>
#include <set>

namespace claw
{
    namespace
    {
        using Index = std::size_t;
        using Indices = std::vector<Index>;
        constexpr double SEAM_TOLERANCE = 0.002;
        constexpr std::array FACES{ TerrainFace::Top, TerrainFace::Bottom, TerrainFace::West, TerrainFace::East,
                                    TerrainFace::South, TerrainFace::North };

        struct Grid_t
        {
            Indices Vertices;
            std::vector<Indices> Borders;
        };

        struct Lattice_t
        {
            std::vector<Vec3> Points;
            std::array<Grid_t, 6> Grids;
            Bounds_t Bounds;
            Index iOffset{};
        };

        Lattice_t Lattice( const TerrainPatch_t &Patch, Index iOffset )
        {
            Lattice_t Out;
            Out.Points = TerrainSurfaceVertices( Patch );
            Out.iOffset = iOffset;

            if ( Out.Points.empty() )
                return Out;

            const auto fnExtent = [&]( auto pCoordinate )
            {
                const auto [Low, High] = std::ranges::minmax_element( Out.Points, {}, pCoordinate );

                return std::pair{ ( *Low ).*pCoordinate, ( *High ).*pCoordinate };
            };

            const auto [dblX0, dblX1] = fnExtent( &Vec3::dblX );
            const auto [dblY0, dblY1] = fnExtent( &Vec3::dblY );
            const auto [dblZ0, dblZ1] = fnExtent( &Vec3::dblZ );
            Out.Bounds = { { dblX0, dblY0, dblZ0 }, { dblX1, dblY1, dblZ1 } };
            const Index iStride = Patch.iCells + 1;

            for ( auto Face : FACES )
            {
                auto &Grid = Out.Grids[static_cast<Index>( Face )];
                Grid.Vertices = TerrainFaceGridIndices( Patch, Face );

                if ( !Patch.Borders.empty() )
                {
                    const auto &Border = Patch.Borders[static_cast<Index>( Face )];

                    for ( Index i = 0; i < Border.size(); i += Patch.iCells )
                    {
                        auto &Edge = Grid.Borders.emplace_back();

                        for ( Index j = 0; j < iStride; ++j )
                            Edge.push_back( Border[( i + j ) % Border.size()] );

                        if ( Edge.front() > Edge.back() )
                            std::ranges::reverse( Edge );
                    }

                    continue;
                }

                Grid.Borders.resize( 4 );

                for ( Index iThirdIndex = 0; iThirdIndex < iStride; ++iThirdIndex )
                {
                    Grid.Borders[0].push_back( Grid.Vertices[iThirdIndex] );
                    Grid.Borders[1].push_back( Grid.Vertices[iThirdIndex * iStride + iStride - 1] );
                    Grid.Borders[2].push_back( Grid.Vertices[( iStride - 1 ) * iStride + iThirdIndex] );
                    Grid.Borders[3].push_back( Grid.Vertices[iThirdIndex * iStride] );
                }
            }

            return Out;
        }

        double CommonDepth( Bounds_t A, Bounds_t B )
        {
            return std::min( { std::min( A.vecMaxs.dblX, B.vecMaxs.dblX ) - std::max( A.vecMins.dblX, B.vecMins.dblX ),
                               std::min( A.vecMaxs.dblY, B.vecMaxs.dblY ) - std::max( A.vecMins.dblY, B.vecMins.dblY ),
                               std::min( A.vecMaxs.dblZ, B.vecMaxs.dblZ ) - std::max( A.vecMins.dblZ, B.vecMins.dblZ ) } );
        }

        std::vector<Vec3> Edges( const CBrush &Brush )
        {
            std::set<std::pair<Index, Index>> Seen;
            std::vector<Vec3> Directions;

            for ( const auto &Face : Brush.Faces() )
            {
                for ( Index iLoopIndex = 0; iLoopIndex < Face.Winding.size(); ++iLoopIndex )
                {
                    const auto [iA, iB] = std::minmax( Face.Winding[iLoopIndex], Face.Winding[( iLoopIndex + 1 ) % Face.Winding.size()] );

                    if ( Seen.emplace( iA, iB ).second )
                    {
                        const auto vecEdge = Brush.Vertices()[iB] - Brush.Vertices()[iA];
                        const double dblLength = std::sqrt( Dot( vecEdge, vecEdge ) );

                        if ( dblLength > 0 )
                            Directions.push_back( vecEdge * ( 1 / dblLength ) );
                    }
                }
            }

            return Directions;
        }

        bool SolidsOverlap( const CBrush &A, const CBrush &B )
        {
            if ( CommonDepth( A.Bounds(), B.Bounds() ) <= SEAM_TOLERANCE )
                return false;

            const auto fnSeparate = [&]( Vec3 vecAxis )
            {
                const auto fnProject = [&]( Vec3 vecP )
                {
                    return Dot( vecP, vecAxis );
                };

                const auto [Amin, Amax] = std::ranges::minmax_element( A.Vertices(), {}, fnProject );
                const auto [Bmin, Bmax] = std::ranges::minmax_element( B.Vertices(), {}, fnProject );
                const double dblOverlap = std::min( fnProject( *Amax ), fnProject( *Bmax ) ) - std::max( fnProject( *Amin ), fnProject( *Bmin ) );

                return dblOverlap <= SEAM_TOLERANCE * std::sqrt( Dot( vecAxis, vecAxis ) );
            };

            for ( const auto &Face : A.Faces() )
                if ( fnSeparate( Face.Plane.vecNormal ) )
                    return false;

            for ( const auto &Face : B.Faces() )
                if ( fnSeparate( Face.Plane.vecNormal ) )
                    return false;

            const auto EdgesA = Edges( A );
            const auto EdgesB = Edges( B );

            for ( const auto vecEa : EdgesA )
                for ( const auto vecEb : EdgesB )
                {
                    const auto vecAxis = Cross( vecEa, vecEb );

                    if ( Dot( vecAxis, vecAxis ) > 1e-20 && fnSeparate( vecAxis ) )
                        return false;
                }

            return true;
        }

        bool PatchesOverlap( const TerrainSewPatch_t &A, const TerrainSewPatch_t &B )
        {
            if ( A.Solids.empty() || B.Solids.empty() )
                return true;

            for ( const auto *pFirst : A.Solids )
                for ( const auto *pSecond : B.Solids )
                    if ( !pFirst || !pSecond || SolidsOverlap( *pFirst, *pSecond ) )
                        return true;

            return false;
        }

        void Weld( const Lattice_t &A, const Lattice_t &B, TerrainFace Face, CTerrainComponents &Seams )
        {
            const auto fnMatch = [&]( const Indices &Left, const Indices &Right, bool bReverse )
            {
                if ( Left.size() != Right.size() )
                    return false;

                const auto fnIndex = [&]( Index iLoopIndex )
                {
                    return Right[bReverse ? Right.size() - 1 - iLoopIndex : iLoopIndex];
                };

                for ( Index iLoopIndex = 0; iLoopIndex < Left.size(); ++iLoopIndex )
                {
                    const auto vecD = A.Points[Left[iLoopIndex]] - B.Points[fnIndex( iLoopIndex )];

                    if ( std::max( { std::abs( vecD.dblX ), std::abs( vecD.dblY ), std::abs( vecD.dblZ ) } ) > SEAM_TOLERANCE )
                        return false;
                }

                for ( Index iLoopIndex = 0; iLoopIndex < Left.size(); ++iLoopIndex )
                    Seams.Join( A.iOffset + Left[iLoopIndex], B.iOffset + fnIndex( iLoopIndex ) );

                return true;
            };

            for ( Index iSide = 0; iSide < FACES.size(); ++iSide )
            {
                const auto &Left = A.Grids[iSide];
                const auto &Right = B.Grids[iSide ^ 1];

                if ( fnMatch( Left.Vertices, Right.Vertices, false ) )
                    continue;

                const auto &ActiveA = A.Grids[static_cast<Index>( Face )].Borders;
                const auto &ActiveB = B.Grids[static_cast<Index>( Face )].Borders;

                for ( const auto &EdgeValue : Left.Borders )
                {
                    if ( std::ranges::find( ActiveA, EdgeValue ) == ActiveA.end() )
                        continue;

                    for ( const auto &Other : Right.Borders )
                    {
                        if ( std::ranges::find( ActiveB, Other ) == ActiveB.end() )
                            continue;

                        if ( !fnMatch( EdgeValue, Other, false ) )
                            fnMatch( EdgeValue, Other, true );
                    }
                }
            }
        }

        void WeldNeighbors( std::span<const TerrainSewPatch_t> Patches, const std::vector<Lattice_t> &Grids,
                            TerrainFace Face, CTerrainComponents &Seams )
        {
            Indices Order( Grids.size() );
            std::iota( Order.begin(), Order.end(), Index{} );
            std::ranges::sort( Order, {}, [&]( Index iLoopIndex )
                               {
                                   return Grids[iLoopIndex].Bounds.vecMins.dblX;
                               } );

            std::vector<bool> Isolated( Grids.size() );
            std::vector<std::pair<Index, Index>> Adjacent;

            for ( Index iLoopIndex = 0; iLoopIndex < Order.size(); ++iLoopIndex )
            {
                const Index iA = Order[iLoopIndex];

                for ( Index iInnerIndex = iLoopIndex + 1; iInnerIndex < Order.size(); ++iInnerIndex )
                {
                    const Index iB = Order[iInnerIndex];

                    if ( Grids[iB].Bounds.vecMins.dblX > Grids[iA].Bounds.vecMaxs.dblX + SEAM_TOLERANCE )
                        break;

                    const double dblDepth = CommonDepth( Grids[iA].Bounds, Grids[iB].Bounds );

                    if ( dblDepth < -SEAM_TOLERANCE )
                        continue;

                    if ( dblDepth > SEAM_TOLERANCE && PatchesOverlap( Patches[iA], Patches[iB] ) )
                    {
                        Isolated[iA] = Isolated[iB] = true;
                    }
                    else
                    {
                        Adjacent.emplace_back( iA, iB );
                    }
                }
            }

            for ( const auto &[iA, iB] : Adjacent )
                if ( !Isolated[iA] && !Isolated[iB] )
                    Weld( Grids[iA], Grids[iB], Face, Seams );
        }
    }

    TerrainBrushDomain_t BuildTerrainBrushDomain( std::span<const TerrainSewPatch_t> Patches, TerrainFace Face, bool bSew )
    {
        TerrainBrushDomain_t Domain;
        Domain.Face = Face;
        Domain.vecNormal = TerrainFaceNormal( Face );

        if ( Patches.empty() )
            return Domain;

        std::vector<Lattice_t> Grids;
        Index nCount = 0;

        for ( const auto &Entry : Patches )
        {
            if ( !Entry.pPatch )
                return {};

            auto &Grid = Grids.emplace_back( Lattice( *Entry.pPatch, nCount ) );

            if ( Grid.Points.empty() )
                return {};

            nCount += Grid.Points.size();
        }

        if ( !Patches.front().pPatch->Surface.empty() )
        {
            const auto &Points = Grids.front().Points;
            Vec3 vecArea{};

            for ( const auto &[iA, iB, iC] : TerrainSurfaceTriangles( *Patches.front().pPatch, Face ) )
                vecArea = vecArea + Cross( Points[iB] - Points[iA], Points[iC] - Points[iA] );

            if ( const auto Normal = Plane_t{ vecArea, 0 }.Unit() )
                Domain.vecNormal = Normal->vecNormal;
        }

        CTerrainComponents Seams( nCount );
        CTerrainComponents FacesJoined( Grids.size() );

        if ( bSew )
            WeldNeighbors( Patches, Grids, Face, Seams );

        Indices Compact( nCount, nCount );
        std::map<Indices, Index> BorderOwners;

        for ( Index iLoopIndex = 0; iLoopIndex < Grids.size(); ++iLoopIndex )
        {
            const auto &Grid = Grids[iLoopIndex];
            auto &Nodes = Domain.Nodes.emplace_back();
            Nodes.reserve( Grid.Points.size() );

            for ( Index iInnerIndex = 0; iInnerIndex < Grid.Points.size(); ++iInnerIndex )
            {
                auto &iID = Compact[Seams.Root( Grid.iOffset + iInnerIndex )];

                if ( iID == nCount )
                {
                    iID = Domain.Points.size();
                    Domain.Points.push_back( Grid.Points[iInnerIndex] );
                }

                Nodes.push_back( iID );
            }

            for ( const auto &Border : Grid.Grids[static_cast<Index>( Face )].Borders )
            {
                Indices IDs;

                for ( Index iInnerIndex : Border )
                    IDs.push_back( Nodes[iInnerIndex] );

                if ( IDs.front() > IDs.back() )
                    std::ranges::reverse( IDs );

                const auto [It, bInserted] = BorderOwners.emplace( std::move( IDs ), iLoopIndex );

                if ( !bInserted )
                    FacesJoined.Join( iLoopIndex, It->second );
            }
        }

        Domain.Neighbors.resize( Domain.Points.size() );

        for ( Index iLoopIndex = 0; iLoopIndex < Grids.size(); ++iLoopIndex )
        {
            if ( FacesJoined.Root( iLoopIndex ) != FacesJoined.Root( 0 ) )
                continue;

            for ( const auto &Tri : TerrainSurfaceTriangles( *Patches[iLoopIndex].pPatch, Face ) )
            {
                for ( Index iThirdIndex = 0; iThirdIndex < 3; ++iThirdIndex )
                {
                    auto iA = Domain.Nodes[iLoopIndex][Tri[iThirdIndex]];
                    auto iB = Domain.Nodes[iLoopIndex][Tri[( iThirdIndex + 1 ) % 3]];
                    Domain.Neighbors[iA].push_back( iB );
                    Domain.Neighbors[iB].push_back( iA );
                }
            }
        }

        for ( Index iLoopIndex = 0; iLoopIndex < Domain.Neighbors.size(); ++iLoopIndex )
        {
            auto &Connected = Domain.Neighbors[iLoopIndex];

            if ( Connected.empty() )
                continue;

            std::ranges::sort( Connected );
            Connected.erase( std::unique( Connected.begin(), Connected.end() ), Connected.end() );
            Domain.FaceNodes.push_back( iLoopIndex );
        }

        return Domain;
    }

    std::vector<std::pair<Index, double>> TerrainBrushFootprint( const TerrainBrushDomain_t &Domain, Index iCenter, double dblRadius )
    {
        if ( iCenter >= Domain.Points.size() || Domain.Neighbors[iCenter].empty() || !std::isfinite( dblRadius ) || dblRadius < 0 )
            return {};

        std::vector<std::pair<Index, double>> Affected{ { iCenter, 1.0 } };

        if ( dblRadius == 0 )
            return Affected;

        const auto vecNormal = Domain.vecNormal;
        std::vector<bool> Visited( Domain.Points.size() );
        Visited[iCenter] = true;

        for ( Index iLoopIndex = 0; iLoopIndex < Affected.size(); ++iLoopIndex )
        {
            for ( Index iOther : Domain.Neighbors[Affected[iLoopIndex].first] )
            {
                if ( Visited[iOther] )
                    continue;

                Visited[iOther] = true;
                const auto vecDelta = Domain.Points[iOther] - Domain.Points[iCenter];
                const auto vecPlanar = vecDelta - vecNormal * Dot( vecNormal, vecDelta );
                const double dblFraction = std::sqrt( Dot( vecPlanar, vecPlanar ) ) / dblRadius;

                if ( dblFraction >= 1 )
                    continue;

                const double dblWeight = ( 1 - dblFraction ) * ( 1 - dblFraction ) * ( 1 + 2 * dblFraction );
                Affected.emplace_back( iOther, dblWeight );
            }
        }

        return Affected;
    }
}
