#include "pack_directory.h"
#include "texture_catalog.h"

#include "assets/wad3.h"
#include "platform/resource_file.h"
#include "platform/diagnostics.h"

#include <QFile>
#include <QFileInfo>

#include <new>
#include <numeric>

namespace claw
{

QImage TextureThumbnail( const MipTexture_t &Texture, QSize Size )
{
    if ( Size.isEmpty() || Texture.strMip.empty() )
        return {};

    QImage Image( Size, QImage::Format_ARGB32 );

    if ( Image.isNull() )
        return {};

    for ( int y = 0; y < Size.height(); ++y )
    {
        const auto iRow = y * Texture.nHeight / Size.height() * Texture.nWidth;

        for ( int x = 0; x < Size.width(); ++x )
        {
            const auto iPixel = iRow + x * Texture.nWidth / Size.width();
            const auto iIndex = static_cast<unsigned char>( Texture.strPixels[iPixel] );
            const auto pColor = reinterpret_cast<const unsigned char *>( Texture.strPalette.data() ) + 3 * iIndex;
            const auto Color = iIndex == 255 && Texture.strName.front() == '{' ? 0u : qRgb( pColor[0], pColor[1], pColor[2] );
            Image.setPixel( x, y, Color );
        }
    }

    return Image;
}

QImage ReadWADThumbnail( const QString &strPath, const QString &strName, QSize Size )
{
    try
    {
        const auto Bytes = ReadAssetBytes( strPath, MAX_WAD_BYTES );
        const auto Parsed = ReadWADIndex( { Bytes.constData(), static_cast<std::size_t>( Bytes.size() ) } );
        const auto *pIndex = std::get_if<TextureIndex_t>( &Parsed );

        if ( !pIndex )
            return {};

        for ( const auto &Texture : pIndex->Textures )
        {
            const auto Name = QLatin1StringView( Texture.strName.data(), qsizetype( Texture.strName.size() ) );

            if ( strName.compare( Name, Qt::CaseInsensitive ) == 0 )
                return TextureThumbnail( Texture, Size );
        }
    }
    catch ( const std::bad_alloc & )
    {
        DiagnosticEvent( "Insufficient memory for toolbar texture" );
    }

    return {};
}

QString CTextureCatalog::AddWAD( const QString &strPath, WADSource SourceValue )
{
    const QFileInfo Info( strPath );
    const auto strCanonical = IsArchiveResource( strPath ) ? strPath : Info.canonicalFilePath();

    if ( strCanonical.isEmpty() || ( !IsArchiveResource( strPath ) && !Info.isFile() ) )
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
try
{
    DiagnosticEvent( "Load texture archive" );
    constexpr std::size_t MAX_DECODED = 384 * 1024 * 1024;

    if ( m_Archives.size() == 32 )
        return "The map can load up to 32 texture archives.";

    auto BytesValue = ReadAssetBytes( strCanonical, MAX_WAD_BYTES );

    if ( BytesValue.isEmpty() )
        return QStringLiteral( "Cannot read texture archive %1 or it exceeds the WAD size limit." ).arg( strCanonical );

    auto Parsed = ReadWAD3( { BytesValue.constData(), static_cast<std::size_t>( BytesValue.size() ) } );
    BytesValue.clear();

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

    // Peter: I release each decoded buffer once the image owns its pixels.
    // Keeping both copies of a large WAD can exhaust memory during map open.
    for ( auto &Texture : Decoded.Textures )
    {
        auto Image = QImage( Texture.RGBAValue.data(), int( Texture.nWidth ), int( Texture.nHeight ), QImage::Format_RGBA8888 ).copy();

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
        Texture = {};
    }

    m_Archives.insert( strCanonical, std::move( Archive ) );
    DiagnosticEvent( "Texture archive loaded" );

    return {};
}
catch ( const std::bad_alloc & )
{
    DiagnosticEvent( "Insufficient memory for texture archive" );

    return QStringLiteral( "Not enough memory to load this texture archive." );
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
