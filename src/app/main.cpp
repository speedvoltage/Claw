#include "main_window.h"
#include "diagnostics.h"
#include "platform/diagnostics.h"
#include "platform/secondary_window_icons.h"
#include "compile_terminal.h"

#include "application_identity.h"
#include <QApplication>
#include <QIcon>
#include <QMessageBox>

#include <string_view>

namespace claw
{

namespace
{

QtMessageHandler g_fnPrevious = nullptr;

void RecordMessage( QtMsgType Type, const QMessageLogContext &Context, const QString &strText )
{
    if ( Type == QtFatalMsg )
        DiagnosticFatal();
    else
        DiagnosticWarning( strText, Type );

    if ( g_fnPrevious )
        g_fnPrevious( Type, Context, strText );
}

int RunEditor( int nArgc, char *Argv[] )
{
    QApplication Application( nArgc, Argv );

#ifndef Q_OS_WIN
    Application.setWindowIcon( QIcon( ":/claw/claw.ico" ) );
#endif

    claw::CSecondaryWindowIcons SecondaryIcons( Application );
    DiagnosticEvent( "Initialize editor settings" );
    const auto strSettingsError = claw::InitializeApplicationIdentity( Application );

    if ( !strSettingsError.isEmpty() )
    {
        QMessageBox::critical( nullptr, "Settings Error", strSettingsError );

        return 1;
    }

    const auto Warnings = claw::EditorSettings().TakeWarnings();

    if ( !Warnings.isEmpty() )
        QMessageBox::warning( nullptr, "Settings", Warnings.join( "\n" ) );

    DiagnosticEvent( "Create main window" );
    claw::CMainWindow Window;
    ObserveEditor( Window );
    DiagnosticEvent( "Show main window" );
    Window.show();
    DiagnosticEvent( "Main window shown" );

    for ( const auto &strPath : Application.arguments().mid( 1 ) )
        if ( !strPath.startsWith( '-' ) )
            Window.OpenMapFile( strPath );

    const int iResult = Application.exec();
    DiagnosticEvent( "Shutting down" );
    claw::EditorSettings().Sync();
    const auto SaveWarnings = claw::EditorSettings().TakeWarnings();

    if ( !SaveWarnings.isEmpty() )
        QMessageBox::warning( nullptr, "Settings", SaveWarnings.join( "\n" ) );

    return iResult;
}

}

}

int main( int nArgc, char *Argv[] )
{
    if ( nArgc == 3 && std::string_view( Argv[1] ) == "--compile-terminal" )
        return claw::RunCompileTerminal( nArgc, Argv );

    claw::StartDiagnostics();
    claw::g_fnPrevious = qInstallMessageHandler( claw::RecordMessage );
    const int iResult = claw::RunEditor( nArgc, Argv );
    qInstallMessageHandler( claw::g_fnPrevious );
    claw::StopDiagnostics();

    return iResult;
}
