#pragma once

#include "../app/point_entity_view.h"

#include <QString>
#include <QSize>

#include <atomic>
#include <functional>
#include <string_view>

namespace claw
{
    struct EntityAppearance_t
    {
        static constexpr double MINIMUM_OPACITY = 50.0 / 255.0;
        int iMode{};
        int iEffect{};
        Vec3 vecColor{ 1, 1, 1 };
        double dblAmount = 1;
        double dblConveyor{};
        double dblWaveHeight{};
        double dblPhase{};
        double dblShellWidth{};
        double dblStretch = 1;
        bool bAlternate{};

        bool operator==( const EntityAppearance_t & ) const = default;

        SpriteBlend Blend() const;
        double Opacity( double dblSeconds, double dblDepth ) const;

        bool TimeDependent() const
        {
            return ( iEffect >= 1 && iEffect <= 13 ) || iEffect == 15 || iEffect == 16 || iEffect == 18;
        }
    };

    EntityAppearance_t EntityAppearance( const MapEntity_t &Entity );
    QString AnimatedMaterialName( const QString &strName, double dblSeconds, bool bAlternate, Vec3 vecPoint,
                                  const std::function<bool( const QString & )> &fnAvailable );

    struct TiledMaterialFamily_t
    {
        QString strFirst;
        QSize Dimensions;
        int nCount{};
        QString At( Vec2_t vecMinimumTexels ) const;
    };

    bool IsTiledMaterial( std::string_view strName );
    TiledMaterialFamily_t TiledMaterialFamily( const QString &strName, bool bAlternate,
                                               const std::function<QSize( const QString & )> &fnDimensions );
    Vec2_t FaceTextureMinimum( const CBrush &Brush, const BrushFace_t &Face );

    struct BSPLightFace_t;

    struct TiledMaterialSurface_t
    {
        Vec2_t vecMinimumTexels;
        std::vector<Vec3> Winding;
    };

    std::vector<TiledMaterialSurface_t> TiledMaterialSurfaces( const CBrush &Brush, const BrushFace_t &Face,
                                                               std::span<const BSPLightFace_t *const> Patches,
                                                               const std::atomic_bool *pCanceled = nullptr );
}
