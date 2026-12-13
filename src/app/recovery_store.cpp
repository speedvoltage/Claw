#include "recovery_store.h"

#include "io/recovery_payload.h"

#include <QByteArrayView>
#include <QCryptographicHash>
#include <QDir>
#include <QDirListing>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QSaveFile>
#include <QStandardPaths>
#include <QtEndian>

#include <algorithm>
#include <charconv>
#include <map>
#include <tuple>
#include <utility>

#if defined( Q_OS_WIN )
#include <QtCore/qt_windows.h>
#endif

namespace pble
{
    namespace
    {
        constexpr QByteArrayView MAGIC( "PWRECOV\n" );
        constexpr quint32 RMF_ENVELOPE_VERSION = 1;
        constexpr quint32 FORMAT_VERSION = 2;
        constexpr qsizetype FIELD_SIZE = sizeof( quint32 );
        constexpr qsizetype PREFIX_SIZE = MAGIC.size() + 3 * FIELD_SIZE;
        constexpr qsizetype HASH_SIZE = 32;
        constexpr qsizetype HEADER_SIZE = PREFIX_SIZE + HASH_SIZE;
        constexpr qsizetype MAX_METADATA_BYTES = 1024 * 1024;
        constexpr qsizetype MAX_PATH_BYTES = 32 * 1024;
        constexpr qsizetype MAX_MOUNTS = 32;
        constexpr int LOCK_WAIT_MILLISECONDS = 500;
        constexpr QLatin1StringView FILE_SUFFIX( ".recovery" );

        struct RecoveryEnvelope_t
        {
            RecoveryInfo_t Info;
            QByteArray Payload;
            quint32 iVersion;
        };

        struct EnvelopeError_t
        {
            QString strText;
            bool bMalformed{};
        };

        QString DefaultDirectory()
        {
            const auto strBase = QStandardPaths::writableLocation( QStandardPaths::AppLocalDataLocation );

            return strBase.isEmpty() ? QString{} : QDir( strBase ).filePath( "recovery" );
        }

        QString RecordPath( const QString &strDirectory, QUuid ID, std::optional<std::uint64_t> Revision = {} )
        {
            auto strName = ID.toString( QUuid::WithoutBraces );

            if ( Revision )
                strName += u'.' + QString::number( static_cast<qulonglong>( *Revision ) );

            return QDir( strDirectory ).filePath( strName + FILE_SUFFIX );
        }

        struct RecordName_t
        {
            QUuid ID;
            std::optional<std::uint64_t> Revision;
        };

        RecordName_t ParseRecordName( const QString &strFileName )
        {
            if ( strFileName.size() < 36 + FILE_SUFFIX.size() || !strFileName.endsWith( FILE_SUFFIX ) )
                return {};

            const auto strText = QStringView( strFileName ).first( 36 );
            const QUuid ID{ strText };

            if ( ID.isNull() || ID.toString( QUuid::WithoutBraces ) != strText )
                return {};

            if ( strFileName.size() == 36 + FILE_SUFFIX.size() )
                return { ID, {} };

            if ( strFileName.at( 36 ) != u'.' )
                return {};

            const auto strNumber = QStringView( strFileName ).sliced( 37, strFileName.size() - 37 - FILE_SUFFIX.size() );
            bool bOk = false;
            const auto iRevision = strNumber.toULongLong( &bOk );

            if ( !bOk || iRevision == 0 || QString::number( iRevision ) != strNumber )
                return {};

            return { ID, iRevision };
        }

        bool ValidText( const QString &strValue, qsizetype nByteLimit )
        {
            return strValue.size() <= nByteLimit && strValue.isValidUtf16() && !strValue.contains( u'\0' ) &&
                   strValue.toUtf8().size() <= nByteLimit;
        }

        bool ValidLocalPath( const QString &strPath )
        {
            return ValidText( strPath, MAX_PATH_BYTES ) && QDir::isAbsolutePath( strPath ) &&
                   !strPath.startsWith( ":/" );
        }

        QString CanonicalPath( const QString &strPath )
        {
            const QFileInfo File( strPath );
            const auto strCanonical = File.canonicalFilePath();

            return QDir::cleanPath( strCanonical.isEmpty() ? File.absoluteFilePath() : strCanonical );
        }

