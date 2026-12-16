#include "entity_class_search.h"
#include "map_diagnostics.h"
#include "map_annotations.h"

#include "assets/fgd.h"
#include "core/entity_editing.h"
#include "core/map_path_camera.h"
#include "io/map_document.h"
#include "texture_catalog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QPushButton>
#include <QSet>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <utility>

namespace pble
{
    namespace
    {
        constexpr std::size_t ROW_LIMIT = 4096;

        QString Text( std::string_view strBytes )
        {
            return QString::fromUtf8( strBytes.data(), static_cast<qsizetype>( strBytes.size() ) );
        }

        std::optional<std::size_t> PropertyIndex( const MapEntity_t &Entity, QByteArrayView Key )
        {
            for ( std::size_t iLoopIndex = Entity.Properties.size(); iLoopIndex > 0; --iLoopIndex )
                if ( QByteArrayView( Entity.Properties[iLoopIndex - 1].first ).compare( Key, Qt::CaseInsensitive ) == 0 )
                    return iLoopIndex - 1;

            return {};
        }

        std::string_view PropertyValue( const MapEntity_t &Entity, QByteArrayView Key )
        {
            const auto IndexValue = PropertyIndex( Entity, Key );

            return IndexValue ? std::string_view( Entity.Properties[*IndexValue].second ) : std::string_view{};
        }

        QByteArray FoldedMapName( std::string_view strName )
        {
            return QByteArrayView( strName ).toByteArray().toLower();
        }

        QString MaterialLabel( std::string_view strValue )
        {
            const QByteArrayView BytesValue( strValue );

            return BytesValue.isValidUtf8() ? QString::fromUtf8( BytesValue ) : QString::fromLatin1( BytesValue );
        }

        QSet<QByteArray> MapTargetNames( const CDocument &Document )
        {
            QSet<QByteArray> Names;
            const auto &Metadata = Document.Metadata();
            const bool bHasPaths = Metadata.RMF && !Metadata.RMF->Paths.empty();
            std::vector<const MapEntity_t *> Entities;

            for ( const auto &[ID, pIndexed] : Document.Entities() )
            {
                const auto *pEntity = Document.FindEntity( ID );

                if ( !pEntity )
                    continue;

                const auto strName = PropertyValue( *pEntity, "targetname" );

                if ( !strName.empty() )
                    Names.insert( FoldedMapName( strName ) );

                if ( bHasPaths )
                    Entities.push_back( pEntity );
            }

            if ( bHasPaths )
            {
                for ( const auto &Path : Metadata.RMF->Paths )
                    Names.insert( FoldedMapName( Path.strName ) );

                const auto Assigned = MapPathNodeNames( Metadata.RMF->Paths, Entities, Metadata.WorldProperties );

                if ( const auto *pNodes = std::get_if<std::vector<std::string>>( &Assigned ) )
                    for ( const auto &strName : *pNodes )
                        Names.insert( FoldedMapName( strName ) );
            }

            return Names;
        }

        bool Matches( QStringView strCandidate, QStringView strQuery, bool bExact )
        {
            if ( strQuery.isEmpty() )
                return true;

            return bExact ? strCandidate.compare( strQuery, Qt::CaseInsensitive ) == 0 : strCandidate.contains( strQuery, Qt::CaseInsensitive );
        }

        bool MatchesProperties( const MapEntity_t &Entity, const EntityReportFilter_t &Filter )
        {
            if ( Filter.strKey.isEmpty() && Filter.strValue.isEmpty() )
                return true;

            const auto fnValueMatches = [&]( QStringView strCandidate )
            {
                return Matches( strCandidate, Filter.strValue, Filter.bExact );
            };

            if ( std::ranges::any_of( Entity.Properties, [&]( const auto &Property )
                                      {
                                          return Matches( Text( Property.first ), Filter.strKey, Filter.bExact ) && fnValueMatches( Text( Property.second ) );
                                      } ) )
                return true;

            if ( Matches( u"classname", Filter.strKey, Filter.bExact ) && fnValueMatches( Text( Entity.strClassName ) ) )
                return true;

            const auto fnHasRaw = [&]( std::string_view strKey )
            {
                return std::ranges::any_of( Entity.Properties, [&]( const auto &Entry )
                                            {
                                                return Entry.first == strKey;
                                            } );
            };

            if ( Entity.RMFOrigin && ( Entity.IsPoint() || *Entity.RMFOrigin != Vec3{} ) &&
                 Matches( u"origin", Filter.strKey, Filter.bExact ) && !fnHasRaw( "origin" ) )
            {
                const auto &vecOrigin = *Entity.RMFOrigin;

                if ( fnValueMatches( QStringLiteral( "%1 %2 %3" ).arg( vecOrigin.dblX, 0, 'g', 17 ).arg( vecOrigin.dblY, 0, 'g', 17 ).arg( vecOrigin.dblZ, 0, 'g', 17 ) ) )
                    return true;
            }

            return Entity.RMFSpawnFlags && *Entity.RMFSpawnFlags != 0 && Matches( u"spawnflags", Filter.strKey, Filter.bExact ) &&
                   !fnHasRaw( "spawnflags" ) && fnValueMatches( QString::number( *Entity.RMFSpawnFlags ) );
        }

        bool IsHidden( const CDocument &Document, const MapEntity_t &Entity, const std::set<ObjectID_t> &HiddenBrushes,
                       const std::set<EntityId> &HiddenPoints )
        {
            if ( Entity.IsPoint() )
                return HiddenPoints.contains( Entity.ID );

            return std::ranges::all_of( Entity.Solids, [&]( const MapSolid_t &Solid )
                                        {
                                            const auto ID = std::get<ObjectID_t>( Solid.Geometry );

                                            return !Document.FindBrush( ID ) || HiddenBrushes.contains( ID );
                                        } );
        }

        QString RowCountText( std::size_t nSize, std::size_t nTotal, const QString &strNoun )
        {
            if ( nSize == nTotal )
                return QObject::tr( "%1 %2" ).arg( nTotal ).arg( strNoun );

            return QObject::tr( "Showing %1 of %2 %3" ).arg( nSize ).arg( nTotal ).arg( strNoun );
        }

