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

bool SameFileContents( const QString &strA, const QString &strB )
{
    QFile A( strA );
    QFile B( strB );

    if ( !SafeFile( strA ) || !SafeFile( strB ) || !A.open( QIODevice::ReadOnly ) || !B.open( QIODevice::ReadOnly ) || A.size() != B.size() )
        return false;

    while ( !A.atEnd() )
    {
        const auto Bytes = A.read( 65536 );

        if ( Bytes.isEmpty() || B.read( Bytes.size() ) != Bytes )
            return false;
    }

    return B.atEnd() && A.error() == QFile::NoError && B.error() == QFile::NoError;
}

QString Archive( const QDir &Directory, const QStringList &Files )
{
    const auto strRoot = Directory.filePath( "MigrationBackup" );
    const QFileInfo Root( strRoot );

    if ( Root.isSymLink() || Root.isJunction() || !Directory.mkpath( "MigrationBackup" ) )
        return {};

    QTemporaryDir Folder( QDir( strRoot ).filePath( "settings-XXXXXX" ) );

    if ( !Folder.isValid() )
        return {};

    for ( const auto &strName : Files )
    {
        const auto strPath = Directory.filePath( strName );
        const auto strCopy = Folder.filePath( strName );

        if ( !SafeFile( strPath ) || !QFile::copy( strPath, strCopy ) || !SameFileContents( strPath, strCopy ) )
            return {};
    }

    Folder.setAutoRemove( false );

    return Folder.path();
}

bool ValidBars( const QByteArray &Bars )
{
    if ( Bars.isEmpty() || Bars.size() > MAX_STATE_BYTES )
        return false;

    // Peter: I let Qt validate the old bytes on an empty window before using
    // them on the editor. The old JSON wrapper version is independent of Qt's.
    // https://doc.qt.io/qt-6/qmainwindow.html#restoreState
    QMainWindow Probe;

    return Probe.restoreState( Bars, 2 ) || Probe.restoreState( Bars, 1 );
}

QByteArray ReadWindowState( const QDir &Directory )
{
    const auto strPath = Directory.filePath( "WindowState.bin" );
    QByteArray Bytes;

    if ( !QFileInfo::exists( strPath ) )
        return {};

    const auto nDigest = QCryptographicHash::hashLength( DIGEST );

    if ( ReadBytes( strPath, Bytes, MAX_STATE_BYTES + nDigest ) && Bytes.size() > nDigest )
    {
        const auto Check = Bytes.right( nDigest );
        Bytes.chop( nDigest );

        if ( QCryptographicHash::hash( Bytes, DIGEST ) == Check && ValidBars( Bytes ) )
            return Bytes;
    }

    qWarning( "Cannot restore WindowState.bin. Using the default docks and toolbars." );

    return {};
}

bool WriteWindowState( const QDir &Directory, const QByteArray &Original, const QByteArray &Bars )
{
    const auto strPath = Directory.filePath( "WindowState.bin" );

    if ( !SafeFile( strPath ) || ( !Bars.isEmpty() && !ValidBars( Bars ) ) )
        return false;

    if ( QFileInfo::exists( strPath ) )
    {
        const auto Current = ReadWindowState( Directory );

        if ( Current != Original )
            return false;

        if ( Current.isEmpty() && Archive( Directory, { "WindowState.bin" } ).isEmpty() )
            return false;
    }
    else if ( !Original.isEmpty() )
        return false;

    if ( Bars.isEmpty() )
        return !QFileInfo::exists( strPath ) || QFile::remove( strPath );

    QSaveFile File( strPath );
    const auto Check = QCryptographicHash::hash( Bars, DIGEST );

    return File.open( QIODevice::WriteOnly ) && File.write( Bars ) == Bars.size() &&
           File.write( Check ) == Check.size() && File.commit();
}

QByteArray ExtractWindowState( QJsonObject &Layout )
{
    const auto Wrapper = Layout.take( "qtDockAndToolbarState" ).toObject();

    if ( Wrapper.value( "version" ).toInt() != 1 )
        return {};

    const auto Text = Wrapper.value( "base64" ).toString();

    if ( Text.size() > 2 * MAX_STATE_BYTES )
        return {};

    const auto Result = QByteArray::fromBase64Encoding( Text.toLatin1(), QByteArray::AbortOnBase64DecodingErrors );

    return Result && ValidBars( Result.decoded ) ? Result.decoded : QByteArray{};
}

}

bool ReadConfiguration( const QString &strPath, QJsonObject &Data )
{
    return ReadObject( strPath, Data ) && ValidConfiguration( Data );
}

void SaveWindowState( const QString &strDirectory, const QByteArray &Original, const QByteArray &Bars )
{
    if ( !WriteWindowState( QDir( strDirectory ), Original, Bars ) )
        qWarning( "Could not update WindowState.bin. Your preferences are saved separately." );
}

}
