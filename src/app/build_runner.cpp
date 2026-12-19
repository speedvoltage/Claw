#include "build_runner.h"
#include "compile_staging.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QPointer>
#include <QProcess>
#include <QSaveFile>
#include <QTimer>
#include <QTemporaryFile>

#include <algorithm>
#include <limits>
#include <utility>

#if defined( Q_OS_WIN )
#include <QtCore/qt_windows.h>
#elif defined( Q_OS_UNIX )
#include <cerrno>
#include <csignal>
#if defined( Q_OS_LINUX )
#include <sys/syscall.h>
#endif
#include <sys/types.h>
#include <unistd.h>
#endif

namespace pble
{
    namespace
    {
        constexpr qsizetype TRANSCRIPT_LIMIT = 1024 * 1024;
        constexpr qsizetype TRANSFER_CHUNK = 128 * 1024;
        constexpr qint64 READ_CHUNK = 16384;
        constexpr int TERMINATION_GRACE_MS = 1000;
#if defined( Q_OS_LINUX ) && defined( SYS_pidfd_open ) && defined( SYS_pidfd_send_signal )
        constexpr unsigned PROCESS_GROUP_SIGNAL = 1U << 2;
#endif

        class COutputDecoder final : public QStringDecoder
        {
        public:
            using QStringDecoder::QStringDecoder;

            bool Incomplete() const
            {
                return state.remainingChars != 0;
            }
        };

        struct Transfer_t
        {
            Transfer_t( const QString &strSourcePath, const QString &strDestinationPath )
                : SourceValue( strSourcePath ), Destination( strDestinationPath )
            {
                Destination.setDirectWriteFallback( false );
            }

            QFile SourceValue;
            QSaveFile Destination;
            QByteArray BytesValue{ TRANSFER_CHUNK, Qt::Uninitialized };
        };

#if defined( Q_OS_WIN )
        std::wstring NativeExecutable( const QString &strPath )
        {
            auto strNative = QDir::toNativeSeparators( QDir::cleanPath( strPath ) );

            if ( strNative.size() >= MAX_PATH && !strNative.startsWith( "\\\\?\\" ) && !strNative.startsWith( "\\\\.\\" ) )
            {
                strNative = strNative.startsWith( "\\\\" ) ? "\\\\?\\UNC\\" + strNative.mid( 2 ) : "\\\\?\\" + strNative;
            }

            return strNative.toStdWString();
        }
#endif

        bool DirectoryExists( const QString &strPath )
        {
            return !strPath.isEmpty() && !strPath.contains( QChar::Null ) && QFileInfo( strPath ).isDir();
        }

        bool FileExists( const QString &strPath )
        {
            return !strPath.isEmpty() && !strPath.contains( QChar::Null ) && QFileInfo( strPath ).isFile();
        }

        QString ExecutableError( const BuildProgram_t &Program )
        {
            if ( Program.strExecutable.isEmpty() || Program.strExecutable.contains( QChar::Null ) ||
                 !QDir::isAbsolutePath( Program.strExecutable ) )
            {
                return QStringLiteral( "Choose an absolute executable path." );
            }

            const QFileInfo Executable( Program.strExecutable );

            if ( !Executable.isFile() || !Executable.isExecutable() )
                return QStringLiteral( "Executable %1 is missing or cannot be run." ).arg( Program.strExecutable );
#if defined( Q_OS_WIN )
            if ( Executable.suffix().compare( QStringLiteral( "exe" ), Qt::CaseInsensitive ) != 0 )
                return QStringLiteral( "Choose a Windows .exe to run directly." );
#endif

            if ( std::ranges::any_of( Program.Arguments, []( const QString &strValue )
                                      {
                                          return strValue.contains( QChar::Null );
                                      } ) )
                return QStringLiteral( "A command argument contains an invalid null character." );

            return {};
        }

        class CBuildTranscript
        {
        public:
            QString Visible() const
            {
                return m_bTruncated ? QStringLiteral( "[Earlier output truncated]\n" ) + m_strLog : m_strLog;
            }

