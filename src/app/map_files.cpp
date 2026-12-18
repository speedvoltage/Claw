#include "main_window.h"

#include "map_views.h"
#include "map_window.h"
#include "io/cordon.h"
#include "io/dxf.h"
#include "io/map_document.h"

#include <QCryptographicHash>
#include <QDir>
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

namespace pble
{
    namespace
    {
        constexpr auto RMF_FILTER = "Editable maps (*.rmf)";
        constexpr auto MAP_FILTER = "Valve 220 maps (*.map)";
        constexpr auto RECENT_KEY = "Files/recentMaps";
        constexpr auto LAST_OPEN_DIRECTORY_KEY = "Files/lastOpenDirectory";
        constexpr qsizetype RECENT_LIMIT = 8;

        enum class MapFormat
        {
            RMF,
            Map
        };

        std::optional<MapFormat> GetMapFormat( const QString &strPath )
        {
            const auto strSuffix = QFileInfo( strPath ).suffix().toLower();

            if ( strSuffix == "rmf" )
                return MapFormat::RMF;

            if ( strSuffix == "map" )
                return MapFormat::Map;

            return {};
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

        void FileError( CMainWindow &Parent, const QString &strTitle, const QString &strPath, const QString &strDetail )
        {
            Parent.LogMessage( strTitle + " - " + strPath + " - " + strDetail, QtCriticalMsg );
            QMessageBox Dialog( QMessageBox::Warning, strTitle, {}, QMessageBox::Ok, &Parent );
            Dialog.setTextFormat( Qt::PlainText );
            Dialog.setText( QDir::toNativeSeparators( strPath ) );
            Dialog.setInformativeText( strDetail );
            Dialog.exec();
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

    void CMainWindow::InitializeFileCommands( QMenu *pMenu )
    {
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

                     OpenMapFile( QFileDialog::getOpenFileName( this, "Open Map", strDirectory, "Maps (*.rmf *.map)" ) );
                 } );

        MapAction( pMenu, "&Save", QKeySequence::Save, [this]( CMapWindow &Window )
                   {
                       SaveMapFile( Window.Map(), SaveMode::Save );
                   } );

        MapAction( pMenu, "Save &As...", QKeySequence::SaveAs, [this]( CMapWindow &Window )
                   {
                       SaveMapFile( Window.Map(), SaveMode::SaveAs );
                   } );

        MapAction( pMenu, tr( "Save Incremental" ), {}, [this]( CMapWindow &Window )
                   {
                       SaveMapFile( Window.Map(), SaveMode::Incremental );
                   } );

        m_pRecentMaps = pMenu->addMenu( "Open Recent" );
        connect( m_pRecentMaps, &QMenu::aboutToShow, this, &CMainWindow::UpdateRecentMaps );
        m_pRecentMaps->setEnabled( !m_Settings.value( RECENT_KEY ).toStringList().isEmpty() );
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
        MapAction( pMenu, "Export DXF...", QKeySequence( "Ctrl+Shift+D" ), [this]( CMapWindow &Window )
                   {
                       ExportDxfFile( Window.Map() );
                   } );

        pMenu->addSeparator();
    }

