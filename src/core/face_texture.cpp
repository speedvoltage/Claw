#include "face_texture.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <numeric>

namespace claw
{
    namespace
    {
        constexpr double ALIGNMENT_TOLERANCE = 1e-6;
        constexpr double RELATIVE_TOLERANCE = 128 * std::numeric_limits<double>::epsilon();

        double LargestComponent( Vec3 vecValue )
        {
            return std::max( { std::abs( vecValue.dblX ), std::abs( vecValue.dblY ), std::abs( vecValue.dblZ ) } );
        }

        bool Finite( Vec2_t vecValue )
        {
            return std::isfinite( vecValue.dblX ) && std::isfinite( vecValue.dblY );
        }

        std::optional<Vec3> Direction( Vec3 vecValue )
        {
            const double dblScale = LargestComponent( vecValue );

            if ( !IsFinite( vecValue ) || dblScale == 0 )
            {
                return {};
            }

            const Vec3 vecScaled{ vecValue.dblX / dblScale, vecValue.dblY / dblScale, vecValue.dblZ / dblScale };

            return vecScaled * ( 1 / std::sqrt( Dot( vecScaled, vecScaled ) ) );
        }

        Vec3 Rotated( Vec3 vecValue, Vec3 vecAxis, double dblCosine, double dblSine )
        {
            return vecValue * dblCosine + Cross( vecAxis, vecValue ) * dblSine + vecAxis * ( Dot( vecAxis, vecValue ) * ( 1 - dblCosine ) );
        }

        const BrushFace_t *GetFace( TextureFace_t Target )
        {
            const auto &Faces = Target.Brush.get().Faces();

            return Target.iIndex < Faces.size() ? &Faces[Target.iIndex] : nullptr;
        }

        struct TextureBounds_t
        {
            Vec2_t vecAnchor;
            Vec2_t vecMins;
            Vec2_t vecMaxs;
        };

        std::optional<TextureBounds_t> TextureBounds( const TextureProjection_t &ProjectionValue, TextureFace_t Target,
                                                      std::span<const TextureFace_t> Extent )
        {
            const auto *pDestination = GetFace( Target );

            if ( !pDestination || !ProjectionValue.ValidForNormal( pDestination->Plane.vecNormal ) || Extent.empty() )
            {
                return {};
            }

            const auto *pFirst = GetFace( Extent.front() );

            if ( !pFirst )
            {
                return {};
            }

            const Vec3 vecOrigin = Extent.front().Brush.get().Vertices()[pFirst->Winding.front()];
            TextureBounds_t Bounds{ { Dot( ProjectionValue.vecUAxis, vecOrigin ), Dot( ProjectionValue.vecVAxis, vecOrigin ) }, {}, {} };

            if ( !Finite( Bounds.vecAnchor ) )
            {
                return {};
            }

            for ( const auto &Member : Extent )
            {
                const auto *pFace = GetFace( Member );

                if ( !pFace )
                {
                    return {};
                }

                for ( const auto iVertex : pFace->Winding )
                {
                    const Vec3 vecOffset = Member.Brush.get().Vertices()[iVertex] - vecOrigin;
                    const Vec2_t vecPoint{ Dot( ProjectionValue.vecUAxis, vecOffset ), Dot( ProjectionValue.vecVAxis, vecOffset ) };

                    if ( !Finite( vecPoint ) )
                    {
                        return {};
                    }

                    Bounds.vecMins = { std::min( Bounds.vecMins.dblX, vecPoint.dblX ), std::min( Bounds.vecMins.dblY, vecPoint.dblY ) };
                    Bounds.vecMaxs = { std::max( Bounds.vecMaxs.dblX, vecPoint.dblX ), std::max( Bounds.vecMaxs.dblY, vecPoint.dblY ) };
                }
            }

            return Bounds;
        }
    }

    std::optional<TextureProjection_t> AlignFaceTexture( const TextureProjection_t &ProjectionValue, Vec3 vecNormal,
                                                         TextureAlignment Alignment )
    {
        const auto AxisValue = Direction( vecNormal );

        if ( !AxisValue )
        {
            return {};
        }

        const auto World = TextureProjection_t::ForNormal( *AxisValue );
        auto Aligned = ProjectionValue;
        Aligned.vecUAxis = World.vecUAxis;
        Aligned.vecVAxis = World.vecVAxis;
        Aligned.dblRotation = 0;

        if ( Alignment == TextureAlignment::Face )
        {
            const auto Horizontal = Direction( World.vecUAxis - *AxisValue * Dot( World.vecUAxis, *AxisValue ) );

            if ( !Horizontal )
            {
                return {};
            }

            const auto vecVertical = Cross( *AxisValue, *Horizontal );
            Aligned.vecUAxis = *Horizontal;
            Aligned.vecVAxis = Dot( vecVertical, World.vecVAxis ) < 0 ? vecVertical * -1 : vecVertical;
        }

        return RotateFaceTexture( Aligned, *AxisValue, ProjectionValue.dblRotation );
    }

