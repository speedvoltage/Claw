#include "texture_catalog.h"

#include "assets/wad3.h"
#include "platform/resource_file.h"

#include <QFile>
#include <QFileInfo>

#include <numeric>

namespace claw
{
    QString CTextureCatalog::AddWAD( const QString &strPath, WADSource SourceValue )
    {
        const QFileInfo Info( strPath );
        const auto strCanonical = Info.canonicalFilePath();

        if ( strCanonical.isEmpty() || !Info.isFile() )
            return "Choose an existing WAD3 archive.";

        auto &Paths = SourceValue == WADSource::Map ? m_LocalPaths : m_ConfiguredPaths;

        if ( Paths.contains( strCanonical ) )
            return {};

        if ( !m_Archives.contains( strCanonical ) )
        {
            const auto strError = LoadArchive( strCanonical );

            if ( !strError.isEmpty() )
                return strError;
        }

        Paths.push_back( strCanonical );
        Rebuild();

        return {};
    }

    QStringList CTextureCatalog::ReloadWads( const QStringList &Paths )
    {
        QStringList Errors;
        const auto Mounted = ArchivePaths();

        for ( const auto &strPath : Paths )
        {
            if ( !Mounted.contains( strPath ) )
                continue;

            m_Archives.remove( strPath );
            const auto strError = LoadArchive( strPath );

            if ( !strError.isEmpty() )
            {
                m_Archives.insert( strPath, {} );
                Errors.append( strPath + " - " + strError );
            }
        }

        Rebuild();

        return Errors;
    }

    QString CTextureCatalog::LoadArchive( const QString &strCanonical )
    {
        constexpr std::size_t MAX_DECODED = 384 * 1024 * 1024;

        if ( m_Archives.size() == 32 )
            return "The map can load up to 32 texture archives.";

        QFile File( strCanonical );

        if ( !OpenResourceForReading( File ) )
            return QStringLiteral( "Could not open texture archive %1 for reading." ).arg( strCanonical );

        const auto BytesValue = File.read( static_cast<qint64>( MAX_WAD_BYTES + 1 ) );

        if ( File.error() != QFileDevice::NoError )
            return File.errorString();

        File.close();
        auto Parsed = ReadWAD3( { BytesValue.constData(), static_cast<std::size_t>( BytesValue.size() ) } );

        if ( const auto *pError = std::get_if<WADError_t>( &Parsed ) )
            return QString::fromStdString( pError->strMessage );

        auto &Decoded = std::get<WADArchive_t>( Parsed );

        if ( Decoded.Textures.empty() )
            return "The archive has no supported WAD3 wall textures.";

        Archive_t Archive;

        for ( const auto &Texture : Decoded.Textures )
            Archive.nDecodedBytes += Texture.RGBAValue.size() + Texture.DecalRGBA.size();

        const auto iLoaded = std::accumulate( m_Archives.begin(), m_Archives.end(), std::size_t{},
                                              []( std::size_t iSum, const Archive_t &Existing )
                                              {
                                                  return iSum + Existing.nDecodedBytes;
                                              } );

        if ( Archive.nDecodedBytes > MAX_DECODED - iLoaded )
            return "The loaded textures would exceed 384 MiB of decoded image data.";

        Archive.Textures.reserve( Decoded.Textures.size() );

        for ( const auto &Texture : Decoded.Textures )
        {
            const QImage SourceValue( Texture.RGBAValue.data(), int( Texture.nWidth ), int( Texture.nHeight ), QImage::Format_RGBA8888 );
            auto Image = SourceValue.copy();

            if ( Image.isNull() )
                return "Could not allocate the texture images.";

            const auto strName = QString::fromLatin1( Texture.strName.data(), static_cast<qsizetype>( Texture.strName.size() ) );
            QImage Decal;

            if ( !Texture.DecalRGBA.empty() )
            {
                Decal = QImage( Texture.DecalRGBA.data(), Image.width(), Image.height(), QImage::Format_RGBA8888 ).copy();

                if ( Decal.isNull() )
                    return "Could not allocate the decal images.";
            }

            Archive.Textures.push_back( { strName, strCanonical, std::move( Image ), std::move( Decal ) } );
        }

        m_Archives.insert( strCanonical, std::move( Archive ) );

        return {};
    }

    void CTextureCatalog::RemoveWAD( const QString &strPath )
    {
        if ( !m_LocalPaths.removeOne( strPath ) )
            return;

        if ( !m_ConfiguredPaths.contains( strPath ) )
            m_Archives.remove( strPath );

        Rebuild();
    }

    void CTextureCatalog::ClearConfiguredWads()
    {
        if ( m_ConfiguredPaths.isEmpty() )
            return;

        for ( const auto &strPath : m_ConfiguredPaths )
            if ( !m_LocalPaths.contains( strPath ) )
                m_Archives.remove( strPath );

        m_ConfiguredPaths.clear();
        Rebuild();
    }

    QStringList CTextureCatalog::ArchivePaths() const
    {
        auto Paths = m_LocalPaths + m_ConfiguredPaths;
        Paths.removeDuplicates();

        return Paths;
    }

    const CatalogTexture_t *CTextureCatalog::Find( const QString &strName ) const
    {
        const auto Entry = m_Resolved.constFind( strName.toCaseFolded() );

        return Entry == m_Resolved.constEnd() ? nullptr : &Entry.value();
    }

    void CTextureCatalog::Rebuild()
    {
        m_Resolved.clear();
        auto pImages = std::make_shared<QMap<QString, QImage>>();

        for ( const auto &strPath : ArchivePaths() )
        {
            const auto Archive = m_Archives.constFind( strPath );

            for ( const auto &Texture : Archive->Textures )
            {
                const auto strKey = Texture.strName.toCaseFolded();

                if ( m_Resolved.contains( strKey ) )
                    continue;

                m_Resolved.insert( strKey, Texture );
                pImages->insert( strKey, Texture.Image );
            }
        }

        m_pImages = std::move( pImages );
    }
}
