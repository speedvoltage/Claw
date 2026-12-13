#include "compile_terminal.h"
#include "build_runner.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QLocalServer>
#include <QLocalSocket>
#include <QProcess>
#include <QPointer>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QStringDecoder>
#include <QTimer>
#include <QUuid>

#include <algorithm>
#include <cstdio>
#include <optional>

#if defined( Q_OS_WIN )
#include <QtCore/qt_windows.h>
#else
#include <cerrno>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#endif

namespace pble
{
    bool CompileLeakDiagnostic( QStringView strLine, bool bFollowsLeak )
    {
        if ( bFollowsLeak )
        {
            static const QRegularExpression Detail( QStringLiteral( R"(^\s+(?:entity\s+\S+\s+@\s*\(|hole\s+\(|action\s+load the pointfile\b))" ),
                                                    QRegularExpression::CaseInsensitiveOption );

            if ( Detail.matchView( strLine ).hasMatch() )
                return true;
        }

        if ( !strLine.contains( u"leak", Qt::CaseInsensitive ) )
            return false;

        static const QRegularExpression Diagnostic(
            QStringLiteral( R"(^(?:[\w.-]+:\s*)?(?:(?:warning|error):\s*)?[=*!\s]*(?:(?:leaked|leak(?:\s+leak)+)[=*!\s.]*$|)"
                            R"(leak(?:\s*[-\x{2013}\x{2014}:]\s*map\s+is\s+not\s+sealed\b|\s+(?:in\s+hull\s+\d+\b|pointfile\s+generated\b|detected\b))|(?:the\s+)?map\s+is\s+leaking\b))" ),
            QRegularExpression::CaseInsensitiveOption );

        return Diagnostic.matchView( strLine.trimmed() ).hasMatch();
    }

    CompileLineKind GetCompileLineKind( QStringView strLine, bool bFollowsLeak )
    {
        if ( CompileLeakDiagnostic( strLine, bFollowsLeak ) )
            return CompileLineKind::Error;

        static const QRegularExpression Failure(
            QStringLiteral( R"(^\s*(?:FAILED:|Build failed\.?$|[1-9]\d*\s+errors?\b))" ),
            QRegularExpression::CaseInsensitiveOption );

        if ( Failure.matchView( strLine ).hasMatch() )
            return CompileLineKind::Error;

        static const QRegularExpression Diagnostic(
            QStringLiteral( R"((?:^[=!*\[\s]*|:\s*|\]\s*|\bcmake\s+)(fatal(?:\s+error)?|error|warn(?:ing)?)(?=\s|[:\]!*-]|$))" ),
            QRegularExpression::CaseInsensitiveOption );
        const auto Match = Diagnostic.matchView( strLine );

        if ( !Match.hasMatch() )
            return CompileLineKind::Normal;

        return Match.capturedView( 1 ).startsWith( u"warn", Qt::CaseInsensitive ) ? CompileLineKind::Warning : CompileLineKind::Error;
    }

    namespace
    {
        constexpr qsizetype TRANSFER_CHARACTERS = 16384;
        constexpr char END_OF_TRANSCRIPT = static_cast<char>( 0xff );