    bool IsFaceTextureAligned( const TextureProjection_t &ProjectionValue, Vec3 vecNormal, TextureAlignment Alignment )
    {
        const auto Aligned = AlignFaceTexture( ProjectionValue, vecNormal, Alignment );
        const auto U = Direction( ProjectionValue.vecUAxis );
        const auto V = Direction( ProjectionValue.vecVAxis );

        return Aligned && U && V && LargestComponent( *U - Aligned->vecUAxis ) <= ALIGNMENT_TOLERANCE && LargestComponent( *V - Aligned->vecVAxis ) <= ALIGNMENT_TOLERANCE;
    }

    std::optional<TextureProjection_t> RotateFaceTexture( const TextureProjection_t &ProjectionValue, Vec3 vecNormal,
                                                          double dblAngleDegrees )
    {
        const auto AxisValue = Direction( vecNormal );

        if ( !AxisValue || !std::isfinite( dblAngleDegrees ) || !std::isfinite( ProjectionValue.dblRotation ) )
        {
            return {};
        }

        const double dblBefore = std::remainder( ProjectionValue.dblRotation, 360.0 );
        const double dblAfter = std::remainder( dblAngleDegrees, 360.0 );
        const double dblDelta = std::remainder( dblAfter - dblBefore, 360.0 );
        auto ResultValue = ProjectionValue;

        if ( dblDelta != 0 )
        {
            const double dblRadians = dblDelta * ( std::numbers::pi / 180 );
            const double dblCosine = std::cos( dblRadians );
            const double dblSine = std::sin( dblRadians );
            ResultValue.vecUAxis = Rotated( ResultValue.vecUAxis, *AxisValue, dblCosine, dblSine );
            ResultValue.vecVAxis = Rotated( ResultValue.vecVAxis, *AxisValue, dblCosine, dblSine );
        }

        ResultValue.dblRotation = dblAngleDegrees;

        if ( !ResultValue.ValidForNormal( *AxisValue ) )
        {
            return {};
        }

        return ResultValue;
    }

    std::optional<TextureProjection_t> ProjectFaceTextureFromView( const TextureProjection_t &ProjectionValue, Vec3 vecNormal,
                                                                   Vec3 vecOrigin, Vec3 vecRight, Vec3 vecDown )
    {
        const auto U = Direction( vecRight );
        const auto V = Direction( vecDown );
        const auto AxisValue = Direction( vecNormal );

        if ( !U || !V || !AxisValue || !IsFinite( vecOrigin ) || std::abs( Dot( *AxisValue, Cross( *U, *V ) ) ) <= RELATIVE_TOLERANCE )
        {
            return {};
        }

        auto ResultValue = ProjectionValue;
        ResultValue.vecUAxis = *U;
        ResultValue.vecVAxis = *V;
        ResultValue.vecScale = { 1, 1 };
        ResultValue.dblRotation = 0;
        ResultValue.vecOffset.dblX -= Dot( *U, vecOrigin );
        ResultValue.vecOffset.dblY -= Dot( *V, vecOrigin );

        if ( !ResultValue.ValidForNormal( *AxisValue ) )
        {
            return {};
        }

        return ResultValue;
    }

    std::optional<TextureProjection_t> FitFaceTexture( const TextureProjection_t &ProjectionValue,
                                                       TextureFace_t Target, std::span<const TextureFace_t> Extent,
                                                       Vec2_t vecTextureSize )
    {
        const auto Bounds = TextureBounds( ProjectionValue, Target, Extent );

        if ( !Bounds || !Finite( vecTextureSize ) || vecTextureSize.dblX <= 0 || vecTextureSize.dblY <= 0 )
        {
            return {};
        }

        auto ResultValue = ProjectionValue;
        ResultValue.vecScale = { std::copysign( ( Bounds->vecMaxs.dblX - Bounds->vecMins.dblX ) / vecTextureSize.dblX, ProjectionValue.vecScale.dblX ),
                                 std::copysign( ( Bounds->vecMaxs.dblY - Bounds->vecMins.dblY ) / vecTextureSize.dblY, ProjectionValue.vecScale.dblY ) };

        if ( !Finite( ResultValue.vecScale ) || ResultValue.vecScale.dblX == 0 || ResultValue.vecScale.dblY == 0 )
        {
            return {};
        }

        const double dblStartU = ResultValue.vecScale.dblX > 0 ? Bounds->vecMins.dblX : Bounds->vecMaxs.dblX;
        const double dblStartV = ResultValue.vecScale.dblY > 0 ? Bounds->vecMins.dblY : Bounds->vecMaxs.dblY;
        ResultValue.vecOffset = { -( Bounds->vecAnchor.dblX + dblStartU ) / ResultValue.vecScale.dblX,
                                  -( Bounds->vecAnchor.dblY + dblStartV ) / ResultValue.vecScale.dblY };

        if ( !Finite( ResultValue.vecOffset ) )
        {
            return {};
        }

        return ResultValue;
    }