        QLabel *PlainLabel( const QString &strValue, QWidget &Parent )
        {
            auto pLabel = new QLabel( &Parent );
            pLabel->setTextFormat( Qt::PlainText );
            pLabel->setText( strValue );

            return pLabel;
        }

        QPushButton *AddAction( QDialogButtonBox &Buttons, const QString &strLabel, const char *pszName )
        {
            auto pButton = Buttons.addButton( strLabel, QDialogButtonBox::ActionRole );
            pButton->setObjectName( pszName );
            pButton->setAutoDefault( false );

            return pButton;
        }

        QString TargetLabel( const MapIssueTarget &Target )
        {
            if ( const auto *pEntity = std::get_if<EntityId>( &Target ) )
                return QObject::tr( "Entity %1" ).arg( pEntity->nNumber );

            if ( const auto *pFace = std::get_if<FaceID_t>( &Target ) )
                return QObject::tr( "Solid %1, face %2" ).arg( pFace->Brush.nNumber ).arg( pFace->iFace + 1 );

            if ( const auto *pSource = std::get_if<RetainedMapBrushLocation_t>( &Target ) )
            {
                const auto strOwner = pSource->Owner ? QObject::tr( "Entity %1" ).arg( pSource->Owner->nNumber ) : QStringLiteral( "worldspawn" );

                return pSource->iLine ? QObject::tr( "%1, source line %2" ).arg( strOwner ).arg( pSource->iLine )
                                      : QObject::tr( "%1, empty brush %2" ).arg( strOwner ).arg( pSource->iIndex + 1 );
            }

            return {};
        }

        bool IsPlayerStart( const MapEntity_t &Entity )
        {
            if ( !Entity.IsPoint() || !EntityOrigin( Entity ) )
                return false;

            const auto strName = Text( Entity.strClassName ).toCaseFolded();

            return strName == "info_player_start" || strName == "info_player_deathmatch" || strName == "info_player_coop" ||
                   strName == "info_player_teamspawn" || strName == "info_player_ct" || strName == "info_player_t";
        }

        bool ReservedKey( const QString &strKey, bool bWorld )
        {
            if ( strKey == "classname" || strKey == "origin" || strKey == "spawnflags" )
                return true;

            return bWorld && ( strKey == "mapversion" || strKey == "wad" );
        }

        void AddIssue( MapCheckResults_t &Results, MapIssueKind KindValue, QString strMessage, MapIssueTarget Target = {},
                       std::optional<std::size_t> PropertyRow = {} )
        {
            ++Results.nTotal;

            if ( Results.Issues.size() < ROW_LIMIT )
                Results.Issues.push_back( { KindValue, std::move( strMessage ), Target, PropertyRow } );
        }

        void CheckKeys( MapCheckResults_t &Results, const FGDClass_t &Definition, const MapProperties &Properties,
                        MapIssueTarget Target = {} )
        {
            QSet<QString> Declared;

            for ( const auto &Field : Definition.Properties )
                Declared.insert( Text( Field.strKey ).toCaseFolded() );

            QSet<QString> Reported;
            const bool bWorld = std::holds_alternative<std::monostate>( Target );
            const bool bManager = Text( Definition.strName ).compare( "multi_manager", Qt::CaseInsensitive ) == 0;

            for ( std::size_t iLoopIndex = 0; iLoopIndex < Properties.size(); ++iLoopIndex )
            {
                const auto &[strKey, strValue] = Properties[iLoopIndex];
                const auto strOriginal = Text( strKey );
                const auto strFolded = strOriginal.toCaseFolded();

                if ( ReservedKey( strFolded, bWorld ) || Declared.contains( strFolded ) || Reported.contains( strFolded ) )
                    continue;

                if ( bManager )
                {
                    bool bParsed{};
                    const auto dblDelay = Text( strValue ).toDouble( &bParsed );

                    if ( bParsed && std::isfinite( dblDelay ) )
                        continue;
                }

                Reported.insert( strFolded );
                AddIssue( Results, MapIssueKind::UnknownKey,
                          QObject::tr( "The active FGD omits key %2 on %1." ).arg( Text( Definition.strName ), strOriginal ), Target, iLoopIndex );
            }
        }

        struct CompilerOrder_t
        {
            const CDocument &Document;
            const std::set<ObjectID_t> *pExcluded;
            const std::set<EntityId> HiddenPoints;
            std::set<ObjectID_t> Attached;
            std::vector<ObjectID_t> World;
            std::vector<std::vector<ObjectID_t>> Entities;

            bool Visible( ObjectID_t ID ) const
            {
                return !pExcluded || !pExcluded->contains( ID );
            }

            void AppendAttached( const MapSolid_t &Solid, std::vector<ObjectID_t> &BrushIDs )
            {
                const auto ID = std::get<ObjectID_t>( Solid.Geometry );
                Attached.insert( ID );

                if ( Visible( ID ) && Document.FindBrush( ID ) )
                    BrushIDs.push_back( ID );
            }

            void Collect( const std::vector<MapObject_t> &Objects )
            {
                for ( const auto &Object : Objects )
                {
                    if ( const auto *pSolid = std::get_if<MapSolid_t>( &Object.Data ) )
                    {
                        AppendAttached( *pSolid, World );
                    }
                    else if ( const auto *pGroup = std::get_if<MapGroup_t>( &Object.Data ) )
                    {
                        Collect( pGroup->Objects );
                    }
                    else
                    {
                        const auto &Entity = std::get<MapEntity_t>( Object.Data );
                        std::vector<ObjectID_t> BrushIDs;

                        for ( const auto &Solid : Entity.Solids )
                            AppendAttached( Solid, BrushIDs );

                        if ( !BrushIDs.empty() || ( Entity.IsPoint() && !HiddenPoints.contains( Entity.ID ) ) )
                            Entities.push_back( std::move( BrushIDs ) );
                    }
                }
            }

