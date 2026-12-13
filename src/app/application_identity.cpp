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
        constexpr char MIGRATION_KEY[] = "Migration/projectWSettingsImported";

        QString ImportSettings( const QString &strPreviousOrganization, bool bScoped )
        {
            auto Settings = OpenEditorSettings();
            Settings.setFallbacksEnabled( false );

            if ( Settings.value( MIGRATION_KEY ).toBool() )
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

                if ( !strData.isEmpty() && QFileInfo( strRecovery ).isDir() )
                {
                    const auto Hash = QCryptographicHash::hash( strRecovery.toUtf8(), QCryptographicHash::Sha256 ).toHex();
                    Values.insert( QStringLiteral( "AutosaveLocations/" ) + QString::fromLatin1( Hash ), strRecovery );
                }
            }

            if ( Values.isEmpty() )
                return {};

            const auto Hash = QCryptographicHash::hash( Settings.fileName().toUtf8(), QCryptographicHash::Sha256 ).toHex();
            QLockFile Lock( QDir::temp().filePath( QStringLiteral( "pble-settings-" ) + QString::fromLatin1( Hash ) + ".lock" ) );

            if ( !Lock.tryLock( 5000 ) )
                return QObject::tr( "Another process is importing editor settings. Try again after it finishes." );

            Settings.sync();

            if ( Settings.value( MIGRATION_KEY ).toBool() )
                return {};

            for ( auto it = Values.cbegin(); it != Values.cend(); ++it )
                if ( !Settings.contains( it.key() ) )
                    Settings.setValue( it.key(), it.value() );

            Settings.sync();

            if ( Settings.status() == QSettings::NoError )
            {
                Settings.setValue( MIGRATION_KEY, true );
                Settings.sync();
            }

            return Settings.status() == QSettings::NoError ? QString{} : QObject::tr( "Could not save the imported editor settings. Check access to the settings location and try again." );
        }
    }

    QSettings OpenEditorSettings()
    {
        return QSettings( QSettings::defaultFormat(), QSettings::UserScope, "PBLE", "Editor" );
    }

    QString InitializeApplicationIdentity( QApplication &Application )
    {
        const QString strPreviousOrganization = Application.organizationName();
        Application.setOrganizationName( "PBLE" );
        Application.setApplicationName( "PBLE" );
        Application.setApplicationDisplayName( "P.B.L.E." );
        Application.setDesktopFileName( "pble" );

        const QString strRoot = QDir::fromNativeSeparators( qEnvironmentVariable( "PBLE_SETTINGS_ROOT" ) );

        if ( !strRoot.isEmpty() )
        {
            if ( !QDir::isAbsolutePath( strRoot ) )
                return QObject::tr( "PBLE_SETTINGS_ROOT must be an absolute settings directory." );

            QSettings::setDefaultFormat( QSettings::IniFormat );
            QSettings::setPath( QSettings::IniFormat, QSettings::UserScope, strRoot );
        }

        return ImportSettings( strPreviousOrganization, !strRoot.isEmpty() );
    }
}
