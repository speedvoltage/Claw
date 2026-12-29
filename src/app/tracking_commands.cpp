#include "control_sizes.h"
#include "keyboard_shortcuts.h"
#include "main_window.h"
#include "compile_staging.h"

#include "core/entity_editing.h"
#include "core/entity_links.h"
#include "core/map_path_camera.h"
#include "io/cordon.h"
#include "brush_repair.h"
#include "io/pointfile.h"
#include "map_views.h"
#include "path_editing.h"
#include "map_window.h"

#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QInputDialog>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QRegularExpression>
#include <QMessageBox>
#include <QSpinBox>
#include <QStatusBar>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <optional>

namespace claw
{

using std::optional;

namespace
{

using Drag = MapAnnotationDrag_t;
constexpr Vec3 CAMERA_LINE{ 0.25, 0.84, 0.92 };
constexpr Vec3 PATH_LINE{ 0.92, 0.73, 0.32 };
constexpr Vec3 ACTIVE_MARK{ 0.35, 1, 0.55 };

using Component = double Vec3::*;

Component DepthAxis( Projection ProjectionValue )
{
    return ProjectionValue == Projection::Front ? &Vec3::dblX : ProjectionValue == Projection::Side ? &Vec3::dblY
                                                                                                    : &Vec3::dblZ;
}

CameraPose_t CurrentCamera( const CMapWindow &Window )
{
    const auto &Last = Window.Map()->LastCameraView;

    return Last ? Last->Pose : Window.Views()->PaneState( 0 ).CameraPose();
}

double DragRadius( const Drag &DragValue, const ViewState_t &View, Vec3 vecPoint, bool bSnap )
{
    const auto vecDelta = View.PlanarTranslation( vecPoint - DragValue.vecStart, DragValue.vecStart, bSnap );

    return std::max( 4.0, std::round( std::sqrt( Dot( vecDelta, vecDelta ) ) ) );
}

Vec3 DragPosition( const Drag &DragValue, const ViewState_t &View, Vec3 vecPoint, bool bSnap )
{
    if ( DragValue.KindValue == Drag::Kind::PlaceCamera || DragValue.KindValue == Drag::Kind::NewCamera ||
         DragValue.KindValue == Drag::Kind::CameraEye || DragValue.KindValue == Drag::Kind::CameraTarget )
    {
        auto vecGrid = View.GridCoordinates( vecPoint );
        const auto vecStart = View.GridCoordinates( DragValue.vecStart );
        const auto Depth = DepthAxis( DragValue.ProjectionValue );

        if ( bSnap && View.bSnapEnabled )
            vecGrid = { View.SnapCoordinate( vecGrid.dblX ), View.SnapCoordinate( vecGrid.dblY ), View.SnapCoordinate( vecGrid.dblZ ) };

        vecGrid.*Depth = vecStart.*Depth;

        // Peter: A round trip through a rotated grid can leave a tiny nonzero aim.
        const auto vecDelta = vecGrid - vecStart;

        if ( Dot( vecDelta, vecDelta ) < 1e-12 )
            return DragValue.vecStart;

        return View.GridPosition( vecGrid );
    }

    if ( DragValue.KindValue == Drag::Kind::PointMove )
        return DragValue.vecStart + View.PlanarTranslation( vecPoint - DragValue.vecCursor, DragValue.vecStart, bSnap );

    if ( bSnap )
        vecPoint = { View.SnapCoordinate( vecPoint.dblX ), View.SnapCoordinate( vecPoint.dblY ), View.SnapCoordinate( vecPoint.dblZ ) };

    vecPoint.*DepthAxis( DragValue.ProjectionValue ) = DragValue.vecStart.*DepthAxis( DragValue.ProjectionValue );

    return vecPoint;
}

double PlanarDistance( Vec3 vecA, Vec3 vecB, Projection ProjectionValue )
{
    auto vecDelta = vecA - vecB;
    vecDelta.*DepthAxis( ProjectionValue ) = 0;

    return Dot( vecDelta, vecDelta );
}

struct PathNodeHit_t
{
    std::size_t iPath;
    const MapPathNode_t *pNode;
};

optional<PathNodeHit_t> NearestPathNode( const MapRMFData_t &RMF, Projection ProjectionValue, Vec3 vecPoint, double dblRadius,
                                         const optional<Bounds_t> &Region )
{
    double dblBest = dblRadius * dblRadius;
    optional<PathNodeHit_t> HitValue;

    for ( std::size_t iLoopIndex = 0; iLoopIndex < RMF.Paths.size(); ++iLoopIndex )
        for ( const auto &Node : RMF.Paths[iLoopIndex].Nodes )
        {
            if ( Region && !TouchesCordon( { Node.vecPosition, Node.vecPosition }, *Region ) )
                continue;

            const auto dblDistance = PlanarDistance( vecPoint, Node.vecPosition, ProjectionValue );

            if ( dblDistance < dblBest )
            {
                dblBest = dblDistance;
                HitValue = PathNodeHit_t{ iLoopIndex, &Node };
            }
        }

    return HitValue;
}

const MapPathNode_t *SelectedPathNode( const OpenMap_t &Map )
{
    const auto &RMF = Map.Document.Metadata().RMF;
    const auto Path = Map.Annotations.SelectedPath;
    const auto Node = Map.Annotations.SelectedNode;

    if ( !RMF || !Path || *Path >= RMF->Paths.size() || !Node )
        return nullptr;

    const auto &Nodes = RMF->Paths[*Path].Nodes;
    const auto Found = std::ranges::find( Nodes, *Node, &MapPathNode_t::iIndex );

    return Found == Nodes.end() ? nullptr : &*Found;
}

Bounds_t CordonBounds( const MapAnnotations_t &Annotations, const Drag &DragValue )
{
    if ( Annotations.Cordon && DragValue.CordonHandle )
    {
        auto Bounds = *Annotations.Cordon;
        const auto vecDelta = DragValue.vecCurrent - DragValue.vecStart;

        if ( *DragValue.CordonHandle == Vec3{} )
            return { Bounds.vecMins + vecDelta, Bounds.vecMaxs + vecDelta };

        for ( const Component pAxis : { &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ } )
        {
            if ( ( *DragValue.CordonHandle ).*pAxis < 0 )
                Bounds.vecMins.*pAxis += vecDelta.*pAxis;

            if ( ( *DragValue.CordonHandle ).*pAxis > 0 )
                Bounds.vecMaxs.*pAxis += vecDelta.*pAxis;
        }

        return Bounds_t::Between( Bounds.vecMins, Bounds.vecMaxs );
    }

    auto Bounds = Bounds_t::Between( DragValue.vecStart, DragValue.vecCurrent );
    const auto pDepth = DepthAxis( DragValue.ProjectionValue );

    if ( Annotations.Cordon )
    {
        Bounds.vecMins.*pDepth = Annotations.Cordon->vecMins.*pDepth;
        Bounds.vecMaxs.*pDepth = Annotations.Cordon->vecMaxs.*pDepth;
    }
    else
    {
        Bounds.vecMins.*pDepth = DragValue.vecStart.*pDepth - 128;
        Bounds.vecMaxs.*pDepth = DragValue.vecStart.*pDepth + 128;
    }

    return Bounds;
}

optional<Vec3> CordonHandleAt( Bounds_t Box, Projection ProjectionValue, Vec3 vecPoint, double dblRadius )
{
    const Component pHorizontal = ProjectionValue == Projection::Front ? &Vec3::dblY : &Vec3::dblX;
    const Component pVertical = ProjectionValue == Projection::Top ? &Vec3::dblY : &Vec3::dblZ;
    const auto vecMiddle = ( Box.vecMins + Box.vecMaxs ) * 0.5;
    const auto vecHalf = ( Box.vecMaxs - Box.vecMins ) * 0.5;
    double dblBest = dblRadius * dblRadius;
    optional<Vec3> HitValue;

    for ( int iH = -1; iH <= 1; ++iH )
    {
        for ( int iV = -1; iV <= 1; ++iV )
        {
            if ( !iH && !iV )
                continue;

            const double dblDx = vecPoint.*pHorizontal - ( vecMiddle.*pHorizontal + iH * vecHalf.*pHorizontal );
            const double dblDy = vecPoint.*pVertical - ( vecMiddle.*pVertical + iV * vecHalf.*pVertical );

            if ( dblDx * dblDx + dblDy * dblDy <= dblBest )
            {
                dblBest = dblDx * dblDx + dblDy * dblDy;
                HitValue = Vec3{};
                ( *HitValue ).*pHorizontal = iH;
                ( *HitValue ).*pVertical = iV;
            }
        }
    }

    if ( !HitValue && std::abs( vecPoint.*pHorizontal - vecMiddle.*pHorizontal ) <= vecHalf.*pHorizontal &&
         std::abs( vecPoint.*pVertical - vecMiddle.*pVertical ) <= vecHalf.*pVertical )
        HitValue = Vec3{};

    return HitValue;
}

optional<MapPathSettings_t> PathSettings( QWidget &Parent, MapPathSettings_t Initial )
{
    QDialog Dialog( &Parent );
    Dialog.setWindowTitle( "Path Settings" );

    auto pLayout = new QFormLayout( &Dialog );
    auto pName = new QLineEdit( QString::fromStdString( Initial.strName ), &Dialog );
    auto pClassName = new QLineEdit( QString::fromStdString( Initial.strClassName ), &Dialog );
    auto pDirection = new QComboBox( &Dialog );
    pDirection->addItems( { "One way", "Circular", "Ping-pong" } );
    pDirection->setCurrentIndex( static_cast<int>( Initial.Topology ) );
    pLayout->addRow( "Name", pName );
    pLayout->addRow( "Class", pClassName );
    pLayout->addRow( "Direction", pDirection );

    auto pButtons = new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &Dialog );
    pLayout->addRow( pButtons );
    QObject::connect( pButtons, &QDialogButtonBox::accepted, &Dialog, &QDialog::accept );
    QObject::connect( pButtons, &QDialogButtonBox::rejected, &Dialog, &QDialog::reject );