        QString LaunchViewer( const QString &strServer )
        {
            const QDir Directory( QCoreApplication::applicationDirPath() );
#if defined( Q_OS_WIN )
            const auto strViewer = Directory.filePath( "pble.exe" );
#else
            const auto strViewer = Directory.filePath( "pble" );
#endif

            if ( !QFileInfo( strViewer ).isExecutable() )
                return QObject::tr( "The terminal viewer executable is missing or cannot run: %1" ).arg( strViewer );

            QProcess Process;
#if defined( Q_OS_WIN )
            wchar_t SystemDirectory[MAX_PATH + 1]{};
            const auto nLength = GetSystemDirectoryW( SystemDirectory, MAX_PATH + 1 );

            if ( nLength == 0 || nLength > MAX_PATH )
                return QObject::tr( "Windows did not provide the system directory for cmd.exe (error %1)." ).arg( GetLastError() );

            const QDir System( QString::fromWCharArray( SystemDirectory, static_cast<int>( nLength ) ) );
            Process.setProgram( System.filePath( "cmd.exe" ) );
            Process.setWorkingDirectory( System.absolutePath() );

            auto Environment = QProcessEnvironment::systemEnvironment();
            Environment.insert( "PBLE_TERMINAL_VIEWER", QDir::toNativeSeparators( strViewer ) );
            Process.setProcessEnvironment( Environment );
            Process.setNativeArguments( QStringLiteral( R"(/d /q /v:off /c start "" /b /wait "%PBLE_TERMINAL_VIEWER%" --compile-terminal )" ) + strServer );
            Process.setCreateProcessArgumentsModifier( []( QProcess::CreateProcessArguments *pArgs )
                                                       {
                                                           pArgs->flags &= ~( DETACHED_PROCESS | CREATE_NO_WINDOW );
                                                           pArgs->flags |= CREATE_NEW_CONSOLE;
                                                           pArgs->startupInfo->dwFlags &= ~STARTF_USESTDHANDLES;
                                                           pArgs->startupInfo->dwFlags |= STARTF_USESHOWWINDOW;
                                                           pArgs->startupInfo->wShowWindow = SW_SHOWNORMAL;
                                                           pArgs->inheritHandles = false;
                                                       } );

            return Process.startDetached() ? QString{} : QObject::tr( "Could not start %1: %2" ).arg( Process.program(), Process.errorString() );
#else
            QString strFailure = QObject::tr( "No supported terminal emulator was found on PATH." );

            for ( const auto &pszEmulator : { "xdg-terminal-exec", "x-terminal-emulator", "gnome-terminal", "kgx", "konsole", "xfce4-terminal", "xterm" } )
            {
                const auto strProgram = QStandardPaths::findExecutable( QString::fromLatin1( pszEmulator ) );

                if ( strProgram.isEmpty() )
                    continue;

                QStringList Arguments;

                if ( QByteArrayView( pszEmulator ) == "gnome-terminal" || QByteArrayView( pszEmulator ) == "kgx" )
                    Arguments << "--";
                else if ( QByteArrayView( pszEmulator ) == "xfce4-terminal" )
                    Arguments << "-x";
                else if ( QByteArrayView( pszEmulator ) != "xdg-terminal-exec" )
                    Arguments << "-e";

                Arguments << strViewer << "--compile-terminal" << strServer;
                Process.setProgram( strProgram );
                Process.setArguments( Arguments );

                if ( Process.startDetached() )
                    return {};

                strFailure = QObject::tr( "Could not start %1: %2" ).arg( strProgram, Process.errorString() );
            }

            return strFailure;
#endif
        }

        class CTerminalOutput
        {
        public:
            void BeginUpdate()
            {
#if defined( Q_OS_WIN )
                if ( GetConsoleScreenBufferInfo( m_pScreen, &m_Before ) && m_Before.srWindow.Top != m_iLastTop )
                    m_bFollowing = m_Before.dwCursorPosition.Y <= m_Before.srWindow.Bottom;
#endif
            }

            bool EndUpdate()
            {
#if defined( Q_OS_WIN )
                CONSOLE_SCREEN_BUFFER_INFO After{};

                if ( !GetConsoleScreenBufferInfo( m_pScreen, &After ) )
                    return false;

                auto View = After.srWindow;
                const auto nHeight = View.Bottom - View.Top;

                if ( nHeight < After.dwSize.Y - 1 )
                {
                    const int iTop = m_bFollowing && After.dwCursorPosition.Y >= View.Top && After.dwCursorPosition.Y <= View.Bottom
                                         ? View.Top
                                     : m_bFollowing ? After.dwCursorPosition.Y - nHeight
                                                    : m_Before.srWindow.Top;
                    View.Top = static_cast<SHORT>( std::clamp( iTop, 0, After.dwSize.Y - 1 - nHeight ) );
                    View.Bottom = static_cast<SHORT>( View.Top + nHeight );

                    if ( View.Top != After.srWindow.Top )
                        SetConsoleWindowInfo( m_pScreen, TRUE, &View );
                }

                m_iLastTop = View.Top;

                return true;
#else
                return std::fflush( stdout ) == 0;
#endif
            }