        QString ValidateMetadata( const RecoveryMetadata_t &Metadata )
        {
            if ( Metadata.ID.isNull() || Metadata.iRevision == 0 )
                return "Recovery metadata requires a valid ID and a positive revision.";

            if ( !Metadata.strSourcePath.isEmpty() && !ValidLocalPath( Metadata.strSourcePath ) )
                return "The recovery source path is invalid or too long.";

            if ( !ValidText( Metadata.strTitle, 4096 ) || Metadata.strTitle.trimmed().isEmpty() )
                return "The recovery title is empty, invalid or too long.";

            if ( !ValidText( Metadata.strProfileID, 1024 ) )
                return "The recovery profile ID is invalid or too long.";

            if ( Metadata.TextureMounts && ( Metadata.TextureMounts->size() > MAX_MOUNTS ||
                                             !std::ranges::all_of( *Metadata.TextureMounts, ValidLocalPath ) ) )
                return "The recovery texture mounts contain an invalid path or exceed the storage limits.";

            return {};
        }

        QByteArray WriteMetadata( const RecoveryMetadata_t &Metadata )
        {
            QJsonValue Mounts{ QJsonValue::Null };

            if ( Metadata.TextureMounts )
                Mounts = QJsonArray::fromStringList( *Metadata.TextureMounts );

            const QJsonObject Object{
                { "id", Metadata.ID.toString( QUuid::WithoutBraces ) },
                { "revision", QString::number( static_cast<qulonglong>( Metadata.iRevision ) ) },
                { "savedAt", QDateTime::currentDateTimeUtc().toString( Qt::ISODateWithMs ) },
                { "sourcePath", Metadata.strSourcePath },
                { "title", Metadata.strTitle },
                { "profileId", Metadata.strProfileID },
                { "textureMounts", Mounts } };

            return QJsonDocument( Object ).toJson( QJsonDocument::Compact );
        }

        std::variant<RecoveryInfo_t, QString> ReadMetadata( const QByteArray &BytesValue, QUuid ID )
        {
            QJsonParseError Error;
            const auto Document = QJsonDocument::fromJson( BytesValue, &Error );

            if ( Error.error != QJsonParseError::NoError )
                return QString( "Recovery metadata could not be read. %1" ).arg( Error.errorString() );

            const auto Object = Document.object();

            if ( Object.value( "id" ).toString() != ID.toString( QUuid::WithoutBraces ) )
                return QString( "The recovery ID in the metadata does not match the filename." );

            const auto strRevisionText = Object.value( "revision" ).toString();

            if ( strRevisionText.isEmpty() || strRevisionText.size() > 20 )
                return QString( "The recovery revision in the metadata is invalid." );

            const auto RevisionBytes = strRevisionText.toLatin1();
            std::uint64_t iRevision{};
            const auto pszEnd = RevisionBytes.constData() + RevisionBytes.size();
            const auto Parsed = std::from_chars( RevisionBytes.constData(), pszEnd, iRevision );

            if ( Parsed.ec != std::errc{} || Parsed.ptr != pszEnd || iRevision == 0 )
                return QString( "The recovery revision in the metadata is invalid." );

            const auto strSavedAtText = Object.value( "savedAt" ).toString();
            const auto SavedAt = QDateTime::fromString( strSavedAtText, Qt::ISODateWithMs );

            if ( !SavedAt.isValid() || SavedAt.toUTC().toString( Qt::ISODateWithMs ) != strSavedAtText )
                return QString( "The recovery timestamp in the metadata is invalid." );

            const auto SourcePath = Object.value( "sourcePath" );
            const auto Title = Object.value( "title" );
            const auto ProfileID = Object.value( "profileId" );

            if ( !SourcePath.isString() || !Title.isString() || !ProfileID.isString() )
                return QString( "The recovery metadata has missing or invalid map details." );

            RecoveryMetadata_t Metadata{ ID, SourcePath.toString(), Title.toString(), ProfileID.toString(),
                                         std::nullopt, iRevision };
            const auto Mounts = Object.value( "textureMounts" );

            if ( !Mounts.isNull() )
            {
                const auto Array = Mounts.toArray();

                if ( !Mounts.isArray() || Array.size() > MAX_MOUNTS )
                    return QString( "The recovery texture mount list is invalid or too large." );

                Metadata.TextureMounts.emplace();

                for ( const auto &Entry : Array )
                {
                    if ( !Entry.isString() )
                        return QString( "The recovery texture mount list contains an invalid path." );

                    Metadata.TextureMounts->push_back( Entry.toString() );
                }
            }

            if ( const auto strProblem = ValidateMetadata( Metadata ); !strProblem.isEmpty() )
                return strProblem;

            return RecoveryInfo_t{ std::move( Metadata ), SavedAt };
        }

        QByteArray Checksum( QByteArrayView Prefix, QByteArrayView Metadata, QByteArrayView Payload )
        {
            QCryptographicHash Hash( QCryptographicHash::Sha256 );
            Hash.addData( Prefix );
            Hash.addData( Metadata );
            Hash.addData( Payload );

            return Hash.result();
        }

