#pragma once

#include <QImage>
#include <QMap>
#include <QStringList>

#include <memory>
#include <vector>

namespace claw
{
    struct CatalogTexture_t
    {
        QString strName;
        QString strArchivePath;
        QImage Image;
        QImage DecalImage{};
    };

    enum class WADSource
    {
        Map,
        Configuration
    };

    class CTextureCatalog
    {
    public:
        QString AddWAD( const QString &strPath, WADSource SourceValue = WADSource::Map );
        void RemoveWAD( const QString &strPath );
        void ClearConfiguredWads();
        QStringList ReloadWads( const QStringList &Paths );

        const QStringList &LocalArchivePaths() const
        {
            return m_LocalPaths;
        }

        QStringList ArchivePaths() const;

        const QMap<QString, CatalogTexture_t> &Textures() const
        {
            return m_Resolved;
        }

        const CatalogTexture_t *Find( const QString &strName ) const;

        std::shared_ptr<const QMap<QString, QImage>> GetImages() const
        {
            return m_pImages;
        }

    private:
        struct Archive_t
        {
            std::vector<CatalogTexture_t> Textures;
            std::size_t nDecodedBytes{};
        };

        QString LoadArchive( const QString &strCanonical );
        void Rebuild();
        QMap<QString, Archive_t> m_Archives;
        QStringList m_LocalPaths;
        QStringList m_ConfiguredPaths;
        QMap<QString, CatalogTexture_t> m_Resolved;
        std::shared_ptr<const QMap<QString, QImage>> m_pImages;
    };
}
