#pragma once

#include <QImage>
#include <QMap>
#include <QStringList>

#include <memory>

namespace pble
{
    struct SkyboxPreview_t
    {
        QImage Atlas;
    };

    QStringList AvailableSkyboxes( const QStringList &Roots );
    QMap<QString, QImage> SkyboxMenuImages( const QStringList &Roots, QSize Size );
    std::shared_ptr<const SkyboxPreview_t> LoadSkyboxPreview( const QStringList &Roots, const QString &strName );
    QImage SkyboxThumbnail( const SkyboxPreview_t &Skybox, QSize Size );
}