    void CMainWindow::OpenMapFile( const QString &strPath )
    {
        if ( strPath.isEmpty() )
            return;

        const auto strFilePath = AbsoluteMapPath( strPath );
        LogMessage( tr( "Loading %1" ).arg( strFilePath ) );

        for ( auto pWindow : Windows() )
        {
            if ( pWindow->Map()->strFilePath == strFilePath )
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
            FileError( *this, "Cannot open map", strFilePath, "Choose an RMF or MAP file." );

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

        const auto BytesValue = File.read( static_cast<qint64>( MAX_MAP_FILE_BYTES + 1 ) );

        if ( File.error() != QFileDevice::NoError )
        {
            FileError( *this, "Cannot open map", strFilePath, File.errorString() );

            return;
        }

        const std::string_view strInput( BytesValue.constData(), static_cast<std::size_t>( BytesValue.size() ) );
        auto Parsed = *Format == MapFormat::RMF ? ReadRMF( strInput ) : ReadMap( strInput );

        if ( const auto *pError = std::get_if<MapFileError_t>( &Parsed ) )
        {
            FileError( *this, "Cannot open map", strFilePath, QString::fromStdString( pError->strMessage ) );

            return;
        }

        auto pMap = std::make_shared<OpenMap_t>();
        pMap->strTitle = QFileInfo( strFilePath ).fileName();
        pMap->strFilePath = strFilePath;

        if ( !ImportMap( std::get<MapFile_t>( std::move( Parsed ) ), pMap->Document ) )
        {
            FileError( *this, "Cannot open map", strFilePath, "The map geometry could not be added to the document." );

            return;
        }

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
        const auto SourceBrushes = RetainedMapBrushes( pMap->Document.Metadata() );

        if ( SourceBrushes.size() == 1 )
            Notices << tr( "One source brush encloses no volume. See Map > Check for Problems." );
        else if ( !SourceBrushes.empty() )
            Notices << tr( "%1 source brushes enclose no volume. See Map > Check for Problems." ).arg( SourceBrushes.size() );

        Notices << WADProblems;

        for ( const auto &strNotice : Notices )
            LogMessage( strNotice, QtWarningMsg );

        if ( !Notices.isEmpty() )
            statusBar()->showMessage( Notices.first(), SourceBrushes.empty() ? 8000 : 15000 );
    }

    void CMainWindow::RememberCamera( const OpenMap_t &Map )
    {
        if ( Map.strFilePath.isEmpty() )
            return;

        const auto Key = CameraSettingsKey( Map.strFilePath );
        m_Settings.setValue( Key + "/construction", ConstructionValues( Map.Editing ) );

        if ( !Map.LastCameraView )
            return;

        const auto &Camera = *Map.LastCameraView;
        m_Settings.setValue( Key, QVariantMap{
                                      { "eye", CameraValues( Camera.Pose ) }, { "mode", int( Camera.Mode ) }, { "halfWidth", Camera.dblHalfWidth }, { "perspective", CameraValues( Camera.Perspective ) } } );
    }

    void CMainWindow::RestoreCamera( OpenMap_t &Map )
    {
        const auto Key = CameraSettingsKey( Map.strFilePath );
        ReadConstruction( Map.Editing, m_Settings.value( Key + "/construction" ).toMap() );
        const auto Record = m_Settings.value( Key ).toMap();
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

            if ( &Map != pReplacing && Map.strFilePath == strPath )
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

        QTemporaryFile Temp( Directory.filePath( ".pble-XXXXXX.tmp" ) );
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
        auto strPath = pMap->strFilePath;

        const bool bCheckpoint = Mode == SaveMode::Incremental;

        if ( Mode == SaveMode::SaveAs || strPath.isEmpty() )
        {
            auto strFilter = QString( GetMapFormat( strPath ) == MapFormat::Map ? MAP_FILTER : RMF_FILTER );
            auto strSuggestion = strPath.isEmpty() ? SuggestedPath( *pMap, ".rmf" ) : strPath;

            if ( strPath.isEmpty() )
            {
                const auto strDirectory = PreferredMapDirectory( m_GameProfiles.Find( pMap->strProfileID ) );

                if ( !strDirectory.isEmpty() )
                    strSuggestion = QDir( strDirectory ).filePath( strSuggestion );
            }

            strPath = QFileDialog::getSaveFileName( this, bCheckpoint ? tr( "Choose checkpoint base name" ) : tr( "Save Map As" ), strSuggestion,
                                                    QString( RMF_FILTER ) + ";;" + MAP_FILTER, &strFilter,
                                                    bCheckpoint ? QFileDialog::DontConfirmOverwrite : QFileDialog::Options{} );
            const auto pszExtension = strFilter == MAP_FILTER ? ".map" : ".rmf";

            if ( bCheckpoint && !strPath.isEmpty() && QFileInfo( strPath ).suffix().isEmpty() )
                strPath += pszExtension;
            else
                strPath = WithExtension( *this, std::move( strPath ), pszExtension );

            if ( strPath.isEmpty() )
                return false;

            strPath = AbsoluteMapPath( strPath );
        }

        const auto Format = GetMapFormat( strPath );

        if ( !Format )
        {
            FileError( *this, "Cannot save map", strPath, "Use the .rmf or .map extension." );

            return false;
        }

        if ( !bCheckpoint && !CanWriteMapPath( strPath, pMap.get() ) )
            return false;

        const auto WrittenVersion = pMap->Document.Version();
        const auto Snapshot = SnapshotMap( pMap->Document );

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
                FileError( *this, "Cannot save map", strPath, "Save as RMF to retain editor data. Use Export MAP to write the game geometry." );

                return false;
            }
        }

        const auto ResultValue = *Format == MapFormat::RMF ? WriteRMF( Snapshot ) : WriteMap( Snapshot, MapTextPurpose::Editable );

        if ( bCheckpoint )
            return WriteCheckpoint( strPath, ResultValue );

        if ( !WriteFile( *this, strPath, ResultValue ) )
            return false;

        const bool bNewDestination = strPath != pMap->strFilePath;

        if ( pMap->Document.MarkSaved( WrittenVersion ) )
            FinishRecovery( *pMap, !pMap->strFilePath.isEmpty() );

        if ( bNewDestination )
            RememberCamera( *pMap );

        LogMessage( tr( "Saved %1" ).arg( strPath ) );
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

    void CMainWindow::ExportMapFile( std::shared_ptr<OpenMap_t> pMap, bool bRepeat )
    {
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

    MapWriteResult CMainWindow::WriteCompileMap( const OpenMap_t &Map, bool bVisibleOnly ) const
    {
        auto Snapshot = CompileMapSnapshot( Map, bVisibleOnly );

        if ( const auto *pError = std::get_if<MapFileError_t>( &Snapshot ) )
            return *pError;

        return WriteMap( std::get<MapFile_t>( Snapshot ), MapTextPurpose::Compiler );
    }

    MapReadResult CMainWindow::CompileMapSnapshot( const OpenMap_t &Map, bool bVisibleOnly, bool bIncludeBrushSources ) const
    {
        auto Snapshot = SnapshotMap( Map.Document, bVisibleOnly ? &Map.Hidden : nullptr, bIncludeBrushSources,
                                     bVisibleOnly ? &Map.HiddenPoints : nullptr );

        if ( !Map.Annotations.bPathsVisible && Snapshot.RMF )
            Snapshot.RMF->Paths.clear();

        if ( Map.Annotations.bCordonEnabled && Map.Annotations.Cordon )
            return CordonMap( std::move( Snapshot ), *Map.Annotations.Cordon, 16, Map.Annotations.strCordonMaterial.toStdString() );

        return Snapshot;
    }

    void CMainWindow::ExportDxfFile( std::shared_ptr<OpenMap_t> pMap )
    {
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
            const auto strLabel = QDir::toNativeSeparators( strPath ).replace( '&', "&&" );
            m_pRecentMaps->addAction( strLabel, this, [this, strPath]
                                      {
                                          OpenMapFile( strPath );
                                      } );
        }
    }
}
