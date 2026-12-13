#pragma once

#include "asset_browser.h"

#include <QImage>
#include <cmath>
#include <memory>

namespace pble
{
    struct StudioPreview_t;

    struct ThumbnailOrbit_t
    {
        double dblYaw = std::atan2( -0.6, 0.8 );
        double dblPitch = std::atan( 0.5 );
        double dblZoom = 1;
    };

    std::shared_ptr<const StudioPreview_t> ThumbnailModel( const QString &strPath, const GameProfile_t *pProfile,
                                                           const QString &strGameRelativePath );
    QImage RenderModelThumbnail( const std::shared_ptr<const StudioPreview_t> &pModel, QSize Size, ThumbnailOrbit_t Orbit );

    QImage RenderAssetThumbnail( AssetKind KindValue, const QString &strAbsoluteFile, QSize Size,
                                 const GameProfile_t *pProfile = nullptr, const QString &strGameRelativePath = {} );
}