            void AppendLoose()
            {
                std::vector<std::vector<ObjectID_t>> Batches;
                std::map<ObjectID_t, std::size_t> Grouped;

                for ( const auto &[ID, Brush] : Document.Brushes() )
                {
                    if ( Attached.contains( ID ) || !Visible( ID ) )
                        continue;

                    if ( const auto Group = Document.GroupOf( ID ) )
                    {
                        const auto [Row, bInserted] = Grouped.try_emplace( *Group, Batches.size() );

                        if ( bInserted )
                            Batches.emplace_back();

                        Batches[Row->second].push_back( ID );
                    }
                    else
                    {
                        Batches.push_back( { ID } );
                    }
                }

                for ( const auto &Batch : Batches )
                    World.insert( World.end(), Batch.begin(), Batch.end() );
            }
        };
    }

    EntityReportResults_t ReportEntities( const CDocument &Document, const std::set<ObjectID_t> &HiddenBrushes,
                                          const std::set<EntityId> &HiddenPoints, const EntityReportFilter_t &Filter, const MapAnnotations_t *pAnnotations )
    {
        EntityReportResults_t Results;
        Results.Rows.reserve( std::min( ROW_LIMIT, Document.Entities().size() ) );

        for ( const auto &[ID, pIndexed] : Document.Entities() )
        {
            const auto *pEntity = Document.FindEntity( ID );

            if ( !pEntity )
                continue;

            const auto Type = pEntity->IsPoint() ? EntityReportType::Point : EntityReportType::Brush;

            if ( Filter.Type != EntityReportType::Any && Filter.Type != Type )
                continue;

            const auto bHidden = ( pAnnotations && pEntity->IsPoint() && !pAnnotations->ShowsPoint( *pEntity ) ) || IsHidden( Document, *pEntity, HiddenBrushes, HiddenPoints );

            if ( ( Filter.Visibility == EntityReportVisibility::Visible && bHidden ) ||
                 ( Filter.Visibility == EntityReportVisibility::Hidden && !bHidden ) )
                continue;

            auto strClassName = Text( pEntity->strClassName );

            if ( !Matches( strClassName, Filter.strClassName, false ) || !MatchesProperties( *pEntity, Filter ) )
                continue;

            ++Results.nTotal;

            if ( Results.Rows.size() < ROW_LIMIT )
                Results.Rows.push_back( { ID, std::move( strClassName ), Text( PropertyValue( *pEntity, "targetname" ) ),
                                          Text( PropertyValue( *pEntity, "target" ) ), Type, bHidden } );
        }

        return Results;
    }

    MapCheckResults_t CheckMap( const CDocument &Document, const FGDCatalog_t *pClasses, const CTextureCatalog &Textures )
    {
        MapCheckResults_t Results;

        for ( const auto &SourceValue : RetainedMapBrushes( Document.Metadata() ) )
            AddIssue( Results, MapIssueKind::EmptySourceBrush, QObject::tr( "These brush planes enclose no volume. The original faces are retained." ), SourceValue );

        const bool bHasStart = std::ranges::any_of( Document.Entities(), [&]( const auto &Entry )
                                                    {
                                                        const auto *pEntity = Document.FindEntity( Entry.first );

                                                        return pEntity && IsPlayerStart( *pEntity );
                                                    } );

        if ( !bHasStart )
            AddIssue( Results, MapIssueKind::MissingPlayerStart, QObject::tr( "The map has no player start with a valid position." ) );

        QSet<QByteArray> Missing;
        std::optional<FaceID_t> FirstEmpty;
        bool bShownEmpty = false;

        for ( const auto &[ID, Brush] : Document.Brushes() )
        {
            for ( std::size_t iIndex = 0; iIndex < Brush.Faces().size(); ++iIndex )
            {
                const FaceID_t Face{ ID, iIndex };
                const auto &strMaterial = Brush.Faces()[iIndex].Texture.strName;

                if ( strMaterial.empty() )
                {
                    if ( !FirstEmpty )
                        FirstEmpty = Face;

                    bShownEmpty |= Results.Issues.size() < ROW_LIMIT;
                    AddIssue( Results, MapIssueKind::EmptyMaterial, QObject::tr( "The face has no material assigned." ), Face );

                    continue;
                }

                const auto strName = MaterialLabel( strMaterial );
                const auto Folded = FoldedMapName( strMaterial );

                if ( !Missing.contains( Folded ) && !Textures.Find( strName ) )
                {
                    Missing.insert( Folded );
                    AddIssue( Results, MapIssueKind::MissingMaterial,
                              QObject::tr( "Material %1 is unavailable in the active texture archives." ).arg( strName ), Face );
                }
            }
        }

        if ( FirstEmpty && !bShownEmpty )
            Results.Issues.back() = { MapIssueKind::EmptyMaterial, QObject::tr( "The face has no material assigned." ), *FirstEmpty };

        const auto Names = MapTargetNames( Document );

        for ( const auto &[ID, pIndexed] : Document.Entities() )
        {
            const auto *pEntity = Document.FindEntity( ID );

            if ( !pEntity )
                continue;

            if ( const auto Problem = PointOriginProblem( *pEntity ) )
                AddIssue( Results, MapIssueKind::PointPosition,
                          QObject::tr( "%1 has invalid or conflicting origin coordinates." ).arg( Text( pEntity->strClassName ) ), ID, Problem->Property );

            const auto strTarget = PropertyValue( *pEntity, "target" );

            if ( !strTarget.empty() && !Names.contains( FoldedMapName( strTarget ) ) )
            {
                const auto SourceClass = FoldedMapName( pEntity->strClassName );

                if ( SourceClass != "info_landmark" && SourceClass != "trigger_changelevel" )
                    AddIssue( Results, MapIssueKind::UnmatchedTarget, QObject::tr( "Unmatched 'target' field (%1)" ).arg( Text( strTarget ) ),
                              ID, PropertyIndex( *pEntity, "target" ) );
            }

            if ( !pClasses || pClasses->Classes.empty() )
                continue;

            const auto *pDefinition = pClasses->Find( pEntity->strClassName );

            if ( !pDefinition )
            {
                AddIssue( Results, MapIssueKind::UnknownClass,
                          QObject::tr( "Class %1 is missing from the active FGD definitions." ).arg( Text( pEntity->strClassName ) ), ID );

                continue;
            }

            const auto Type = pEntity->IsPoint() ? FGDClassKind::Point : FGDClassKind::Solid;

            if ( pDefinition->KindValue != Type )
                AddIssue( Results, MapIssueKind::WrongClassType,
                          QObject::tr( "Class %1 has a different object type in the active FGD." ).arg( Text( pEntity->strClassName ) ), ID );

            CheckKeys( Results, *pDefinition, pEntity->Properties, ID );
        }

        if ( const auto *pWorld = pClasses ? pClasses->Find( "worldspawn" ) : nullptr )
            CheckKeys( Results, *pWorld, Document.Metadata().WorldProperties );

        return Results;
    }

