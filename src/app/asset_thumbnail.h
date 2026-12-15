#pragma once

#include "asset_browser.h"

#include <QImage>
#include <cmath>
#include <memory>

namespace pble
{
    struct StudioPreview_t;
    struct PointStudioView_t;

    struct ThumbnailOrbit_t
    {
        double dblYaw = std::atan2( -0.6, 0.8 );
        double dblPitch = std::atan( 0.5 );
        double dblZoom = 1;
    };

    QImage RenderModelThumbnail( const PointStudioView_t &Model, QSize Size, ThumbnailOrbit_t Orbit, double dblSeconds );
    QImage RenderSpriteThumbnail( const QImage &Frame, QRect Canvas, QSize Size, bool bAdditive );

    QImage RenderAssetThumbnail( AssetKind KindValue, const QString &strAbsoluteFile, QSize Size,
                                 const GameProfile_t *pProfile = nullptr, const QString &strGameRelativePath = {} );
}