            QString Read( quint64 &iPosition, qsizetype iMaxCharacters ) const
            {
                if ( iMaxCharacters < 2 )
                    return {};

                const auto iFirst = m_iRecorded - static_cast<quint64>( m_strLog.size() );
                const bool bSkipped = iPosition < iFirst;

                if ( bSkipped && m_pArchive )
                {
                    const auto nCount = static_cast<qsizetype>( std::min( iFirst - iPosition, static_cast<quint64>( iMaxCharacters ) ) );
                    QString strPart( nCount, Qt::Uninitialized );
                    const auto nBytes = static_cast<qint64>( nCount ) * 2;

                    if ( m_pArchive->seek( static_cast<qint64>( iPosition ) * 2 ) && m_pArchive->read( reinterpret_cast<char *>( strPart.data() ), nBytes ) == nBytes )
                    {
                        if ( strPart.back().isHighSurrogate() )
                            strPart.chop( 1 );

                        iPosition += static_cast<quint64>( strPart.size() );

                        return strPart;
                    }
                }

                iPosition = std::clamp( iPosition, iFirst, m_iRecorded );
                const auto iStart = static_cast<qsizetype>( iPosition - iFirst );
                auto nCount = std::min( iMaxCharacters, m_strLog.size() - iStart );

                if ( nCount && iStart + nCount < m_strLog.size() && m_strLog.at( iStart + nCount ).isLowSurrogate() )
                    --nCount;

                iPosition += static_cast<quint64>( nCount );
                const auto strPart = m_strLog.mid( iStart, nCount );

                if ( !bSkipped )
                    return strPart;

                const auto strError = m_pArchive ? m_pArchive->errorString() : m_strArchiveError;

                return ( strError.isEmpty() ? QStringLiteral( "\n[Earlier output truncated]\n" ) : QStringLiteral( "\n[Earlier output truncated: %1]\n" ).arg( strError ) ) + strPart;
            }

            BuildRunner::TranscriptReader RetainedReader() const
            {
                // Peter: The terminal can still be draining this build when the next one starts.
                // Capture the visible tail by value and share ownership of its archive.
                return [*this]( quint64 &iPosition, qsizetype nCount )
                {
                    return Read( iPosition, nCount );
                };
            }

            void Append( const QString &strText, bool bRetainFullTranscript )
            {
                m_iRecorded += static_cast<quint64>( strText.size() );
                m_strLog += strText;

                if ( m_strLog.size() > TRANSCRIPT_LIMIT )
                {
                    auto iRemove = m_strLog.size() - TRANSCRIPT_LIMIT;

                    if ( m_strLog.at( iRemove ).isLowSurrogate() )
                        ++iRemove;

                    if ( bRetainFullTranscript && m_strArchiveError.isEmpty() )
                    {
                        if ( !m_pArchive )
                        {
                            m_pArchive = std::make_shared<QTemporaryFile>( QDir::temp().filePath( "pble-compile-XXXXXX.log" ) );

                            if ( !m_pArchive->open() )
                                m_strArchiveError = m_pArchive->errorString();
                        }

                        const auto iOffset = static_cast<qint64>( m_iRecorded - static_cast<quint64>( m_strLog.size() ) ) * 2;
                        const auto nBytes = static_cast<qint64>( iRemove ) * 2;

                        if ( m_strArchiveError.isEmpty() && ( !m_pArchive->seek( iOffset ) ||
                                                              m_pArchive->write( reinterpret_cast<const char *>( m_strLog.constData() ), nBytes ) != nBytes ) )
                            m_strArchiveError = m_pArchive->errorString();

                        if ( !m_strArchiveError.isEmpty() )
                            m_pArchive.reset();
                    }

                    m_strLog.remove( 0, iRemove );
                    m_bTruncated = true;
                }
            }

        private:
            QString m_strLog;
            std::shared_ptr<QTemporaryFile> m_pArchive;
            QString m_strArchiveError;
            quint64 m_iRecorded{};
            bool m_bTruncated{};
        };
    }

    struct BuildRunner::State_t
    {
        enum class Activity
        {
            Advance,
            Copy,
            Process
        };

        struct Run_t
        {
            BuildPlan_t Plan;
            QString strDirectory;
            QString strStepDirectory;
            qsizetype iNextStep{};
            qsizetype iActiveStep = -1;
            Activity ActivityValue = Activity::Advance;
            bool bCancelRequested{};
            bool bScopeFallbackReported{};
        };

