#include "application_identity.h"

#include <QColor>
#include <QCryptographicHash>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>

namespace claw
{

namespace
{

QString g_strLayoutFile;
constexpr qint64 MAX_LAYOUT_BYTES = 16 * 1024 * 1024;
constexpr auto DIGEST = QCryptographicHash::Sha256;

bool ReadLayout( QIODevice &File, QSettings::SettingsMap &Values )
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
    QSettings::SettingsMap Saved;
    Stream >> Saved;

    if ( Stream.status() != QDataStream::Ok || !Stream.atEnd() )
        return false;

    Values.swap( Saved );

    return true;
}

bool WriteLayout( QIODevice &File, const QSettings::SettingsMap &Values )
{
    QByteArray Data;
    QDataStream Stream( &Data, QIODevice::WriteOnly );
    Stream.setVersion( QDataStream::Qt_6_10 );
    Stream << Values;

    if ( Stream.status() != QDataStream::Ok || Data.size() + QCryptographicHash::hashLength( DIGEST ) > MAX_LAYOUT_BYTES )
        return false;

    const auto Hash = QCryptographicHash::hash( Data, DIGEST );

    return File.write( Hash ) == Hash.size() && File.write( Data ) == Data.size();
}

QSettings::Format LayoutFormat()
{
    static const auto Format = QSettings::registerFormat( "bin", ReadLayout, WriteLayout );

    return Format;
}

bool IsLayoutKey( const QString &strKey )
{
    if ( strKey.startsWith( "AssetBrowsers/" ) )
        return strKey.endsWith( "/geometry" ) || strKey.endsWith( "/wideGeometry" );

    if ( strKey.startsWith( "Primitives/" ) )
    {
        bool bShape = false;
        strKey.section( '/', 1 ).toInt( &bShape );

        return bShape;
    }

    return strKey == "Layout/geometry" || strKey == "Layout/bars" || strKey == "Layout/splitters" ||
           strKey == "Layout/terrainPanel" || strKey == "Layout/faceProperties" || strKey == "Layout/windows" ||
           strKey.startsWith( "Files/cameraViews/" ) || strKey.startsWith( "Files/gameProfiles/" ) ||
           strKey.startsWith( "Files/textureMounts/" ) || strKey.startsWith( "Files/collapsedAutoVisGroups/" ) ||
           ( strKey.startsWith( "TextureLibrary/" ) && strKey.count( '/' ) >= 2 );
}

// Peter: I need to distinguish an inherited viewport colour from an explicit
// black. Qt turns both into the same string when it converts QColor to JSON.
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

QString ColorText( const QColor &Color )
{
    if ( !Color.isValid() )
        return QStringLiteral( "default" );

    auto strText = QStringLiteral( "%1 %2 %3" ).arg( Color.red() ).arg( Color.green() ).arg( Color.blue() );

    if ( Color.alpha() != 255 )
        strText += " " + QString::number( Color.alpha() );

    return strText;
}

QVariantList ConvertColors( QVariantList Values, bool bReading )
{
    for ( auto &Value : Values )
    {
        const auto Color = ReadColor( Value );

        if ( bReading )
            Value = Color;
        else
            Value = ColorText( Color );
    }

    return Values;
}

QVariant ColorRecord( const QString &strKey, const QVariant &Value, bool bReading )
{
    if ( strKey == "viewportColours" || strKey == "Options/viewportColours" )
        return ConvertColors( Value.toList(), bReading );

    if ( strKey != "Options/colourPresets" )
        return Value;

    auto Presets = Value.toMap();

    for ( auto It = Presets.begin(); It != Presets.end(); ++It )
        It.value() = ConvertColors( It.value().toList(), bReading );

    return Presets;
}

bool IsRecordKey( const QString &strKey )
{
    return strKey == "Layout/sidebarHeights" || strKey == "BuildOptions/configuration" ||
           strKey == "Options/colourPresets" || strKey == "Options/viewportColours" ||
           strKey.startsWith( "KeyboardShortcuts/" );
}

bool IsProfileKey( const QString &strKey )
{
    return strKey == "GameProfiles/defaultId" || ( strKey.startsWith( "GameProfiles/entries/" ) && strKey.endsWith( "/id" ) );
}

bool IsGeneratedID( const QString &strID )
{
    static const QRegularExpression Pattern( "^(?:[a-f0-9]{8}(?:-[a-f0-9]{4}){3}-[a-f0-9]{12}|[a-f0-9]{32}|[a-f0-9]{64})$",
                                             QRegularExpression::CaseInsensitiveOption );

    return Pattern.match( strID ).hasMatch();
}

// Peter: I keep the original ID for map associations and recovery drafts.
// A profile can change its name without losing either of those links.
QString ProfileAlias( QVariantMap &IDs, const QSettings &Settings, const QString &strID )
{
    const auto strExisting = IDs.key( strID );

    if ( !strExisting.isEmpty() )
        return strExisting;

    QSet<QString> Reserved;

    for ( const auto &strKey : Settings.allKeys() )
    {
        if ( IsProfileKey( strKey ) )
            Reserved.insert( Settings.value( strKey ).toString() );
        else if ( strKey.startsWith( "Diagnostics/" ) )
            Reserved.insert( strKey.section( '/', 1, 1 ) );
    }

    const auto Options = ReadSettingsRecord( Settings, "BuildOptions/configuration" ).toMap();

    for ( int i = 1;; ++i )
    {
        const auto strAlias = QStringLiteral( "profile-%1" ).arg( i );

        if ( !IDs.contains( strAlias ) && !Reserved.contains( strAlias ) && !Options.contains( strAlias ) )
        {
            IDs.insert( strAlias, strID );

            return strAlias;
        }
    }
}

bool IsPortableSettings( const QSettings &Settings )
{
    const auto strData = PortableDataDirectory();

    return !strData.isEmpty() && Settings.fileName() == QDir( strData ).filePath( "Editor.ini" );
}

}

