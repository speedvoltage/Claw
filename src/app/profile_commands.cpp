#include "main_window.h"

#include "assets/fgd.h"
#include "build_options.h"
#include "compile_staging.h"
#include "map_views.h"
#include "map_window.h"
#include "../render/lighting_preview.h"
#include "../render/live_light_compiler.h"

#include <QComboBox>
#include <QCheckBox>
#include <QAbstractItemView>
#include <QCompleter>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDockWidget>
#include <QDir>
#include <QFileInfo>
#include <QFormLayout>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QSignalBlocker>
#include <QStatusBar>
#include <QThreadPool>
#include <QTimer>

#include <algorithm>

namespace pble
{
    namespace
    {
        QString EntitySearchKey( const QString &strName )
        {
            QString strKey;

            for ( const auto Ch : strName )
                if ( Ch.isLetterOrNumber() )
                    strKey += Ch.toCaseFolded();

            return strKey;
        }

        class CEntityCompleter final : public QCompleter
        {
        public:
            static constexpr int SEARCH_ROLE = Qt::UserRole + 1;

            explicit CEntityCompleter( QComboBox &Box )
                : QCompleter( Box.model(), Box.lineEdit() ), m_Box( Box )
            {
                setFilterMode( Qt::MatchContains );
                setCaseSensitivity( Qt::CaseInsensitive );
                setCompletionRole( SEARCH_ROLE );
            }

            QStringList splitPath( const QString &strPath ) const override
            {
                return { EntitySearchKey( strPath ) };
            }

            QString pathFromIndex( const QModelIndex &IndexValue ) const override
            {
                return IndexValue.data( Qt::DisplayRole ).toString();
            }

            bool eventFilter( QObject *pObject, QEvent *pEvent ) override
            {
                if ( pEvent->type() == QEvent::KeyPress )
                {
                    const auto iKey = static_cast<QKeyEvent *>( pEvent )->key();

                    if ( iKey == Qt::Key_Return || iKey == Qt::Key_Enter )
                    {
                        const auto strQuery = EntitySearchKey( m_Box.currentText() );

                        if ( !strQuery.isEmpty() )
                        {
                            int iRow = m_Box.findData( strQuery, SEARCH_ROLE );

                            if ( popup()->isVisible() && popup()->currentIndex().isValid() )
                                iRow = m_Box.findText( pathFromIndex( popup()->currentIndex() ) );

                            if ( iRow < 0 )
                                iRow = m_Box.findData( strQuery, SEARCH_ROLE, Qt::MatchContains );

                            if ( iRow >= 0 )
                            {
                                m_Box.setCurrentIndex( iRow );
                                m_Box.setEditText( m_Box.itemText( iRow ) );
                                popup()->hide();

                                return true;
                            }
                        }
                    }
                }

                return QCompleter::eventFilter( pObject, pEvent );
            }

        private:
            QComboBox &m_Box;
        };

        QString ProfileKey( const QString &strPath )
        {
            const auto Digest = QCryptographicHash::hash( strPath.toUtf8(), QCryptographicHash::Sha256 ).toHex();

            return "Files/gameProfiles/" + QString::fromLatin1( Digest );
        }

        QString Diagnostic( const FGDDiagnostic_t &Info )
        {
            const auto strPath = QString::fromStdU16String( Info.Location.File.generic_u16string() );

            return QString( "%1 (%2, %3) - %4" ).arg( strPath ).arg( Info.Location.iLine ).arg( Info.Location.iColumn ).arg( QString::fromStdString( Info.strMessage ) );
        }

        bool SyncRADWatches( OpenMap_t &Map )
        {
            auto &Watcher = *Map.pRADWatcher;
            const auto Previous = Watcher.files();
            QStringList Files;
            QStringList Directories;

            for ( const auto &strPath : Map.RADPaths + Map.LightingConfigs + Map.TextureCatalog.ArchivePaths() )
            {
                const QFileInfo File( strPath );

                if ( File.isFile() )
                    Files << strPath;

                auto Parent = File.absoluteDir();

                while ( !Parent.exists() && !Parent.isRoot() )
                    Parent = QFileInfo( Parent.absolutePath() ).dir();

                if ( Parent.exists() && !Directories.contains( Parent.absolutePath() ) )
                    Directories << Parent.absolutePath();
            }

            auto Desired = Files + Directories;

            for ( const auto &strPath : Previous + Watcher.directories() )
            {
                if ( !Desired.removeAll( strPath ) )
                    Watcher.removePath( strPath );
            }

            if ( !Desired.isEmpty() )
                Watcher.addPaths( Desired );

            return Files.size() != Previous.size() || std::ranges::any_of( Files, [&]( const auto &Path )
                                                                           {
                                                                               return !Previous.contains( Path );
                                                                           } );
        }
    }