        explicit State_t( BuildRunner &Runner )
            : Owner( Runner ), Process( &Runner ), StopTimer( &Runner )
        {
            StopTimer.setSingleShot( true );
            QObject::connect( &StopTimer, &QTimer::timeout, &Owner, [this]
                              {
                                  if ( Processing() )
                                      ForceStopProcess();
                              } );

            QObject::connect( &Process, &QProcess::readyReadStandardOutput, &Owner, [this]
                              {
                                  if ( Processing() )
                                      ReadOutput();
                              } );

            QObject::connect( &Process, &QProcess::started, &Owner, [this]
                              {
                                  if ( !Processing() )
                                      return;

                                  BeginScope();

                                  if ( Run->bCancelRequested )
                                      StopProcess();
                              } );

            QObject::connect( &Process, &QProcess::finished, &Owner, [this]( int iExitCode, QProcess::ExitStatus ExitStatus )
                              {
                                  if ( Processing() )
                                      ProcessFinished( iExitCode, ExitStatus );
                              } );

            QObject::connect( &Process, &QProcess::errorOccurred, &Owner, [this]( QProcess::ProcessError Error )
                              {
                                  if ( Processing() )
                                      ProcessError( Error );
                              } );
        }

        ~State_t()
        {
            QObject::disconnect( &Process, nullptr, &Owner, nullptr );
            StopTimer.stop();

            if ( Process.state() != QProcess::NotRunning )
            {
                ForceStopProcess();
                Process.waitForFinished( TERMINATION_GRACE_MS );
            }

            ReleaseScope();
        }

        bool Processing() const
        {
            return Run && Run->ActivityValue == Activity::Process;
        }

        bool Current( quint64 iVersion ) const
        {
            return Run && iVersion == iGeneration;
        }

        bool Start( BuildPlan_t Plan )
        {
            if ( Run )
                return false;

            ++iGeneration;
            TranscriptBuffer = {};
            Run.emplace( Run_t{} );
            Elapsed.start();
            Run->Plan = std::move( Plan );
            ScheduleAdvance();
            NotifyTranscript();

            return true;
        }

        void Cancel()
        {
            if ( !Run || Run->bCancelRequested )
                return;

            Run->bCancelRequested = true;
            Record( QStringLiteral( "\nCancellation requested.\n" ) );

            if ( Processing() )
            {
                if ( Process.state() == QProcess::Running )
                    StopProcess();
                else if ( !StopTimer.isActive() )
                    StopTimer.start( TERMINATION_GRACE_MS );
            }
            else
            {
                Finish( BuildStatus::Cancelled, QStringLiteral( "Build cancelled." ) );
            }
        }

        void NotifyTranscript()
        {
            if ( bNotificationPending )
                return;

            bNotificationPending = true;
            QTimer::singleShot( 0, &Owner, [this]
                                {
                                    bNotificationPending = false;

                                    emit Owner.transcriptChanged();
                                } );
        }

        void Record( const QString &strText )
        {
            if ( strText.isEmpty() )
                return;

            TranscriptBuffer.Append( strText, Run->Plan.bRetainFullTranscript );
            NotifyTranscript();
        }

        void ScheduleAdvance()
        {
            Run->ActivityValue = Activity::Advance;
            const auto iVersion = iGeneration;
            QTimer::singleShot( 0, &Owner, [this, iVersion]
                                {
                                    if ( Current( iVersion ) && !Run->bCancelRequested )
                                        Advance();
                                } );
        }

        void Advance()
        {
            if ( Run->iNextStep == 0 )
            {
                const auto strDirectory = Run->Plan.strWorkingDirectory;

                if ( !QDir::isAbsolutePath( strDirectory ) || !DirectoryExists( strDirectory ) )
                {
                    Finish( BuildStatus::Failed, QStringLiteral( "Choose an existing, absolute build working directory." ) );

                    return;
                }

                Run->strDirectory = QDir::cleanPath( strDirectory );
            }

            const auto &Steps = Run->Plan.Steps;

            if ( Run->iActiveStep >= 0 )
            {
                const auto &Previous = Steps[Run->iActiveStep];

                if ( Previous.bEnsureFile && !VerifyOutput( { Previous.strPostFile }, Run->strStepDirectory ) )
                    return;

                const auto iVersion = iGeneration;
                const QPointer<BuildRunner> pGuard( &Owner );

                emit Owner.stepSucceeded( Run->iActiveStep );

                if ( !pGuard || !Current( iVersion ) || Run->bCancelRequested )
                    return;
            }

            while ( Run->iNextStep < Steps.size() && !Steps[Run->iNextStep].bEnabled )
                ++Run->iNextStep;

            if ( Run->iNextStep == Steps.size() )
            {
                Finish( BuildStatus::Succeeded, QStringLiteral( "Build completed." ) );

                return;
            }

            Run->iActiveStep = Run->iNextStep++;
            Run->strStepDirectory = Run->strDirectory;
            const auto &Step = Steps[Run->iActiveStep];
            const auto strName = Step.strName.isEmpty() ? QStringLiteral( "Step %1" ).arg( Run->iActiveStep + 1 ) : Step.strName;
            Record( QStringLiteral( "\n[%1]\n" ).arg( strName ) );
            const auto iVersion = iGeneration;
            const QPointer<BuildRunner> pGuard( &Owner );

            emit Owner.stepStarted( Run->iActiveStep, strName );

            if ( !pGuard || !Current( iVersion ) )
                return;

            const auto OperationValue = Step.OperationValue;
            std::visit( [this]( const auto &Value )
                        {
                            Execute( Value );
                        },
                        OperationValue );
        }