    if ( Dialog.exec() != QDialog::Accepted )
        return {};

    return MapPathSettings_t{ pName->text().trimmed().toStdString(), pClassName->text().trimmed().toStdString(),
                              static_cast<MapPathTopology>( pDirection->currentIndex() ) };
}

optional<MapPathNodeSettings_t> PathNodeSettings( QWidget &Parent, MapPathNodeSettings_t Initial )
{
    QDialog Dialog( &Parent );
    Dialog.setWindowTitle( "Edit Path Node" );

    auto pLayout = new QFormLayout( &Dialog );
    const auto strOriginalName = QString::fromStdString( Initial.strName );
    auto pName = new QLineEdit( strOriginalName, &Dialog );
    pName->setPlaceholderText( "Uses the generated name" );
    pLayout->addRow( "Name", pName );
    const auto fnAddInteger = [&]( const QString &strLabel, std::int32_t iValue )
    {
        auto pField = new IntegerField( &Dialog );
        pField->setRange( std::numeric_limits<std::int32_t>::min(), std::numeric_limits<std::int32_t>::max() );
        pField->setValue( iValue );
        pLayout->addRow( strLabel, pField );

        return pField;
    };

    const auto *pSpeed = fnAddInteger( "Speed", Initial.iSpeed );
    const auto *pYawSpeed = fnAddInteger( "Yaw speed", Initial.iYawSpeed );
    const auto *pWait = fnAddInteger( "Wait", Initial.iWait );
    auto pRetrigger = new QCheckBox( "Wait for retrigger", &Dialog );
    pRetrigger->setChecked( Initial.bWaitForRetrigger );
    pLayout->addRow( pRetrigger );

    auto pButtons = new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &Dialog );
    pLayout->addRow( pButtons );
    QObject::connect( pButtons, &QDialogButtonBox::accepted, &Dialog, &QDialog::accept );
    QObject::connect( pButtons, &QDialogButtonBox::rejected, &Dialog, &QDialog::reject );

    if ( Dialog.exec() != QDialog::Accepted )
        return {};

    if ( pName->text() != strOriginalName )
        Initial.strName = pName->text().trimmed().toStdString();

    return MapPathNodeSettings_t{ std::move( Initial.strName ), pSpeed->value(), pYawSpeed->value(), pWait->value(),
                                  pRetrigger->isChecked() };
}

void AddCordonBox( GeometryOverlay_t &Overlay, Bounds_t Box, Vec3 vecColor, bool bEditing )
{
    const auto fnCorner = [&]( int iMask )
    {
        return Vec3{ iMask & 1 ? Box.vecMaxs.dblX : Box.vecMins.dblX, iMask & 2 ? Box.vecMaxs.dblY : Box.vecMins.dblY,
                     iMask & 4 ? Box.vecMaxs.dblZ : Box.vecMins.dblZ };
    };

    for ( int iLoopIndex = 0; iLoopIndex < 8; ++iLoopIndex )
    {
        if ( bEditing )
            Overlay.Handles.push_back( { fnCorner( iLoopIndex ), vecColor } );

        for ( const int iAxis : { 1, 2, 4 } )
            if ( !( iLoopIndex & iAxis ) )
            {
                Overlay.Lines.push_back( { fnCorner( iLoopIndex ), fnCorner( iLoopIndex | iAxis ), vecColor } );

                if ( bEditing )
                    Overlay.Handles.push_back( { ( fnCorner( iLoopIndex ) + fnCorner( iLoopIndex | iAxis ) ) * 0.5, vecColor } );
            }
    }
}

}