    MapInformation_t MapInformation( const CDocument &Document, const CTextureCatalog &Textures )
    {
        MapInformation_t Info;
        Info.iSolids = Document.Brushes().size();

        for ( const auto &[ID, pIndexed] : Document.Entities() )
        {
            if ( const auto *pEntity = Document.FindEntity( ID ) )
            {
                if ( pEntity->IsPoint() )
                    ++Info.iPointEntities;
                else
                    ++Info.iBrushEntities;
            }
        }

        for ( const auto &Texture : Textures.Textures() )
            Info.nCatalogDecodedBytes += static_cast<std::size_t>( Texture.Image.sizeInBytes() );

        QMap<QString, std::size_t> ArchiveRows;

        for ( const auto &strPath : Textures.ArchivePaths() )
        {
            ArchiveRows.insert( strPath, Info.Archives.size() );
            Info.Archives.push_back( { strPath } );
        }

        QSet<QByteArray> Referenced;

        for ( const auto &[ID, Brush] : Document.Brushes() )
        {
            Info.iFaces += Brush.Faces().size();

            for ( const auto &Face : Brush.Faces() )
            {
                const auto Folded = FoldedMapName( Face.Texture.strName );

                if ( Folded.isEmpty() || Referenced.contains( Folded ) )
                    continue;

                Referenced.insert( Folded );
                const auto *pTexture = Textures.Find( MaterialLabel( Face.Texture.strName ) );

                if ( !pTexture )
                {
                    ++Info.iUnresolvedTextures;

                    continue;
                }

                const auto nBytes = static_cast<std::size_t>( pTexture->Image.sizeInBytes() );
                Info.nReferencedDecodedBytes += nBytes;
                const auto Position = ArchiveRows.constFind( pTexture->strArchivePath );

                if ( Position != ArchiveRows.constEnd() )
                {
                    auto &Archive = Info.Archives[*Position];
                    ++Archive.iReferencedTextures;
                    Archive.nReferencedDecodedBytes += nBytes;
                }
            }
        }

        Info.iReferencedTextures = static_cast<std::size_t>( Referenced.size() );

        return Info;
    }

    std::optional<ObjectID_t> CompilerBrushAt( const CDocument &Document, std::size_t nZeroBasedEntityNumber,
                                               std::size_t nZeroBasedBrushNumber, const std::set<ObjectID_t> *pExcluded )
    {
        CompilerOrder_t Order{ Document, pExcluded, pExcluded ? HiddenPointEntities( Document ) : std::set<EntityId>{}, {}, {}, {} };
        Order.Collect( Document.Metadata().Objects );

        if ( nZeroBasedEntityNumber == 0 )
            Order.AppendLoose();
        else if ( nZeroBasedEntityNumber > Order.Entities.size() )
            return {};

        const auto &Brushes = nZeroBasedEntityNumber == 0 ? Order.World : Order.Entities[nZeroBasedEntityNumber - 1];

        return nZeroBasedBrushNumber < Brushes.size() ? std::optional{ Brushes[nZeroBasedBrushNumber] } : std::nullopt;
    }