        QString Resolved( const QString &strPath, const QString &strDirectory = {} ) const
        {
            return strPath.isEmpty() || strPath.contains( QChar::Null ) ? QString{} : QDir::cleanPath( QDir( strDirectory.isEmpty() ? Run->strDirectory : strDirectory ).absoluteFilePath( strPath ) );
        }

        void Execute( const BuildChangeDirectory_t &Command )
        {
            const auto strDirectory = Resolved( Command.strPath );

            if ( !DirectoryExists( strDirectory ) )
            {
                Finish( BuildStatus::Failed, QStringLiteral( "Working directory %1 does not exist." ).arg( Command.strPath ) );

                return;
            }

            Run->strDirectory = strDirectory;
            Run->strStepDirectory = strDirectory;
            Record( QStringLiteral( "Working directory is now %1\n" ).arg( strDirectory ) );
            ScheduleAdvance();
        }

        bool VerifyOutput( const BuildCheck_t &Command, const QString &strDirectory = {} )
        {
            const auto strPath = Resolved( Command.strPath, strDirectory );

            if ( FileExists( strPath ) )
            {
                Record( QStringLiteral( "Verified output %1\n" ).arg( strPath ) );
            }
            else if ( Command.bRequired )
            {
                Finish( BuildStatus::Failed, QStringLiteral( "Required output %1 is missing." ).arg( Command.strPath ) );

                return false;
            }
            else
            {
                Record( QStringLiteral( "Optional output %1 is missing.\n" ).arg( Command.strPath ) );
            }

            return true;
        }

        void Execute( const BuildCheck_t &Command )
        {
            if ( VerifyOutput( Command ) )
                ScheduleAdvance();
        }

        void Execute( const BuildRename_t &Command )
        {
            QFile SourceValue( Resolved( Command.strSource ) );
            const auto strDestination = Resolved( Command.strDestination );

            if ( !FileExists( SourceValue.fileName() ) || strDestination.isEmpty() || !SourceValue.rename( strDestination ) )
            {
                Finish( BuildStatus::Failed, QStringLiteral( "Could not rename %1 to %2. %3" )
                                                 .arg( Command.strSource, Command.strDestination, SourceValue.errorString() ) );

                return;
            }

            Record( QStringLiteral( "Renamed %1 to %2\n" ).arg( Command.strSource, strDestination ) );
            ScheduleAdvance();
        }

        void Execute( const BuildDelete_t &Command )
        {
            QFile File( Resolved( Command.strPath ) );

            if ( !FileExists( File.fileName() ) || !File.remove() )
            {
                Finish( BuildStatus::Failed, QStringLiteral( "Could not delete %1. %2" ).arg( Command.strPath, File.errorString() ) );

                return;
            }

            Record( QStringLiteral( "Deleted %1\n" ).arg( File.fileName() ) );
            ScheduleAdvance();
        }

        void Execute( const BuildCopy_t &Command )
        {
            const auto strSource = Resolved( Command.strSource );
            const auto strDestination = Resolved( Command.strDestination );

            if ( !FileExists( strSource ) || strDestination.isEmpty() )
            {
                Finish( BuildStatus::Failed, QStringLiteral( "Cannot copy missing output or use an empty destination." ) );

                return;
            }

            const auto strCanonicalSource = QFileInfo( strSource ).canonicalFilePath();

            if ( strSource == strDestination || ( !strCanonicalSource.isEmpty() && strCanonicalSource == QFileInfo( strDestination ).canonicalFilePath() ) )
            {
                Record( QStringLiteral( "Output is already at %1\n" ).arg( strDestination ) );
                ScheduleAdvance();

                return;
            }

            pTransfer = std::make_unique<Transfer_t>( strSource, strDestination );

            if ( !pTransfer->SourceValue.open( QIODevice::ReadOnly ) )
            {
                FailCopy( pTransfer->SourceValue.errorString() );

                return;
            }

            if ( !pTransfer->Destination.open( QIODevice::WriteOnly ) )
            {
                FailCopy( pTransfer->Destination.errorString() );

                return;
            }

            Run->ActivityValue = Activity::Copy;
            ScheduleCopy();
        }

