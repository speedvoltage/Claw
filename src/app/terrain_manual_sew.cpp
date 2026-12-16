#include "terrain_manual_sew.h"
#include "terrain_topology.h"

#include <QObject>

#include <algorithm>
#include <array>
#include <cmath>

namespace pble
{
    namespace
    {
        using Index = std::size_t;
        constexpr double TOLERANCE = 0.002;
        constexpr std::array FACES{ TerrainFace::West, TerrainFace::East, TerrainFace::South, TerrainFace::North,
                                    TerrainFace::Bottom, TerrainFace::Top };
        constexpr std::array COORDS{ &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ };

        struct Grid_t
        {
            std::vector<Vec3> Points;
            std::array<std::vector<Index>, 6> Faces;
            std::array<unsigned, 6> Matches{};
            Index iOffset{};
        };

        struct Join_t
        {
            Index iA;
            Index iB;
            Index iSideA;
            Index iSideB;
            Index iFirst;
        };

        std::optional<Join_t> MatchingSide( const std::vector<TerrainTarget_t> &Targets, const std::vector<Grid_t> &Grids,
                                            Index iA, Index iB, Index iAxis )
        {
            const auto nCount = Targets[iA].Patch.iCells;

            if ( Targets[iB].Patch.iCells != nCount )
                return {};

            const auto &BoundsA = Targets[iA].Patch.Bounds;
            const auto &BoundsB = Targets[iB].Patch.Bounds;
            const Vec3 vecSizeA = BoundsA.vecMaxs - BoundsA.vecMins;
            const Vec3 vecSizeB = BoundsB.vecMaxs - BoundsB.vecMins;
            const auto pC = COORDS[iAxis];
            const double dblCenterDelta = ( ( BoundsB.vecMins.*pC - BoundsA.vecMins.*pC ) + ( BoundsB.vecMaxs.*pC - BoundsA.vecMaxs.*pC ) ) * 0.5;

            if ( std::abs( dblCenterDelta ) < 0.5 * std::min( vecSizeA.*pC, vecSizeB.*pC ) )
                return {};

            const Index iSideA = 2 * iAxis + ( dblCenterDelta > 0 );
            const Index iSideB = iSideA ^ 1;
            const auto &IDsA = Grids[iA].Faces[iSideA];
            const auto &IDsB = Grids[iB].Faces[iSideB];

            if ( IDsA.size() != IDsB.size() || IDsA.empty() )
                return {};

            Index iFirst = 0;

            if ( iAxis != 2 && Targets[iA].Patch.Surface.empty() && Targets[iB].Patch.Surface.empty() &&
                 std::abs( BoundsA.vecMins.dblZ - BoundsB.vecMins.dblZ ) > TOLERANCE )
                iFirst = IDsA.size() - ( nCount + 1 );

            for ( Index iD = 0; iD < 3; ++iD )
            {
                const auto pCoord = COORDS[iD];
                const auto dblExtent = std::min( vecSizeA.*pCoord, vecSizeB.*pCoord );
                const double dblLimit = iD == iAxis ? std::min( 64.0, 0.5 * dblExtent / nCount ) : 0.45 * dblExtent;

                for ( Index iInnerIndex = iFirst; iInnerIndex < IDsA.size(); ++iInnerIndex )
                {
                    const auto dblDelta = Grids[iA].Points[IDsA[iInnerIndex]].*pCoord - Grids[iB].Points[IDsB[iInnerIndex]].*pCoord;

                    if ( std::abs( dblDelta ) > dblLimit + TOLERANCE )
                        return {};
                }
            }

            return Join_t{ iA, iB, iSideA, iSideB, iFirst };
        }

        TerrainPatch_t SewnPatch( const TerrainPatch_t &Before, const Grid_t &Grid, const std::vector<Vec3> &Points,
                                  std::span<const unsigned> Joined )
        {
            auto Patch = Before;

            if ( Before.Surface.empty() )
            {
                const auto &Top = Grid.Faces[5];
                bool bLateral = false;

                for ( Index iLoopIndex = 0; iLoopIndex < Top.size(); ++iLoopIndex )
                {
                    const auto iID = Top[iLoopIndex];
                    Patch.Heights[iLoopIndex] = Points[iID].dblZ;
                    bLateral |= Points[iID].dblX != Grid.Points[iID].dblX || Points[iID].dblY != Grid.Points[iID].dblY;
                }

                if ( bLateral )
                {
                    Patch.Positions.clear();

                    for ( auto iID : Top )
                        Patch.Positions.push_back( { Points[iID].dblX, Points[iID].dblY } );
                }

                const auto Implicit = TerrainSurfaceVertices( Patch );
                bool bMatches = Implicit.size() == Points.size();

                for ( Index iLoopIndex = 0; bMatches && iLoopIndex < Points.size(); ++iLoopIndex )
                    if ( Joined[iLoopIndex] > 1 && Dot( Implicit[iLoopIndex] - Points[iLoopIndex], Implicit[iLoopIndex] - Points[iLoopIndex] ) > 1e-16 )
                        bMatches = false;

                if ( bMatches )
                    return Patch;

                Patch = Before;
            }

            Patch.Surface = Points;

            return Patch;
        }
    }