            bool CarriageReturn()
            {
#if defined( Q_OS_WIN )
                CONSOLE_SCREEN_BUFFER_INFO Info{};
                DWORD iWritten{};

                if ( !GetConsoleScreenBufferInfo( m_pScreen, &Info ) )
                    return false;

                const COORD Start{ 0, Info.dwCursorPosition.Y };

                return FillConsoleOutputCharacterW( m_pScreen, L' ', Info.dwSize.X, Start, &iWritten ) && SetConsoleCursorPosition( m_pScreen, Start );
#else
                return std::fputs( "\r\033[K", stdout ) >= 0;
#endif
            }

            bool RecolorPrefix( QStringView strPrefix, CompileLineKind KindValue )
            {
                int nColumns = 0;

                for ( const auto Ch : strPrefix )
                {
                    if ( Ch == u'\t' )
                        nColumns += 8 - nColumns % 8;
                    else if ( !Ch.isLowSurrogate() && Ch.combiningClass() == 0 )
                        ++nColumns;
                }
#if defined( Q_OS_WIN )
                CONSOLE_SCREEN_BUFFER_INFO Info{};
                DWORD iWritten{};

                if ( !GetConsoleScreenBufferInfo( m_pScreen, &Info ) || Info.dwSize.X <= 0 )
                    return false;

                const auto Cursor = Info.dwCursorPosition;
                const int iWrapped = std::max( 0, nColumns - Cursor.X + Info.dwSize.X - 1 ) / Info.dwSize.X;
                const auto nRows = std::min<int>( iWrapped, Cursor.Y );
                const COORD Start{ 0, static_cast<SHORT>( Cursor.Y - nRows ) };
                const DWORD nCount = nRows * Info.dwSize.X + Cursor.X;

                return !nCount || ( FillConsoleOutputAttribute( m_pScreen, Color( KindValue ), nCount, Start, &iWritten ) && iWritten == nCount );
#else
                winsize Size{};

                if ( ioctl( STDOUT_FILENO, TIOCGWINSZ, &Size ) == 0 && Size.ws_col )
                {
                    const int iWrapped = std::max( 0, nColumns - 1 ) / Size.ws_col;

                    if ( Size.ws_row && iWrapped >= Size.ws_row )
                        return true;

                    if ( iWrapped && std::fprintf( stdout, "\033[%dA", iWrapped ) < 0 )
                        return false;
                }

                return std::fputc( '\r', stdout ) != EOF && Write( strPrefix, KindValue, false );
#endif
            }