        QByteArray WriteHeader( QByteArrayView Metadata, QByteArrayView Payload )
        {
            QByteArray Header( PREFIX_SIZE, Qt::Uninitialized );
            std::ranges::copy( MAGIC, Header.begin() );
            auto *pszFields = Header.data() + MAGIC.size();
            qToLittleEndian( FORMAT_VERSION, pszFields );
            qToLittleEndian( static_cast<quint32>( Metadata.size() ), pszFields + FIELD_SIZE );
            qToLittleEndian( static_cast<quint32>( Payload.size() ), pszFields + 2 * FIELD_SIZE );
            Header.append( Checksum( Header, Metadata, Payload ) );

            return Header;
        }

        bool IsRecoveryFile( const QFileInfo &Info )
        {
            return !Info.isSymLink() && Info.isFile();
        }

#if defined( Q_OS_WIN )
        class CRecoveryFileLock
        {
        public:
            explicit CRecoveryFileLock( const QString &strPath )
            {
                const QFileInfo File( strPath );
                const auto Key = ( CanonicalPath( File.absolutePath() ) + '/' + File.fileName() ).toCaseFolded().toUtf8();
                const auto Hash = QCryptographicHash::hash( Key, QCryptographicHash::Sha256 ).toHex();

                // Peter: Older editors can open the same recovery directory. Both versions need the same mutex name to protect a draft.
                const auto strName = ( QStringLiteral( "Global\\Project-W.Recovery." ) + QString::fromLatin1( Hash ) ).toStdWString();
                m_pHandle = CreateMutexW( nullptr, FALSE, strName.c_str() );
                const auto iStatus = m_pHandle ? WaitForSingleObject( m_pHandle, LOCK_WAIT_MILLISECONDS ) : WAIT_FAILED;

                if ( iStatus == WAIT_TIMEOUT )
                    m_strError = QStringLiteral( "The recovery snapshot is in use." );
                else if ( iStatus != WAIT_OBJECT_0 && iStatus != WAIT_ABANDONED )
                    m_strError = QStringLiteral( "Could not lock the recovery snapshot (Windows error %1)." ).arg( GetLastError() );
            }

            ~CRecoveryFileLock()
            {
                if ( m_strError.isEmpty() )
                    ReleaseMutex( m_pHandle );

                if ( m_pHandle )
                    CloseHandle( m_pHandle );
            }

            Q_DISABLE_COPY_MOVE( CRecoveryFileLock )
            QString m_strError;

        private:
            HANDLE m_pHandle{};
        };
#endif

        std::variant<RecoveryEnvelope_t, EnvelopeError_t> LoadEnvelope( const QString &strPath, QUuid ID,
                                                                        std::optional<std::uint64_t> ArchivedRevision = {},
                                                                        bool bMetadataOnly = false )
        {
#if defined( Q_OS_WIN )
            const CRecoveryFileLock Reader( strPath );

            if ( !Reader.m_strError.isEmpty() )
                return EnvelopeError_t{ Reader.m_strError };
#endif

            if ( !IsRecoveryFile( QFileInfo( strPath ) ) )
                return EnvelopeError_t{ "The recovery snapshot is missing or is not a regular file." };

            QFile File( strPath );

            if ( !File.open( QIODevice::ReadOnly ) )
                return EnvelopeError_t{ QString( "The recovery snapshot could not be opened. %1" ).arg( File.errorString() ) };

            const auto Header = File.read( HEADER_SIZE );

            if ( File.error() != QFileDevice::NoError )
                return EnvelopeError_t{ QString( "The recovery snapshot could not be read. %1" ).arg( File.errorString() ) };

            if ( Header.size() != HEADER_SIZE )
                return EnvelopeError_t{ "The recovery envelope header is truncated.", QByteArrayView( Header ).startsWith( MAGIC ) };

            const QByteArrayView HeaderView( Header );

            if ( HeaderView.first( MAGIC.size() ) != MAGIC )
                return EnvelopeError_t{ "The recovery envelope has an invalid signature." };

            const auto *pszFields = Header.constData() + MAGIC.size();
            const auto iVersion = qFromLittleEndian<quint32>( pszFields );

            if ( iVersion != FORMAT_VERSION && iVersion != RMF_ENVELOPE_VERSION )
                return EnvelopeError_t{ QString( "Recovery format version %1 is unsupported." ).arg( iVersion ) };

            const auto nMetadataSize = qFromLittleEndian<quint32>( pszFields + FIELD_SIZE );
            const auto nPayloadSize = qFromLittleEndian<quint32>( pszFields + 2 * FIELD_SIZE );

            if ( nMetadataSize == 0 || nMetadataSize > MAX_METADATA_BYTES || nPayloadSize == 0 || nPayloadSize > MAX_MAP_FILE_BYTES )
                return EnvelopeError_t{ "The recovery envelope declares content outside the supported size limits.", true };

            const auto nExpectedSize = HEADER_SIZE + nMetadataSize + nPayloadSize;

            if ( File.size() != nExpectedSize )
                return EnvelopeError_t{ "The recovery envelope size does not match its header.", true };

            const auto Metadata = File.read( nMetadataSize );

            if ( Metadata.size() != nMetadataSize || File.error() != QFileDevice::NoError )
                return EnvelopeError_t{ QString( "The recovery metadata could not be read. %1" ).arg( File.errorString() ) };

            auto Info = ReadMetadata( Metadata, ID );

            if ( auto *pProblem = std::get_if<QString>( &Info ) )
                return EnvelopeError_t{ std::move( *pProblem ), true };

            auto &Details = std::get<RecoveryInfo_t>( Info );

            if ( ArchivedRevision && Details.Metadata.iRevision != *ArchivedRevision )
                return EnvelopeError_t{ "The archived recovery revision does not match the filename." };

            if ( bMetadataOnly )
                return RecoveryEnvelope_t{ std::move( Details ), {}, iVersion };

            auto Payload = File.read( nPayloadSize );
            const auto Trailing = File.read( 1 );

            if ( File.error() != QFileDevice::NoError )
                return EnvelopeError_t{ QString( "The recovery snapshot could not be read. %1" ).arg( File.errorString() ) };

            if ( Metadata.size() != nMetadataSize || Payload.size() != nPayloadSize || !Trailing.isEmpty() )
                return EnvelopeError_t{ "The recovery envelope size changed during reading.", true };

            if ( Checksum( HeaderView.first( PREFIX_SIZE ), Metadata, Payload ) != HeaderView.sliced( PREFIX_SIZE ) )
                return EnvelopeError_t{ "The recovery envelope checksum does not match.", true };

            return RecoveryEnvelope_t{ std::move( Details ), std::move( Payload ), iVersion };
        }

