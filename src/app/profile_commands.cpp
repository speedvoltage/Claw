#include "pack_directory.h"
#include "main_window.h"

#include "assets/fgd.h"
#include "build_options.h"
#include "compile_staging.h"
#include "entity_class_search.h"
#include "map_views.h"
#include "map_window.h"
#include "../render/lighting_preview.h"
#include "../render/live_light_compiler.h"

#include <QComboBox>
#include <QCheckBox>
#include <QCoreApplication>
#include <QDockWidget>
#include <QDir>
#include <QFileInfo>
#include <QFormLayout>
#include <QInputDialog>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QSignalBlocker>
#include <QStatusBar>
#include <QThreadPool>
#include <QTimer>

#include <algorithm>

namespace claw
{

namespace
{

const GameProfile_t *PickProfile( QWidget &Parent, const GameProfiles_t &Profiles, const QString &strCurrentID, const QString &strMap )
{
    QStringList Names;
    int iCurrent = 0;

    for ( const auto &Profile : Profiles.Profiles )
    {
        if ( Profile.strID == strCurrentID )
            iCurrent = int( Names.size() );

        Names.push_back( Profile.strName );
    }

    bool bAccepted = false;
    const auto strName = QInputDialog::getItem( &Parent, QObject::tr( "Map Profile" ), QObject::tr( "Game profile for %1" ).arg( strMap ),
                                                Names, iCurrent, false, &bAccepted );

    if ( !bAccepted )
        return nullptr;

    const auto Selected = std::ranges::find( Profiles.Profiles, strName, &GameProfile_t::strName );

    return Selected == Profiles.Profiles.end() ? nullptr : &*Selected;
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
    MapAction( pMenu, "Refresh Resources", {}, [this]( CMapWindow &Window )
               {
                   RefreshArchives();
                   auto &Map = *Window.Map();

                   if ( const auto pProfile = m_GameProfiles.Find( Map.strProfileID ) )
                   {
                       const auto Problems = Map.TextureCatalog.ReloadWads( Map.TextureCatalog.LocalArchivePaths() );
                       Map.SkyRoots.clear();
                       ActivateMapProfile( Map, *pProfile );

                       for ( const auto &strError : Problems )
                           LogMessage( strError, QtWarningMsg );
                   }
               } );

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

const GameProfile_t *CMainWindow::ProfileForMap( const QString &strPath )
{
    if ( !strPath.isEmpty() )
    {
        const auto strID = m_Settings.Value( m_Settings.MapKey( "gameProfiles", strPath ) ).toString();

        if ( const auto *pProfile = m_GameProfiles.Find( strID ) )
            return pProfile;

        if ( m_GameProfiles.HasAlternativeProfile() )
            return PickProfile( *this, m_GameProfiles, m_GameProfiles.strDefaultID, QFileInfo( strPath ).fileName() );
    }

    return m_GameProfiles.Find( m_GameProfiles.strDefaultID );
}

void CMainWindow::ActivateMapProfile( OpenMap_t &Map, const GameProfile_t &Profile )
{
    if ( Map.strProfileID != Profile.strID )
    {
        Map.LastAutosave.reset();
        Map.pClassCatalog.reset();
        Map.strPointGroup.clear();
        Map.strPointClass.clear();
        Map.bPointClassEntered = false;
    }

    Map.Editing.SetConstructionLimit( Profile.Engine == GameEngine::Xash3D ? 32768 : 4096 );
    Map.strProfileID = Profile.strID;

    for ( auto pWindow : Windows( &Map ) )
        pWindow->Views()->SetTextureTransparency( Profile.TextureTransparency, Profile.nNullTransparency );

    Map.ProfileDiagnostics.clear();
    Map.SpritePreviews.clear();
    Map.nSpriteBytes = 0;
    Map.StudioPreviews.clear();
    Map.nStudioBytes = 0;
    LogMessage( tr( "Game configuration - %1" ).arg( Profile.strName ) );

    if ( Profile.FGDFiles.isEmpty() )
        LogMessage( tr( "No FGD configured. Using the built-in entity list. Add an FGD under Game Configurations > Game Data files." ) );

    for ( const auto &strPath : Profile.FGDFiles )
        LogMessage( tr( "Reading FGD - %1" ).arg( strPath ) );

    auto ClassResult = LoadProfileClasses( Profile );

    if ( auto pClasses = std::get_if<FGDCatalog_t>( &ClassResult ) )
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
        Map.ProfileDiagnostics.push_back( tr( "FGD error - %1" ).arg( Diagnostic( std::get<FGDDiagnostic_t>( ClassResult ) ) ) );

        if ( Map.pClassCatalog )
            Map.ProfileDiagnostics.push_back( "This map is using the last successfully loaded definitions for the profile." );
    }

    Map.Annotations.PathClasses.clear();
    CDocument::TransformKeys Keys;

    if ( Map.pClassCatalog )
    {
        for ( const auto &Definition : Map.pClassCatalog->Classes )
        {
            if ( Definition.KindValue == FGDClassKind::Base )
                continue;

            EntityTransformKeys_t Names;
            Names.strOrigin = Definition.KeyFor( "origin", "origin" );
            Names.strAngles = Definition.KeyFor( "angle", "angles" );
            Names.strScale = Definition.KeyFor( "scale", "scale" );

            if ( Names.strAngles == "angle" )
                Names.strAngles = "angles";

            if ( Names != EntityTransformKeys_t{} )
                Keys.emplace( FoldedEntityName( Definition.strName ), std::make_shared<const EntityTransformKeys_t>( std::move( Names ) ) );

            if ( Definition.KindValue == FGDClassKind::Point && Definition.HasFlag( FGDClassFlag::Path ) )
                Map.Annotations.PathClasses.insert( FoldedEntityName( Definition.strName ) );
        }
    }

    Map.Document.SetTransformKeys( std::move( Keys ) );
    Map.AutoGroupVersion.reset();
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

    if ( Map.Annotations.ActiveCordon() || !Map.Annotations.bUnknownVisible || !Map.HiddenAutoGroups.empty() )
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

void CMainWindow::ReloadChangedWads( OpenMap_t &Map, QTimer *pReload )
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

    auto fnReload = [Catalog = Map.TextureCatalog, pBase, Paths, iRevision, pOwner,
                     pEditor = QPointer<CMainWindow>( this ), pTimer = QPointer<QTimer>( pReload )]() mutable
    {
        auto Errors = Catalog.ReloadWads( Paths );
        auto fnPublish = [Catalog = std::move( Catalog ), pBase, iRevision, pOwner, Errors = std::move( Errors ), pEditor, pTimer]() mutable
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
        };

        QMetaObject::invokeMethod( QCoreApplication::instance(), std::move( fnPublish ), Qt::QueuedConnection );
    };

