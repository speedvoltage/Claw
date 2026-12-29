#include "main_window.h"
#include "texture_library.h"
#include "keyboard_shortcuts.h"
#include "asset_preview.h"

#include "assets/fgd.h"
#include "core/entity_editing.h"
#include "entity_properties.h"
#include "entity_picker_icon.h"
#include "object_properties.h"
#include "io/cordon.h"
#include "entity_colors.h"
#include "io/map_document.h"
#include "map_views.h"
#include "map_window.h"
#include "stock_entity_visuals.h"
#include "pack_directory.h"

#include <QApplication>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QMessageBox>
#include <QVBoxLayout>
#include <QFormLayout>
#include <QLabel>
#include <QPointer>
#include <QProcess>
#include <QFileInfo>
#include <QPushButton>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QCheckBox>
#include <QRandomGenerator>
#include <QMenu>
#include <QMdiArea>
#include <QStatusBar>

#include <algorithm>
#include <cmath>
#include <optional>
#include <set>
#include <string_view>

namespace claw
{

using std::optional;
using std::set;
using std::string_view;

class CEntityPicker final : public QObject
{
public:
    CEntityPicker( QWidget &Source, QStatusBar &Status, const QList<CMapWindow *> &Windows, std::function<void( EntityId )> fnPicked )
        : QObject( &Source ), m_pMap( Windows.first()->Map() ), m_pStatus( &Status ), m_fnPicked( std::move( fnPicked ) )
    {
        for ( auto pWindow : Windows )
            AddView( pWindow->Views() );

        // Peter: Native file dialogs bypass Qt's cursor and mouse routing when opened by a shortcut.
        QApplication::setAttribute( Qt::AA_DontUseNativeDialogs );
        QApplication::setOverrideCursor( QCursor( EntityPickerPixmap( Source.devicePixelRatioF() ), 3, 15 ) );
        qApp->installEventFilter( this );
        Status.showMessage( tr( "Pick an entity in a map view to copy its name. Press %1 to cancel." ).arg( ShortcutLabel( "viewport.cancel" ) ) );
    }

    ~CEntityPicker() override
    {
        Reset();
    }

    bool PickingFrom( const QWidget &Source ) const
    {
        return m_fnPicked && parent() == &Source;
    }

    void Cancel()
    {
        Reset();
        deleteLater();
    }

protected:
    bool eventFilter( QObject *pReceiver, QEvent *pEvent ) override
    {
        const auto Type = pEvent->type();

        if ( Type == QEvent::Show )
        {
            if ( auto pWindow = dynamic_cast<CMapWindow *>( pReceiver ); pWindow && pWindow->Map() == m_pMap )
                AddView( pWindow->Views() );

            return false;
        }

        if ( ( Type == QEvent::Hide && pReceiver == parent() ) || Type == QEvent::NonClientAreaMouseButtonPress )
        {
            Cancel();

            return false;
        }

        if ( ( Type == QEvent::ShortcutOverride || Type == QEvent::KeyPress ) && ShortcutMatches( "viewport.cancel", *static_cast<QKeyEvent *>( pEvent ) ) )
        {
            pEvent->accept();

            if ( Type == QEvent::KeyPress )
                Cancel();

            return true;
        }

        // Peter: Wait for delivery to the actual widget, after the window has routed the press.
        if ( ( Type != QEvent::MouseButtonPress && Type != QEvent::MouseButtonDblClick ) || !pReceiver->isWidgetType() )
            return false;

        const auto &Mouse = *static_cast<QMouseEvent *>( pEvent );
        optional<EntityId> Target;
        const bool bHandled = pReceiver == parent() || std::any_of( m_Views.begin(), m_Views.end(), [&]( const auto &pViews )
                                                                    {
                                                                        return pViews && pViews->TryPickEntity( pReceiver, Mouse, Target );
                                                                    } );

        auto fnPicked = m_fnPicked;
        Cancel();

        if ( Target && fnPicked )
            fnPicked( *Target );

        return bHandled;
    }

private:
    void AddView( MapViews *pViews )
    {
        if ( m_Views.contains( pViews ) )
            return;

        m_Views.append( pViews );
        pViews->SetEntityPicking( true );
    }

    void Reset()
    {
        if ( !m_fnPicked )
            return;

        m_fnPicked = {};
        qApp->removeEventFilter( this );
        QApplication::restoreOverrideCursor();
        QApplication::setAttribute( Qt::AA_DontUseNativeDialogs, m_bWidgetDialogs );

        for ( auto &pViews : m_Views )
            if ( pViews )
                pViews->SetEntityPicking( false );

        if ( m_pStatus )
            m_pStatus->clearMessage();
    }

