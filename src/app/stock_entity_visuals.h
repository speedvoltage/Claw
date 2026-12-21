#pragma once

#include "point_entity_view.h"

#include <QString>

namespace claw
{
    struct FGDClass_t;
    struct GameProfile_t;
    struct MapEntity_t;
    struct StockStudioModel_t;

    struct PointEntityAsset_t
    {
        QString strPath;
        bool bIcon{};
        std::optional<Vec3> LightIconColor;
        const StockStudioModel_t *pStock{};
        bool bExpectsSprite{};
        QString strHelperSource;
        QString strStockIcon;
        std::optional<int> Sequence;
        QString strSequenceName;
        std::optional<int> Body;
        std::optional<int> Skin;
    };

    PointEntityAsset_t ResolvePointEntityAsset( const MapEntity_t &Entity, const FGDClass_t *pDefinition );
    QString ResolveEntityAssetFile( const GameProfile_t &Profile, const PointEntityAsset_t &Asset );
    std::shared_ptr<const StudioPreview_t> ReadEntityStudioPreview( const GameProfile_t &Profile, const PointEntityAsset_t &Asset );
    PointStudioView_t MakePointStudioView( std::shared_ptr<const StudioPreview_t> pPreview, const MapEntity_t &Entity,
                                           const PointEntityAsset_t &Asset );
    PointSpriteView_t MakePointSpriteView( std::shared_ptr<const SpritePreview_t> pPreview, const MapEntity_t &Entity, const PointEntityAsset_t &Asset );
    std::optional<Vec3> ScriptedSequenceDirection( const MapEntity_t &Entity );
    PointStudioView_t SpotLightStudio( const SpotLightGuide_t &Light );
}
