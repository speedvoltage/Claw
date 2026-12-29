#include "source_archive.h"

#include <QFile>
#include <QFileInfo>
#include <QProgressDialog>
#include <QTemporaryFile>
#include <QtEndian>

#include <algorithm>

namespace claw
{

namespace
{

constexpr qsizetype CHUNK_SIZE = 16384;
constexpr qint64 MAX_ORIGINAL = 1024LL * 1024 * 1024;

}

// Peter: Never allocate the declared source size. Stage independently
// compressed chunks on disk, then own only the bounded archive.
MapReadResult ArchiveLargeSource( QFile &File, QWidget &Parent, bool &bCancelled )
{
    const auto nSize = File.size();

    if ( nSize <= 0 || nSize > MAX_ORIGINAL )
        return MapFileError_t{ "Source exceeds the 1 GiB streaming limit. The file is unchanged." };

    QTemporaryFile Temporary;

    if ( !Temporary.open() )
        return MapFileError_t{ Temporary.errorString().toStdString() };

    QProgressDialog Progress( QObject::tr( "Preserving oversized map data..." ), QObject::tr( "Cancel" ), 0, int( nSize ), &Parent );
    Progress.setWindowModality( Qt::ApplicationModal );
    Progress.setMinimumDuration( 250 );

    for ( qint64 i = 0; i < nSize; )
    {
        if ( !( i % ( 1024 * 1024 ) ) )
        {
            Progress.setValue( int( i ) );

            if ( Progress.wasCanceled() )
            {
                bCancelled = true;

                return MapFileError_t{ "Cancelled" };
            }
        }

        const auto nExpected = std::min<qint64>( CHUNK_SIZE, nSize - i );
        const auto Raw = File.read( nExpected );

        if ( Raw.size() != nExpected || File.error() != QFileDevice::NoError )
            return MapFileError_t{ "Cannot read all original bytes." };

        const auto Packed = qCompress( Raw, 1 );
        const auto nLength = qToBigEndian( quint32( Packed.size() ) );

        if ( Packed.isEmpty() || Packed.size() > CHUNK_SIZE + 128 || qUncompress( Packed ) != Raw )
            return MapFileError_t{ "Failed to verify compressed map data." };

        if ( Temporary.pos() + 4 + Packed.size() > qint64( MAX_SMF_FILE_BYTES ) )
            return MapFileError_t{ "Compressed source exceeds the 256 MiB archive limit. The file is unchanged." };

        if ( Temporary.write( reinterpret_cast<const char *>( &nLength ), 4 ) != 4 || Temporary.write( Packed ) != Packed.size() )
            return MapFileError_t{ Temporary.errorString().toStdString() };

        i += nExpected;
    }

    if ( File.size() != nSize || !Temporary.flush() || !Temporary.seek( 0 ) )
        return MapFileError_t{ "Could not finish staging the original data." };

    auto pSource = std::make_shared<MapSource_t>();
    pSource->strBytes.resize( std::size_t( Temporary.size() ) );

    if ( Temporary.read( pSource->strBytes.data(), Temporary.size() ) != Temporary.size() )
        return MapFileError_t{ "Could not read the staged source." };

    pSource->nUncompressed = std::uint32_t( nSize );
    pSource->strFormat = QFileInfo( File ).suffix().toUpper().toStdString();
    pSource->strPath = File.fileName().toStdString();
    pSource->strFailure = "File exceeds the decoder limit. All original bytes are preserved. Use Show Original to extract the source.";
    MapFile_t Result;
    Result.pSource = std::move( pSource );

    return Result;
}

bool ReadArchivedSource( const MapSource_t &Source, QByteArray *pPreview, QFile *pDestination )
{
    std::string_view Input = Source.strBytes;

    if ( !Source.nUncompressed )
        return !pDestination || pDestination->write( Input.data(), qint64( Input.size() ) ) == qint64( Input.size() );

    if ( Source.nUncompressed > MAX_ORIGINAL || Source.strFailure.empty() )
        return false;

    std::size_t nRemaining = Source.nUncompressed;

    while ( nRemaining )
    {
        if ( Input.size() < 8 )
            return false;

        const auto nSize = qFromBigEndian<quint32>( Input.data() );
        Input.remove_prefix( 4 );
        const auto nExpected = std::min<std::size_t>( CHUNK_SIZE, nRemaining );

        if ( nSize < 4 || nSize > CHUNK_SIZE + 128 || nSize > Input.size() || qFromBigEndian<quint32>( Input.data() ) != nExpected )
            return false;

        const auto Bytes = qUncompress( QByteArray::fromRawData( Input.data(), nSize ) );

        if ( Bytes.size() != qsizetype( nExpected ) || ( pDestination && pDestination->write( Bytes ) != Bytes.size() ) )
            return false;

        if ( pPreview )
        {
            pPreview->append( Bytes );

            if ( pPreview->size() >= 65536 && !pDestination )
                return true;
        }

        nRemaining -= nExpected;
        Input.remove_prefix( nSize );
    }

    return Input.empty();
}

}
