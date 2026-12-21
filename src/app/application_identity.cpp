#include "application_identity.h"

#include <QApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QLockFile>
#include <QStandardPaths>

namespace pble
{
    namespace
    {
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

    QSettings OpenEditorSettings()
    {
        return QSettings( QSettings::defaultFormat(), QSettings::UserScope, "Claw", "Editor" );
    }

    QString InitializeApplicationIdentity( QApplication &Application )
    {
        const QString strPreviousOrganization = Application.organizationName();
        Application.setOrganizationName( "Claw" );
        Application.setApplicationName( "Claw" );
        Application.setDesktopFileName( "claw" );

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
        }

        return ImportSettings( strPreviousOrganization, !strRoot.isEmpty() );
    }
}