        QString LockProblem( const QLockFile &Lock )
        {
            switch ( Lock.error() )
            {
            case QLockFile::LockFailedError:
                return "The recovery snapshot is in use.";
            case QLockFile::PermissionError:
                return "The recovery storage directory does not allow writing.";
            default:
                return "The recovery snapshot could not be locked.";
            }
        }

        struct StoredIteration_t
        {
            RecordName_t Name;
            QString strPath;
            QString strMapKey;
            QDateTime SavedAt;
            qint64 nBytes;
        };

        QList<StoredIteration_t> StoredIterations( const QString &strDirectory )
        {
            QList<StoredIteration_t> ResultValue;

            for ( const auto &File : QDirListing( strDirectory, { "*.recovery" } ) )
            {
                const auto Name = ParseRecordName( File.fileName() );

                if ( Name.ID.isNull() )
                    continue;

                const auto Envelope = LoadEnvelope( File.filePath(), Name.ID, Name.Revision, true );

                if ( const auto *pRecord = std::get_if<RecoveryEnvelope_t>( &Envelope ) )
                {
                    QString strKey = pRecord->Info.Metadata.strSourcePath;
#if defined( Q_OS_WIN )
                    strKey = strKey.toCaseFolded();
#endif

                    if ( strKey.isEmpty() )
                        strKey = Name.ID.toString();

                    ResultValue.push_back( { Name, File.filePath(), std::move( strKey ), pRecord->Info.SavedAt, File.size() } );
                }
                else if ( std::get<EnvelopeError_t>( Envelope ).bMalformed )
                {
                    ResultValue.push_back( { Name, File.filePath(), Name.ID.toString(), {}, File.size() } );
                }
            }

            return ResultValue;
        }

        QString ArchiveHead( const QString &strPath, const QString &strArchived, QUuid ID, std::uint64_t iRevision )
        {
            QFile SourceValue( strPath );

            if ( !SourceValue.open( QIODevice::ReadOnly ) )
                return SourceValue.errorString();

            const QFileInfo Target( strArchived );

            if ( Target.exists() || Target.isSymLink() )
            {
                const auto Existing = LoadEnvelope( strArchived, ID, iRevision );
                QFile Copy( strArchived );

                if ( std::holds_alternative<RecoveryEnvelope_t>( Existing ) && Copy.open( QIODevice::ReadOnly ) &&
                     Copy.read( HEADER_SIZE ) == SourceValue.read( HEADER_SIZE ) )
                    return {};

                return "Another file already occupies the autosave iteration path.";
            }

            QSaveFile Copy( strArchived );
            Copy.setDirectWriteFallback( false );

            if ( !Copy.open( QIODevice::WriteOnly ) )
                return Copy.errorString();

            while ( !SourceValue.atEnd() )
            {
                const auto Block = SourceValue.read( 1024 * 1024 );

                if ( Block.isEmpty() || SourceValue.error() != QFileDevice::NoError )
                    return SourceValue.errorString();

                if ( Copy.write( Block ) != Block.size() )
                    return Copy.errorString();
            }

            return Copy.commit() ? QString{} : Copy.errorString();
        }