void CMainWindow::InitializeAnnotationCommands( QMenu *pMapMenu, QMenu *pViewMenu, QMenu *pAdditional )
{
    auto pPaths = pAdditional->addMenu( "Paths" );
    const auto fnPath = [&]( const QString &strName, PathCommand Command, const QString &strTip )
    {
        auto pAction = MapAction( pPaths, strName, {}, [this, Command]( CMapWindow &Window )
                                  {
                                      EditPathChain( *this, Window, Command );
                                  } );
        pAction->setData( Command == PathCommand::Merge ? 2 : 1 );
        pAction->setStatusTip( strTip );
        m_PathActions.append( pAction );
    };
    fnPath( tr( "Select Path" ), PathCommand::Select, tr( "Select all visible nodes connected to this node." ) );
    fnPath( tr( "Reverse Path" ), PathCommand::Reverse, tr( "Reverse the target links along this path. Nodes stay in place." ) );
    fnPath( tr( "Split Path..." ), PathCommand::Split, tr( "Disconnect the selected node from the next node." ) );
    fnPath( tr( "Merge Paths..." ), PathCommand::Merge, tr( "Link two free endpoints without removing either node." ) );
    pPaths->addSeparator();
    m_pBevelPath = MapAction( pPaths, "Bevel Path Corner...", {}, [this]( CMapWindow &Window )
                              {
                                  EditPathCorner( Window );
                              } );
    MapAction( pPaths, "Draw Curve...", {}, [this]( CMapWindow &Window )
               {
                   EditPathCorner( Window, true );
               } );
    MapAction( pPaths, "Train Playback...", {}, [this]( CMapWindow &Window )
               {
                   PreviewTrain( Window );
               } );
    m_pTrackCamera = MapAction( pPaths, "Camera Preview...", {}, [this]( CMapWindow &Window )
                                {
                                    PreviewTrain( Window, true );
                                } );
    pPaths->addSeparator();

    auto pEditLegacy = MapAction( pPaths, "Edit Legacy Path Nodes", {}, [this]( CMapWindow &Window )
                                  {
                                      SetMapTool( Window, ViewTool::Path );
                                  } );

    auto pConvertLegacy = MapAction( pPaths, "Convert Legacy Paths to Entities", {}, [this]( CMapWindow &Window )
                                     {
                                         const auto pMap = Window.Map();
                                         const auto &SourceValue = pMap->Document.Metadata();

                                         if ( !SourceValue.RMF || SourceValue.RMF->Paths.empty() )
                                             return;

                                         std::vector<const MapEntity_t *> Ordinary;

                                         for ( const auto &[ID, pEntity] : pMap->Document.Entities() )
                                             Ordinary.push_back( pEntity );

                                         auto Expanded = ExpandMapPaths( SourceValue.RMF->Paths, Ordinary, SourceValue.WorldProperties );

                                         if ( const auto *pError = std::get_if<MapPathExportError_t>( &Expanded ) )
                                         {
                                             statusBar()->showMessage( QString::fromStdString( pError->strMessage ), 6000 );

                                             return;
                                         }

                                         auto Metadata = MetadataWithLooseBrushes( pMap->Document );

                                         for ( auto &Node : std::get<std::vector<MapEntity_t>>( Expanded ) )
                                             Metadata.Objects.push_back( { std::move( Node ) } );

                                         Metadata.RMF->Paths.clear();

                                         auto Edit = pMap->Document.BeginEdit();
                                         Edit.SetMetadata( std::move( Metadata ) );

                                         if ( const auto ResultValue = pMap->Document.Commit( Edit ) )
                                         {
                                             pMap->Annotations.SelectedPath.reset();
                                             pMap->Annotations.SelectedNode.reset();
                                             SetMapTool( Window, ViewTool::Selection );
                                             RefreshDocument( pMap->Document, *ResultValue );
                                         }
                                     } );

    MapAction( pPaths, "Path Settings...", {}, [this]( CMapWindow &Window )
               {
                   EditMapPath( Window );
               } );

    MapAction( pPaths, "Node Properties...", {}, [this]( CMapWindow &Window )
               {
                   EditMapPathNode( Window );
               } );

    MapAction( pPaths, "Rename Selected Node...", {}, [this]( CMapWindow &Window )
               {
                   const auto pMap = Window.Map();
                   const auto Path = pMap->Annotations.SelectedPath;
                   const auto Node = pMap->Annotations.SelectedNode;
                   const auto *pSelected = SelectedPathNode( *pMap );

                   if ( !pSelected )
                   {
                       statusBar()->showMessage( "Select a path node in an orthographic view.", 5000 );

                       return;
                   }

                   const auto strCurrentName = QString::fromStdString( MapPathNodeSettings( *pSelected ).strName );
                   const auto Version = pMap->Document.Version();
                   bool bAccepted = false;
                   const auto strName = QInputDialog::getText( this, "Rename Selected Node", "Name (blank uses the generated name)",
                                                               QLineEdit::Normal, strCurrentName, &bAccepted )
                                            .trimmed();

                   if ( !bAccepted || pMap->Document.Version() != Version || strName == strCurrentName )
                       return;

                   if ( auto ResultValue = SetMapPathNodeName( pMap->Document, *Path, *Node, strName.toStdString() ) )
                       RefreshDocument( pMap->Document, *ResultValue );
                   else
                       statusBar()->showMessage( "The node name could not be applied.", 5000 );
               } );

    auto *pDeletePath = MapAction( pPaths, "Delete Path", {}, [this]( CMapWindow &Window )
                                   {
                                       auto &M = *Window.Map();

                                       if ( M.Annotations.SelectedPath )
                                       {
                                           if ( auto ResultValue = RemoveMapPath( M.Document, *M.Annotations.SelectedPath ) )
                                           {
                                               M.Annotations.SelectedPath.reset();
                                               M.Annotations.SelectedNode.reset();
                                               RefreshDocument( M.Document, *ResultValue );
                                           }
                                       }
                                   } );

    connect( pPaths, &QMenu::aboutToShow, this, [this, pEditLegacy, pConvertLegacy, pDeletePath]
             {
                 const auto *pWindow = CurrentMapWindow();
                 const auto *pDocument = pWindow ? &pWindow->Map()->Document : nullptr;
                 const bool bAvailable = pDocument && pDocument->Metadata().RMF && !pDocument->Metadata().RMF->Paths.empty();
                 pEditLegacy->setEnabled( bAvailable );
                 pConvertLegacy->setEnabled( bAvailable );
                 pDeletePath->setEnabled( bAvailable && pWindow->Map()->Annotations.SelectedPath &&
                                          *pWindow->Map()->Annotations.SelectedPath < pDocument->Metadata().RMF->Paths.size() );
             } );

    InitializeBackgroundCommands( pViewMenu );
    MapAction( pViewMenu, tr( "Go to Coordinates..." ), {}, [this]( CMapWindow &Window )
               {
                   const auto pMap = Window.Map();
                   QDialog Dialog( this );
                   Dialog.setWindowTitle( tr( "Go to Coordinates" ) );
                   QFormLayout Layout( &Dialog );
                   QLineEdit X, Y, Z;
                   X.setPlaceholderText( tr( "X or paste X Y Z" ) );
                   Layout.addRow( "X", &X );
                   Layout.addRow( "Y", &Y );
                   Layout.addRow( "Z", &Z );
                   QDialogButtonBox Buttons( QDialogButtonBox::Ok | QDialogButtonBox::Cancel );
                   Layout.addRow( &Buttons );
                   connect( &Buttons, &QDialogButtonBox::accepted, &Dialog, &QDialog::accept );
                   connect( &Buttons, &QDialogButtonBox::rejected, &Dialog, &QDialog::reject );

                   QVector3D vecPoint;
                   const auto fnValidate = [&]
                   {
                       int iAxis = 0;

                       for ( auto pField : { &X, &Y, &Z } )
                       {
                           bool bValid;
                           const float flCoordinate = pField->text().toFloat( &bValid );

                           if ( !bValid || !std::isfinite( flCoordinate ) )
                               return false;

                           vecPoint[iAxis++] = flCoordinate;
                       }

                       return true;
                   };

                   Buttons.button( QDialogButtonBox::Ok )->setEnabled( false );

                   for ( auto pField : { &X, &Y, &Z } )
                   {
                       connect( pField, &QLineEdit::textChanged, &Dialog, [&]
                                {
                                    Buttons.button( QDialogButtonBox::Ok )->setEnabled( fnValidate() );
                                } );
                       connect( pField, &QLineEdit::textEdited, &Dialog, [&]( QString strText )
                                {
                                    strText = strText.trimmed();

                                    if ( strText.startsWith( '(' ) && strText.endsWith( ')' ) )
                                        strText = strText.mid( 1, strText.size() - 2 ).trimmed();

                                    const auto Parts = strText.contains( ',' ) ? strText.split( ',' ) : strText.split( QRegularExpression( "\\s+" ) );

                                    if ( Parts.size() != 3 )
                                        return;

                                    X.setText( Parts[0].trimmed() );
                                    Y.setText( Parts[1].trimmed() );
                                    Z.setText( Parts[2].trimmed() );
                                } );
                   }

                   if ( Dialog.exec() == QDialog::Accepted && fnValidate() )
                       for ( auto pPeer : Windows( pMap.get() ) )
                           pPeer->Views()->CenterOrthographic( vecPoint );
               } );

    InitializeCompilerOverlays( pMapMenu );
    MapAction( pMapMenu, "Load Pointfile...", {}, [this]( CMapWindow &Window )
               {
                   OpenPointfile( Window );
               } );

    MapAction( pMapMenu, "Unload Pointfile", {}, [this]( CMapWindow &Window )
               {
                   auto &Map = *Window.Map();
                   Map.Annotations.LeakPoints.clear();
                   Map.Annotations.iLeakPointIndex = 0;
                   UpdateAnnotationViews( Map );
               } );

    m_pCordonEnabled = MapAction( pAdditional, "Enable Cordon", {}, [this]( CMapWindow &Window )
                                  {
                                      auto &State = Window.Map()->Annotations;

                                      if ( State.Cordon )
                                      {
                                          State.bCordonEnabled = !State.bCordonEnabled;
                                          SetVisibility( *Window.Map() );
                                          UpdatePointEntities( *Window.Map() );
                                      }

                                      UpdateAnnotationViews( *Window.Map() );
                                  } );

    m_pCordonEnabled->setCheckable( true );
    MapAction( pAdditional, "Cordon Seal Material...", {}, [this]( CMapWindow &Window )
               {
                   const auto pM = Window.Map();
                   bool bAccepted = false;
                   const auto strName = QInputDialog::getText( this, "Cordon Seal Material", "Material", QLineEdit::Normal,
                                                               pM->Annotations.strCordonMaterial, &bAccepted )
                                            .trimmed();

                   if ( bAccepted && !strName.isEmpty() )
                       pM->Annotations.strCordonMaterial = strName;
               } );

    auto fnToggle = [this, pViewMenu]( const char *pszLabel, bool MapAnnotations_t::*pValue )
    {
        auto pAction = MapAction( pViewMenu, pszLabel, {}, [this, pValue]( CMapWindow &Window )
                                  {
                                      auto &M = *Window.Map();
                                      M.Annotations.*pValue = !( M.Annotations.*pValue );

                                      if ( pValue == &MapAnnotations_t::bUnknownVisible )
                                          SetVisibility( M );

                                      UpdatePointEntities( M );
                                      UpdateAnnotationViews( M );
                                  } );

        pAction->setCheckable( true );

        return pAction;
    };

    m_pShowConnections = fnToggle( "Show Connections", &MapAnnotations_t::bConnectionsVisible );
    m_pManagerConnections = fnToggle( "Show multi_manager Connections", &MapAnnotations_t::bManagerConnectionsVisible );
    m_pHideItems = fnToggle( "Hide Items", &MapAnnotations_t::bPointsVisible );
    m_pHideUnknown = fnToggle( "Hide Unknown Entities", &MapAnnotations_t::bUnknownVisible );
    m_pHidePaths = fnToggle( "Hide Paths", &MapAnnotations_t::bPathsVisible );
}

