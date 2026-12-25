#pragma once

#include <QFile>
#include <QMap>
#include <QtEndian>
#include <algorithm>
#include <optional>

namespace claw
{

QMap<QString, QString> MountedArchiveFiles( const QString &strRoot );
void RefreshArchives();
bool IsArchiveResource( const QString &strPath );
QByteArray ReadAssetBytes( const QString &strPath, qint64 nLimit );

struct PackEntry_t
{
    qint64 iOffset;
    qint64 nSize;
};

inline QByteArray PackDirectory( QFile &File )
{
    if ( !File.open( QIODevice::ReadOnly ) )
        return {};

    const auto Header = File.read( 12 );

    if ( Header.size() != 12 || !Header.startsWith( "PACK" ) )
        return {};

    const auto iOffset = qFromLittleEndian<qint32>( Header.constData() + 4 );
    const auto nSize = qFromLittleEndian<qint32>( Header.constData() + 8 );

    if ( iOffset < 12 || nSize < 0 || nSize % 64 || nSize > 65536 * 64 || iOffset > File.size() - nSize || !File.seek( iOffset ) )
        return {};

    auto Directory = File.read( nSize );

    return Directory.size() == nSize ? Directory : QByteArray{};
}

template <typename Visit>
void VisitPackEntries( QFile &File, Visit fnVisit )
{
    const auto Directory = PackDirectory( File );
    const auto nFileSize = File.size();

    for ( qsizetype iLoopIndex = 0; iLoopIndex < Directory.size(); iLoopIndex += 64 )
    {
        const auto *pszRecord = Directory.constData() + iLoopIndex;
        const auto *pszEnd = std::find( pszRecord, pszRecord + 56, '\0' );
        const auto strName = QString::fromLatin1( pszRecord, pszEnd - pszRecord ).replace( '\\', '/' );
        const auto iOffset = qFromLittleEndian<qint32>( pszRecord + 56 );
        const auto nSize = qFromLittleEndian<qint32>( pszRecord + 60 );

        if ( iOffset >= 12 && nSize > 0 && iOffset <= nFileSize - nSize && !fnVisit( strName, PackEntry_t{ iOffset, nSize } ) )
            break;
    }
}

inline std::optional<PackEntry_t> FindPackEntry( QFile &File, const QString &strRelative )
{
    std::optional<PackEntry_t> Found;
    VisitPackEntries( File, [&]( const QString &strName, PackEntry_t Entry )
                      {
                          if ( strName.compare( strRelative, Qt::CaseInsensitive ) != 0 )
                              return true;

                          Found = Entry;

                          return false;
                      } );

    return Found;
}

}