    const bool m_bWidgetDialogs = QApplication::testAttribute( Qt::AA_DontUseNativeDialogs );
    std::shared_ptr<OpenMap_t> m_pMap;
    QList<QPointer<MapViews>> m_Views;
    QPointer<QStatusBar> m_pStatus;
    std::function<void( EntityId )> m_fnPicked;
};

namespace
{

std::string PropertyValue( const MapEntity_t &Entity, const char *pszKey )
{
    const auto Property = std::find_if( Entity.Properties.rbegin(), Entity.Properties.rend(), [&]( const auto &Pair )
                                        {
                                            return QString::fromStdString( Pair.first ).compare( pszKey, Qt::CaseInsensitive ) == 0;
                                        } );

    return Property == Entity.Properties.rend() ? std::string{} : Property->second;
}

const FGDClass_t *EntityClass( const OpenMap_t &Map, string_view strName )
{
    return Map.EntityClasses.Definition( Map.pClassCatalog, strName );
}

MapEntity_t NewEntity( const OpenMap_t &Map, const QString &strName )
{
    MapEntity_t Entity;
    Entity.strClassName = strName.trimmed().toStdString();
    Entity.pTransformKeys = Map.Document.ClassTransformKeys( Entity.strClassName );
    const auto *pDefinition = EntityClass( Map, Entity.strClassName );

    if ( !pDefinition )
        return Entity;

    for ( const auto &Property : pDefinition->Properties )
    {
        const auto strKey = QString::fromStdString( Property.strKey ).toCaseFolded();

        if ( strKey == "classname" || strKey == "origin" )
            continue;

        if ( !Property.Flags.empty() )
        {
            std::uint32_t iFlags{};

            for ( const auto &Choice : Property.Flags )
                if ( Choice.bEnabledByDefault )
                    iFlags |= Choice.iBit;

            if ( strKey == "spawnflags" )
            {
                // Peter: A new J.A.C.K. entity carries checked bits in both its
                // cached flag word and its editable key/value list.
                if ( iFlags )
                    Entity.Properties.emplace_back( "spawnflags", "" );

                SetEntitySpawnFlags( Entity, iFlags );
            }
            else if ( iFlags )
                Entity.Properties.emplace_back( Property.strKey, std::to_string( iFlags ) );
        }
        else if ( Property.DefaultValue && !Property.DefaultValue->empty() )
        {
            Entity.Properties.emplace_back( Property.strKey, *Property.DefaultValue );
        }
    }

    return Entity;
}

Bounds_t LocalPointBounds( const FGDClass_t *pDefinition, const PointEntityAsset_t &Asset )
{
    if ( pDefinition && pDefinition->VisualHelper &&
         ( !Asset.strPath.isEmpty() || Asset.bAssetField || pDefinition->VisualHelper == FGDVisualHelper::IconSprite ) )
        return pDefinition->Bounds.value_or( DEFAULT_POINT_ENTITY_BOUNDS );

    if ( Asset.bExpectsSprite && !Asset.strPath.endsWith( ".mdl", Qt::CaseInsensitive ) )
        return SPRITE_ENTITY_BOUNDS;

    return pDefinition && pDefinition->Bounds ? *pDefinition->Bounds : DEFAULT_POINT_ENTITY_BOUNDS;
}

QString SpriteKey( const PointEntityAsset_t &Asset )
{
    auto strKey = ( Asset.strPath + QChar( 0 ) + Asset.strHelperSource + QChar( 0 ) + Asset.strStockIcon ).toCaseFolded();

    if ( Asset.LightIconColor )
        strKey += QStringLiteral( "\0light" );

    return strKey;
}

Bounds_t SpriteBounds( const PointSpriteView_t &Sprite, Vec3 vecOrigin )
{
    const auto Size = Sprite.pPreview->FramesValue.front().Image.size();
    // Peter: The sprite can turn toward the camera. Its selection box must
    // contain the longest side in all three views, even for wide sprites.
    const double dblRadius = std::max( Size.width(), Size.height() ) * Sprite.dblScale * 0.5;
    const Vec3 vecHalf{ dblRadius, dblRadius, dblRadius };

    return { vecOrigin - vecHalf, vecOrigin + vecHalf };
}

PointEntityView_t PointView( const MapEntity_t &Entity, const FGDClass_t *pDefinition, const PointEntityAsset_t &Asset,
                             Vec3 vecOrigin, bool bSelected )
{
    const auto Local = LocalPointBounds( pDefinition, Asset );
    PointEntityView_t View{ Entity.ID, vecOrigin, { vecOrigin + Local.vecMins, vecOrigin + Local.vecMaxs }, { 0.25, 0.75, 1.0 }, bSelected, {} };
    View.Direction = ScriptedSequenceDirection( Entity );
    View.bLight = pDefinition && pDefinition->HasFlag( FGDClassFlag::Light );

    if ( bSelected && pDefinition && pDefinition->HasFlag( FGDClassFlag::Radius ) )
    {
        const auto dblRadius = EntityNumber( Entity, "radius", 0 );

        if ( dblRadius >= 1 && dblRadius <= std::numeric_limits<float>::max() / 4 )
            View.dblRadius = dblRadius;
    }

    if ( pDefinition && pDefinition->HasFlag( FGDClassFlag::Angle ) )
        View.Direction = EntityDirection( Entity );

    if ( Asset.LightIconColor )
    {
        View.vecColor = *Asset.LightIconColor;
    }
    else if ( View.bLight )
    {
        View.vecColor = ParseLightColorBrightness( EntityProperty( Entity, "_light" ) ).vecColor;
    }
    else if ( pDefinition && pDefinition->Color )
    {
        const auto Color = *pDefinition->Color;
        View.vecColor = { Color[0] / 255.0, Color[1] / 255.0, Color[2] / 255.0 };
    }

    return View;
}

optional<PointSpriteView_t> PointSprite( OpenMap_t &Map, const MapEntity_t &Entity,
                                         const GameProfile_t &Profile, const PointEntityAsset_t &Asset )
{
    const auto strKey = SpriteKey( Asset );
    auto Cached = Map.SpritePreviews.constFind( strKey );

    if ( Cached == Map.SpritePreviews.cend() )
    {
        if ( Map.SpritePreviews.size() >= 512 )
            return {};

        QString strError;
        auto pPreview = ReadSpritePreviewFile( ResolveEntityAssetFile( Profile, Asset ), &strError, Asset.LightIconColor.has_value() );

        if ( pPreview )
        {
            std::size_t nDecodedBytes = 0;

            for ( const auto &Frame : pPreview->FramesValue )
                nDecodedBytes += std::size_t( Frame.Image.sizeInBytes() );

            if ( nDecodedBytes <= 256u * 1024 * 1024 - Map.nSpriteBytes )
            {
                Map.nSpriteBytes += nDecodedBytes;
            }
            else
            {
                pPreview.reset();
                strError = QStringLiteral( "the map's sprite image budget was reached" );
            }
        }

        if ( !pPreview )
            Map.ProfileDiagnostics.push_back( QString( "%1 - %2" ).arg( Asset.strPath, strError ) );

        Cached = Map.SpritePreviews.insert( strKey, std::move( pPreview ) );
    }

    if ( !Cached.value() )
        return {};

    return MakePointSpriteView( Cached.value(), Entity, Asset );
}

constexpr std::size_t STUDIO_CACHE_BYTES = 256u * 1024 * 1024;

QString ModelKey( const PointEntityAsset_t &Asset )
{
    return ( Asset.strPath + QChar( 0 ) + Asset.strHelperSource ).toCaseFolded();
}

Bounds_t LocalPointBounds( const OpenMap_t &Map, const MapEntity_t &Entity )
{
    const auto *pDefinition = EntityClass( Map, Entity.strClassName );
    const auto Asset = ResolvePointEntityAsset( Entity, pDefinition );

    // Peter: Use the same prepared image and sequence as the viewport. The
    // authored box remains available when the profile cannot resolve the asset.
    if ( pDefinition && pDefinition->VisualHelper )
    {
        if ( Asset.strPath.endsWith( ".spr", Qt::CaseInsensitive ) )
        {
            if ( const auto pPreview = Map.SpritePreviews.value( SpriteKey( Asset ) ); pPreview && !pPreview->FramesValue.empty() )
                return SpriteBounds( MakePointSpriteView( pPreview, Entity, Asset ), {} );
        }
        else if ( Asset.strPath.endsWith( ".mdl", Qt::CaseInsensitive ) )
        {
            if ( const auto pPreview = Map.StudioPreviews.value( ModelKey( Asset ) ) )
                if ( const auto Bounds = MakePointStudioView( pPreview, Entity, Asset ).AnimationBounds( {} ) )
                    return *Bounds;
        }
    }

    return LocalPointBounds( pDefinition, Asset );
}

PointEntityAsset_t SelectedModel( const OpenMap_t &Map )
{
    if ( Map.PointSelection.size() != 1 || !Map.Editing.GetSelection().empty() )
        return {};

    const auto pEntity = Map.Document.FindEntity( *Map.PointSelection.begin() );

    if ( !pEntity )
        return {};

    const auto Asset = ResolvePointEntityAsset( *pEntity, EntityClass( Map, pEntity->strClassName ) );

    if ( !Asset.strPath.endsWith( ".mdl", Qt::CaseInsensitive ) )
        return {};

    return Asset;
}

optional<PointStudioView_t> PointStudio( OpenMap_t &Map, const MapEntity_t &Entity,
                                         const GameProfile_t &Profile, const PointEntityAsset_t &Asset )
{
    const auto strKey = ModelKey( Asset );
    auto Cached = Map.StudioPreviews.constFind( strKey );

    if ( Cached == Map.StudioPreviews.cend() )
    {
        if ( Map.StudioPreviews.size() >= 512 )
            return {};

        QString strModel;
        auto pPreview = ReadEntityStudioPreview( Profile, Asset, &strModel );

        if ( strModel.isEmpty() )
        {
            Map.ProfileDiagnostics.push_back( QString( "%1 - model not found. Check Game Directory and Mod Directory in Game Configurations." ).arg( Asset.strPath ) );
        }
        else if ( !pPreview )
        {
            Map.ProfileDiagnostics.push_back( QString( "%1 - could not read this studio model." ).arg( strModel ) );
        }
        else if ( pPreview->nBytes > STUDIO_CACHE_BYTES - Map.nStudioBytes )
        {
            Map.ProfileDiagnostics.push_back( QString( "%1 - the map's studio preview budget was reached" ).arg( Asset.strPath ) );
            pPreview.reset();
        }
        else
        {
            Map.nStudioBytes += pPreview->nBytes;
        }

        Cached = Map.StudioPreviews.insert( strKey, std::move( pPreview ) );
    }

    if ( !Cached.value() )
        return {};

    auto Studio = MakePointStudioView( Cached.value(), Entity, Asset );
    bool bHasTriangles{};
    Studio.VisitMeshes( [&]( const StudioMesh_t &Mesh, const StudioTexture_t * )
                        {
                            bHasTriangles |= !Mesh.Triangles.empty();
                        } );

    return bHasTriangles ? optional( std::move( Studio ) ) : std::nullopt;
}

set<EntityId> PropertiesSelection( const OpenMap_t &Map )
{
    if ( !Map.PointSelection.empty() )
        return Map.Editing.GetSelection().empty() ? Map.PointSelection : set<EntityId>{};

    if ( Map.Editing.GetSelectionLevel() == SelectionLevel::Solids )
        return {};

    set<EntityId> Owners;

    for ( auto Brush : Map.Editing.GetSelection() )
    {
        const auto Owner = Map.Document.OwnerOf( Brush );

        if ( !Owner )
            return {};

        Owners.insert( *Owner );
    }

    return Owners;
}

}

void CMainWindow::UpdateModelActions( const OpenMap_t &Map )
{
    const bool bModel = !SelectedModel( Map ).strPath.isEmpty();
    m_pViewModel->setEnabled( bModel );
    m_pReloadModel->setEnabled( bModel );
}

void CMainWindow::UseSelectedModel( OpenMap_t &Map, bool bReload )
{
    const auto Asset = SelectedModel( Map );
    const auto pProfile = m_GameProfiles.Find( Map.strProfileID );

    if ( !pProfile || Asset.strPath.isEmpty() )
        return;

    if ( bReload )
        RefreshArchives();

    const auto strModel = ResolveEntityAssetFile( *pProfile, Asset );

    if ( strModel.isEmpty() )
    {
        QMessageBox::warning( this, tr( "Model unavailable" ), tr( "Could not find %1 in the active game profile." ).arg( Asset.strPath ) );

        return;
    }

    if ( !bReload )
    {
        const QFileInfo Viewer( pProfile->ResourcePath( pProfile->strModelViewer ) );
        QString strNotice;

        if ( pProfile->strModelViewer.isEmpty() )
            strNotice = tr( "Choose an external model viewer in Options > Build Programs." );
        else if ( !QFileInfo( strModel ).isFile() )
            strNotice = tr( "This model is in an archive. An external viewer needs a loose file." );
        else if ( !Viewer.isFile() || !Viewer.isExecutable() ||
                  !QProcess::startDetached( Viewer.absoluteFilePath(), { strModel }, Viewer.absolutePath() ) )
            strNotice = tr( "Could not start %1. Check Options > Build Programs." ).arg( Viewer.fileName() );
        else
            return;

        auto pDialog = new QDialog( this );
        pDialog->setAttribute( Qt::WA_DeleteOnClose );
        pDialog->setWindowTitle( tr( "View Model - %1" ).arg( Asset.strPath ) );
        auto pLayout = new QVBoxLayout( pDialog );
        auto pPreview = new CAssetPreview( pDialog );
        pPreview->ShowModel( strModel, Map.Document.FindEntity( *Map.PointSelection.begin() ), &Asset, pProfile );
        pLayout->addWidget( pPreview, 1 );
        auto pNotice = new QLabel( strNotice );
        pNotice->setTextFormat( Qt::PlainText );
        pNotice->setWordWrap( true );
        pLayout->addWidget( pNotice );
        pDialog->resize( 580, 520 );
        pDialog->show();

        return;
    }

    // Peter: Read the model and its companions before replacing any working preview.
    const auto pModel = ReadEntityStudioPreview( *pProfile, Asset );
    const auto strKey = ModelKey( Asset );
    const auto pPrevious = Map.StudioPreviews.value( strKey );
    const auto nOtherBytes = Map.nStudioBytes - ( pPrevious ? pPrevious->nBytes : 0 );

    if ( !pModel || pModel->BodyParts.empty() || pModel->nBytes > STUDIO_CACHE_BYTES - nOtherBytes ||
         ( !Map.StudioPreviews.contains( strKey ) && Map.StudioPreviews.size() >= 512 ) ||
         ( pPrevious && !pPrevious->Textures.empty() && pModel->Textures.empty() ) )
    {
        statusBar()->showMessage( tr( "Cannot reload %1. Check the model, companion files and preview size." ).arg( Asset.strPath ), 6000 );

        return;
    }

    if ( pPrevious )
    {
        for ( const auto &Sequence : pModel->Sequences )
        {
            if ( Sequence.bAvailable )
                continue;

            const int iPrevious = pPrevious->SequenceIndex( Sequence.strLabel, -1 );

            if ( iPrevious >= 0 && pPrevious->Sequences[iPrevious].bAvailable )
            {
                statusBar()->showMessage( tr( "Cannot reload animation %1. Check the model's sequence files." ).arg( Sequence.strLabel ), 6000 );

                return;
            }
        }
    }

    Map.StudioPreviews.insert( strKey, pModel );
    Map.nStudioBytes = nOtherBytes + pModel->nBytes;
    UpdatePointEntities( Map );
    statusBar()->showMessage( tr( "Reloaded %1" ).arg( Asset.strPath ), 4000 );
}

void CMainWindow::InitializeEntityCommands( QMenu *pEditMenu, QMenu *pToolsMenu )
{
    m_pViewModel = MapAction( nullptr, tr( "View Model..." ), {}, [this]( CMapWindow &Window )
                              {
                                  UseSelectedModel( *Window.Map(), false );
                              } );
    m_pReloadModel = MapAction( nullptr, tr( "Reload Model" ), {}, [this]( CMapWindow &Window )
                                {
                                    UseSelectedModel( *Window.Map(), true );
                                } );

    auto pColors = MapAction( pEditMenu, tr( "Choose Entity Color" ), QKeySequence( "C" ), [this]( CMapWindow &Window )
                              {
                                  const auto pMap = Window.Map();
                                  auto IDs = pMap->PointSelection;

                                  for ( const auto Brush : pMap->Editing.GetSelection() )
                                      if ( auto Owner = pMap->Document.OwnerOf( Brush ) )
                                          IDs.insert( *Owner );

                                  std::map<EntityId, FGDProperty_t> Fields;

                                  for ( auto ID : IDs )
                                  {
                                      const auto *pEntity = pMap->Document.FindEntity( ID );

                                      if ( !pEntity )
                                          continue;

                                      if ( const auto *pField = PreferredEntityColor( EntityClass( *pMap, pEntity->strClassName ) ) )
                                          Fields.emplace( ID, *pField );
                                      else if ( pEntity->strClassName == "light" || pEntity->strClassName.starts_with( "light_" ) )
                                          Fields.emplace( ID, FGDProperty_t{ "_light", "color255", "Light", "255 255 255 200" } );
                                      else if ( pEntity->strClassName.starts_with( "prop_" ) || !PropertyValue( *pEntity, "model" ).empty() ||
                                                !PropertyValue( *pEntity, "rendercolor" ).empty() )
                                          Fields.emplace( ID, FGDProperty_t{ "rendercolor", "color255", "FX Color", "255 255 255" } );
                                  }

                                  if ( const auto Edit = EditEntityColors( *this, pMap->Document, Fields ) )
                                      RefreshDocument( pMap->Document, *Edit );
                              } );

    pColors->setObjectName( "ChooseEntityColor" );
    m_pObjectProperties = MapAction( pEditMenu, "Object Properties...", {},
                                     [this]( CMapWindow &Window )
                                     {
                                         EditObjectProperties( Window );
                                     } );
    m_pObjectProperties->setShortcuts( { QKeySequence( "Alt+Return" ), QKeySequence( "Alt+Enter" ) } );
    m_pTieEntity = MapAction( pToolsMenu, "Tie to Entity...", QKeySequence( "Ctrl+T" ),
                              [this]( CMapWindow &Window )
                              {
                                  TieSelectedBrushes( Window );
                              } );
    m_pReturnToWorld = MapAction( pToolsMenu, "Move to World", QKeySequence( "Ctrl+Shift+W" ),
                                  [this]( CMapWindow &Window )
                                  {
                                      ReturnSelectedBrushesToWorld( Window );
                                  } );
    MapAction( pToolsMenu, "Connect Entities...", {}, [this]( CMapWindow &Window )
               {
                   ConnectEntities( Window );
               } );
}

void CMainWindow::ConnectEntities( CMapWindow &Window )
{
    const auto pMap = Window.Map();
    auto &Map = *pMap;
    auto &Document = Map.Document;
    const auto Brushes = Map.Editing.GetSelection();
    const auto Points = Map.PointSelection;
    const auto Pair = Map.ConnectionPair( Brushes, Points );

    if ( Pair.size() != 2 )
    {
        statusBar()->showMessage( "Select exactly two different entities without world brushes.", 5000 );
        return;
    }

    const auto Revision = Document.Version();
    const auto pCatalog = Map.pClassCatalog;
    const auto fnSchema = [&Map]( const MapEntity_t &Entity, string_view strKey )
    {
        return Map.FGDLinkRole( Entity, strKey );
    };
    const auto Reserved = ReservedLinkNames( Document, fnSchema, [pDefinition = EntityClass( Map, "multi_manager" )]( const MapEntity_t &Entity, string_view strKey )
                                             {
                                                 return ManagerTargetName( Entity, strKey, pDefinition );
                                             } );

    struct Endpoint_t
    {
        EntityId ID;
        QString strLabel;
        QStringList Fields;
        std::string strName;
        bool bNewName{};
        bool bShared{};
    };

    std::array<Endpoint_t, 2> Endpoints;
    int iIndex = 0;

    for ( auto ID : Pair )
    {
        const auto pEntity = Document.FindEntity( ID );

        if ( !pEntity || pEntity->IsPoint() != Points.contains( ID ) )
            return;

        auto &Endpoint = Endpoints[iIndex++];
        Endpoint.ID = ID;
        Endpoint.strLabel = QString( "%1 (#%2)" ).arg( QString::fromStdString( pEntity->strClassName ) ).arg( ID.nNumber );
        Endpoint.strName = EntityProperty( *pEntity, "targetname" );
        Endpoint.bNewName = Endpoint.strName.empty();

        if ( Endpoint.bNewName )
        {
            Endpoint.strName = CEntityNameAllocator( Reserved ).Next( pEntity->strClassName );
        }
        else
        {
            const auto &Named = Map.CurrentEntityTargets().Named;
            const auto Found = Named.find( FoldedEntityName( Endpoint.strName ) );
            Endpoint.bShared = Found == Named.end() || Found->second.size() != 1;
            Endpoint.strLabel += "  " + QString::fromStdString( Endpoint.strName );
        }

        const auto strClass = FoldedEntityName( pEntity->strClassName );

        if ( strClass == "multi_manager" )
            continue;

        if ( const auto pClass = EntityClass( Map, strClass ) )
        {
            for ( const auto &Field : pClass->Properties )
            {
                const auto strKey = FoldedEntityName( Field.strKey );

                if ( strKey == "master" || strKey == "killtarget" || Map.FGDLinkRole( *pEntity, Field.strKey ) != EntityLinkRole::Target )
                    continue;

                if ( strKey == "target" )
                    Endpoint.Fields.prepend( QString::fromStdString( Field.strKey ) );
                else
                    Endpoint.Fields.append( QString::fromStdString( Field.strKey ) );
            }
        }
        else
        {
            static const set<std::string> Sources{ "func_button", "func_rot_button", "func_door", "func_door_rotating", "trigger_once",
                                                   "trigger_multiple", "trigger_relay", "trigger_auto" };

            if ( Sources.contains( strClass ) )
                Endpoint.Fields.append( "target" );
            else if ( const auto Key = Map.Annotations.PathKey( *pEntity ); !Key.empty() )
                Endpoint.Fields.append( QString::fromUtf8( Key.data(), qsizetype( Key.size() ) ) );
        }
    }

    if ( Endpoints[0].Fields.isEmpty() && Endpoints[1].Fields.isEmpty() )
    {
        statusBar()->showMessage( "Neither selected class has a supported target field. Check the active FGD.", 6000 );
        return;
    }

    auto pSource = &Endpoints[0];
    auto pDestination = &Endpoints[1];

    if ( Map.FirstConnectionEntity == pDestination->ID || ( !Map.FirstConnectionEntity &&
                                                            ( pSource->Fields.isEmpty() || ( !pDestination->Fields.isEmpty() && !pSource->bNewName && pDestination->bNewName ) ) ) )
        std::swap( pSource, pDestination );

    QPointer<CMapWindow> pGuard( &Window );
    QDialog Dialog( this );
    Dialog.setWindowTitle( "Connect Entities" );
    QFormLayout Layout( &Dialog );
    QLabel Source;
    QComboBox Fields;
    QLabel Destination;
    QLabel Name;
    QLabel Notice;
    QCheckBox Overwrite( "Replace the existing link" );
    QPushButton Swap( "Swap" );
    QDialogButtonBox Buttons( QDialogButtonBox::Ok | QDialogButtonBox::Cancel );

    for ( auto pLabel : { &Source, &Destination, &Name, &Notice } )
        pLabel->setTextFormat( Qt::PlainText );

    Notice.setWordWrap( true );
    Swap.setAutoDefault( false );
    Layout.addRow( "Source", &Source );
    Layout.addRow( "Target field", &Fields );
    Layout.addRow( "Destination", &Destination );
    Layout.addRow( "Target name", &Name );
    Layout.addRow( &Notice );
    Layout.addRow( &Overwrite );
    Layout.addRow( &Swap, &Buttons );

    const auto fnCurrent = [&]
    {
        return pGuard && ActiveViews() == pGuard->Views() && pGuard->Map() == pMap && Map.pClassCatalog == pCatalog &&
               Document.Version() == Revision && Brushes == Map.Editing.GetSelection() && Points == Map.PointSelection &&
               Document.FindEntity( pSource->ID ) && Document.FindEntity( pDestination->ID );
    };

    const auto fnUpdate = [&]
    {
        auto pOk = Buttons.button( QDialogButtonBox::Ok );
        pOk->setEnabled( false );
        Overwrite.hide();

        if ( !fnCurrent() )
        {
            Notice.setText( "The selection or map changed. Reopen Connect Entities." );
            return;
        }

        if ( Fields.currentIndex() < 0 )
            Notice.setText( "This source has no supported target field. Swap the entities." );
        else if ( const auto *pszError = EntityNameError( pDestination->strName ) )
            Notice.setText( tr( "Target name - %1" ).arg( QString::fromUtf8( pszError ) ) );
        else if ( pDestination->bShared )
            Notice.setText( "This name would activate several entities. Give the destination a unique name first." );
        else if ( !IsLiteralEntityName( pDestination->strName ) || pDestination->strName.size() > 254 )
            Notice.setText( "Assign a valid, literal target name in Object Properties first." );
        else
        {
            const auto Previous = EntityProperty( *Document.FindEntity( pSource->ID ), Fields.currentText().toStdString() );

            if ( Previous == pDestination->strName )
            {
                Notice.setText( "These entities are already connected." );
                return;
            }

            Overwrite.setVisible( !Previous.empty() );
            Notice.setText( Previous.empty() ? QString{} : QString( "The source will stop targeting '%1'." ).arg( QString::fromStdString( std::string( Previous ) ) ) );
            pOk->setEnabled( Previous.empty() || Overwrite.isChecked() );
        }
    };
    const auto fnShowPair = [&]
    {
        Source.setText( pSource->strLabel );
        Destination.setText( pDestination->strLabel );
        Name.setText( QString::fromStdString( pDestination->strName ) + ( pDestination->bNewName ? " (new)" : "" ) );
        Fields.clear();
        Fields.addItems( pSource->Fields );
        fnUpdate();
    };

    connect( &Swap, &QPushButton::clicked, &Dialog, [&]
             {
                 std::swap( pSource, pDestination );
                 fnShowPair();
             } );
    connect( &Fields, &QComboBox::currentIndexChanged, &Dialog, [&]
             {
                 Overwrite.setChecked( false );
                 fnUpdate();
             } );
    connect( &Overwrite, &QCheckBox::toggled, &Dialog, fnUpdate );
    connect( &Buttons, &QDialogButtonBox::accepted, &Dialog, &QDialog::accept );
    connect( &Buttons, &QDialogButtonBox::rejected, &Dialog, &QDialog::reject );
    fnShowPair();

    if ( Dialog.exec() != QDialog::Accepted )
        return;

    if ( !fnCurrent() )
    {
        statusBar()->showMessage( "The map or selection changed. Reopen Connect Entities.", 5000 );
        return;
    }

    fnUpdate();

    if ( !Buttons.button( QDialogButtonBox::Ok )->isEnabled() )
        return;

    auto Replacement = *Document.FindEntity( pSource->ID );
    AssignEntityProperty( Replacement, Fields.currentText().toStdString(), pDestination->strName );
    std::map<EntityId, std::string> Names;

    if ( pDestination->bNewName )
        Names.emplace( pDestination->ID, pDestination->strName );

    if ( const auto Result = ReplaceEntity( Document, pSource->ID, std::move( Replacement ), {}, Names ) )
        RefreshDocument( Document, *Result );
    else
        statusBar()->showMessage( "Could not connect the entities. No changes were made.", 5000 );
}

OpenMap_t::OpenMap_t()
{
    Document.SetEntityNameRules( [this]( const MapEntity_t &Entity, string_view strKey )
                                 {
                                     return FGDLinkRole( Entity, strKey );
                                 },
                                 [this]( const MapEntity_t &Entity, string_view strKey )
                                 {
                                     return ManagerTarget( Entity, strKey );
                                 } );
}

Bounds_t OpenMap_t::PointEntityBounds( const MapEntity_t &Entity ) const
{
    const auto Local = LocalPointBounds( *this, Entity );
    const auto vecOrigin = EntityOrigin( Entity ).value_or( Vec3{} );

    return { vecOrigin + Local.vecMins, vecOrigin + Local.vecMaxs };
}

EntityLinkRole OpenMap_t::FGDLinkRole( const MapEntity_t &Entity, string_view strKey ) const
{
    return EntityClasses.Role( pClassCatalog, Entity.strClassName, strKey );
}

optional<string_view> OpenMap_t::ManagerTarget( const MapEntity_t &Entity, string_view strKey ) const
{
    return ManagerTargetName( Entity, strKey, pClassCatalog ? pClassCatalog->Find( "multi_manager" ) : nullptr );
}

const EntityTargets_t &OpenMap_t::CurrentEntityTargets()
{
    if ( !pEntityTargets || pEntityTargets->Version != Document.Version() || pEntityTargets->pCatalog != pClassCatalog )
    {
        pEntityTargets = std::make_unique<EntityTargets_t>( Document, [this]( const MapEntity_t &Entity, string_view strKey )
                                                            {
                                                                return FGDLinkRole( Entity, strKey );
                                                            },
                                                            pClassCatalog, std::span<const MapEntity_t>{}, &EntityClasses );
        pEntityMotion.reset();
    }

    return *pEntityTargets;
}

bool OpenMap_t::PointEntityScalable( const MapEntity_t &Entity ) const
{
    const auto *pDefinition = EntityClass( *this, Entity.strClassName );

    return pDefinition && !pDefinition->HasFlag( FGDClassFlag::NoScale ) && std::ranges::any_of( pDefinition->Properties, []( const FGDProperty_t &P )
                                                                                                 {
                                                                                                     return FoldedEntityName( P.strKey ) == "scale" || FoldedEntityName( P.strType ) == "scale";
                                                                                                 } );
}

Vec3 TransformSelectionPivot( const OpenMap_t &Map, Bounds_t Bounds )
{
    if ( Map.Editing.GetSelection().empty() && Map.PointSelection.size() == 1 )
    {
        if ( const auto *pEntity = Map.Document.FindEntity( *Map.PointSelection.begin() ) )
        {
            const auto Local = LocalPointBounds( Map, *pEntity );

            return EntityOrigin( *pEntity ).value_or( Vec3{} ) + ( Local.vecMins + Local.vecMaxs ) * 0.5;
        }
    }

    return ( Bounds.vecMins + Bounds.vecMaxs ) * 0.5;
}

void CMainWindow::UpdateBrushEntityColors( OpenMap_t &Map )
{
    BrushEntityColors Colors;

    if ( Map.pClassCatalog )
    {
        for ( const auto &[ID, pEntity] : Map.Document.Entities() )
        {
            if ( pEntity->IsPoint() )
                continue;

            const auto *pDefinition = EntityClass( Map, pEntity->strClassName );

            if ( pDefinition && pDefinition->Color )
                Colors.emplace( ID, *pDefinition->Color );
        }
    }

    if ( Map.pBrushEntityColors ? *Map.pBrushEntityColors == Colors : Colors.empty() )
        return;

    Map.pBrushEntityColors = std::make_shared<const BrushEntityColors>( std::move( Colors ) );

    for ( auto pWindow : Windows( &Map ) )
        pWindow->Views()->SetBrushEntityColors( Map.pBrushEntityColors );
}

void CMainWindow::UpdatePointEntities( OpenMap_t &Map )
{
    const auto nDiagnosticCount = Map.ProfileDiagnostics.size();
    auto pDisplay = std::make_shared<PointEntityDisplay_t>();
    pDisplay->bDuplicate = Map.Editing.Overlay().bDuplicate;
    pDisplay->RotationPreview = Map.Editing.PointRotationPreview();
    pDisplay->ScalePreview = Map.Editing.PointScalePreview();
    const auto &PointTransform = pDisplay->ScalePreview ? pDisplay->ScalePreview : pDisplay->RotationPreview;
    pDisplay->dblMotionStartSeconds = Map.Annotations.dblMotionStartSeconds;
    const auto &Targets = Map.CurrentEntityTargets();
    const auto &DragValue = Map.Annotations.DragValue;

    if ( DragValue && DragValue->KindValue == MapAnnotationDrag_t::Kind::PointMove && !DragValue->bClone && DragValue->vecStart != DragValue->vecCurrent )
    {
        const auto fnMoveLightInput = [&]( EntityId ID )
        {
            if ( !Targets.LightingPositionInputs.contains( ID ) )
                return;

            const auto *pEntity = Map.Document.FindEntity( ID );
            const auto Origin = pEntity ? EntityOrigin( *pEntity ) : std::nullopt;

            if ( Origin )
                pDisplay->LightingDrag.emplace( ID, *Origin + ( DragValue->vecCurrent - DragValue->vecStart ) );
        };

        if ( DragValue->bGroupMove )
        {
            for ( const auto ID : Map.PointSelection )
                fnMoveLightInput( ID );
        }
        else
        {
            fnMoveLightInput( DragValue->Entity );
        }
    }

    if ( Map.Annotations.bPreviewMotion )
    {
        if ( !Map.pEntityMotion )
        {
            auto pMotion = std::make_shared<CEntityMotionSet>();

            for ( const auto &[ID, Frame] : Targets.BrushFrames )
                pMotion->Add( *Map.Document.FindEntity( ID ), Frame, Targets );

            Map.pEntityMotion = std::move( pMotion );
        }

        pDisplay->pMotion = Map.pEntityMotion;
    }

    if ( PointTransform )
    {
        for ( const auto ID : Map.PointSelection )
        {
            if ( !Targets.LightingPositionInputs.contains( ID ) )
                continue;

            const auto *pEntity = Map.Document.FindEntity( ID );

            if ( const auto Origin = pEntity ? EntityOrigin( *pEntity ) : std::nullopt )
            {
                const auto vecMoved = PointTransform->Apply( *Origin );

                if ( vecMoved != *Origin )
                    pDisplay->LightingDrag.emplace( ID, vecMoved );
            }
        }
    }

    std::map<const MapEntity_t *, Vec3> Positions;
    const auto &SelectedBrushes = Map.Editing.GetSelection();
    auto OriginOwner = SelectedBrushes.empty() ? optional<EntityId>{} : Map.Document.OwnerOf( *SelectedBrushes.begin() );

    if ( !Map.PointSelection.empty() || ( OriginOwner && !std::ranges::all_of( SelectedBrushes, [&]( ObjectID_t Brush )
                                                                               {
                                                                                   return Map.Document.OwnerOf( Brush ) == OriginOwner;
                                                                               } ) ) )
        OriginOwner.reset();

    const auto fnAddLabel = [&]( const MapEntity_t &Entity, Bounds_t Bounds, bool bSelected )
    {
        auto strName = QString::fromStdString( Entity.strClassName );
        const auto strTarget = QString::fromUtf8( EntityProperty( Entity, "targetname" ) ).trimmed();

        if ( !strTarget.isEmpty() )
            strName += QStringLiteral( " (" ) + strTarget + QLatin1Char( ')' );

        pDisplay->Labels.push_back( { Bounds, strName, bSelected, Entity.IsPoint() ? std::nullopt : optional( Entity.ID ) } );
    };

    const MapEntity_t *pExtendedPath = nullptr;
    Vec3 vecExtension{};
    Map.DecalOrigins.clear();
    const auto *pProfile = m_GameProfiles.Find( Map.strProfileID );

    for ( const auto &[ID, pEntity] : Map.Document.Entities() )
    {
        const auto *pDefinition = EntityClass( Map, pEntity->strClassName );

        if ( pDefinition && pDefinition->HasFlag( FGDClassFlag::Alpha ) )
            pDisplay->AlphaEntities.insert( ID );

        if ( !pEntity->IsPoint() )
        {
            if ( std::ranges::all_of( pEntity->Solids, [&]( const MapSolid_t &Solid )
                                      {
                                          const auto *pBrush = std::get_if<ObjectID_t>( &Solid.Geometry );

                                          return !pBrush || Map.Hidden.contains( *pBrush );
                                      } ) )
                continue;

            if ( const auto Frame = Targets.BrushFrames.find( ID ); Frame != Targets.BrushFrames.end() )
            {
                Positions.emplace( pEntity, Frame->second.vecOrigin );
                const bool bSelected = std::ranges::any_of( pEntity->Solids, [&]( const MapSolid_t &Solid )
                                                            {
                                                                const auto *pBrush = std::get_if<ObjectID_t>( &Solid.Geometry );

                                                                return pBrush && SelectedBrushes.contains( *pBrush );
                                                            } );

                fnAddLabel( *pEntity, Frame->second.Bounds, bSelected );

                if ( ID == OriginOwner && Frame->second.OriginSource == BrushOriginSource::Property )
                {
                    const auto &Bounds = Frame->second.Bounds;
                    pDisplay->BrushOrigin = BrushOriginHandle_t{ ID, ( Bounds.vecMins + Bounds.vecMaxs ) * 0.5, Frame->second.vecOrigin };
                }

                if ( auto Rotation = EntityRotationGuide( *pEntity, Frame->second ) )
                    AppendRotationGuide( pDisplay->Guides, *Rotation );

                if ( pDisplay->pMotion && pDisplay->pMotion->Contains( std::get<ObjectID_t>( pEntity->Solids.front().Geometry ) ) )
                    pDisplay->bVisibleMotion = true;
            }

            continue;
        }

        if ( Map.HiddenPoints.contains( ID ) || !Map.Annotations.ShowsPoint( *pEntity ) )
            continue;

        const bool bMoving = DragValue && DragValue->KindValue == MapAnnotationDrag_t::Kind::PointMove &&
                             ( !DragValue->bGroupMove ? DragValue->Entity == ID : Map.Editing.GetSelection().empty() && Map.PointSelection.contains( ID ) );
        const auto vecBase = EntityOrigin( *pEntity ).value_or( Vec3{} );
        const auto vecOrigin = bMoving ? vecBase + ( DragValue->vecCurrent - DragValue->vecStart ) : vecBase;
        const bool bExtending = bMoving && DragValue->bClone && !DragValue->bGroupMove && vecBase != vecOrigin && !Map.Annotations.PathKey( *pEntity ).empty();
        const bool bSelected = Map.PointSelection.contains( ID );
        optional<MapEntity_t> Preview;
        auto vecDisplayOrigin = vecOrigin;

        if ( bSelected && PointTransform )
        {
            Preview = *pEntity;
            vecDisplayOrigin = PointTransform->Apply( vecOrigin );

            if ( pDisplay->RotationPreview )
                RotatePointHandle( *Preview, *PointTransform );
            else if ( Map.Editing.ActiveGizmo() == GizmoHandle::Uniform )
                Map.Editing.TransformPointHandle( *Preview, *PointTransform, HandleMode::Resize );
        }

        const auto &Posed = Preview ? *Preview : *pEntity;
        Positions.emplace( pEntity, bExtending ? vecBase : vecDisplayOrigin );
        const auto Asset = ResolvePointEntityAsset( *pEntity, pDefinition );
        auto Point = PointView( Posed, pDefinition, Asset, vecOrigin, bSelected );

        if ( DragValue && DragValue->KindValue == MapAnnotationDrag_t::Kind::PointRadius && DragValue->Entity == ID && DragValue->Radius )
            Point.dblRadius = *DragValue->Radius;

        if ( bSelected && !Point.Direction )
            Point.Direction = EntityDirection( Posed );

        const bool bDecal = pDefinition ? pDefinition->bDecal : QString::fromStdString( pEntity->strClassName ).compare( "infodecal", Qt::CaseInsensitive ) == 0;

        if ( FoldedEntityName( pEntity->strClassName ) == "light_spot" )
        {
            const auto Light = SpotLightGuide( Targets, Posed, vecDisplayOrigin, pDisplay->LightingDrag );
            Point.SpotLight = Light;

            if ( bSelected )
                Point.Direction = Light.vecDirection;

            Point.vecColor = Light.vecColor;
            Point.Studio = SpotLightStudio( Light );
            AppendSpotLightGuide( pDisplay->Guides, vecDisplayOrigin, Light, Point.bSelected );
        }
        else if ( bDecal )
        {
            Map.DecalOrigins.push_back( vecOrigin );
            auto Presentation = Posed;

            if ( bMoving || Preview )
                SetEntityOrigin( Presentation, vecDisplayOrigin );

            if ( auto Projected = ProjectDecal( Presentation, pDefinition, Map.TextureCatalog, Map.Document, Map.Hidden ) )
                Point.pDecal = std::make_shared<const DecalView_t>( std::move( *Projected ) );
        }
        else if ( pProfile && Asset.strPath.endsWith( ".mdl", Qt::CaseInsensitive ) )
        {
            Point.Studio = PointStudio( Map, pDisplay->ScalePreview ? *pEntity : Posed, *pProfile, Asset );

            const auto &strScale = Posed.TransformKeys().strScale;

            if ( Point.Studio && !Asset.bNoScale && pDisplay->ScalePreview && Preview && EntityProperty( Posed, strScale ) != EntityProperty( *pEntity, strScale ) )
            {
                Point.OriginalStudioScale = Point.Studio->dblScale;
                Point.Studio->dblScale = EntityNumber( Posed, strScale, *Point.OriginalStudioScale );
            }
        }
        else if ( pProfile && Asset.strPath.endsWith( ".spr", Qt::CaseInsensitive ) )
        {
            Point.Sprite = PointSprite( Map, Posed, *pProfile, Asset );
        }

        if ( pDefinition && pDefinition->VisualHelper )
        {
            if ( Point.Sprite && !Point.Sprite->pPreview->FramesValue.empty() )
                Point.Bounds = SpriteBounds( *Point.Sprite, vecOrigin );
            else if ( Point.Studio )
                Point.Bounds = Point.Studio->AnimationBounds( vecOrigin ).value_or( Point.Bounds );
        }

        if ( bExtending )
        {
            pExtendedPath = pEntity;
            vecExtension = vecOrigin;
        }

        if ( bExtending || ( bSelected && pDisplay->bDuplicate ) )
        {
            auto SourceValue = Point;
            SourceValue.Bounds = Point.BoundsAt( vecBase );
            SourceValue.vecOrigin = vecBase;
            SourceValue.bSelected = false;
            fnAddLabel( *pEntity, SourceValue.Bounds, false );
            pDisplay->Points.push_back( std::move( SourceValue ) );
        }

        if ( bMoving && !bExtending && vecBase != vecOrigin )
            Point.MoveOrigin = vecBase;

        fnAddLabel( *pEntity, Point.Bounds, Point.bSelected );
        pDisplay->Points.push_back( std::move( Point ) );
    }

    if ( Map.Annotations.bPathsVisible )
        for ( const auto &Node : Targets.LegacyNodes )
            if ( const auto Origin = EntityOrigin( Node ) )
                Positions.emplace( &Node, *Origin );

    if ( m_Options.Views.bShowBeams )
    {
        pDisplay->Beams = EntityBeams( Targets, Positions, pDisplay->pMotion.get() );

        if ( std::ranges::any_of( pDisplay->Beams, []( const EntityBeam_t &Beam )
                                  {
                                      return Beam.StartMover || Beam.EndMover;
                                  } ) )
            pDisplay->bVisibleMotion = true;
    }

    if ( pProfile )
    {
        for ( auto &Beam : pDisplay->Beams )
        {
            const auto *pSource = Map.Document.FindEntity( Beam.SourceValue );

            if ( !pSource )
                continue;

            PointEntityAsset_t Texture;
            Texture.strPath = QString::fromUtf8( EntityProperty( *pSource, "texture" ) ).trimmed();

            if ( Texture.strPath.isEmpty() )
                Texture.strPath = QStringLiteral( "sprites/laserbeam.spr" );

            if ( const auto Sprite = PointSprite( Map, *pSource, *pProfile, Texture ) )
                Beam.pSprite = Sprite->pPreview;
        }
    }

    AppendEntityLinks( pDisplay->Guides, Targets, Positions, Map.Annotations.bPathsVisible, Map.Annotations.bConnectionsVisible,
                       pExtendedPath, vecExtension, Map.Annotations.bManagerConnectionsVisible );

    if ( const auto Cordon = Map.Annotations.ActiveCordon() )
        std::erase_if( pDisplay->Guides, [&]( const EntityGuideLine_t &Line )
                       {
                           return !TouchesCordon( Line.vecStart, Line.vecEnd, *Cordon );
                       } );

    Map.pPointDisplay = std::move( pDisplay );

    for ( auto pWindow : Windows( &Map ) )
    {
        pWindow->Views()->SetPointEntities( Map.pPointDisplay );
        pWindow->Views()->SetEntityPlacement( Map.EntityDraft );
    }

    if ( Map.ProfileDiagnostics.size() != nDiagnosticCount && ActiveDocument() == &Map.Document )
        UpdateMessages();
}

void CMainWindow::MoveEntityDraft( OpenMap_t &Map, Vec3 vecPoint, Projection ProjectionValue )
{
    if ( ProjectionValue != Projection::Camera )
    {
        const auto &Plane = Map.Editing.Workplane();
        const auto Frame = Plane ? Plane->Basis : BrushTransform_t{};
        const auto vecNormal = ProjectionValue == Projection::Top ? Frame.vecZAxis : ProjectionValue == Projection::Front ? Frame.vecXAxis
                                                                                                                          : Frame.vecYAxis;
        const auto vecPrevious = Map.EntityDraft.value_or( Frame.vecOffset );
        vecPoint = vecPoint + vecNormal * Dot( vecPrevious - vecPoint, vecNormal );
    }

    Map.EntityDraft = vecPoint;

    for ( auto pWindow : Windows( &Map ) )
        pWindow->Views()->SetEntityPlacement( vecPoint );
}

void CMainWindow::PlacePointOnFace( CMapWindow &Window, FaceHit HitValue )
{
    auto &Map = *Window.Map();
    const auto *pBrush = Map.Document.FindBrush( HitValue.ID.Brush );

    if ( !pBrush || HitValue.ID.iFace >= pBrush->Faces().size() )
        return;

    const auto &View = Window.Views()->ActiveState();
    const auto Entity = NewEntity( Map, Map.strPointClass );
    const auto *pDefinition = EntityClass( Map, Entity.strClassName );

    // Peter: The FGD anchor already describes the distance from the placement point to the origin.
    // Lifting by half the box as well would place a player twice as high.
    if ( pDefinition && pDefinition->Offset )
    {
        Map.EntityDraft = HitValue.vecPoint;
        ConfirmEntityDraft( Map );

        return;
    }

    if ( const auto *pProfile = m_GameProfiles.Find( Map.strProfileID ); pProfile && pDefinition && pDefinition->VisualHelper )
    {
        const auto Asset = ResolvePointEntityAsset( Entity, pDefinition );

        if ( Asset.strPath.endsWith( ".spr", Qt::CaseInsensitive ) )
            PointSprite( Map, Entity, *pProfile, Asset );
        else if ( Asset.strPath.endsWith( ".mdl", Qt::CaseInsensitive ) )
            PointStudio( Map, Entity, *pProfile, Asset );
    }

    const auto Bounds = LocalPointBounds( Map, Entity );
    const auto vecHalf = ( Bounds.vecMaxs - Bounds.vecMins ) * 0.5;
    const auto fnWorldNormal = [&]( Vec3 vecN )
    {
        return HitValue.BrushPose ? HitValue.BrushPose->vecXAxis * vecN.dblX + HitValue.BrushPose->vecYAxis * vecN.dblY + HitValue.BrushPose->vecZAxis * vecN.dblZ : vecN;
    };

    const auto vecN = fnWorldNormal( pBrush->Faces()[HitValue.ID.iFace].Plane.vecNormal );
    const double dblClearance = Dot( vecHalf, { std::abs( vecN.dblX ), std::abs( vecN.dblY ), std::abs( vecN.dblZ ) } );
    const auto vecTowardEye = View.TowardEye( HitValue.vecPoint );
    const auto dblAvailable = Dot( vecTowardEye, vecN );
    const auto vecLift = dblAvailable > dblClearance ? vecTowardEye * ( dblClearance / dblAvailable ) : vecN * dblClearance;
    const auto fnSupport = []( double dblNormal, double dblExtent, double dblShift )
    {
        if ( std::abs( dblNormal ) < 1e-10 )
            return std::clamp( -dblShift, -dblExtent, dblExtent );

        return -std::copysign( dblExtent, dblNormal );
    };

    const Vec3 vecContactOffset{ fnSupport( vecN.dblX, vecHalf.dblX, vecLift.dblX ), fnSupport( vecN.dblY, vecHalf.dblY, vecLift.dblY ), fnSupport( vecN.dblZ, vecHalf.dblZ, vecLift.dblZ ) };
    const auto vecSlide = vecLift + vecContactOffset;
    double dblFraction = 1;

    for ( const auto &Face : pBrush->Faces() )
    {
        const auto vecNormal = fnWorldNormal( Face.Plane.vecNormal );
        const auto dblAdvance = Dot( vecNormal, vecSlide );

        if ( dblAdvance > 1e-8 )
        {
            const auto vecOffset = HitValue.BrushPose ? HitValue.BrushPose->vecOffset : Vec3{};
            const auto dblDistance = Face.Plane.dblDistance - Dot( vecNormal, HitValue.vecPoint - vecOffset );
            dblFraction = std::min( dblFraction, std::max( 0.0, dblDistance / dblAdvance ) );
        }
    }

    Map.EntityDraft = HitValue.vecPoint + vecSlide * dblFraction - vecContactOffset - ( Bounds.vecMins + vecHalf );
    ConfirmEntityDraft( Map );
}

void CMainWindow::ConfirmEntityDraft( OpenMap_t &Map )
{
    if ( !Map.EntityDraft )
        return;

    auto Entity = NewEntity( Map, Map.strPointClass );
    const auto *pDefinition = EntityClass( Map, Entity.strClassName );

    if ( Entity.strClassName.empty() || Entity.strClassName == "worldspawn" || ( pDefinition && pDefinition->KindValue != FGDClassKind::Point ) )
    {
        statusBar()->showMessage( "Choose a point entity class before placing an entity.", 5000 );

        return;
    }

    if ( m_pRandomYaw->isChecked() )
    {
        const auto strYaw = QString::number( QRandomGenerator::global()->bounded( 360 ) );
        const bool bVectorAngles = pDefinition && std::ranges::any_of( pDefinition->Properties, []( const FGDProperty_t &Field )
                                                                       {
                                                                           return FoldedEntityName( Field.strKey ) == "angles";
                                                                       } );

        const auto &strAngles = Entity.TransformKeys().strAngles;

        if ( strAngles != "angles" || bVectorAngles || !EntityProperty( Entity, "angles" ).empty() )
        {
            auto Parts = QString::fromStdString( PropertyValue( Entity, strAngles.c_str() ) ).simplified().split( ' ' );

            if ( Parts.size() != 3 )
                Parts = { "0", "0", "0" };

            Parts[1] = strYaw;
            AssignEntityProperty( Entity, strAngles, Parts.join( ' ' ).toStdString() );
        }
        else
        {
            AssignEntityProperty( Entity, "angle", strYaw.toStdString() );
        }
    }

    if ( !Map.Annotations.PathKey( Entity ).empty() && EntityProperty( Entity, "targetname" ).empty() )
    {
        CEntityNameAllocator Names( ReservedEntityNames( Map.Document, [&Map]( const MapEntity_t &Value, string_view strKey )
                                                         {
                                                             return Map.FGDLinkRole( Value, strKey );
                                                         } ) );
        const auto strName = Names.Next( Entity.strClassName + "00" );

        if ( strName.empty() )
        {
            statusBar()->showMessage( QString::fromUtf8( EntityNameError( Entity.strClassName ) ), 8000 );

            return;
        }

        AssignEntityProperty( Entity, "targetname", strName );
    }

    const auto vecOrigin = *Map.EntityDraft + ( pDefinition && pDefinition->Offset ? *pDefinition->Offset : Vec3{} );

    if ( auto ResultValue = CreatePointEntity( Map.Document, std::move( Entity ), vecOrigin ) )
    {
        Map.EntityDraft.reset();
        SetMapSelection( Map, {}, { ResultValue->AddedEntities.front() } );
        RefreshDocument( Map.Document, *ResultValue );
    }
}

void CMainWindow::CancelEntityDraft( OpenMap_t &Map )
{
    if ( !Map.EntityDraft )
        return;

    Map.EntityDraft.reset();

    for ( auto pWindow : Windows( &Map ) )
        pWindow->Views()->SetEntityPlacement( {} );
}

void CMainWindow::PlaceDecal( CMapWindow &Window, FaceHit HitValue )
{
    auto &Map = *Window.Map();

    if ( Map.strCurrentTexture.isEmpty() || !Map.TextureCatalog.Find( Map.strCurrentTexture ) )
    {
        statusBar()->showMessage( "Choose a loaded WAD texture for the decal.", 5000 );

        return;
    }

    auto Entity = NewEntity( Map, "infodecal" );
    const auto *pDefinition = EntityClass( Map, Entity.strClassName );
    const std::string_view strKey = pDefinition ? pDefinition->KeyFor( "texture", "texture" ) : "texture";
    std::erase_if( Entity.Properties, [&]( const auto &Property )
                   {
                       return FoldedEntityName( Property.first ) == FoldedEntityName( strKey );
                   } );

    Entity.Properties.emplace_back( strKey, Map.strCurrentTexture.toStdString() );

    if ( auto ResultValue = CreatePointEntity( Map.Document, std::move( Entity ), HitValue.vecPoint ) )
    {
        SetMapSelection( Map, {}, { ResultValue->AddedEntities.front() } );
        RefreshDocument( Map.Document, *ResultValue );
    }
}

void CMainWindow::BeginPointMove( OpenMap_t &Map, EntityId ID, Projection ProjectionValue, Vec3 vecPoint )
{
    const auto *pEntity = Map.Document.FindEntity( ID );
    const auto Origin = pEntity ? EntityOrigin( *pEntity ) : std::nullopt;

    if ( Origin && Map.PointSelection.contains( ID ) )
    {
        const bool bGroupMove = !Map.Editing.GetSelection().empty() || Map.PointSelection.size() > 1;
        Map.Annotations.DragValue = MapAnnotationDrag_t{ MapAnnotationDrag_t::Kind::PointMove, ProjectionValue, *Origin, *Origin,
                                                         0, 0, Map.Document.Version(), ID, vecPoint, bGroupMove };
    }
}

QWidget &CMainWindow::InspectorOwner( bool bActivate )
{
    if ( m_Options.bMultipleObjectProperties )
        return *this;

    auto pHost = SelectionInspector( *this );

    if ( !pHost )
        pHost = new CObjectInspectorHost( *this );

    pHost->m_bActivatePage = bActivate;

    return *pHost;
}

void CMainWindow::FollowObjectSelection()
{
    m_bFollowPropertiesOnRelease = false;

    if ( m_Options.bMultipleObjectProperties )
        return;

    auto pHost = SelectionInspector( *this );

    if ( !pHost )
        return;

    auto pWindow = CurrentMapWindow();

    if ( pWindow && pWindow->Map()->Editing.PointerDown() )
    {
        m_bFollowPropertiesOnRelease = true;

        return;
    }

    if ( !pWindow || ( pWindow->Map()->PointSelection.empty() && pWindow->Map()->Editing.GetSelection().empty() ) )
    {
        pHost->m_bActivatePage = false;
        pHost->ShowPage( nullptr );

        return;
    }

    EditObjectProperties( *pWindow, false );
}

void CMainWindow::EditObjectProperties( CMapWindow &Window, bool bActivate )
{
    const auto pMap = Window.Map();
    const auto Selected = PropertiesSelection( *pMap );

    if ( Selected.empty() )
    {
        EditObjectVISGroup( Window, bActivate );

        return;
    }

    const auto *pFirst = pMap->Document.FindEntity( *Selected.begin() );

    if ( !pFirst || !std::ranges::all_of( Selected, [&]( EntityId ID )
                                          {
                                              const auto *pEntity = pMap->Document.FindEntity( ID );

                                              return pEntity && pEntity->strClassName == pFirst->strClassName;
                                          } ) )
    {
        EditObjectVISGroup( Window, bActivate );

        return;
    }

    ShowEntityProperties( pMap, Selected, nullptr, {}, bActivate );
}

void CMainWindow::EditEntityByID( CMapWindow &Window, EntityId ID )
{
    ShowEntityProperties( Window.Map(), { ID } );
}

void CMainWindow::EditMapProperties( CMapWindow &Window )
{
    ShowEntityProperties( Window.Map(), {} );
}

void CMainWindow::ShowEntityProperties( std::shared_ptr<OpenMap_t> pMap, const set<EntityId> &Entities,
                                        const BrushEntityOptions_t *pBrush,
                                        optional<std::size_t> PropertyRow, bool bActivate )
{
    const EntityPropertyTarget_t Target{ pMap->Document, Entities, [this, pMap]
                                         {
                                             return !Windows( pMap.get() ).isEmpty();
                                         },
                                         [this, pMap]( const EditResult &ResultValue )
                                         {
                                             RefreshDocument( pMap->Document, ResultValue );
                                         },
                                         PropertyRow, pMap->strFilePath, [this, pMap]( const set<EntityId> &IDs, bool bCenter )
                                         {
                                             const auto Open = Windows( pMap.get() );

                                             if ( IDs.empty() || Open.isEmpty() )
                                                 return;

                                             auto pCurrent = CurrentMapWindow();
                                             auto pWindow = pCurrent && pCurrent->Map() == pMap ? pCurrent : Open.front();
                                             m_pArea->setActiveSubWindow( pWindow );
                                             set<ObjectID_t> Solids;
                                             set<EntityId> Points;

                                             for ( auto ID : IDs )
                                             {
                                                 if ( const auto *pEntity = pMap->Document.FindEntity( ID ) )
                                                 {
                                                     if ( pEntity->IsPoint() )
                                                         Points.insert( ID );
                                                     else
                                                         for ( const auto &Member : pEntity->Solids )
                                                             Solids.insert( std::get<ObjectID_t>( Member.Geometry ) );
                                                 }
                                             }

                                             SetMapSelection( *pMap, std::move( Solids ), std::move( Points ), true );

                                             if ( bCenter )
                                             {
                                                 CenterMapSelection( *pWindow );
                                                 CenterCameraSelection( *pMap );
                                             }
                                         },
                                         [this, pMap]( QWidget &SourceValue, std::function<void( EntityId )> fnPicked )
                                         {
                                             if ( m_pEntityPicker )
                                             {
                                                 const bool bToggleOff = m_pEntityPicker->PickingFrom( SourceValue );
                                                 m_pEntityPicker->Cancel();

                                                 if ( bToggleOff )
                                                     return;
                                             }

                                             const auto Open = Windows( pMap.get() );

                                             if ( !Open.empty() )
                                                 m_pEntityPicker = new CEntityPicker( SourceValue, *statusBar(), Open, std::move( fnPicked ) );
                                         },
                                         [pMap]( const std::string &strName ) -> std::size_t
                                         {
                                             const auto &Targets = pMap->CurrentEntityTargets().Named;
                                             const auto Group = Targets.find( strName );

                                             return Group == Targets.end() ? 0 : Group->second.size();
                                         },
                                         m_Options.bModernEntityProperties, [this, pMap]( QWidget &Parent, const QString &strCurrent ) -> std::optional<QString>
                                         {
                                             const auto Choice = BrowseTextures( Parent, m_Settings, pMap->TextureCatalog, strCurrent,
                                                                                 {}, pMap->RecentTextures, {}, true );

                                             if ( Choice )
                                                 return Choice->strMaterial;

                                             return {};
                                         } };

    EditMapEntityProperties( InspectorOwner( bActivate ), Target, pMap->pClassCatalog, m_GameProfiles.Find( pMap->strProfileID ), pBrush );
}

void CMainWindow::CenterCameraSelection( const OpenMap_t &Map )
{
    const auto Bounds = TransformSelectionBounds( Map );

    if ( !Bounds )
        return;

    const auto vecMidpoint = ( Bounds->vecMins + Bounds->vecMaxs ) * 0.5;
    const auto vecDelta = Bounds->vecMaxs - Bounds->vecMins;
    const double dblDistance = std::max( 64.0, std::hypot( vecDelta.dblX, vecDelta.dblY, vecDelta.dblZ ) );

    ViewState_t Camera;

    if ( Map.LastCameraView )
        Camera.SetCameraPose( Map.LastCameraView->Pose );

    const auto vecDirection = Camera.CameraForward();
    const auto vecBack = Vec3{ vecDirection.x(), vecDirection.y(), vecDirection.z() } * dblDistance;

    for ( auto pWindow : Windows( &Map ) )
        pWindow->Views()->ShowSavedCamera( { vecMidpoint - vecBack, vecMidpoint } );
}

void CMainWindow::TieSelectedBrushes( CMapWindow &Window )
{
    const auto pMap = Window.Map();
    const auto SelectionValue = pMap->Editing.GetSelection();
    const std::vector<ObjectID_t> Brushes( SelectionValue.begin(), SelectionValue.end() );

    if ( Brushes.empty() )
        return;

    const auto Revision = pMap->Document.Version();
    const auto pCatalog = pMap->pClassCatalog;
    BrushEntityOptions_t Options;
    Options.fnDefaults = [pMap]( const QString &strName )
    {
        return NewEntity( *pMap, strName );
    };

    Options.Brushes = Brushes;

    for ( const auto &[ID, pEntity] : pMap->Document.Entities() )
    {
        if ( pEntity->IsPoint() )
            continue;

        const auto strTarget = QString::fromStdString( PropertyValue( *pEntity, "targetname" ) );
        Options.Owners.emplace_back( ID, QString( "%1 %2 (%3)" ).arg( QString::fromStdString( pEntity->strClassName ), strTarget ).arg( ID.nNumber ) );
    }

    if ( std::ranges::any_of( Brushes, [&]( ObjectID_t ID )
                              {
                                  return pMap->Document.OwnerOf( ID ).has_value();
                              } ) )
    {
        optional<EntityId> Owner;

        if ( !Options.PickOwner( *this, true, Owner ) || pMap->Document.Version() != Revision ||
             Windows( pMap.get() ).isEmpty() || pMap->Editing.GetSelection() != SelectionValue )
            return;

        if ( Owner )
        {
            const auto ID = *Owner;
            if ( const auto ResultValue = TieBrushes( pMap->Document, Brushes, ID ) )
            {
                RefreshDocument( pMap->Document, *ResultValue );
            }
            else if ( !std::ranges::all_of( Brushes, [&]( ObjectID_t Brush )
                                            {
                                                return pMap->Document.OwnerOf( Brush ) == ID;
                                            } ) )
            {
                return;
            }

            ShowEntityProperties( pMap, { ID } );

            return;
        }

        Options.Owners.clear();
    }

    if ( pCatalog )
    {
        for ( const auto &Definition : pCatalog->Classes )
        {
            const auto strName = QString::fromStdString( Definition.strName );

            if ( Definition.KindValue == FGDClassKind::Solid && strName.compare( "worldspawn", Qt::CaseInsensitive ) != 0 )
                Options.Classes.push_back( strName );
        }
    }

    const auto *pProfile = m_GameProfiles.Find( pMap->strProfileID );
    auto strSuggested = pProfile ? pProfile->strDefaultBrushClass.trimmed() : QString{};

    if ( strSuggested.isEmpty() || strSuggested.compare( "worldspawn", Qt::CaseInsensitive ) == 0 )
        strSuggested = "func_wall";

    const auto *pConfigured = EntityClass( *pMap, strSuggested.toStdString() );

    if ( pConfigured && pConfigured->KindValue != FGDClassKind::Solid )
    {
        strSuggested = Options.Classes.isEmpty() ? QStringLiteral( "func_wall" ) : Options.Classes.front();
        const auto *pFallback = EntityClass( *pMap, strSuggested.toStdString() );

        if ( pFallback && pFallback->KindValue != FGDClassKind::Solid )
        {
            statusBar()->showMessage( tr( "Choose a brush entity class in the active game profile." ), 5000 );

            return;
        }
    }

    const auto Match = std::ranges::find_if( Options.Classes, [&]( const QString &strName )
                                             {
                                                 return strName.compare( strSuggested, Qt::CaseInsensitive ) == 0;
                                             } );

    if ( Match == Options.Classes.end() )
        Options.Classes.prepend( strSuggested );
    else
        strSuggested = *Match;

    const auto *pDefinition = EntityClass( *pMap, strSuggested.toStdString() );

    if ( const auto ResultValue = TieBrushes( pMap->Document, Brushes, NewEntity( *pMap, strSuggested ), {}, pDefinition && pDefinition->bOriginHelper ) )
    {
        RefreshDocument( pMap->Document, *ResultValue );
        ShowEntityProperties( pMap, { ResultValue->AddedEntities.front() }, &Options );
    }
}

void CMainWindow::ReturnSelectedBrushesToWorld( CMapWindow &Window )
{
    auto &Map = *Window.Map();
    const auto &SelectionValue = Map.Editing.GetSelection();
    const std::vector<ObjectID_t> Brushes( SelectionValue.begin(), SelectionValue.end() );

    if ( auto ResultValue = ReturnBrushesToWorld( Map.Document, Brushes ) )
    {
        RefreshDocument( Map.Document, *ResultValue );
    }
}

}
