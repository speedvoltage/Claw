#pragma once

#include "core/document.h"

#include <QImage>

#include <optional>
#include <set>
#include <vector>

namespace claw
{
    struct FGDClass_t;
    class CTextureCatalog;

    struct DecalVertex_t
    {
        Vec3 vecPosition;
        Vec2_t vecUV;
    };

    struct DecalView_t
    {
        ObjectID_t Brush;
        std::size_t iFace;
        Vec3 vecOrigin;
        Vec3 vecNormal;
        Vec3 vecRight;
        Vec3 vecDown;
        QImage Image;
        std::vector<DecalVertex_t> PolygonValue;
    };

    std::optional<DecalView_t> ProjectDecalOnFace( ObjectID_t BrushID, const CBrush &Brush, std::size_t iFaceIndex,
                                                   Vec3 vecOrigin, const QImage &Image );

    std::optional<DecalView_t> ProjectDecal( const MapEntity_t &Entity, const FGDClass_t *pDefinition,
                                             const CTextureCatalog &Catalog, const CDocument &Document, const std::set<ObjectID_t> &HiddenBrushes );
}