    std::optional<EntityReportAction_t> ShowEntityReport( QWidget &Parent, const CDocument &Document,
                                                          const std::set<ObjectID_t> &HiddenBrushes, const std::set<EntityId> &HiddenPoints,
                                                          const std::function<bool( const std::vector<EntityId> &, bool )> &fnQuickHide,
                                                          const MapAnnotations_t *pAnnotations )
    {
        QDialog Dialog( &Parent );
        Dialog.setObjectName( "EntityReport" );
        Dialog.setWindowTitle( QObject::tr( "Entity Report" ) );
        Dialog.resize( 780, 530 );

        auto pLayout = new QVBoxLayout( &Dialog );
        auto pFilters = new QFormLayout;
        pLayout->addLayout( pFilters );

        auto pType = new QComboBox( &Dialog );
        pType->setObjectName( "EntityReportType" );
        pType->addItems( { QObject::tr( "All entities" ), QObject::tr( "Point entities" ), QObject::tr( "Brush entities" ) } );
        pFilters->addRow( QObject::tr( "Type" ), pType );

        auto pVisibility = new QComboBox( &Dialog );
        pVisibility->setObjectName( "EntityReportVisibility" );
        pVisibility->addItems( { QObject::tr( "Any visibility" ), QObject::tr( "Visible" ), QObject::tr( "Hidden" ) } );
        pFilters->addRow( QObject::tr( "Visibility" ), pVisibility );

        QSet<QString> MapClasses;

        for ( const auto &[ID, pEntity] : Document.Entities() )
            MapClasses.insert( Text( pEntity->strClassName ) );

        auto Classes = MapClasses.values();
        Classes.sort( Qt::CaseInsensitive );
        auto pClasses = new QComboBox( &Dialog );
        pClasses->setEditable( true );
        pClasses->addItems( Classes );
        pClasses->setCurrentIndex( -1 );
        EnableEntityClassSearch( *pClasses );
        auto pClassName = pClasses->lineEdit();
        pClassName->setObjectName( "EntityReportClass" );
        pFilters->addRow( QObject::tr( "Class contains" ), pClasses );

        auto pKey = new QLineEdit( &Dialog );
        pKey->setObjectName( "EntityReportKey" );
        pFilters->addRow( QObject::tr( "Key" ), pKey );

        auto pValue = new QLineEdit( &Dialog );
        pValue->setObjectName( "EntityReportValue" );
        pFilters->addRow( QObject::tr( "Value" ), pValue );

        auto pExact = new QCheckBox( QObject::tr( "Exact key and value match" ), &Dialog );
        pExact->setObjectName( "EntityReportExact" );
        pFilters->addRow( pExact );

        auto pTable = new QTableWidget( &Dialog );
        pTable->setObjectName( "EntityReportRows" );
        pTable->setAccessibleName( QObject::tr( "Matching entities" ) );
        pTable->setColumnCount( 5 );
        pTable->setHorizontalHeaderLabels( { QObject::tr( "Class" ), QObject::tr( "Targetname" ), QObject::tr( "Target" ),
                                             QObject::tr( "Type" ), QObject::tr( "Visibility" ) } );
        pTable->setSelectionBehavior( QAbstractItemView::SelectRows );
        pTable->setSelectionMode( QAbstractItemView::ExtendedSelection );
        pTable->setEditTriggers( QAbstractItemView::NoEditTriggers );
        pTable->setAlternatingRowColors( true );
        pTable->verticalHeader()->hide();

        for ( const int iColumn : { 0, 1, 2 } )
            pTable->horizontalHeader()->setSectionResizeMode( iColumn, QHeaderView::Stretch );

        for ( const int iColumn : { 3, 4 } )
            pTable->horizontalHeader()->setSectionResizeMode( iColumn, QHeaderView::ResizeToContents );

        pLayout->addWidget( pTable, 1 );

        auto pSummary = PlainLabel( {}, Dialog );
        pSummary->setObjectName( "EntityReportSummary" );
        pLayout->addWidget( pSummary );

        auto pButtons = new QDialogButtonBox( QDialogButtonBox::Close, &Dialog );
        auto pMark = AddAction( *pButtons, QObject::tr( "Mark" ), "EntityReportMark" );
        auto pCenter = AddAction( *pButtons, QObject::tr( "Center" ), "EntityReportCenter" );
        auto pProperties = AddAction( *pButtons, QObject::tr( "Properties…" ), "EntityReportProperties" );
        auto pHide = AddAction( *pButtons, QObject::tr( "Hide" ), "EntityReportHide" );
        auto pRestore = AddAction( *pButtons, QObject::tr( "Restore" ), "EntityReportRestore" );
        pHide->setVisible( bool( fnQuickHide ) );
        pRestore->setVisible( bool( fnQuickHide ) );
        pRestore->setToolTip( QObject::tr( "Remove temporary hides only. VisGroups, filters and the cordon still apply." ) );
        auto pRemove = AddAction( *pButtons, QObject::tr( "Delete" ), "EntityReportDelete" );
        pLayout->addWidget( pButtons );
        QObject::connect( pButtons, &QDialogButtonBox::rejected, &Dialog, &QDialog::reject );

        EntityReportResults_t Matches;
        std::optional<EntityReportAction_t> ActionValue;
        QTimer TypingDelay( &Dialog );
        TypingDelay.setSingleShot( true );
        TypingDelay.setInterval( 110 );
        const auto fnUpdateButtons = [&]
        {
            const auto nCount = TypingDelay.isActive() ? 0 : pTable->selectionModel()->selectedRows().size();
            pMark->setEnabled( nCount > 0 );
            pCenter->setEnabled( nCount > 0 );
            pProperties->setEnabled( nCount == 1 );
            pHide->setEnabled( nCount > 0 );
            pRestore->setEnabled( nCount > 0 );
            pRemove->setEnabled( nCount > 0 );
        };

        const auto fnChoose = [&]( EntityReportCommand Command )
        {
            const auto Selected = pTable->selectionModel()->selectedRows();

            if ( TypingDelay.isActive() || Selected.isEmpty() || ( Command == EntityReportCommand::Properties && Selected.size() != 1 ) )
                return;

            ActionValue = EntityReportAction_t{ Command, {} };

            for ( const auto &Row : Selected )
                ActionValue->Entities.push_back( Matches.Rows[static_cast<std::size_t>( Row.row() )].ID );

            Dialog.accept();
        };

        QObject::connect( pMark, &QPushButton::clicked, &Dialog, [&]
                          {
                              fnChoose( EntityReportCommand::Mark );
                          } );

        QObject::connect( pCenter, &QPushButton::clicked, &Dialog, [&]
                          {
                              fnChoose( EntityReportCommand::Center );
                          } );

        QObject::connect( pProperties, &QPushButton::clicked, &Dialog, [&]
                          {
                              fnChoose( EntityReportCommand::Properties );
                          } );

        QObject::connect( pRemove, &QPushButton::clicked, &Dialog, [&]
                          {
                              fnChoose( EntityReportCommand::Delete );
                          } );

        QObject::connect( pTable, &QTableWidget::cellDoubleClicked, &Dialog, [&]
                          {
                              fnChoose( EntityReportCommand::Properties );
                          } );

        QObject::connect( pTable->selectionModel(), &QItemSelectionModel::selectionChanged, &Dialog, fnUpdateButtons );

        const auto fnRefresh = [&]
        {
            const EntityReportFilter_t Filter{ static_cast<EntityReportType>( pType->currentIndex() ),
                                               static_cast<EntityReportVisibility>( pVisibility->currentIndex() ), pClassName->text(), pKey->text(),
                                               pValue->text(), pExact->isChecked() };
            Matches = ReportEntities( Document, HiddenBrushes, HiddenPoints, Filter, pAnnotations );
            pTable->clearSelection();
            pTable->setRowCount( static_cast<int>( Matches.Rows.size() ) );

            for ( int iLoopIndex = 0; iLoopIndex < pTable->rowCount(); ++iLoopIndex )
            {
                const auto &Row = Matches.Rows[static_cast<std::size_t>( iLoopIndex )];
                const std::array Cells{ Row.strClassName, Row.strTargetName, Row.strTarget,
                                        Row.Type == EntityReportType::Point ? QObject::tr( "Point" ) : QObject::tr( "Brush" ),
                                        Row.bHidden ? QObject::tr( "Hidden" ) : QObject::tr( "Visible" ) };

                for ( std::size_t iColumn = 0; iColumn < Cells.size(); ++iColumn )
                    pTable->setItem( iLoopIndex, static_cast<int>( iColumn ), new QTableWidgetItem( Cells[iColumn] ) );
            }

            const auto strNoun = Matches.nTotal == 1 ? QObject::tr( "matching entity" ) : QObject::tr( "matching entities" );
            pSummary->setText( RowCountText( Matches.Rows.size(), Matches.nTotal, strNoun ) );
            fnUpdateButtons();
        };

        const auto fnVisibility = [&]( bool bHide )
        {
            if ( !fnQuickHide || TypingDelay.isActive() )
                return;

            std::vector<EntityId> IDs;

            for ( const auto &Index : pTable->selectionModel()->selectedRows() )
                IDs.push_back( Matches.Rows[static_cast<std::size_t>( Index.row() )].ID );

            if ( !fnQuickHide( IDs, bHide ) )
            {
                Dialog.reject();
                return;
            }

            fnRefresh();
            const std::set<EntityId> Selected( IDs.begin(), IDs.end() );

            for ( int iRow = 0; iRow < pTable->rowCount(); ++iRow )
            {
                if ( Selected.contains( Matches.Rows[static_cast<std::size_t>( iRow )].ID ) )
                    pTable->selectionModel()->select( pTable->model()->index( iRow, 0 ), QItemSelectionModel::Select | QItemSelectionModel::Rows );
            }

            if ( !bHide )
                pSummary->setText( pSummary->text() + " - " + pRestore->toolTip() );
        };

        QObject::connect( pHide, &QPushButton::clicked, &Dialog, [&]
                          {
                              fnVisibility( true );
                          } );
        QObject::connect( pRestore, &QPushButton::clicked, &Dialog, [&]
                          {
                              fnVisibility( false );
                          } );
        QObject::connect( &TypingDelay, &QTimer::timeout, &Dialog, fnRefresh );

        for ( auto pField : { pClassName, pKey, pValue } )
            QObject::connect( pField, &QLineEdit::textChanged, &Dialog, [&]
                              {
                                  TypingDelay.start();
                                  fnUpdateButtons();
                              } );

        const auto fnFilterChanged = [&]
        {
            TypingDelay.stop();
            fnRefresh();
        };

        QObject::connect( pType, &QComboBox::currentIndexChanged, &Dialog, fnFilterChanged );
        QObject::connect( pVisibility, &QComboBox::currentIndexChanged, &Dialog, fnFilterChanged );
        QObject::connect( pExact, &QCheckBox::toggled, &Dialog, fnFilterChanged );
        fnRefresh();
        Dialog.exec();

        return ActionValue;
    }

