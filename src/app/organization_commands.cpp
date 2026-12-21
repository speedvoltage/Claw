#include "main_window.h"

#include "core/map_organization.h"
#include "core/entity_editing.h"
#include "map_views.h"
#include "map_window.h"
#include "visgroup_dialog.h"

#include <QAction>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPushButton>
#include <QRadioButton>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QStatusBar>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace claw
{
    namespace
    {
        std::vector<MapMemberID> MapSelection( const OpenMap_t &Map )
        {
            std::vector<MapMemberID> SelectionValue;

            for ( const auto Brush : Map.Editing.GetSelection() )
                SelectionValue.emplace_back( Brush );

            for ( const auto Point : Map.PointSelection )
                SelectionValue.emplace_back( Point );

            return SelectionValue;
        }

        std::set<EntityId> GroupedPoints( const CDocument &Document, const std::set<ObjectID_t> &Brushes )
        {
            std::set<ObjectID_t> Visited;
            std::set<EntityId> Points;

            for ( const auto ID : Brushes )
            {
                if ( const auto Group = Document.GroupOf( ID ); Group && Visited.insert( *Group ).second )
                {
                    for ( const auto &Member : OrdinaryGroupMembers( Document, ID ) )
                        if ( const auto *pPoint = std::get_if<EntityId>( &Member ) )
                            Points.insert( *pPoint );
                }
            }

            return Points;
        }

        void ToggleMember( std::set<ObjectID_t> &Brushes, std::set<EntityId> &Points, MapMemberID Member, bool bRemove )
        {
            if ( const auto *pBrush = std::get_if<ObjectID_t>( &Member ) )
            {
                if ( bRemove )
                    Brushes.erase( *pBrush );
                else
                    Brushes.insert( *pBrush );
            }
            else if ( bRemove )
            {
                Points.erase( std::get<EntityId>( Member ) );
            }
            else
            {
                Points.insert( std::get<EntityId>( Member ) );
            }
        }
    }

    void CMainWindow::InitializeOrganizationCommands( QMenu *pEditMenu, QMenu *pViewMenu, QMenu *pAdditional )
    {
        pEditMenu->addSeparator();
        m_pGroupObjects = MapAction( pEditMenu, "Group", QKeySequence( "Ctrl+G" ),
                                     [this]( CMapWindow &Window )
                                     {
                                         ApplyOrdinaryGrouping( Window, false );
                                     } );
        m_pUngroupObjects = MapAction( pEditMenu, "Ungroup", QKeySequence( "Ctrl+U" ),
                                       [this]( CMapWindow &Window )
                                       {
                                           ApplyOrdinaryGrouping( Window, true );
                                       } );
        m_pIgnoreGroups = MapAction( pEditMenu, "Ignore Groups", QKeySequence( "Ctrl+W" ), [this]( CMapWindow &Window )
                                     {
                                         auto &M = *Window.Map();
                                         SetSelectionLevel( M, int( M.Editing.GetSelectionLevel() == SelectionLevel::Solids ? SelectionLevel::Groups : SelectionLevel::Solids ) );
                                     } );

        m_pIgnoreGroups->setCheckable( true );
        m_pIgnoreGroups->setAutoRepeat( false );
        auto pFilters = pAdditional->addMenu( "VisGroups" );
        m_pMoveToGroup = MapAction( pFilters, tr( "Move to VisGroup" ), {}, [this]( CMapWindow &Window )
                                    {
                                        MoveToVISGroup( Window );
                                    } );

        m_pMoveToGroup->setObjectName( "MoveToVisGroup" );
        m_pQuickHide = MapAction( pViewMenu, tr( "Quick Hide" ), QKeySequence( "H" ), [this]( CMapWindow &Window )
                                  {
                                      QuickHide( Window, false );
                                  } );

        m_pQuickHideUnselected = MapAction( pViewMenu, tr( "QuickHide Unselect" ), QKeySequence( "Ctrl+H" ), [this]( CMapWindow &Window )
                                            {
                                                QuickHide( Window, true );
                                            } );

        m_pRestoreHidden = MapAction( pViewMenu, tr( "Restore Hidden" ), QKeySequence( "U" ), [this]( CMapWindow &Window )
                                      {
                                          auto &M = *Window.Map();
                                          LogMessage( tr( "Restoring hidden objects (%1 brushes and %2 points quick-hidden)" ).arg( M.QuickHidden.size() ).arg( M.QuickHiddenPoints.size() ) );
                                          M.QuickHidden.clear();
                                          M.QuickHiddenPoints.clear();
                                          M.HiddenAutoGroups.clear();

                                          if ( M.Document.Metadata().RMF )
                                              for ( const auto &Group : M.Document.Metadata().RMF->VISGroupsValue )
                                                  if ( !Group.bVisible )
                                                      M.RevealedVISGroups.insert( Group.iID );

                                          SetVisibility( M );
                                          UpdatePointEntities( M );
                                          UpdateActions();
                                      } );

        m_pHideSelected = MapAction( pViewMenu, "Hide Selected Objects", {},
                                     [this]( CMapWindow &Window )
                                     {
                                         HideMapMembers( Window, false );
                                     } );
        m_pHideUnselected = MapAction( pAdditional, "Hide Unselected Objects", {},
                                       [this]( CMapWindow &Window )
                                       {
                                           HideMapMembers( Window, true );
                                       } );
        m_pShowAllGroups = MapAction( pViewMenu, "Show Hidden Objects", {}, [this]( CMapWindow &Window )
                                      {
                                          auto &M = *Window.Map();
                                          std::vector<VISGroupVisibility_t> Values;

                                          if ( const auto &RMF = M.Document.Metadata().RMF )
                                              for ( const auto &Group : RMF->VISGroupsValue )
                                                  if ( Group.iID != 0 && !Group.bVisible )
                                                      Values.push_back( { Group.iID, true } );

                                          if ( auto ResultValue = ApplyVISGroupVisibility( M.Document, M.Document.Version(), Values ) )
                                              RefreshDocument( M.Document, *ResultValue );
                                          else
                                              UpdatePanels();
                                      } );

        m_pAssignVISGroup = MapAction( pFilters, "Object VisGroup...", {},
                                       [this]( CMapWindow &Window )
                                       {
                                           EditObjectVISGroup( Window );
                                       } );
        m_pManageVISGroups = MapAction( pFilters, "Manage VisGroups...", {}, [this]( CMapWindow &Window )
                                        {
                                            const auto pM = Window.Map();
                                            ManageVISGroups( *this, pM->Document, [this, pM]( const EditResult &ResultValue )
                                                             {
                                                                 RefreshDocument( pM->Document, ResultValue );
                                                             } );
                                        } );
    }

    void CMainWindow::EditObjectVISGroup( CMapWindow &Window, bool bActivate )
    {
        const auto pMap = Window.Map();
        const auto Members = MapSelection( *pMap );

        if ( Members.empty() )
            return;

        AssignVISGroupDialog( InspectorOwner( bActivate ), pMap->Document, Members, [this, pMap]
                              {
                                  return !Windows( pMap.get() ).isEmpty();
                              },
                              [this, pMap]( const EditResult &ResultValue )
                              {
                                  RefreshDocument( pMap->Document, ResultValue );
                              } );
    }

    void CMainWindow::MoveToVISGroup( CMapWindow &Window )
    {
        const auto pMap = Window.Map();
        const auto Members = MapSelection( *pMap );

        if ( Members.empty() )
            return;

        QDialog Dialog( this );
        Dialog.setWindowTitle( tr( "Move to VisGroup" ) );
        Dialog.setObjectName( "MoveToVisGroupDialog" );
        Dialog.resize( 360, 370 );
        QVBoxLayout Layout( &Dialog );
        QRadioButton Existing( tr( "Place object in existing VisGroup" ) );
        Layout.addWidget( &Existing );

        QTreeWidget Groups;
        Groups.setHeaderHidden( true );
        Groups.setObjectName( "DestinationVisGroups" );

        if ( pMap->Document.Metadata().RMF )
            for ( const auto &Group : pMap->Document.Metadata().RMF->VISGroupsValue )
                if ( Group.iID )
                {
                    auto pItem = new QTreeWidgetItem( &Groups, { QString::fromStdString( Group.strName ) } );
                    pItem->setData( 0, Qt::UserRole, Group.iID );

                    if ( Group.iID == pMap->iSelectedVISGroup )
                        Groups.setCurrentItem( pItem );
                }

        if ( !Groups.currentItem() )
            Groups.setCurrentItem( Groups.topLevelItem( 0 ) );

        Existing.setEnabled( Groups.topLevelItemCount() > 0 );
        AddSelectionAutoVISGroups( Groups, *pMap );
        Layout.addWidget( &Groups, 1 );

        QHBoxLayout Creation;
        QRadioButton Create( tr( "Create new VisGroup" ) );
        QLineEdit Name( Members.size() == 1 ? tr( "1 object" ) : tr( "%1 objects" ).arg( Members.size() ) );
        Name.setObjectName( "NewVisGroupName" );
        Creation.addWidget( &Create );
        Creation.addWidget( &Name );
        Layout.addLayout( &Creation );

        QCheckBox Remove( tr( "Remove objects from all other VisGroups" ) );
        QCheckBox Hide( tr( "Hide Objects" ) );
        Hide.setChecked( true );
        Layout.addWidget( &Remove );
        Layout.addWidget( &Hide );

        QLabel Error;
        Error.setWordWrap( true );
        Error.hide();
        Layout.addWidget( &Error );

        QDialogButtonBox Buttons( QDialogButtonBox::Ok | QDialogButtonBox::Cancel );
        Layout.addWidget( &Buttons );

        connect( &Existing, &QRadioButton::toggled, &Groups, &QWidget::setEnabled );
        connect( &Create, &QRadioButton::toggled, &Name, &QWidget::setEnabled );

        Create.setChecked( true );
        Groups.setEnabled( false );
        Name.selectAll();
        Name.setFocus();

        connect( &Buttons, &QDialogButtonBox::rejected, &Dialog, &QDialog::reject );
        connect( &Buttons, &QDialogButtonBox::accepted, &Dialog, [&]
                 {
                     if ( Windows( pMap.get() ).isEmpty() )
                     {
                         Dialog.reject();

                         return;
                     }

                     auto &Doc = pMap->Document;
                     std::optional<EditResult> Edit;
                     const auto Assignment = Remove.isChecked() ? VISGroupAssignment::ReplaceAll : VISGroupAssignment::KeepExisting;

                     if ( Create.isChecked() )
                     {
                         auto ResultValue = CreateVISGroup( Doc, Doc.Version(), Members, Name.text().trimmed().toStdString(),
                                                            { 116, 161, 206, 255 }, !Hide.isChecked(), Assignment );

                         if ( !ResultValue )
                         {
                             Error.setText( tr( "Enter a unique VisGroup name." ) );
                             Error.show();

                             return;
                         }

                         pMap->iSelectedVISGroup = ResultValue->iID;
                         Edit = std::move( ResultValue->Edit );
                     }
                     else if ( auto pSelected = Groups.currentItem() )
                     {
                         pMap->iSelectedVISGroup = pSelected->data( 0, Qt::UserRole ).toInt();
                         Edit = AssignVISGroup( Doc, Doc.Version(), Members, pMap->iSelectedVISGroup, Assignment, Hide.isChecked() );
                     }

                     if ( Hide.isChecked() )
                         pMap->RevealedVISGroups.erase( pMap->iSelectedVISGroup );

                     if ( Edit )
                         RefreshDocument( Doc, *Edit );
                     else
                         SetVisibility( *pMap );

                     Dialog.accept();
                 } );

        Dialog.exec();
    }

    void CMainWindow::SnapIndividually( CMapWindow &Window )
    {
        auto &Map = *Window.Map();
        const int nStep = Window.Views()->ActiveState().nGridSize;
        const auto Focus = Map.Editing.GetSelectionLevel() == SelectionLevel::Groups ? GroupFocus::WholeGroup : GroupFocus::Individual;
        const auto Units = SelectionUnits( Map.Document, MapSelection( Map ), Focus );
        auto Edit = Map.Document.BeginEdit();
        std::map<ObjectID_t, BrushTransform_t> BrushTransforms;
        std::map<EntityId, MapEntity_t> Entities;
        bool bMoved = false;

        for ( const auto &[Root, Members] : Units )
        {
            // Peter: Only move a unit when every member is selected and visible.
            std::optional<Vec3> Anchor;

            for ( const auto Member : Members )
            {
                Vec3 vecMinimum;

                if ( const auto pID = std::get_if<ObjectID_t>( &Member ) )
                {
                    if ( Map.Hidden.contains( *pID ) || !Map.Editing.GetSelection().contains( *pID ) )
                    {
                        Anchor.reset();
                        break;
                    }

                    vecMinimum = Map.Document.FindBrush( *pID )->Bounds().vecMins;
                }
                else
                {
                    const auto ID = std::get<EntityId>( Member );

                    if ( Map.HiddenPoints.contains( ID ) || !Map.PointSelection.contains( ID ) || !Map.Annotations.ShowsPoint( *Map.Document.FindEntity( ID ) ) )
                    {
                        Anchor.reset();
                        break;
                    }

                    const auto Origin = EntityOrigin( *Map.Document.FindEntity( ID ) );

                    if ( !Origin )
                        return;

                    vecMinimum = *Origin;
                }

                if ( !Anchor )
                    Anchor = vecMinimum;
                else
                    for ( auto pAxis : { &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ } )
                        ( *Anchor ).*pAxis = std::min( ( *Anchor ).*pAxis, vecMinimum.*pAxis );
            }

            if ( !Anchor )
                continue;

            Vec3 vecDelta;

            for ( auto pAxis : { &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ } )
            {
                const double dblValue = ( *Anchor ).*pAxis;
                vecDelta.*pAxis = std::round( dblValue / nStep ) * nStep - dblValue;
            }

            if ( vecDelta == Vec3{} )
                continue;

            const auto Transform = BrushTransform_t::Translation( vecDelta );

            for ( const auto Member : Members )
            {
                if ( const auto pID = std::get_if<ObjectID_t>( &Member ) )
                {
                    auto Brush = Map.Document.FindBrush( *pID )->Transformed( Transform, m_Options.Views.bTextureLock );

                    if ( !Brush )
                        return;

                    Edit.Replace( *pID, std::move( *Brush ) );

                    if ( Map.Document.OwnerOf( *pID ) )
                        BrushTransforms.emplace( *pID, Transform );
                }
                else
                {
                    const auto ID = std::get<EntityId>( Member );
                    auto &Entity = Entities.emplace( ID, *Map.Document.FindEntity( ID ) ).first->second;

                    if ( !SetEntityOrigin( Entity, *EntityOrigin( Entity ) + vecDelta ) )
                        return;
                }
            }

            bMoved = true;
        }

        if ( bMoved && StageEntityTransforms( Map.Document, Edit, BrushTransforms, std::move( Entities ) ) )
            if ( const auto Result = Map.Document.Commit( Edit ) )
                RefreshDocument( Map.Document, *Result );
    }

    void CMainWindow::QuickHide( CMapWindow &Window, bool bUnselected )
    {
        auto &M = *Window.Map();

        for ( const auto &[ID, Brush] : M.Document.Brushes() )
            if ( M.Editing.GetSelection().contains( ID ) != bUnselected && !M.Hidden.contains( ID ) )
                M.QuickHidden.insert( ID );

        for ( const auto &[ID, pEntity] : M.Document.Entities() )
            if ( pEntity->IsPoint() && M.PointSelection.contains( ID ) != bUnselected && !M.HiddenPoints.contains( ID ) )
                M.QuickHiddenPoints.insert( ID );

        SetVisibility( M );
        UpdatePointEntities( M );
        UpdateActions();
    }

    void CMainWindow::SetSelectionLevel( OpenMap_t &Map, int iLevel )
    {
        Map.bIgnoreGroups = iLevel != int( SelectionLevel::Groups );
        Map.Editing.SetSelectionLevel( SelectionLevel( iLevel ) );

        if ( ActiveDocument() == &Map.Document )
            FollowObjectSelection();

        UpdateOrganizationActions( Map );
        UpdateStatus();
    }

    void CMainWindow::UpdateOrganizationActions( const OpenMap_t &Map )
    {
        m_pIgnoreGroups->setChecked( Map.Editing.GetSelectionLevel() == SelectionLevel::Solids );

        for ( int iLoopIndex = 0; iLoopIndex < int( m_SelectionLevels.size() ); ++iLoopIndex )
            if ( m_SelectionLevels[iLoopIndex] )
            {
                const QSignalBlocker Blocked( m_SelectionLevels[iLoopIndex] );
                m_SelectionLevels[iLoopIndex]->setChecked( iLoopIndex == int( Map.Editing.GetSelectionLevel() ) );
            }

        const auto nCount = Map.Editing.GetSelection().size() + Map.PointSelection.size();
        const bool bMayGroup = !Map.bIgnoreGroups || m_Options.Views.bGroupWhileIgnoring;
        m_pGroupObjects->setEnabled( bMayGroup && nCount >= 2 );
        const auto fnGrouped = [&]( auto ID )
        {
            return Map.Document.GroupOf( ID ).has_value();
        };

        m_pUngroupObjects->setEnabled( bMayGroup && ( std::ranges::any_of( Map.Editing.GetSelection(), fnGrouped ) ||
                                                      std::ranges::any_of( Map.PointSelection, fnGrouped ) ) );
        m_pAssignVISGroup->setEnabled( nCount != 0 );
        m_pMoveToGroup->setEnabled( nCount != 0 );
        m_pQuickHide->setEnabled( nCount != 0 );
        m_pQuickHideUnselected->setEnabled( !Map.Document.Brushes().empty() || !Map.Document.Entities().empty() );
        m_pHideSelected->setEnabled( nCount != 0 );
        m_pHideUnselected->setEnabled( !Map.Document.Brushes().empty() || !Map.Document.Entities().empty() );
        const auto &RMF = Map.Document.Metadata().RMF;
        m_pRestoreHidden->setEnabled( !Map.QuickHidden.empty() || !Map.QuickHiddenPoints.empty() || !Map.HiddenAutoGroups.empty() ||
                                      ( RMF && std::ranges::any_of( RMF->VISGroupsValue, [&]( const MapVISGroup_t &Group )
                                                                    {
                                                                        return !Group.bVisible && !Map.RevealedVISGroups.contains( Group.iID );
                                                                    } ) ) );
        m_pShowAllGroups->setEnabled( RMF && std::ranges::any_of( RMF->VISGroupsValue, []( const MapVISGroup_t &Group )
                                                                  {
                                                                      return Group.iID != 0 && !Group.bVisible;
                                                                  } ) );
    }

    std::set<EntityId> OpenMap_t::ConnectionPair( const std::set<ObjectID_t> &Brushes, const std::set<EntityId> &Points ) const
    {
        if ( Points.size() > 2 )
            return {};

        auto Owners = Points;

        for ( auto ID : Brushes )
        {
            const auto Owner = Document.OwnerOf( ID );

            if ( !Owner )
                return {};

            Owners.insert( *Owner );

            if ( Owners.size() > 2 )
                return {};
        }

        return Owners;
    }

    void CMainWindow::SetMapSelection( OpenMap_t &Map, std::set<ObjectID_t> Brushes, std::set<EntityId> Points, bool bIncludeHidden )
    {
        std::erase_if( Brushes, [&]( ObjectID_t ID )
                       {
                           return !Map.Document.FindBrush( ID ) || ( !bIncludeHidden && Map.Hidden.contains( ID ) );
                       } );

        std::erase_if( Points, [&]( EntityId ID )
                       {
                           const auto *pEntity = Map.Document.FindEntity( ID );

                           return !pEntity || !pEntity->IsPoint() || ( !bIncludeHidden && Map.HiddenPoints.contains( ID ) );
                       } );

        const bool bChangedBrushes = Map.LastBrushSelection != Brushes;
        const bool bSelectionChanged = bChangedBrushes || Map.PointSelection != Points;

        if ( bChangedBrushes )
            Map.bNeedsFaceSeed = true;

        if ( bSelectionChanged )
        {
            const auto Current = Map.ConnectionPair( Brushes, Points );
            const auto Previous = Map.ConnectionPair( Map.LastBrushSelection, Map.PointSelection );

            if ( Current != Previous )
            {
                Map.FirstConnectionEntity.reset();

                if ( Current.size() == 2 && Previous.size() == 1 && Current.contains( *Previous.begin() ) )
                    Map.FirstConnectionEntity = *Previous.begin();
            }
        }

        const QScopedValueRollback Selecting( Map.bUpdatingSelection, true );
        Map.Editing.SetObjectSelection( std::move( Brushes ), Points );
        const bool bChangedPoints = Map.PointSelection != Points;

        if ( bChangedPoints )
            Map.PointSelection = std::move( Points );

        const auto Previous = Map.SelectedEntity;

        if ( !Map.SelectedEntity || !Map.PointSelection.contains( *Map.SelectedEntity ) )
            Map.SelectedEntity = Map.PointSelection.empty() ? std::nullopt : std::optional{ *Map.PointSelection.rbegin() };

        const auto fnHasOwner = [&]( ObjectID_t Brush )
        {
            return Map.Document.OwnerOf( Brush ).has_value();
        };

        if ( bChangedPoints || Map.SelectedEntity != Previous ||
             ( bChangedBrushes && ( std::ranges::any_of( Map.LastBrushSelection, fnHasOwner ) || std::ranges::any_of( Map.Editing.GetSelection(), fnHasOwner ) ) ) )
            UpdatePointEntities( Map );

        Map.LastBrushSelection = Map.Editing.GetSelection();

        if ( ActiveDocument() == &Map.Document )
        {
            UpdateActions();
            UpdateStatus();

            if ( bSelectionChanged )
                FollowObjectSelection();
        }
    }

    void CMainWindow::SyncOrdinarySelection( OpenMap_t &Map, bool bForce )
    {
        const auto &Brushes = Map.Editing.GetSelection();

        if ( Map.bUpdatingSelection || ( !bForce && Map.LastBrushSelection == Brushes ) )
            return;

        const bool bAdditive = !bForce && Map.Editing.SelectionWasAdditive();
        auto Points = bAdditive ? Map.PointSelection : std::set<EntityId>{};

        if ( !Map.bIgnoreGroups )
        {
            if ( bAdditive )
            {
                std::set<ObjectID_t> Removed;
                std::ranges::set_difference( Map.LastBrushSelection, Brushes, std::inserter( Removed, Removed.end() ) );

                for ( const auto Point : GroupedPoints( Map.Document, Removed ) )
                    Points.erase( Point );
            }

            const auto Peers = GroupedPoints( Map.Document, Brushes );
            Points.insert( Peers.begin(), Peers.end() );
        }

        SetMapSelection( Map, Brushes, std::move( Points ) );
    }

    void CMainWindow::SelectPointInMap( OpenMap_t &Map, EntityId ID, bool bAdditive )
    {
        auto Brushes = bAdditive ? Map.Editing.GetSelection() : std::set<ObjectID_t>{};
        auto Points = bAdditive ? Map.PointSelection : std::set<EntityId>{};
        const bool bRemove = bAdditive && Points.contains( ID );

        if ( !Map.bIgnoreGroups && Map.Document.GroupOf( ID ) )
        {
            for ( const auto &Member : OrdinaryGroupMembers( Map.Document, ID ) )
                ToggleMember( Brushes, Points, Member, bRemove );
        }
        else
        {
            ToggleMember( Brushes, Points, ID, bRemove );
        }

        if ( !bRemove )
            Map.SelectedEntity = ID;

        SetMapSelection( Map, std::move( Brushes ), std::move( Points ) );

        if ( !bRemove )
            Map.Editing.RememberBlockReference( ID );
    }

    void CMainWindow::ApplyOrdinaryGrouping( CMapWindow &Window, bool bUngroup )
    {
        auto &M = *Window.Map();

        if ( M.bIgnoreGroups && !m_Options.Views.bGroupWhileIgnoring )
            return;

        const auto Members = MapSelection( M );
        const auto Focus = M.bIgnoreGroups ? GroupFocus::Individual : GroupFocus::WholeGroup;
        const auto Version = M.Document.Version();
        auto ResultValue = bUngroup ? UngroupMembers( M.Document, Version, Members, Focus ) : GetGroupMembers( M.Document, Version, Members, Focus );

        if ( ResultValue )
            RefreshDocument( M.Document, *ResultValue );
    }

    void CMainWindow::HideMapMembers( CMapWindow &Window, bool bUnselected )
    {
        auto &M = *Window.Map();
        auto Members = MapSelection( M );

        if ( bUnselected )
        {
            Members.clear();

            for ( const auto &[ID, Brush] : M.Document.Brushes() )
                if ( !M.Editing.GetSelection().contains( ID ) && !M.Hidden.contains( ID ) )
                    Members.emplace_back( ID );

            for ( const auto &[ID, pEntity] : M.Document.Entities() )
                if ( pEntity->IsPoint() && !M.PointSelection.contains( ID ) && !M.HiddenPoints.contains( ID ) )
                    Members.emplace_back( ID );
        }

        if ( Members.empty() )
            return;

        const auto &RMF = M.Document.Metadata().RMF;
        const std::string strBase = bUnselected ? "Hidden unselected" : "Hidden selection";
        auto strName = strBase;
        const auto fnExists = [&]( const std::string &strValue )
        {
            return RMF && std::ranges::any_of( RMF->VISGroupsValue, [&]( const MapVISGroup_t &Group )
                                               {
                                                   return Group.strName == strValue;
                                               } );
        };

        for ( int iLoopIndex = 2; fnExists( strName ); ++iLoopIndex )
            strName = strBase + ' ' + std::to_string( iLoopIndex );

        if ( auto Group = CreateVISGroup( M.Document, M.Document.Version(), Members, std::move( strName ), { 116, 161, 206, 255 }, false ) )
        {
            M.iSelectedVISGroup = Group->iID;
            RefreshDocument( M.Document, Group->Edit );
        }
    }

    void CMainWindow::MarkVisibilityGroup( CMapWindow &Window )
    {
        auto &M = *Window.Map();
        std::set<ObjectID_t> Brushes;
        std::set<EntityId> Points;

        for ( const auto &Member : VISGroupMembers( M.Document, M.iSelectedVISGroup ) )
            ToggleMember( Brushes, Points, Member, false );

        SetMapSelection( M, std::move( Brushes ), std::move( Points ), true );
    }
}
