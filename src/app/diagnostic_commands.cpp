#include "control_sizes.h"
#include "brush_repair.h"
#include <cmath>
#include "main_window.h"
#include "compile_staging.h"

#include "core/entity_editing.h"
#include "io/map_file.h"
#include "map_diagnostics.h"
#include "map_views.h"
#include "map_window.h"

#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QMenu>
#include <QMdiArea>
#include <QPointer>
#include <QSpinBox>
#include <QStatusBar>

#include <algorithm>

namespace claw
{

void CMainWindow::InitializeDiagnosticCommands( QMenu *pMenu )
{
    MapAction( pMenu, "Go to Brush Number...", QKeySequence( "Ctrl+Shift+G" ), [this]( CMapWindow &Window )
               {
                   FindCompilerBrush( Window );
               } );

    MapAction( pMenu, "Show Information", {}, [this]( CMapWindow &Window )
               {
                   ShowMapInformation( *this, MapInformation( Window.Map()->Document, Window.Map()->TextureCatalog ) );
               } );

    MapAction( pMenu, "Entity Report...", {}, [this]( CMapWindow & )
               {
                   RunEntityReport();
               } );

    MapAction( pMenu, "Check for Problems...", QKeySequence( "Alt+P" ), [this]( CMapWindow &Window )
               {
                   RunMapDiagnostics( Window );
               } );
}

void CMainWindow::GoToBrush( ObjectID_t ID )
{
    for ( auto *pWindow : Windows() )
    {
        auto &Map = *pWindow->Map();

        if ( Map.Document.Version().iDocumentID != ID.iDocumentID || !Map.Document.FindBrush( ID ) )
            continue;

        if ( pWindow->isMinimized() )
            pWindow->showNormal();

        m_pArea->setActiveSubWindow( pWindow );
        SetMapSelection( Map, { ID }, {}, true );
        CenterMapSelection( *pWindow );
        CenterCameraSelection( Map );

        if ( Map.Hidden.contains( ID ) )
            statusBar()->showMessage( tr( "The selected brush is hidden. Check VisGroups and visibility filters." ), 6000 );

        return;
    }

    statusBar()->showMessage( tr( "This brush has been removed or its map is closed." ), 5000 );
}

void CMainWindow::CenterMapSelection( CMapWindow &Window )
{
    const auto &Map = *Window.Map();
    auto Bounds = Map.Editing.SelectionBounds();

    for ( const auto ID : Map.PointSelection )
    {
        const auto *pEntity = Map.Document.FindEntity( ID );
        const auto Point = pEntity ? EntityOrigin( *pEntity ) : std::nullopt;

        if ( !Point )
            continue;

        if ( !Bounds )
            Bounds = Bounds_t{ *Point, *Point };
        else
            Bounds->Include( *Point );
    }

    if ( Bounds )
    {
        const auto vecPoint = ( Bounds->vecMins + Bounds->vecMaxs ) * 0.5;

        for ( auto pSibling : Windows( &Map ) )
            pSibling->Views()->CenterOrthographic( { float( vecPoint.dblX ), float( vecPoint.dblY ), float( vecPoint.dblZ ) } );
    }
}

void CMainWindow::RunEntityReport()
{
    if ( !m_pEntityReport )
    {
        m_pEntityReport = new CEntityReport( *this, [this]
                                             {
                                                 UpdateEntityReport( true );
                                             },
                                             [this]( const EntityReportAction_t &Action )
                                             {
                                                 RunReportAction( Action );
                                             } );
        connect( m_pEntityReport, &QDialog::finished, this, [this]
                 {
                     m_pEntityReport = nullptr;
                 } );
    }

    UpdateEntityReport( true );
    m_pEntityReport->showNormal();
    m_pEntityReport->raise();
    m_pEntityReport->activateWindow();
}

void CMainWindow::UpdateEntityReport( bool bForce )
{
    if ( !m_pEntityReport )
        return;

    auto pWindow = CurrentMapWindow();

    if ( !pWindow )
    {
        m_pEntityReport->close();

        return;
    }

    const auto &Map = *pWindow->Map();
    m_pEntityReport->Refresh( Map.Document, Map.Hidden, Map.HiddenPoints, &Map.Annotations, bForce );
}

void CMainWindow::RunReportAction( const EntityReportAction_t &Action )
{
    auto pWindow = CurrentMapWindow();

    if ( !pWindow || Action.Entities.empty() || pWindow->Map()->Document.Version() != Action.Version )
        return;

    const auto pMap = pWindow->Map();
    std::set<ObjectID_t> Solids;
    std::set<EntityId> Points;

    for ( const auto ID : Action.Entities )
    {
        const auto pEntity = pMap->Document.FindEntity( ID );

        if ( !pEntity )
            return;

        if ( pEntity->IsPoint() )
            Points.insert( ID );
        else
            for ( const auto &Solid : pEntity->Solids )
                if ( const auto pID = std::get_if<ObjectID_t>( &Solid.Geometry ) )
                    Solids.insert( *pID );
    }

    if ( Action.Command == EntityReportCommand::Hide || Action.Command == EntityReportCommand::Restore )
    {
        if ( Action.Command == EntityReportCommand::Hide )
        {
            pMap->QuickHidden.insert( Solids.begin(), Solids.end() );
            pMap->QuickHiddenPoints.insert( Points.begin(), Points.end() );
        }
        else
        {
            for ( const auto ID : Solids )
                pMap->QuickHidden.erase( ID );

            for ( const auto ID : Points )
                pMap->QuickHiddenPoints.erase( ID );
        }

        SetVisibility( *pMap );
        UpdatePointEntities( *pMap );
        UpdateActions();

        return;
    }

    if ( Action.Command == EntityReportCommand::Delete )
    {
        if ( auto ResultValue = RemoveMapObjects( pMap->Document, {}, Action.Entities ) )
            RefreshDocument( pMap->Document, *ResultValue );

        return;
    }

    if ( Action.Command == EntityReportCommand::Properties )
    {
        if ( Action.Entities.size() == 1 )
            EditEntityByID( *pWindow, Action.Entities.front() );

        return;
    }

    SetMapSelection( *pMap, std::move( Solids ), std::move( Points ), true );

    if ( Action.Command == EntityReportCommand::MarkAndGoTo )
    {
        CenterMapSelection( *pWindow );
        CenterCameraSelection( *pMap );
    }
}

void CMainWindow::RunMapDiagnostics( CMapWindow &Window )
{
    const auto pMap = Window.Map();
    const auto pCatalog = pMap->pClassCatalog;
    ShowMapDiagnostics( *this, pMap->Document, pCatalog.get(), pMap->TextureCatalog, pMap->strCurrentTexture, [&]( const MapDiagnosticAction_t &ActionValue )
                        {
                            const auto Siblings = Windows( pMap.get() );

                            if ( Siblings.isEmpty() )
                                return;

                            if ( const auto *pBrush = std::get_if<ObjectID_t>( &ActionValue.Issue.Target ) )
                            {
                                GoToBrush( *pBrush );

                                return;
                            }

                            if ( ActionValue.Issue.KindValue == MapIssueKind::PartialSource )
                            {
                                ShowOriginalRecord( *this, *pMap->Document.Metadata().pSource, nullptr );

                                return;
                            }

                            if ( const auto *pLocation = std::get_if<RetainedMapBrushLocation_t>( &ActionValue.Issue.Target ) )
                            {
                                const auto Records = RetainedMapRecords( pMap->Document.Metadata(), pMap->RevealedVISGroups );
                                const auto Found = std::ranges::find( Records, *pLocation, &RetainedView_t::Location );

                                if ( Found == Records.end() )
                                    return;

                                SetMapSelection( *pMap, {}, {}, false );
                                pMap->Annotations.SelectedSource = Found->Location.nIdentity;
                                UpdateAnnotationViews( *pMap );
                                const auto Bounds = DrawRetainedBrush( *Found->pRecord, true, nullptr );

                                if ( Bounds && !Found->bHidden )
                                {
                                    const auto vecCenter = ( Bounds->vecMins + Bounds->vecMaxs ) * 0.5;
                                    const auto vecExtent = Bounds->vecMaxs - Bounds->vecMins;
                                    const auto dblRadius = std::max( 64.0, std::hypot( vecExtent.dblX, vecExtent.dblY, vecExtent.dblZ ) );

                                    for ( auto *pPeer : Siblings )
                                    {
                                        pPeer->Views()->CenterOrthographic( { float( vecCenter.dblX ), float( vecCenter.dblY ), float( vecCenter.dblZ ) } );
                                        pPeer->Views()->ShowSavedCamera( { vecCenter + Vec3{ dblRadius, -dblRadius, dblRadius * 0.6 }, vecCenter } );
                                    }
                                }

                                statusBar()->showMessage( tr( "Retained source selected. Use Check for Problems > Inspect / Repair to edit this brush. Solid tools need a validated brush." ), 12000 );

                                if ( ActionValue.Command == MapDiagnosticCommand::Properties )
                                {
                                    if ( auto Change = ShowBrushRepair( *this, pMap->Document, *Found ) )
                                        RefreshDocument( pMap->Document, *Change );
                                }

                                return;
                            }

                            const auto *pID = std::get_if<EntityId>( &ActionValue.Issue.Target );
                            const auto *pFace = std::get_if<FaceID_t>( &ActionValue.Issue.Target );

                            if ( ActionValue.Command == MapDiagnosticCommand::Properties && !pFace )
                            {
                                ShowEntityProperties( pMap, pID ? std::set{ *pID } : std::set<EntityId>{}, nullptr, ActionValue.Issue.PropertyRow );

                                return;
                            }

                            if ( ActionValue.Command == MapDiagnosticCommand::Navigate || ActionValue.Command == MapDiagnosticCommand::Properties )
                            {
                                if ( pFace )
                                {
                                    SetMapSelection( *pMap, { pFace->Brush }, {}, true );
                                }
                                else if ( const auto *pEntity = pID ? pMap->Document.FindEntity( *pID ) : nullptr )
                                {
                                    if ( pEntity->IsPoint() )
                                    {
                                        SetMapSelection( *pMap, {}, { *pID }, true );
                                    }
                                    else
                                    {
                                        std::set<ObjectID_t> Solids;

                                        for ( const auto &Solid : pEntity->Solids )
                                            Solids.insert( std::get<ObjectID_t>( Solid.Geometry ) );

                                        SetMapSelection( *pMap, std::move( Solids ), {}, true );
                                    }
                                }

                                CenterMapSelection( *Siblings.front() );
                                CenterCameraSelection( *pMap );

                                if ( pFace && ActionValue.Command == MapDiagnosticCommand::Properties )
                                {
                                    SetMapTool( *Siblings.front(), ViewTool::Face, false );
                                    pMap->ResetFaceSelection();
                                    pMap->FaceSelection.Select( *pFace );
                                    UpdateFaceInspector( pMap.get() );
                                }

                                return;
                            }

                            const bool bAll = ActionValue.Command == MapDiagnosticCommand::FixAll;

                            if ( pFace )
                            {
                                const auto Fixes = MaterialRepairs( pMap->Document, pMap->TextureCatalog, pMap->strCurrentTexture, ActionValue.Issue.KindValue, *pFace, bAll );

                                if ( !Fixes.empty() )
                                    CommitFaceTextures( *pMap, Fixes );
                            }
                            else if ( pID && ActionValue.Issue.KindValue == MapIssueKind::PointPosition )
                            {
                                if ( auto ResultValue = RepairPointOrigins( pMap->Document, *pID, bAll ) )
                                    RefreshDocument( pMap->Document, *ResultValue );
                            }
                        },
                        m_GameProfiles.Find( pMap->strProfileID ), pMap->SerializationVersion == pMap->Document.Version() ? pMap->strSerializationProblem : QString{} );
}

void CMainWindow::FindCompilerBrush( CMapWindow &Window )
{
    const auto pMap = Window.Map();
    QDialog Dialog( this );
    Dialog.setObjectName( "FindBrush" );
    Dialog.setWindowTitle( "Go to Brush Number" );

    auto pLayout = new QFormLayout( &Dialog );
    auto pEntity = new IntegerField( &Dialog );
    pEntity->setObjectName( "FindBrushEntityNumber" );

    auto pBrush = new IntegerField( &Dialog );
    pBrush->setObjectName( "FindBrushBrushNumber" );

    for ( auto pNumber : { pEntity, pBrush } )
        pNumber->setRange( 0, static_cast<int>( MAX_MAP_OBJECTS ) - 1 );

    pLayout->addRow( "MAP entity number (zero-based)", pEntity );
    pLayout->addRow( "MAP brush number (zero-based)", pBrush );

    auto pVisible = new QCheckBox( "Use visible-only export order", &Dialog );
    pVisible->setObjectName( "FindBrushVisibleOnly" );
    pVisible->setChecked( pMap->bExportVisibleOnly );
    pLayout->addRow( pVisible );

    auto pButtons = new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &Dialog );
    pButtons->setObjectName( "FindBrushButtons" );
    pLayout->addRow( pButtons );
    connect( pButtons, &QDialogButtonBox::accepted, &Dialog, &QDialog::accept );
    connect( pButtons, &QDialogButtonBox::rejected, &Dialog, &QDialog::reject );