    QThreadPool::globalInstance()->start( std::move( fnReload ) );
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
        auto pWatcher = Map.pRADWatcher.get();
        auto pReload = new QTimer( pWatcher );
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
                     ReloadChangedWads( Map, pReload );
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

    std::map<std::string, std::string> PointLights;

    if ( Map.pClassCatalog )
    {
        for ( const auto &Class : Map.pClassCatalog->Classes )
        {
            if ( Class.KindValue != FGDClassKind::Point || !Class.HasFlag( FGDClassFlag::Light ) )
                continue;

            const auto strClass = FoldedEntityName( Class.strName );

            if ( strClass == "light" || strClass == "light_environment" || strClass == "light_spot" )
                continue;

            const auto Field = std::ranges::find_if( Class.Properties, []( const FGDProperty_t &Property )
                                                     {
                                                         return FoldedEntityName( Property.strKey ) == "_light";
                                                     } );
            PointLights[strClass] = Field != Class.Properties.end() && Field->DefaultValue ? *Field->DefaultValue : "255 255 255 200";
        }
    }

    Map.pTextureLights = ReadTextureLights( LightFiles, Compiled, &Map.Document, Configs, Map.TextureCatalog.GetImages(),
                                            Mounted, pCompiler, Profile.strID, Profile.Engine, std::move( PointLights ) );

