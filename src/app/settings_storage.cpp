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

bool ReadPreviousFiles( const QDir &Directory, QJsonObject &Editor, QByteArray &Bars, CEditorSettings &Settings )
{
    QJsonObject Pending;

    if ( Directory.exists( ".settings-migration" ) &&
         ( !ReadObject( Directory.filePath( ".settings-migration" ), Pending ) || Pending.value( "schemaVersion" ).toInt() != 1 ) )
        return false;

    QJsonObject Profiles;
    QJsonObject Shortcuts;
    QJsonObject Layout;
    const auto fnRead = [&]( const QString &strName, QJsonObject &Data )
    {
        const auto Expected = Pending.value( strName ).toObject();

        if ( !Pending.isEmpty() && Expected.value( "schemaVersion" ).toInt() != 1 )
            return false;

        if ( !Directory.exists( strName ) )
        {
            Data = Expected;

            return true;
        }

        if ( !ReadObject( Directory.filePath( strName ), Data ) || Data.value( "schemaVersion" ).toInt() != 1 )
        {
            if ( strName != "Layout.json" )
                return false;

            Settings.Warn( QObject::tr( "Could not read the previous Layout.json. The original is in MigrationBackup." ) );
            Data = Expected;
        }

        return Pending.isEmpty() || Data == Expected;
    };

    if ( !fnRead( "Editor.json", Editor ) || !fnRead( "GameProfiles.json", Profiles ) ||
         !fnRead( "Shortcuts.json", Shortcuts ) || !fnRead( "Layout.json", Layout ) )
        return false;

    if ( Layout.contains( "qtDockAndToolbarState" ) )
    {
        Bars = ExtractWindowState( Layout );

        if ( Bars.isEmpty() )
            qWarning( "Could not migrate the old dock state. Using the default docks and toolbars." );
    }

    Editor = ConsolidateSettings( Editor, Profiles, Shortcuts, Layout );

    return ValidConfiguration( Editor );
}

}

bool ReadConfiguration( const QString &strPath, QJsonObject &Data )
{
    return ReadObject( strPath, Data ) && ValidConfiguration( Data );
}

bool SaveConfiguration( const QString &strPath, const QJsonObject &Previous, const QJsonObject &Updated )
{
    const auto strBackup = strPath + ".bak";
    QJsonObject Backup;
    const bool bExists = QFileInfo::exists( strBackup );

    if ( !ValidConfiguration( Updated ) || ( bExists && !ReadConfiguration( strBackup, Backup ) ) )
        return false;

    if ( Previous != Backup && !WriteObject( strBackup, Previous, bExists ? &Backup : nullptr ) )
        return false;

    return WriteObject( strPath, Updated, &Previous );
}

void SaveWindowState( const QString &strDirectory, const QByteArray &Original, const QByteArray &Bars )
{
    if ( !WriteWindowState( QDir( strDirectory ), Original, Bars ) )
        qWarning( "Could not update WindowState.bin. Your preferences are saved separately." );
}