        void ScheduleCopy()
        {
            const auto iVersion = iGeneration;
            QTimer::singleShot( 0, &Owner, [this, iVersion]
                                {
                                    if ( Current( iVersion ) && Run->ActivityValue == Activity::Copy )
                                        CopyChunk();
                                } );
        }

        void CopyChunk()
        {
            const auto nSize = pTransfer->SourceValue.read( pTransfer->BytesValue.data(), pTransfer->BytesValue.size() );

            if ( nSize < 0 )
            {
                FailCopy( pTransfer->SourceValue.errorString() );
            }
            else if ( nSize == 0 )
            {
                if ( !pTransfer->Destination.commit() )
                {
                    FailCopy( pTransfer->Destination.errorString() );

                    return;
                }

                Record( QStringLiteral( "Copied output to %1\n" ).arg( pTransfer->Destination.fileName() ) );
                pTransfer.reset();
                ScheduleAdvance();
            }
            else if ( pTransfer->Destination.write( pTransfer->BytesValue.constData(), nSize ) != nSize )
            {
                FailCopy( pTransfer->Destination.errorString() );
            }
            else
            {
                ScheduleCopy();
            }
        }

        void FailCopy( const QString &strError )
        {
            Finish( BuildStatus::Failed, QStringLiteral( "Could not copy %1 to %2. %3" )
                                             .arg( pTransfer->SourceValue.fileName(), pTransfer->Destination.fileName(), strError ) );
        }

        bool Prepare( QProcess &Target, const BuildProgram_t &Command )
        {
            const auto strError = ExecutableError( Command );

            if ( !strError.isEmpty() )
            {
                Finish( BuildStatus::Failed, strError );

                return false;
            }

            const auto strDirectory = Command.strWorkingDirectory.isEmpty() ? Run->strDirectory : Resolved( Command.strWorkingDirectory );

            if ( !DirectoryExists( strDirectory ) )
            {
                Finish( BuildStatus::Failed,
                        QStringLiteral( "Working directory %1 does not exist." ).arg( Command.strWorkingDirectory ) );

                return false;
            }

            auto Arguments = Command.Arguments;
            const QDir Working( strDirectory );

            for ( const auto &File : Run->Plan.InputFallbacks )
            {
                if ( File.iStep != Run->iActiveStep || File.iArgument < 0 || File.iArgument >= Arguments.size() )
                    continue;

                auto &strArgument = Arguments[File.iArgument];

                if ( !QFileInfo( Working, strArgument ).isFile() && QFileInfo( File.strSourcePath ).isFile() )
                    strArgument = File.strSourcePath;

                const auto strActual = Working.absoluteFilePath( strArgument );

                if ( !File.strPrefixFile.isEmpty() && QFileInfo( strActual ).isFile() )
                {
                    if ( !StageTextureLights( { File.strPrefixFile, strActual }, File.strMergedFile ) )
                    {
                        Finish( BuildStatus::Failed, QStringLiteral( "Could not stage texture light definitions from %1." ).arg( strActual ) );

                        return false;
                    }

                    strArgument = File.strMergedFile;
                }
            }

            Target.setProgram( Command.strExecutable );
            Target.setArguments( Arguments );
            Target.setWorkingDirectory( strDirectory );
            Run->strStepDirectory = strDirectory;
            Target.setProcessEnvironment( Command.Environment.value_or( Run->Plan.Environment ) );
            Target.setStandardInputFile( QProcess::nullDevice() );
#if defined( Q_OS_WIN )
            if ( QDir::cleanPath( strDirectory ).size() >= MAX_PATH )
            {
                Finish( BuildStatus::Failed, QStringLiteral( "Choose a Windows build working directory shorter than 260 characters." ) );

                return false;
            }

            const bool bExternalWindow = &Target == &Process && !Run->Plan.Steps[Run->iActiveStep].UsesProcessWindow();
            auto Mode = Command.Window;

            if ( bExternalWindow && Mode == BuildWindowMode::Default )
                Mode = BuildWindowMode::NewConsole;

            Target.setCreateProcessArgumentsModifier( [this, bMonitored = &Target == &Process, Mode, bExternalWindow,
                                                       strExecutable = NativeExecutable( Command.strExecutable )]( QProcess::CreateProcessArguments *pArgs )
                                                      {
                                                          pArgs->applicationName = strExecutable.c_str();

                                                          if ( Run->Plan.bBackgroundBake )
                                                              pArgs->flags |= BELOW_NORMAL_PRIORITY_CLASS;

                                                          if ( Mode == BuildWindowMode::Hidden || Mode == BuildWindowMode::NewConsole )
                                                          {
                                                              const bool bHidden = Mode == BuildWindowMode::Hidden;
                                                              pArgs->flags &= ~( CREATE_NEW_CONSOLE | CREATE_NO_WINDOW );
                                                              pArgs->flags |= bHidden ? CREATE_NO_WINDOW : CREATE_NEW_CONSOLE;
                                                              pArgs->startupInfo->dwFlags |= STARTF_USESHOWWINDOW;
                                                              pArgs->startupInfo->wShowWindow = bHidden ? SW_HIDE : SW_SHOW;

                                                              if ( bExternalWindow && !bHidden )
                                                                  pArgs->startupInfo->dwFlags &= ~STARTF_USESTDHANDLES;
                                                          }

                                                          if ( bMonitored && pJob )
                                                          {
                                                              CompilerStartup.StartupInfo = *pArgs->startupInfo;
                                                              CompilerStartup.StartupInfo.cb = sizeof( CompilerStartup );
                                                              pArgs->startupInfo = &CompilerStartup.StartupInfo;
                                                              pArgs->flags |= EXTENDED_STARTUPINFO_PRESENT;
                                                          }
                                                      } );
#endif

            return true;
        }

