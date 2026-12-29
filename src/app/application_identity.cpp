#include "application_identity.h"
#include "claw_build.h"

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>

namespace claw
{

namespace
{

QString g_strLocalData;

QString ApplySetupChoices( const QString &strDirectory )
{
    const auto strRequest = QDir( strDirectory ).filePath( "claw-first-run.txt" );
    QFile Request( strRequest );

    if ( strDirectory.isEmpty() || !Request.exists() )
        return {};

    if ( QFileInfo( strRequest ).isSymLink() || !Request.open( QIODevice::ReadOnly | QIODevice::Text ) || Request.size() > 256 )
        return QObject::tr( "Cannot read the setup choices in %1." ).arg( strRequest );

    const auto strID = QString::fromLatin1( Request.readLine().trimmed() );
    const auto strTheme = QString::fromLatin1( Request.readLine().trimmed() );
    const auto strProfiles = Request.readLine().trimmed();
    Request.close();

    if ( strID.isEmpty() || ( strTheme != "keep" && strTheme != "light" && strTheme != "dark" && strTheme != "steam-olive" ) ||
         ( strProfiles != "keep" && strProfiles != "pending" ) )
        return QObject::tr( "Invalid setup choices in %1." ).arg( strRequest );

    auto &Settings = EditorSettings();

    // Peter: A crash between saving the choices and removing the request must
    // not reset a later theme change or reopen a skipped profile dialog.
    if ( Settings.Value( "Setup/request" ).toString() != strID )
    {
        if ( strTheme != "keep" )
            Settings.SetValue( "Options/theme", strTheme );

        // Peter: Extracting a ZIP again also copies its generic welcome
        // request. Only the installer can explicitly request reconfiguration.
        if ( strProfiles == "pending" && ( strID != "claw-portable" || !Settings.Contains( "Setup/profiles" ) ) )
            Settings.SetValue( "Setup/profiles", "pending" );

        Settings.SetValue( "Setup/request", strID );

        if ( !Settings.Sync() )
            return QObject::tr( "Cannot save setup choices to %1. Check write access and try again." ).arg( Settings.Directory() );
    }

    Request.remove();

    return {};
}

}

QString LocalDataDirectory()
{
    return g_strLocalData;
}

QString InitializeApplicationIdentity( QApplication &Application )
{
    const QString strPreviousOrganization = Application.organizationName();
    Application.setOrganizationName( "Claw" );
    Application.setApplicationName( "Claw" );
    Application.setApplicationVersion( CLAW_VERSION );
    Application.setDesktopFileName( "claw" );

    auto strRoot = qEnvironmentVariable( "CLAW_SETTINGS_ROOT" );

    if ( strRoot.isEmpty() )
        strRoot = qEnvironmentVariable( "PBLE_SETTINGS_ROOT" );

    const QDir Program( Application.applicationDirPath() );
    const bool bScoped = !strRoot.isEmpty();
    const bool bPortable = !bScoped && Program.exists( "claw.portable" );

    QString strDirectory;

    if ( bScoped )
    {
        if ( !QDir::isAbsolutePath( strRoot ) )
            return QObject::tr( "The settings root must be an absolute directory." );

        strDirectory = QDir( strRoot ).filePath( "Claw" );
    }
    else if ( bPortable )
    {
        strDirectory = Program.filePath( "data" );
    }
    else
    {
#ifdef Q_OS_WIN
        // Peter: GenericConfigLocation is local on Windows. AppDataLocation
        // gives me Roaming with both organization and application appended.
        // https://doc.qt.io/qt-6/qstandardpaths.html#StandardLocation-enum
        const auto strRoaming = QStandardPaths::writableLocation( QStandardPaths::AppDataLocation );

        if ( !strRoaming.isEmpty() )
            strDirectory = QFileInfo( strRoaming ).absolutePath();
#else
        strDirectory = QDir( QStandardPaths::writableLocation( QStandardPaths::GenericConfigLocation ) ).filePath( "Claw" );
#endif
    }

    if ( !QDir::isAbsolutePath( strDirectory ) )
        return QObject::tr( "Cannot locate your Claw settings directory." );

    g_strLocalData = bScoped || bPortable ? strDirectory : QString{};
    auto &Settings = EditorSettings();
    const auto strError = Settings.Open( strDirectory, [&]( CEditorSettings &Target )
                                         {
                                             return ImportLegacySettings( Target, strDirectory, strPreviousOrganization, bScoped, bPortable );
                                         } );

    if ( !strError.isEmpty() )
        return strError;

    const auto strSetup = g_strLocalData.isEmpty() ? QStandardPaths::writableLocation( QStandardPaths::AppLocalDataLocation ) : g_strLocalData;

    return ApplySetupChoices( strSetup );
}

}
