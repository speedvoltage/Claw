#include "main_window.h"
#include "platform/secondary_window_icons.h"
#include "compile_terminal.h"

#include "application_identity.h"
#include <QApplication>
#include <QIcon>
#include <QMessageBox>

#include <string_view>

int main( int nArgc, char *Argv[] )
{
    if ( nArgc == 3 && std::string_view( Argv[1] ) == "--compile-terminal" )
        return claw::RunCompileTerminal( nArgc, Argv );

    QApplication Application( nArgc, Argv );

#ifndef Q_OS_WIN
    Application.setWindowIcon( QIcon( ":/claw/claw.ico" ) );
#endif

    claw::CSecondaryWindowIcons SecondaryIcons( Application );
    const auto strSettingsError = claw::InitializeApplicationIdentity( Application );

    if ( !strSettingsError.isEmpty() )
    {
        QMessageBox::critical( nullptr, "Settings Error", strSettingsError );

        return 1;
    }

    claw::CMainWindow Window;
    Window.show();

    for ( const auto &strPath : Application.arguments().mid( 1 ) )
        if ( !strPath.startsWith( '-' ) )
            Window.OpenMapFile( strPath );

    return Application.exec();
}
