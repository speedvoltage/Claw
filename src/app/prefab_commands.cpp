#include "main_window.h"
#include "keyboard_shortcuts.h"

#include "io/map_document.h"
#include "io/prefab.h"
#include "map_views.h"
#include "map_window.h"

#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGuiApplication>
#include <QInputDialog>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QSaveFile>
#include <QStatusBar>
#include <QTextDocument>
#include <QVBoxLayout>

#include <algorithm>

namespace pble
{
    namespace
    {
        QString NameFor( const PrefabEntry_t &Entry )
        {
            return QString::fromStdString( Entry.strName );
        }

        bool Available( QWidget &Parent, const PrefabEntry_t &Entry )
        {
            if ( !Entry.LoadError )
                return true;

            QMessageBox::information( &Parent, "Prefab Library", QStringLiteral( "%1\n%2" ).arg( NameFor( Entry ), QString::fromStdString( Entry.LoadError->strMessage ) ) );

            return false;
        }

        bool ConfirmDiscardPrefabPayload( QWidget &Parent, const PrefabEntry_t &Entry, const QString &strPrompt )
        {
            return !Entry.LoadError || QMessageBox::question( &Parent, "Prefab Library",
                                                              strPrompt.arg( NameFor( Entry ) ) + "\nSaving the library will discard its original prefab data.",
                                                              QMessageBox::Yes | QMessageBox::No, QMessageBox::No ) == QMessageBox::Yes;
        }

        std::optional<PrefabEntry_t> DescribePrefab( QWidget &Parent, PrefabEntry_t Draft )
        {
            QDialog Dialog( &Parent );
            Dialog.setWindowTitle( "Prefab Details" );

            auto pLayout = new QFormLayout( &Dialog );
            auto pName = new QLineEdit( NameFor( Draft ), &Dialog );
            auto pDescription = new QPlainTextEdit( QString::fromStdString( Draft.strDescription ), &Dialog );
            pName->setObjectName( "PrefabName" );
            pDescription->setObjectName( "PrefabDescription" );
            pLayout->addRow( "Name", pName );
            pLayout->addRow( "Description", pDescription );

            auto pButtons = new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &Dialog );
            pLayout->addRow( pButtons );
            QObject::connect( pButtons, &QDialogButtonBox::accepted, &Dialog, &QDialog::accept );
            QObject::connect( pButtons, &QDialogButtonBox::rejected, &Dialog, &QDialog::reject );

            if ( Dialog.exec() != QDialog::Accepted )
                return {};

            if ( pName->text() != NameFor( Draft ) )
                Draft.strName = pName->text().trimmed().toStdString();

            if ( pDescription->document()->isModified() )
                Draft.strDescription = pDescription->toPlainText().toStdString();

            return Draft;
        }

        std::variant<QByteArray, MapFileError_t> ReadBytes( const QString &strPath )
        {
            QFile File( strPath );

            if ( !File.open( QIODevice::ReadOnly ) )
                return MapFileError_t{ File.errorString().toStdString() };

            auto Content = File.read( static_cast<qint64>( MAX_MAP_FILE_BYTES + 1 ) );

            if ( Content.size() > static_cast<qint64>( MAX_MAP_FILE_BYTES ) || File.error() != QFileDevice::NoError )
                return MapFileError_t{ "The file could not be read within the size limit." };

            return Content;
        }

        bool WriteBytes( QWidget &Parent, const QString &strPath, const MapWriteResult &ResultValue )
        {
            if ( const auto *pError = std::get_if<MapFileError_t>( &ResultValue ) )
            {
                QMessageBox::warning( &Parent, "Prefab Library", QString::fromStdString( pError->strMessage ) );

                return false;
            }

            const auto &strContent = std::get<std::string>( ResultValue );
            QSaveFile File( strPath );

            if ( !File.open( QIODevice::WriteOnly ) || File.write( strContent.data(), static_cast<qint64>( strContent.size() ) ) != static_cast<qint64>( strContent.size() ) || !File.commit() )
            {
                QMessageBox::warning( &Parent, "Prefab Library", File.errorString() );

                return false;
            }

            return true;
        }