// Peter: I keep Qt's window state in its original types. The separate file
// still uses QSettings for locking, merging concurrent changes and atomic saves.
// https://doc.qt.io/qt-6/qsettings.html#registerFormat
QSettings OpenLayoutSettings()
{
    if ( PortableDataDirectory().isEmpty() )
        return OpenEditorSettings();

    return QSettings( g_strLayoutFile, LayoutFormat() );
}

QString StoredProfileID( const QSettings &Settings, const QString &strID )
{
    if ( !IsPortableSettings( Settings ) || !IsGeneratedID( strID ) )
        return strID;

    auto Layout = OpenLayoutSettings();
    auto IDs = Layout.value( "ProfileIDs" ).toMap();
    const auto nBefore = IDs.size();
    const auto strAlias = ProfileAlias( IDs, Settings, strID );

    if ( IDs.size() != nBefore )
    {
        Layout.setValue( "ProfileIDs", IDs );
        Layout.sync();

        if ( Layout.status() != QSettings::NoError )
        {
            qWarning( "Cannot save the portable profile lookup. Keeping the original ID." );

            return strID;
        }
    }

    return strAlias;
}

QString OriginalProfileID( const QSettings &Settings, const QString &strID )
{
    if ( !IsPortableSettings( Settings ) || !strID.startsWith( "profile-" ) )
        return strID;

    return OpenLayoutSettings().value( "ProfileIDs" ).toMap().value( strID, strID ).toString();
}

void RememberAutosaveDirectory( QSettings &Settings, const QString &strDirectory )
{
    if ( strDirectory.isEmpty() )
        return;

    Settings.beginGroup( "AutosaveLocations" );
    const auto Keys = Settings.childKeys();
    bool bKnown = false;

    for ( const auto &strKey : Keys )
    {
        if ( Settings.value( strKey ).toString() == strDirectory )
        {
            bKnown = true;
            break;
        }
    }

    if ( !bKnown )
    {
        int i = 1;

        while ( Settings.contains( "directory" + QString::number( i ) ) )
            ++i;

        Settings.setValue( "directory" + QString::number( i ), strDirectory );
    }

    Settings.endGroup();
}

