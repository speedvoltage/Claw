#include "main_window.h"
#include "compile_terminal.h"

#include "application_identity.h"
#include <QApplication>
#include <QMessageBox>

#include <string_view>

int main( int nArgc, char *Argv[] )
{
    if ( nArgc == 3 && std::string_view( Argv[1] ) == "--compile-terminal" )
        return pble::RunCompileTerminal( nArgc, Argv );

    QApplication Application( nArgc, Argv );
    const auto strSettingsError = pble::InitializeApplicationIdentity( Application );

    if ( !strSettingsError.isEmpty() )
    {
        QMessageBox::critical( nullptr, "P.B.L.E.", strSettingsError );

        return 1;
    }

    pble::CMainWindow Window;
    Window.show();

    return Application.exec();
}
