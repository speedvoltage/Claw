#include "skybox_preview.h"

#include <QDir>
#include <QFile>
#include <QPainter>
#include <QtEndian>

#include <algorithm>
#include <array>
#include <map>
#include <optional>

namespace claw
{
    namespace
    {
        constexpr std::array FACES{ "rt", "lf", "ft", "bk", "up", "dn" };

        struct ImageLocation_t
        {
            QString strFile;
            qint64 iOffset{};
            qint64 nLength{};
        };

        using SkyFiles = std::array<std::optional<ImageLocation_t>, FACES.size()>;

        std::map<QString, SkyFiles> GetSkyFiles( const QStringList &Roots )
        {
            std::map<QString, SkyFiles> ResultValue;
            const auto fnAdd = [&]( QString strFilename, ImageLocation_t Location )
            {
                const auto iExt = strFilename.lastIndexOf( '.' );

                if ( iExt < 3 || ( !strFilename.endsWith( ".tga" ) && !strFilename.endsWith( ".bmp" ) ) )
                    return;

                const auto strBase = strFilename.left( iExt - 2 );
                const auto Face = std::ranges::find( FACES, strFilename.mid( iExt - 2, 2 ) );

                if ( Face == FACES.end() || strBase.contains( '/' ) || strBase.contains( '\\' ) )
                    return;

                auto &Slot = ResultValue[strBase][Face - FACES.begin()];

                if ( !Slot )
                    Slot = std::move( Location );
            };

            for ( const auto &strRoot : Roots )
            {
                if ( strRoot.isEmpty() )
                    continue;

                const QDir Env( QDir( strRoot ).filePath( "gfx/env" ) );

                for ( const auto &strSuffix : { QStringLiteral( "*.tga" ), QStringLiteral( "*.bmp" ) } )
                    for ( const auto &File : Env.entryInfoList( { strSuffix }, QDir::Files, QDir::Name ) )
                        fnAdd( File.fileName().toCaseFolded(), { File.absoluteFilePath(), 0, File.size() } );

                const auto Archives = QDir( strRoot ).entryInfoList( { "pak*.pak" }, QDir::Files, QDir::Name | QDir::Reversed );

                for ( const auto &Archive : Archives )
                {
                    QFile Pack( Archive.absoluteFilePath() );

                    if ( !Pack.open( QIODevice::ReadOnly ) )
                        continue;

                    const auto Header = Pack.read( 12 );

                    if ( Header.size() != 12 || !Header.startsWith( "PACK" ) )
                        continue;

                    const auto iOffset = qFromLittleEndian<qint32>( Header.constData() + 4 );
                    const auto nLength = qFromLittleEndian<qint32>( Header.constData() + 8 );

                    if ( iOffset < 12 || nLength < 0 || nLength % 64 || nLength > 65536 * 64 ||
                         iOffset > Pack.size() - nLength || !Pack.seek( iOffset ) )
                        continue;

                    const auto Directory = Pack.read( nLength );

                    for ( qsizetype iLoopIndex = 0; iLoopIndex + 64 <= Directory.size(); iLoopIndex += 64 )
                    {
                        const auto *pszEntry = Directory.constData() + iLoopIndex;
                        const auto strPath = QString::fromLatin1( pszEntry, std::find( pszEntry, pszEntry + 56, '\0' ) - pszEntry )
                                                 .replace( '\\', '/' )
                                                 .toCaseFolded();

                        if ( !strPath.startsWith( "gfx/env/" ) )
                            continue;

                        const auto iStart = qFromLittleEndian<qint32>( pszEntry + 56 );
                        const auto nBytes = qFromLittleEndian<qint32>( pszEntry + 60 );

                        if ( iStart >= 12 && nBytes > 0 && iStart <= Pack.size() - nBytes )
                            fnAdd( strPath.mid( 8 ), { Archive.absoluteFilePath(), iStart, nBytes } );
                    }
                }
            }

            std::erase_if( ResultValue, []( const auto &Item )
                           {
                               return !std::ranges::all_of( Item.second, &std::optional<ImageLocation_t>::has_value );
                           } );

            return ResultValue;
        }

