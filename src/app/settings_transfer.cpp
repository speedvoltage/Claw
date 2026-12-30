#include "settings_transfer.h"
#include "editor_options.h"
#include "editor_settings.h"
#include "settings_json.h"
#include "settings_storage.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>

#include <filesystem>

namespace claw
{

namespace
{

constexpr qint64 MAX_TRANSFER_BYTES = 16 * 1024 * 1024;

QString Invalid( const QString &strField )
{
    return QObject::tr( "Invalid or unsupported value for %1. Check the settings file." ).arg( strField );
}

SettingsGroup PreferenceGroup( const QString &strSection, const QString &strKey )
{
    if ( strSection == "appearance" )
        return SettingsGroup::Appearance;

    if ( strSection == "camera" )
        return SettingsGroup::Camera;

    if ( strSection == "grid" )
        return SettingsGroup::Grid;

    if ( strSection == "autosave" )
        return SettingsGroup::Autosave;

    static const QStringList GENERAL{ "independentWindows", "loadWindowPositions", "multipleObjectProperties", "showRoomDialog",
                                      "modernEntityProperties", "historyLength" };
    static const QStringList SNAP{ "snapToVertex", "snapToEdge", "snapRotation", "rotationStep" };
    static const QStringList TOOLS{ "worldBuilding", "showGizmo", "showHandles", "localAxes", "axisX", "axisY", "axisZ",
                                    "stretchArches", "reorientPrimitives", "returnToBlock", "randomPointYaw", "textureBrowserAlpha" };
    static const QStringList VIEWS{ "drawVertices", "drawBrushDimensions", "filterTextures", "liveEntityPreview", "showEntitySprites",
                                    "showBeams", "animateModels", "showUV", "showModels2D", "transparentToolTextures",
                                    "brushEntityOpacity", "showHintSkip", "showTriggers", "showClip", "transparentNullFaces",
                                    "showNullFaces", "previewSky", "animateMaterials" };

    if ( GENERAL.contains( strKey ) )
        return SettingsGroup::General;

    if ( SNAP.contains( strKey ) )
        return SettingsGroup::Snapping;

    if ( TOOLS.contains( strKey ) )
        return SettingsGroup::Tools;

    if ( VIEWS.contains( strKey ) )
        return SettingsGroup::Viewports;

    return SettingsGroup::Editing;
}

const QJsonObject &FactoryOptions()
{
    static const auto Defaults = []
    {
        CEditorSettings Store;
        EditorOptions_t{}.Save( Store );

        return Store.Values();
    }();

    return Defaults;
}

// Peter: I use the editor's own writer as the list of transferable options.
// Other keys in these sections can hold recovery paths or machine-local data.
QJsonObject EditorFields( const QJsonObject &Input, const SettingsGroups &Groups, SettingsGroups *pFound = nullptr )
{
    QJsonObject Result;

    for ( auto Section = FactoryOptions().begin(); Section != FactoryOptions().end(); ++Section )
    {
        const auto Fields = Section.value().toObject();
        const auto Source = Input.value( Section.key() ).toObject();
        QJsonObject Filtered;

        for ( auto It = Fields.begin(); It != Fields.end(); ++It )
        {
            if ( !Source.contains( It.key() ) || It.key() == "autosaveDirectory" )
                continue;

            const auto Group = PreferenceGroup( Section.key(), It.key() );

            if ( pFound )
                pFound->insert( Group );

            if ( Groups.contains( Group ) )
                Filtered.insert( It.key(), Source.value( It.key() ) );
        }

        if ( !Filtered.isEmpty() )
            Result.insert( Section.key(), Filtered );
    }

    return Result;
}

void Overlay( QJsonObject &Destination, const QJsonObject &Fields )
{
    for ( auto It = Fields.begin(); It != Fields.end(); ++It )
    {
        auto Section = Destination.value( It.key() ).toObject();
        const auto Values = It.value().toObject();

        for ( auto Field = Values.begin(); Field != Values.end(); ++Field )
            Section.insert( Field.key(), Field.value() );

        Destination.insert( It.key(), Section );
    }
}

QString CheckEditorFields( const QJsonObject &Fields )
{
    CEditorSettings Source( Fields );
    EditorOptions_t Options;
    Options.Load( Source );
    CEditorSettings Verified;
    Options.Save( Verified );

    for ( auto Section = Fields.begin(); Section != Fields.end(); ++Section )
    {
        const auto Values = Section.value().toObject();
        const auto Saved = Verified.Values().value( Section.key() ).toObject();

        for ( auto It = Values.begin(); It != Values.end(); ++It )
            if ( It.value() != Saved.value( It.key() ) )
                return Invalid( Section.key() + "." + It.key() );
    }

    return {};
}

QString CheckBindings( const QJsonObject &Source, QJsonObject &Result )
{
    const auto Bindings = Source.value( "bindings" );

    if ( !Bindings.isObject() || Bindings.toObject().size() > 4096 )
        return Invalid( "shortcuts.bindings" );

    CEditorSettings Store( { { "shortcuts", Source } } );
    ShortcutBindings Keys;
    LoadShortcuts( Store, Keys );
    const auto Entries = Bindings.toObject();

    for ( auto It = Entries.begin(); It != Entries.end(); ++It )
    {
        for ( const auto &Binding : It.value().toArray() )
            if ( !Binding.isString() && Binding.toObject().value( "combinedKey" ).toInt() <= 0 )
                return Invalid( "shortcuts." + It.key() );

        if ( It.key() == "drag.model" )
            continue;

        if ( !It.value().isArray() || !Keys.contains( It.key() ) || It.value().toArray().size() != Keys.value( It.key() ).size() ||
             It.value().toArray().size() > 64 || It.key().isEmpty() || It.key().contains( '/' ) )
            return Invalid( "shortcuts." + It.key() );
    }

    const auto strConflict = ValidateShortcuts( Keys );

    if ( !strConflict.isEmpty() )
        return strConflict;

    CEditorSettings Clean;
    SaveShortcuts( Clean, Keys );
    Result.insert( "bindings", Clean.Values().value( "shortcuts" ).toObject().value( "bindings" ).toObject() );

    return {};
}

bool BoundedDepth( const QJsonValue &Value, int nLevels = 0 )
{
    if ( nLevels > 32 )
        return false;

    if ( Value.isArray() )
    {
        for ( const auto &Child : Value.toArray() )
            if ( !BoundedDepth( Child, nLevels + 1 ) )
                return false;
    }
    else if ( Value.isObject() )
    {
        for ( const auto &Child : Value.toObject() )
            if ( !BoundedDepth( Child, nLevels + 1 ) )
                return false;
    }

    return true;
}

bool ProtectedFile( const QString &strPath, const QString &strDirectory )
{
    const QFileInfo Target( strPath );

    if ( strDirectory.isEmpty() || !SafeFile( strPath ) )
        return true;

    const QDir Folder( strDirectory );
    const auto Parent = Target.dir().canonicalPath();
    const auto Root = Folder.canonicalPath();

    if ( Parent.isEmpty() || Root.isEmpty() )
        return true;

    const auto strRelative = QDir( Root ).relativeFilePath( Parent + "/" + Target.fileName() );

    if ( strRelative.startsWith( "MigrationBackup/", Qt::CaseInsensitive ) || strRelative.startsWith( "CrashReports/", Qt::CaseInsensitive ) ||
         strRelative.startsWith( "Recovery/", Qt::CaseInsensitive ) )
        return true;

    for ( const auto *pszFile : { "Editor.json", "Editor.json.bak", "WindowState.bin", ".settings.lock", "claw-first-run.txt",
                                  "Editor.ini", "Layout.bin", "Layout.local.bin", "GameProfiles.json", "Shortcuts.json", "Layout.json" } )
    {
        if ( strRelative.compare( QLatin1String( pszFile ), Qt::CaseInsensitive ) == 0 )
            return true;

        if ( Target.exists() && Folder.exists( pszFile ) )
        {
            std::error_code Error;

            if ( std::filesystem::equivalent( Target.filesystemFilePath(), QFileInfo( Folder, pszFile ).filesystemFilePath(), Error ) || Error )
                return true;
        }
    }

    return false;
}

struct ToolField_t
{
    const char *pszKey;
    QJsonValue::Type Type;
    double dblMin = 0;
    double dblMax = 0;
    bool bInteger = false;
};

constexpr ToolField_t TOOLS[] = {
    { "editing/returnToBlock", QJsonValue::Bool },
    { "editing/randomPointYaw", QJsonValue::Bool },
    { "editing/textureBrowserAlpha", QJsonValue::Bool },
    { "terrain/mode", QJsonValue::String },
    { "terrain/radius", QJsonValue::Double, 0, 1024, true },
    { "terrain/strength", QJsonValue::Double, 1, 100, true },
    { "terrain/snap", QJsonValue::Bool },
    { "terrain/sew", QJsonValue::Bool },
    { "terrain/alwaysGrid", QJsonValue::Bool },
    { "terrain/hideMask", QJsonValue::Bool },
    { "overlays/loadHulls", QJsonValue::Bool },
    { "overlays/loadPortals", QJsonValue::Bool },
    { "textureFit/horizontal", QJsonValue::Double, 0.0001, 65536 },
    { "textureFit/vertical", QJsonValue::Double, 0.0001, 65536 },
    { "room/create", QJsonValue::Bool },
    { "room/null", QJsonValue::Bool },
    { "room/wall", QJsonValue::String },
    { "room/floor", QJsonValue::String },
    { "room/ceiling", QJsonValue::String },
    { "room/x", QJsonValue::Double, 34, 8160, true },
    { "room/y", QJsonValue::Double, 34, 8160, true },
    { "room/z", QJsonValue::Double, 74, 8160, true },
    { "primitives/cylinder/sides", QJsonValue::Double, 3, 64, true },
    { "primitives/spike/sides", QJsonValue::Double, 3, 64, true },
    { "primitives/rock/sides", QJsonValue::Double, 4, 64, true },
    { "primitives/sphere/sides", QJsonValue::Double, 3, 16, true },
    { "primitives/sphere/subdivisions", QJsonValue::Double, 1, 4, true },
    { "primitives/sphere/faces", QJsonValue::Double, 4, 128, true },
    { "primitives/sphere/detail", QJsonValue::String },
    { "primitives/arch/parameters/archSegments", QJsonValue::Double, 1, 256, true },
    { "primitives/arch/parameters/archWallThickness", QJsonValue::Double, -65536, 65536 },
    { "primitives/arch/parameters/archStartDegrees", QJsonValue::Double, -360, 360 },
    { "primitives/arch/parameters/archSweepDegrees", QJsonValue::Double, -360, 360 },
    { "primitives/arch/parameters/archRisePerSegment", QJsonValue::Double, -65536, 65536 },
    { "primitives/arch/parameters/archStretchToBounds", QJsonValue::Bool },
    { "primitives/torus/parameters/torusSegments", QJsonValue::Double, 1, 32, true },
    { "primitives/torus/parameters/torusSweepDegrees", QJsonValue::Double, -360, 360 },
    { "primitives/torus/parameters/torusSides", QJsonValue::Double, 3, 16, true },
    { "primitives/torus/parameters/torusTubePercent", QJsonValue::Double, 1, 99 },
    { "primitives/torus/parameters/torusWallThickness", QJsonValue::Double, 1, 65536 },
    { "primitives/torus/parameters/torusHollow", QJsonValue::Bool },
    { "primitives/torus/parameters/torusTriangulate", QJsonValue::Bool },
    { "primitives/text/parameters/textHeight", QJsonValue::Double, 0.01, 65536 },
    { "primitives/text/parameters/textDepth", QJsonValue::Double, 0.01, 65536 },
    { "primitives/text/parameters/textSpacing", QJsonValue::Double, 0, 65536 },
    { "primitives/text/parameters/textSizing", QJsonValue::String },
    { "primitives/text/parameters/textCurves", QJsonValue::String },
    { "primitives/text/parameters/textProportions", QJsonValue::Bool },
    { "primitives/text/parameters/typeface", QJsonValue::Object } };

constexpr ToolField_t STAIRS[] = {
    { "stairCount", QJsonValue::Double, 1, 128, true },
    { "stairWidth", QJsonValue::Double, 0.01, 65536 },
    { "stairStart", QJsonValue::Double, -360, 360 },
    { "stairTurn", QJsonValue::Double, -1440, 1440 },
    { "stairOpen", QJsonValue::Bool },
    { "stairReverse", QJsonValue::Bool },
    { "stairThickness", QJsonValue::Double, 0.01, 65536 } };

QString ToolFields( const QJsonObject &Source, QJsonObject &Result, bool bReset )
{
    const auto fnTransfer = [&]( const ToolField_t &Field, const QStringList &Keys ) -> QString
    {
        QJsonValue Value( Source );

        for ( const auto &strKey : Keys )
        {
            if ( !Value.isObject() && !Value.isUndefined() )
                return Invalid( Keys.first() );

            Value = Value.toObject().value( strKey );
        }

        if ( !bReset )
        {
            if ( Value.isUndefined() )
                return {};

            if ( Value.type() != Field.Type ||
                 ( Value.isDouble() && ( Value.toDouble() < Field.dblMin || Value.toDouble() > Field.dblMax ||
                                         ( Field.bInteger && Value.toInt() != Value.toDouble() ) ) ) )
                return Invalid( Field.pszKey );

            if ( Keys.last() == "mode" || Keys.last() == "detail" )
            {
                const auto strKey = Keys.last() == "mode" ? "Terrain/mode" : "Primitives/sphere/detail";

                if ( DecodeSetting( strKey, Value ).toInt() < 0 )
                    return Invalid( Field.pszKey );
            }

            if ( Keys.last() == "typeface" )
            {
                const QJsonObject Font{ { "typeface", Value } };
                const auto strKey = "Primitives/14";

                if ( EncodeSetting( strKey, DecodeSetting( strKey, Font ) ) != Font )
                    return Invalid( Field.pszKey );
            }
        }

        AssignSetting( Result, Keys, bReset ? QJsonValue( QJsonValue::Undefined ) : Value );

        return {};
    };

    for ( const auto &Field : TOOLS )
    {
        const auto strError = fnTransfer( Field, QString::fromLatin1( Field.pszKey ).split( '/' ) );

        if ( !strError.isEmpty() )
            return strError;
    }

    for ( const auto *pszShape : { "stairs", "ramp", "curvedStairs", "curvedRamp" } )
        for ( const auto &Field : STAIRS )
        {
            const auto strError = fnTransfer( Field, { "primitives", pszShape, "parameters", Field.pszKey } );

            if ( !strError.isEmpty() )
                return strError;
        }

    return {};
}

QString Transfer( const QJsonObject &Source, const SettingsGroups &Groups, QJsonObject &Result, QStringList *pWarnings )
{
    const auto Fields = EditorFields( Source, Groups );
    auto strError = CheckEditorFields( Fields );

    if ( !strError.isEmpty() )
        return strError;

    Overlay( Result, Fields );

    if ( Groups.contains( SettingsGroup::Appearance ) )
    {
        const auto Presets = Source.value( "appearance" ).toObject().value( "colourPresets" );

        if ( !Presets.isUndefined() )
        {
            const auto strKey = "Options/colourPresets";

            if ( !Presets.isObject() || EncodeSetting( strKey, DecodeSetting( strKey, Presets ) ) != Presets )
                return Invalid( "appearance.colourPresets" );

            Overlay( Result, { { "appearance", QJsonObject{ { "colourPresets", Presets } } } } );
        }
    }

    if ( Groups.contains( SettingsGroup::Tools ) )
    {
        strError = ToolFields( Source, Result, false );

        if ( !strError.isEmpty() )
            return strError;
    }

    if ( Groups.contains( SettingsGroup::Shortcuts ) && ( !pWarnings || Source.value( "shortcuts" ).toObject().contains( "bindings" ) ) )
    {
        auto Shortcuts = Result.value( "shortcuts" ).toObject();
        auto Saved = Source.value( "shortcuts" ).toObject();

        if ( !Saved.contains( "bindings" ) )
            Saved.insert( "bindings", QJsonObject{} );

        strError = CheckBindings( Saved, Shortcuts );

        if ( !strError.isEmpty() )
            return strError;

        Result.insert( "shortcuts", Shortcuts );
    }

    if ( Groups.contains( SettingsGroup::Games ) && Source.value( "gameProfiles" ).toObject().contains( "configuration" ) )
    {
        auto Games = Result.value( "gameProfiles" ).toObject();
        strError = TransferProfiles( Source.value( "gameProfiles" ).toObject(), Games, pWarnings );

        if ( !strError.isEmpty() )
            return strError;

        Result.insert( "gameProfiles", Games );
    }

    return {};
}

}

SettingsGroups AvailableSettings( const QJsonObject &Data )
{
    SettingsGroups Groups;
    EditorFields( Data, {}, &Groups );

    if ( Data.value( "appearance" ).toObject().contains( "colourPresets" ) )
        Groups.insert( SettingsGroup::Appearance );

    QJsonObject Tools;

    if ( !ToolFields( Data, Tools, false ).isEmpty() || !Tools.isEmpty() )
        Groups.insert( SettingsGroup::Tools );

    if ( Data.value( "shortcuts" ).toObject().contains( "bindings" ) )
        Groups.insert( SettingsGroup::Shortcuts );

    if ( Data.value( "gameProfiles" ).toObject().contains( "configuration" ) )
        Groups.insert( SettingsGroup::Games );

    return Groups;
}

QString ReadSettingsFile( const QString &strPath, QJsonObject &Data )
{
    QFile File( strPath );

    if ( !QFileInfo( File ).isFile() || !File.open( QIODevice::ReadOnly ) )
        return QObject::tr( "Cannot read %1. %2" ).arg( strPath, File.errorString() );

    const auto Bytes = File.read( MAX_TRANSFER_BYTES + 1 );

    if ( Bytes.isEmpty() || Bytes.size() != File.size() || Bytes.size() > MAX_TRANSFER_BYTES || File.error() != QFileDevice::NoError )
        return QObject::tr( "Choose a complete, non-empty settings file up to 16 MiB." );

    QJsonParseError Error;
    const auto Document = QJsonDocument::fromJson( Bytes, &Error );

    if ( Error.error != QJsonParseError::NoError )
        return QObject::tr( "Invalid JSON at byte %1. %2" ).arg( Error.offset ).arg( Error.errorString() );

    auto Source = Document.object();
    const int iVersion = Source.value( "schemaVersion" ).toInt();

    if ( !Document.isObject() || iVersion < 1 || iVersion > SETTINGS_SCHEMA_VERSION || !BoundedDepth( Source ) )
        return QObject::tr( "Unrecognized settings file, excessive nesting or unsupported schema version." );

    if ( iVersion == 1 )
    {
        if ( Source.contains( "options" ) && !Source.value( "options" ).isObject() )
            return Invalid( "options" );

        const auto Games = Source.contains( "configuration" ) ? Source : Source.value( "gameProfiles" ).toObject();
        const auto Shortcuts = Source.contains( "bindings" ) ? Source : Source.value( "shortcuts" ).toObject();
        Source = ConsolidateSettings( Source, Games, Shortcuts, {} );
    }

    for ( const auto *pszSection : { "appearance", "editing", "camera", "grid", "autosave", "gameProfiles", "shortcuts" } )
        if ( Source.contains( pszSection ) && !Source.value( pszSection ).isObject() )
            return Invalid( pszSection );

    if ( AvailableSettings( Source ).isEmpty() )
        return QObject::tr( "This file contains no transferable Claw settings." );

    Data = Source;

    return {};
}

QString ExportSettingsFile( const QString &strPath, const QString &strDirectory, const QJsonObject &Draft, const SettingsGroups &Groups )
{
    if ( ProtectedFile( strPath, strDirectory ) )
        return QObject::tr( "Choose a separate file outside Claw's internal settings and backups." );

    QJsonObject Export{ { "schemaVersion", SETTINGS_SCHEMA_VERSION } };
    const auto strProblem = Transfer( Draft, Groups, Export, nullptr );

    if ( !strProblem.isEmpty() )
        return strProblem;

    const auto Bytes = QJsonDocument( Export ).toJson( QJsonDocument::Indented );

    if ( Export.size() < 2 || Bytes.size() > MAX_TRANSFER_BYTES )
        return QObject::tr( "Select settings to export within the 16 MiB limit." );

    QSaveFile File( strPath );

    if ( !File.open( QIODevice::WriteOnly ) || File.write( Bytes ) != Bytes.size() || !File.commit() )
        return QObject::tr( "Cannot export to %1. %2" ).arg( strPath, File.errorString() );

    return {};
}

QString ImportPreferences( const QJsonObject &Data, const SettingsGroups &Groups, QJsonObject &Draft, QStringList &Warnings )
{
    auto Proposed = Draft;
    const auto strProblem = Transfer( Data, Groups, Proposed, &Warnings );

    if ( strProblem.isEmpty() )
        Draft = Proposed;

    return strProblem;
}

void RestorePreferences( QJsonObject &Draft )
{
    CEditorSettings Store( Draft );
    EditorOptions_t{}.Save( Store );
    Store.Remove( "Options/colourPresets" );
    Draft = Store.Values();
    ToolFields( {}, Draft, true );
}

}