        QString RemoveArchive( const StoredIteration_t &Record )
        {
            const auto Verified = LoadEnvelope( Record.strPath, Record.Name.ID, Record.Name.Revision );

            if ( const auto *pProblem = std::get_if<EnvelopeError_t>( &Verified ) )
                return pProblem->strText;
#if defined( Q_OS_WIN )
            const CRecoveryFileLock Writer( Record.strPath );

            if ( !Writer.m_strError.isEmpty() )
                return Writer.m_strError;
#endif
            QFile File( Record.strPath );

            return File.remove() ? QString{} : File.errorString();
        }

        QString TrimHistory( const QString &strDirectory, int nIterations, qint64 nByteLimit )
        {
            auto Records = StoredIterations( strDirectory );
            std::ranges::sort( Records, []( const auto &A, const auto &B )
                               {
                                   if ( A.Name.Revision.has_value() != B.Name.Revision.has_value() )
                                       return !A.Name.Revision;

                                   return std::tie( A.SavedAt, A.Name.Revision, A.Name.ID ) > std::tie( B.SavedAt, B.Name.Revision, B.Name.ID );
                               } );

            qint64 nTotal{};
            std::map<QString, int> Counts;
            std::map<QUuid, QString> Fallbacks;
            QList<const StoredIteration_t *> Optional;
            QString strWarning;
            auto fnRemove = [&]( const StoredIteration_t &Record ) -> bool
            {
                const auto ID = Record.Name.ID;
                auto [Fallback, bInserted] = Fallbacks.try_emplace( ID );
                const auto strHead = RecordPath( strDirectory, ID );

                if ( bInserted && QFileInfo::exists( strHead ) && std::holds_alternative<EnvelopeError_t>( LoadEnvelope( strHead, ID ) ) )
                {
                    for ( const auto &Candidate : Records )
                    {
                        if ( Candidate.Name.ID == ID && Candidate.Name.Revision &&
                             std::holds_alternative<RecoveryDraft_t>( CRecoveryStore( strDirectory ).Read( ID, Candidate.Name.Revision ) ) )
                        {
                            Fallback->second = Candidate.strPath;

                            break;
                        }
                    }
                }

                if ( Fallback->second == Record.strPath )
                    return false;

                const auto strProblem = RemoveArchive( Record );

                if ( strWarning.isEmpty() )
                    strWarning = strProblem;

                return strProblem.isEmpty();
            };

            for ( const auto &Record : Records )
            {
                const auto nCount = ++Counts[Record.strMapKey];

                if ( Record.Name.Revision )
                {
                    if ( nCount > nIterations )
                    {
                        if ( fnRemove( Record ) )
                            continue;
                    }
                    else
                    {
                        Optional.push_front( &Record );
                    }
                }

                nTotal += Record.nBytes;
            }

            for ( const auto *pRecord : Optional )
            {
                if ( nTotal <= nByteLimit )
                    break;

                if ( fnRemove( *pRecord ) )
                    nTotal -= pRecord->nBytes;
            }

            if ( nTotal > nByteLimit )
                return QStringLiteral( "The remaining recovery drafts exceed the autosave disk space limit. " ) + strWarning;

            return strWarning;
        }
    }

    CRecoveryStore::CRecoveryStore()
        : CRecoveryStore( DefaultDirectory() )
    {
    }

    CRecoveryStore::CRecoveryStore( QString strDirectory, int nIterations, qint64 nByteLimit )
        : m_strDirectory( strDirectory.isEmpty() ? QString{} : CanonicalPath( strDirectory ) ),
          m_nIterations( std::max( nIterations, 1 ) ), m_nByteLimit( std::max<qint64>( nByteLimit, 1 ) )
    {
    }

    bool CRecoveryStore::Contains( QUuid ID ) const
    {
        return !m_strDirectory.isEmpty() && !ID.isNull() && IsRecoveryFile( QFileInfo( RecordPath( m_strDirectory, ID ) ) );
    }