    bool CanRepairMaterial( MapIssueKind KindValue, const QString &strCurrentMaterial, const CTextureCatalog &Textures )
    {
        if ( strCurrentMaterial.isEmpty() || std::ranges::any_of( strCurrentMaterial, []( QChar Character )
                                                                  {
                                                                      return Character == '"' || Character.unicode() < 32 || Character.unicode() == 127;
                                                                  } ) )
            return false;

        return KindValue == MapIssueKind::EmptyMaterial || ( KindValue == MapIssueKind::MissingMaterial && Textures.Find( strCurrentMaterial ) );
    }

    std::vector<std::pair<FaceID_t, TextureProjection_t>> MaterialRepairs( const CDocument &Document, const CTextureCatalog &Textures,
                                                                           const QString &strCurrentMaterial, MapIssueKind KindValue, FaceID_t Face, bool bAll )
    {
        const auto *pBrush = Document.FindBrush( Face.Brush );

        if ( !pBrush || Face.iFace >= pBrush->Faces().size() || !CanRepairMaterial( KindValue, strCurrentMaterial, Textures ) )
            return {};

        const bool bMissing = KindValue == MapIssueKind::MissingMaterial;
        const auto &Original = pBrush->Faces()[Face.iFace].Texture;
        const auto Selected = FoldedMapName( Original.strName );

        if ( bMissing ? Selected.isEmpty() || Textures.Find( MaterialLabel( Original.strName ) ) : !Selected.isEmpty() )
            return {};

        const auto strReplacement = ( bMissing ? Textures.Find( strCurrentMaterial )->strName : strCurrentMaterial ).toStdString();
        std::vector<std::pair<FaceID_t, TextureProjection_t>> Fixes;
        const auto fnAdd = [&]( FaceID_t ID, const TextureProjection_t &ProjectionValue )
        {
            auto Edited = ProjectionValue;
            Edited.strName = strReplacement;
            Fixes.emplace_back( ID, std::move( Edited ) );
        };

        if ( !bMissing && !bAll )
        {
            fnAdd( Face, Original );

            return Fixes;
        }

        for ( const auto &[ID, Solid] : Document.Brushes() )
        {
            for ( std::size_t iLoopIndex = 0; iLoopIndex < Solid.Faces().size(); ++iLoopIndex )
            {
                const auto &Texture = Solid.Faces()[iLoopIndex].Texture;

                if ( FoldedMapName( Texture.strName ) == Selected ||
                     ( bMissing && bAll && !Texture.strName.empty() && !Textures.Find( MaterialLabel( Texture.strName ) ) ) )
                    fnAdd( { ID, iLoopIndex }, Texture );
            }
        }

        return Fixes;
    }