            bool WaitForKey()
            {
                const auto strPrompt = QStringLiteral( "Press any key to close this window." );
#if defined( Q_OS_WIN )
                const HANDLE pInput = CreateFileW( L"CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                                   nullptr, OPEN_EXISTING, 0, nullptr );

                if ( pInput == INVALID_HANDLE_VALUE )
                    return false;

                FlushConsoleInputBuffer( pInput );
                bool bPressed = false;
                BeginUpdate();
                const bool bPrompted = Write( strPrompt, CompileLineKind::Normal, true );
                EndUpdate();

                if ( bPrompted )
                {
                    INPUT_RECORD Record{};
                    DWORD nCount{};

                    while ( ReadConsoleInputW( pInput, &Record, 1, &nCount ) && nCount )
                    {
                        if ( Record.EventType == KEY_EVENT && Record.Event.KeyEvent.bKeyDown )
                        {
                            bPressed = true;

                            break;
                        }
                    }
                }

                CloseHandle( pInput );

                return bPressed;
#else
                termios Original{};

                if ( tcgetattr( STDIN_FILENO, &Original ) != 0 )
                    return false;

                auto Raw = Original;
                Raw.c_lflag &= ~( ICANON | ECHO );
                Raw.c_cc[VMIN] = 1;
                Raw.c_cc[VTIME] = 0;

                if ( tcsetattr( STDIN_FILENO, TCSAFLUSH, &Raw ) != 0 )
                    return false;

                ssize_t iResult = 0;

                if ( Write( strPrompt, CompileLineKind::Normal, true ) && std::fflush( stdout ) == 0 )
                {
                    char iKey{};

                    do
                    {
                        iResult = ::read( STDIN_FILENO, &iKey, 1 );
                    } while ( iResult < 0 && errno == EINTR );
                }

                tcsetattr( STDIN_FILENO, TCSANOW, &Original );

                return iResult == 1;
#endif
            }

            QString Open()
            {
#if defined( Q_OS_WIN )
                if ( !AttachConsole( ATTACH_PARENT_PROCESS ) && GetLastError() != ERROR_ACCESS_DENIED )
                    return QObject::tr( "The viewer could not attach to the Command Prompt console (Windows error %1)." ).arg( GetLastError() );

                m_pScreen = CreateFileW( L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                         nullptr, OPEN_EXISTING, 0, nullptr );

                if ( m_pScreen == INVALID_HANDLE_VALUE )
                    return QObject::tr( "The viewer could not open the console screen buffer (Windows error %1)." ).arg( GetLastError() );

                SetConsoleTitleW( L"P.B.L.E. Compile Output" );

                return {};
#else
                if ( !isatty( STDOUT_FILENO ) )
                    return QObject::tr( "The terminal emulator started the viewer without a terminal on standard output." );

                if ( std::fputs( "\033]0;P.B.L.E. Compile Output\007", stdout ) < 0 || std::fflush( stdout ) != 0 )
                    return QObject::tr( "The viewer could not write to the terminal emulator." );

                return {};
#endif
            }

            ~CTerminalOutput()
            {
#if defined( Q_OS_WIN )
                if ( m_pScreen != INVALID_HANDLE_VALUE )
                    CloseHandle( m_pScreen );
#endif
            }

            bool Write( QStringView strText, CompileLineKind KindValue, bool bNewline )
            {
#if defined( Q_OS_WIN )
                if ( KindValue != m_Color && !SetConsoleTextAttribute( m_pScreen, Color( KindValue ) ) )
                    return false;

                m_Color = KindValue;
                QString strOutput = strText.toString();

                if ( bNewline )
                    strOutput += QStringLiteral( "\r\n" );

                DWORD iWritten{};

                return WriteConsoleW( m_pScreen, strOutput.utf16(), static_cast<DWORD>( strOutput.size() ), &iWritten, nullptr ) && iWritten == static_cast<DWORD>( strOutput.size() );
#else
                QByteArray Output;

                if ( KindValue != m_Color )
                    Output = KindValue == CompileLineKind::Error ? "\033[91;40m" : KindValue == CompileLineKind::Warning ? "\033[93;40m"
                                                                                                                         : "\033[97;40m";

                m_Color = KindValue;
                Output += strText.toUtf8();

                if ( bNewline )
                    Output += '\n';

                return std::fwrite( Output.constData(), 1, Output.size(), stdout ) == static_cast<size_t>( Output.size() );
#endif
            }

        private:
            std::optional<CompileLineKind> m_Color;
#if defined( Q_OS_WIN )
            static WORD Color( CompileLineKind KindValue )
            {
                return static_cast<WORD>( FOREGROUND_INTENSITY | FOREGROUND_RED |
                                          ( KindValue == CompileLineKind::Error ? 0 : FOREGROUND_GREEN ) | ( KindValue == CompileLineKind::Normal ? FOREGROUND_BLUE : 0 ) );
            }

            HANDLE m_pScreen = INVALID_HANDLE_VALUE;
            CONSOLE_SCREEN_BUFFER_INFO m_Before{};
            short m_iLastTop{};
            bool m_bFollowing = true;
#endif
        };

        class CTerminalLines
        {
        public:
            bool Append( QStringView strText, CTerminalOutput &Output )
            {
                Output.BeginUpdate();
                QString strPart;
                const auto fnFlush = [&]
                {
                    if ( strPart.isEmpty() )
                        return true;

                    if ( m_strPrefix.size() < 4096 )
                    {
                        const auto iOriginal = m_strPrefix.size();
                        m_strPrefix += QStringView( strPart ).left( 4096 - iOriginal );
                        const auto PreviousKind = m_Kind;
                        m_Kind = GetCompileLineKind( m_strPrefix, m_bFollowsLeak );

                        if ( m_Kind != PreviousKind && iOriginal && !Output.RecolorPrefix( QStringView( m_strPrefix ).left( iOriginal ), m_Kind ) )
                            return false;
                    }

                    const auto bOk = Output.Write( strPart, m_Kind, false );
                    strPart.clear();

                    return bOk;
                };

                for ( const auto Character : strText )
                {
                    const bool bCrlf = m_bPreviousCarriage && Character == u'\n';

                    if ( m_bPreviousCarriage )
                    {
                        if ( Character != u'\n' && !Output.CarriageReturn() )
                            return false;

                        m_bPreviousCarriage = false;
                    }

                    if ( Character == u'\n' || Character == u'\r' )
                    {
                        if ( !fnFlush() || ( Character == u'\n' && !Output.Write( {}, m_Kind, true ) ) )
                            return false;

                        if ( !bCrlf )
                            m_bFollowsLeak = CompileLeakDiagnostic( m_strPrefix, m_bFollowsLeak );

                        m_bPreviousCarriage = Character == u'\r';
                        m_strPrefix.clear();
                        m_Kind = CompileLineKind::Normal;
                    }
                    else
                    {
                        const bool bControl = Character.category() == QChar::Other_Control || Character.category() == QChar::Other_Format;
                        strPart += bControl && Character != u'\t' ? QChar( QChar::ReplacementCharacter ) : Character;
                    }
                }

                const auto bOk = fnFlush();

                return Output.EndUpdate() && bOk;
            }

