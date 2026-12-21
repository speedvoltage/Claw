#pragma once

#include "geometry.h"

#include <array>

namespace claw
{
    struct TerrainPatch_t
    {
        Bounds_t Bounds;
        int iCells = 4;
        std::vector<double> Heights;
        std::vector<Vec2_t> Positions{};
        std::vector<Vec3> Surface{};
        std::vector<std::vector<std::size_t>> Borders{};
        std::vector<TextureProjection_t> SurfaceTextures{};

        bool operator==( const TerrainPatch_t & ) const = default;
    };

    inline constexpr int MAX_TERRAIN_CELLS = 16;
    using TerrainTriangle = std::array<std::size_t, 3>;
    enum class TerrainFace
    {
        Top,
        Bottom,
        West,
        East,
        South,
        North
    };

    Vec3 TerrainFaceNormal( TerrainFace Face );
    std::size_t TerrainSurfaceSize( int iCells, const std::vector<std::vector<std::size_t>> &Borders );
    std::array<std::size_t, 6> InitializeTerrainSurface( TerrainPatch_t &Patch, const CBrush &Brush );
    std::vector<Vec3> TerrainSurfaceVertices( const TerrainPatch_t &Patch );
    std::vector<TerrainTriangle> TerrainSurfaceTriangles( const TerrainPatch_t &Patch, TerrainFace Face );

    std::vector<Vec3> TerrainVertices( const TerrainPatch_t &Patch );
    std::vector<TerrainTriangle> TerrainTriangles( const TerrainPatch_t &Patch );
    std::optional<Vec3> TerrainBoundaryDirection( const TerrainPatch_t &Patch, const CBrush &Brush, const BrushFace_t &Face );
    std::optional<TextureProjection_t> TerrainSourceProjection( Vec3 vecLogicalNormal, std::span<const BrushFace_t *const> Faces, bool bSurface = false );
    std::optional<std::vector<CBrush>> BuildTerrainBrushes( const TerrainPatch_t &Patch, const CBrush &SourceValue );
    TextureProjection_t TerrainSplitTexture( Vec3 vecNormal );
}