        QImage DecodeSkyFace( const ImageLocation_t &Location )
        {
            QFile File( Location.strFile );

            if ( Location.nLength <= 0 || Location.nLength > 64 * 1024 * 1024 ||
                 !File.open( QIODevice::ReadOnly ) || !File.seek( Location.iOffset ) )
                return {};

            const auto BytesValue = File.read( Location.nLength );

            if ( BytesValue.startsWith( "BM" ) )
                return QImage::fromData( BytesValue, "BMP" );

            if ( BytesValue.size() < 18 )
                return {};

            const auto *pData = reinterpret_cast<const uchar *>( BytesValue.constData() );
            const auto nWidth = qFromLittleEndian<quint16>( pData + 12 );
            const auto nHeight = qFromLittleEndian<quint16>( pData + 14 );
            const int iStride = pData[16] / 8;

            if ( pData[1] || ( pData[2] != 2 && pData[2] != 10 ) || ( pData[16] != 24 && pData[16] != 32 ) ||
                 !nWidth || !nHeight || nWidth > 4096 || nHeight > 4096 )
                return {};

            qsizetype iSrc = 18 + pData[0];
            QImage Image( nWidth, nHeight, QImage::Format_RGB32 );

            if ( Image.isNull() )
                return {};

            const int nCount = nWidth * nHeight;
            int iDest = 0;

            while ( iDest < nCount )
            {
                int iRun = 1;
                bool bRepeated = false;

                if ( pData[2] == 10 )
                {
                    if ( iSrc >= BytesValue.size() )
                        return {};

                    const auto iPacket = pData[iSrc++];
                    iRun = ( iPacket & 127 ) + 1;
                    bRepeated = iPacket & 128;
                }

                if ( iRun > nCount - iDest || iSrc + ( bRepeated ? 1 : iRun ) * iStride > BytesValue.size() )
                    return {};

                for ( int iLoopIndex = 0; iLoopIndex < iRun; ++iLoopIndex, ++iDest )
                {
                    const auto *pPixel = pData + iSrc + ( bRepeated ? 0 : iLoopIndex * iStride );
                    int iX = iDest % nWidth;
                    int iY = iDest / nWidth;

                    if ( pData[17] & 16 )
                        iX = nWidth - 1 - iX;

                    if ( !( pData[17] & 32 ) )
                        iY = nHeight - 1 - iY;

                    reinterpret_cast<QRgb *>( Image.scanLine( iY ) )[iX] = qRgb( pPixel[2], pPixel[1], pPixel[0] );
                }

                iSrc += ( bRepeated ? 1 : iRun ) * iStride;
            }

            return Image;
        }
    }

    QStringList AvailableSkyboxes( const QStringList &Roots )
    {
        QStringList Names;

        for ( const auto &[strName, Files] : GetSkyFiles( Roots ) )
            Names.append( strName );

        return Names;
    }

    std::shared_ptr<const SkyboxPreview_t> LoadSkyboxPreview( const QStringList &Roots, const QString &strName )
    {
        const auto Skies = GetSkyFiles( Roots );
        const auto Found = Skies.find( strName.trimmed().toCaseFolded() );

        if ( Found == Skies.end() )
            return {};

        std::array<QImage, FACES.size()> ImagesValue;
        int iSide = 1;

        for ( int iLoopIndex = 0; iLoopIndex < int( FACES.size() ); ++iLoopIndex )
        {
            ImagesValue[iLoopIndex] = DecodeSkyFace( *Found->second[iLoopIndex] );

            if ( ImagesValue[iLoopIndex].isNull() )
                return {};

            iSide = std::max( iSide, std::min( 1024, ImagesValue[iLoopIndex].width() ) );
        }

        auto pSky = std::make_shared<SkyboxPreview_t>();
        pSky->Atlas = QImage( iSide * 3, iSide * 2, QImage::Format_RGB32 );

        QPainter Painter( &pSky->Atlas );
        Painter.setRenderHint( QPainter::SmoothPixmapTransform );

        for ( int iLoopIndex = 0; iLoopIndex < int( FACES.size() ); ++iLoopIndex )
            Painter.drawImage( QRect( iLoopIndex % 3 * iSide, iLoopIndex / 3 * iSide, iSide, iSide ), ImagesValue[iLoopIndex] );

        return pSky;
    }

    QMap<QString, QImage> SkyboxMenuImages( const QStringList &Roots, QSize Size )
    {
        QMap<QString, QImage> ImagesValue;

        for ( const auto &[strName, Files] : GetSkyFiles( Roots ) )
        {
            const auto Front = DecodeSkyFace( *Files[2] );
            ImagesValue.insert( strName, Front.scaled( Size, Qt::KeepAspectRatio, Qt::SmoothTransformation ) );
        }

        return ImagesValue;
    }

    QImage SkyboxThumbnail( const SkyboxPreview_t &Skybox, QSize Size )
    {
        if ( Skybox.Atlas.isNull() || Size.isEmpty() )
            return {};

        QImage Image( Size, QImage::Format_RGB32 );
        const auto iSide = Skybox.Atlas.width() / 3;
        const std::array Order{ 2, 0, 3, 1 };
        QPainter Painter( &Image );
        Painter.setRenderHint( QPainter::SmoothPixmapTransform );

        for ( int iLoopIndex = 0; iLoopIndex < 4; ++iLoopIndex )
        {
            const int iX = iLoopIndex * Size.width() / 4;
            const int iEnd = ( iLoopIndex + 1 ) * Size.width() / 4;
            const auto iFace = Order[iLoopIndex];
            Painter.drawImage( QRect( iX, 0, iEnd - iX, Size.height() ), Skybox.Atlas,
                               QRect( iFace % 3 * iSide, iFace / 3 * iSide, iSide, iSide ) );
        }

        return Image;
    }
}
