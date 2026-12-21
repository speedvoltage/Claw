#pragma once

#include "brush_cuts.h"

namespace claw
{
    struct MappedVertex_t
    {
        Vec3 vecPosition;
        std::optional<std::size_t> SourceValue;
    };

    std::optional<BrushFragment_t> ReshapeBrush( const CBrush &Brush, std::span<const MappedVertex_t> Vertices, bool bLockUV = false );
    std::optional<BrushFragment_t> MergeBrushes( std::span<const CBrush *const> Brushes );
    std::optional<CBrush> SnapPrimitiveVertices( const CBrush &Brush );
    Vec3 SnapPrimitivePoint( Vec3 vecPoint );
    std::optional<CBrush> ConvexBrushFromPoints( std::span<const Vec3> Vertices, std::string_view strMaterial );
}