    void CMainWindow::InitializeGameCommands( QMenu *pMenu )
    {
        pMenu->addSeparator();
        pMenu->addAction( "Game Profiles...", this, &CMainWindow::EditProfiles );
        MapAction( pMenu, "Map Profile...", {}, [this]( CMapWindow &Window )
                   {
                       ChooseMapProfile( Window );
                   } );

        MapAction( pMenu, "Profile Messages", {}, [this]( CMapWindow & )
                   {
                       m_pMessagesDock->show();
                       m_pMessagesDock->raise();
                   } );
    }

    void CMainWindow::InitializeMapProfile( OpenMap_t &Map )
    {
        const auto strID = Map.strFilePath.isEmpty() ? m_GameProfiles.strDefaultID
                                                     : m_Settings.value( ProfileKey( Map.strFilePath ), m_GameProfiles.strDefaultID ).toString();
        const auto *pProfile = m_GameProfiles.Find( strID );

        if ( !pProfile )
            pProfile = m_GameProfiles.Find( m_GameProfiles.strDefaultID );

        if ( pProfile )
            ActivateMapProfile( Map, *pProfile );
    }

    void CMainWindow::ActivateMapProfile( OpenMap_t &Map, const GameProfile_t &Profile )
    {
        if ( Map.strProfileID != Profile.strID )
        {
            Map.LastAutosave.reset();
            Map.pClassCatalog.reset();
            Map.strPointClass.clear();
            Map.bPointClassEntered = false;
        }

        Map.strProfileID = Profile.strID;
        Map.ProfileDiagnostics.clear();
        Map.SpritePreviews.clear();
        Map.nSpriteBytes = 0;
        Map.StudioPreviews.clear();
        Map.nStudioBytes = 0;
        auto ClassResult = LoadProfileClasses( Profile );

        if ( auto *pClasses = std::get_if<FGDCatalog_t>( &ClassResult ) )
        {
            for ( const auto &Warning : pClasses->Diagnostics )
                Map.ProfileDiagnostics.push_back( Diagnostic( Warning ) );

            const auto *pCurrent = pClasses->Find( Map.strPointClass.toStdString() );

            if ( !Map.bPointClassEntered && ( !pCurrent || pCurrent->KindValue != FGDClassKind::Point ) )
                Map.strPointClass.clear();

            Map.pClassCatalog = std::make_shared<const FGDCatalog_t>( std::move( *pClasses ) );
        }
        else
        {
            Map.ProfileDiagnostics.push_back( Diagnostic( std::get<FGDDiagnostic_t>( ClassResult ) ) );

            if ( Map.pClassCatalog )
                Map.ProfileDiagnostics.push_back( "This map is using the last successfully loaded definitions for the profile." );
        }

        const bool bCurrentWasLoaded = Map.TextureCatalog.Find( Map.strCurrentTexture ) != nullptr;
        Map.TextureCatalog.ClearConfiguredWads();

        for ( const auto &strArchive : Profile.WADFiles + m_GameProfiles.WADFiles )
        {
            const auto strPath = Profile.ResourcePath( strArchive );
            const auto strError = Map.TextureCatalog.AddWAD( strPath, WADSource::Configuration );

            if ( !strError.isEmpty() )
                Map.ProfileDiagnostics.push_back( QString( "%1 - %2" ).arg( strArchive, strError ) );
        }

        UpdateMaterialImages( Map, bCurrentWasLoaded );
        UpdateMapLighting( Map, Profile );
        UpdateSkybox( Map );

        if ( Map.Annotations.ActiveCordon() )
            SetVisibility( Map );

        UpdateBrushEntityColors( Map );
        UpdatePointEntities( Map );

        if ( ActiveDocument() == &Map.Document )
        {
            UpdateMessages();

            if ( !Map.ProfileDiagnostics.isEmpty() )
                statusBar()->showMessage( Map.ProfileDiagnostics.front(), 8000 );
        }
    }

