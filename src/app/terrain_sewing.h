#pragma once

#include "core/terrain.h"

#include <utility>

namespace claw
{
    struct TerrainSewPatch_t
    {
        const TerrainPatch_t *pPatch{};
        std::vector<const CBrush *> Solids;
    };

    struct TerrainBrushDomain_t
    {
        TerrainFace Face = TerrainFace::Top;
        Vec3 vecNormal{ 0, 0, 1 };
        std::vector<Vec3> Points;
        std::vector<std::vector<std::size_t>> Nodes;
        std::vector<std::vector<std::size_t>> Neighbors;
        std::vector<std::size_t> FaceNodes;
    };

    TerrainBrushDomain_t BuildTerrainBrushDomain( std::span<const TerrainSewPatch_t> Patches, TerrainFace Face, bool bSew );
    std::vector<std::pair<std::size_t, double>> TerrainBrushFootprint( const TerrainBrushDomain_t &Domain,
                                                                       std::size_t iCenter, double dblRadius );
}