QString CEditorSettings::Load( const QDir &Directory, const Import &fnImport )
{
    const auto strPath = Directory.filePath( "Editor.json" );
    const auto strBackup = strPath + ".bak";
    const auto strError = QObject::tr( "Could not verify the settings upgrade in %1. Check the original files and MigrationBackup." ).arg( Directory.path() );
    QJsonObject Previous;
    QJsonObject Backup;
    const bool bExisting = Directory.exists( "Editor.json" );
    const bool bBackup = ReadConfiguration( strBackup, Backup );
    const bool bReadable = bExisting && ReadObject( strPath, Previous );
    const bool bCurrent = bReadable && ValidConfiguration( Previous );

    if ( bExisting && !bCurrent && ( !bReadable || Previous.value( "schemaVersion" ).toInt() != 1 ) )
    {
        m_bBlocked = true;

        if ( bBackup )
            m_Data = Backup;

        Warn( QObject::tr( "Cannot read %1 or its schema version. Changes will not be saved. Check the original and its backup." ).arg( strPath ) );

        return {};
    }

    QStringList Retire;

    for ( const auto *pszFile : { "GameProfiles.json", "Shortcuts.json", "Layout.json", ".settings-migration", ".settings-migrated",
                                  "GameProfiles.json.bak", "Shortcuts.json.bak", "Layout.json.bak", "Editor.ini", "Editor.ini.bak",
                                  "Layout.bin", "Layout.local.bin", "Layout.bin.bak", "Layout.local.bin.bak" } )
    {
        if ( !Directory.exists( pszFile ) )
            continue;

        const auto strSource = Directory.filePath( pszFile );

        if ( !SafeFile( strSource ) || !QFileInfo( strSource ).isReadable() )
        {
            Warn( QObject::tr( "Could not archive %1. The original was left in place." ).arg( strSource ) );
            continue;
        }

        Retire.append( pszFile );
    }

#ifdef Q_OS_LINUX
    if ( Directory.exists( "Editor.conf" ) )
        Retire.append( "Editor.conf" );
#endif

    QStringList Sources = Retire;

    if ( bExisting && !bCurrent )
        Sources.append( "Editor.json" );

    if ( !bBackup && Directory.exists( "Editor.json.bak" ) )
        Sources.append( "Editor.json.bak" );

    if ( bCurrent )
        m_Data = Previous;
    else if ( !bExisting && bBackup )
        m_Data = Backup;
    else if ( bExisting || Directory.exists( ".settings-migration" ) || Directory.exists( ".settings-migrated" ) ||
              Directory.exists( "GameProfiles.json" ) || Directory.exists( "Shortcuts.json" ) || Directory.exists( "Layout.json" ) )
    {
        if ( !ReadPreviousFiles( Directory, m_Data, m_Bars, *this ) )
            return strError;
    }
    else
    {
        if ( Directory.exists( "Editor.json.bak" ) )
            return strError;

        m_Data.insert( "schemaVersion", SCHEMA_VERSION );

        if ( fnImport && ( !Directory.exists( "MigrationBackup" ) || !Retire.isEmpty() ) )
        {
            const auto strProblem = fnImport( *this );

            if ( !strProblem.isEmpty() )
                return strProblem;
        }

        if ( !m_Bars.isEmpty() && !ValidBars( m_Bars ) )
        {
            qWarning( "Cannot restore the previous toolbar arrangement." );
            m_Bars.clear();
        }
    }

    if ( !bCurrent && ( bExisting || !bBackup ) )
    {
        if ( !m_Data.contains( "shortcuts" ) )
            m_Data.insert( "shortcuts", QJsonObject{ { "bindings", QJsonObject{} } } );

        if ( !m_Data.contains( "recentFiles" ) )
            m_Data.insert( "recentFiles", QJsonArray{} );

        for ( const auto &strMap : Value( "Files/recentMaps" ).toStringList() )
            for ( const auto *pszGroup : { "cameraViews", "gameProfiles", "textureMounts", "collapsedAutoVisGroups" } )
                MapKey( pszGroup, strMap );
    }

    const auto strArchive = Sources.isEmpty() ? QString{} : Archive( Directory, Sources );

    if ( !Sources.isEmpty() && strArchive.isEmpty() )
    {
        if ( !bCurrent )
            return strError;

        Warn( QObject::tr( "Previous settings could not be archived. Editor.json remains active." ) );
        m_Bars = ReadWindowState( Directory );

        return {};
    }

    // Peter: The old files stay in place until the one atomic replacement
    // has been read back. If interrupted after that point, the new schema
    // wins and I can safely finish moving the leftover files on restart.
    if ( !m_Bars.isEmpty() && !Directory.exists( "WindowState.bin" ) )
        SaveWindowState( Directory.path(), {}, m_Bars );

    m_Bars = ReadWindowState( Directory );

    if ( !bCurrent && ( !ValidConfiguration( m_Data ) || !WriteObject( strPath, m_Data, bExisting ? &Previous : nullptr ) ) )
        return strError;

    const QDir ArchiveDirectory( strArchive );

    if ( !bBackup )
    {
        if ( Directory.exists( "Editor.json.bak" ) &&
             ( !SameFileContents( strBackup, ArchiveDirectory.filePath( "Editor.json.bak" ) ) || !QFile::remove( strBackup ) ) )
            return strError;

        if ( !WriteObject( strBackup, m_Data ) )
            return strError;
    }

    for ( const auto &strName : Retire )
    {
        const auto strSource = Directory.filePath( strName );

        if ( !SameFileContents( strSource, ArchiveDirectory.filePath( strName ) ) || !QFile::remove( strSource ) )
            Warn( QObject::tr( "Could not retire %1. Editor.json is now authoritative." ).arg( strSource ) );
    }

    return {};
}

}
