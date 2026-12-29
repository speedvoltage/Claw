#include "settings_json.h"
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

}