void CMainWindow::UpdateAnnotationActions( const OpenMap_t &Map )
{
    const auto &Annotations = Map.Annotations;
    m_pCordonEnabled->setEnabled( Annotations.Cordon.has_value() );
    m_pCordonEnabled->setChecked( Annotations.bCordonEnabled );
    m_pHideItems->setChecked( !Annotations.bPointsVisible );
    m_pHideUnknown->setChecked( !Annotations.bUnknownVisible );
    m_pHidePaths->setChecked( !Annotations.bPathsVisible );
    m_pShowConnections->setChecked( Annotations.bConnectionsVisible );
    m_pManagerConnections->setChecked( Annotations.bManagerConnectionsVisible );
}

void CMainWindow::OpenPointfile( CMapWindow &Window )
{
    const auto pMap = Window.Map();
    auto strSuggestedPath = pMap->Annotations.strPointfilePath;

    if ( !QFileInfo( strSuggestedPath ).isFile() && !pMap->strFilePath.isEmpty() )
    {
        const QFileInfo MapFile( pMap->strFilePath );
        const auto Siblings = BuildPointfiles( MapFile.dir().filePath( MapFile.completeBaseName() ) );
        strSuggestedPath = Siblings.value( 0, MapFile.absolutePath() );
    }

    const auto strFilename = QFileDialog::getOpenFileName( this, "Load Pointfile", strSuggestedPath,
                                                           "Pointfiles (*.pts *.lin);;All files (*)" );

    if ( !strFilename.isEmpty() )
    {
        const auto strError = LoadPointfile( *pMap, strFilename );

        if ( !strError.isEmpty() )
            QMessageBox::warning( this, "Load Pointfile", strError );
    }
}