        private:
            QString m_strPrefix;
            CompileLineKind m_Kind = CompileLineKind::Normal;
            bool m_bPreviousCarriage{};
            bool m_bFollowsLeak{};
        };

        class CTerminalSession final : public QLocalServer
        {
        public:
            CTerminalSession( BuildRunner &Runner, CompileTerminal &Controller )
                : QLocalServer( QCoreApplication::instance() ), m_pController( &Controller ), m_pRunner( &Runner )
            {
                setSocketOptions( UserAccessOption );
                connect( this, &QLocalServer::newConnection, this, [this]
                         {
                             m_pSocket = nextPendingConnection();

                             if ( !m_pSocket )
                                 return;

                             m_pSocket->setReadBufferSize( 512 );
                             close();
                             connect( m_pSocket, &QLocalSocket::bytesWritten, this, [this]
                                      {
                                          Pump();
                                      } );
                             connect( m_pSocket, &QLocalSocket::readyRead, this, &CTerminalSession::ReadViewerStatus );
                             connect( m_pSocket, &QLocalSocket::disconnected, this, [this]
                                      {
                                          ReadViewerStatus();

                                          if ( !m_bCompleted )
                                          {
                                              if ( !m_bReady )
                                                  Fallback( tr( "The viewer exited before its terminal was ready." ) );
                                              else if ( m_pRunner )
                                                  Fallback( tr( "The native terminal closed before the build finished." ) );
                                              else
                                                  Fallback( tr( "The native terminal closed before it displayed the final build output." ) );
                                          }

                                          deleteLater();
                                      } );

                             ReadViewerStatus();
                         } );
                connect( &Runner, &BuildRunner::transcriptChanged, this, [this]
                         {
                             Pump();
                         } );
                connect( &Runner, &BuildRunner::finished, this, [this]
                         {
                             m_fnFinishedOutput = m_pRunner->RetainedTranscript();
                             m_pRunner.clear();
                             Pump();
                         } );

                QTimer::singleShot( 10000, this, [this]
                                    {
                                        if ( !m_bReady )
                                        {
                                            Fallback( tr( "The native terminal was launched but its viewer did not become ready within 10 seconds." ) );
                                            deleteLater();
                                        }
                                    } );
            }

        private:
            void ReadViewerStatus()
            {
                while ( m_pSocket->canReadLine() )
                {
                    const auto Message = m_pSocket->readLine( 512 ).trimmed();

                    if ( Message == "R" )
                    {
                        m_bReady = true;
                        Pump();
                    }
                    else if ( Message == "D" && m_bSentEnd )
                    {
                        m_bCompleted = true;
                        m_pSocket->disconnectFromServer();
                    }
                    else if ( Message.startsWith( "E " ) )
                    {
                        Fallback( QString::fromUtf8( Message.sliced( 2 ) ) );
                    }
                }
            }

            void Fallback( const QString &strReason )
            {
                if ( m_pController )
                {
                    auto pController = m_pController;
                    m_pController.clear();

                    emit pController->unavailable( strReason );
                }
            }