        void Execute( const BuildProgram_t &Command )
        {
            const bool bCapture = Run->Plan.Steps[Run->iActiveStep].UsesProcessWindow();
            Process.setProcessChannelMode( bCapture ? QProcess::MergedChannels : QProcess::ForwardedChannels );

            if ( !Prepare( Process, Command ) )
                return;

            if ( Command.OutputEncoding < QStringConverter::Utf8 || Command.OutputEncoding > QStringConverter::LastEncoding )
            {
                Finish( BuildStatus::Failed, QStringLiteral( "Unsupported process output encoding." ) );

                return;
            }

            Decoder = COutputDecoder( Command.OutputEncoding );
            strReadFailure.clear();
#if defined( Q_OS_WIN )
            PrepareJob();

            if ( Run->Plan.bBackgroundBake && !pJob )
            {
                Finish( BuildStatus::Failed, QStringLiteral( "Cannot own the background compiler process tree." ) );

                return;
            }
#elif defined( Q_OS_UNIX )
            Process.setUnixProcessParameters( QProcess::UnixProcessFlag::CreateNewSession |
                                              QProcess::UnixProcessFlag::ResetSignalHandlers );
#endif
            Run->ActivityValue = Activity::Process;
            Process.start();
        }

        void Execute( const BuildLaunch_t &Command )
        {
            const auto &Step = Run->Plan.Steps[Run->iActiveStep];

            if ( Step.UsesProcessWindow() || Step.bEnsureFile )
            {
                Execute( Command.Program );

                return;
            }

            QProcess Detached;

            if ( !Prepare( Detached, Command.Program ) )
                return;

            Detached.setStandardOutputFile( QProcess::nullDevice() );
            Detached.setStandardErrorFile( QProcess::nullDevice() );

            if ( !Detached.startDetached() )
            {
                Finish( BuildStatus::Failed, QStringLiteral( "Could not launch %1. %2" )
                                                 .arg( Command.Program.strExecutable, Detached.errorString() ) );

                return;
            }

            Record( QStringLiteral( "Launched %1\n" ).arg( Command.Program.strExecutable ) );
            ScheduleAdvance();
        }

        void ReadOutput()
        {
            while ( Process.bytesAvailable() != 0 )
            {
                const auto BytesValue = Process.read( READ_CHUNK );

                if ( BytesValue.isEmpty() )
                    break;

                Record( Decoder( BytesValue ) );
            }
        }