    QString CRecoveryStore::Save( RecoveryMetadata_t Metadata, const MapFile_t &Snapshot, QString *pRetentionProblem ) const
    {
        if ( m_strDirectory.isEmpty() )
            return "The per-user recovery storage directory is unavailable.";

        if ( const auto strProblem = ValidateMetadata( Metadata ); !strProblem.isEmpty() )
            return strProblem;

        if ( !Metadata.strSourcePath.isEmpty() )
            Metadata.strSourcePath = CanonicalPath( Metadata.strSourcePath );

        if ( Metadata.TextureMounts )
        {
            for ( auto &strPath : *Metadata.TextureMounts )
                strPath = CanonicalPath( strPath );
        }

        if ( const auto strProblem = ValidateMetadata( Metadata ); !strProblem.isEmpty() )
            return strProblem;

        auto Serialized = WriteRecoveryPayload( Snapshot );

        if ( const auto *pError = std::get_if<MapFileError_t>( &Serialized ) )
            return QString( "The recovery map could not be serialized. %1" ).arg( QString::fromStdString( pError->strMessage ) );

        const auto &strBytes = std::get<std::string>( Serialized );

        if ( strBytes.empty() || strBytes.size() > MAX_MAP_FILE_BYTES )
            return "The recovery map is outside the supported size limits.";

        const QByteArrayView Payload( strBytes.data(), static_cast<qsizetype>( strBytes.size() ) );

        constexpr auto OWNER_PERMISSIONS = QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner;

        if ( !QDir().mkpath( m_strDirectory, OWNER_PERMISSIONS ) )
            return "The recovery storage directory could not be created.";

        QLockFile DirectoryLock( QDir( m_strDirectory ).filePath( ".project-w-autosave.lock" ) );
        DirectoryLock.setStaleLockTime( 0 );

        if ( !DirectoryLock.tryLock( LOCK_WAIT_MILLISECONDS ) )
            return LockProblem( DirectoryLock );

        const auto strPath = RecordPath( m_strDirectory, Metadata.ID );
        QLockFile Lock( strPath + ".lock" );
        Lock.setStaleLockTime( 0 );

        if ( !Lock.tryLock( LOCK_WAIT_MILLISECONDS ) )
            return LockProblem( Lock );

        std::optional<std::uint64_t> PreviousRevision;
        const QFileInfo Existing( strPath );

        if ( Existing.exists() || Existing.isSymLink() )
        {
            const auto Previous = LoadEnvelope( strPath, Metadata.ID );

            if ( const auto *pOld = std::get_if<RecoveryEnvelope_t>( &Previous ) )
            {
                if ( pOld->Info.Metadata.iRevision >= Metadata.iRevision )
                    return "A recovery snapshot at least as recent is already stored for this map.";

                PreviousRevision = pOld->Info.Metadata.iRevision;
            }
            else if ( const auto &Error = std::get<EnvelopeError_t>( Previous ); !Error.bMalformed )
            {
                return Error.strText;
            }
        }

        const auto Details = WriteMetadata( Metadata );

        if ( Details.size() > MAX_METADATA_BYTES )
            return "The recovery metadata exceeds the maximum stored size.";

        const auto Header = WriteHeader( Details, Payload );
        qint64 nLatestBytes = Header.size() + Details.size() + Payload.size();

        for ( const auto &Record : StoredIterations( m_strDirectory ) )
            if ( !Record.Name.Revision && Record.Name.ID != Metadata.ID )
                nLatestBytes += Record.nBytes;

        if ( nLatestBytes > m_nByteLimit )
            return "The latest recovery drafts would exceed the autosave disk space limit. Increase the limit or discard an unused draft.";

        QSaveFile File( strPath );
        File.setDirectWriteFallback( false );

        if ( !File.open( QIODevice::WriteOnly ) || File.write( Header ) != Header.size() ||
             File.write( Details ) != Details.size() || File.write( Payload.data(), Payload.size() ) != Payload.size() )
            return QString( "The recovery snapshot could not be saved. %1" ).arg( File.errorString() );

        if ( PreviousRevision && m_nIterations > 1 && Existing.size() <= m_nByteLimit - nLatestBytes )
        {
            const auto strArchived = RecordPath( m_strDirectory, Metadata.ID, PreviousRevision );

            if ( const auto strProblem = ArchiveHead( strPath, strArchived, Metadata.ID, *PreviousRevision ); !strProblem.isEmpty() )
                return QString( "The previous autosave iteration could not be retained. %1" ).arg( strProblem );
        }
#if defined( Q_OS_WIN )
        const CRecoveryFileLock Writer( strPath );

        if ( !Writer.m_strError.isEmpty() )
            return Writer.m_strError;
#endif

        if ( !File.commit() )
            return QString( "The recovery snapshot could not be saved. %1" ).arg( File.errorString() );

        const auto strProblem = TrimHistory( m_strDirectory, m_nIterations, m_nByteLimit );

        if ( pRetentionProblem )
            *pRetentionProblem = strProblem;

        return {};
    }

