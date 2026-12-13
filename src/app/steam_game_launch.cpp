#include "steam_game_launch.h"

#include "build_runner.h"
#include "game_profiles.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>

#include <algorithm>

namespace pble
{
    namespace
    {
        QString ReadSteamFile( const QString &strPath )
        {
            QFile File( strPath );

            if ( !File.open( QIODevice::ReadOnly ) )
                return {};

            return QString::fromUtf8( File.readAll() );
        }

        QStringList FieldValues( const QString &strText, const QString &strField )
        {
            const QRegularExpression Pair( QStringLiteral( R"vdf("%1"\s+"((?:\\.|[^"\\])*)")vdf" ).arg( strField ) );
            auto Matches = Pair.globalMatch( strText );
            QStringList Values;

            while ( Matches.hasNext() )
            {
                auto strValue = Matches.next().captured( 1 );
                Values.append( strValue.replace( "\\\\", "\\" ).replace( "\\\"", "\"" ) );
            }

            return Values;
        }

        bool HalfLifeExecutable( const QFileInfo &Game )
        {
#ifdef Q_OS_WIN
            return Game.fileName().compare( "hl.exe", Qt::CaseInsensitive ) == 0;
#else
            return Game.fileName() == "hl.sh" || Game.fileName() == "hl_linux";
#endif
        }

        QList<SteamInstallation_t> LocalSteamInstallations()
        {
#ifdef Q_OS_WIN
            const QSettings Steam( QStringLiteral( "HKEY_CURRENT_USER\\Software\\Valve\\Steam" ), QSettings::NativeFormat );
            const auto strExecutable = QDir::fromNativeSeparators( Steam.value( "SteamExe" ).toString() );
            const auto strRoot = QDir::fromNativeSeparators( Steam.value( "SteamPath" ).toString() );

            if ( QDir::isAbsolutePath( strExecutable ) )
                return { { QFileInfo( strExecutable ).absolutePath(), strExecutable, {} } };

            if ( QDir::isAbsolutePath( strRoot ) )
                return { { strRoot, QDir( strRoot ).filePath( "steam.exe" ), {} } };

            return {};
#else
            const auto strSteam = QStandardPaths::findExecutable( "steam" );
            const auto strHomeSteam = QDir::home().filePath( ".steam/steam" );
            const auto strDataSteam = QDir( QStandardPaths::writableLocation( QStandardPaths::GenericDataLocation ) ).filePath( "Steam" );
            QList<SteamInstallation_t> Installations;

            for ( const auto &strRoot : { strHomeSteam, strDataSteam } )
                Installations.append( { strRoot, strSteam.isEmpty() ? QDir( strRoot ).filePath( "steam.sh" ) : strSteam, {} } );

            const auto strFlatpak = QStandardPaths::findExecutable( "flatpak" );
            Installations.append( { QDir::home().filePath( ".var/app/com.valvesoftware.Steam/data/Steam" ),
                                    strFlatpak.isEmpty() ? QStringLiteral( "/usr/bin/flatpak" ) : strFlatpak,
                                    { "run", "com.valvesoftware.Steam" } } );

            return Installations;
#endif
        }
    }

    bool SteamInstallation_t::LaunchHalfLife( BuildProgram_t &Command ) const
    {
        const QFileInfo Game( Command.strExecutable );

        if ( !HalfLifeExecutable( Game ) || !Game.isAbsolute() || !Game.isFile() || !QFileInfo( strRoot ).isDir() )
            return false;

        const QDir GameDir = Game.absoluteDir();
        const QDir SteamApps( QDir::cleanPath( GameDir.absoluteFilePath( "../.." ) ) );
        const auto strManifest = ReadSteamFile( SteamApps.filePath( "appmanifest_70.acf" ) );
        const auto strInstallDir = FieldValues( strManifest, "installdir" ).value( 0 );

        if ( FieldValues( strManifest, "appid" ).value( 0 ) != "70" || strInstallDir.isEmpty() ||
             QFileInfo( SteamApps.filePath( "common/" + strInstallDir ) ) != QFileInfo( GameDir.absolutePath() ) )
            return false;

        const QDir Client( strRoot );
        const auto fnRegistered = [&]( const QString &strLibrary )
        {
            return QDir::isAbsolutePath( strLibrary ) && QFileInfo( QDir( strLibrary ).filePath( "steamapps" ) ) == QFileInfo( SteamApps.absolutePath() );
        };

        if ( !fnRegistered( strRoot ) )
        {
            const auto strFolders = ReadSteamFile( Client.filePath( "steamapps/libraryfolders.vdf" ) );
            const auto Libraries = FieldValues( strFolders, "path" );

            if ( std::none_of( Libraries.begin(), Libraries.end(), fnRegistered ) )
                return false;
        }

        Command.strExecutable = strExecutable;
        Command.Arguments = Arguments + QStringList{ "-applaunch", "70" } + Command.Arguments;

        return true;
    }

    void ConfigureGameLaunch( BuildProgram_t &Command, const GameProfile_t &Profile )
    {
        const QFileInfo Game( Profile.strExecutable );

        if ( Profile.Engine != GameEngine::GoldSrc || !HalfLifeExecutable( Game ) || QFileInfo( Command.strExecutable ) != Game )
            return;

        for ( const auto &Steam : LocalSteamInstallations() )
            if ( Steam.LaunchHalfLife( Command ) )
                return;
    }
}
