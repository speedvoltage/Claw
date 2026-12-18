#pragma once
#include "brush_vertices.h"

namespace pble
{
    enum class FaceOperation
    {
        Add,
        Extend,
        Resize,
        Inset,
        Panel,
        Rotate
    };

    struct FaceConstruction_t
    {
        FaceOperation Operation = FaceOperation::Add;
        double dblDistance = 32;
        double dblBorder = 8;
        double dblAngle = 15;
        std::optional<Vec3> Axis;
        Vec3 vecPivot;
        bool bTextureLock{};
    };

    std::optional<BrushTransform_t> RotationAboutAxis( Vec3 vecAxis, double dblDegrees, Vec3 vecPivot );
    BrushFragment_t OriginalFragment( const CBrush &Brush );
    std::optional<std::vector<BrushFragment_t>> ConstructFaces( const CBrush &Source, std::span<const std::size_t> Faces, const FaceConstruction_t &Settings );
}