    QString CRecoveryStore::EnforceLimits() const
    {
        if ( m_strDirectory.isEmpty() || !QFileInfo::exists( m_strDirectory ) )
            return {};

        QLockFile Lock( QDir( m_strDirectory ).filePath( ".project-w-autosave.lock" ) );
        Lock.setStaleLockTime( 0 );

        if ( !Lock.tryLock( LOCK_WAIT_MILLISECONDS ) )
            return LockProblem( Lock );

        return TrimHistory( m_strDirectory, m_nIterations, m_nByteLimit );
    }

    RecoveryListing_t CRecoveryStore::List() const
    {
        RecoveryListing_t ResultValue;

        if ( m_strDirectory.isEmpty() )
            return { {}, "The per-user recovery storage directory is unavailable." };

        const QFileInfo Directory( m_strDirectory );

        if ( !Directory.exists() )
            return ResultValue;

        if ( !Directory.isDir() || !Directory.isReadable() )
            return { {}, "The recovery storage directory could not be read." };

        for ( const auto &File : QDirListing( m_strDirectory, { "*.recovery" } ) )
        {
            const auto Name = ParseRecordName( File.fileName() );

            if ( Name.ID.isNull() )
                continue;

            auto Envelope = LoadEnvelope( File.filePath(), Name.ID, Name.Revision, true );

            if ( auto *pCurrent = std::get_if<RecoveryEnvelope_t>( &Envelope ) )
                ResultValue.Entries.push_back( { Name.ID, std::move( pCurrent->Info ), {}, Name.Revision, m_strDirectory } );
            else if ( !Name.Revision || std::get<EnvelopeError_t>( Envelope ).bMalformed )
                ResultValue.Entries.push_back( { Name.ID, std::nullopt, std::get<EnvelopeError_t>( std::move( Envelope ) ).strText, Name.Revision, m_strDirectory } );
        }

        std::ranges::sort( ResultValue.Entries, []( const auto &A, const auto &B )
                           {
                               if ( A.Info && B.Info && A.Info->SavedAt != B.Info->SavedAt )
                                   return A.Info->SavedAt > B.Info->SavedAt;

                               if ( A.Info.has_value() != B.Info.has_value() )
                                   return A.Info.has_value();

                               if ( A.ID != B.ID )
                                   return A.ID < B.ID;

                               if ( A.ArchivedRevision.has_value() != B.ArchivedRevision.has_value() )
                                   return !A.ArchivedRevision;

                               return A.ArchivedRevision > B.ArchivedRevision;
                           } );

        return ResultValue;
    }

    RecoveryReadResult CRecoveryStore::Read( QUuid ID, std::optional<std::uint64_t> ArchivedRevision ) const
    {
        if ( m_strDirectory.isEmpty() )
            return QString( "The per-user recovery storage directory is unavailable." );

        if ( ID.isNull() )
            return QString( "The recovery ID is invalid." );

        auto Loaded = LoadEnvelope( RecordPath( m_strDirectory, ID, ArchivedRevision ), ID, ArchivedRevision );

        if ( auto *pError = std::get_if<EnvelopeError_t>( &Loaded ) )
            return std::move( pError->strText );

        auto &Envelope = std::get<RecoveryEnvelope_t>( Loaded );
        const std::string_view strPayload( Envelope.Payload.constData(), static_cast<std::size_t>( Envelope.Payload.size() ) );
        auto Map = Envelope.iVersion == RMF_ENVELOPE_VERSION ? ReadRMF( strPayload ) : ReadRecoveryPayload( strPayload );

        if ( const auto *pError = std::get_if<MapFileError_t>( &Map ) )
            return QString( "The recovery map could not be decoded. %1" ).arg( QString::fromStdString( pError->strMessage ) );

        return RecoveryDraft_t{ std::move( Envelope.Info ), std::get<MapFile_t>( std::move( Map ) ) };
    }

    QString CRecoveryStore::Discard( QUuid ID, std::optional<std::uint64_t> ExpectedRevision,
                                     std::optional<std::uint64_t> ArchivedRevision, QByteArray Damage ) const
    {
        return Release( ID, ExpectedRevision, ArchivedRevision, false, Damage );
    }