QVariant ReadSettingsRecord( const QSettings &Settings, const QString &strKey )
{
    const auto Value = Settings.value( strKey );

    if ( strKey == "cameraBackground" )
        return ReadColor( Value );

    if ( Value.metaType().id() != QMetaType::QString )
        return Value;

    return ColorRecord( strKey, QJsonDocument::fromJson( Value.toByteArray() ).toVariant(), true );
}

void WriteSettingsRecord( QSettings &Settings, const QString &strKey, const QVariant &Value )
{
    if ( strKey == "cameraBackground" )
    {
        const auto Color = Value.value<QColor>();
        Settings.setValue( strKey, UsesIniSettings( Settings ) ? ColorText( Color ) : Color.name() );

        return;
    }

    if ( !UsesIniSettings( Settings ) )
    {
        Settings.setValue( strKey, Value );

        return;
    }

    if ( strKey == "Layout/sidebarHeights" && Value.toMap().isEmpty() )
    {
        Settings.remove( strKey );

        return;
    }

    const auto Document = QJsonDocument::fromVariant( ColorRecord( strKey, Value, false ) );

    if ( !Document.isNull() )
        Settings.setValue( strKey, QString::fromUtf8( Document.toJson( QJsonDocument::Compact ) ) );
}

static bool MigrateLayout( QSettings &Settings, QSettings &Layout )
{
    QSettings::SettingsMap State;
    QSettings::SettingsMap Records;
    QSettings::SettingsMap Updates;
    QStringList Removed;
    QStringList Directories;
    const auto PreviousIDs = Layout.value( "ProfileIDs" ).toMap();
    auto IDs = PreviousIDs;

    for ( const auto &strKey : Settings.allKeys() )
    {
        if ( IsLayoutKey( strKey ) )
        {
            State.insert( strKey, Settings.value( strKey ) );
        }
        else if ( IsProfileKey( strKey ) )
        {
            const auto strID = Settings.value( strKey ).toString();

            if ( IsGeneratedID( strID ) )
                Updates.insert( strKey, ProfileAlias( IDs, Settings, strID ) );
        }
        else if ( strKey.startsWith( "Diagnostics/" ) && strKey.count( '/' ) >= 2 )
        {
            const auto strID = strKey.section( '/', 1, 1 );

            if ( IsGeneratedID( strID ) )
            {
                const auto strAlias = ProfileAlias( IDs, Settings, strID );
                Updates.insert( "Diagnostics/" + strAlias + "/" + strKey.section( '/', 2 ), Settings.value( strKey ) );
                Removed.append( strKey );
            }
        }
        else if ( strKey.startsWith( "AutosaveLocations/" ) && IsGeneratedID( strKey.section( '/', 1 ) ) )
        {
            Directories.append( Settings.value( strKey ).toString() );
            Removed.append( strKey );
        }
        else if ( strKey == "Options/cameraBackground" )
        {
            const auto strColor = Settings.value( strKey ).toString();

            if ( strColor.startsWith( '#' ) && QColor::isValidColorName( strColor ) )
                Updates.insert( strKey, ColorText( QColor::fromString( strColor ) ) );
        }
        else if ( IsRecordKey( strKey ) )
        {
            const auto Value = Settings.value( strKey );
            const auto iType = Value.metaType().id();

            if ( iType == QMetaType::QVariantMap || iType == QMetaType::QVariantList )
                Records.insert( strKey, Value );
            else if ( ( strKey == "Options/viewportColours" || strKey == "Options/colourPresets" ) && Value.toString().contains( "\"#" ) )
            {
                const auto Colors = ReadSettingsRecord( Settings, strKey );

                if ( !Colors.isNull() )
                    Records.insert( strKey, Colors );
            }

            if ( strKey == "BuildOptions/configuration" )
            {
                auto Options = ReadSettingsRecord( Settings, strKey ).toMap();

                for ( const auto &strID : Options.keys() )
                {
                    if ( !IsGeneratedID( strID ) )
                        continue;

                    const auto strAlias = ProfileAlias( IDs, Settings, strID );
                    Options.insert( strAlias, Options.take( strID ) );
                    Records.insert( strKey, Options );
                }
            }
        }
    }

    if ( State.isEmpty() && Records.isEmpty() && Updates.isEmpty() && Removed.isEmpty() )
        return true;

    if ( Settings.status() != QSettings::NoError || Layout.status() != QSettings::NoError )
        return false;

    const auto strBackup = Settings.fileName() + ".bak";

    if ( !QFileInfo( strBackup ).isFile() && !QFile::copy( Settings.fileName(), strBackup ) )
        return false;

    for ( auto It = State.cbegin(); It != State.cend(); ++It )
        Layout.setValue( It.key(), It.value() );

    if ( IDs != PreviousIDs )
        Layout.setValue( "ProfileIDs", IDs );

    Layout.sync();

    if ( Layout.status() != QSettings::NoError )
        return false;

    // Peter: QSettings removes child keys too. Keep independent values
    // such as a primitive's side count when moving its old form state.
    QSettings::SettingsMap Children;

    for ( auto It = State.cbegin(); It != State.cend(); ++It )
    {
        Settings.beginGroup( It.key() );

        for ( const auto &strName : Settings.allKeys() )
        {
            const auto strChild = It.key() + "/" + strName;

            if ( !State.contains( strChild ) )
                Children.insert( strChild, Settings.value( strName ) );
        }

        Settings.endGroup();
        Settings.remove( It.key() );
    }

    for ( auto It = Children.cbegin(); It != Children.cend(); ++It )
        Settings.setValue( It.key(), It.value() );

    for ( const auto &strKey : Removed )
        Settings.remove( strKey );

    for ( const auto &strDirectory : Directories )
        RememberAutosaveDirectory( Settings, strDirectory );

    for ( auto It = Updates.cbegin(); It != Updates.cend(); ++It )
        Settings.setValue( It.key(), It.value() );

    for ( auto It = Records.cbegin(); It != Records.cend(); ++It )
        WriteSettingsRecord( Settings, It.key(), It.value() );

    Settings.sync();

    return Settings.status() == QSettings::NoError;
}