    void CMainWindow::UpdateMapLighting( OpenMap_t &Map, const GameProfile_t &Profile )
    {
        auto Roots = Profile.ResourceRoots();
        std::reverse( Roots.begin(), Roots.end() );
        QStringList Configs;

        for ( const auto &strRoot : Roots )
            Configs.push_back( QDir( strRoot ).filePath( "config.cfg" ) );

        const auto RAD = RADBuildSettings( Profile, LoadCompileOptions( m_Settings, Profile.strID ), Map.strFilePath );
        const auto LightFiles = Profile.LightDefinitionFiles( Map.strFilePath, RAD.DefinitionFiles );
        Map.RADPaths = LightFiles;
        Map.LightingConfigs = Configs;

        if ( !Map.pRADWatcher )
        {
            Map.pRADWatcher = std::make_unique<QFileSystemWatcher>();
            auto *pWatcher = Map.pRADWatcher.get();
            auto *pReload = new QTimer( pWatcher );
            pReload->setSingleShot( true );
            pReload->setInterval( 100 );
            const auto fnMarkArchive = [&Map]( const QString &strPath )
            {
                if ( !Map.TextureCatalog.ArchivePaths().contains( strPath ) )
                    return;

                if ( !Map.ChangedWads.contains( strPath ) )
                    Map.ChangedWads.append( strPath );

                ++Map.iArchiveRevision;
            };

            connect( pWatcher, &QFileSystemWatcher::fileChanged, pReload, [pReload, fnMarkArchive]( const QString &strPath )
                     {
                         fnMarkArchive( strPath );
                         pReload->start();
                     } );
            connect( pWatcher, &QFileSystemWatcher::directoryChanged, pReload, [&Map, pReload, pWatcher, fnMarkArchive]
                     {
                         const auto Before = pWatcher->files();

                         if ( !SyncRADWatches( Map ) )
                             return;

                         for ( const auto &strPath : pWatcher->files() )
                             if ( !Before.contains( strPath ) )
                                 fnMarkArchive( strPath );

                         pReload->start();
                     } );
            connect( pReload, &QTimer::timeout, this, [this, &Map, pReload]
                     {
                         if ( Map.bReloadingWads )
                             return;

                         if ( Map.ChangedWads.isEmpty() )
                         {
                             if ( const auto *pProfile = m_GameProfiles.Find( Map.strProfileID ) )
                                 UpdateMapLighting( Map, *pProfile );

                             return;
                         }

                         const auto Views = Windows( &Map );

                         if ( Views.isEmpty() )
                             return;

                         Map.bReloadingWads = true;
                         const auto pBase = Map.TextureCatalog.GetImages();
                         const auto Paths = Map.ChangedWads;
                         const auto iRevision = Map.iArchiveRevision;
                         const std::weak_ptr<OpenMap_t> pOwner = Views.front()->Map();
                         QThreadPool::globalInstance()->start( [Catalog = Map.TextureCatalog, pBase, Paths, iRevision, pOwner,
                                                                pEditor = QPointer<CMainWindow>( this ), pTimer = QPointer<QTimer>( pReload )]() mutable
                                                               {
                                                                   auto Errors = Catalog.ReloadWads( Paths );
                                                                   QMetaObject::invokeMethod( QCoreApplication::instance(), [Catalog = std::move( Catalog ), pBase, iRevision, pOwner, Errors = std::move( Errors ), pEditor, pTimer]() mutable
                                                                                              {
                                                                                                  const auto pMap = pOwner.lock();

                                                                                                  if ( !pMap || !pEditor || !pTimer )
                                                                                                      return;

                                                                                                  pMap->bReloadingWads = false;

                                                                                                  if ( iRevision != pMap->iArchiveRevision || pMap->TextureCatalog.GetImages() != pBase )
                                                                                                  {
                                                                                                      pTimer->start();

                                                                                                      return;
                                                                                                  }

                                                                                                  pMap->ChangedWads.clear();
                                                                                                  const bool bCurrentWasLoaded = pMap->TextureCatalog.Find( pMap->strCurrentTexture ) != nullptr;
                                                                                                  pMap->TextureCatalog = std::move( Catalog );
                                                                                                  pEditor->UpdateMaterialImages( *pMap, bCurrentWasLoaded );

                                                                                                  if ( const auto *pProfile = pEditor->m_GameProfiles.Find( pMap->strProfileID ) )
                                                                                                      pEditor->UpdateMapLighting( *pMap, *pProfile );

                                                                                                  if ( !Errors.isEmpty() )
                                                                                                      pEditor->statusBar()->showMessage( Errors.join( '\n' ), 8000 );
                                                                                              },
                                                                                              Qt::QueuedConnection );
                                                               } );
                     } );
        }

        SyncRADWatches( Map );
        QStringList Compiled;
        QStringList Mounted;

        if ( !Map.strFilePath.isEmpty() )
        {
            const QFileInfo File( Map.strFilePath );
            const auto strName = File.completeBaseName() + ".bsp";
            Compiled << File.dir().filePath( strName ) << Profile.CompiledMapPath( Map.strFilePath, strName );

            for ( const auto &strRoot : Profile.ResourceRoots() )
                Mounted << QDir( strRoot ).filePath( "maps/" + strName );
        }

        auto pCompiler = std::make_shared<LightCompiler_t>();

        for ( const auto &strProgram : { Profile.strCSG, Profile.strBSP, Profile.strVIS, Profile.strRAD } )
            pCompiler->Programs.append( strProgram.isEmpty() ? QString{} : Profile.ResourcePath( strProgram ) );

        pCompiler->Wads = Map.TextureCatalog.ArchivePaths();
        pCompiler->strSolidHintWAD = CompilerSolidHintWAD( pCompiler->Programs.front(), Map.TextureCatalog );
        pCompiler->RADFiles = LightFiles;
        pCompiler->RADOptions = RAD.Arguments;
        pCompiler->UnsupportedRADOptions = RAD.UnsupportedArguments;

        if ( Profile.strCSG.isEmpty() || Profile.strBSP.isEmpty() || Profile.strRAD.isEmpty() )
            pCompiler.reset();

        Map.pTextureLights = ReadTextureLights( LightFiles, Compiled, &Map.Document, Configs, Map.TextureCatalog.GetImages(),
                                                Mounted, pCompiler, Profile.strID, Profile.Engine );

        for ( auto *pWindow : Windows( &Map ) )
            pWindow->Views()->SetTextureLights( Map.pTextureLights );
    }