    if ( Dialog.exec() != QDialog::Accepted || Windows( pMap.get() ).isEmpty() )
        return;

    const auto nEntityNumber = static_cast<std::size_t>( pEntity->value() );
    const auto nBrushNumber = static_cast<std::size_t>( pBrush->value() );
    const bool bVisibleOnly = pVisible->isChecked();
    const auto ResultValue = [&]() -> MapResult<std::optional<ObjectID_t>>
    {
        if ( !pMap->Annotations.bCordonEnabled || !pMap->Annotations.Cordon )
            return CompilerBrushAt( pMap->Document, nEntityNumber, nBrushNumber, bVisibleOnly ? &pMap->Hidden : nullptr );

        const auto Snapshot = CompileMapSnapshot( *pMap, bVisibleOnly, true );

        if ( const auto *pError = std::get_if<MapFileError_t>( &Snapshot ) )
            return *pError;

        return MapBrushSourceAt( std::get<MapFile_t>( Snapshot ), nEntityNumber, nBrushNumber );
    }();

    if ( const auto *pError = std::get_if<MapFileError_t>( &ResultValue ) )
    {
        statusBar()->showMessage( QString::fromStdString( pError->strMessage ), 5000 );
    }
    else if ( const auto Target = std::get<std::optional<ObjectID_t>>( ResultValue ) )
    {
        SetMapSelection( *pMap, { *Target }, {}, true );
        CenterMapSelection( Window );
    }
    else
    {
        statusBar()->showMessage( "That MAP entity and brush number has no editable solid.", 5000 );
    }
}

}