    TerrainManualSewResult_t SewSelectedTerrain( CDocument &Document, const std::vector<TerrainTarget_t> &Targets )
    {
        if ( Targets.size() < 2 )
            return { {}, QObject::tr( "Select at least two complete terrain patches or six-face brushes to sew." ) };

        std::vector<Grid_t> Grids;
        Index nVertexCount = 0;

        for ( const auto &Target : Targets )
        {
            auto &Grid = Grids.emplace_back();
            Grid.Points = TerrainSurfaceVertices( Target.Patch );

            if ( Grid.Points.empty() || Target.Version != Document.Version() )
                return { {}, QObject::tr( "The selected terrain has changed. Select the patches again." ) };

            for ( Index iLoopIndex = 0; iLoopIndex < FACES.size(); ++iLoopIndex )
                Grid.Faces[iLoopIndex] = TerrainFaceGridIndices( Target.Patch, FACES[iLoopIndex] );

            Grid.iOffset = nVertexCount;
            nVertexCount += Grid.Points.size();
        }

        std::vector<Join_t> Candidates;

        for ( Index iA = 0; iA < Grids.size(); ++iA )
        {
            for ( Index iB = iA + 1; iB < Grids.size(); ++iB )
            {
                for ( Index iAxis = 0; iAxis < 3; ++iAxis )
                {
                    if ( const auto Seam = MatchingSide( Targets, Grids, iA, iB, iAxis ) )
                    {
                        ++Grids[iA].Matches[Seam->iSideA];
                        ++Grids[iB].Matches[Seam->iSideB];
                        Candidates.push_back( *Seam );
                    }
                }
            }
        }

        CTerrainComponents Nodes( nVertexCount );
        Index iJoins = 0;

        for ( const auto &[iA, iB, iSideA, iSideB, iFirst] : Candidates )
        {
            if ( Grids[iA].Matches[iSideA] != 1 || Grids[iB].Matches[iSideB] != 1 )
                continue;

            const auto &Left = Grids[iA].Faces[iSideA];
            const auto &Right = Grids[iB].Faces[iSideB];

            for ( Index iInnerIndex = iFirst; iInnerIndex < Left.size(); ++iInnerIndex )
                Nodes.Join( Grids[iA].iOffset + Left[iInnerIndex], Grids[iB].iOffset + Right[iInnerIndex] );

            ++iJoins;
        }

        if ( !iJoins )
            return { {}, QObject::tr( "No unambiguous facing terrain edges were close enough to sew. Check their alignment and subdivisions." ) };

        struct Group_t
        {
            Vec3 vecSum{};
            Vec3 vecLow{};
            Vec3 vecHigh{};
            unsigned nCount{};
        };

        std::vector<Group_t> Groups( nVertexCount );

        for ( const auto &Grid : Grids )
        {
            for ( Index iInnerIndex = 0; iInnerIndex < Grid.Points.size(); ++iInnerIndex )
            {
                auto &Group = Groups[Nodes.Root( Grid.iOffset + iInnerIndex )];
                const auto vecP = Grid.Points[iInnerIndex];

                if ( !Group.nCount )
                    Group.vecLow = Group.vecHigh = vecP;

                for ( const auto pC : COORDS )
                {
                    Group.vecLow.*pC = std::min( Group.vecLow.*pC, vecP.*pC );
                    Group.vecHigh.*pC = std::max( Group.vecHigh.*pC, vecP.*pC );
                }

                Group.vecSum = Group.vecSum + vecP;
                ++Group.nCount;
            }
        }

        std::vector<TerrainPatch_t> DraftsValue( Targets.size() );
        std::vector<std::vector<CBrush>> Generated( Targets.size() );
        std::vector<TerrainStrokePart_t> Parts;

        for ( Index iThirdIndex = 0; iThirdIndex < Grids.size(); ++iThirdIndex )
        {
            const auto &Grid = Grids[iThirdIndex];
            auto Points = Grid.Points;
            std::vector<unsigned> Joined( Points.size() );
            bool bChanged = false;

            for ( Index iInnerIndex = 0; iInnerIndex < Points.size(); ++iInnerIndex )
            {
                const auto &Group = Groups[Nodes.Root( Grid.iOffset + iInnerIndex )];
                Joined[iInnerIndex] = Group.nCount;
                const auto vecSpan = Group.vecHigh - Group.vecLow;

                if ( std::max( { vecSpan.dblX, vecSpan.dblY, vecSpan.dblZ } ) <= TOLERANCE )
                    continue;

                Points[iInnerIndex] = Group.vecSum * ( 1.0 / Group.nCount );
                bChanged |= Points[iInnerIndex] != Grid.Points[iInnerIndex];
            }

            if ( !bChanged )
                continue;

            DraftsValue[iThirdIndex] = SewnPatch( Targets[iThirdIndex].Patch, Grid, Points, Joined );

            if ( DraftsValue[iThirdIndex] == Targets[iThirdIndex].Patch )
                continue;

            auto Mesh = BuildTerrainBrushes( DraftsValue[iThirdIndex], Targets[iThirdIndex].SourceValue );

            if ( !Mesh )
                return { {}, QObject::tr( "Sew would fold or collapse the terrain. Move the edges closer together." ) };

            Generated[iThirdIndex] = std::move( *Mesh );
            Parts.push_back( { Targets[iThirdIndex], DraftsValue[iThirdIndex], Generated[iThirdIndex] } );
        }

        if ( Parts.empty() )
            return { {}, QObject::tr( "The matching terrain edges are already sewn." ) };

        auto Edit = ApplyTerrainStrokes( Document, Parts );

        if ( !Edit )
            return { {}, QObject::tr( "Sew could not rebuild the selected terrain as valid brushes." ) };

        return { std::move( Edit ), iJoins == 1 ? QObject::tr( "Joined one terrain seam." ) : QObject::tr( "Joined %1 terrain seams." ).arg( iJoins ) };
    }
}
