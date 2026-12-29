#include "settings_storage.h"
#include "editor_settings.h"
#include "settings_json.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMainWindow>
#include <QSaveFile>
#include <QTemporaryDir>

namespace claw
{

bool SafeFile( const QString &strPath )
{
    const QFileInfo Info( strPath );

    return !Info.isSymLink() && !Info.isJunction() && ( !Info.exists() || Info.isFile() );
}

namespace
{

constexpr qint64 MAX_JSON_BYTES = 128 * 1024 * 1024;
constexpr qint64 MAX_STATE_BYTES = 4 * 1024 * 1024;
constexpr int SCHEMA_VERSION = 2;
constexpr auto DIGEST = QCryptographicHash::Sha256;

bool ReadBytes( const QString &strPath, QByteArray &Bytes, qint64 nLimit )
{
    QFile File( strPath );

    if ( !SafeFile( strPath ) || !File.open( QIODevice::ReadOnly ) || File.size() > nLimit )
        return false;

    Bytes = File.read( nLimit + 1 );

    return Bytes.size() == File.size() && Bytes.size() <= nLimit && File.error() == QFileDevice::NoError;
}

bool ReadObject( const QString &strPath, QJsonObject &Data )
{
    QByteArray Bytes;

    if ( !ReadBytes( strPath, Bytes, MAX_JSON_BYTES ) )
        return false;

    const auto Document = QJsonDocument::fromJson( Bytes );

    if ( !Document.isObject() )
        return false;

    Data = Document.object();

    return true;
}

bool WriteObject( const QString &strPath, const QJsonObject &Data, const QJsonObject *pPrevious = nullptr )
{
    if ( !SafeFile( strPath ) )
        return false;

    const auto Bytes = QJsonDocument( Data ).toJson( QJsonDocument::Indented );

    if ( Bytes.size() > MAX_JSON_BYTES || QJsonDocument::fromJson( Bytes ).object() != Data )
        return false;

    QSaveFile File( strPath );

    if ( !File.open( QIODevice::WriteOnly ) || File.write( Bytes ) != Bytes.size() )
        return false;

    // Peter: A text editor can save without taking our application lock.
    // I recheck the destination after preparing the replacement.
    QJsonObject Current;

    if ( pPrevious ? !ReadObject( strPath, Current ) || Current != *pPrevious : QFileInfo::exists( strPath ) )
        return false;

    return File.commit() && ReadObject( strPath, Current ) && Current == Data;
}

bool ValidConfiguration( const QJsonObject &Data )
{
    if ( Data.value( "schemaVersion" ).toInt() != SCHEMA_VERSION )
        return false;

    for ( const auto *pszSection : { "appearance", "editing", "camera", "grid", "autosave", "gameProfiles", "layout", "shortcuts" } )
        if ( Data.contains( pszSection ) && !Data.value( pszSection ).isObject() )
            return false;

    const auto Profiles = Data.value( "gameProfiles" ).toObject();
    const auto Shortcuts = Data.value( "shortcuts" ).toObject();

    return ( !Data.contains( "recentFiles" ) || Data.value( "recentFiles" ).isArray() ) &&
           ( !Profiles.contains( "configuration" ) || Profiles.value( "configuration" ).isObject() ) &&
           ( !Shortcuts.contains( "bindings" ) || Shortcuts.value( "bindings" ).isObject() ) &&
           !Data.value( "layout" ).toObject().contains( "qtDockAndToolbarState" );
}

}

bool ReadConfiguration( const QString &strPath, QJsonObject &Data )
{
    return ReadObject( strPath, Data ) && ValidConfiguration( Data );
}

}
