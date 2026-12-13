#include "main_window.h"

#include "camera_material.h"
#include "map_window.h"
#include "visgroup_dialog.h"

#include <QCryptographicHash>
#include <QSignalBlocker>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>

namespace pble
{
    namespace
    {
        const QStringList CATEGORIES{
            "World Geometry/World Brushes", "World Geometry/Water", "World Geometry/Sky",
            "Entities/Point Entities/Lights", "Entities/Point Entities/Monsters", "Entities/Point Entities/Items",
            "Entities/Point Entities/Player Starts", "Entities/Point Entities/Paths", "Entities/Point Entities/Sprites",
            "Entities/Point Entities/Sounds", "Entities/Point Entities/Decals", "Entities/Point Entities/Other",
            "Entities/Brush Entities/Doors", "Entities/Brush Entities/Trains", "Entities/Brush Entities/Triggers",
            "Entities/Brush Entities/Water", "Entities/Brush Entities/Other", "Tool Brushes/Hint and Skip", "Tool Brushes/Trigger",
            "Tool Brushes/Clip", "Tool Brushes/NULL", "Tool Brushes/Other" };

        QString EntityCategory( const MapEntity_t &Entity )
        {
            const auto strName = QString::fromStdString( Entity.strClassName ).toLower();

            if ( Entity.IsPoint() )
            {
                const auto strGroup = [&]() -> QString
                {
                    if ( strName.startsWith( "light" ) )
                        return "Lights";

                    if ( strName.startsWith( "monster_" ) )
                        return "Monsters";

                    if ( strName.startsWith( "item_" ) || strName.startsWith( "weapon_" ) || strName.startsWith( "ammo_" ) )
                        return "Items";

                    if ( strName.startsWith( "info_player_" ) )
                        return "Player Starts";

                    if ( strName.startsWith( "path_" ) )
                        return "Paths";

                    if ( strName.contains( "sprite" ) || strName == "env_glow" )
                        return "Sprites";

                    if ( strName.startsWith( "ambient_" ) || strName == "env_sound" || strName == "speaker" )
                        return "Sounds";

                    if ( strName == "infodecal" )
                        return "Decals";

                    return "Other";
                }();

                return "Entities/Point Entities/" + strGroup;
            }

            if ( strName.startsWith( "func_door" ) )
                return "Entities/Brush Entities/Doors";

            if ( strName == "func_water" )
                return "Entities/Brush Entities/Water";

            if ( strName == "func_train" || strName == "func_tracktrain" )
                return "Entities/Brush Entities/Trains";

            if ( strName.startsWith( "trigger_" ) )
                return "Entities/Brush Entities/Triggers";

            return "Entities/Brush Entities/Other";
        }

        QString MaterialCategory( const TextureProjection_t &Texture, bool bWorld )
        {
            const auto strName = QString::fromStdString( Texture.strName );

            switch ( GetToolMaterial( strName ) )
            {
            case ToolMaterial::SolidHint:
            case ToolMaterial::HintSkip:
                return "Tool Brushes/Hint and Skip";
            case ToolMaterial::Trigger:
                return "Tool Brushes/Trigger";
            case ToolMaterial::Clip:
                return "Tool Brushes/Clip";
            case ToolMaterial::Null:
                return "Tool Brushes/NULL";
            case ToolMaterial::Other:
                return "Tool Brushes/Other";
            case ToolMaterial::None:
                if ( bWorld && strName.compare( "sky", Qt::CaseInsensitive ) == 0 )
                    return "World Geometry/Sky";

                if ( bWorld && ( strName.startsWith( '!' ) || strName.startsWith( '*' ) ) )
                    return "World Geometry/Water";

                return {};
            }

            return {};
        }

        QString ExpansionKey( QString strPath )
        {
#ifdef Q_OS_WIN
            strPath = strPath.toCaseFolded();
#endif
            const auto Digest = QCryptographicHash::hash( strPath.toUtf8(), QCryptographicHash::Sha256 ).toHex();

            return "Files/collapsedAutoVisGroups/" + QString::fromLatin1( Digest );
        }

