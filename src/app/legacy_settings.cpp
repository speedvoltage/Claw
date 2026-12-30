#include "application_identity.h"
#include "editor_options.h"
#include "game_profiles.h"

#include <QColor>
#include <QCryptographicHash>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QSettings>
#include <QStandardPaths>
#include <QWidget>

#ifdef Q_OS_WIN
#include <QtCore/qt_windows.h>
#endif

namespace claw
{

namespace
{

constexpr qint64 MAX_LAYOUT_BYTES = 16 * 1024 * 1024;
constexpr auto DIGEST = QCryptographicHash::Sha256;

bool ReadLayout( QIODevice &File, QVariantMap &Values )
{
    const auto nDigest = QCryptographicHash::hashLength( DIGEST );

    if ( File.size() <= nDigest || File.size() > MAX_LAYOUT_BYTES )
        return false;

    const auto Expected = File.read( nDigest );
    const auto Data = File.read( File.size() - nDigest );

    if ( QCryptographicHash::hash( Data, DIGEST ) != Expected )
        return false;

    QDataStream Stream( Data );
    Stream.setVersion( QDataStream::Qt_6_10 );
    QVariantMap Saved;
    Stream >> Saved;

    if ( Stream.status() != QDataStream::Ok || !Stream.atEnd() )
        return false;

    Values.swap( Saved );

    return true;
}

QColor ReadColor( const QVariant &Value )
{
    if ( Value.metaType().id() == QMetaType::QColor )
        return Value.value<QColor>();

    const auto strText = Value.toString();

    if ( strText.isEmpty() || strText == "default" )
        return {};

    const auto Parts = strText.split( ' ', Qt::SkipEmptyParts );

    if ( Parts.size() != 3 && Parts.size() != 4 )
        return QColor::fromString( strText );

    int Channels[4] = { 0, 0, 0, 255 };

    for ( int i = 0; i < Parts.size(); ++i )
    {
        bool bValid = false;
        Channels[i] = Parts[i].toInt( &bValid );

        if ( !bValid || Channels[i] < 0 || Channels[i] > 255 )
            return {};
    }

    return QColor( Channels[0], Channels[1], Channels[2], Channels[3] );
}

bool ReadKeys( QSettings &Source, QVariantMap &Values, bool bBrowser = false )
{
    Source.setFallbacksEnabled( false );

    const bool bProfiles = Values.contains( "GameProfiles/configuration" ) || Values.contains( "GameProfiles/entries/1/id" );

    for ( const auto &strKey : Source.allKeys() )
    {
        if ( strKey == "TestProfile/initialized" || ( bBrowser && !strKey.startsWith( "AssetBrowsers/" ) ) )
            continue;

        // Peter: Older releases used one record for all profiles. Don't let
        // that record shadow a newer editor's numbered profile entries.
        if ( bProfiles && strKey.startsWith( "GameProfiles/" ) )
            continue;

        if ( !Values.contains( strKey ) )
            Values.insert( strKey, Source.value( strKey ) );
    }

    return Source.status() == QSettings::NoError;
}

bool ReadIni( const QDir &Directory, const QString &strName, QVariantMap &Values, bool bBrowser = false )
{
    const QFileInfo Info( Directory, strName );

    if ( Info.isSymLink() || Info.isJunction() )
        return false;

    if ( !Info.exists() )
        return true;

    if ( !Info.isFile() || !Info.isReadable() || Info.size() > 32 * 1024 * 1024 )
        return false;

    QSettings Source( Info.filePath(), QSettings::IniFormat );

    return ReadKeys( Source, Values, bBrowser );
}

bool ReadPrevious( const QDir &Directory, const QString &strOrganization, const QString &strApp, bool bScoped, QVariantMap &Values )
{
    if ( bScoped )
        return ReadIni( Directory, strOrganization + "/" + strApp + ".ini", Values, strApp == "Project-W" );

#ifdef Q_OS_WIN
    // Peter: QSettings creates an empty registry key even on a read.
    // Setup uses the presence of that key to recognize an existing user.
    const auto strKey = QStringLiteral( "Software\\%1\\%2" ).arg( strOrganization, strApp ).toStdWString();
    HKEY hKey = nullptr;
    const auto iResult = RegOpenKeyExW( HKEY_CURRENT_USER, strKey.c_str(), 0, KEY_READ, &hKey );

    if ( iResult == ERROR_FILE_NOT_FOUND || iResult == ERROR_PATH_NOT_FOUND )
        return true;

    if ( iResult != ERROR_SUCCESS )
        return false;

    RegCloseKey( hKey );
#endif

    QSettings Source( QSettings::NativeFormat, QSettings::UserScope, strOrganization, strApp );

    return ReadKeys( Source, Values, strApp == "Project-W" );
}

bool ReadOlderEditors( QDir Root, const QString &strPreviousOrganization, bool bScoped, QVariantMap &Values )
{
    Root.cdUp();
    const auto strData = QStandardPaths::writableLocation( QStandardPaths::GenericDataLocation );

    if ( !Values.value( "Migration/pbleSettingsImported" ).toBool() )
    {
        if ( !ReadPrevious( Root, "PBLE", "Editor", bScoped, Values ) )
            return false;

        const auto strRecovery = QDir( strData ).filePath( "PBLE/PBLE/recovery" );

        if ( !bScoped && QDir( strRecovery ).exists() )
            Values.insert( "AutosaveLocations/pble", strRecovery );
    }

    if ( Values.value( "Migration/projectWSettingsImported" ).toBool() )
        return true;

    if ( !ReadPrevious( Root, "Project-W", "Editor", bScoped, Values ) )
        return false;

    const bool bLauncher = bScoped && QSettings( Root.filePath( "Project-W/Editor.ini" ), QSettings::IniFormat ).contains( "TestProfile/initialized" );
    const auto strOrg = bLauncher ? QStringLiteral( "Project-W-Windows-Validation" ) : strPreviousOrganization;

    if ( !strOrg.isEmpty() && !ReadPrevious( Root, strOrg, "Project-W", bScoped, Values ) )
        return false;

    if ( !bScoped || bLauncher )
    {
        const bool bTest = QStandardPaths::isTestModeEnabled();

        if ( bLauncher )
            QStandardPaths::setTestModeEnabled( true );

        const QDir Data( QStandardPaths::writableLocation( QStandardPaths::GenericDataLocation ) );

        if ( bLauncher )
            QStandardPaths::setTestModeEnabled( bTest );

        const auto strRecovery = Data.filePath( strOrg.isEmpty() ? QStringLiteral( "Project-W/recovery" ) : strOrg + "/Project-W/recovery" );

        if ( QDir( strRecovery ).exists() )
            Values.insert( "AutosaveLocations/projectW", strRecovery );
    }

    return true;
}

QVariantMap ReadLayoutFiles( const QDir &Directory, CEditorSettings &Settings )
{
    QVariantMap Layout;

    for ( const auto *pszFile : { "Layout.local.bin", "Layout.bin" } )
    {
        const QFileInfo Info( Directory, pszFile );

        if ( !Info.exists() )
            continue;

        QFile File( Info.filePath() );

        if ( !Info.isSymLink() && !Info.isJunction() && File.open( QIODevice::ReadOnly ) && ReadLayout( File, Layout ) )
            return Layout;

        Settings.Warn( QObject::tr( "Could not read the previous layout %1. The original was preserved." ).arg( Info.filePath() ) );
    }

    return {};
}

QVariant Record( const QVariant &Value )
{
    if ( Value.typeId() == QMetaType::QString )
        return QJsonDocument::fromJson( Value.toByteArray() ).toVariant();

    return Value;
}

QVariantList LegacyColors( const QVariant &Value )
{
    QVariantList Colors;

    for ( const auto &Entry : Record( Value ).toList() )
        Colors.append( ReadColor( Entry ) );

    return Colors;
}

QVariantMap Profiles( const QVariantMap &Values, const QVariantMap &IDs )
{
    auto Data = Record( Values.value( "GameProfiles/configuration" ) ).toMap();

    if ( Data.isEmpty() )
    {
        QMap<int, QVariantMap> Entries;

        for ( auto It = Values.begin(); It != Values.end(); ++It )
        {
            if ( !It.key().startsWith( "GameProfiles/entries/" ) )
                continue;

            const int i = It.key().section( '/', 2, 2 ).toInt();
            const auto strField = It.key().section( '/', 3 );

            if ( i > 0 && !strField.isEmpty() )
                Entries[i].insert( strField, It.value() );
        }

        QVariantList List;

        for ( const auto &Entry : Entries )
            List.append( Entry );

        Data.insert( "profiles", List );
        Data.insert( "defaultId", Values.value( "GameProfiles/defaultId" ) );
        Data.insert( "wadFiles", Values.value( "GameProfiles/wadFiles" ) );
    }

    auto List = Data.value( "profiles" ).toList();

    for ( auto &Value : List )
    {
        auto Entry = Value.toMap();
        const auto strID = Entry.value( "id" ).toString();
        Entry.insert( "id", IDs.value( strID, strID ) );

        for ( const auto *pszField : { "fgdFiles", "wadFiles" } )
            if ( Entry.contains( pszField ) )
                Entry.insert( pszField, Entry.value( pszField ).toStringList() );

        if ( Entry.contains( "textureTransparency" ) )
            Entry.insert( "textureTransparency", Record( Entry.value( "textureTransparency" ) ) );

        if ( Entry.contains( "nullTransparency" ) )
            Entry.insert( "nullTransparency", Entry.value( "nullTransparency" ).toInt() );

        if ( Entry.contains( "toolWadInitialized" ) )
            Entry.insert( "toolWadInitialized", Entry.value( "toolWadInitialized" ).toBool() );

        Value = Entry;
    }

    const auto strDefault = Data.value( "defaultId" ).toString();
    Data.insert( "defaultId", IDs.value( strDefault, strDefault ) );
    Data.insert( "profiles", List );
    Data.insert( "wadFiles", Data.value( "wadFiles" ).toStringList() );

    return Data;
}

QVariant ConvertValue( const QString &strKey, const QVariant &Value, const CEditorSettings &Defaults )
{
    if ( strKey == "Options/cameraBackground" )
        return ReadColor( Value );

    if ( strKey == "Options/viewportColours" )
        return LegacyColors( Value );

    if ( strKey == "Options/colourPresets" )
    {
        auto Presets = Record( Value ).toMap();

        for ( auto It = Presets.begin(); It != Presets.end(); ++It )
            It.value() = LegacyColors( It.value() );

        return Presets;
    }

    if ( strKey == "Layout/geometry" || strKey == "Layout/terrainPanel" || strKey == "Layout/faceProperties" ||
         ( strKey.startsWith( "AssetBrowsers/" ) && strKey.endsWith( "geometry", Qt::CaseInsensitive ) ) )
    {
        QWidget Window;

        if ( !Window.restoreGeometry( Value.toByteArray() ) )
            return {};

        return WindowGeometry( Window );
    }

    if ( strKey == "Layout/sidebarHeights" || strKey.startsWith( "KeyboardShortcuts/" ) || strKey.endsWith( "/tabs" ) )
        return Record( Value );

    if ( strKey == "Files/recentMaps" || strKey.startsWith( "Files/textureMounts/" ) ||
         strKey.startsWith( "Files/collapsedAutoVisGroups/" ) || strKey.endsWith( "/favorites" ) )
        return Value.toStringList();

    if ( strKey == "Layout/bars" || strKey == "Layout/splitters" || strKey == "Layout/windows" ||
         strKey.startsWith( "Layout/paneModes/" ) || strKey == "Layout/independentMode" ||
         strKey.startsWith( "Files/cameraViews/" ) || ( strKey.startsWith( "Primitives/" ) && strKey.count( '/' ) == 1 ) )
        return Value;

    if ( strKey.startsWith( "Options/" ) && Defaults.Contains( strKey ) )
    {
        const auto Default = Defaults.Value( strKey );

        if ( Default.typeId() == QMetaType::Bool )
            return Value.toBool();

        if ( Default.typeId() == QMetaType::QString )
            return Value.toString();

        return Value.toDouble();
    }

    const auto strField = strKey.section( '/', -1 );

    if ( strKey.startsWith( "Overlays/" ) || strKey == "Layout/status" || strKey == "Layout/buildingBarVisible" ||
         strKey == "Options/returnToBlock" || strKey == "Options/randomPointYaw" || strKey == "Options/textureBrowserAlpha" ||
         strKey == "Options/darkMode" || strKey == "Options/previewLighting" || strKey == "Room/create" || strKey == "Room/null" ||
         strField == "autoplay" || strField == "recursive" || strKey == "Terrain/snap" || strKey == "Terrain/sew" ||
         strKey == "Terrain/alwaysGrid" || strKey == "Terrain/hideMask" )
        return Value.toBool();

    if ( strKey.startsWith( "Primitives/" ) || strKey.startsWith( "Terrain/" ) || strKey.startsWith( "Diagnostics/" ) ||
         strKey == "Room/X" || strKey == "Room/Y" || strKey == "Room/Z" ||
         strField == "tileWidth" || strField == "volume" || strField == "activeTab" )
        return Value.toInt();

    if ( strKey.startsWith( "TextureFit/" ) )
        return Value.toDouble();

    if ( strKey.startsWith( "Setup/" ) || strKey.startsWith( "AssetBrowsers/" ) || strKey.startsWith( "TextureLibrary/" ) ||
         strKey.startsWith( "Files/gameProfiles/" ) || strKey.startsWith( "Room/" ) || strKey == "Files/lastOpenDirectory" )
        return Value.toString();

    return {};
}

}

void RememberAutosaveDirectory( CEditorSettings &Settings, const QString &strDirectory )
{
    auto Paths = Settings.Value( "AutosaveLocations" ).toStringList();

    if ( !strDirectory.isEmpty() && !Paths.contains( strDirectory ) )
    {
        Paths.append( strDirectory );
        Settings.SetValue( "AutosaveLocations", Paths );
    }
}

QString ImportLegacySettings( CEditorSettings &Settings, const QString &strDirectory, const QString &strPreviousOrganization,
                              bool bScoped, bool bPortable )
{
    const QDir Directory( strDirectory );
    QVariantMap Values;
    const auto strError = QObject::tr( "Cannot read the previous Claw settings. The originals have not been changed." );

    if ( bPortable || bScoped )
    {
        if ( !ReadIni( Directory, "Editor.ini", Values ) )
            return strError;
    }
    else if ( !ReadPrevious( Directory, "Claw", "Editor", false, Values ) )
    {
        return strError;
    }

    auto Layout = ReadLayoutFiles( Directory, Settings );
    const auto IDs = Layout.take( "ProfileIDs" ).toMap();
    const auto Private = Layout.take( "Editor/privateSettings" ).toMap();

    if ( Values.take( "Storage/privateSettings" ).toBool() )
    {
        if ( Private.isEmpty() )
            Settings.Warn( QObject::tr( "Some private preferences are missing from the old layout. Keep the original files for recovery." ) );

        for ( auto It = Private.begin(); It != Private.end(); ++It )
            if ( !Values.contains( It.key() ) )
                Values.insert( It.key(), It.value() );
    }

    for ( auto It = Layout.begin(); It != Layout.end(); ++It )
        Values.insert( It.key(), It.value() );

    if ( !bPortable && !ReadOlderEditors( Directory, strPreviousOrganization, bScoped, Values ) )
        return strError;

    if ( !Values.contains( "Files/recentMaps" ) && Values.contains( "Recent/maps" ) )
        Values.insert( "Files/recentMaps", Values.value( "Recent/maps" ) );

    if ( Values.contains( "GameProfiles/configuration" ) && !Record( Values.value( "GameProfiles/configuration" ) ).canConvert<QVariantMap>() )
        Settings.Warn( QObject::tr( "Could not read the previous game profile record. Keep the original settings for recovery." ) );

    auto Data = Profiles( Values, IDs );

    if ( !Values.contains( "GameProfiles/configuration" ) && !Values.contains( "GameProfiles/wadFiles" ) && Values.contains( "Textures/wads" ) )
        Data.insert( "wadFiles", Values.value( "Textures/wads" ).toStringList() );

    if ( !Data.value( "profiles" ).toList().isEmpty() || !Data.value( "wadFiles" ).toStringList().isEmpty() )
    {
        Settings.SetValue( "GameProfiles/configuration", Data );

        if ( LoadGameProfiles( Settings ).Profiles.size() != Data.value( "profiles" ).toList().size() )
            Settings.Warn( QObject::tr( "Some legacy profile entries have missing or duplicate names, identifiers or engines. Check gameProfiles in Editor.json." ) );
    }
    else
    {
        SaveGameProfiles( Settings, LoadGameProfiles( Settings ) );
    }

    if ( Values.isEmpty() )
        EditorOptions_t{}.Save( Settings );

    CEditorSettings Defaults;
    EditorOptions_t{}.Save( Defaults );
    QStringList Unknown;

    for ( auto It = Values.begin(); It != Values.end(); ++It )
    {
        auto strKey = It.key();

        if ( strKey.startsWith( "GameProfiles/" ) || strKey.startsWith( "Migration/" ) ||
             strKey == "Textures/wads" || strKey == "Recent/maps" )
            continue;

        if ( strKey.startsWith( "AutosaveLocations/" ) )
        {
            RememberAutosaveDirectory( Settings, It.value().toString() );
            continue;
        }

        if ( strKey == "BuildOptions/configuration" )
        {
            const auto Source = Record( It.value() );

            if ( !Source.canConvert<QVariantMap>() )
            {
                Unknown.append( strKey );
                continue;
            }

            const auto Old = Source.toMap();
            QVariantMap Builds;

            for ( auto Entry = Old.begin(); Entry != Old.end(); ++Entry )
                Builds.insert( IDs.value( Entry.key(), Entry.key() ).toString(), Entry.value() );

            Settings.SetValue( strKey, Builds );
            continue;
        }

        if ( strKey.startsWith( "Diagnostics/" ) )
        {
            const auto strID = strKey.section( '/', 1, -2 );
            strKey = "Diagnostics/" + IDs.value( strID, strID ).toString() + "/" + strKey.section( '/', -1 );
        }
        else if ( strKey.startsWith( "TextureLibrary/" ) && strKey.count( '/' ) == 2 )
        {
            const auto strID = QString::fromUtf8( QByteArray::fromHex( strKey.section( '/', 1, 1 ).toLatin1() ) );
            strKey = "TextureLibrary/" + IDs.value( strID, strID ).toString() + "/" + strKey.section( '/', -1 );
        }

        auto Value = ConvertValue( strKey, It.value(), Defaults );

        if ( strKey.startsWith( "Files/gameProfiles/" ) )
            Value = IDs.value( Value.toString(), Value );

        if ( !Value.isValid() )
        {
            Unknown.append( It.key() );
            continue;
        }

        Settings.SetValue( strKey, Value );
    }

    if ( !Unknown.isEmpty() )
        Settings.Warn( QObject::tr( "Unrecognized or damaged preferences remain in the original settings (%1): %2" )
                           .arg( Unknown.size() )
                           .arg( Unknown.mid( 0, 10 ).join( ", " ) ) );

    return {};
}

}