bool PreparePortableLayout( const QString &strDirectory )
{
    const QDir Folder( strDirectory );
    const QFileInfo Primary( Folder, "Layout.bin" );
    const QFileInfo Alternate( Folder, "Layout.local.bin" );
    const auto fnUsable = []( const QFileInfo &File )
    {
        return !File.isSymLink() && !File.isJunction() && ( !File.exists() || ( File.isFile() && File.isReadable() && File.isWritable() ) );
    };

    // Peter: I keep window state separate even when Layout.bin is blocked.
    // Once I have a working alternate, I reuse it on subsequent launches.
    const bool bAlternate = !fnUsable( Primary ) || ( Alternate.exists() && fnUsable( Alternate ) );
    const auto &File = bAlternate ? Alternate : Primary;

    if ( !fnUsable( File ) )
        return false;

    if ( bAlternate && !File.exists() && !Primary.isSymLink() && Primary.isFile() && Primary.isReadable() )
    {
        if ( !QFile::copy( Primary.filePath(), File.filePath() ) )
            return false;

        if ( !QFile::setPermissions( File.filePath(), QFile::permissions( File.filePath() ) | QFileDevice::WriteOwner ) )
            return false;
    }

    g_strLayoutFile = File.filePath();

    return true;
}

bool InitializePortableLayout( QSettings &Settings )
{
    const bool bPortable = IsPortableSettings( Settings );
    const auto strDefault = QFileInfo( Settings.fileName() ).absoluteDir().filePath( "Layout.bin" );
    const QFileInfo File( bPortable ? g_strLayoutFile : strDefault );

    if ( File.isSymLink() || File.isJunction() || ( File.exists() && ( !File.isFile() || !File.isWritable() ) ) )
        return false;

    if ( File.exists() && QSettings( File.filePath(), LayoutFormat() ).status() == QSettings::FormatError )
    {
        auto strBackup = File.filePath() + ".bak";

        for ( int i = 1; QFileInfo::exists( strBackup ); ++i )
            strBackup = File.filePath() + ".bak." + QString::number( i );

        if ( !QFile::rename( File.filePath(), strBackup ) )
            return false;

        qWarning( "The saved layout is damaged. A backup was kept beside the layout." );
    }

    QSettings Layout( File.filePath(), LayoutFormat() );

    return MigrateLayout( Settings, Layout );
}

}