            void Pump()
            {
                if ( !m_bReady || m_bSentEnd || !m_pSocket || m_pSocket->state() != QLocalSocket::ConnectedState )
                    return;

                while ( m_pSocket->bytesToWrite() < 65536 )
                {
                    const auto strPart = m_pRunner ? m_pRunner->ReadTranscript( m_iPosition, TRANSFER_CHARACTERS ) : m_fnFinishedOutput ? m_fnFinishedOutput( m_iPosition, TRANSFER_CHARACTERS )
                                                                                                                                        : QString{};

                    if ( strPart.isEmpty() )
                    {
                        if ( !m_pRunner )
                        {
                            m_bSentEnd = true;

                            if ( m_pSocket->write( &END_OF_TRANSCRIPT, 1 ) < 0 )
                                m_pSocket->abort();
                        }

                        break;
                    }

                    if ( m_pSocket->write( strPart.toUtf8() ) < 0 )
                    {
                        Fallback( tr( "Could not send compile output to the native terminal: %1" ).arg( m_pSocket->errorString() ) );
                        m_pSocket->abort();

                        break;
                    }
                }
            }

            QPointer<CompileTerminal> m_pController;
            QPointer<BuildRunner> m_pRunner;
            QLocalSocket *m_pSocket{};
            quint64 m_iPosition{};
            BuildRunner::TranscriptReader m_fnFinishedOutput;
            bool m_bReady{};
            bool m_bSentEnd{};
            bool m_bCompleted{};
        };
    }

    void CompileTerminal::Open( BuildRunner &Runner )
    {
        const auto strPlatform = QGuiApplication::platformName();

        if ( strPlatform == "offscreen" || strPlatform == "minimal" )
        {
            emit unavailable( tr( "The %1 display platform does not provide a native terminal." ).arg( strPlatform ) );

            return;
        }

        auto *pServer = new CTerminalSession( Runner, *this );
        const auto strName = QStringLiteral( "pble-compile-" ) + QUuid::createUuid().toString( QUuid::WithoutBraces );
        const auto strError = pServer->listen( strName ) ? LaunchViewer( strName ) : tr( "Could not open the terminal output connection: %1" ).arg( pServer->errorString() );

        if ( !strError.isEmpty() )
        {
            delete pServer;

            emit unavailable( strError );
        }
    }

    int RunCompileTerminal( int nArgc, char *Argv[] )
    {
        QCoreApplication Application( nArgc, Argv );
        QLocalSocket Socket;
        Socket.setReadBufferSize( 65536 );
        CTerminalOutput Output;
        const auto strOpenError = Output.Open();
        CTerminalLines Lines;
        QStringDecoder Decoder( QStringDecoder::Utf8 );
        bool bRenderedFinal = false;
        QObject::connect( &Socket, &QLocalSocket::readyRead, &Application, [&]
                          {
                              auto BytesValue = Socket.readAll();
                              const bool bFinished = BytesValue.endsWith( END_OF_TRANSCRIPT );

                              if ( bFinished )
                                  BytesValue.chop( 1 );

                              const QString strText = Decoder( BytesValue );

                              if ( !Lines.Append( strText, Output ) || ( bFinished && !Lines.Append( u"\n", Output ) ) )
                              {
                                  Socket.write( "E The native terminal could not write to its output device.\n" );
                                  Socket.flush();
                                  Socket.disconnectFromServer();
                                  Application.exit( 1 );
                              }
                              else if ( bFinished )
                              {
                                  bRenderedFinal = true;
                                  Socket.write( "D\n" );
                                  Socket.flush();
                              }
                          } );

        QObject::connect( &Socket, &QLocalSocket::disconnected, &Application, &QCoreApplication::quit, Qt::QueuedConnection );
        Socket.connectToServer( Application.arguments().at( 2 ), QIODevice::ReadWrite );

        if ( !Socket.waitForConnected( 5000 ) )
            return 1;

        Socket.write( strOpenError.isEmpty() ? QByteArray( "R\n" ) : "E " + strOpenError.toUtf8() + '\n' );
        Socket.flush();

        if ( !strOpenError.isEmpty() )
        {
            if ( Socket.bytesToWrite() )
                Socket.waitForBytesWritten( 1000 );

            return 1;
        }

        const int iResult = Application.exec();
        const QString strRemaining = Socket.bytesAvailable() ? QString( Decoder( Socket.readAll() ) ) : QString{};

        if ( iResult != 0 || !Lines.Append( strRemaining, Output ) || ( !bRenderedFinal && !Lines.Append( u"\n", Output ) ) )
            return 1;

        return Output.WaitForKey() ? 0 : 1;
    }
}