        void ProcessError( QProcess::ProcessError Error )
        {
            if ( Error == QProcess::FailedToStart )
            {
#if defined( Q_OS_WIN )
                BOOL iHosted = FALSE;
                const bool bRetry = pJob && !Run->Plan.bBackgroundBake && !Run->bCancelRequested &&
                                    IsProcessInJob( GetCurrentProcess(), nullptr, &iHosted ) && iHosted;
                ReleaseScope();

                if ( bRetry )
                {
                    Run->ActivityValue = Activity::Advance;
                    QTimer::singleShot( 0, &Owner, [this, iVersion = iGeneration]
                                        {
                                            if ( Current( iVersion ) && !Run->bCancelRequested )
                                            {
                                                Run->ActivityValue = Activity::Process;
                                                Process.start();
                                            }
                                        } );

                    return;
                }
#endif

                if ( Run->bCancelRequested )
                {
                    Finish( BuildStatus::Cancelled, QStringLiteral( "Build cancelled." ) );
                }
                else
                {
                    Finish( BuildStatus::Failed, QStringLiteral( "Could not start %1. %2" ).arg( Process.program(), Process.errorString() ) );
                }
            }
            else if ( Error != QProcess::Crashed && strReadFailure.isEmpty() )
            {
                strReadFailure = Process.errorString();
                StopProcess();
            }
        }

        void ProcessFinished( int iExitCode, QProcess::ExitStatus ExitStatus )
        {
            StopTimer.stop();
            ReadOutput();

            if ( Decoder.Incomplete() )
                Record( QString( QChar::ReplacementCharacter ) );

            ReleaseScope();

            if ( Run->bCancelRequested )
            {
                Finish( BuildStatus::Cancelled, QStringLiteral( "Build cancelled." ) );
            }
            else if ( !strReadFailure.isEmpty() )
            {
                Finish( BuildStatus::Failed, QStringLiteral( "Could not capture process output. %1" ).arg( strReadFailure ) );
            }
            else if ( ExitStatus != QProcess::NormalExit )
            {
                Finish( BuildStatus::Failed, QStringLiteral( "The process ended unexpectedly." ), true );
            }
            else if ( iExitCode != 0 )
            {
                Finish( BuildStatus::Failed, QStringLiteral( "The process exited with code %1." ).arg( iExitCode ) );
            }
            else
            {
                ScheduleAdvance();
            }
        }

#if defined( Q_OS_WIN )
        void PrepareJob()
        {
            pJob = CreateJobObjectW( nullptr, nullptr );

            if ( !pJob )
                return;

            JOBOBJECT_EXTENDED_LIMIT_INFORMATION Limits{};
            Limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            SIZE_T nBytes{};
            InitializeProcThreadAttributeList( nullptr, 1, 0, &nBytes );
            JobAttributes.resize( static_cast<qsizetype>( nBytes ) );
            auto pList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>( JobAttributes.data() );

            if ( nBytes && SetInformationJobObject( pJob, JobObjectExtendedLimitInformation, &Limits, sizeof( Limits ) ) &&
                 InitializeProcThreadAttributeList( pList, 1, 0, &nBytes ) )
            {
                CompilerStartup.lpAttributeList = pList;

                if ( UpdateProcThreadAttribute( pList, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &pJob, sizeof( pJob ), nullptr, nullptr ) )
                    return;
            }

            ReleaseScope();
        }
#endif

        void BeginScope()
        {
            bool bOwned = false;
#if defined( Q_OS_WIN )
            bOwned = pJob != nullptr;
#elif defined( Q_OS_UNIX )
            const auto iPID = Process.processId();

            if ( iPID > 1 && iPID <= std::numeric_limits<pid_t>::max() && ::getpgid( static_cast<pid_t>( iPID ) ) == iPID )
            {
                iGroup = static_cast<pid_t>( iPID );
                bOwned = true;
#if defined( Q_OS_LINUX ) && defined( SYS_pidfd_open ) && defined( SYS_pidfd_send_signal )
                const auto iDescriptor = ::syscall( SYS_pidfd_open, iGroup, 0U );

                if ( iDescriptor >= 0 )
                {
                    if ( ::syscall( SYS_pidfd_send_signal, iDescriptor, 0, nullptr, PROCESS_GROUP_SIGNAL ) == 0 )
                        iGroupDescriptor = static_cast<int>( iDescriptor );
                    else
                        ::close( static_cast<int>( iDescriptor ) );
                }
#endif

                if ( iGroupDescriptor < 0 && !Run->bScopeFallbackReported )
                {
                    Run->bScopeFallbackReported = true;
                    Record( QStringLiteral( "This kernel supports process-group cancellation while the compiler is running.\n" ) );
                }
            }
#endif

            if ( !bOwned && !Run->bScopeFallbackReported )
            {
                Run->bScopeFallbackReported = true;
                Record( QStringLiteral( "Process-group control is unavailable. Cancellation will target the main process.\n" ) );
            }
        }

