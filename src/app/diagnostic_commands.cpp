#include "control_sizes.h"
#include "main_window.h"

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
#include <QPointer>
#include <QSpinBox>
#include <QStatusBar>

#include <algorithm>

namespace pble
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

        MapAction( pMenu, "Entity Report...", {}, [this]( CMapWindow &Window )
                   {
                       RunEntityReport( Window );
                   } );

        MapAction( pMenu, "Check for Problems...", QKeySequence( "Alt+P" ), [this]( CMapWindow &Window )
                   {
                       RunMapDiagnostics( Window );
                   } );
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
            {
                Bounds = Bounds_t{ *Point, *Point };
            }
            else
            {
                for ( auto pAxis : { &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ } )
                {
                    Bounds->vecMins.*pAxis = std::min( Bounds->vecMins.*pAxis, ( *Point ).*pAxis );
                    Bounds->vecMaxs.*pAxis = std::max( Bounds->vecMaxs.*pAxis, ( *Point ).*pAxis );
                }
            }
        }

        if ( Bounds )
        {
            const auto vecPoint = ( Bounds->vecMins + Bounds->vecMaxs ) * 0.5;

            for ( auto pSibling : Windows( &Map ) )
                pSibling->Views()->CenterOrthographic( { float( vecPoint.dblX ), float( vecPoint.dblY ), float( vecPoint.dblZ ) } );
        }
    }

    void CMainWindow::RunEntityReport( CMapWindow &Window )
    {
        const auto pMap = Window.Map();
        const QPointer<CMapWindow> pWindow = &Window;
        const auto Version = pMap->Document.Version();
        const auto fnCurrent = [&]
        {
            return pWindow && CurrentMapWindow() == pWindow && pWindow->Map() == pMap && pMap->Document.Version() == Version;
        };

        std::set<ObjectID_t> Solids;
        std::set<EntityId> Points;
        const auto fnResolve = [&]( const std::vector<EntityId> &IDs )
        {
            Solids.clear();
            Points.clear();

            for ( const auto ID : IDs )
            {
                const auto pEntity = pMap->Document.FindEntity( ID );

                if ( !pEntity )
                    return false;

                if ( pEntity->IsPoint() )
                    Points.insert( ID );
                else
                    for ( const auto &Solid : pEntity->Solids )
                        Solids.insert( std::get<ObjectID_t>( Solid.Geometry ) );
            }

            return true;
        };

        const auto fnQuickHide = [&]( const std::vector<EntityId> &IDs, bool bHide )
        {
            if ( !fnCurrent() || !fnResolve( IDs ) )
                return false;

            if ( bHide )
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

            return true;
        };

        const auto ActionValue = ShowEntityReport( *this, pMap->Document, pMap->Hidden, pMap->HiddenPoints, fnQuickHide, &pMap->Annotations );

        if ( !ActionValue || !fnCurrent() || !fnResolve( ActionValue->Entities ) )
            return;

        if ( ActionValue->Command == EntityReportCommand::Delete )
        {
            if ( auto ResultValue = RemoveMapObjects( pMap->Document, {}, ActionValue->Entities ) )
                RefreshDocument( pMap->Document, *ResultValue );

            return;
        }

        if ( ActionValue->Command == EntityReportCommand::Properties )
        {
            if ( ActionValue->Entities.size() == 1 )
                EditEntityByID( Window, ActionValue->Entities.front() );

            return;
        }

        SetMapSelection( *pMap, std::move( Solids ), std::move( Points ), true );

        if ( ActionValue->Command == EntityReportCommand::Center )
            CenterMapSelection( Window );
    }

    void CMainWindow::RunMapDiagnostics( CMapWindow &Window )
    {
        const auto pMap = Window.Map();
        const auto pCatalog = pMap->pClassCatalog;
        ShowMapDiagnostics( *this, pMap->Document, pCatalog.get(), pMap->TextureCatalog, pMap->strCurrentTexture,
                            [&]( const MapDiagnosticAction_t &ActionValue )
                            {
                                const auto Siblings = Windows( pMap.get() );

                                if ( Siblings.isEmpty() )
                                    return;

                                const auto *pID = std::get_if<EntityId>( &ActionValue.Issue.Target );
                                const auto *pFace = std::get_if<FaceID_t>( &ActionValue.Issue.Target );

                                if ( ActionValue.Command == MapDiagnosticCommand::Properties )
                                {
                                    ShowEntityProperties( pMap, pID ? std::set{ *pID } : std::set<EntityId>{}, nullptr, ActionValue.Issue.PropertyRow );

                                    return;
                                }

                                if ( ActionValue.Command == MapDiagnosticCommand::Navigate )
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
                                else if ( const auto *pSource = std::get_if<RetainedMapBrushLocation_t>( &ActionValue.Issue.Target ) )
                                {
                                    const auto LocationsValue = bAll ? RetainedMapBrushes( pMap->Document.Metadata() ) : std::vector{ *pSource };

                                    if ( auto ResultValue = RemoveRetainedMapBrushes( pMap->Document, LocationsValue ) )
                                        RefreshDocument( pMap->Document, *ResultValue );
                                }
                            } );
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