    void CMainWindow::RememberMapProfile( const OpenMap_t &Map, const QString &strDestination )
    {
        const auto &strPath = strDestination.isEmpty() ? Map.strFilePath : strDestination;

        if ( !strPath.isEmpty() )
            m_Settings.setValue( ProfileKey( strPath ), Map.strProfileID );
    }

    void CMainWindow::ChooseMapProfile( CMapWindow &Window )
    {
        const auto pMap = Window.Map();
        QStringList Names;
        int iCurrent = 0;

        for ( const auto &Profile : m_GameProfiles.Profiles )
        {
            if ( Profile.strID == pMap->strProfileID )
                iCurrent = int( Names.size() );

            Names.push_back( Profile.strName );
        }

        bool bAccepted = false;
        const auto strName = QInputDialog::getItem( this, "Map Profile", "Game profile", Names, iCurrent, false, &bAccepted );

        if ( !bAccepted )
            return;

        const auto Selected = std::ranges::find( m_GameProfiles.Profiles, strName, &GameProfile_t::strName );

        if ( Selected == m_GameProfiles.Profiles.end() )
            return;

        ActivateMapProfile( *pMap, *Selected );
        RememberMapProfile( *pMap );
    }

    void CMainWindow::EditProfiles()
    {
        if ( EditGameProfiles( *this, m_GameProfiles ) )
            ApplyProfiles();
    }

    void CMainWindow::ApplyProfiles()
    {
        SaveGameProfiles( m_Settings, m_GameProfiles );
        std::set<OpenMap_t *> Reloaded;

        for ( auto *pWindow : Windows() )
        {
            auto &Map = *pWindow->Map();

            if ( !Reloaded.insert( &Map ).second )
                continue;

            const auto *pProfile = m_GameProfiles.Find( Map.strProfileID );

            if ( !pProfile )
                pProfile = m_GameProfiles.Find( m_GameProfiles.strDefaultID );

            if ( pProfile )
            {
                ActivateMapProfile( Map, *pProfile );
                RememberMapProfile( Map );
            }
        }
    }

