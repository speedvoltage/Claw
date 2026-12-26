#include "diagnostics.h"
#include "main_window.h"
#include "map_views.h"
#include "map_window.h"
#include "platform/diagnostics.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QTimer>
#include <cstdio>
#include <ctime>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#else
#include <csignal>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace claw
{

QString ReportDirectory()
{
    static const QString Directory = []
    {
        auto strBase = qEnvironmentVariable( "CLAW_SETTINGS_ROOT" );

        if ( strBase.isEmpty() )
            strBase = qEnvironmentVariable( "PBLE_SETTINGS_ROOT" );

        if ( strBase.isEmpty() )
        {
#ifdef Q_OS_WIN
            wchar_t File[32768]{};
            GetModuleFileNameW( nullptr, File, 32768 );
            const QDir Program( QFileInfo( QString::fromWCharArray( File ) ).absolutePath() );
#else
            const QDir Program( QFileInfo( QFileInfo( "/proc/self/exe" ).symLinkTarget() ).absolutePath() );
#endif
            if ( Program.exists( "claw.portable" ) )
                strBase = Program.filePath( "data" );
            else
                strBase = QDir( QStandardPaths::writableLocation( QStandardPaths::GenericDataLocation ) ).filePath( "Claw/Claw" );
        }

        for ( const auto &strRoot : { strBase, QDir::temp().filePath( "Claw" ) } )
        {
            const auto strPath = QDir( strRoot ).filePath( "CrashReports" );
            QTemporaryFile Test( strPath + "/.test-XXXXXX" );
            const QFileInfo Base( strRoot );
            const QFileInfo Folder( strPath );

            if ( Base.isAbsolute() && !Base.isSymLink() && !Base.isJunction() && !Folder.isSymLink() &&
                 !Folder.isJunction() && QDir().mkpath( strPath ) && Test.open() )
                return QDir::toNativeSeparators( strPath );
        }

        return QString{};
    }();

    return Directory;
}

void DiagnosticWarning( const QString &strText, QtMsgType Severity )
{
    if ( Severity == QtDebugMsg || Severity == QtInfoMsg )
        return;

    // Peter: Console text can include paths, map properties and compiler
    // arguments. I record only a known category and the numeric GPU result.
    const auto iResult = strText.indexOf( "VkResult " );

    if ( iResult >= 0 )
    {
        const int iCode = strText.mid( iResult + 9 ).section( ')', 0, 0 ).toInt();
        DiagnosticEvent( ( "Vulkan error " + std::to_string( iCode ) ).c_str() );
    }
    else if ( strText.contains( "Vulkan", Qt::CaseInsensitive ) || strText.startsWith( "Claw viewport:" ) )
        DiagnosticEvent( "Renderer warning or error" );
    else if ( strText.contains( "texture", Qt::CaseInsensitive ) )
        DiagnosticEvent( "Texture warning or error" );
    else if ( strText.contains( "compile", Qt::CaseInsensitive ) )
        DiagnosticEvent( "Compiler warning or error" );
    else
        DiagnosticEvent( Severity == QtWarningMsg ? "Warning" : "Error" );
}

void ObserveEditor( CMainWindow &Window )
{
    auto *pTimer = new QTimer( &Window );
    QObject::connect( pTimer, &QTimer::timeout, &Window, [&Window]
                      {
                          DiagnosticsHeartbeat();
                          const auto *pWindow = Window.CurrentMapWindow();

                          if ( !pWindow )
                          {
                              DiagnosticState( "No open map" );

                              return;
                          }

                          const auto &Map = *pWindow->Map();
                          const auto &Document = Map.Document;
                          const auto &View = pWindow->Views()->ActiveState();
                          static constexpr const char *Tools[]{ "Selection", "Magnify", "Camera", "Block", "Face", "Entity", "Clip", "Vertex",
                                                                "Decal", "Path", "Cordon", "Terrain", "Extrude" };
                          static constexpr const char *Projections[]{ "Camera", "Top", "Front", "Side" };
                          static constexpr const char *Modes[]{ "Wireframe", "Flat", "Textured", "Shaded", "Lighting", "Orthographic shaded" };
                          auto strFormat = QFileInfo( Map.strFilePath ).suffix().toUpper();

                          if ( strFormat != "MAP" && strFormat != "JMF" && strFormat != "RMF" && strFormat != "SMF" && strFormat != "VMF" )
                              strFormat = "Untitled";

                          char State[256];
                          std::snprintf( State, sizeof( State ), "%s | tool %s | view %s %s | grid %d | selected %zu | brushes %zu | entities %zu | undo %zu redo %zu | modified %s",
                                         strFormat.toLatin1().constData(), Tools[static_cast<unsigned>( Map.Tool )], Projections[static_cast<unsigned>( View.ProjectionValue )],
                                         Modes[static_cast<unsigned>( View.DisplayModeValue )], View.nGridSize, Map.Editing.GetSelection().size() + Map.PointSelection.size(),
                                         Document.Brushes().size(), Document.Entities().size(), Document.UndoDepth(), Document.RedoDepth(), Document.IsModified() ? "yes" : "no" );
                          DiagnosticState( State );
                      } );
    pTimer->start( 500 );
}

#ifndef Q_OS_WIN
namespace
{

char g_Directory[4096]{};
char g_Report[4096]{};

void FatalSignal( int iSignal )
{
    // Peter: I leave stack collection to the system core handler on Linux.
    // Only signal-safe operations belong in this fallback.
    // https://man7.org/linux/man-pages/man7/signal-safety.7.html
    if ( mkdir( g_Directory, 0700 ) == 0 )
    {
        const int iFile = open( g_Report, O_CREAT | O_WRONLY | O_EXCL, 0600 );

        if ( iFile >= 0 )
        {
            char Text[] = "Claw fatal signal 00\n";
            Text[18] = '0' + iSignal / 10;
            Text[19] = '0' + iSignal % 10;
            const auto nWritten = write( iFile, Text, sizeof( Text ) - 1 );
            ( void )nWritten;
            close( iFile );
        }
    }

    raise( iSignal );
}

}

void StartDiagnostics()
{
    const auto strRoot = ReportDirectory();

    if ( strRoot.isEmpty() )
        return;

    const auto strPath = QFile::encodeName( strRoot + "/Claw-" + QString::number( std::time( nullptr ) ) + "-" + QString::number( getpid() ) );

    if ( strPath.size() + 16 >= int( sizeof( g_Directory ) ) )
        return;

    std::snprintf( g_Directory, sizeof( g_Directory ), "%s", strPath.constData() );
    std::snprintf( g_Report, sizeof( g_Report ), "%s/report.txt", strPath.constData() );

    struct sigaction Handler{};
    Handler.sa_handler = FatalSignal;
    Handler.sa_flags = SA_RESETHAND;
    sigemptyset( &Handler.sa_mask );

    for ( int iSignal : { SIGSEGV, SIGILL, SIGFPE, SIGABRT, SIGBUS } )
        sigaction( iSignal, &Handler, nullptr );
}

void StopDiagnostics()
{
}
void DiagnosticsHeartbeat()
{
}
void DiagnosticEvent( const char * )
{
}
void DiagnosticState( const char * )
{
}
void DiagnosticGraphics( const char *, std::uint32_t, std::uint32_t, std::uint32_t )
{
}
void DiagnosticFatal()
{
}
#endif

}