        void AddCategoryTree( QTreeWidgetItem *pRoot, const QStringList &Paths, bool bCheckable )
        {
            QMap<QString, QTreeWidgetItem *> Branches;

            for ( const auto &strCategory : Paths )
            {
                QString strPath;
                auto *pParent = pRoot;

                for ( const auto &strPart : strCategory.split( '/' ) )
                {
                    strPath = strPath.isEmpty() ? strPart : strPath + '/' + strPart;
                    auto *&pItem = Branches[strPath];

                    if ( !pItem )
                    {
                        pItem = new QTreeWidgetItem( pParent, { strPart } );
                        pItem->setData( 0, Qt::UserRole, strPath );

                        if ( bCheckable )
                        {
                            pItem->setFlags( pItem->flags() | Qt::ItemIsUserCheckable );
                            pItem->setCheckState( 0, Qt::Checked );
                        }
                        else
                        {
                            pItem->setFlags( Qt::NoItemFlags );
                        }
                    }

                    pParent = pItem;
                }
            }
        }
    }

    void AddSelectionAutoVISGroups( QTreeWidget &Tree, const OpenMap_t &Map )
    {
        QSet<QString> Selected;

        for ( const auto ID : Map.PointSelection )
            if ( const auto *pEntity = Map.Document.FindEntity( ID ) )
                Selected.insert( EntityCategory( *pEntity ) );

        for ( const auto ID : Map.Editing.GetSelection() )
        {
            const auto *pBrush = Map.Document.FindBrush( ID );

            if ( !pBrush )
                continue;

            const auto Owner = Map.Document.OwnerOf( ID );
            Selected.insert( Owner ? EntityCategory( *Map.Document.FindEntity( *Owner ) ) : QStringLiteral( "World Geometry/World Brushes" ) );

            for ( const auto &Face : pBrush->Faces() )
                Selected.insert( MaterialCategory( Face.Texture, !Owner ) );
        }

        QStringList Paths;

        for ( const auto &strPath : CATEGORIES )
            if ( Selected.contains( strPath ) )
                Paths.push_back( strPath );

        if ( !Paths.isEmpty() )
        {
            auto *pRoot = new QTreeWidgetItem( &Tree, { QObject::tr( "Auto" ) } );
            pRoot->setFlags( Qt::NoItemFlags );
            AddCategoryTree( pRoot, Paths, false );
            Tree.expandRecursively( Tree.indexFromItem( pRoot ) );
        }
    }

    void CMainWindow::InitializeAutoFilters()
    {
        const auto fnRecordExpansion = [this]( QTreeWidgetItem *pItem, bool bCollapsed )
        {
            auto *pWindow = CurrentMapWindow();

            if ( !pWindow || !pItem->childCount() )
                return;

            auto &Map = *pWindow->Map();
            const auto strPath = pItem->data( 0, Qt::UserRole ).toString();
            Map.CollapsedAutoGroups.removeAll( strPath );

            if ( bCollapsed )
                Map.CollapsedAutoGroups.append( strPath );

            RememberAutoExpansion( Map );
        };

        connect( m_pAutoFilters, &QTreeWidget::itemCollapsed, this, [fnRecordExpansion]( QTreeWidgetItem *pItem )
                 {
                     fnRecordExpansion( pItem, true );
                 } );
        connect( m_pAutoFilters, &QTreeWidget::itemExpanded, this, [fnRecordExpansion]( QTreeWidgetItem *pItem )
                 {
                     fnRecordExpansion( pItem, false );
                 } );
        connect( m_pAutoFilters, &QTreeWidget::itemChanged, this, [this]( QTreeWidgetItem *pItem )
                 {
                     auto *pWindow = CurrentMapWindow();

                     if ( !pWindow )
                         return;

                     auto &Map = *pWindow->Map();
                     const auto strPath = pItem->data( 0, Qt::UserRole ).toString();
                     const bool bHide = pItem->checkState( 0 ) == Qt::Unchecked;

                     for ( const auto &strCategory : Map.PopulatedAutoGroups )
                         if ( strCategory == strPath || strCategory.startsWith( strPath + '/' ) )
                         {
                             if ( bHide )
                                 Map.HiddenAutoGroups.insert( strCategory );
                             else
                                 Map.HiddenAutoGroups.erase( strCategory );
                         }

                     SetVisibility( Map );
                     UpdatePointEntities( Map );
                     UpdateActions();
                 } );
    }