    void ShowMapDiagnostics( QWidget &Parent, const CDocument &Document, const FGDCatalog_t *pClasses,
                             const CTextureCatalog &Textures, const QString &strCurrentMaterial,
                             const std::function<void( const MapDiagnosticAction_t & )> &fnHandle )
    {
        QDialog Dialog( &Parent );
        Dialog.setObjectName( "MapDiagnostics" );
        Dialog.setWindowTitle( QObject::tr( "Check map for problems" ) );
        Dialog.resize( 790, 480 );

        auto pLayout = new QVBoxLayout( &Dialog );
        auto pIssues = new QListWidget( &Dialog );
        pIssues->setObjectName( "MapDiagnosticsRows" );
        pIssues->setAccessibleName( QObject::tr( "Map issues" ) );
        pIssues->setWordWrap( true );
        pIssues->setAlternatingRowColors( true );
        pLayout->addWidget( pIssues, 1 );

        auto pDetails = PlainLabel( {}, Dialog );
        pDetails->setObjectName( "MapDiagnosticsDetails" );
        pDetails->setWordWrap( true );
        pLayout->addWidget( pDetails );

        auto pSummary = PlainLabel( {}, Dialog );
        pSummary->setObjectName( "MapDiagnosticsSummary" );
        pLayout->addWidget( pSummary );

        auto pButtons = new QDialogButtonBox( QDialogButtonBox::Close, &Dialog );
        auto pNavigate = AddAction( *pButtons, QObject::tr( "Go to error" ), "MapDiagnosticsNavigate" );
        auto pProperties = AddAction( *pButtons, QObject::tr( "Properties..." ), "MapDiagnosticsProperties" );
        auto pFix = AddAction( *pButtons, QObject::tr( "Fix" ), "MapDiagnosticsFix" );
        auto pFixAll = AddAction( *pButtons, QObject::tr( "Fix all (of type)" ), "MapDiagnosticsFixAll" );
        pLayout->addWidget( pButtons );
        QObject::connect( pButtons, &QDialogButtonBox::rejected, &Dialog, &QDialog::reject );

        MapCheckResults_t Results;
        DocumentVersion_t Version;
        QString strSwatch;
        const auto fnSelected = [&]() -> const MapIssue_t *
        {
            const auto iRow = pIssues->currentRow();

            return iRow < 0 ? nullptr : &Results.Issues[static_cast<std::size_t>( iRow )];
        };

        const auto fnUpdateButtons = [&]
        {
            const auto *pIssue = fnSelected();
            const auto *pID = pIssue ? std::get_if<EntityId>( &pIssue->Target ) : nullptr;
            pNavigate->setEnabled( pID || ( pIssue && std::holds_alternative<FaceID_t>( pIssue->Target ) ) );
            pProperties->setEnabled( pID || ( pIssue && pIssue->KindValue == MapIssueKind::UnknownKey ) );
            bool bFixable = false;
            QString strHelp;

            if ( pIssue )
            {
                switch ( pIssue->KindValue )
                {
                case MapIssueKind::EmptyMaterial:
                case MapIssueKind::MissingMaterial:
                    bFixable = CanRepairMaterial( pIssue->KindValue, strSwatch, Textures );

                    if ( pIssue->KindValue == MapIssueKind::EmptyMaterial )
                        strHelp = bFixable ? QObject::tr( "Fix assigns %1 to this face. Fix all fills every empty face." ).arg( strSwatch )
                                           : QObject::tr( "Choose a current material to fill the empty face." );
                    else
                        strHelp = bFixable ? QObject::tr( "Fix replaces every use of this missing material with %1. Fix all replaces every missing material." ).arg( strSwatch )
                                           : QObject::tr( "Mount the missing texture archive or choose an available material for replacement." );

                    break;
                case MapIssueKind::EmptySourceBrush:
                    bFixable = true;
                    strHelp = QObject::tr( "Fix removes these zero-volume source planes. Removing a brush entity's last brush also removes the empty entity." );

                    break;
                case MapIssueKind::PointPosition:
                {
                    const auto *pPoint = pID ? Document.FindEntity( *pID ) : nullptr;
                    const auto Problem = pPoint ? PointOriginProblem( *pPoint ) : std::nullopt;
                    bFixable = Problem && Problem->RepairValue;
                    strHelp = bFixable ? QObject::tr( "Fix restores damaged origin fields from the saved coordinates %1. Fix all repairs points with a single known position." ).arg( Text( *Problem->RepairValue ) )
                                       : QObject::tr( "Choose the intended coordinates in Properties." );

                    break;
                }
                case MapIssueKind::UnknownKey:
                    strHelp = QObject::tr( "FGD advisory. The game may use this field. Open Properties to inspect its stored key and value." );

                    break;
                case MapIssueKind::UnknownClass:
                case MapIssueKind::WrongClassType:
                    strHelp = QObject::tr( "FGD advisory. Check the game configuration and inspect the entity class in Properties." );

                    break;
                case MapIssueKind::UnmatchedTarget:
                    strHelp = QObject::tr( "Open Properties to check the destination against the intended entity or path name." );

                    break;
                case MapIssueKind::MissingPlayerStart:
                    strHelp = QObject::tr( "Place a player start at the intended spawn position." );

                    break;
                }
            }

            pDetails->setVisible( !strHelp.isEmpty() );
            pDetails->setText( strHelp );
            pFix->setEnabled( bFixable );
            pFixAll->setEnabled( bFixable );
        };

        const auto fnRefresh = [&]
        {
            const int iRow = pIssues->currentRow();
            const QSignalBlocker Quiet( pIssues );
            Results = CheckMap( Document, pClasses, Textures );
            Version = Document.Version();
            strSwatch = strCurrentMaterial;
            pIssues->clear();

            for ( const auto &Issue : Results.Issues )
            {
                const auto strTarget = TargetLabel( Issue.Target );
                pIssues->addItem( strTarget.isEmpty() ? Issue.strMessage : QObject::tr( "%1 · %2" ).arg( strTarget, Issue.strMessage ) );
            }

            if ( pIssues->count() )
                pIssues->setCurrentRow( std::clamp( iRow, 0, pIssues->count() - 1 ) );

            const auto strNoun = Results.nTotal == 1 ? QObject::tr( "issue" ) : QObject::tr( "issues" );
            pSummary->setText( Results.nTotal == 0 ? QObject::tr( "No map issues found." ) : RowCountText( Results.Issues.size(), Results.nTotal, strNoun ) );
            fnUpdateButtons();
        };

        const auto fnChoose = [&]( MapDiagnosticCommand Command )
        {
            if ( Document.Version() != Version || strSwatch != strCurrentMaterial )
            {
                fnRefresh();

                return;
            }

            const auto *pIssue = fnSelected();

            if ( !pIssue || ( Command == MapDiagnosticCommand::Navigate && !pNavigate->isEnabled() ) )
                return;

            const MapDiagnosticAction_t ActionValue{ Command, *pIssue };
            const bool bInspect = Command == MapDiagnosticCommand::Navigate || Command == MapDiagnosticCommand::Properties;

            if ( bInspect )
                Dialog.accept();

            fnHandle( ActionValue );

            if ( !bInspect )
                fnRefresh();
        };

        QObject::connect( pIssues, &QListWidget::currentRowChanged, &Dialog, fnUpdateButtons );
        QObject::connect( pIssues, &QListWidget::itemDoubleClicked, &Dialog, [&]
                          {
                              fnChoose( MapDiagnosticCommand::Navigate );
                          } );

        QObject::connect( pNavigate, &QPushButton::clicked, &Dialog, [&]
                          {
                              fnChoose( MapDiagnosticCommand::Navigate );
                          } );

        QObject::connect( pProperties, &QPushButton::clicked, &Dialog, [&]
                          {
                              fnChoose( MapDiagnosticCommand::Properties );
                          } );

        QObject::connect( pFix, &QPushButton::clicked, &Dialog, [&]
                          {
                              fnChoose( MapDiagnosticCommand::Fix );
                          } );

        QObject::connect( pFixAll, &QPushButton::clicked, &Dialog, [&]
                          {
                              fnChoose( MapDiagnosticCommand::FixAll );
                          } );

        fnRefresh();
        Dialog.exec();
    }