        Vec3 PrefabPlacementCenter( const OpenMap_t &Map, const MapViews &Views )
        {
            if ( Map.Tool == ViewTool::Entity && Map.EntityDraft )
                return *Map.EntityDraft;

            const auto &Active = Views.ActiveState();
            auto vecCenter = Active.vecCenter;

            if ( Active.ProjectionValue == Projection::Camera && !Views.IsViewMaximized() )
            {
                for ( int iLoopIndex = 0; iLoopIndex < Views.PaneCount(); ++iLoopIndex )
                {
                    const auto &Pane = Views.PaneState( iLoopIndex );

                    if ( Pane.ProjectionValue != Projection::Camera )
                    {
                        vecCenter = Pane.vecCenter;

                        break;
                    }
                }
            }

            return { vecCenter.x(), vecCenter.y(), vecCenter.z() };
        }
    }

    void CMainWindow::InitializePrefabCommands( QMenu *pMenu, QMenu *pAdditional )
    {
        connect( pMenu->addAction( "Prefab Factory..." ), &QAction::triggered, this, &CMainWindow::EditPrefabLibrary );
        m_pCreatePrefabAction = MapAction( pMenu, "Create Prefab", QKeySequence( "Ctrl+R" ),
                                           [this]( CMapWindow &Window )
                                           {
                                               CreatePrefab( Window );
                                           } );
        auto pLibrary = pAdditional->addMenu( "Prefabs" );
        MapAction( pLibrary, "Insert Prefab...", {}, [this]( CMapWindow &Window )
                   {
                       PlacePrefab( Window, false );
                   } );

        MapAction( pLibrary, "Fit Prefab to Block Draft...", {}, [this]( CMapWindow &Window )
                   {
                       PlacePrefab( Window, true );
                   } );
    }

    bool CMainWindow::SavePrefabLibrary( QWidget &Parent, bool bSaveAs )
    {
        auto strPath = m_strPrefabPath;
        auto Format = m_Prefabs.Format;

        if ( bSaveAs || strPath.isEmpty() )
        {
            const QString strProjectFilter = "P.B.L.E. prefab libraries (*.pwl)";
            const QString strWorldcraftFilter = "Worldcraft prefab libraries (*.ol)";
            auto strFilter = Format == PrefabLibraryFormat::Worldcraft ? strWorldcraftFilter : strProjectFilter;
            strPath = QFileDialog::getSaveFileName( &Parent, "Save Prefab Library", strPath,
                                                    strProjectFilter + ";;" + strWorldcraftFilter, &strFilter );
            strPath = WithExtension( Parent, std::move( strPath ), strFilter == strWorldcraftFilter ? ".ol" : ".pwl" );

            if ( strPath.isEmpty() )
                return false;

            const auto strExtension = QFileInfo( strPath ).suffix().toLower();

            if ( strExtension != "ol" && strExtension != "pwl" )
            {
                QMessageBox::warning( &Parent, "Prefab Library", "Use an .ol or .pwl filename." );

                return false;
            }

            Format = strExtension == "ol" ? PrefabLibraryFormat::Worldcraft : PrefabLibraryFormat::PBLE;
        }

        if ( !WriteBytes( Parent, strPath, WritePrefabLibrary( m_Prefabs, Format ) ) )
            return false;

        m_Prefabs.Format = Format;
        m_strPrefabPath = strPath;
        m_bPrefabDirty = false;

        return true;
    }

    bool CMainWindow::ConfirmPrefabClose( QWidget &Parent )
    {
        if ( !m_bPrefabDirty )
            return true;

        switch ( QMessageBox::question( &Parent, "Prefab Library", "Save the current library changes?",
                                        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel ) )
        {
        case QMessageBox::Save:
            return SavePrefabLibrary( Parent );
        case QMessageBox::Discard:
            return true;
        default:
            return false;
        }
    }

    bool CMainWindow::StorePrefabEntry( QWidget &Parent, PrefabEntry_t Draft, PrefabEntry_t *pPrior )
    {
        auto Candidate = DescribePrefab( Parent, std::move( Draft ) );

        if ( !Candidate )
            return false;

        if ( Candidate->strName.empty() || std::ranges::any_of( m_Prefabs.Entries, [&]( const auto &Entry )
                                                                {
                                                                    return &Entry != pPrior && Entry.strName == Candidate->strName;
                                                                } ) )
        {
            QMessageBox::warning( &Parent, tr( "Prefab Library" ), tr( "Enter a unique prefab name." ) );

            return false;
        }

        if ( pPrior )
            *pPrior = std::move( *Candidate );
        else
            m_Prefabs.Entries.push_back( std::move( *Candidate ) );

        m_bPrefabDirty = true;

        return true;
    }

    void CMainWindow::CreatePrefab( CMapWindow &Window )
    {
        const auto &Map = *Window.Map();
        auto SelectionValue = CapturePrefab( Map.Document, Map.Editing.GetSelection(), Map.PointSelection );

        if ( PrefabBounds( SelectionValue ) && StorePrefabEntry( *this, { "Prefab", {}, std::move( SelectionValue ) }, nullptr ) )
        {
            UpdateObjectTypes( Window.Map().get() );
            statusBar()->showMessage( tr( "Added %1 to the prefab library." ).arg( NameFor( m_Prefabs.Entries.back() ) ), 4000 );
        }
    }

    void CMainWindow::EditPrefabLibrary()
    {
        QDialog Dialog( this );
        Dialog.setWindowTitle( "Prefab Factory" );
        Dialog.resize( 510, 420 );

        auto pLayout = new QVBoxLayout( &Dialog );
        auto pEntries = new QListWidget( &Dialog );
        pEntries->setObjectName( "PrefabEntries" );
        pLayout->addWidget( pEntries );

        auto pFiles = new QDialogButtonBox( &Dialog );

        auto pOperations = new QDialogButtonBox( &Dialog );
        pLayout->addWidget( pFiles );
        pLayout->addWidget( pOperations );
        const auto fnSync = [&]
        {
            const auto iRow = pEntries->currentRow();
            pEntries->clear();

            for ( const auto &Entry : m_Prefabs.Entries )
            {
                const auto strLabel = Entry.LoadError ? NameFor( Entry ) + " (unavailable)" : NameFor( Entry );
                auto pItem = new QListWidgetItem( strLabel, pEntries );
                pItem->setToolTip( QString::fromStdString( Entry.LoadError ? Entry.LoadError->strMessage : Entry.strDescription ) );
            }

            if ( pEntries->count() )
                pEntries->setCurrentRow( std::clamp( iRow, 0, pEntries->count() - 1 ) );

            Dialog.setWindowTitle( m_strPrefabPath.isEmpty() ? QStringLiteral( "Prefab Factory" )
                                                             : QStringLiteral( "Prefab Factory · %1" ).arg( QFileInfo( m_strPrefabPath ).fileName() ) );
        };

        const auto fnSelected = [&]() -> PrefabEntry_t *
        {
            const auto iRow = pEntries->currentRow();

            return iRow < 0 ? nullptr : &m_Prefabs.Entries[static_cast<std::size_t>( iRow )];
        };

        const auto fnSave = [&]( bool bSaveAs )
        {
            if ( SavePrefabLibrary( Dialog, bSaveAs ) )
                fnSync();
        };

        const auto fnAdd = [&]( QDialogButtonBox *pBox, const char *pszText, const auto &fnAction )
        {
            auto pButton = pBox->addButton( pszText, QDialogButtonBox::ActionRole );
            connect( pButton, &QPushButton::clicked, &Dialog, fnAction );

            return pButton;
        };

        const auto fnSetEntry = [&]( PrefabEntry_t Draft, PrefabEntry_t *pPrior )
        {
            if ( StorePrefabEntry( Dialog, std::move( Draft ), pPrior ) )
                fnSync();
        };

        fnAdd( pFiles, "New", [&]
               {
                   if ( ConfirmPrefabClose( Dialog ) )
                   {
                       m_Prefabs = {};
                       m_strPrefabPath.clear();
                       m_bPrefabDirty = false;
                       fnSync();
                   }
               } );

        fnAdd( pFiles, "Open...", [&]
               {
                   if ( !ConfirmPrefabClose( Dialog ) )
                       return;

                   const auto strPath = QFileDialog::getOpenFileName( &Dialog, "Open Prefab Library", {}, "Prefab libraries (*.pwl *.ol)" );

                   if ( strPath.isEmpty() )
                       return;

                   const auto Loaded = ReadBytes( strPath );

                   if ( const auto *pError = std::get_if<MapFileError_t>( &Loaded ) )
                   {
                       QMessageBox::warning( &Dialog, "Prefab Library", QString::fromStdString( pError->strMessage ) );

                       return;
                   }

                   const auto &BytesValue = std::get<QByteArray>( Loaded );
                   auto Decoded = ReadPrefabLibrary( std::string_view( BytesValue.constData(), std::size_t( BytesValue.size() ) ) );

                   if ( const auto *pError = std::get_if<MapFileError_t>( &Decoded ) )
                   {
                       QMessageBox::warning( &Dialog, "Prefab Library", QString::fromStdString( pError->strMessage ) );

                       return;
                   }

                   m_Prefabs = std::move( std::get<PrefabLibrary_t>( Decoded ) );
                   m_strPrefabPath = strPath;
                   m_bPrefabDirty = false;
                   fnSync();
               } );

        fnAdd( pFiles, "Save", [&]
               {
                   fnSave( false );
               } );

        fnAdd( pFiles, "Save As...", [&]
               {
                   fnSave( true );
               } );

        fnAdd( pFiles, "Import MAP/RMF...", [&]
               {
                   const auto strPath = QFileDialog::getOpenFileName( &Dialog, "Import Prefab", {}, "Map files (*.map *.rmf)" );

                   if ( strPath.isEmpty() )
                       return;

                   const auto Loaded = ReadBytes( strPath );

                   if ( const auto *pError = std::get_if<MapFileError_t>( &Loaded ) )
                   {
                       QMessageBox::warning( &Dialog, "Prefab Library", QString::fromStdString( pError->strMessage ) );

                       return;
                   }

                   const auto &BytesValue = std::get<QByteArray>( Loaded );
                   const std::string_view strContent( BytesValue.constData(), std::size_t( BytesValue.size() ) );
                   auto Decoded = QFileInfo( strPath ).suffix().compare( "rmf", Qt::CaseInsensitive ) == 0 ? ReadRMF( strContent ) : ReadMap( strContent );

                   if ( const auto *pError = std::get_if<MapFileError_t>( &Decoded ) )
                   {
                       QMessageBox::warning( &Dialog, "Prefab Library", QString::fromStdString( pError->strMessage ) );

                       return;
                   }

                   CDocument Imported;

                   if ( !ImportMap( std::move( std::get<MapFile_t>( Decoded ) ), Imported ) )
                   {
                       QMessageBox::warning( &Dialog, "Prefab Library", "The imported map could not be attached." );

                       return;
                   }

                   std::set<ObjectID_t> Solids;
                   std::set<EntityId> Points;

                   for ( const auto &[ID, Brush] : Imported.Brushes() )
                       Solids.insert( ID );

                   for ( const auto &[ID, pEntity] : Imported.Entities() )
                       if ( pEntity->IsPoint() )
                           Points.insert( ID );

                   auto Map = CapturePrefab( Imported, Solids, Points );

                   if ( PrefabBounds( Map ) )
                       fnSetEntry( { QFileInfo( strPath ).completeBaseName().toStdString(), {}, std::move( Map ) }, nullptr );
               } );

        const auto fnSelection = [&]() -> MapFile_t
        {
            if ( auto pActive = CurrentMapWindow() )
            {
                const auto &Map = *pActive->Map();

                return CapturePrefab( Map.Document, Map.Editing.GetSelection(), Map.PointSelection );
            }

            return {};
        };

        fnAdd( pOperations, "Add Selection...", [&]
               {
                   auto Map = fnSelection();

                   if ( PrefabBounds( Map ) )
                       fnSetEntry( { "Prefab", {}, std::move( Map ) }, nullptr );
                   else
                       QMessageBox::information( &Dialog, "Prefab Library", "Select a brush or point entity in the active map." );
               } );

        fnAdd( pOperations, "Edit Details...", [&]
               {
                   if ( auto pEntry = fnSelected() )
                       fnSetEntry( *pEntry, pEntry );
               } );

        fnAdd( pOperations, "Edit in Map", [&]
               {
                   if ( const auto *pEntry = fnSelected(); pEntry && Available( Dialog, *pEntry ) )
                   {
                       auto pEdit = std::make_shared<OpenMap_t>();
                       pEdit->strTitle = QStringLiteral( "Prefab · %1" ).arg( NameFor( *pEntry ) );

                       if ( ImportMap( pEntry->Map, pEdit->Document ) )
                       {
                           LoadReferencedWads( *pEdit );
                           InitializeMapProfile( *pEdit );

                           if ( ShowMap( pEdit ) )
                               Dialog.accept();
                       }
                   }
               } );

        fnAdd( pOperations, "Replace from Selection", [&]
               {
                   if ( auto pEntry = fnSelected() )
                   {
                       auto Map = fnSelection();

                       if ( PrefabBounds( Map ) )
                       {
                           if ( !ConfirmDiscardPrefabPayload( Dialog, *pEntry, "Replace %1 with the selected objects?" ) )
                               return;

                           pEntry->Map = std::move( Map );
                           pEntry->LoadError.reset();
                           m_bPrefabDirty = true;
                           fnSync();
                       }
                       else
                       {
                           QMessageBox::information( &Dialog, "Prefab Library", "Select the updated prefab objects in the active map." );
                       }
                   }
               } );

        fnAdd( pOperations, "Export MAP...", [&]
               {
                   if ( const auto *pEntry = fnSelected(); pEntry && Available( Dialog, *pEntry ) )
                   {
                       const auto strPath = WithExtension( Dialog, QFileDialog::getSaveFileName( &Dialog, "Export Prefab", NameFor( *pEntry ) + ".map", "Map files (*.map)" ), ".map" );

                       if ( !strPath.isEmpty() )
                           WriteBytes( Dialog, strPath, WriteMap( pEntry->Map ) );
                   }
               } );

        fnAdd( pOperations, "Remove", [&]
               {
                   if ( const auto *pEntry = fnSelected(); pEntry && ConfirmDiscardPrefabPayload( Dialog, *pEntry, "Remove %1?" ) )
                   {
                       m_Prefabs.Entries.erase( m_Prefabs.Entries.begin() + pEntries->currentRow() );
                       m_bPrefabDirty = true;
                       fnSync();
                   }
               } );

        auto pClose = new QDialogButtonBox( QDialogButtonBox::Close, &Dialog );
        connect( pClose, &QDialogButtonBox::rejected, &Dialog, &QDialog::reject );
        pLayout->addWidget( pClose );
        fnSync();
        Dialog.exec();

        if ( auto pActive = CurrentMapWindow() )
            UpdateObjectTypes( pActive->Map().get() );
    }

    void CMainWindow::PlacePrefab( CMapWindow &Window, bool bFitDraft, const QString &strSelectedName )
    {
        const bool bSnap = !GestureActive( "drag.snap", QGuiApplication::keyboardModifiers() );
        const auto pMap = Window.Map();
        const auto Draft = pMap->Editing.Overlay();

        if ( bFitDraft && ( Draft.KindValue != OverlayKind::Block || !Draft.Bounds || Draft.bDragging ) )
        {
            statusBar()->showMessage( "Draw a block draft before fitting a prefab.", 5000 );

            return;
        }

        if ( m_Prefabs.Entries.empty() )
        {
            statusBar()->showMessage( "Open a prefab library or store a selection first.", 5000 );

            return;
        }

        auto strName = strSelectedName;
        const QPointer<CMapWindow> pOrigin( &Window );

        if ( strName.isEmpty() )
        {
            QStringList Names;

            for ( const auto &Entry : m_Prefabs.Entries )
                Names.push_back( NameFor( Entry ) );

            bool bAccepted = false;
            strName = QInputDialog::getItem( this, "Insert Prefab", "Prefab", Names, 0, false, &bAccepted );

            if ( !bAccepted || !pOrigin || pOrigin->Closing() )
                return;
        }

        const auto Found = std::ranges::find( m_Prefabs.Entries, strName, NameFor );

        if ( Found == m_Prefabs.Entries.end() )
            return;

        const auto &Entry = *Found;

        if ( !Available( *this, Entry ) )
            return;

        const auto &Prefab = Entry.Map;
        const auto SourceValue = PrefabBounds( Prefab );

        if ( !SourceValue )
            return;

        const auto vecSourceSize = SourceValue->vecMaxs - SourceValue->vecMins;
        BrushTransform_t PlacementValue;

        if ( bFitDraft )
        {
            const auto &Bounds = Draft.GridBounds ? *Draft.GridBounds : *Draft.Bounds;
            const auto vecTargetSize = Bounds.vecMaxs - Bounds.vecMins;
            const auto fnScale = []( double dblTarget, double dblFrom )
            {
                return dblFrom > 0 ? dblTarget / dblFrom : 1.0;
            };

            const auto vecFrom = ( SourceValue->vecMins + SourceValue->vecMaxs ) * 0.5;
            const auto vecDestination = ( Bounds.vecMins + Bounds.vecMaxs ) * 0.5;
            PlacementValue = BrushTransform_t::Scaling( { fnScale( vecTargetSize.dblX, vecSourceSize.dblX ), fnScale( vecTargetSize.dblY, vecSourceSize.dblY ),
                                                          fnScale( vecTargetSize.dblZ, vecSourceSize.dblZ ) },
                                                        vecFrom )
                                 .Then( BrushTransform_t::Translation( vecDestination - vecFrom ) );

            if ( Draft.DraftFrame )
                PlacementValue = PlacementValue.Then( *Draft.DraftFrame );
        }
        else
        {
            const auto &Views = *pOrigin->Views();
            const auto &View = Views.ActiveState();
            auto vecMins = PrefabPlacementCenter( *pMap, Views ) - vecSourceSize * 0.5;

            if ( bSnap )
                vecMins = { View.SnapCoordinate( vecMins.dblX ), View.SnapCoordinate( vecMins.dblY ), View.SnapCoordinate( vecMins.dblZ ) };

            PlacementValue = BrushTransform_t::Translation( vecMins - SourceValue->vecMins );
        }

        if ( auto ResultValue = InsertPrefab( pMap->Document, Prefab, PlacementValue, m_Options.Views.bTextureLock ) )
        {
            if ( bFitDraft )
                pMap->Editing.Cancel();

            RefreshDocument( pMap->Document, *ResultValue );
            std::set<ObjectID_t> Solids;

            for ( const auto &Change : ResultValue->Changes )
                if ( !Change.BeforeBounds && Change.AfterBounds )
                    Solids.insert( Change.ID );

            std::set<EntityId> Points;

            for ( const auto ID : ResultValue->AddedEntities )
                if ( pMap->Document.FindEntity( ID )->IsPoint() )
                    Points.insert( ID );

            SetMapSelection( *pMap, std::move( Solids ), std::move( Points ) );
        }
        else
        {
            statusBar()->showMessage( "The prefab could not be inserted with those bounds.", 5000 );
        }
    }
}
