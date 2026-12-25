#include "pack_directory.h"
#include "platform/resource_file.h"

#include <QtNetwork/private/qdecompresshelper_p.h>
#include <QCache>
#include <QDir>
#include <QMutex>
#include <QDateTime>

namespace claw
{

namespace
{

constexpr qint64 MAX_ENTRY_BYTES = 256 * 1024 * 1024;

struct ResourceEntry_t
{
    qint64 iOffset{}, nSize{}, nCompressed{};
    quint32 iCRC{};
    bool bZip{}, bDeflate{};
};

using ArchiveIndex = QHash<QString, ResourceEntry_t>;
QMutex s_Lock;
QCache<QString, ArchiveIndex> s_Archives( 262144 );
QCache<QString, QMap<QString, QString>> s_Roots( 262144 );

bool ValidName( const QString &strName )
{
    return !strName.isEmpty() && strName.size() <= 512 && !strName.contains( QChar::Null ) &&
           !strName.contains( ':' ) && !strName.contains( "!/" ) && !strName.startsWith( '/' ) &&
           !strName.startsWith( "../" ) && strName != ".." && QDir::cleanPath( strName ) == strName;
}

quint16 Word( const char *p )
{
    return qFromLittleEndian<quint16>( p );
}

quint32 DWord( const char *p )
{
    return qFromLittleEndian<quint32>( p );
}

// Peter: Only single-disk ZIP32 stored and deflated entries are needed for PK3.
// Check both headers before reading an entry. https://pkware.cachefly.net/webdocs/casestudies/APPNOTE.TXT
ArchiveIndex ReadZipDirectory( QFile &File )
{
    ArchiveIndex Index;

    if ( !File.open( QIODevice::ReadOnly ) || !File.seek( std::max<qint64>( 0, File.size() - 65557 ) ) )
        return {};

    const auto Tail = File.read( 65557 );
    const auto iEnd = Tail.lastIndexOf( "PK\x05\x06" );

    if ( iEnd < 0 || Tail.size() - iEnd < 22 )
        return {};

    const auto pEnd = Tail.constData() + iEnd;
    const auto nEntries = Word( pEnd + 10 );
    const auto nBytes = DWord( pEnd + 12 );
    const qint64 iOffset = DWord( pEnd + 16 );

    if ( DWord( pEnd + 4 ) || Word( pEnd + 8 ) != nEntries || nEntries == 65535 ||
         iEnd + 22 + Word( pEnd + 20 ) != Tail.size() || nBytes > 16 * 1024 * 1024 ||
         iOffset + nBytes != File.size() - Tail.size() + iEnd || !File.seek( iOffset ) )
        return {};

    const auto Bytes = File.read( nBytes );
    qsizetype i = 0;

    for ( int j = 0; j < nEntries; ++j )
    {
        if ( i + 46 > Bytes.size() )
            return {};

        const auto p = Bytes.constData() + i;
        const int nName = Word( p + 28 );
        i += 46 + nName + Word( p + 30 ) + Word( p + 32 );

        if ( i > Bytes.size() || DWord( p ) != 0x02014b50 || Word( p + 34 ) )
            return {};

        const int iMethod = Word( p + 10 );
        const qint64 nSize = DWord( p + 24 );
        const qint64 nCompressed = DWord( p + 20 );
        const qint64 iLocal = DWord( p + 42 );

        if ( nName > 512 || ( Word( p + 8 ) & ~0x080e ) || ( iMethod != 0 && iMethod != 8 ) ||
             !nSize || !nCompressed || nSize > MAX_ENTRY_BYTES || nCompressed > MAX_ENTRY_BYTES ||
             ( !iMethod && nCompressed != nSize ) || iLocal + 30 + nName + nCompressed > iOffset )
            continue;

        const auto strName = QString::fromUtf8( p + 46, nName ).replace( '\\', '/' ).toCaseFolded();

        if ( ValidName( strName ) && !strName.contains( QChar::ReplacementCharacter ) )
            Index.tryEmplace( strName, ResourceEntry_t{ iLocal, nSize, nCompressed, DWord( p + 16 ), true, iMethod == 8 } );
    }

    return i == Bytes.size() ? Index : ArchiveIndex{};
}

ArchiveIndex IndexFile( const QString &strFile )
{
    if ( auto pIndex = s_Archives.object( strFile ) )
        return *pIndex;

    ArchiveIndex Index;
    QFile File( strFile );

    if ( strFile.endsWith( ".pk3", Qt::CaseInsensitive ) )
        Index = ReadZipDirectory( File );
    else
        VisitPackEntries( File, [&]( const QString &strName, PackEntry_t Entry )
                          {
                              if ( ValidName( strName ) && Entry.nSize <= MAX_ENTRY_BYTES )
                                  Index.tryEmplace( strName.toCaseFolded(), ResourceEntry_t{ Entry.iOffset, Entry.nSize, Entry.nSize } );

                              return true;
                          } );

    s_Archives.insert( strFile, new ArchiveIndex( Index ), Index.size() + 16 );

    return Index;
}

QByteArray ReadZipEntry( QFile &File, const QString &strKey, const ResourceEntry_t &Entry )
{
    const auto Header = File.read( 30 );
    const auto p = Header.constData();

    if ( Header.size() != 30 || DWord( p ) != 0x04034b50 || Word( p + 8 ) != ( Entry.bDeflate ? 8 : 0 ) ||
         ( Word( p + 6 ) & ~0x080e ) || Word( p + 26 ) > 512 )
        return {};

    const auto Name = File.read( Word( p + 26 ) );

    if ( QString::fromUtf8( Name ).replace( '\\', '/' ).toCaseFolded() != strKey || !File.seek( File.pos() + Word( p + 28 ) ) )
        return {};

    auto Data = File.read( Entry.nCompressed );

    if ( Data.size() != Entry.nCompressed )
        return {};

    if ( !Entry.bDeflate )
    {
        quint32 iCRC = ~0u;

        for ( unsigned char iByte : Data )
        {
            iCRC ^= iByte;

            for ( int i = 0; i < 8; ++i )
                iCRC = ( iCRC >> 1 ) ^ ( ( iCRC & 1 ) ? 0xedb88320u : 0u );
        }

        return ~iCRC == Entry.iCRC ? Data : QByteArray{};
    }

    // Peter: ZIP and gzip share the same deflate stream. Add a gzip envelope so Qt checks
    // both CRC and size, and give the decoder just one extra byte to detect overflows.
    // https://www.rfc-editor.org/rfc/rfc1952.html#section-2.3
    Data.prepend( "\x1f\x8b\x08\0\0\0\0\0\0\xff", 10 );
    char Trailer[8];
    qToLittleEndian( Entry.iCRC, Trailer );
    qToLittleEndian( quint32( Entry.nSize ), Trailer + 4 );
    Data.append( Trailer, 8 );
    QDecompressHelper Decoder;

    if ( !Decoder.setEncoding( "gzip" ) )
        return {};

    Decoder.setDecompressedSafetyCheckThreshold( Entry.nSize + 1 );
    Decoder.feed( std::move( Data ) );
    QByteArray Output( Entry.nSize + 1, Qt::Uninitialized );

    if ( Decoder.read( Output.data(), Output.size() ) != Entry.nSize || Decoder.hasData() )
        return {};

    Output.chop( 1 );

    return Output;
}

}

void RefreshArchives()
{
    QMutexLocker Guard( &s_Lock );
    s_Archives.clear();
    s_Roots.clear();
}

QMap<QString, QString> MountedArchiveFiles( const QString &strRoot )
{
    if ( strRoot.isEmpty() )
        return {};

    QMutexLocker Guard( &s_Lock );
    const auto strKey = strRoot + QChar::Null + QString::number( QFileInfo( strRoot ).lastModified().toMSecsSinceEpoch() );

    if ( auto pFiles = s_Roots.object( strKey ) )
        return *pFiles;

    auto Packs = QDir( strRoot ).entryInfoList( { "*.pk3", "*.pak" }, QDir::Files | QDir::NoSymLinks, QDir::Name | QDir::Reversed );
    const auto fnNumber = []( const QFileInfo &Pack )
    {
        bool bOk = false;
        int iValue = Pack.baseName().mid( 3 ).toInt( &bOk );

        return bOk && Pack.baseName().startsWith( "pak", Qt::CaseInsensitive ) ? iValue : -1;
    };

    std::stable_sort( Packs.begin(), Packs.end(), [&]( const auto &A, const auto &B )
                      {
                          if ( A.suffix().compare( B.suffix(), Qt::CaseInsensitive ) )
                              return A.suffix().compare( B.suffix(), Qt::CaseInsensitive ) > 0;

                          return fnNumber( A ) > fnNumber( B );
                      } );

    QMap<QString, QString> Files;
    int nVisited = 0;

    for ( const auto &Pack : Packs )
    {
        if ( ++nVisited > 256 || Files.size() >= 196608 )
            break;

        const auto strFile = Pack.absoluteFilePath();
        const auto Index = IndexFile( strFile );

        for ( auto i = Index.cbegin(); i != Index.cend(); ++i )
            if ( !Files.contains( i.key() ) )
                Files.insert( i.key(), strFile + "!/" + i.key() );
    }

    s_Roots.insert( strKey, new QMap<QString, QString>( Files ), Files.size() + 16 );

    return Files;
}

bool IsArchiveResource( const QString &strPath )
{
    return strPath.contains( ".pak!/", Qt::CaseInsensitive ) || strPath.contains( ".pk3!/", Qt::CaseInsensitive );
}

QByteArray ReadAssetBytes( const QString &strPath, qint64 nLimit )
{
    if ( !IsArchiveResource( strPath ) )
    {
        QFile File( strPath );

        if ( strPath.isEmpty() || !OpenResourceForReading( File ) )
            return {};

        const auto nSize = File.size();

        if ( nSize <= 0 || nSize > nLimit )
            return {};

        const auto Bytes = File.read( nSize );

        return Bytes.size() == nSize ? Bytes : QByteArray{};
    }

    const auto iDelimiter = strPath.lastIndexOf( "!/" );
    const auto strFile = strPath.first( iDelimiter );
    const auto strKey = strPath.sliced( iDelimiter + 2 ).toCaseFolded();
    ResourceEntry_t Entry;
    {
        QMutexLocker Guard( &s_Lock );
        Entry = IndexFile( strFile ).value( strKey );
    }

    QFile File( strFile );

    if ( !Entry.nSize || Entry.nSize > nLimit || !File.open( QIODevice::ReadOnly ) || !File.seek( Entry.iOffset ) )
        return {};

    if ( Entry.bZip )
        return ReadZipEntry( File, strKey, Entry );

    auto Bytes = File.read( Entry.nSize );

    return Bytes.size() == Entry.nSize ? Bytes : QByteArray{};
}

}