    for ( auto pWindow : Windows( &Map ) )
        pWindow->Views()->SetTextureLights( Map.pTextureLights );
}

void CMainWindow::RememberMapProfile( const OpenMap_t &Map, const QString &strDestination )
{
    const auto &strPath = strDestination.isEmpty() ? Map.strFilePath : strDestination;

    if ( !strPath.isEmpty() )
        m_Settings.SetValue( m_Settings.MapKey( "gameProfiles", strPath ), Map.strProfileID );
}

void CMainWindow::ChooseMapProfile( CMapWindow &Window )
{
    const auto pMap = Window.Map();

    if ( const auto *pProfile = PickProfile( *this, m_GameProfiles, pMap->strProfileID, pMap->strTitle ) )
    {
        ActivateMapProfile( *pMap, *pProfile );
        RememberMapProfile( *pMap );
        UpdatePanels();
    }
}

void CMainWindow::EditProfiles()
{
    const bool bPending = m_Settings.Value( "Setup/profiles" ).toString() == "pending";
    const auto *pWindow = CurrentMapWindow();
    auto strSelectedID = pWindow ? pWindow->Map()->strProfileID : QString{};
    const bool bAccepted = EditGameProfiles( *this, m_GameProfiles, bPending, pWindow ? &strSelectedID : nullptr );

    if ( bAccepted )
        ApplyProfiles( strSelectedID, true );

    if ( bPending )
    {
        m_Settings.SetValue( "Setup/profiles", bAccepted ? "configured" : "skipped" );
        m_Settings.Sync();
    }
}

void CMainWindow::ApplyProfiles( const QString &strSelectedID, bool bReload )
{
    const auto *pActive = CurrentMapWindow();

    if ( !bReload && ( !pActive || pActive->Map()->strProfileID == strSelectedID ) )
        return;

    if ( bReload )
        SaveGameProfiles( m_Settings, m_GameProfiles );

    m_NullToolDirectories.clear();
    m_ToolNullImage = {};
    std::set<OpenMap_t *> Reloaded;

    for ( auto pWindow : Windows() )
    {
        auto &Map = *pWindow->Map();
        const bool bActive = pActive && pActive->Map().get() == &Map;

        if ( ( !bActive && !bReload ) || !Reloaded.insert( &Map ).second )
            continue;

        const auto *pProfile = m_GameProfiles.Find( bActive ? strSelectedID : Map.strProfileID );

        if ( !pProfile )
            pProfile = m_GameProfiles.Find( m_GameProfiles.strDefaultID );

        if ( pProfile )
        {
            ActivateMapProfile( Map, *pProfile );
            RememberMapProfile( Map );
        }
    }

    UpdatePanels();
}

void CMainWindow::UpdateObjectTypes( OpenMap_t *pMap )
{
    const QSignalBlocker Quiet( m_pObjectTypes );
    m_pObjectCategories->clear();
    m_pObjectTypes->clear();
    const bool bEntities = pMap && pMap->Tool == ViewTool::Entity;
    m_pObjectForm->setRowVisible( m_pRandomYaw, bEntities );
    const bool bBuilding = pMap && pMap->Tool == ViewTool::Block;

    for ( auto pField : { m_pObjectCategories, m_pObjectTypes } )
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
        m_pObjectTypes->addItem( "rock", int( BlockShape::Rock ) );
        m_pObjectTypes->addItem( "polygon", int( BlockShape::Polygon ) );
        m_pObjectTypes->addItem( "stairs", int( BlockShape::Stairs ) );
        m_pObjectTypes->addItem( "ramp", int( BlockShape::Ramp ) );
        m_pObjectTypes->addItem( "curved / spiral stairs", int( BlockShape::CurvedStairs ) );
        m_pObjectTypes->addItem( "curved / spiral ramp", int( BlockShape::CurvedRamp ) );
        m_pObjectTypes->addItem( "text", int( BlockShape::Text ) );
        m_pObjectTypes->setCurrentIndex( m_pObjectTypes->findData( int( pMap->Editing.GetBlockShape() ) ) );

        return;
    }

    m_pObjectCategories->addItem( "Point Entities" );
    auto pProfile = m_GameProfiles.Find( pMap->strProfileID );

    if ( pMap->pClassCatalog )
    {
        QMap<QString, QString> Titles;
        QSet<QString> Listed;

        for ( const auto &Group : pMap->pClassCatalog->ClassGroups )
            Titles.insert( QString::fromStdString( Group.strName ).toCaseFolded(), QString::fromStdString( Group.strTitle ) );

        for ( const auto &Definition : pMap->pClassCatalog->Classes )
        {
            if ( Definition.KindValue != FGDClassKind::Point || !Definition.Group || Definition.Group->empty() )
                continue;

            const auto strName = QString::fromStdString( *Definition.Group );
            const auto strID = strName.toCaseFolded();

            if ( Listed.contains( strID ) )
                continue;

            Listed.insert( strID );
            const auto strTitle = Titles.value( strID );
            m_pObjectCategories->addItem( strTitle.isEmpty() ? strName : strTitle, strID );
        }

        if ( !Listed.contains( pMap->strPointGroup ) )
            pMap->strPointGroup.clear();

        if ( !pMap->strPointGroup.isEmpty() )
            m_pObjectCategories->setCurrentIndex( m_pObjectCategories->findData( pMap->strPointGroup ) );

        for ( const auto &Definition : pMap->pClassCatalog->Classes )
        {
            if ( Definition.KindValue != FGDClassKind::Point )
                continue;

            if ( !pMap->strPointGroup.isEmpty() && ( !Definition.Group || QString::fromStdString( *Definition.Group ).toCaseFolded() != pMap->strPointGroup ) )
                continue;

            m_pObjectTypes->addItem( QString::fromStdString( Definition.strName ) );
            m_pObjectTypes->setItemData( m_pObjectTypes->count() - 1, QString::fromStdString( Definition.strTitle ), Qt::ToolTipRole );
        }

        if ( !pMap->strPointGroup.isEmpty() && !pMap->bPointClassEntered && m_pObjectTypes->findText( pMap->strPointClass, Qt::MatchFixedString ) < 0 )
            pMap->strPointClass.clear();
    }

    if ( !m_pObjectTypes->count() )
        m_pObjectTypes->addItems( { pProfile && !pProfile->strDefaultPointClass.isEmpty() ? pProfile->strDefaultPointClass : QStringLiteral( "info_player_start" ), "path_corner", "path_track", "light_spot" } );

    EnableEntityClassSearch( *m_pObjectTypes );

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