QString CMainWindow::LoadPointfile( OpenMap_t &Map, const QString &strFilename, bool bFromCompile )
{
    QFile File( strFilename );

    if ( !File.open( QIODevice::ReadOnly ) || File.size() > static_cast<qint64>( MAX_POINTFILE_BYTES ) )
    {
        return tr( "The pointfile could not be read within the size limit." );
    }

    const auto BytesValue = File.read( static_cast<qint64>( MAX_POINTFILE_BYTES ) + 1 );

    if ( File.error() != QFileDevice::NoError )
    {
        return File.errorString();
    }

    auto Points = ReadPointfile( std::string_view( BytesValue.constData(), static_cast<std::size_t>( BytesValue.size() ) ) );

    if ( const auto *pError = std::get_if<MapFileError_t>( &Points ) )
    {
        return QString::fromStdString( pError->strMessage );
    }

    auto &Route = std::get<std::vector<Vec3>>( Points );

    if ( std::ranges::any_of( Route, []( Vec3 vecPoint )
                              {
                                  return std::max( { std::abs( vecPoint.dblX ), std::abs( vecPoint.dblY ), std::abs( vecPoint.dblZ ) } ) > std::numeric_limits<float>::max();
                              } ) )
    {
        return tr( "A pointfile coordinate is outside the viewport's numeric range." );
    }

    auto &Annotations = Map.Annotations;
    const QFileInfo FileInfo( File );
    auto strPath = FileInfo.canonicalFilePath();

    if ( strPath.isEmpty() )
        strPath = FileInfo.absoluteFilePath();

    if ( bFromCompile )
    {
        const auto strName = FileInfo.completeBaseName() + "-leak-XXXXXX." + FileInfo.suffix();
        auto pCopy = std::make_unique<QTemporaryFile>( QDir::temp().filePath( strName ) );

        if ( !pCopy->open() || pCopy->write( BytesValue ) != BytesValue.size() || !pCopy->flush() )
        {
            return pCopy->errorString();
        }

        strPath = pCopy->fileName();
        pCopy->close();
        Annotations.pPointfileCopy = std::move( pCopy );
    }
    else if ( Annotations.strPointfilePath != strPath )
    {
        Annotations.pPointfileCopy.reset();
    }

    Annotations.strPointfilePath = strPath;
    Annotations.LeakPoints = std::move( Route );
    Annotations.iLeakPointIndex = 0;
    UpdateAnnotationViews( Map );
    CenterLeakPoint( Map );

    return {};
}

void CMainWindow::CenterLeakPoint( OpenMap_t &Map )
{
    const auto &Annotations = Map.Annotations;
    const auto vecPoint = Annotations.LeakPoints[Annotations.iLeakPointIndex];
    const QVector3D vecCenter( float( vecPoint.dblX ), float( vecPoint.dblY ), float( vecPoint.dblZ ) );

    for ( auto pPeer : Windows( &Map ) )
        pPeer->Views()->CenterOrthographic( vecCenter );
}

void CMainWindow::BeginAnnotationDrag( CMapWindow &Window, Projection ProjectionValue, Vec3 vecPoint, Vec3 vecSnapped, double dblRadius,
                                       Qt::KeyboardModifiers Modifiers )
{
    auto &M = *Window.Map();
    auto &Annotations = M.Annotations;
    const auto strCreate = M.Tool == ViewTool::Cordon ? "drag.newCordon" : M.Tool == ViewTool::Path ? "drag.newPath"
                                                                                                    : "drag.newCamera";
    const bool bCreating = GestureActive( strCreate, Modifiers );
    Annotations.DragValue.reset();
    const auto &RMF = M.Document.Metadata().RMF;

    if ( M.Tool == ViewTool::Cordon )
    {
        Annotations.DragValue = Drag{ Drag::Kind::Cordon, ProjectionValue, vecSnapped, vecSnapped };

        if ( Annotations.Cordon && !bCreating )
            Annotations.DragValue->CordonHandle = CordonHandleAt( *Annotations.Cordon, ProjectionValue, vecPoint, dblRadius );
    }
    else if ( M.Tool == ViewTool::Camera )
    {
        const auto &View = Window.Views()->ActiveState();

        if ( !View.bSnapEnabled )
            vecSnapped = vecPoint;

        if ( bCreating )
        {
            Annotations.DragValue = Drag{ Drag::Kind::NewCamera, ProjectionValue, vecSnapped, vecSnapped };
        }
        else if ( RMF && RMF->Cameras )
        {
            double dblBest = dblRadius * dblRadius;

            for ( std::size_t iLoopIndex = 0; iLoopIndex < RMF->Cameras->Cameras.size(); ++iLoopIndex )
            {
                const auto &Camera = RMF->Cameras->Cameras[iLoopIndex];

                for ( const auto &[KindValue, vecEndpoint] : { std::pair{ Drag::Kind::CameraEye, Camera.vecEye },
                                                               std::pair{ Drag::Kind::CameraTarget, Camera.vecTarget } } )
                {
                    const auto dblDistance = PlanarDistance( View.GridCoordinates( vecPoint ), View.GridCoordinates( vecEndpoint ), ProjectionValue );

                    if ( dblDistance < dblBest && ( !Annotations.ActiveCordon() ||
                                                    TouchesCordon( { vecEndpoint, vecEndpoint }, *Annotations.Cordon ) ) )
                    {
                        dblBest = dblDistance;
                        Annotations.DragValue = Drag{ KindValue, ProjectionValue, vecEndpoint, vecEndpoint, iLoopIndex };
                    }
                }
            }
        }

        if ( !Annotations.DragValue )
        {
            // Peter: Move only in the two axes shown by this pane. Keep the camera's depth.
            const auto Position = CurrentCamera( Window ).vecPosition;
            const Vec3 vecEye{ Position.x(), Position.y(), Position.z() };
            const auto vecStart = vecEye + View.PlanarTranslation( vecSnapped - vecEye, vecEye, false );
            Annotations.DragValue = Drag{ Drag::Kind::PlaceCamera, ProjectionValue, vecStart, vecStart };
        }
    }
    else if ( M.Tool == ViewTool::Path )
    {
        if ( bCreating )
        {
            Annotations.DragValue = Drag{ Drag::Kind::NewPath, ProjectionValue, vecSnapped, vecSnapped };
        }
        else if ( RMF )
        {
            const bool bInserting = GestureActive( "drag.insert", Modifiers );

            if ( const auto HitValue = NearestPathNode( *RMF, ProjectionValue, vecPoint, dblRadius, Annotations.ActiveCordon() ) )
            {
                const auto &Node = *HitValue->pNode;
                Annotations.SelectedPath = HitValue->iPath;
                Annotations.SelectedNode = Node.iIndex;
                Annotations.DragValue = Drag{ bInserting ? Drag::Kind::InsertNode : Drag::Kind::PathNode, ProjectionValue,
                                              Node.vecPosition, Node.vecPosition, HitValue->iPath, Node.iIndex };
            }
        }
    }

    if ( Annotations.DragValue )
        Annotations.DragValue->Base = M.Document.Version();

    UpdateAnnotationViews( M );
}

