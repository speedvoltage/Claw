#include "main_window.h"

#include "assets/fgd.h"
#include "camera_material.h"
#include "map_window.h"
#include "visgroup_dialog.h"

#include <QCryptographicHash>
#include <QHash>
#include <QSignalBlocker>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>

namespace claw
{

namespace
{

const QStringList CATEGORIES{
    "World Geometry/World Brushes", "World Geometry/Water", "World Geometry/Sky",
    "Entities/Point Entities/Lights", "Entities/Point Entities/Nodes", "Entities/Point Entities/Monsters", "Entities/Point Entities/Items",
    "Entities/Point Entities/Player Starts", "Entities/Point Entities/Paths", "Entities/Point Entities/Sprites",
    "Entities/Point Entities/Sounds", "Entities/Point Entities/Decals", "Entities/Point Entities/Other",
    "Entities/Brush Entities/Doors", "Entities/Brush Entities/Trains", "Entities/Brush Entities/Triggers",
    "Entities/Brush Entities/Water", "Entities/Brush Entities/Other", "Tool Brushes/Hint and Skip", "Tool Brushes/Trigger",
    "Tool Brushes/Clip", "Tool Brushes/NULL", "Tool Brushes/Other", "Tool Brushes/Origin", "Tool Brushes/Nodraw",
    "World Details/Props", "World Details/Func Detail", "Unclassified" };

QString EntityCategory( const MapEntity_t &Entity, const FGDClass_t *pClass )
{
    const auto strName = QString::fromStdString( Entity.strClassName ).toLower();

    if ( strName == "func_detail" )
        return "World Details/Func Detail";

    if ( strName.startsWith( "prop_" ) )
        return "World Details/Props";

    if ( Entity.IsPoint() )
    {
        const auto strGroup = [&]() -> QString
        {
            if ( strName.startsWith( "light" ) || ( pClass && pClass->HasFlag( FGDClassFlag::Light ) ) )
                return "Lights";

            if ( strName == "info_node" || strName == "info_node_air" || ( pClass && pClass->bNode ) )
                return "Nodes";

            if ( strName.startsWith( "monster_" ) )
                return "Monsters";

            if ( strName.startsWith( "item_" ) || strName.startsWith( "weapon_" ) || strName.startsWith( "ammo_" ) )
                return "Items";

            if ( strName.startsWith( "info_player_" ) )
                return "Player Starts";

            if ( strName.startsWith( "path_" ) || ( pClass && pClass->HasFlag( FGDClassFlag::Path ) ) )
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

QString MaterialCategory( const QString &strName, bool bWorld )
{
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
        if ( strName.compare( "origin", Qt::CaseInsensitive ) == 0 )
            return "Tool Brushes/Origin";

        if ( strName.compare( "nodraw", Qt::CaseInsensitive ) == 0 )
            return "Tool Brushes/Nodraw";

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

bool InBranch( const QString &strCategory, const QString &strPath )
{
    return strPath == "Auto" || strCategory == strPath || strCategory.startsWith( strPath + '/' );
}

QString CategoryPath( QString strPath )
{
    if ( strPath.startsWith( "Auto/", Qt::CaseInsensitive ) )
        strPath.remove( 0, 5 );

    // Peter: Hammer groups lights and triggers directly under Entities. Claw has an extra
    // level for point and brush entities. Accept both spellings without duplicating a branch.
    if ( strPath.compare( "Entities/NPCs", Qt::CaseInsensitive ) == 0 )
        return "Entities/Point Entities/Monsters";

    if ( strPath.compare( "World Geometry/World Geometry", Qt::CaseInsensitive ) == 0 )
        return "World Geometry/World Brushes";

    for ( const auto &strCategory : CATEGORIES )
    {
        const auto strParent = strCategory.section( '/', 0, -2 );

        if ( strPath.compare( strParent, Qt::CaseInsensitive ) == 0 )
            return strParent;

        if ( strPath.startsWith( strParent + '/', Qt::CaseInsensitive ) )
            strPath.replace( 0, strParent.size(), strParent );

        if ( strPath.compare( strCategory, Qt::CaseInsensitive ) == 0 )
            return strCategory;

        if ( strCategory.startsWith( "Entities/" ) && !strCategory.endsWith( "/Other" ) &&
             strPath.compare( "Entities/" + strCategory.section( '/', -1 ), Qt::CaseInsensitive ) == 0 )
            return strCategory;
    }

    return strPath;
}

class CAutoVisGroups
{
public:
    explicit CAutoVisGroups( const FGDCatalog_t *pCatalog )
    {
        if ( !pCatalog )
            return;

        for ( const auto &Class : pCatalog->Classes )
            if ( Class.KindValue == FGDClassKind::Point && ( Class.bNode || Class.EditorFlags.any() ) )
                m_Classes.emplace( FoldedEntityName( Class.strName ), &Class );

        if ( pCatalog->AutoGroups.empty() )
            return;

        QSet<QString> Replaced;
        QMap<QString, QList<const FGDAutoRule_t *>> Rules;

        for ( const auto &Group : pCatalog->AutoGroups )
        {
            auto strPath = CategoryPath( QString::fromStdString( Group.strPath ) );
            const auto Existing = std::ranges::find_if( m_Paths, [&]( const QString &strExisting )
                                                        {
                                                            return strExisting.compare( strPath, Qt::CaseInsensitive ) == 0;
                                                        } );

            if ( Existing == m_Paths.end() )
                m_Paths.append( strPath );
            else
                strPath = *Existing;

            if ( Group.bReplace )
            {
                Replaced.insert( strPath );
                Rules[strPath].clear();
            }

            for ( const auto &Rule : Group.Rules )
                Rules[strPath].push_back( &Rule );
        }

        for ( auto It = Rules.cbegin(); It != Rules.cend(); ++It )
            for ( const auto pRule : It.value() )
            {
                auto &Matches = m_Rules[pRule->Match];
                const auto strValue = QString::fromStdString( pRule->strValue ).toCaseFolded();

                if ( pRule->bPrefix )
                {
                    Matches.PrefixLengths.insert( strValue.size() );
                    Matches.Prefixes[strValue].append( It.key() );
                }
                else
                {
                    Matches.Exact[strValue].append( It.key() );
                }
            }

        // Peter: Resolve replacements once. A large map can easily have over 100,000 faces.
        for ( const auto &strCategory : CATEGORIES )
            for ( const auto &strParent : Replaced )
                if ( InBranch( strCategory, strParent ) )
                    m_Disabled.insert( strCategory );
    }

    void Collect( QSet<QString> &Found, const MapEntity_t *pEntity, const CBrush *pBrush ) const
    {
        const auto Class = pEntity && !m_Classes.empty() ? m_Classes.find( FoldedEntityName( pEntity->strClassName ) ) : m_Classes.end();
        const auto strBase = pEntity ? EntityCategory( *pEntity, Class == m_Classes.end() ? nullptr : Class->second ) : QStringLiteral( "World Geometry/World Brushes" );
        bool bClassified = !m_Disabled.contains( strBase );

        if ( bClassified )
            Found.insert( strBase );

        if ( !m_Rules.empty() )
        {
            const auto strType = !pEntity ? "world" : pEntity->IsPoint() ? "point"
                                                                         : "brush";
            bClassified |= Match( Found, FGDAutoMatch::Type, strType );

            if ( pEntity )
                bClassified |= Match( Found, FGDAutoMatch::ClassName, QString::fromStdString( pEntity->strClassName ) );
        }

        if ( pBrush )
            for ( const auto &Face : pBrush->Faces() )
            {
                const auto strTexture = QString::fromStdString( Face.Texture.strName );
                const auto strPath = MaterialCategory( strTexture, !pEntity );

                if ( !strPath.isEmpty() && !m_Disabled.contains( strPath ) )
                {
                    Found.insert( strPath );
                    bClassified = true;
                }

                if ( !m_Rules.empty() )
                {
                    bClassified |= Match( Found, FGDAutoMatch::Texture, strTexture );

                    if ( !pEntity )
                        bClassified |= Match( Found, FGDAutoMatch::WorldTexture, strTexture );
                }
            }

        if ( !bClassified && ( pBrush || ( pEntity && pEntity->IsPoint() ) ) )
            Found.insert( "Unclassified" );
    }

    QStringList Paths( const QSet<QString> &Found ) const
    {
        QStringList Result;

        for ( const auto &strPath : m_Paths )
            if ( Found.contains( strPath ) )
                Result.append( strPath );

        return Result;
    }

private:
    struct Rules_t
    {
        QHash<QString, QStringList> Exact;
        QHash<QString, QStringList> Prefixes;
        QSet<qsizetype> PrefixLengths;
    };

    bool Match( QSet<QString> &Found, FGDAutoMatch Kind, const QString &strName ) const
    {
        const auto It = m_Rules.constFind( Kind );

        if ( It == m_Rules.cend() )
            return false;

        const auto strKey = strName.toCaseFolded();
        const auto fnAdd = [&]( const QStringList &Paths )
        {
            for ( const auto &strPath : Paths )
                Found.insert( strPath );

            return !Paths.empty();
        };

        bool bFound = fnAdd( It->Exact.value( strKey ) );

        for ( const auto nLength : It->PrefixLengths )
            if ( nLength <= strKey.size() )
                bFound |= fnAdd( It->Prefixes.value( strKey.left( nLength ) ) );

        return bFound;
    }

    QStringList m_Paths = CATEGORIES;
    QSet<QString> m_Disabled;
    std::map<std::string, const FGDClass_t *> m_Classes;
    QMap<FGDAutoMatch, Rules_t> m_Rules;
};

QString ExpansionKey( QString strPath )
{
#ifdef Q_OS_WIN
    strPath = strPath.toCaseFolded();
#endif
    const auto Digest = QCryptographicHash::hash( strPath.toUtf8(), QCryptographicHash::Sha256 ).toHex();

    return "Files/collapsedAutoVisGroups/" + QString::fromLatin1( Digest );
}

void AddCategoryTree( QTreeWidget &Tree, const QStringList &Paths, bool bCheckable )
{
    if ( Paths.isEmpty() )
        return;

    auto pRoot = new QTreeWidgetItem( &Tree, { QObject::tr( "Auto" ) } );
    pRoot->setData( 0, Qt::UserRole, "Auto" );

    if ( bCheckable )
        pRoot->setCheckState( 0, Qt::Checked );
    else
        pRoot->setFlags( Qt::ItemIsEnabled );

    QMap<QString, QTreeWidgetItem *> Branches;

    for ( const auto &strCategory : Paths )
    {
        QString strPath;
        auto pParent = pRoot;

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
                    pItem->setFlags( Qt::ItemIsEnabled );
                }
            }

            pParent = pItem;
        }
    }
}

}

void AddSelectionAutoVISGroups( QTreeWidget &Tree, const CDocument &Document, std::span<const MapMemberID> Members,
                                const FGDCatalog_t *pCatalog )
{
    const CAutoVisGroups Groups( pCatalog );
    QSet<QString> Found;

    for ( const auto &Member : Members )
    {
        if ( const auto pID = std::get_if<ObjectID_t>( &Member ) )
        {
            const auto Owner = Document.OwnerOf( *pID );

            if ( const auto pBrush = Document.FindBrush( *pID ) )
                Groups.Collect( Found, Owner ? Document.FindEntity( *Owner ) : nullptr, pBrush );
        }
        else if ( const auto pEntity = Document.FindEntity( std::get<EntityId>( Member ) ) )
        {
            Groups.Collect( Found, pEntity, nullptr );

            for ( const auto &Solid : pEntity->Solids )
                if ( const auto pBrush = std::get_if<ObjectID_t>( &Solid.Geometry ) )
                    Groups.Collect( Found, pEntity, Document.FindBrush( *pBrush ) );
        }
    }

    AddCategoryTree( Tree, Groups.Paths( Found ), false );
    Tree.expandAll();
}

void CMainWindow::InitializeAutoFilters()
{
    const auto fnRecordExpansion = [this]( QTreeWidgetItem *pItem, bool bCollapsed )
    {
        auto pWindow = CurrentMapWindow();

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
                 auto pWindow = CurrentMapWindow();

                 if ( !pWindow )
                     return;

                 auto &Map = *pWindow->Map();
                 const auto strPath = pItem->data( 0, Qt::UserRole ).toString();
                 const bool bHide = pItem->checkState( 0 ) == Qt::Unchecked;

                 for ( const auto &strCategory : Map.PopulatedAutoGroups )
                     if ( InBranch( strCategory, strPath ) )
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
        m_Layout.remove( strKey );
    else
        m_Layout.setValue( strKey, Map.CollapsedAutoGroups );
}

void CMainWindow::RestoreAutoExpansion( OpenMap_t &Map )
{
    if ( !Map.strFilePath.isEmpty() )
        Map.CollapsedAutoGroups = m_Layout.value( ExpansionKey( Map.strFilePath ) ).toStringList();
}

void CMainWindow::UpdateAutoFilterChecks( OpenMap_t *pMap, const EditResult *pEdit )
{
    const QSignalBlocker Blocked( m_pAutoFilters );
    m_pAutoFilters->setEnabled( pMap );

    if ( pMap && pMap->AutoGroupVersion != pMap->Document.Version() )
    {
        const CAutoVisGroups Groups( pMap->pClassCatalog.get() );
        QSet<QString> Found;

        // Peter: A pure addition can only populate more categories. A deletion, replacement
        // or skipped revision needs a fresh scan because a category may have lost its last member.
        const bool bAdded = pEdit && !pEdit->bMetadataChanged && pMap->AutoGroupVersion &&
                            pMap->AutoGroupVersion->iRevision + 1 == pEdit->Version.iRevision &&
                            std::ranges::all_of( pEdit->Changes, []( const BrushChange_t &Change )
                                                 {
                                                     return !Change.BeforeBounds && Change.AfterBounds;
                                                 } );

        if ( bAdded )
        {
            Found = QSet<QString>( pMap->PopulatedAutoGroups.begin(), pMap->PopulatedAutoGroups.end() );

            for ( const auto &Change : pEdit->Changes )
                Groups.Collect( Found, nullptr, pMap->Document.FindBrush( Change.ID ) );
        }
        else
        {
            for ( const auto &[ID, pEntity] : pMap->Document.Entities() )
                Groups.Collect( Found, pEntity, nullptr );

            for ( const auto &[ID, Brush] : pMap->Document.Brushes() )
            {
                const auto Owner = pMap->Document.OwnerOf( ID );
                Groups.Collect( Found, Owner ? pMap->Document.FindEntity( *Owner ) : nullptr, &Brush );
            }
        }

        pMap->PopulatedAutoGroups = Groups.Paths( Found );
        pMap->AutoGroupVersion = pMap->Document.Version();
    }

    const auto Paths = pMap ? pMap->PopulatedAutoGroups : QStringList{};

    if ( m_pAutoFilters->property( "categories" ).toStringList() != Paths )
    {
        m_pAutoFilters->clear();
        AddCategoryTree( *m_pAutoFilters, Paths, true );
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
            if ( InBranch( strCategory, strPath ) )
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

    if ( Hidden.empty() && Map.Annotations.bUnknownVisible )
        return;

    const CAutoVisGroups Groups( Map.pClassCatalog.get() );
    QSet<QString> Found;
    const auto fnHidden = [&]( const MapEntity_t *pEntity, const CBrush *pBrush )
    {
        if ( !Map.Annotations.bUnknownVisible && pEntity && ( !Map.pClassCatalog || !Map.pClassCatalog->Find( pEntity->strClassName ) ) )
            return true;

        if ( Hidden.empty() )
            return false;

        Found.clear();
        Groups.Collect( Found, pEntity, pBrush );

        for ( const auto &strPath : Found )
            if ( Hidden.contains( strPath ) )
                return true;

        return false;
    };

    for ( const auto &[ID, pEntity] : Map.Document.Entities() )
        if ( pEntity->IsPoint() && fnHidden( pEntity, nullptr ) )
            Points.insert( ID );

    for ( const auto &[ID, Brush] : Map.Document.Brushes() )
    {
        const auto Owner = Map.Document.OwnerOf( ID );

        if ( fnHidden( Owner ? Map.Document.FindEntity( *Owner ) : nullptr, &Brush ) )
            Brushes.insert( ID );
    }
}

}