    std::optional<TextureProjection_t> JustifyFaceTexture( const TextureProjection_t &ProjectionValue,
                                                           TextureFace_t Target, std::span<const TextureFace_t> Extent,
                                                           Vec2_t vecTextureSize,
                                                           TextureJustify Justification )
    {
        const auto Bounds = TextureBounds( ProjectionValue, Target, Extent );

        if ( !Bounds || !Finite( vecTextureSize ) || vecTextureSize.dblX <= 0 || vecTextureSize.dblY <= 0 )
        {
            return {};
        }

        const double dblLoU = ProjectionValue.vecScale.dblX > 0 ? Bounds->vecMins.dblX : Bounds->vecMaxs.dblX;
        const double dblHiU = ProjectionValue.vecScale.dblX > 0 ? Bounds->vecMaxs.dblX : Bounds->vecMins.dblX;
        const double dblLoV = ProjectionValue.vecScale.dblY > 0 ? Bounds->vecMins.dblY : Bounds->vecMaxs.dblY;
        const double dblHiV = ProjectionValue.vecScale.dblY > 0 ? Bounds->vecMaxs.dblY : Bounds->vecMins.dblY;
        auto ResultValue = ProjectionValue;

        switch ( Justification )
        {
        case TextureJustify::Left:
            ResultValue.vecOffset.dblX = -( Bounds->vecAnchor.dblX + dblLoU ) / ProjectionValue.vecScale.dblX;

            break;
        case TextureJustify::Right:
            ResultValue.vecOffset.dblX = vecTextureSize.dblX - ( Bounds->vecAnchor.dblX + dblHiU ) / ProjectionValue.vecScale.dblX;

            break;
        case TextureJustify::Top:
            ResultValue.vecOffset.dblY = -( Bounds->vecAnchor.dblY + dblLoV ) / ProjectionValue.vecScale.dblY;

            break;
        case TextureJustify::Bottom:
            ResultValue.vecOffset.dblY = vecTextureSize.dblY - ( Bounds->vecAnchor.dblY + dblHiV ) / ProjectionValue.vecScale.dblY;

            break;
        case TextureJustify::Center:
            ResultValue.vecOffset.dblX = vecTextureSize.dblX * 0.5 - ( Bounds->vecAnchor.dblX + std::midpoint( dblLoU, dblHiU ) ) / ProjectionValue.vecScale.dblX;
            ResultValue.vecOffset.dblY = vecTextureSize.dblY * 0.5 - ( Bounds->vecAnchor.dblY + std::midpoint( dblLoV, dblHiV ) ) / ProjectionValue.vecScale.dblY;

            break;
        }

        if ( !Finite( ResultValue.vecOffset ) )
        {
            return {};
        }

        return ResultValue;
    }

    std::optional<TextureProjection_t> TransferFaceTexture( TextureFace_t SourceValue, TextureFace_t Target )
    {
        const auto *pFrom = GetFace( SourceValue );
        const auto *pTo = GetFace( Target );

        if ( !pFrom || !pTo )
        {
            return {};
        }

        auto ResultValue = pFrom->Texture;
        ResultValue.dblRotation = 0;
        const Vec3 vecNormalsCross = Cross( pFrom->Plane.vecNormal, pTo->Plane.vecNormal );
        const double dblSine = std::hypot( vecNormalsCross.dblX, vecNormalsCross.dblY, vecNormalsCross.dblZ );

        if ( dblSine > RELATIVE_TOLERANCE )
        {
            const Vec3 vecAxis = vecNormalsCross * ( 1 / dblSine );
            const double dblNormalDot = std::clamp( Dot( pFrom->Plane.vecNormal, pTo->Plane.vecNormal ), -1.0, 1.0 );
            const double dblFoldCosine = std::abs( dblNormalDot );
            const double dblHalfAngleTangent = dblSine / ( 1 + dblFoldCosine );
            const double dblFoldedPlaneDistance = std::fma( dblFoldCosine - dblNormalDot, pFrom->Plane.dblDistance, pTo->Plane.dblDistance );
            const Vec3 vecAcross = Cross( vecAxis, pFrom->Plane.vecNormal );
            const double dblAcrossShift = 2 * ( std::midpoint( pFrom->Plane.dblDistance, dblFoldedPlaneDistance ) * dblHalfAngleTangent );
            const Vec3 vecShift = pFrom->Plane.vecNormal * ( pFrom->Plane.dblDistance - dblFoldedPlaneDistance ) + vecAcross * dblAcrossShift;
            ResultValue.vecUAxis = Rotated( ResultValue.vecUAxis, vecAxis, dblFoldCosine, dblSine );
            ResultValue.vecVAxis = Rotated( ResultValue.vecVAxis, vecAxis, dblFoldCosine, dblSine );
            ResultValue.vecOffset.dblX += Dot( pFrom->Texture.vecUAxis, vecShift ) / ResultValue.vecScale.dblX;
            ResultValue.vecOffset.dblY += Dot( pFrom->Texture.vecVAxis, vecShift ) / ResultValue.vecScale.dblY;
        }

        if ( !ResultValue.ValidForNormal( pTo->Plane.vecNormal ) )
        {
            return {};
        }

        return ResultValue;
    }
}