void CMainWindow::MoveAnnotationDrag( CMapWindow &Window, Vec3 vecPoint, bool bSnap )
{
    auto &Map = *Window.Map();

    if ( auto &DragValue = Map.Annotations.DragValue )
    {
        if ( DragValue->Base != Map.Document.Version() )
        {
            CancelAnnotationDrag( Map );

            return;
        }

        if ( DragValue->KindValue == Drag::Kind::PointRadius )
        {
            DragValue->Radius = DragRadius( *DragValue, Window.Views()->ActiveState(), vecPoint, bSnap );
            UpdatePointEntities( Map );

            return;
        }

        DragValue->vecCurrent = DragPosition( *DragValue, Window.Views()->ActiveState(), vecPoint, bSnap );

        if ( DragValue->KindValue == Drag::Kind::PointMove )
        {
            if ( DragValue->bGroupMove && !Map.Editing.GetSelection().empty() )
                Map.Editing.PreviewGroupTranslation( DragValue->vecCurrent - DragValue->vecStart );
            else
                UpdatePointEntities( Map );
        }
        else
        {
            UpdateAnnotationViews( Map );
        }
    }
}

void CMainWindow::EndAnnotationDrag( CMapWindow &Window, Vec3 vecPoint, bool bMoved, bool bSnap )
{
    const auto pM = Window.Map();
    auto &Annotations = pM->Annotations;

    if ( !Annotations.DragValue )
        return;

    auto DragValue = *Annotations.DragValue;
    Annotations.DragValue.reset();

    if ( DragValue.Base != pM->Document.Version() )
    {
        UpdateAnnotationViews( *pM );

        return;
    }

    if ( DragValue.KindValue == Drag::Kind::PointRadius && bMoved )
        DragValue.Radius = DragRadius( DragValue, Window.Views()->ActiveState(), vecPoint, bSnap );
    else
        vecPoint = bMoved ? DragPosition( DragValue, Window.Views()->ActiveState(), vecPoint, bSnap ) : DragValue.vecStart;

    DragValue.vecCurrent = vecPoint;
    auto &Doc = pM->Document;
    const auto &RMF = Doc.Metadata().RMF;
    optional<EditResult> ResultValue;
    bool bUseCamera = false;

    switch ( DragValue.KindValue )
    {
    case Drag::Kind::PlaceCamera:
    {
        auto Pose = CurrentCamera( Window );
        const auto vecEye = DragValue.vecStart;

        if ( vecPoint != vecEye )
            Pose = MapViews::CameraPose( vecEye, vecPoint - vecEye );
        else
            Pose.vecPosition = { float( vecEye.dblX ), float( vecEye.dblY ), float( vecEye.dblZ ) };

        for ( auto pPeer : Windows( pM.get() ) )
            pPeer->Views()->ShowCameraPose( Pose );

        break;
    }
    case Drag::Kind::NewCamera:
        if ( DragValue.vecStart != vecPoint )
        {
            ResultValue = AddMapCamera( Doc, DragValue.vecStart, vecPoint );
            bUseCamera = ResultValue.has_value();
        }

        break;
    case Drag::Kind::CameraEye:
    case Drag::Kind::CameraTarget:
        if ( DragValue.vecStart == vecPoint )
        {
            ResultValue = ActivateMapCamera( Doc, DragValue.iObject );
            bUseCamera = true;
        }
        else
        {
            ResultValue = MoveMapCameraEndpoint( Doc, DragValue.iObject,
                                                 DragValue.KindValue == Drag::Kind::CameraEye ? MapCameraEndpoint::Eye : MapCameraEndpoint::Target, vecPoint );
            bUseCamera = ResultValue.has_value();
        }

        break;
    case Drag::Kind::NewPath:
        if ( DragValue.vecStart != vecPoint )
        {
            const auto iIndex = RMF ? RMF->Paths.size() : 0;
            auto nNumber = iIndex + 1;
            auto fnName = [&]
            {
                return QStringLiteral( "path_%1" ).arg( nNumber ).toStdString();
            };

            if ( RMF )
                while ( std::ranges::any_of( RMF->Paths, [&]( const MapPath_t &Path )
                                             {
                                                 return Path.strName == fnName();
                                             } ) )
                    ++nNumber;

            const auto Settings = PathSettings( *this, { fnName(), "path_corner",
                                                         MapPathTopology::OneWay } );

            if ( Settings && !Windows( pM.get() ).isEmpty() )
            {
                ResultValue = AddMapPath( Doc, *Settings, DragValue.vecStart, vecPoint );

                if ( ResultValue )
                {
                    Annotations.SelectedPath = iIndex;
                    Annotations.SelectedNode = Doc.Metadata().RMF->Paths[iIndex].Nodes.front().iIndex;
                }
                else
                {
                    statusBar()->showMessage( "The path settings could not be applied.", 5000 );
                }
            }
        }

        break;
    case Drag::Kind::PathNode:
        if ( DragValue.vecStart != vecPoint )
            ResultValue = MoveMapPathNode( Doc, DragValue.iObject, DragValue.iNode, vecPoint );

        break;
    case Drag::Kind::InsertNode:
        if ( DragValue.vecStart != vecPoint )
            ResultValue = InsertMapPathNode( Doc, DragValue.iObject, DragValue.iNode, vecPoint );

        break;
    case Drag::Kind::PointRadius:
    {
        const auto *pEntity = Doc.FindEntity( DragValue.Entity );

        if ( bMoved && DragValue.Radius && pEntity && pEntity->IsPoint() && *DragValue.Radius != EntityNumber( *pEntity, "radius", 0 ) )
        {
            auto Replacement = *pEntity;
            AssignEntityProperty( Replacement, "radius", QString::number( *DragValue.Radius, 'f', 0 ).toStdString() );
            ResultValue = ReplaceEntity( Doc, DragValue.Entity, std::move( Replacement ) );
        }

        if ( !ResultValue )
            UpdatePointEntities( *pM );

        break;
    }
    case Drag::Kind::PointMove:
        if ( DragValue.bGroupMove || DragValue.bClone )
        {
            if ( !pM->Editing.GetSelection().empty() )
                pM->Editing.PreviewGroupTranslation( {} );

            if ( DragValue.vecStart != vecPoint && pM->Editing.TransformSelection( BrushTransform_t::Translation( vecPoint - DragValue.vecStart ),
                                                                                   DragValue.bClone, Window.Views()->ActiveState().Preferences.bKeepGroupWhenCloning ) )
                return;

            UpdatePointEntities( *pM );

            break;
        }

        if ( DragValue.vecStart != vecPoint )
            ResultValue = MovePointEntity( Doc, DragValue.Entity, vecPoint );

        if ( !ResultValue )
            UpdatePointEntities( *pM );

        break;
    case Drag::Kind::Cordon:
    {
        const auto Bounds = CordonBounds( Annotations, DragValue );

        if ( bMoved && Bounds.vecMins.dblX < Bounds.vecMaxs.dblX && Bounds.vecMins.dblY < Bounds.vecMaxs.dblY && Bounds.vecMins.dblZ < Bounds.vecMaxs.dblZ )
        {
            Annotations.Cordon = Bounds;

            if ( Annotations.bCordonEnabled )
            {
                SetVisibility( *pM );
                UpdatePointEntities( *pM );
            }
        }

        UpdateAnnotationActions( *pM );

        break;
    }
    }

    if ( ResultValue )
        RefreshDocument( Doc, *ResultValue );
    else
        UpdateAnnotationViews( *pM );

    if ( bUseCamera )
        ShowActiveMapCamera( *pM );
}

