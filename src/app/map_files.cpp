#include "main_window.h"
#include "source_archive.h"
#include "brush_repair.h"
#include "platform/diagnostics.h"

#include "map_views.h"
#include "map_window.h"
#include "compile_staging.h"
#include "io/dxf.h"
#include "io/map_document.h"
#include "io/recovery_payload.h"

#include <QProgressDialog>
#include <QTimer>
#include <future>
#include <atomic>

#include <QCryptographicHash>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QMimeData>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QKeySequence>
#include <QMdiArea>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QSaveFile>
#include <QRegularExpression>
#include <QTemporaryFile>
#include <QStatusBar>
#include <QStringList>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <limits>
#include <numeric>

namespace claw
{

namespace
{

constexpr auto RECOVERY_FILTER = "Claw recovery document (*.clawmap)";
constexpr auto RMF_FILTER = "Editable maps (*.rmf)";
constexpr auto MAP_FILTER = "Valve 220 maps (*.map)";
constexpr auto RECENT_KEY = "Files/recentMaps";
constexpr auto LAST_OPEN_DIRECTORY_KEY = "Files/lastOpenDirectory";
constexpr qsizetype RECENT_LIMIT = 8;

MapWriteResult WriteCompileMap( const OpenMap_t &Map, bool bVisibleOnly )
{
    auto Snapshot = CompileMapSnapshot( Map, bVisibleOnly );

    if ( const auto *pError = std::get_if<MapFileError_t>( &Snapshot ) )
        return *pError;

    return WriteMap( std::get<MapFile_t>( Snapshot ), MapTextPurpose::Compiler );
}

enum class MapFormat
{
    RMF,
    Map,
    JMF,
    Recovery,
    SMF
};

std::optional<MapFormat> GetMapFormat( const QString &strPath )
{
    const auto strSuffix = QFileInfo( strPath ).suffix().toLower();

    if ( strSuffix == "clawmap" )
        return MapFormat::Recovery;

    if ( strSuffix == "rmf" )
        return MapFormat::RMF;

    if ( strSuffix == "map" )
        return MapFormat::Map;

    if ( strSuffix == "jmf" )
        return MapFormat::JMF;

    if ( strSuffix == "smf" )
        return MapFormat::SMF;

    return {};
}

constexpr std::string_view RECOVERY_MAGIC = "CLAW-MAP-1\n";
constexpr std::size_t DIGEST_SIZE = 32;

QByteArray RecoveryDigest( std::string_view strBytes )
{
    return QCryptographicHash::hash( QByteArrayView( strBytes.data(), qsizetype( strBytes.size() ) ), QCryptographicHash::Sha256 );
}

MapReadResult ReadRecoveryDocument( std::string_view strBytes )
{
    if ( !strBytes.starts_with( RECOVERY_MAGIC ) || strBytes.size() < RECOVERY_MAGIC.size() + DIGEST_SIZE )
        return MapFileError_t{ "Invalid or incomplete Claw recovery header." };

    strBytes.remove_prefix( RECOVERY_MAGIC.size() );
    const auto strPayload = strBytes.substr( DIGEST_SIZE );

    if ( RecoveryDigest( strPayload ) != QByteArrayView( strBytes.data(), DIGEST_SIZE ) )
        return MapFileError_t{ "Recovery checksum mismatch. The original bytes are preserved." };

    auto Result = ReadRecoveryPayload( strPayload );

    if ( const auto *pMap = std::get_if<MapFile_t>( &Result ); pMap && pMap->pSource && !ReadArchivedSource( *pMap->pSource ) )
        return MapFileError_t{ "Invalid packed source archive." };

    return Result;
}

MapWriteResult RecoveryDocument( const MapFile_t &Snapshot )
{
    auto Result = WriteRecoveryPayload( Snapshot );

    if ( auto *pBytes = std::get_if<std::string>( &Result ) )
    {
        const auto Digest = RecoveryDigest( *pBytes );
        pBytes->insert( 0, Digest.constData(), Digest.size() );
        pBytes->insert( 0, RECOVERY_MAGIC );
        auto Copy = ReadRecoveryDocument( *pBytes );

        if ( auto *pError = std::get_if<MapFileError_t>( &Copy ) )
            return *pError;

        if ( std::get<MapFile_t>( Copy ) != Snapshot )
            return MapFileError_t{ "The recovery round trip changed document data. No file was replaced." };

        CDocument Check;

        if ( !ImportMap( std::get<MapFile_t>( std::move( Copy ) ), Check ) )
            return MapFileError_t{ "The recovery document could not be reconstructed." };
    }

    return Result;
}

bool ImportedFormat( std::optional<MapFormat> Format )
{
    return Format == MapFormat::JMF || Format == MapFormat::SMF;
}

bool SameFile( const QString &strFirst, const QString &strSecond )
{
    if ( strFirst.isEmpty() || strSecond.isEmpty() )
        return false;

    std::error_code Error;

    return strFirst == strSecond || std::filesystem::equivalent( QFileInfo( strFirst ).filesystemFilePath(), QFileInfo( strSecond ).filesystemFilePath(), Error );
}

QStringList DroppedMaps( const QMimeData &Data )
{
    QStringList Paths;

    for ( const auto &Url : Data.urls() )
        if ( Url.isLocalFile() && GetMapFormat( Url.toLocalFile() ) )
            Paths << Url.toLocalFile();

    return Paths;
}

QString AbsoluteMapPath( const QString &strPath )
{
    const QFileInfo Info( strPath );
    const auto strCanonical = Info.canonicalFilePath();

    return strCanonical.isEmpty() ? Info.absoluteFilePath() : strCanonical;
}

QString CameraSettingsKey( QString strPath )
{
#ifdef Q_OS_WIN
    strPath = strPath.toCaseFolded();
#endif
    const auto Digest = QCryptographicHash::hash( strPath.toUtf8(), QCryptographicHash::Sha256 ).toHex();

    return QStringLiteral( "Files/cameraViews/" ) + QString::fromLatin1( Digest );
}

QVariantMap ConstructionValues( const BrushEditing &Editing )
{
    const auto &S = Editing.ConstructionSettings();
    QVariantMap Data{
        { "autoGrid", S.bAutoGrid }, { "locked", S.bLocked }, { "surface", S.bSurfaceGrid }, { "limit", S.bLimitFace }, { "ortho", S.bUseIn2D }, { "spacing", S.dblSurfaceStep }, { "midpoints", S.bMidpoints }, { "faces", S.bFaces }, { "space", int( S.Space ) } };

    if ( const auto &Frame = Editing.Workplane() )
    {
        const auto &Basis = Frame->Basis;
        QVariantList Fields;

        for ( auto V : { Basis.vecOffset, Basis.vecZAxis, Basis.vecXAxis } )
            Fields << V.dblX << V.dblY << V.dblZ;

        Data.insert( "basis", Fields );
    }

    return Data;
}

void ReadConstruction( BrushEditing &Editing, const QVariantMap &Data )
{
    if ( Data.isEmpty() )
        return;

    const auto Fields = Data.value( "basis" ).toList();

    if ( Fields.size() == 9 )
    {
        std::array<double, 9> V;

        for ( int i = 0; i < 9; ++i )
        {
            bool bOK;
            V[i] = Fields[i].toDouble( &bOK );

            if ( !bOK || !std::isfinite( V[i] ) )
                return;
        }

        const auto Frame = SurfaceWorkplane_t::Define( { V[0], V[1], V[2] }, { V[3], V[4], V[5] }, { V[6], V[7], V[8] } );

        if ( !Frame || !Editing.SetWorkplane( *Frame ) )
            return;
    }

    ConstructionSettings_t S;
    S.bAutoGrid = Data.value( "autoGrid", true ).toBool();
    S.bLocked = Data.value( "locked" ).toBool();
    S.bSurfaceGrid = Data.value( "surface" ).toBool();
    S.bLimitFace = Data.value( "limit" ).toBool();
    S.bUseIn2D = Data.value( "ortho", true ).toBool();
    S.dblSurfaceStep = Data.value( "spacing", 16 ).toDouble();
    S.bMidpoints = Data.value( "midpoints" ).toBool();
    S.bFaces = Data.value( "faces" ).toBool();
    S.Space = SnapSpace( std::clamp( Data.value( "space", 1 ).toInt(), 0, 2 ) );
    Editing.ConfigureConstruction( S );
}

QVariantList CameraValues( const CameraPose_t &Pose )
{
    return { Pose.vecPosition.x(), Pose.vecPosition.y(), Pose.vecPosition.z(), Pose.dblYaw, Pose.dblPitch };
}

std::optional<CameraPose_t> ReadCameraPose( const QVariant &Value )
{
    const auto Fields = Value.toList();
    std::array<double, 5> Numbers{};

    if ( Fields.size() != qsizetype( Numbers.size() ) )
        return {};

    for ( std::size_t iLoopIndex = 0; iLoopIndex < Numbers.size(); ++iLoopIndex )
    {
        bool bOk{};
        Numbers[iLoopIndex] = Fields[qsizetype( iLoopIndex )].toDouble( &bOk );

        if ( !bOk || !std::isfinite( Numbers[iLoopIndex] ) || std::abs( Numbers[iLoopIndex] ) > std::numeric_limits<float>::max() )
            return {};
    }

    if ( std::abs( Numbers[4] ) > 90.0 )
        return {};

    return CameraPose_t{ { float( Numbers[0] ), float( Numbers[1] ), float( Numbers[2] ) }, Numbers[3], Numbers[4] };
}

QString SuggestedPath( const OpenMap_t &Map, const QString &strSuffix )
{
    if ( Map.strFilePath.isEmpty() )
        return Map.strTitle + strSuffix;

    const QFileInfo Info( Map.strFilePath );

    return Info.dir().filePath( Info.completeBaseName() + strSuffix );
}

QString PreferredMapDirectory( const GameProfile_t *pProfile )
{
    if ( !pProfile || pProfile->strRMFDirectory.isEmpty() )
        return {};

    return QDir( pProfile->ResourceRoots().value( 0 ) ).absoluteFilePath( pProfile->strRMFDirectory );
}

std::optional<QVector3D> MapCenter( Bounds_t Extents )
{
    const Vec3 vecCenter{ std::midpoint( Extents.vecMins.dblX, Extents.vecMaxs.dblX ),
                          std::midpoint( Extents.vecMins.dblY, Extents.vecMaxs.dblY ),
                          std::midpoint( Extents.vecMins.dblZ, Extents.vecMaxs.dblZ ) };

    if ( IsFinite( vecCenter ) && std::max( { std::abs( vecCenter.dblX ), std::abs( vecCenter.dblY ), std::abs( vecCenter.dblZ ) } ) <= std::numeric_limits<float>::max() )
        return QVector3D( float( vecCenter.dblX ), float( vecCenter.dblY ), float( vecCenter.dblZ ) );

    return {};
}

bool FileError( CMainWindow &Parent, const QString &strTitle, const QString &strPath, const QString &strDetail, bool bOfferDraft = false )
{
    Parent.LogMessage( strTitle + " - " + strPath + " - " + strDetail, QtCriticalMsg );
    QMessageBox Dialog( QMessageBox::Warning, strTitle, {}, QMessageBox::Ok, &Parent );
    Dialog.setTextFormat( Qt::PlainText );
    Dialog.setText( QDir::toNativeSeparators( strPath ) );
    Dialog.setInformativeText( strDetail );
    QPushButton *pDraft = nullptr;

    if ( bOfferDraft )
    {
        Dialog.setInformativeText( strDetail + QObject::tr( "\n\nYou can keep a local recovery draft. Discarding changes when you close will remove the draft." ) );
        pDraft = Dialog.addButton( QObject::tr( "Autosave Now" ), QMessageBox::ActionRole );
        Dialog.setDefaultButton( QMessageBox::Ok );
    }

    Dialog.exec();

    return pDraft && Dialog.clickedButton() == pDraft;
}

bool ConfirmMapReplacement( CMainWindow &Parent, const OpenMap_t &Map, const QString &strPath )
{
    if ( Map.SavedFileHash.isEmpty() || !SameFile( Map.strFilePath, strPath ) )
        return true;

    const QFileInfo Target( strPath );
    const bool bExists = Target.exists();

    if ( bExists )
    {
        QFile File( strPath );
        QCryptographicHash Hash( QCryptographicHash::Sha256 );

        if ( !Target.isFile() || !File.open( QIODevice::ReadOnly ) || File.size() > qint64( MAX_MAP_FILE_BYTES ) ||
             !Hash.addData( &File ) || File.error() != QFileDevice::NoError )
        {
            FileError( Parent, QObject::tr( "Cannot write map file" ), strPath,
                       QObject::tr( "Claw cannot check the current file for changes. Use Save As to save a separate copy." ) );

            return false;
        }

        if ( Hash.result() == Map.SavedFileHash )
            return true;
    }
    else if ( !Target.dir().exists() )
    {
        return true;
    }

    const auto strQuestion = bExists ? QObject::tr( "%1 changed outside Claw. Replace the version on disk?" )
                                     : QObject::tr( "%1 was moved or deleted outside Claw. Recreate it here?" );

    return QMessageBox::warning( &Parent, QObject::tr( "Map changed on disk" ), strQuestion.arg( Target.fileName() ),
                                 QMessageBox::Save | QMessageBox::Cancel, QMessageBox::Cancel ) == QMessageBox::Save;
}

bool WriteFile( CMainWindow &Parent, const QString &strPath, const MapWriteResult &ResultValue )
{
    if ( const auto *pError = std::get_if<MapFileError_t>( &ResultValue ) )
    {
        FileError( Parent, "Cannot write map file", strPath, QString::fromStdString( pError->strMessage ) );

        return false;
    }

    const auto &strData = std::get<std::string>( ResultValue );
    const auto nSize = static_cast<qint64>( strData.size() );
    QSaveFile File( strPath );

    if ( !File.open( QIODevice::WriteOnly ) || File.write( strData.data(), nSize ) != nSize || !File.commit() )
    {
        FileError( Parent, "Cannot write map file", strPath, File.errorString() );

        return false;
    }

    return true;
}

std::optional<bool> LimitedExport( QWidget &Parent, const QString &strTitle, const QString &strAllLabel )
{
    QMessageBox Dialog( QMessageBox::Question, strTitle, "Choose which geometry to export.", QMessageBox::Cancel, &Parent );
    auto pAll = Dialog.addButton( strAllLabel, QMessageBox::AcceptRole );
    auto pLimited = Dialog.addButton( "Visible Only", QMessageBox::AcceptRole );
    Dialog.setDefaultButton( pAll );
    Dialog.exec();

    if ( Dialog.clickedButton() == pAll )
        return false;

    if ( Dialog.clickedButton() == pLimited )
        return true;

    return {};
}

}

QString CMainWindow::WithExtension( QWidget &Parent, QString strPath, const char *pszExtension )
{
    if ( strPath.isEmpty() || !QFileInfo( strPath ).suffix().isEmpty() )
        return strPath;

    strPath += pszExtension;

    if ( QFileInfo::exists( strPath ) )
    {
        QMessageBox Dialog( QMessageBox::Question, "Replace File", {}, QMessageBox::Yes | QMessageBox::No, &Parent );
        Dialog.setTextFormat( Qt::PlainText );
        Dialog.setText( QString( "Replace %1?" ).arg( QDir::toNativeSeparators( strPath ) ) );
        Dialog.setDefaultButton( QMessageBox::No );
        ApplyDialogStyle( Dialog );

        if ( Dialog.exec() != QMessageBox::Yes )
            return {};
    }

    return strPath;
}

JMFEntityKeys_t OpenMap_t::JMFKeys( std::string_view strClass ) const
{
    JMFEntityKeys_t Keys;

    if ( const auto *pClass = EntityClasses.Definition( pClassCatalog, strClass ) )
    {
        // Peter: The first slot stays spawnflags even when the class declares
        // another mask. The remaining slots identify the typed properties.
        constexpr std::string_view TYPES[]{ "", "origin", "angle", "scale", "target_source", "target_destination", "sky", "studio", "sprite", "texture", "particle", "instance", "script" };
        static_assert( std::size( TYPES ) == Keys.Names.size() );

        for ( std::size_t i = 1; i < Keys.Names.size(); ++i )
            Keys.Names[i] = pClass->KeyFor( TYPES[i], Keys.Names[i] );

        Keys.bAlpha = pClass->HasFlag( FGDClassFlag::Alpha );
    }

    return Keys;
}

void CMainWindow::InitializeFileCommands( QMenu *pMenu )
{
    setAcceptDrops( true );
    auto pOpen = pMenu->addAction( "&Open..." );
    pOpen->setShortcuts( QKeySequence::Open );
    connect( pOpen, &QAction::triggered, this, [this]
             {
                 const auto *pActive = CurrentMapWindow();
                 const auto *pProfile = m_GameProfiles.Find( pActive ? pActive->Map()->strProfileID : m_GameProfiles.strDefaultID );
                 auto strDirectory = m_Settings.value( LAST_OPEN_DIRECTORY_KEY ).toString();

                 if ( !QFileInfo( strDirectory ).isDir() )
                     strDirectory = PreferredMapDirectory( pProfile );

                 if ( !QFileInfo( strDirectory ).isDir() )
                     strDirectory = QDir::homePath();

                 OpenMapFile( QFileDialog::getOpenFileName( this, "Open Map", strDirectory, "Maps (*.rmf *.map *.jmf *.smf *.clawmap *.RMF *.MAP *.JMF *.SMF *.CLAWMAP)" ) );
             } );

    MapAction( pMenu, "&Save", QKeySequence::Save, [this]( CMapWindow &Window )
               {
                   SaveMapFile( Window.Map(), SaveMode::Save );
               } );

    MapAction( pMenu, "Save &As...", QKeySequence::SaveAs, [this]( CMapWindow &Window )
               {
                   SaveMapFile( Window.Map(), SaveMode::SaveAs );
               } );

    MapAction( pMenu, tr( "Save Recovery Copy..." ), {}, [this]( CMapWindow &Window )
               {
                   SaveMapFile( Window.Map(), SaveMode::Recovery );
               } );

    MapAction( pMenu, tr( "Show Original Source..." ), {}, [this]( CMapWindow &Window )
               {
                   const auto Source = Window.Map()->Document.Metadata().pSource;

                   if ( Source )
                       ShowOriginalRecord( *this, *Source, nullptr );
                   else
                       statusBar()->showMessage( tr( "This document has no archived source." ), 5000 );
               } );

    MapAction( pMenu, tr( "Save Incremental" ), {}, [this]( CMapWindow &Window )
               {
                   SaveMapFile( Window.Map(), SaveMode::Incremental );
               } );

    m_pRecentMaps = pMenu->addMenu( "Open Recent" );
    connect( m_pRecentMaps, &QMenu::aboutToShow, this, &CMainWindow::UpdateRecentMaps );
    UpdateRecentMaps();
    pMenu->addSeparator();
    MapAction( pMenu, "Export MAP...", {}, [this]( CMapWindow &Window )
               {
                   ExportMapFile( Window.Map(), false );
               } );

    m_pRepeatMapExport = MapAction( pMenu, "Repeat MAP Export", QKeySequence( "Alt+B" ),
                                    [this]( CMapWindow &Window )
                                    {
                                        ExportMapFile( Window.Map(), true );
                                    } );
    m_pRepeatMapExport->setShortcuts( { QKeySequence( "F4" ), QKeySequence( "Alt+B" ) } );
    MapAction( pMenu, "Export JMF...", {}, [this]( CMapWindow &Window )
               {
                   ExportJMFFile( Window.Map() );
               } );

    MapAction( pMenu, "Export OBJ...", {}, [this]( CMapWindow &Window )
               {
                   ExportObjFile( Window.Map(), SuggestedPath( *Window.Map(), ".obj" ) );
               } );

    MapAction( pMenu, "Export DXF...", QKeySequence( "Ctrl+Shift+D" ), [this]( CMapWindow &Window )
               {
                   ExportDxfFile( Window.Map() );
               } );

    pMenu->addSeparator();
}

void CMainWindow::dragEnterEvent( QDragEnterEvent *pEvent )
{
    if ( pEvent->possibleActions().testFlag( Qt::CopyAction ) && !DroppedMaps( *pEvent->mimeData() ).isEmpty() )
    {
        pEvent->setDropAction( Qt::CopyAction );
        pEvent->accept();
    }
}

void CMainWindow::dropEvent( QDropEvent *pEvent )
{
    const auto Paths = DroppedMaps( *pEvent->mimeData() );

    if ( Paths.isEmpty() || !pEvent->possibleActions().testFlag( Qt::CopyAction ) )
        return;

    pEvent->setDropAction( Qt::CopyAction );
    pEvent->accept();

    for ( const auto &strPath : Paths )
        OpenMapFile( strPath );
}

void CMainWindow::OpenMapFile( const QString &strPath )
{
    DiagnosticEvent( "Open map" );

    if ( strPath.isEmpty() )
        return;

    const auto strFilePath = AbsoluteMapPath( strPath );
    LogMessage( tr( "Loading %1" ).arg( strFilePath ) );

    for ( auto pWindow : Windows() )
    {
        if ( SameFile( pWindow->Map()->strFilePath, strFilePath ) )
        {
            if ( pWindow->isMinimized() )
                pWindow->showNormal();

            m_pArea->setActiveSubWindow( pWindow );
            RememberOpenedMap( strFilePath );

            return;
        }
    }

    const auto Format = GetMapFormat( strFilePath );

    if ( !Format )
    {
        FileError( *this, "Cannot open map", strFilePath, "Choose an RMF, MAP, JMF, SMF or Claw recovery file." );

        return;
    }

    if ( !QFileInfo( strFilePath ).isFile() )
    {
        FileError( *this, "Cannot open map", strFilePath, "The path must refer to an existing file." );

        return;
    }

    QFile File( strFilePath );

    if ( !File.open( QIODevice::ReadOnly ) )
    {
        FileError( *this, "Cannot open map", strFilePath, File.errorString() );

        return;
    }

    const auto nLimit = *Format == MapFormat::Recovery ? MAX_RECOVERY_BYTES + RECOVERY_MAGIC.size() + DIGEST_SIZE : *Format == MapFormat::SMF ? MAX_SMF_FILE_BYTES
                                                                                                                                              : MAX_MAP_FILE_BYTES;
    const bool bOversized = File.size() > qint64( nLimit );
    MapReadResult Parsed;
    QByteArray BytesValue;

    if ( bOversized )
    {
        bool bCancelled{};
        Parsed = ArchiveLargeSource( File, *this, bCancelled );

        if ( bCancelled )
            return;

        if ( const auto *pProblem = std::get_if<MapFileError_t>( &Parsed ) )
        {
            FileError( *this, tr( "Cannot preserve large map" ), strFilePath, QString::fromStdString( pProblem->strMessage ) );

            return;
        }
    }
    else
    {
        BytesValue = File.read( qint64( nLimit + 1 ) );

        if ( File.error() != QFileDevice::NoError || BytesValue.size() != File.size() || BytesValue.size() > qint64( nLimit ) )
        {
            FileError( *this, "Cannot open map", strFilePath, tr( "Could not read the entire file. %1" ).arg( File.errorString() ) );

            return;
        }
    }

    const std::string_view strInput( BytesValue.constData(), static_cast<std::size_t>( BytesValue.size() ) );
    std::vector<std::string> Warnings;
    auto pMap = std::make_shared<OpenMap_t>();
    pMap->strTitle = QFileInfo( strFilePath ).fileName();
    pMap->strFilePath = strFilePath;

    if ( !ImportedFormat( Format ) )
        pMap->SavedFileHash = QCryptographicHash::hash( BytesValue, QCryptographicHash::Sha256 );

    const auto strFormatName = QFileInfo( strFilePath ).suffix().toUpper().toStdString();
    const auto strOriginal = strFilePath.toStdString();
    const bool bRecovery = *Format == MapFormat::Recovery;
    std::atomic_bool Cancelled{};
    const auto fnRead = [&]() -> MapReadResult
    {
        if ( bRecovery )
            return ReadRecoveryDocument( strInput );

        return OpenMapSource( strFormatName, strInput, strOriginal, Warnings, &Cancelled );
    };

    if ( strInput.size() > 1024 * 1024 )
    {
        QProgressDialog Progress( tr( "Reading map and checking source records..." ), tr( "Cancel" ), 0, 0, this );
        Progress.setWindowModality( Qt::ApplicationModal );
        Progress.setMinimumDuration( 500 );
        Progress.setValue( 0 );
        auto Task = std::async( std::launch::async, fnRead );

        while ( Task.wait_for( std::chrono::milliseconds( 20 ) ) != std::future_status::ready )
        {
            QCoreApplication::processEvents( QEventLoop::AllEvents, 5 );

            if ( Progress.wasCanceled() )
                Cancelled = true;
        }

        Parsed = Task.get();

        if ( Cancelled )
            return;
    }
    else if ( !bOversized )
        Parsed = fnRead();

    auto *pError = std::get_if<MapFileError_t>( &Parsed );
    const bool bProtected = !pError && ( !bRecovery || bOversized ) && std::get<MapFile_t>( Parsed ).pSource != nullptr;

    if ( pError || !ImportMap( std::get<MapFile_t>( std::move( Parsed ) ), pMap->Document ) )
    {
        if ( bOversized )
        {
            FileError( *this, tr( "Cannot open large map" ), strFilePath, tr( "Could not attach the preserved source." ) );

            return;
        }

        if ( strInput.size() > MAX_SMF_FILE_BYTES )
        {
            FileError( *this, "Cannot open recovery copy", strFilePath, tr( "Damaged recovery copy exceeds the source archive limit." ) );

            return;
        }

        auto pSource = std::make_shared<MapSource_t>();
        pSource->strFormat = strFormatName;
        pSource->strPath = strOriginal;
        pSource->strBytes = strInput;
        pSource->strFailure = pError ? pError->strMessage : "Document limits prevented constructing the decoded object tree.";
        MapFile_t Preserved;
        Preserved.pSource = std::move( pSource );

        if ( !ImportMap( std::move( Preserved ), pMap->Document ) )
        {
            FileError( *this, "Cannot open recovery copy", strFilePath, tr( "Cannot attach the original source." ) );

            return;
        }

        pMap->bSalvaged = true;
    }
    else
        pMap->bSalvaged = bProtected && ( NeedsRecoveryCopy( pMap->Document.Metadata() ) || !ImportedFormat( Format ) );

    auto Visibility = MapBrushVisibility( pMap->Document );
    pMap->FilterMembers = std::move( Visibility.Members );
    pMap->Hidden = std::move( Visibility.Hidden );
    pMap->HiddenPoints = HiddenPointEntities( pMap->Document );
    pMap->pFilterColors = std::make_shared<const std::map<ObjectID_t, Vec3>>( std::move( Visibility.Colors ) );
    QStringList Missing;
    auto WADProblems = LoadReferencedWads( *pMap, {}, &Missing );
    InitializeMapProfile( *pMap );

    // Peter: The game profile may already supply a WAD that was not beside the map.
    QStringList Mounted;

    for ( const auto &strArchive : pMap->TextureCatalog.ArchivePaths() )
        Mounted << QFileInfo( strArchive ).fileName();

    for ( const auto &strName : Missing )
        if ( !Mounted.contains( strName, Qt::CaseInsensitive ) )
            WADProblems << tr( "%1 - WAD not found beside the map or in the active configuration." ).arg( strName );

    if ( !ShowMap( pMap ) )
        return;

    ShowActiveMapCamera( *pMap );
    RestoreCamera( *pMap );
    CenterOpenedMap( *pMap );
    RememberOpenedMap( strFilePath );
    QStringList Notices;
    for ( const auto &strWarning : Warnings )
        Notices << QString::fromStdString( strWarning );

    const auto &Metadata = pMap->Document.Metadata();
    const auto SourceBrushes = RetainedMapBrushes( Metadata );

    if ( Metadata.pSource && !Metadata.pSource->strFailure.empty() )
    {
        const bool bEmpty = pMap->Document.Brushes().empty() && pMap->Document.Entities().empty();
        Notices.prepend( bEmpty ? tr( "Source preserved without editable geometry. See Map > Check for Problems." )
                                : tr( "Partially decoded map. Original bytes preserved. See Map > Check for Problems." ) );
    }
    else if ( !SourceBrushes.empty() )
        Notices.prepend( tr( "%1 unresolved brush record(s) preserved. See Map > Check for Problems." ).arg( SourceBrushes.size() ) );

    Notices << WADProblems;

    // Peter: Bind import details to this document's live IDs. Source numbers can differ
    // from compiler order, particularly under groups and brush entities.
    QMap<QString, ObjectID_t> Reconstructed;

    for ( const auto &[ID, Detail] : pMap->Document.ReconstructedBrushes() )
        Reconstructed.insert( QString::fromUtf8( Detail.data(), Detail.size() ), ID );

    for ( const auto &strNotice : Notices )
        LogMessage( strNotice, QtWarningMsg, Reconstructed.value( strNotice ) );

    if ( !Notices.isEmpty() )
        statusBar()->showMessage( Notices.first(), SourceBrushes.empty() ? 8000 : 15000 );
}

void CMainWindow::RememberCamera( const OpenMap_t &Map )
{
    if ( Map.strFilePath.isEmpty() )
        return;

    const auto Key = CameraSettingsKey( Map.strFilePath );
    RememberBackgrounds( Map, Key );
    m_Layout.setValue( Key + "/construction", ConstructionValues( Map.Editing ) );

    if ( !Map.LastCameraView )
        return;

    const auto &Camera = *Map.LastCameraView;
    m_Layout.setValue( Key, QVariantMap{
                                { "eye", CameraValues( Camera.Pose ) }, { "mode", int( Camera.Mode ) }, { "halfWidth", Camera.dblHalfWidth }, { "perspective", CameraValues( Camera.Perspective ) } } );
}

void CMainWindow::RestoreCamera( OpenMap_t &Map )
{
    const auto Key = CameraSettingsKey( Map.strFilePath );
    RestoreBackgrounds( Map, Key );
    ReadConstruction( Map.Editing, m_Layout.value( Key + "/construction" ).toMap() );
    const auto Record = m_Layout.value( Key ).toMap();
    bool bValidMode{};
    bool bValidWidth{};
    const int iMode = Record.value( "mode" ).toInt( &bValidMode );
    const double dblHalfWidth = Record.value( "halfWidth" ).toDouble( &bValidWidth );
    const auto Pose = ReadCameraPose( Record.value( "eye" ) );
    const auto Perspective = ReadCameraPose( Record.value( "perspective" ) );

    if ( !Pose || !Perspective || !bValidMode || iMode < int( DisplayMode::Wireframe ) || iMode > int( DisplayMode::OrthoTexturedShaded ) ||
         !bValidWidth || !std::isfinite( dblHalfWidth ) || dblHalfWidth < 1.0 || dblHalfWidth > 65536.0 )
        return;

    const auto Display = DisplayMode( iMode ) == DisplayMode::LightingPreview ? DisplayMode::Textured : DisplayMode( iMode );
    Map.LastCameraView = CameraView{ *Pose, Display, dblHalfWidth, *Perspective };

    for ( auto pWindow : Windows( &Map ) )
        pWindow->Views()->RestoreCameraView( *Map.LastCameraView );
}

void CMainWindow::CenterOpenedMap( OpenMap_t &Map )
{
    if ( const auto Center = MapCenter( MapRenderBounds( Map ) ) )
        for ( auto pWindow : Windows( &Map ) )
            pWindow->Views()->CenterOrthographic( *Center );
}

bool CMainWindow::CanWriteMapPath( const QString &strPath, const OpenMap_t *pReplacing )
{
    for ( const auto *pWindow : Windows() )
    {
        const auto &Map = *pWindow->Map();

        const auto &Archive = Map.Document.Metadata().pSource;

        if ( ( Archive && SameFile( QString::fromStdString( Archive->strPath ), strPath ) ) ||
             ( ( &Map != pReplacing || Map.bSalvaged || ImportedFormat( GetMapFormat( Map.strFilePath ) ) ) &&
               SameFile( Map.strFilePath, strPath ) ) ||
             ( Map.strFilePath.isEmpty() && SameFile( Map.strRecoverySourcePath, strPath ) ) )
        {
            FileError( *this, "Cannot write map file", strPath, "This file is open as an editable map. Choose another destination." );

            return false;
        }
    }

    return true;
}

bool CMainWindow::WriteCheckpoint( const QString &strBasePath, const MapWriteResult &Result )
{
    if ( const auto pError = std::get_if<MapFileError_t>( &Result ) )
    {
        FileError( *this, tr( "Cannot save checkpoint" ), strBasePath, QString::fromStdString( pError->strMessage ) );
        return false;
    }

    const QFileInfo Base( strBasePath );
    const auto Directory = Base.dir();
    auto strStem = Base.completeBaseName();
    const auto Suffix = QRegularExpression( "_([0-9]+)$" ).match( strStem );
    int nWidth = 3;
    qulonglong iLast = 0;

    if ( Suffix.hasMatch() )
    {
        nWidth = std::max( nWidth, int( Suffix.capturedLength( 1 ) ) );
        iLast = Suffix.captured( 1 ).toULongLong();
        strStem.truncate( Suffix.capturedStart() );
    }

    const auto strPrefix = strStem + "_";
    const auto strExtension = "." + Base.suffix();
    const QRegularExpression Pattern( "^" + QRegularExpression::escape( strPrefix ) + "([0-9]+)" + QRegularExpression::escape( strExtension ) + "$",
                                      QRegularExpression::CaseInsensitiveOption );

    for ( const auto &strName : Directory.entryList( QDir::Files | QDir::Hidden, QDir::NoSort ) )
    {
        const auto Match = Pattern.match( strName );

        if ( Match.hasMatch() )
            iLast = std::max( iLast, Match.captured( 1 ).toULongLong() );
    }

    QTemporaryFile Temp( Directory.filePath( ".claw-XXXXXX.tmp" ) );
    const auto &Data = std::get<std::string>( Result );
    const auto nSize = static_cast<qint64>( Data.size() );

    if ( !Temp.open() || Temp.write( Data.data(), nSize ) != nSize || !Temp.flush() )
    {
        FileError( *this, tr( "Cannot save checkpoint" ), strBasePath, Temp.errorString() );
        return false;
    }

    const auto Source = Temp.filesystemFileName();
    Temp.close();

    while ( iLast < std::numeric_limits<qulonglong>::max() )
    {
        const auto strName = strPrefix + QString::number( ++iLast ).rightJustified( nWidth, '0' ) + strExtension;
        const auto strPath = Directory.filePath( strName );

        if ( !CanWriteMapPath( strPath, nullptr ) )
            return false;

        // Peter: Linking the completed sibling publishes all bytes at once and cannot replace a competing save.
        std::error_code Error;
        std::filesystem::create_hard_link( Source, QFileInfo( strPath ).filesystemFilePath(), Error );

        if ( Error == std::errc::file_exists )
            continue;

        if ( Error )
        {
            FileError( *this, tr( "Cannot save checkpoint" ), strPath, QString::fromStdString( Error.message() ) );
            return false;
        }

        const auto strMessage = tr( "Saved checkpoint %1" ).arg( strPath );
        LogMessage( strMessage );
        statusBar()->showMessage( strMessage, 5000 );

        return true;
    }

    FileError( *this, tr( "Cannot save checkpoint" ), strBasePath, tr( "No further checkpoint numbers are available." ) );

    return false;
}

bool CMainWindow::SaveMapFile( std::shared_ptr<OpenMap_t> pMap, SaveMode Mode )
{
    DiagnosticEvent( "Save map" );

    auto strPath = pMap->strFilePath;

    const bool bCheckpoint = Mode == SaveMode::Incremental;

    const auto strSource = strPath.isEmpty() ? pMap->strRecoverySourcePath : strPath;
    const bool bImported = ImportedFormat( GetMapFormat( strSource ) ) || pMap->bSalvaged;

    const bool bRecovery = Mode == SaveMode::Recovery || NeedsRecoveryCopy( pMap->Document.Metadata() ) ||
                           GetMapFormat( strPath ) == MapFormat::Recovery;

    if ( Mode == SaveMode::SaveAs || Mode == SaveMode::Recovery || strPath.isEmpty() || bImported || ( bRecovery && GetMapFormat( strPath ) != MapFormat::Recovery ) )
    {
        auto strFilter = QString( GetMapFormat( strPath ) == MapFormat::Map ? MAP_FILTER : RMF_FILTER );
        auto strSuggestion = strPath.isEmpty() ? SuggestedPath( *pMap, ".rmf" ) : strPath;

        if ( bImported )
        {
            // Peter: A recovered MAP can contain retained planes that RMF cannot store.
            const bool bMapCopy = pMap->bSalvaged && GetMapFormat( strSource ) == MapFormat::Map;
            strFilter = bMapCopy ? MAP_FILTER : RMF_FILTER;
            const QFileInfo Source( strSource );
            auto strName = Source.completeBaseName();

            if ( pMap->bSalvaged )
                strName += "-recovered";

            strSuggestion = Source.dir().filePath( strName + ( bMapCopy ? ".map" : ".rmf" ) );
        }
        else if ( strPath.isEmpty() )
        {
            const auto strDirectory = PreferredMapDirectory( m_GameProfiles.Find( pMap->strProfileID ) );

            if ( !strDirectory.isEmpty() )
                strSuggestion = QDir( strDirectory ).filePath( strSuggestion );
        }

        if ( bRecovery )
        {
            strFilter = RECOVERY_FILTER;
            strSuggestion = SuggestedPath( *pMap, "-recovery.clawmap" );
        }

        strPath = QFileDialog::getSaveFileName( this, bCheckpoint ? tr( "Choose checkpoint base name" ) : tr( "Save Map As" ), strSuggestion,
                                                QString( RMF_FILTER ) + ";;" + MAP_FILTER + ";;" + RECOVERY_FILTER, &strFilter,
                                                bCheckpoint ? QFileDialog::DontConfirmOverwrite : QFileDialog::Options{} );
        const auto pszExtension = strFilter == RECOVERY_FILTER ? ".clawmap" : strFilter == MAP_FILTER ? ".map"
                                                                                                      : ".rmf";

        if ( bCheckpoint && !strPath.isEmpty() && QFileInfo( strPath ).suffix().isEmpty() )
            strPath += pszExtension;
        else
            strPath = WithExtension( *this, std::move( strPath ), pszExtension );

        if ( strPath.isEmpty() )
            return false;

        if ( ImportedFormat( GetMapFormat( strPath ) ) )
        {
            FileError( *this, "Cannot save map", strPath, tr( "Save imported maps as .rmf or .map." ) );

            return false;
        }

        strPath = AbsoluteMapPath( strPath );
    }

    const auto Format = GetMapFormat( strPath );

    if ( Format != MapFormat::Map && Format != MapFormat::RMF && Format != MapFormat::Recovery )
    {
        FileError( *this, "Cannot save map", strPath, "Use .rmf, .map or .clawmap." );

        return false;
    }

    if ( bImported && SameFile( strPath, strSource ) )
    {
        FileError( *this, "Cannot save map", strPath, tr( "Choose a new file to preserve the import source." ) );
        return false;
    }

    if ( !bCheckpoint && !CanWriteMapPath( strPath, pMap.get() ) )
        return false;

    const auto WrittenVersion = pMap->Document.Version();
    const auto Snapshot = SnapshotMap( pMap->Document );
    const auto fnSaveError = [&]( const QString &strTitle, const QString &strReason )
    {
        if ( FileError( *this, strTitle, strPath, strReason, pMap->Document.IsModified() ) )
            AutosaveDocuments( true, pMap.get() );
    };

    if ( *Format == MapFormat::Map )
    {
        MapRMFData_t Supported;

        if ( Snapshot.RMF )
            Supported.ColorPalette = Snapshot.RMF->ColorPalette;

        const bool bHasRMFData = Snapshot.RMF &&
                                 ( GetMapFormat( pMap->strFilePath ) == MapFormat::RMF || *Snapshot.RMF != Supported );

        if ( bHasRMFData || std::ranges::any_of( Snapshot.Objects, []( const MapObject_t &Object )
                                                 {
                                                     const auto *pGroup = std::get_if<MapGroup_t>( &Object.Data );

                                                     return pGroup && ( !pGroup->iTerrainCells || !std::ranges::all_of( pGroup->Objects, []( const MapObject_t &Child )
                                                                                                                        {
                                                                                                                            return std::holds_alternative<MapSolid_t>( Child.Data );
                                                                                                                        } ) );
                                                 } ) )
        {
            if ( !bImported && !pMap->bConvertedToMap )
            {
                fnSaveError( tr( "Cannot save map" ), tr( "Save as RMF to retain editor data. Use Export MAP to write the game geometry." ) );
                return false;
            }

            if ( ( !pMap->bConvertedToMap || bCheckpoint ) &&
                 QMessageBox::warning( this, tr( "Save as MAP" ),
                                       tr( "MAP flattens groups and paths and loses camera, color and visibility data. Continue?" ),
                                       QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel ) != QMessageBox::Yes )
                return false;
        }
    }

    std::string strNotice;
    const auto ResultValue = *Format == MapFormat::Recovery ? RecoveryDocument( Snapshot ) : *Format == MapFormat::RMF ? WriteRMF( Snapshot, strNotice )
                                                                                                                       : WriteMap( Snapshot, MapTextPurpose::Editable );

    if ( !strNotice.empty() && std::holds_alternative<std::string>( ResultValue ) )
    {
        if ( QMessageBox::warning( this, tr( "Check RMF precision" ), QString::fromStdString( strNotice ),
                                   QMessageBox::Save | QMessageBox::Cancel, QMessageBox::Cancel ) != QMessageBox::Save )
            return false;
    }

    if ( bCheckpoint )
        return WriteCheckpoint( strPath, ResultValue );

    if ( const auto pError = std::get_if<MapFileError_t>( &ResultValue ) )
    {
        pMap->SerializationVersion = WrittenVersion;
        pMap->strSerializationProblem = QString::fromStdString( pError->strMessage );

        if ( *Format != MapFormat::Recovery && QMessageBox::question( this, tr( "Preserve map as a recovery copy" ),
                                                                      QString::fromStdString( pError->strMessage ) + tr( "\n\nSave the complete document as a Claw recovery copy?" ),
                                                                      QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel ) == QMessageBox::Yes )
            return SaveMapFile( pMap, SaveMode::Recovery );

        if ( *Format != MapFormat::Recovery )
            return false;

        fnSaveError( tr( "Cannot write map file" ), QString::fromStdString( pError->strMessage ) );

        return false;
    }

    if ( !ConfirmMapReplacement( *this, *pMap, strPath ) || !WriteFile( *this, strPath, ResultValue ) )
        return false;

    if ( *Format == MapFormat::Recovery )
    {
        QFile Verified( strPath );
        const auto &Data = std::get<std::string>( ResultValue );

        if ( !Verified.open( QIODevice::ReadOnly ) || Verified.size() != qint64( Data.size() ) ||
             Verified.readAll() != QByteArrayView( Data.data(), qsizetype( Data.size() ) ) )
        {
            fnSaveError( tr( "Recovery verification failed" ), tr( "The file on disk differs from the verified document." ) );

            return false;
        }
    }

    const auto &strBytes = std::get<std::string>( ResultValue );
    pMap->SavedFileHash = QCryptographicHash::hash( QByteArrayView( strBytes.data(), qsizetype( strBytes.size() ) ), QCryptographicHash::Sha256 );
    const bool bNewDestination = strPath != pMap->strFilePath;

    if ( pMap->Document.MarkSaved( WrittenVersion ) )
        FinishRecovery( *pMap, !pMap->strFilePath.isEmpty() );

    if ( bNewDestination )
        RememberCamera( *pMap );

    LogMessage( tr( "Saved %1" ).arg( strPath ) );
    pMap->bConvertedToMap = *Format == MapFormat::Map && ( bImported || pMap->bConvertedToMap );
    pMap->bSalvaged = false;
    pMap->strFilePath = strPath;
    RememberCamera( *pMap );

    if ( bNewDestination )
        RememberAutoExpansion( *pMap );

    if ( bNewDestination )
        if ( const auto *pProfile = m_GameProfiles.Find( pMap->strProfileID ) )
            UpdateMapLighting( *pMap, *pProfile );

    pMap->strTitle = QFileInfo( strPath ).fileName();

    for ( auto pWindow : Windows( pMap.get() ) )
    {
        pWindow->setWindowTitle( pMap->strTitle + "[*]" );
        pWindow->setWindowModified( pMap->Document.IsModified() );
    }

    UpdateMapTabs();
    AddRecentMap( strPath );
    RememberMapProfile( *pMap );

    if ( bNewDestination || pMap->TextureMounts )
        RememberTextureMounts( strPath, *pMap );

    statusBar()->showMessage( QString( "Saved %1" ).arg( pMap->strTitle ), 5000 );

    return true;
}

bool CMainWindow::CanExportGeometry( const std::shared_ptr<OpenMap_t> &pMap )
{
    if ( !NeedsRecoveryCopy( pMap->Document.Metadata() ) )
        return true;

    if ( QMessageBox::question( this, tr( "Incomplete geometry" ),
                                tr( "This export would exclude unresolved brushes or undecoded records. See Map > Check for Problems. Save a complete Claw recovery copy now?" ) ) == QMessageBox::Yes )
        SaveMapFile( pMap, SaveMode::Recovery );

    return false;
}

void CMainWindow::ExportMapFile( std::shared_ptr<OpenMap_t> pMap, bool bRepeat )
{
    if ( !CanExportGeometry( pMap ) )
        return;

    auto strPath = pMap->strMapExportPath;
    auto bVisibleOnly = pMap->bExportVisibleOnly;

    if ( !bRepeat )
    {
        strPath = WithExtension( *this, QFileDialog::getSaveFileName( this, "Export Valve 220 MAP", strPath.isEmpty() ? SuggestedPath( *pMap, "-export.map" ) : strPath, MAP_FILTER ), ".map" );

        if ( strPath.isEmpty() )
            return;

        strPath = AbsoluteMapPath( strPath );
        bVisibleOnly = false;
        const auto &Metadata = pMap->Document.Metadata();
        const bool bHiddenGroup = Metadata.RMF && std::ranges::any_of( Metadata.RMF->VISGroupsValue,
                                                                       []( const MapVISGroup_t &Group )
                                                                       {
                                                                           return !Group.bVisible;
                                                                       } );

        if ( bHiddenGroup || ( !pMap->Annotations.ActiveCordon() && !pMap->Hidden.empty() ) )
        {
            const auto Limited = LimitedExport( *this, "Export Valve 220 MAP", "Entire Map" );

            if ( !Limited )
                return;

            bVisibleOnly = *Limited;
        }
    }

    if ( strPath.isEmpty() )
        return;

    if ( GetMapFormat( strPath ) != MapFormat::Map )
    {
        FileError( *this, "Cannot export MAP", strPath, "Use the .map extension." );

        return;
    }

    if ( !CanWriteMapPath( strPath, nullptr ) )
        return;

    if ( WriteFile( *this, strPath, WriteCompileMap( *pMap, bVisibleOnly ) ) )
    {
        pMap->strMapExportPath = strPath;
        pMap->bExportVisibleOnly = bVisibleOnly;
        RememberTextureMounts( strPath, *pMap );
        RememberMapProfile( *pMap, strPath );
        statusBar()->showMessage( QString( "Exported %1" ).arg( QFileInfo( strPath ).fileName() ), 5000 );
    }
}

void CMainWindow::ExportJMFFile( std::shared_ptr<OpenMap_t> pMap )
{
    if ( !CanExportGeometry( pMap ) )
        return;

    const auto strPath = WithExtension( *this, QFileDialog::getSaveFileName( this, "Export JMF", SuggestedPath( *pMap, "-export.jmf" ), "J.A.C.K. maps (*.jmf *.JMF)" ), ".jmf" );

    if ( strPath.isEmpty() || !CanWriteMapPath( strPath, nullptr ) )
        return;

    const QFileInfo File( strPath );

    if ( File.suffix().compare( "jmf", Qt::CaseInsensitive ) != 0 || File.exists() || File.isSymLink() )
    {
        FileError( *this, "Cannot export JMF", strPath, "Choose a new .jmf filename to protect existing sources." );

        return;
    }

    auto Snapshot = SnapshotMap( pMap->Document );

    if ( !Snapshot.RMF )
        Snapshot.RMF.emplace();

    std::vector<std::string> Warnings;
    auto &Data = *Snapshot.RMF;
    Data.Cordon = pMap->Annotations.Cordon;

    if ( pMap->Annotations.bCordonEnabled )
        Warnings.emplace_back( "The cordon bounds are saved. The active clipping switch is local to Claw." );

    if ( !pMap->QuickHidden.empty() || !pMap->QuickHiddenPoints.empty() || !pMap->HiddenAutoGroups.empty() || !pMap->Annotations.bUnknownVisible || !pMap->RevealedVISGroups.empty() )
        Warnings.emplace_back( "Temporary visibility filters are local to Claw. All objects and stored VisGroups will be exported." );

    for ( int i = 0; i < 3; ++i )
    {
        const auto &pImage = pMap->Annotations.Backgrounds[i];
        auto &Record = Data.Backgrounds[i];

        if ( !pImage )
        {
            Record = {};
            continue;
        }

        if ( pImage->Image.isNull() && Record.strPath == pImage->strPath.toStdString() )
            continue;

        if ( pImage->dblRotation != 0 || pImage->dblScaleX != pImage->dblScaleY || pImage->iOpacity != 100 ||
             pImage->dblX != std::round( pImage->dblX ) || pImage->dblY != std::round( pImage->dblY ) || !pImage->bShow || pImage->iBrightness > 255 )
            Warnings.emplace_back( "A background will use horizontal scale, integer offsets and up to 255 brightness. Rotation, opacity and visibility cannot be stored." );

        Record.strPath = File.absoluteDir().relativeFilePath( pImage->strPath ).toStdString();
        Record.dblScale = pImage->dblScaleX;
        Record.iX = qRound( pImage->dblX );
        Record.iY = qRound( pImage->dblY );
        Record.iBrightness = std::min( 255, pImage->iBrightness );
        Record.iFilter = pImage->bFilter;
        Record.iInvert = pImage->bInvert;
    }

    auto Result = WriteJMF( Snapshot, Warnings, [&]( std::string_view strClass )
                            {
                                return pMap->JMFKeys( strClass );
                            } );

    if ( const auto *pProblem = std::get_if<MapFileError_t>( &Result ) )
    {
        pMap->SerializationVersion = pMap->Document.Version();
        pMap->strSerializationProblem = QString::fromStdString( pProblem->strMessage );

        if ( QMessageBox::question( this, tr( "JMF export blocked" ), QString::fromStdString( pProblem->strMessage ) + tr( "\n\nSave a Claw recovery copy instead?" ), QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel ) == QMessageBox::Yes )
            SaveMapFile( pMap, SaveMode::Recovery );

        return;
    }

    if ( !Warnings.empty() )
    {
        QStringList Lines;

        for ( const auto &strWarning : Warnings )
            Lines.append( QString::fromStdString( strWarning ) );

        Lines.removeDuplicates();
        QMessageBox Confirm( QMessageBox::Warning, tr( "Export JMF" ), tr( "Review these JMF 122 conversion limits before exporting." ), QMessageBox::Save | QMessageBox::Cancel, this );
        Confirm.setInformativeText( Lines.mid( 0, 5 ).join( '\n' ) );

        if ( Lines.size() > 5 )
            Confirm.setDetailedText( Lines.join( '\n' ) );

        Confirm.setDefaultButton( QMessageBox::Cancel );

        if ( Confirm.exec() != QMessageBox::Save )
            return;
    }

    if ( WriteFile( *this, strPath, Result ) )
        statusBar()->showMessage( tr( "Exported %1" ).arg( File.fileName() ), 5000 );
}

void CMainWindow::ExportDxfFile( std::shared_ptr<OpenMap_t> pMap )
{
    if ( !CanExportGeometry( pMap ) )
        return;

    auto strPath = WithExtension( *this, QFileDialog::getSaveFileName( this, "Export Geometry as DXF", SuggestedPath( *pMap, ".dxf" ), "DXF drawings (*.dxf)" ), ".dxf" );

    if ( strPath.isEmpty() )
        return;

    strPath = AbsoluteMapPath( strPath );

    if ( QFileInfo( strPath ).suffix().toLower() != "dxf" )
    {
        FileError( *this, "Cannot export DXF", strPath, "Use the .dxf extension." );

        return;
    }

    const auto VisibleOnly = LimitedExport( *this, "Export Geometry as DXF", "All" );

    if ( !VisibleOnly )
        return;

    std::set<ObjectID_t> HiddenBrushes;
    std::set<EntityId> HiddenPoints;

    if ( *VisibleOnly )
    {
        HiddenBrushes = MapBrushVisibility( pMap->Document.Metadata(), pMap->Document, pMap->RevealedVISGroups ).Hidden;
        HiddenPoints = HiddenPointEntities( pMap->Document, pMap->RevealedVISGroups );
        AddSessionHidden( *pMap, HiddenBrushes, HiddenPoints );
    }

    const auto Snapshot = SnapshotMap( pMap->Document, *VisibleOnly ? &HiddenBrushes : nullptr, false,
                                       *VisibleOnly ? &HiddenPoints : nullptr );

    if ( WriteFile( *this, strPath, WriteDxf( Snapshot, MapRenderBounds( *pMap ) ) ) )
        statusBar()->showMessage( QString( "Exported %1" ).arg( QFileInfo( strPath ).fileName() ), 5000 );
}

bool CMainWindow::ConfirmMapClose( std::shared_ptr<OpenMap_t> pMap )
{
    if ( !pMap->Document.IsModified() )
        return true;

    QMessageBox Dialog( QMessageBox::Warning, "Unsaved map", {},
                        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, this );
    Dialog.setTextFormat( Qt::PlainText );
    Dialog.setText( QString( "Save the changes to %1?" ).arg( pMap->strTitle ) );
    Dialog.setDefaultButton( QMessageBox::Cancel );
    const auto iChoice = Dialog.exec();

    return iChoice == QMessageBox::Discard || ( iChoice == QMessageBox::Save && SaveMapFile( std::move( pMap ), SaveMode::Save ) );
}

void CMainWindow::RememberOpenedMap( const QString &strPath )
{
    m_Settings.setValue( LAST_OPEN_DIRECTORY_KEY, QFileInfo( strPath ).absolutePath() );
    AddRecentMap( strPath );
}

void CMainWindow::AddRecentMap( const QString &strPath )
{
    auto Paths = m_Settings.value( RECENT_KEY ).toStringList();
    Paths.removeAll( strPath );
    Paths.prepend( strPath );

    while ( Paths.size() > RECENT_LIMIT )
        Paths.removeLast();

    m_Settings.setValue( RECENT_KEY, Paths );
    m_pRecentMaps->setEnabled( true );
}

void CMainWindow::UpdateRecentMaps()
{
    m_pRecentMaps->clear();

    for ( const auto &strPath : m_Settings.value( RECENT_KEY ).toStringList() )
    {
        if ( !GetMapFormat( strPath ) )
            continue;

        const auto strLabel = QDir::toNativeSeparators( strPath ).replace( '&', "&&" );
        m_pRecentMaps->addAction( strLabel, this, [this, strPath]
                                  {
                                      OpenMapFile( strPath );
                                  } );
    }

    m_pRecentMaps->setEnabled( !m_pRecentMaps->isEmpty() );
}

}
