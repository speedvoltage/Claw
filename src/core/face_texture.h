#pragma once

#include "geometry.h"

#include <functional>

namespace claw
{
    struct TextureFace_t
    {
        std::reference_wrapper<const CBrush> Brush;
        std::size_t iIndex;
    };

    enum class TextureAlignment
    {
        World,
        Face
    };
    enum class TextureJustify
    {
        Left,
        Right,
        Top,
        Bottom,
        Center
    };

    std::optional<TextureProjection_t> AlignFaceTexture( const TextureProjection_t &ProjectionValue, Vec3 vecNormal,
                                                         TextureAlignment Alignment );
    bool IsFaceTextureAligned( const TextureProjection_t &ProjectionValue, Vec3 vecNormal, TextureAlignment Alignment );
    std::optional<TextureProjection_t> RotateFaceTexture( const TextureProjection_t &ProjectionValue, Vec3 vecNormal,
                                                          double dblAngleDegrees );
    std::optional<TextureProjection_t> ProjectFaceTextureFromView( const TextureProjection_t &ProjectionValue, Vec3 vecNormal,
                                                                   Vec3 vecOrigin, Vec3 vecRight, Vec3 vecDown );
    std::optional<TextureProjection_t> FitFaceTexture( const TextureProjection_t &ProjectionValue,
                                                       TextureFace_t Target, std::span<const TextureFace_t> Extent,
                                                       Vec2_t vecTextureSize );
    std::optional<TextureProjection_t> JustifyFaceTexture( const TextureProjection_t &ProjectionValue,
                                                           TextureFace_t Target, std::span<const TextureFace_t> Extent,
                                                           Vec2_t vecTextureSize,
                                                           TextureJustify Justification );
    std::optional<TextureProjection_t> TransferFaceTexture( TextureFace_t SourceValue, TextureFace_t Target );
}