    void ShowMapInformation( QWidget &Parent, const MapInformation_t &Info )
    {
        QDialog Dialog( &Parent );
        Dialog.setObjectName( "MapInformation" );
        Dialog.setWindowTitle( QObject::tr( "Map Information" ) );
        Dialog.resize( 720, 470 );

        auto pLayout = new QVBoxLayout( &Dialog );
        auto pSummary = new QFormLayout;
        pLayout->addLayout( pSummary );
        const QLocale Locale;
        const auto fnCount = [&]( std::size_t iValue )
        {
            return Locale.toString( static_cast<qulonglong>( iValue ) );
        };

        const auto fnBytes = [&]( std::size_t iValue )
        {
            return Locale.formattedDataSize( static_cast<qint64>( iValue ), 2, QLocale::DataSizeIecFormat );
        };

        pSummary->addRow( QObject::tr( "Solids" ), PlainLabel( fnCount( Info.iSolids ), Dialog ) );
        pSummary->addRow( QObject::tr( "Faces" ), PlainLabel( fnCount( Info.iFaces ), Dialog ) );
        pSummary->addRow( QObject::tr( "Point entities" ), PlainLabel( fnCount( Info.iPointEntities ), Dialog ) );
        pSummary->addRow( QObject::tr( "Brush entities" ), PlainLabel( fnCount( Info.iBrushEntities ), Dialog ) );
        pSummary->addRow( QObject::tr( "Referenced textures" ), PlainLabel( fnCount( Info.iReferencedTextures ), Dialog ) );
        pSummary->addRow( QObject::tr( "Unresolved textures" ), PlainLabel( fnCount( Info.iUnresolvedTextures ), Dialog ) );
        pSummary->addRow( QObject::tr( "Decoded referenced images" ), PlainLabel( fnBytes( Info.nReferencedDecodedBytes ), Dialog ) );
        pSummary->addRow( QObject::tr( "Decoded image data in active catalog" ), PlainLabel( fnBytes( Info.nCatalogDecodedBytes ), Dialog ) );

        if ( Info.Archives.empty() )
        {
            pLayout->addWidget( PlainLabel( QObject::tr( "No texture archives are mounted." ), Dialog ) );
            pLayout->addStretch( 1 );
        }
        else
        {
            auto pArchives = new QTableWidget( static_cast<int>( Info.Archives.size() ), 3, &Dialog );
            pArchives->setObjectName( "MapInformationArchives" );
            pArchives->setAccessibleName( QObject::tr( "Mounted texture archives" ) );
            pArchives->setHorizontalHeaderLabels( { QObject::tr( "Mounted texture archive" ), QObject::tr( "Referenced textures" ),
                                                    QObject::tr( "Decoded referenced data" ) } );
            pArchives->setEditTriggers( QAbstractItemView::NoEditTriggers );
            pArchives->verticalHeader()->hide();
            pArchives->horizontalHeader()->setSectionResizeMode( 0, QHeaderView::Stretch );
            pArchives->horizontalHeader()->setSectionResizeMode( 1, QHeaderView::ResizeToContents );
            pArchives->horizontalHeader()->setSectionResizeMode( 2, QHeaderView::ResizeToContents );

            for ( int iLoopIndex = 0; iLoopIndex < pArchives->rowCount(); ++iLoopIndex )
            {
                const auto &Archive = Info.Archives[static_cast<std::size_t>( iLoopIndex )];
                auto pArchiveName = new QTableWidgetItem( QFileInfo( Archive.strPath ).fileName() );
                pArchiveName->setToolTip( QStringLiteral( "<qt>%1</qt>" ).arg( Archive.strPath.toHtmlEscaped() ) );
                pArchives->setItem( iLoopIndex, 0, pArchiveName );
                pArchives->setItem( iLoopIndex, 1, new QTableWidgetItem( fnCount( Archive.iReferencedTextures ) ) );
                pArchives->setItem( iLoopIndex, 2, new QTableWidgetItem( fnBytes( Archive.nReferencedDecodedBytes ) ) );
            }

            pLayout->addWidget( pArchives, 1 );
        }

        auto pButtons = new QDialogButtonBox( QDialogButtonBox::Close, &Dialog );
        QObject::connect( pButtons, &QDialogButtonBox::rejected, &Dialog, &QDialog::reject );
        pLayout->addWidget( pButtons );
        Dialog.exec();
    }
}