    QByteArray CRecoveryStore::DamagedFingerprint( QUuid ID, std::optional<std::uint64_t> ExpectedRevision,
                                                   std::optional<std::uint64_t> ArchivedRevision ) const
    {
        const auto strPath = RecordPath( m_strDirectory, ID, ArchivedRevision );
        const auto Snapshot = LoadEnvelope( strPath, ID, ArchivedRevision );
        const auto *pError = std::get_if<EnvelopeError_t>( &Snapshot );

        if ( !pError || !pError->bMalformed )
            return {};

        if ( ExpectedRevision )
        {
            const auto Metadata = LoadEnvelope( strPath, ID, ArchivedRevision, true );
            const auto *pCurrent = std::get_if<RecoveryEnvelope_t>( &Metadata );

            if ( !pCurrent || pCurrent->Info.Metadata.iRevision != ExpectedRevision )
                return {};
        }

        QFile File( strPath );
        QCryptographicHash Hash( QCryptographicHash::Sha256 );

        return File.open( QIODevice::ReadOnly ) && Hash.addData( &File ) ? Hash.result() : QByteArray{};
    }

    QString CRecoveryStore::Finish( QUuid ID, std::uint64_t iExpectedRevision ) const
    {
        return Release( ID, iExpectedRevision, {}, true );
    }

    QString CRecoveryStore::Release( QUuid ID, std::optional<std::uint64_t> ExpectedRevision,
                                     std::optional<std::uint64_t> ArchivedRevision, bool bRetain, const QByteArray &Damage ) const
    {
        if ( m_strDirectory.isEmpty() )
            return "The per-user recovery storage directory is unavailable.";

        if ( ID.isNull() )
            return "The recovery ID is invalid.";

        const QFileInfo Directory( m_strDirectory );

        if ( !Directory.exists() )
            return {};

        if ( !Directory.isDir() )
            return "The recovery storage location is not a directory.";

        QLockFile DirectoryLock( QDir( m_strDirectory ).filePath( ".project-w-autosave.lock" ) );
        DirectoryLock.setStaleLockTime( 0 );

        if ( !DirectoryLock.tryLock( LOCK_WAIT_MILLISECONDS ) )
            return LockProblem( DirectoryLock );

        const auto strPath = RecordPath( m_strDirectory, ID, ArchivedRevision );
        QLockFile Lock( RecordPath( m_strDirectory, ID ) + ".lock" );
        Lock.setStaleLockTime( 0 );

        if ( !Lock.tryLock( LOCK_WAIT_MILLISECONDS ) )
            return LockProblem( Lock );

        const QFileInfo FileInfo( strPath );

        if ( !FileInfo.exists() && !FileInfo.isSymLink() )
            return {};

        if ( !IsRecoveryFile( FileInfo ) )
            return "The recovery snapshot is not a regular file.";

        const auto Loaded = LoadEnvelope( strPath, ID, ArchivedRevision );

        if ( const auto *pCurrent = std::get_if<RecoveryEnvelope_t>( &Loaded ) )
        {
            const auto iRevision = pCurrent->Info.Metadata.iRevision;

            if ( !ExpectedRevision || !Damage.isEmpty() )
                return "The recovery snapshot is readable now. The current snapshot was kept.";

            if ( iRevision != *ExpectedRevision )
                return QString( "The recovery snapshot changed from revision %1 to %2. The current snapshot was kept." )
                    .arg( static_cast<qulonglong>( *ExpectedRevision ) )
                    .arg( static_cast<qulonglong>( iRevision ) );
        }
        else
        {
            const auto &Error = std::get<EnvelopeError_t>( Loaded );

            if ( !Damage.isEmpty() && DamagedFingerprint( ID, ExpectedRevision, ArchivedRevision ) != Damage )
                return "The damaged autosave changed since it was selected.";

            if ( ExpectedRevision && Damage.isEmpty() )
                return QString( "The recovery snapshot revision could not be verified. %1" ).arg( Error.strText );

            if ( !Error.bMalformed )
                return Error.strText;
        }

        QFile File( strPath );

        if ( bRetain )
        {
            const auto strArchive = RecordPath( m_strDirectory, ID, ExpectedRevision );

            if ( const auto strProblem = ArchiveHead( strPath, strArchive, ID, *ExpectedRevision ); !strProblem.isEmpty() )
                return strProblem;
        }
        else if ( !ArchivedRevision && ExpectedRevision && Damage.isEmpty() )
        {
            for ( const auto &Record : StoredIterations( m_strDirectory ) )
            {
                if ( Record.Name.ID == ID && Record.Name.Revision && *Record.Name.Revision <= *ExpectedRevision )
                {
                    if ( const auto strProblem = RemoveArchive( Record ); !strProblem.isEmpty() )
                        return strProblem;
                }
            }
        }
#if defined( Q_OS_WIN )
        const CRecoveryFileLock Writer( strPath );

        if ( !Writer.m_strError.isEmpty() )
            return Writer.m_strError;
#endif

        if ( !File.remove() )
            return QString( "The recovery snapshot could not be discarded. %1" ).arg( File.errorString() );

        return bRetain ? TrimHistory( m_strDirectory, m_nIterations, m_nByteLimit ) : QString{};
    }
}
