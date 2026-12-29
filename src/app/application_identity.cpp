#include "application_identity.h"
#include "claw_build.h"
#include "game_profiles.h"

#include <QApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLockFile>
#include <QStandardPaths>
#include <QTemporaryFile>

namespace claw
{

namespace
{

QString g_strPortableData;

QString ApplySetupChoices( const QString &strDirectory )
{
    const auto strRequest = QDir( strDirectory ).filePath( "claw-first-run.txt" );
    QFile Request( strRequest );

    if ( strDirectory.isEmpty() || !Request.exists() )
        return {};

    if ( !Request.open( QIODevice::ReadOnly | QIODevice::Text ) || Request.size() > 256 )
        return QObject::tr( "Cannot read the setup choices in %1." ).arg( strRequest );

    const auto strID = QString::fromLatin1( Request.readLine().trimmed() );
    const auto strTheme = QString::fromLatin1( Request.readLine().trimmed() );
    const auto strProfiles = Request.readLine().trimmed();
    Request.close();

    if ( strID.isEmpty() || ( strTheme != "keep" && strTheme != "light" && strTheme != "dark" && strTheme != "steam-olive" ) ||
         ( strProfiles != "keep" && strProfiles != "pending" ) )
        return QObject::tr( "Invalid setup choices in %1." ).arg( strRequest );

    auto Settings = OpenEditorSettings();

    // Peter: A crash between saving the choices and removing the request must
    // not reset a later theme change or reopen a skipped profile dialog.
    if ( Settings.value( "Setup/request" ).toString() != strID )
    {
        if ( strTheme != "keep" )
            Settings.setValue( "Options/theme", strTheme );

        if ( strProfiles == "pending" )
            Settings.setValue( "Setup/profiles", "pending" );

        Settings.setValue( "Setup/request", strID );
        Settings.sync();

        if ( Settings.status() != QSettings::NoError )
            return QObject::tr( "Cannot save setup choices to %1. Check write access and try again." ).arg( Settings.fileName() );
    }

    Request.remove();

    return {};
}

void IncludeRecovery( QVariantMap &Values, const QString &strDirectory )
{
    if ( strDirectory.isEmpty() || !QFileInfo( strDirectory ).isDir() )
        return;

    const auto Hash = QCryptographicHash::hash( strDirectory.toUtf8(), QCryptographicHash::Sha256 ).toHex();
    Values.insert( QStringLiteral( "AutosaveLocations/" ) + QString::fromLatin1( Hash ), strDirectory );
}

QString ImportMissing( QSettings &Settings, const QString &strMarker, const QVariantMap &Values )
{
    const auto Hash = QCryptographicHash::hash( Settings.fileName().toUtf8(), QCryptographicHash::Sha256 ).toHex();
    QLockFile Lock( QDir::temp().filePath( QStringLiteral( "claw-settings-" ) + QString::fromLatin1( Hash ) + ".lock" ) );

    if ( !Lock.tryLock( 5000 ) )
        return QObject::tr( "Another process is importing editor settings. Try again after it finishes." );

    Settings.sync();

    if ( Settings.value( strMarker ).toBool() )
        return {};

    for ( auto it = Values.cbegin(); it != Values.cend(); ++it )
        if ( !Settings.contains( it.key() ) )
            Settings.setValue( it.key(), it.value() );

    Settings.sync();

    if ( Settings.status() == QSettings::NoError )
    {
        Settings.setValue( strMarker, true );
        Settings.sync();
    }

    return Settings.status() == QSettings::NoError ? QString{} : QObject::tr( "Could not save the imported editor settings. Check access to the settings location and try again." );
}

QString ImportSettings( const QString &strPreviousOrganization, bool bScoped )
{
    auto Settings = OpenEditorSettings();
    Settings.setFallbacksEnabled( false );
    const QString strPbleMarker = "Migration/pbleSettingsImported";
    const QString strProjectMarker = "Migration/projectWSettingsImported";

    if ( !Settings.value( strPbleMarker ).toBool() )
    {
        QSettings Previous( QSettings::defaultFormat(), QSettings::UserScope, "PBLE", "Editor" );
        Previous.setFallbacksEnabled( false );
        QVariantMap Values;

        for ( const auto &strKey : Previous.allKeys() )
            if ( strKey != "TestProfile/initialized" )
                Values.insert( strKey, Previous.value( strKey ) );

        if ( Previous.status() != QSettings::NoError )
            return QObject::tr( "Could not read the previous editor settings. Check the settings location and try again." );

        // Peter: Keep the old drafts in place so both editors see the same recovery records.
        if ( !bScoped )
        {
            const auto strData = QStandardPaths::writableLocation( QStandardPaths::GenericDataLocation );

            if ( !strData.isEmpty() )
                IncludeRecovery( Values, QDir( strData ).filePath( "PBLE/PBLE/recovery" ) );
        }

        const auto strError = ImportMissing( Settings, strPbleMarker, Values );

        if ( !strError.isEmpty() )
            return strError;
    }

    if ( Settings.value( strProjectMarker ).toBool() )
        return {};

    QSettings Legacy( QSettings::defaultFormat(), QSettings::UserScope, "Project-W", "Editor" );
    Legacy.setFallbacksEnabled( false );
    const bool bOldLauncher = bScoped && Legacy.contains( "TestProfile/initialized" );
    const QString strBrowserOrganization = bOldLauncher ? QStringLiteral( "Project-W-Windows-Validation" ) : strPreviousOrganization;
    QSettings Browser( QSettings::defaultFormat(), QSettings::UserScope, strBrowserOrganization, "Project-W" );
    Browser.setFallbacksEnabled( false );

    QVariantMap Values;

    for ( const auto &strKey : Legacy.allKeys() )
        if ( strKey != "TestProfile/initialized" )
            Values.insert( strKey, Legacy.value( strKey ) );

    for ( const auto &strKey : Browser.allKeys() )
        if ( strKey.startsWith( "AssetBrowsers/" ) && !Values.contains( strKey ) )
            Values.insert( strKey, Browser.value( strKey ) );

    if ( Legacy.status() != QSettings::NoError || ( !strBrowserOrganization.isEmpty() && Browser.status() != QSettings::NoError ) )
        return QObject::tr( "Could not read the previous editor settings. Check the settings location and try again." );

    if ( !bScoped || bOldLauncher )
    {
        // Peter: The old launcher put recovery in Qt's test location. Keep using the actual drafts there so recovering one cannot leave a second copy.
        const bool bTestMode = QStandardPaths::isTestModeEnabled();

        if ( bOldLauncher )
            QStandardPaths::setTestModeEnabled( true );

        const QString strData = QStandardPaths::writableLocation( QStandardPaths::GenericDataLocation );

        if ( bOldLauncher )
            QStandardPaths::setTestModeEnabled( bTestMode );

        const QString strLegacyData = strBrowserOrganization.isEmpty() ? strData : QDir( strData ).filePath( strBrowserOrganization );
        const QString strRecovery = QDir( strLegacyData ).filePath( "Project-W/recovery" );

        if ( !strData.isEmpty() )
            IncludeRecovery( Values, strRecovery );
    }

    return ImportMissing( Settings, strProjectMarker, Values );
}

}

QString PortableDataDirectory()
{
    return g_strPortableData;
}

QSettings OpenEditorSettings()
{
    if ( !g_strPortableData.isEmpty() )
        return OpenPortableSettings();

    return QSettings( QSettings::defaultFormat(), QSettings::UserScope, "Claw", "Editor" );
}

QString InitializeApplicationIdentity( QApplication &Application )
{
    const QString strPreviousOrganization = Application.organizationName();
    Application.setOrganizationName( "Claw" );
    Application.setApplicationName( "Claw" );
    Application.setApplicationVersion( CLAW_VERSION );
    Application.setDesktopFileName( "claw" );

    g_strPortableData.clear();
    auto strRoot = qEnvironmentVariable( "CLAW_SETTINGS_ROOT" );

    if ( strRoot.isEmpty() )
        strRoot = qEnvironmentVariable( "PBLE_SETTINGS_ROOT" );

    strRoot = QDir::fromNativeSeparators( strRoot );

    if ( !strRoot.isEmpty() )
    {
        if ( !QDir::isAbsolutePath( strRoot ) )
            return QObject::tr( "The settings root must be an absolute directory." );

        QSettings::setDefaultFormat( QSettings::IniFormat );
        QSettings::setPath( QSettings::IniFormat, QSettings::UserScope, strRoot );

        return ImportSettings( strPreviousOrganization, true );
    }

    const QDir Program( Application.applicationDirPath() );

    if ( Program.exists( "claw.portable" ) )
    {
        const QDir Data( Program.filePath( "data" ) );
        const QFileInfo Folder( Data.path() );
        const QFileInfo File( Data.filePath( "Editor.ini" ) );
        QTemporaryFile Probe( Data.filePath( ".write-test-XXXXXX" ) );

        if ( Folder.isSymLink() || Folder.isJunction() || File.isSymLink() || !Program.mkpath( "data" ) ||
             !Probe.open() || ( File.exists() && ( !File.isFile() || !File.isWritable() ) ) )
            return QObject::tr( "Claw cannot save portable settings in %1. Move this copy to a writable folder." ).arg( Data.path() );

        if ( !PreparePortableLayout( Data.path() ) )
            return QObject::tr( "Claw cannot save its layout in %1. Check permissions on the layout files or move this copy to a writable folder." ).arg( Data.path() );

        g_strPortableData = Data.path();
        auto Settings = OpenEditorSettings();
        MigratePortableGameProfiles( Settings );

        if ( !InitializePortableLayout( Settings ) || !EnsureReadableSettings( Settings ) )
            return QObject::tr( "Claw could not safely update %1. Check the settings file and write permissions, then try again." ).arg( File.filePath() );

        return ApplySetupChoices( g_strPortableData );
    }

    if ( const auto strError = ImportSettings( strPreviousOrganization, false ); !strError.isEmpty() )
        return strError;

    return ApplySetupChoices( QStandardPaths::writableLocation( QStandardPaths::AppLocalDataLocation ) );
}

}