        void StopProcess()
        {
            if ( Run->Plan.bBackgroundBake )
            {
                ForceStopProcess();

                return;
            }

            bool bSignalled = false;
#if defined( Q_OS_UNIX )
            bSignalled = SignalGroup( iGroupDescriptor >= 0 ? SIGTERM : SIGKILL );
#endif

            if ( !bSignalled && Process.state() == QProcess::Running )
                Process.terminate();

            if ( !StopTimer.isActive() )
                StopTimer.start( TERMINATION_GRACE_MS );
        }

        void ForceStopProcess()
        {
#if defined( Q_OS_WIN )
            if ( pJob )
                TerminateJobObject( pJob, 1 );
#elif defined( Q_OS_UNIX )
            SignalGroup( SIGKILL );
#endif

            if ( Process.state() != QProcess::NotRunning )
                Process.kill();
        }

#if defined( Q_OS_UNIX )
        bool SignalGroup( int iSignal )
        {
#if defined( Q_OS_LINUX ) && defined( SYS_pidfd_open ) && defined( SYS_pidfd_send_signal )
            if ( iGroupDescriptor >= 0 )
                return ::syscall( SYS_pidfd_send_signal, iGroupDescriptor, iSignal, nullptr, PROCESS_GROUP_SIGNAL ) == 0 || errno == ESRCH;
#endif

            return iGroup > 1 && Process.state() == QProcess::Running && ::kill( -iGroup, iSignal ) == 0;
        }
#endif

        void ReleaseScope()
        {
#if defined( Q_OS_WIN )
            if ( CompilerStartup.lpAttributeList )
            {
                DeleteProcThreadAttributeList( CompilerStartup.lpAttributeList );
                CompilerStartup.lpAttributeList = nullptr;
            }

            if ( pJob )
            {
                CloseHandle( pJob );
                pJob = nullptr;
            }
#elif defined( Q_OS_UNIX )
            SignalGroup( SIGKILL );

            if ( iGroupDescriptor >= 0 )
            {
                ::close( iGroupDescriptor );
                iGroupDescriptor = -1;
            }

            iGroup = 0;
#endif
        }

        void Finish( BuildStatus Status, const QString &strMessage, bool bProcessCrashed = false )
        {
            StopTimer.stop();
            pTransfer.reset();
            const BuildResult ResultValue{ Status, Run->iActiveStep, strMessage, bProcessCrashed };

            if ( !Run->Plan.bBackgroundBake )
                Record( QStringLiteral( "\nElapsed time: %1 s\n" ).arg( Elapsed.elapsed() / 1000.0, 0, 'f', 3 ) );

            Record( ( Status == BuildStatus::Failed ? QStringLiteral( "\nError: %1\nBuild failed.\n" ) : QStringLiteral( "\n%1\n" ) ).arg( strMessage ) );
            Run.reset();

            emit Owner.finished( ResultValue );
        }

        BuildRunner &Owner;
        QProcess Process;
        QTimer StopTimer;
        QElapsedTimer Elapsed;
        COutputDecoder Decoder;
        std::optional<Run_t> Run;
        std::unique_ptr<Transfer_t> pTransfer;
        QString strReadFailure;
        CBuildTranscript TranscriptBuffer;
        quint64 iGeneration{};
        bool bNotificationPending{};
#if defined( Q_OS_WIN )
        HANDLE pJob{};
        QByteArray JobAttributes;
        STARTUPINFOEXW CompilerStartup{};
#elif defined( Q_OS_UNIX )
        pid_t iGroup{};
        int iGroupDescriptor = -1;
#endif
    };

    BuildRunner::BuildRunner( QObject *pParent )
        : QObject( pParent ), m_pState( std::make_unique<State_t>( *this ) )
    {
    }

    BuildRunner::~BuildRunner() = default;

    bool BuildRunner::Start( BuildPlan_t Plan )
    {
        return m_pState->Start( std::move( Plan ) );
    }

    void BuildRunner::Cancel()
    {
        m_pState->Cancel();
    }

    bool BuildRunner::Running() const
    {
        return m_pState->Run.has_value();
    }

    QString BuildRunner::Transcript() const
    {
        return m_pState->TranscriptBuffer.Visible();
    }

    QString BuildRunner::ReadTranscript( quint64 &iPosition, qsizetype iMaxCharacters ) const
    {
        return m_pState->TranscriptBuffer.Read( iPosition, iMaxCharacters );
    }

    BuildRunner::TranscriptReader BuildRunner::RetainedTranscript() const
    {
        return m_pState->TranscriptBuffer.RetainedReader();
    }
}