void CMainWindow::CancelAnnotationDrag( OpenMap_t &Map )
{
    if ( Map.Annotations.DragValue )
    {
        const bool bMovingPoint = Map.Annotations.DragValue->KindValue == Drag::Kind::PointMove;
        const bool bRadius = Map.Annotations.DragValue->KindValue == Drag::Kind::PointRadius;
        const bool bGroupMove = Map.Annotations.DragValue->bGroupMove;
        Map.Annotations.DragValue.reset();

        if ( bMovingPoint && bGroupMove && !Map.Editing.GetSelection().empty() )
            Map.Editing.PreviewGroupTranslation( {} );
        else if ( bMovingPoint || bRadius )
            UpdatePointEntities( Map );
        else
            UpdateAnnotationViews( Map );
    }
}

void CMainWindow::EditMapPath( CMapWindow &Window )
{
    const auto pM = Window.Map();
    const auto &RMF = pM->Document.Metadata().RMF;
    const auto IndexValue = pM->Annotations.SelectedPath;

    if ( !RMF || !IndexValue || *IndexValue >= RMF->Paths.size() )
    {
        statusBar()->showMessage( "Select a path node in an orthographic view.", 5000 );

        return;
    }

    const auto &Path = RMF->Paths[*IndexValue];
    const auto Version = pM->Document.Version();

    if ( auto Settings = PathSettings( *this, { Path.strName, Path.strClassName, static_cast<MapPathTopology>( Path.iType ) } ) )
    {
        if ( pM->Document.Version() != Version )
            return;

        if ( auto ResultValue = SetMapPathSettings( pM->Document, *IndexValue, *Settings ) )
            RefreshDocument( pM->Document, *ResultValue );
    }
}

void CMainWindow::EditMapPathNode( CMapWindow &Window )
{
    const auto pMap = Window.Map();
    const auto Path = pMap->Annotations.SelectedPath;
    const auto Node = pMap->Annotations.SelectedNode;
    const auto *pSelected = SelectedPathNode( *pMap );

    if ( !pSelected )
    {
        statusBar()->showMessage( "Select a path node in an orthographic view.", 5000 );

        return;
    }

    const auto Version = pMap->Document.Version();
    const auto Initial = MapPathNodeSettings( *pSelected );
    const auto Updated = PathNodeSettings( *this, Initial );

    if ( !Updated || *Updated == Initial || pMap->Document.Version() != Version )
        return;

    if ( auto ResultValue = SetMapPathNodeSettings( pMap->Document, *Path, *Node, *Updated ) )
        RefreshDocument( pMap->Document, *ResultValue );
    else
        statusBar()->showMessage( "The node properties could not be applied.", 5000 );
}

void CMainWindow::ShowPathContext( CMapWindow &Window, Projection ProjectionValue, Vec3 vecPoint, double dblRadius, QPoint Position )
{
    auto &Map = *Window.Map();
    const auto &RMF = Map.Document.Metadata().RMF;

    if ( !RMF || !Map.Annotations.bPathsVisible )
        return;

    const auto HitValue = NearestPathNode( *RMF, ProjectionValue, vecPoint, dblRadius, Map.Annotations.ActiveCordon() );

    if ( !HitValue )
        return;

    Map.Annotations.SelectedPath = HitValue->iPath;
    Map.Annotations.SelectedNode = HitValue->pNode->iIndex;
    UpdateAnnotationViews( Map );

    auto pMenu = new QMenu( &Window );
    pMenu->setAttribute( Qt::WA_DeleteOnClose );
    pMenu->addAction( "Properties...", &Window, [this, &Window]
                      {
                          EditMapPathNode( Window );
                      } );

    pMenu->addAction( "Path Properties...", &Window, [this, &Window]
                      {
                          EditMapPath( Window );
                      } );

    pMenu->popup( Position );
}

void CMainWindow::ShowActiveMapCamera( OpenMap_t &Map, bool bForce )
{
    const auto &RMF = Map.Document.Metadata().RMF;
    optional<MapCamera_t> Camera;

    if ( RMF && RMF->Cameras && RMF->Cameras->iActive >= 0 &&
         static_cast<std::size_t>( RMF->Cameras->iActive ) < RMF->Cameras->Cameras.size() )
        Camera = RMF->Cameras->Cameras[static_cast<std::size_t>( RMF->Cameras->iActive )];

    if ( !bForce && Camera == Map.Annotations.LastCamera )
        return;

    Map.Annotations.LastCamera = Camera;

    if ( Camera )
        for ( auto pPeer : Windows( &Map ) )
            pPeer->Views()->ShowSavedCamera( *Camera );
}

void CMainWindow::AnnotationKey( CMapWindow &Window, int iKey )
{
    auto &M = *Window.Map();

    if ( iKey == Qt::Key_Home || iKey == Qt::Key_End )
    {
        auto &Annotations = M.Annotations;
        const auto nCount = Annotations.LeakPoints.size();

        if ( nCount )
        {
            const auto iOffset = iKey == Qt::Key_End ? 1 : nCount - 1;
            Annotations.iLeakPointIndex = ( Annotations.iLeakPointIndex + iOffset ) % nCount;
            CenterLeakPoint( M );
        }

        return;
    }

    auto &RMF = M.Document.Metadata().RMF;

    if ( !RMF )
        return;

    optional<EditResult> ResultValue;

    if ( M.Tool == ViewTool::Camera && RMF->Cameras && !RMF->Cameras->Cameras.empty() )
    {
        const auto nCount = static_cast<std::int32_t>( RMF->Cameras->Cameras.size() );
        const auto iActive = RMF->Cameras->iActive;

        if ( iKey == Qt::Key_Delete )
        {
            if ( iActive >= 0 )
                ResultValue = RemoveMapCamera( M.Document, static_cast<std::size_t>( iActive ) );
        }
        else
        {
            const int iDirection = iKey == Qt::Key_PageUp ? 1 : -1;
            const auto iNext = iActive < 0 ? ( iDirection > 0 ? 0 : nCount - 1 ) : ( iActive + nCount + iDirection ) % nCount;
            ResultValue = ActivateMapCamera( M.Document, static_cast<std::size_t>( iNext ) );
        }

        ShowActiveMapCamera( M );
    }
    else if ( M.Tool == ViewTool::Path && iKey == Qt::Key_Delete && M.Annotations.SelectedPath && M.Annotations.SelectedNode )
    {
        ResultValue = RemoveMapPathNode( M.Document, *M.Annotations.SelectedPath, *M.Annotations.SelectedNode );

        if ( ResultValue )
            M.Annotations.SelectedNode.reset();
    }

    if ( ResultValue )
        RefreshDocument( M.Document, *ResultValue );
}