    void CMainWindow::UpdateObjectTypes( OpenMap_t *pMap )
    {
        const QSignalBlocker Quiet( m_pObjectTypes );
        m_pObjectCategories->clear();
        m_pObjectTypes->clear();
        const bool bEntities = pMap && pMap->Tool == ViewTool::Entity;
        m_pObjectForm->setRowVisible( m_pRandomYaw, bEntities );
        const bool bBuilding = pMap && pMap->Tool == ViewTool::Block;

        for ( auto *pField : { m_pObjectCategories, m_pObjectTypes } )
        {
            pField->setEnabled( bBuilding || bEntities );
            m_pObjectForm->labelForField( pField )->setEnabled( bBuilding || bEntities );
        }

        m_pObjectTypes->setEditable( bEntities );
        UpdatePrimitiveControls( pMap );

        if ( !bBuilding && !bEntities )
            return;

        if ( !bEntities )
        {
            m_pObjectCategories->addItem( tr( "Primitives" ) );

            if ( !m_Prefabs.Entries.empty() )
                m_pObjectCategories->addItem( m_strPrefabPath.isEmpty() ? tr( "Prefabs" ) : QFileInfo( m_strPrefabPath ).completeBaseName() );

            if ( pMap->Editing.GetBlockShape() == BlockShape::Prefab )
            {
                if ( m_Prefabs.Entries.empty() )
                {
                    pMap->Editing.SetBlockShape( BlockShape::Block );
                }
                else
                {
                    m_pObjectCategories->setCurrentIndex( 1 );

                    for ( const auto &Entry : m_Prefabs.Entries )
                    {
                        const auto strName = QString::fromStdString( Entry.strName );
                        m_pObjectTypes->addItem( strName, strName );
                    }

                    m_pObjectTypes->setCurrentIndex( std::max( 0, m_pObjectTypes->findText( pMap->strSelectedPrefab ) ) );
                    pMap->strSelectedPrefab = m_pObjectTypes->currentText();

                    return;
                }
            }

            m_pObjectTypes->addItem( "block", int( BlockShape::Block ) );
            m_pObjectTypes->addItem( "wedge", int( BlockShape::Wedge ) );
            m_pObjectTypes->addItem( "cylinder", int( BlockShape::Cylinder ) );
            m_pObjectTypes->addItem( "spike", int( BlockShape::Spike ) );
            m_pObjectTypes->addItem( "sphere", int( BlockShape::Sphere ) );
            m_pObjectTypes->addItem( "arch", int( BlockShape::Arch ) );
            m_pObjectTypes->addItem( "torus", int( BlockShape::Torus ) );
            m_pObjectTypes->setCurrentIndex( m_pObjectTypes->findData( int( pMap->Editing.GetBlockShape() ) ) );

            return;
        }

        m_pObjectCategories->addItem( "Point Entities" );
        auto *pProfile = m_GameProfiles.Find( pMap->strProfileID );

        if ( pMap->pClassCatalog )
        {
            for ( const auto &Definition : pMap->pClassCatalog->Classes )
                if ( Definition.KindValue == FGDClassKind::Point )
                    m_pObjectTypes->addItem( QString::fromStdString( Definition.strName ) );
        }

        if ( !m_pObjectTypes->count() )
            m_pObjectTypes->addItems( { pProfile && !pProfile->strDefaultPointClass.isEmpty() ? pProfile->strDefaultPointClass : QStringLiteral( "info_player_start" ), "path_corner", "path_track", "light_spot" } );

        m_pObjectTypes->setInsertPolicy( QComboBox::NoInsert );

        for ( int iLoopIndex = 0; iLoopIndex < m_pObjectTypes->count(); ++iLoopIndex )
            m_pObjectTypes->setItemData( iLoopIndex, EntitySearchKey( m_pObjectTypes->itemText( iLoopIndex ) ), CEntityCompleter::SEARCH_ROLE );

        if ( !dynamic_cast<CEntityCompleter *>( m_pObjectTypes->completer() ) )
        {
            m_pObjectTypes->setCompleter( new CEntityCompleter( *m_pObjectTypes ) );
            m_pObjectTypes->lineEdit()->setPlaceholderText( tr( "Search entities" ) );
        }

        if ( pMap->strPointClass.isEmpty() )
        {
            const auto strSuggested = pProfile ? pProfile->strDefaultPointClass : QString();
            const auto iIndex = m_pObjectTypes->findText( strSuggested, Qt::MatchFixedString );

            if ( iIndex >= 0 )
                pMap->strPointClass = m_pObjectTypes->itemText( iIndex );
            else if ( m_pObjectTypes->count() )
                pMap->strPointClass = m_pObjectTypes->itemText( 0 );
            else
                pMap->strPointClass = strSuggested.isEmpty() ? QString( "info_player_start" ) : strSuggested;
        }

        m_pObjectTypes->setEditText( pMap->strPointClass );
    }
}