    void CMainWindow::RememberAutoExpansion( const OpenMap_t &Map )
    {
        if ( Map.strFilePath.isEmpty() )
            return;

        const auto strKey = ExpansionKey( Map.strFilePath );

        if ( Map.CollapsedAutoGroups.isEmpty() )
            m_Settings.remove( strKey );
        else
            m_Settings.setValue( strKey, Map.CollapsedAutoGroups );
    }

    void CMainWindow::RestoreAutoExpansion( OpenMap_t &Map )
    {
        if ( !Map.strFilePath.isEmpty() )
            Map.CollapsedAutoGroups = m_Settings.value( ExpansionKey( Map.strFilePath ) ).toStringList();
    }

    void CMainWindow::UpdateAutoFilterChecks( OpenMap_t *pMap )
    {
        const QSignalBlocker Blocked( m_pAutoFilters );
        m_pAutoFilters->setEnabled( pMap );

        if ( pMap && pMap->AutoGroupVersion != pMap->Document.Version() )
        {
            QSet<QString> Found;

            for ( const auto &[ID, pEntity] : pMap->Document.Entities() )
                Found.insert( EntityCategory( *pEntity ) );

            for ( const auto &[ID, Brush] : pMap->Document.Brushes() )
            {
                const bool bWorld = !pMap->Document.OwnerOf( ID );

                if ( bWorld )
                    Found.insert( "World Geometry/World Brushes" );

                for ( const auto &Face : Brush.Faces() )
                    Found.insert( MaterialCategory( Face.Texture, bWorld ) );
            }

            pMap->PopulatedAutoGroups.clear();

            for ( const auto &strPath : CATEGORIES )
                if ( Found.contains( strPath ) )
                    pMap->PopulatedAutoGroups.push_back( strPath );

            pMap->AutoGroupVersion = pMap->Document.Version();
        }

        const auto Paths = pMap ? pMap->PopulatedAutoGroups : QStringList{};

        if ( m_pAutoFilters->property( "categories" ).toStringList() != Paths )
        {
            m_pAutoFilters->clear();
            AddCategoryTree( m_pAutoFilters->invisibleRootItem(), Paths, true );
            m_pAutoFilters->setProperty( "categories", Paths );
        }

        for ( QTreeWidgetItemIterator I( m_pAutoFilters ); *I; ++I )
        {
            const auto strPath = ( *I )->data( 0, Qt::UserRole ).toString();

            if ( pMap && ( *I )->childCount() )
                ( *I )->setExpanded( !pMap->CollapsedAutoGroups.contains( strPath ) );

            int iMembers = 0;
            int iHidden = 0;

            for ( const auto &strCategory : Paths )
                if ( strCategory == strPath || strCategory.startsWith( strPath + '/' ) )
                {
                    ++iMembers;
                    iHidden += pMap && pMap->HiddenAutoGroups.contains( strCategory );
                }

            ( *I )->setCheckState( 0, !iHidden ? Qt::Checked : iHidden == iMembers ? Qt::Unchecked
                                                                                   : Qt::PartiallyChecked );
        }
    }

    void CMainWindow::AddSessionHidden( const OpenMap_t &Map, std::set<ObjectID_t> &Brushes, std::set<EntityId> &Points ) const
    {
        Brushes.insert( Map.QuickHidden.begin(), Map.QuickHidden.end() );
        Points.insert( Map.QuickHiddenPoints.begin(), Map.QuickHiddenPoints.end() );
        const auto &Hidden = Map.HiddenAutoGroups;

        if ( Hidden.empty() )
            return;

        for ( const auto &[ID, pEntity] : Map.Document.Entities() )
            if ( pEntity->IsPoint() && Hidden.contains( EntityCategory( *pEntity ) ) )
                Points.insert( ID );

        for ( const auto &[ID, Brush] : Map.Document.Brushes() )
        {
            const auto Owner = Map.Document.OwnerOf( ID );

            if ( Owner ? Hidden.contains( EntityCategory( *Map.Document.FindEntity( *Owner ) ) ) : Hidden.contains( "World Geometry/World Brushes" ) )
            {
                Brushes.insert( ID );

                continue;
            }

            for ( const auto &Face : Brush.Faces() )
            {
                const auto strFilter = MaterialCategory( Face.Texture, !Owner );

                if ( !strFilter.isEmpty() && Hidden.contains( strFilter ) )
                {
                    Brushes.insert( ID );

                    break;
                }
            }
        }
    }
}