void CMainWindow::UpdateAnnotationViews( OpenMap_t &Map )
{
    auto &Annotations = Map.Annotations;
    const auto &RMF = Map.Document.Metadata().RMF;
    auto pGraph = std::make_shared<GeometryOverlay_t>();

    for ( const auto &Item : RetainedMapRecords( Map.Document.Metadata(), Map.RevealedVISGroups ) )
    {
        if ( !Item.bHidden && pGraph->Lines.size() < 200000 )
            DrawRetainedBrush( *Item.pRecord, Map.Annotations.SelectedSource == Item.Location.nIdentity, pGraph.get() );
    }

    if ( RMF && RMF->Cameras && Map.Tool == ViewTool::Camera )
    {
        for ( std::size_t iLoopIndex = 0; iLoopIndex < RMF->Cameras->Cameras.size(); ++iLoopIndex )
        {
            auto Camera = RMF->Cameras->Cameras[iLoopIndex];

            if ( Annotations.DragValue && Annotations.DragValue->iObject == iLoopIndex )
            {
                const auto &DragValue = *Annotations.DragValue;

                if ( DragValue.KindValue == Drag::Kind::CameraEye )
                    Camera.vecEye = DragValue.vecCurrent;
                else if ( DragValue.KindValue == Drag::Kind::CameraTarget )
                    Camera.vecTarget = DragValue.vecCurrent;
            }

            const auto vecColor = RMF->Cameras->iActive == static_cast<std::int32_t>( iLoopIndex ) ? ACTIVE_MARK : CAMERA_LINE;
            pGraph->Lines.push_back( { Camera.vecEye, Camera.vecTarget, vecColor } );
            pGraph->Handles.push_back( { Camera.vecEye, vecColor } );
            pGraph->Handles.push_back( { Camera.vecTarget, vecColor, true } );
        }
    }

    if ( RMF && Annotations.bPathsVisible )
    {
        for ( std::size_t iLoopIndex = 0; iLoopIndex < RMF->Paths.size(); ++iLoopIndex )
        {
            const auto &Path = RMF->Paths[iLoopIndex];
            optional<Vec3> First;
            optional<Vec3> Last;

            for ( const auto &Node : Path.Nodes )
            {
                auto vecPoint = Node.vecPosition;

                if ( Annotations.DragValue && Annotations.DragValue->KindValue == Drag::Kind::PathNode &&
                     Annotations.DragValue->iObject == iLoopIndex && Annotations.DragValue->iNode == Node.iIndex )
                    vecPoint = Annotations.DragValue->vecCurrent;

                pGraph->Handles.push_back( { vecPoint, !First || ( iLoopIndex == Annotations.SelectedPath && Node.iIndex == Annotations.SelectedNode ) ? ACTIVE_MARK : PATH_LINE, First.has_value() } );

                if ( Last )
                    pGraph->Lines.push_back( { *Last, vecPoint, PATH_LINE } );
                else
                    First = vecPoint;

                Last = vecPoint;
            }

            if ( First && Last && Path.iType == static_cast<int>( MapPathTopology::Circular ) )
                pGraph->Lines.push_back( { *Last, *First, PATH_LINE } );
        }
    }

    if ( Annotations.DragValue )
    {
        const auto &DragValue = *Annotations.DragValue;

        const bool bCamera = DragValue.KindValue == Drag::Kind::PlaceCamera || DragValue.KindValue == Drag::Kind::NewCamera;

        if ( bCamera || DragValue.KindValue == Drag::Kind::NewPath || DragValue.KindValue == Drag::Kind::InsertNode )
            pGraph->Lines.push_back( { DragValue.vecStart, DragValue.vecCurrent, ACTIVE_MARK } );

        if ( bCamera )
        {
            pGraph->Handles.push_back( { DragValue.vecStart, ACTIVE_MARK } );
            pGraph->Handles.push_back( { DragValue.vecCurrent, ACTIVE_MARK, true } );
        }
    }

    const auto &Route = Annotations.LeakPoints;
    const auto fnLength = [&]( std::size_t iLoopIndex )
    {
        const auto vecD = Route[iLoopIndex] - Route[iLoopIndex - 1];

        return std::hypot( vecD.dblX, vecD.dblY, vecD.dblZ );
    };

    double dblTotal = 0;

    for ( std::size_t iLoopIndex = 1; iLoopIndex < Route.size(); ++iLoopIndex )
        dblTotal += fnLength( iLoopIndex );

    const auto &Colors = m_Options.Views.Colors;
    auto vecColor = Colors.RGB( ViewColors_t::Pointfile, { 0, 0, 1 } );
    double dblDistance = 0;

    for ( std::size_t iLoopIndex = 1; iLoopIndex < Route.size(); ++iLoopIndex )
    {
        dblDistance += fnLength( iLoopIndex );
        const double dblFraction = dblDistance / dblTotal;
        const auto vecNext = Colors.RGB( ViewColors_t::Pointfile, { dblFraction, 0, 1 - dblFraction } );
        pGraph->Lines.push_back( { Route[iLoopIndex - 1], Route[iLoopIndex], vecColor, vecNext, true } );
        vecColor = vecNext;
    }

    auto pCordon = std::make_shared<GeometryOverlay_t>();
    auto Region = Annotations.Cordon;

    if ( Annotations.DragValue && Annotations.DragValue->KindValue == Drag::Kind::Cordon )
        Region = CordonBounds( Annotations, *Annotations.DragValue );

    if ( Region && ( Annotations.bCordonEnabled || Map.Tool == ViewTool::Cordon ) )
        AddCordonBox( *pCordon, *Region, Annotations.bCordonEnabled ? Vec3{ 0.88, 0.45, 0.94 } : Vec3{ 0.65, 0.59, 0.75 },
                      Map.Tool == ViewTool::Cordon );

    if ( Annotations.bCordonEnabled && Annotations.Cordon )
    {
        pGraph->PrimitiveTriangles.clear();
        std::erase_if( pGraph->Lines, [&]( const GeometryLine_t &Line )
                       {
                           return !TouchesCordon( Line.vecStart, Line.vecEnd, *Annotations.Cordon );
                       } );

        std::erase_if( pGraph->Handles, [&]( const GeometryHandle_t &Handle )
                       {
                           return !TouchesCordon( { Handle.vecPosition, Handle.vecPosition }, *Annotations.Cordon );
                       } );
    }

    Annotations.pOrthographic = pGraph->Lines.empty() && pGraph->Handles.empty() ? nullptr : std::move( pGraph );
    Annotations.pCordonOverlay = pCordon->Lines.empty() ? nullptr : std::move( pCordon );

    for ( auto pPeer : Windows( &Map ) )
        pPeer->Views()->SetAnnotations( Annotations.pOrthographic, Annotations.pCordonOverlay, !Annotations.LeakPoints.empty(), Annotations.pHull, Annotations.pPortals, Annotations.Backgrounds );
}

}
