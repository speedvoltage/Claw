#include "settings_json.h"
#include "settings_storage.h"
#include "editor_settings.h"

#include <QColor>
#include <QDataStream>
#include <QFont>
#include <QGuiApplication>
#include <QIODevice>
#include <QJsonArray>
#include <QKeySequence>
#include <QScreen>
#include <QWidget>
#include <QStringConverter>

namespace claw
{

namespace
{

const QStringList PROJECTIONS{ "camera", "top", "front", "side" };
const QStringList MODES{ "wireframe", "flat", "textured", "shadedTextured", "lightingPreview", "orthoTexturedShaded" };
const QStringList PLACEMENTS{ "normal", "minimized", "maximized" };
const QStringList TERRAIN{ "sculpt", "smooth", "flatten" };
const QStringList DETAIL{ "sides", "subdivisions", "faceCount" };
const QStringList SHAPES{ "block", "wedge", "cylinder", "spike", "sphere", "arch", "torus", "prefab", "rock", "polygon",
                          "stairs", "ramp", "curvedStairs", "curvedRamp", "text" };

QString LowerInitial( QString strName )
{
    if ( !strName.isEmpty() )
        strName[0] = strName.at( 0 ).toLower();

    return strName;
}

QJsonValue ColorValue( QColor Color )
{
    if ( !Color.isValid() )
        return QJsonValue::Null;

    return QJsonObject{ { "red", Color.red() }, { "green", Color.green() }, { "blue", Color.blue() }, { "alpha", Color.alpha() } };
}

QColor ReadColor( const QJsonValue &Value )
{
    const auto Color = Value.toObject();
    const int iRed = Color.value( "red" ).toInt( -1 );
    const int iGreen = Color.value( "green" ).toInt( -1 );
    const int iBlue = Color.value( "blue" ).toInt( -1 );
    const int iAlpha = Color.value( "alpha" ).toInt( 255 );

    if ( iRed < 0 || iRed > 255 || iGreen < 0 || iGreen > 255 || iBlue < 0 || iBlue > 255 || iAlpha < 0 || iAlpha > 255 )
        return {};

    return QColor( iRed, iGreen, iBlue, iAlpha );
}

QJsonArray ColorList( const QVariant &Value )
{
    QJsonArray Result;

    for ( const auto &Color : Value.toList() )
        Result.append( ColorValue( Color.value<QColor>() ) );

    return Result;
}

QVariantList ReadColors( const QJsonValue &Data )
{
    QVariantList Result;

    for ( const auto &Value : Data.toArray() )
        Result.append( ReadColor( Value ) );

    return Result;
}

QVariantMap Bounds( QRect Rect )
{
    return { { "x", Rect.x() }, { "y", Rect.y() }, { "width", Rect.width() }, { "height", Rect.height() } };
}

QRect ReadBounds( const QVariantMap &Data )
{
    const auto Fields = QJsonObject::fromVariantMap( Data );
    const int iX = Fields.value( "x" ).toInt();
    const int iY = Fields.value( "y" ).toInt();
    const int nWidth = Fields.value( "width" ).toInt();
    const int nHeight = Fields.value( "height" ).toInt();

    if ( nWidth < 1 || nHeight < 1 || nWidth > 100000 || nHeight > 100000 ||
         iX < -1000000 || iX > 1000000 || iY < -1000000 || iY > 1000000 )
        return {};

    return { iX, iY, nWidth, nHeight };
}

QJsonObject Pane( int iProjection, int iMode )
{
    return { { "projection", PROJECTIONS.value( iProjection ) }, { "displayMode", MODES.value( iMode ) } };
}

QJsonObject WindowLayout( const QVariantMap &Layout )
{
    QJsonArray Records;

    for ( const auto &Value : Layout.value( "records" ).toList() )
    {
        const auto Entry = Value.toMap();
        auto Data = Pane( Entry.value( "projection" ).toInt(), Entry.value( "displayMode" ).toInt() );
        Data.insert( "placement", PLACEMENTS.value( Entry.value( "placement" ).toInt() ) );
        Data.insert( "bounds", QJsonObject::fromVariantMap( Bounds( Entry.value( "bounds" ).toRect() ) ) );
        Records.append( Data );
    }

    return { { "version", 3 }, { "records", Records } };
}

QVariantMap ReadWindowLayout( const QJsonObject &Layout )
{
    QVariantList Records;

    for ( const auto &Value : Layout.value( "records" ).toArray() )
    {
        const auto Entry = Value.toObject();
        Records.append( QVariantMap{
            { "placement", int( PLACEMENTS.indexOf( Entry.value( "placement" ).toString() ) ) },
            { "projection", int( PROJECTIONS.indexOf( Entry.value( "projection" ).toString() ) ) },
            { "displayMode", int( MODES.indexOf( Entry.value( "displayMode" ).toString() ) ) },
            { "bounds", ReadBounds( Entry.value( "bounds" ).toObject().toVariantMap() ) } } );
    }

    return { { "version", Layout.value( "version" ).toInt() }, { "records", Records } };
}

const QStringList FONT_STYLES{ "normal", "italic", "oblique" };

QJsonObject TextFont( const QFont &Font )
{
    QJsonObject Typeface{ { "families", QJsonArray::fromStringList( Font.families() ) },
                          { "styleName", Font.styleName() },
                          { "style", FONT_STYLES.value( Font.style() ) },
                          { "weight", int( Font.weight() ) },
                          { "stretch", Font.stretch() },
                          { "underline", Font.underline() },
                          { "strikeOut", Font.strikeOut() },
                          { "kerning", Font.kerning() } };

    if ( Font.pixelSize() > 0 )
        Typeface.insert( "pixelSize", Font.pixelSize() );
    else
        Typeface.insert( "pointSize", Font.pointSizeF() );

    return Typeface;
}

QFont ReadTextFont( const QJsonObject &Typeface )
{
    QFont Font( Typeface.value( "families" ).toVariant().toStringList() );
    const int nPixels = Typeface.value( "pixelSize" ).toInt();
    const double dblPoints = Typeface.value( "pointSize" ).toDouble();

    if ( nPixels > 0 && nPixels <= 65535 )
        Font.setPixelSize( nPixels );
    else if ( dblPoints > 0 && dblPoints <= 65535 )
        Font.setPointSizeF( dblPoints );

    const auto iStyle = FONT_STYLES.indexOf( Typeface.value( "style" ).toString() );
    const int nWeight = Typeface.value( "weight" ).toInt();
    const int nStretch = Typeface.value( "stretch" ).toInt();

    if ( iStyle >= 0 )
        Font.setStyle( QFont::Style( iStyle ) );

    if ( nWeight > 0 && nWeight <= 1000 )
        Font.setWeight( QFont::Weight( nWeight ) );

    if ( nStretch > 0 && nStretch <= 4000 )
        Font.setStretch( nStretch );

    Font.setStyleName( Typeface.value( "styleName" ).toString() );
    Font.setUnderline( Typeface.value( "underline" ).toBool() );
    Font.setStrikeOut( Typeface.value( "strikeOut" ).toBool() );
    Font.setKerning( Typeface.value( "kerning" ).toBool( true ) );

    return Font;
}

bool ReadableValue( const QVariant &Value )
{
    switch ( Value.typeId() )
    {
    case QMetaType::UnknownType:
    case QMetaType::Nullptr:
    case QMetaType::Bool:
    case QMetaType::Int:
    case QMetaType::UInt:
    case QMetaType::LongLong:
    case QMetaType::Float:
    case QMetaType::Double:
    case QMetaType::QString:
    case QMetaType::QStringList:
        return true;

    case QMetaType::QVariantMap:
        for ( const auto &Item : Value.toMap() )
            if ( !ReadableValue( Item ) )
                return false;

        return true;

    case QMetaType::QVariantList:
        for ( const auto &Item : Value.toList() )
            if ( !ReadableValue( Item ) )
                return false;

        return true;

    default:
        return false;
    }
}

QJsonValue PrimitiveFields( const QVariantMap &Record )
{
    QJsonObject Data;

    for ( auto It = Record.cbegin(); It != Record.cend(); ++It )
    {
        if ( It.key() == "typeface" )
            Data.insert( "typeface", TextFont( It.value().value<QFont>() ) );
        else if ( ReadableValue( It.value() ) )
            Data.insert( LowerInitial( It.key() ), QJsonValue::fromVariant( It.value() ) );
        else
            return QJsonValue::Undefined;
    }

    return Data;
}

QVariantMap ReadPrimitiveFields( const QJsonObject &Fields )
{
    QVariantMap Data;

    for ( auto It = Fields.begin(); It != Fields.end(); ++It )
    {
        auto strKey = It.key();

        if ( strKey == "typeface" )
        {
            if ( It.value().isObject() )
                Data.insert( strKey, ReadTextFont( It.value().toObject() ) );
        }
        else if ( !strKey.isEmpty() )
        {
            strKey[0] = strKey.at( 0 ).toUpper();
            Data.insert( strKey, It.value().toVariant() );
        }
    }

    return Data;
}

void ConvertChoice( QJsonObject &Fields, const QString &strKey, const QStringList &Names, bool bWriting )
{
    const auto Value = Fields.value( strKey );

    if ( Value.isUndefined() )
        return;

    if ( bWriting )
    {
        const int iIndex = Value.toInt( -1 );

        if ( iIndex >= 0 && iIndex < Names.size() )
            Fields.insert( strKey, Names[iIndex] );
    }
    else if ( Value.isString() )
    {
        Fields.insert( strKey, int( Names.indexOf( Value.toString() ) ) );
    }
}

QJsonObject CompileSettings( QJsonObject Profiles, bool bWriting )
{
    for ( auto It = Profiles.begin(); It != Profiles.end(); ++It )
    {
        auto Options = It.value().toObject();
        ConvertChoice( Options, "mode", { "normal", "expert" }, bWriting );

        if ( Options.value( "normal" ).isObject() )
        {
            auto Normal = Options.value( "normal" ).toObject();
            ConvertChoice( Normal, "csg", { "full", "entitiesOnly", "skip" }, bWriting );
            ConvertChoice( Normal, "vis", { "normal", "fast", "skip" }, bWriting );
            ConvertChoice( Normal, "rad", { "normal", "extra", "skip" }, bWriting );
            Options.insert( "normal", Normal );
        }

        auto Sequences = Options.value( "sequences" ).toArray();

        for ( auto Sequence : Sequences )
        {
            auto Record = Sequence.toObject();
            auto Steps = Record.value( "steps" ).toArray();

            for ( auto Step : Steps )
            {
                auto Fields = Step.toObject();
                ConvertChoice( Fields, "action", { "program", "directory", "copy", "check", "launch", "rename", "delete" }, bWriting );

                if ( Fields.value( "program" ).isObject() )
                {
                    auto Program = Fields.value( "program" ).toObject();
                    ConvertChoice( Program, "window", { "default", "hidden", "newConsole" }, bWriting );
                    const auto Encoding = Program.value( "encoding" );
                    const int iEncoding = Encoding.toInt( -1 );

                    if ( bWriting && iEncoding >= 0 && iEncoding <= QStringConverter::LastEncoding )
                        Program.insert( "encoding", QString::fromLatin1( QStringConverter::nameForEncoding( QStringConverter::Encoding( iEncoding ) ) ) );
                    else if ( !bWriting && Encoding.isString() )
                        Program.insert( "encoding", int( QStringConverter::encodingForName( Encoding.toString().toLatin1() ).value_or( QStringConverter::Utf8 ) ) );

                    Fields.insert( "program", Program );
                }

                Step = Fields;
            }

            Record.insert( "steps", Steps );
            Sequence = Record;
        }

        if ( Options.contains( "sequences" ) )
            Options.insert( "sequences", Sequences );

        It.value() = Options;
    }

    return Profiles;
}

QJsonArray Shortcuts( const QVariantList &Bindings )
{
    QJsonArray Keys;

    for ( const auto &Binding : Bindings )
    {
        const int iKey = Binding.toInt();
        const QKeySequence Key( QKeyCombination::fromCombined( iKey ) );
        const auto strText = Key.toString( QKeySequence::PortableText );

        if ( !strText.isEmpty() && QKeySequence::fromString( strText, QKeySequence::PortableText ) == Key )
            Keys.append( strText );
        else
            Keys.append( QJsonObject{ { "combinedKey", iKey } } );
    }

    return Keys;
}

QVariant ReadShortcuts( const QJsonValue &Data )
{
    if ( !Data.isArray() )
        return {};

    QVariantList Keys;

    for ( const auto &Value : Data.toArray() )
    {
        const auto Key = Value.isString() ? QKeySequence::fromString( Value.toString(), QKeySequence::PortableText )
                                          : QKeySequence( QKeyCombination::fromCombined( Value.toObject().value( "combinedKey" ).toInt() ) );

        if ( Key.count() == 1 && Key[0].key() != Qt::Key_unknown )
            Keys.append( Key[0].toCombined() );
    }

    if ( Keys.isEmpty() && !Data.toArray().isEmpty() )
        return {};

    return Keys;
}

}

namespace
{

QString OptionSection( const QString &strName )
{
    static const QStringList APPEARANCE{ "theme", "darkMode", "colourPresets", "viewportColours", "cameraBackground",
                                         "whiteOnBlack", "visGroupColors", "crosshair", "scrollbars", "selectionOutline" };
    static const QStringList CAMERA{ "horizontalFov", "forwardSpeed", "modelDistance", "farClip", "mouseSensitivity", "mouseLook",
                                     "reverseMouseY", "timeToTopSpeed", "centerOnCamera" };
    static const QStringList GRID{ "newMapGridSize", "gridExtent", "gridIntensity", "hideSmallGrid", "highlight64", "highlight1024",
                                   "highlightGridLines", "highlightEvery", "dottedGrid" };
    static const QStringList AUTOSAVE{ "autosaveEnabled", "autosaveDirectory", "autosaveMinutes", "autosaveIterations", "autosaveMegabytes" };

    if ( APPEARANCE.contains( strName ) )
        return "appearance";

    if ( CAMERA.contains( strName ) )
        return "camera";

    if ( GRID.contains( strName ) )
        return "grid";

    if ( AUTOSAVE.contains( strName ) )
        return "autosave";

    return "editing";
}

}

QJsonObject ConsolidateSettings( QJsonObject Editor, QJsonObject Profiles, QJsonObject Shortcuts, QJsonObject Layout )
{
    Editor.insert( "schemaVersion", SETTINGS_SCHEMA_VERSION );
    const auto Options = Editor.take( "options" ).toObject();

    for ( auto It = Options.begin(); It != Options.end(); ++It )
    {
        const auto strSection = OptionSection( It.key() );
        auto Section = Editor.value( strSection ).toObject();
        Section.insert( It.key(), It.value() );
        Editor.insert( strSection, Section );
    }

    auto Files = Editor.take( "files" ).toObject();

    if ( Files.contains( "recentMaps" ) )
        Editor.insert( "recentFiles", Files.take( "recentMaps" ) );

    if ( !Files.isEmpty() )
        Editor.insert( "files", Files );

    if ( Editor.contains( "autosaveLocations" ) )
    {
        auto Autosave = Editor.value( "autosave" ).toObject();
        Autosave.insert( "locations", Editor.take( "autosaveLocations" ) );
        Editor.insert( "autosave", Autosave );
    }

    Profiles.remove( "schemaVersion" );
    Shortcuts.remove( "schemaVersion" );
    Layout.remove( "schemaVersion" );
    Editor.insert( "gameProfiles", Profiles );
    Editor.insert( "shortcuts", Shortcuts );
    Editor.insert( "layout", Layout );

    return Editor;
}

void AssignSetting( QJsonObject &Data, const QStringList &Fields, const QJsonValue &Value, qsizetype iField )
{
    const auto &strName = Fields.at( iField );

    if ( iField + 1 == Fields.size() )
    {
        Data.insert( strName, Value );

        return;
    }

    auto Child = Data.value( strName ).toObject();
    AssignSetting( Child, Fields, Value, iField + 1 );

    if ( Child.isEmpty() )
        Data.remove( strName );
    else
        Data.insert( strName, Child );
}

QStringList SettingPath( const QString &strKey )
{
    auto Fields = strKey.split( '/' );
    const auto strGroup = Fields.first();
    Fields.first() = LowerInitial( strGroup );

    if ( strGroup == "Options" && Fields.size() > 1 )
        Fields.first() = OptionSection( Fields[1] );
    else if ( strKey == "AutosaveLocations" )
        Fields = { "autosave", "locations" };
    else if ( strKey == "Files/recentMaps" )
        Fields = { "recentFiles" };
    else if ( strGroup == "BuildOptions" )
        Fields = { "gameProfiles", "buildOptions" };
    else if ( strGroup == "Diagnostics" || ( strGroup == "TextureLibrary" && Fields.size() >= 3 ) )
        Fields = { "gameProfiles", Fields.first(), strKey.section( '/', 1, -2 ), Fields.last() };
    else if ( strGroup == "KeyboardShortcuts" )
    {
        Fields.first() = "bindings";
        Fields.prepend( "shortcuts" );
    }
    else if ( strKey == "Layout/geometry" )
        Fields = { "layout", "mainWindow" };
    else if ( strGroup == "AssetBrowsers" && Fields.last().endsWith( "geometry", Qt::CaseInsensitive ) )
        Fields.prepend( "layout" );
    else if ( strGroup == "Files" && Fields.size() >= 3 )
    {
        const auto strSection = Fields[1];
        const bool bProfile = strSection == "gameProfiles" || strSection == "textureMounts";
        const bool bChild = strSection == "cameraViews" && Fields.size() > 3 &&
                            ( Fields.last() == "construction" || Fields.last() == "backgrounds" );
        const auto strField = bChild ? Fields.last() : QStringLiteral( "camera" );
        Fields = { bProfile ? "gameProfiles" : "layout", strSection, strKey.section( '/', 2, bChild ? -2 : -1 ) };

        if ( strSection == "cameraViews" )
            Fields.append( strField );
    }
    else if ( strGroup == "Primitives" && Fields.size() >= 2 && Fields[1] != "sphere" )
    {
        const int iShape = Fields[1].toInt();
        Fields[1] = SHAPES.value( iShape, Fields[1] );

        if ( Fields.size() == 2 )
            Fields.append( "parameters" );
    }
    else if ( ( strGroup == "Room" || strGroup == "Overlays" ) && Fields.size() == 2 )
        Fields[1] = LowerInitial( Fields[1] );

    return Fields;
}

QJsonValue EncodeSetting( const QString &strKey, const QVariant &Value )
{
    if ( strKey == "BuildOptions/configuration" && ReadableValue( Value ) )
        return CompileSettings( QJsonObject::fromVariantMap( Value.toMap() ), true );

    if ( strKey == "Options/cameraBackground" )
        return ColorValue( Value.value<QColor>() );

    if ( strKey == "Options/viewportColours" )
        return ColorList( Value );

    if ( strKey == "Options/colourPresets" )
    {
        QJsonObject Presets;
        const auto Records = Value.toMap();

        for ( auto It = Records.begin(); It != Records.end(); ++It )
            Presets.insert( It.key(), ColorList( It.value() ) );

        return Presets;
    }

    if ( strKey.startsWith( "KeyboardShortcuts/" ) )
        return Shortcuts( Value.toList() );

    if ( strKey == "Layout/splitters" )
    {
        QDataStream Stream( Value.toByteArray() );
        quint32 iHorizontal{};
        quint32 iVertical{};
        Stream >> iHorizontal >> iVertical;

        if ( Stream.status() != QDataStream::Ok || !Stream.atEnd() || iHorizontal < 1 || iHorizontal > 9999 || iVertical < 1 || iVertical > 9999 )
            return QJsonValue::Undefined;

        return QJsonObject{ { "horizontal", iHorizontal / 10000.0 }, { "vertical", iVertical / 10000.0 } };
    }

    if ( strKey == "Layout/windows" )
    {
        const auto Layout = UpgradeMapLayout( Value.toMap() );

        if ( Layout.isEmpty() )
            return QJsonValue::Undefined;

        return WindowLayout( Layout );
    }

    if ( strKey.startsWith( "Layout/paneModes/" ) || strKey == "Layout/independentMode" )
        return Pane( Value.toList().value( 0 ).toInt(), Value.toList().value( 1 ).toInt() );

    if ( strKey.startsWith( "Primitives/" ) && strKey.count( '/' ) == 1 )
        return PrimitiveFields( Value.toMap() );

    if ( strKey == "Primitives/sphere/detail" )
        return DETAIL.value( Value.toInt() );

    if ( strKey == "Terrain/mode" )
        return TERRAIN.value( Value.toInt() );

    if ( strKey.startsWith( "Files/cameraViews/" ) && !ReadableValue( Value ) )
        return QJsonValue::Undefined;

    if ( strKey.startsWith( "Files/cameraViews/" ) && SettingPath( strKey ).last() == "camera" )
    {
        auto Data = QJsonObject::fromVariantMap( Value.toMap() );
        Data.insert( "mode", MODES.value( Data.value( "mode" ).toInt() ) );

        return Data;
    }

    if ( strKey.startsWith( "Files/cameraViews/" ) && strKey.endsWith( "/construction" ) )
    {
        auto Data = QJsonObject::fromVariantMap( Value.toMap() );
        ConvertChoice( Data, "space", { "inPlane", "projected", "spatial" }, true );

        return Data;
    }

    return ReadableValue( Value ) ? QJsonValue::fromVariant( Value ) : QJsonValue( QJsonValue::Undefined );
}

QVariant DecodeSetting( const QString &strKey, const QJsonValue &Value )
{
    const auto Data = Value.toObject();

    if ( strKey == "BuildOptions/configuration" )
        return CompileSettings( Data, false ).toVariantMap();

    if ( strKey == "Options/cameraBackground" )
        return ReadColor( Value );

    if ( strKey == "Options/viewportColours" )
        return ReadColors( Value );

    if ( strKey == "Options/colourPresets" )
    {
        QVariantMap Presets;

        for ( auto It = Data.begin(); It != Data.end(); ++It )
            Presets.insert( It.key(), ReadColors( It.value() ) );

        return Presets;
    }

    if ( strKey.startsWith( "KeyboardShortcuts/" ) )
        return ReadShortcuts( Value );

    if ( strKey == "Layout/splitters" )
    {
        const auto dblHorizontal = Data.value( "horizontal" ).toDouble();
        const auto dblVertical = Data.value( "vertical" ).toDouble();

        if ( dblHorizontal <= 0 || dblHorizontal >= 1 || dblVertical <= 0 || dblVertical >= 1 )
            return {};

        QByteArray Bytes;
        QDataStream Stream( &Bytes, QIODevice::WriteOnly );
        Stream << quint32( qRound( dblHorizontal * 10000 ) ) << quint32( qRound( dblVertical * 10000 ) );

        return Bytes;
    }

    if ( strKey == "Layout/windows" )
        return ReadWindowLayout( Data );

    if ( strKey.startsWith( "Layout/paneModes/" ) || strKey == "Layout/independentMode" )
        return QVariantList{ int( PROJECTIONS.indexOf( Data.value( "projection" ).toString() ) ),
                             int( MODES.indexOf( Data.value( "displayMode" ).toString() ) ) };

    if ( strKey.startsWith( "Primitives/" ) && strKey.count( '/' ) == 1 )
        return ReadPrimitiveFields( Data );

    if ( strKey == "Primitives/sphere/detail" )
        return int( DETAIL.indexOf( Value.toString() ) );

    if ( strKey == "Terrain/mode" )
        return int( TERRAIN.indexOf( Value.toString() ) );

    if ( strKey.startsWith( "Files/cameraViews/" ) && SettingPath( strKey ).last() == "camera" )
    {
        auto Record = Data.toVariantMap();
        Record.insert( "mode", int( MODES.indexOf( Data.value( "mode" ).toString() ) ) );

        return Record;
    }

    if ( strKey.startsWith( "Files/cameraViews/" ) && strKey.endsWith( "/construction" ) )
    {
        auto Record = Data;
        ConvertChoice( Record, "space", { "inPlane", "projected", "spatial" }, false );

        return Record.toVariantMap();
    }

    return Value.toVariant();
}

QVariantMap WindowGeometry( const QWidget &Window )
{
    const auto Normal = Window.normalGeometry();
    auto Values = Bounds( Normal.isValid() ? Normal : Window.geometry() );
    Values.insert( "maximized", Window.isMaximized() );

    if ( const auto *pScreen = Window.screen() )
    {
        Values.insert( "screen", pScreen->name() );
        Values.insert( "available", Bounds( pScreen->availableGeometry() ) );
    }

    return Values;
}

bool RestoreWindowGeometry( QWidget &Window, const QVariant &Value )
{
    const auto Data = Value.toMap();
    auto Rect = ReadBounds( Data );

    if ( !Rect.isValid() )
        return false;

    const auto strName = Data.value( "screen" ).toString();
    const auto OldScreen = ReadBounds( Data.value( "available" ).toMap() );
    auto *pScreen = QGuiApplication::screenAt( Rect.center() );

    for ( auto *pCandidate : QGuiApplication::screens() )
    {
        if ( pCandidate->name() == strName )
        {
            pScreen = pCandidate;
            break;
        }
    }

    if ( !pScreen )
        pScreen = Window.screen();

    if ( pScreen )
    {
        const auto Available = pScreen->availableGeometry();

        if ( OldScreen.isValid() && OldScreen != Available )
            Rect.translate( Available.topLeft() - OldScreen.topLeft() );

        if ( !Available.intersects( Rect ) || !Available.contains( Rect.center() ) || Rect.top() < Available.top() )
        {
            Rect.setSize( Rect.size().boundedTo( Available.size() ) );
            Rect.moveCenter( Available.center() );
        }
    }

    Window.setGeometry( Rect );

    if ( Data.value( "maximized" ).toBool() )
        Window.setWindowState( Window.windowState() | Qt::WindowMaximized );

    return true;
}

}
