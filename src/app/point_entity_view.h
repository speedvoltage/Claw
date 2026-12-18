#pragma once

#include "document.h"
#include "decal_view.h"
#include "entity_helpers.h"
#include "entity_motion.h"
#include "studio_preview.h"
#include "../assets/sprite.h"

#include <QImage>
#include <QPoint>

#include <map>
#include <memory>
#include <optional>
#include <vector>

namespace pble
{
    inline constexpr Bounds_t DEFAULT_POINT_ENTITY_BOUNDS{ { -8, -8, -8 }, { 8, 8, 8 } };
    inline constexpr Bounds_t SPRITE_ENTITY_BOUNDS{ { -16, -16, -16 }, { 16, 16, 16 } };
    inline constexpr double MIN_POINT_SCALE = 0.01;
    inline constexpr double MAX_POINT_SCALE = 1024.0;

    enum class SpriteBlend
    {
        Opaque,
        Alpha,
        Additive
    };

    struct SpritePreviewFrame_t
    {
        QPoint Origin;
        QImage Image;
        double dblGroupSeconds{};
        std::size_t nStandaloneFrames{};
    };

    struct SpritePreview_t
    {
        SpriteOrientation Orientation{};
        SpriteTextureFormat Format{};
        bool bRandomSync{};
        std::vector<SpritePreviewFrame_t> FramesValue;
    };

    std::shared_ptr<const SpritePreview_t> MakeSpritePreview( const GoldSrcSprite_t &Sprite, bool bGrayscale = false );
    std::shared_ptr<const SpritePreview_t> ReadSpritePreviewFile( const QString &strAbsoluteFile, QString *pError = nullptr, bool bGrayscale = false );

    struct PointSpriteView_t
    {
        std::shared_ptr<const SpritePreview_t> pPreview;
        Vec3 angAngles;
        Vec3 vecColor{ 1.0, 1.0, 1.0 };
        double dblScale = 1.0;
        double dblOpacity = 1.0;
        double dblFrameRate = 10.0;
        std::size_t iInitialFrame{};
        std::optional<SpriteBlend> Blend;
        bool bLightIcon{};

        SpriteBlend DrawBlend() const
        {
            const auto Format = pPreview->Format;
            const auto Mode = Blend.value_or( Format == SpriteTextureFormat::Additive ? SpriteBlend::Additive : Format == SpriteTextureFormat::IndexAlpha ? SpriteBlend::Alpha
                                                                                                                                                          : SpriteBlend::Opaque );

            return Mode == SpriteBlend::Opaque && dblOpacity < 1 ? SpriteBlend::Alpha : Mode;
        }
    };

    struct PointEntityView_t
    {
        EntityId ID;
        Vec3 vecOrigin;
        Bounds_t Bounds;
        Vec3 vecColor{ 0.25, 0.75, 1.0 };
        bool bSelected{};
        std::optional<PointSpriteView_t> Sprite;
        std::shared_ptr<const DecalView_t> pDecal{};
        std::optional<PointStudioView_t> Studio{};
        std::optional<Vec3> Direction{};
        std::optional<SpotLightGuide_t> SpotLight{};
        std::optional<Vec3> MoveOrigin{};
        std::optional<double> OriginalStudioScale{};

        Bounds_t BoundsAt( Vec3 vecPosition ) const
        {
            const auto vecDelta = vecPosition - vecOrigin;

            return { Bounds.vecMins + vecDelta, Bounds.vecMaxs + vecDelta };
        }
    };

    struct EntityMapLabel_t
    {
        Bounds_t Bounds;
        QString strText;
        bool bSelected{};
        std::optional<EntityId> BrushOwner{};
    };

    struct BrushOriginHandle_t
    {
        EntityId ID;
        Vec3 vecCenter;
        Vec3 vecOrigin;
    };

    struct PointEntityDisplay_t
    {
        std::vector<PointEntityView_t> Points;
        std::vector<EntityMapLabel_t> Labels;
        std::optional<BrushOriginHandle_t> BrushOrigin;
        std::vector<EntityGuideLine_t> Guides;
        std::shared_ptr<const CEntityMotionSet> pMotion;
        double dblMotionStartSeconds{};
        bool bVisibleMotion{};
        std::map<EntityId, Vec3> LightingDrag;
        bool bDuplicate{};
        std::optional<BrushTransform_t> RotationPreview;
        std::optional<BrushTransform_t> ScalePreview;
        std::vector<EntityBeam_t> Beams;

        bool HasMotion() const
        {
            return bVisibleMotion;
        }

        std::optional<BrushTransform_t> BrushPose( ObjectID_t Brush, double dblSeconds ) const
        {
            return pMotion ? pMotion->Pose( Brush, dblSeconds - dblMotionStartSeconds ) : std::nullopt;
        }

        std::pair<Vec3, Vec3> BeamEndpoints( const EntityBeam_t &Beam, double dblSeconds ) const
        {
            const auto fnPosition = [&]( Vec3 vecOrigin, std::optional<ObjectID_t> Mover )
            {
                if ( Mover )
                    if ( const auto Pose = BrushPose( *Mover, dblSeconds ) )
                        return Pose->Apply( vecOrigin );

                return vecOrigin;
            };

            return { fnPosition( Beam.vecStart, Beam.StartMover ), fnPosition( Beam.vecEnd, Beam.EndMover ) };
        }
    };
}
