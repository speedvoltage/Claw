#include "map_document.h"
#include "source_plane.h"

#include <algorithm>
#include <limits>
#include <map>
#include <stdexcept>
#include <tuple>

namespace pble
{
    namespace
    {
        struct GroupDisplay_t
        {
            bool bVisible;
            MapColor Color;
        };

        using VISGroups = std::map<std::int32_t, GroupDisplay_t>;

        struct Visibility_t
        {
            bool bMember{};
            bool bHidden{};
            Vec3 vecColor;
        };

        VISGroups GetVISGroups( const MapFile_t &Map, const std::set<std::int32_t> &Revealed = {} )
        {
            VISGroups ResultValue;

            if ( Map.RMF )
            {
                for ( const auto &Group : Map.RMF->VISGroupsValue )
                {
                    if ( Group.iID != 0 )
                    {
                        ResultValue.emplace( Group.iID, GroupDisplay_t{ Group.bVisible || Revealed.contains( Group.iID ),
                                                                        { Group.Color[0], Group.Color[1], Group.Color[2] } } );
                    }
                }
            }

            return ResultValue;
        }

        Visibility_t WithMembership( const VISGroups &Groups, const MapObjectHeader_t &Header, Visibility_t Inherited )
        {
            for ( const auto iID : Header.AdditionalVISGroups )
                if ( const auto Group = Groups.find( iID ); Group != Groups.end() )
                {
                    Inherited.bMember = true;
                    Inherited.bHidden |= !Group->second.bVisible;
                }

            if ( const auto Group = Groups.find( Header.iVISGroupID ); Group != Groups.end() )
            {
                Inherited.bMember = true;
                Inherited.bHidden = Inherited.bHidden || !Group->second.bVisible;
                const auto &Color = Group->second.Color;
                Inherited.vecColor = { Color[0] / 255.0, Color[1] / 255.0, Color[2] / 255.0 };
            }

            return Inherited;
        }

        MapSolid_t DetachSolid( const MapSolid_t &SourceValue, const CBrush &Brush, bool bIncludeBrushSource )
        {
            const auto ID = std::get<ObjectID_t>( SourceValue.Geometry );
            MapSolid_t Copy{ Brush, SourceValue.Header, {}, bIncludeBrushSource ? std::optional{ ID } : std::nullopt };

            if ( SourceValue.SourcePlanePoints.size() == Brush.Faces().size() )
                Copy.SourcePlanePoints = SourceValue.SourcePlanePoints;

            for ( const auto &Plane : SourceValue.RedundantPlanes )
                if ( ContainsBrush( Plane, Brush ) )
                    Copy.RedundantPlanes.push_back( Plane );

            if ( SourceValue.FaceFields.size() == Brush.Faces().size() )
                Copy.FaceFields = SourceValue.FaceFields;

            return Copy;
        }

        struct Snapshot_t
        {
            const CDocument &Document;
            const std::set<ObjectID_t> *pExcluded;
            const std::set<EntityId> *pExcludedPoints;
            const VISGroups &Groups;
            bool bIncludeBrushSources;
            std::set<ObjectID_t> SourceIDs;

            std::optional<MapSolid_t> CopySolid( const MapSolid_t &SourceValue )
            {
                const auto ID = std::get<ObjectID_t>( SourceValue.Geometry );

                if ( ID.iDocumentID != Document.Version().iDocumentID || !SourceIDs.insert( ID ).second )
                {
                    throw std::invalid_argument( "The map tree does not match the document's brush identities." );
                }

                const auto *pBrush = Document.FindBrush( ID );

                if ( !pBrush || ( pExcluded && pExcluded->contains( ID ) ) )
                {
                    return {};
                }

                return DetachSolid( SourceValue, *pBrush, bIncludeBrushSources );
            }

            std::vector<MapObject_t> CopyObjects( const std::vector<MapObject_t> &ObjectsValue, Visibility_t Inherited )
            {
                std::vector<MapObject_t> ResultValue;
                ResultValue.reserve( ObjectsValue.size() );

                for ( const auto &Object : ObjectsValue )
                {
                    if ( const auto *pSolid = std::get_if<MapSolid_t>( &Object.Data ) )
                    {
                        if ( auto Copy = CopySolid( *pSolid ) )
                        {
                            ResultValue.push_back( { std::move( *Copy ) } );
                        }
                    }
                    else if ( const auto *pEntity = std::get_if<MapEntity_t>( &Object.Data ) )
                    {
                        const bool bHidden = pExcludedPoints && pEntity->IsPoint() ? pExcludedPoints->contains( pEntity->ID ) : pExcluded && WithMembership( Groups, pEntity->Header, Inherited ).bHidden;

                        if ( bHidden && pEntity->IsPoint() )
                        {
                            continue;
                        }

                        auto Copy = *pEntity;
                        Copy.ID = {};
                        Copy.Solids.clear();

                        if ( bHidden )
                            Copy.RetainedBrushes.clear();

                        for ( const auto &Solid : pEntity->Solids )
                        {
                            if ( auto CopyOfSolid = CopySolid( Solid ) )
                            {
                                Copy.Solids.push_back( std::move( *CopyOfSolid ) );
                            }
                        }

                        if ( pEntity->IsPoint() || !Copy.Solids.empty() || !Copy.RetainedBrushes.empty() )
                        {
                            ResultValue.push_back( { std::move( Copy ) } );
                        }
                    }
                    else
                    {
                        const auto &Group = std::get<MapGroup_t>( Object.Data );
                        auto Children = CopyObjects( Group.Objects, WithMembership( Groups, Group.Header, Inherited ) );

                        if ( !pExcluded || !Children.empty() )
                        {
                            const int iCells = Children.size() == Group.Objects.size() ? Group.iTerrainCells : 0;
                            ResultValue.push_back( { MapGroup_t{ Group.Header, std::move( Children ), {}, iCells, iCells ? Group.TerrainLayout : std::vector<Vec2_t>{}, iCells ? Group.TerrainSurface : std::vector<Vec3>{} } } );
                        }
                    }
                }

                return ResultValue;
            }
        };

        void AddVisibility( const MapSolid_t &Solid, const CDocument &Document, const VISGroups &Groups,
                            Visibility_t Inherited, MapBrushVisibility_t &ResultValue )
        {
            const auto ID = std::get<ObjectID_t>( Solid.Geometry );

            if ( !Document.FindBrush( ID ) )
            {
                return;
            }

            const auto Visibility = WithMembership( Groups, Solid.Header, Inherited );

            if ( Visibility.bMember )
            {
                ResultValue.Members.insert( ID );
                ResultValue.Colors.emplace( ID, Visibility.vecColor );
            }

            if ( Visibility.bHidden )
            {
                ResultValue.Hidden.insert( ID );
            }
        }

        void CollectVisibility( const std::vector<MapObject_t> &ObjectsValue, const CDocument &Document, const VISGroups &Groups,
                                Visibility_t Inherited, MapBrushVisibility_t *pBrushes, std::set<EntityId> *pHiddenPoints )
        {
            for ( const auto &Object : ObjectsValue )
            {
                if ( const auto *pSolid = std::get_if<MapSolid_t>( &Object.Data ) )
                {
                    if ( pBrushes )
                    {
                        AddVisibility( *pSolid, Document, Groups, Inherited, *pBrushes );
                    }
                }
                else if ( const auto *pEntity = std::get_if<MapEntity_t>( &Object.Data ) )
                {
                    const auto Visibility = WithMembership( Groups, pEntity->Header, Inherited );

                    if ( pHiddenPoints && Visibility.bHidden && pEntity->IsPoint() )
                    {
                        pHiddenPoints->insert( pEntity->ID );
                    }

                    if ( pBrushes )
                    {
                        for ( const auto &Solid : pEntity->Solids )
                        {
                            AddVisibility( Solid, Document, Groups, Visibility, *pBrushes );
                        }
                    }
                }
                else
                {
                    const auto &Group = std::get<MapGroup_t>( Object.Data );
                    CollectVisibility( Group.Objects, Document, Groups, WithMembership( Groups, Group.Header, Inherited ),
                                       pBrushes, pHiddenPoints );
                }
            }
        }

        bool FinishImport( CDocument &Document, const std::optional<EditResult> &ResultValue )
        {
            if ( !ResultValue )
            {
                return false;
            }

            Document.SetHistoryLimit( 0 );
            Document.SetHistoryLimit( std::numeric_limits<std::size_t>::max() );
            Document.MarkSaved( ResultValue->Version );

            return true;
        }

        template <class Objects, class Visit>
        void VisitEntityRecords( Objects &ObjectsValue, const Visit &fnVisit )
        {
            for ( auto &Object : ObjectsValue )
            {
                if ( auto *pEntity = std::get_if<MapEntity_t>( &Object.Data ) )
                    fnVisit( std::optional{ pEntity->ID }, pEntity->RetainedBrushes );
                else if ( auto *pGroup = std::get_if<MapGroup_t>( &Object.Data ) )
                    VisitEntityRecords( pGroup->Objects, fnVisit );
            }
        }
    }

    std::vector<RetainedMapBrushLocation_t> RetainedMapBrushes( const MapFile_t &Map )
    {
        std::vector<RetainedMapBrushLocation_t> ResultValue;
        const auto fnCollect = [&]( std::optional<EntityId> Owner, const std::vector<MapRetainedBrush_t> &Records )
        {
            for ( std::size_t iLoopIndex = 0; iLoopIndex < Records.size(); ++iLoopIndex )
                ResultValue.push_back( { Owner, iLoopIndex, Records[iLoopIndex].iLine } );
        };

        fnCollect( {}, Map.RetainedBrushes );
        VisitEntityRecords( Map.Objects, fnCollect );
        std::ranges::sort( ResultValue, {}, []( const auto &Item )
                           {
                               return std::tuple{ Item.iLine, Item.Owner, Item.iIndex };
                           } );

        return ResultValue;
    }

    std::optional<EditResult> RemoveRetainedMapBrushes( CDocument &Document,
                                                        std::span<const RetainedMapBrushLocation_t> LocationsValue )
    {
        if ( LocationsValue.empty() )
            return {};

        std::map<std::optional<EntityId>, std::map<std::size_t, std::size_t>> Requested;

        for ( const auto &Item : LocationsValue )
        {
            if ( !Requested[Item.Owner].emplace( Item.iIndex, Item.iLine ).second )
                return {};
        }

        auto Metadata = Document.Metadata();
        std::size_t iRemoved{};
        const auto fnRemove = [&]( std::optional<EntityId> Owner, std::vector<MapRetainedBrush_t> &Records )
        {
            const auto Group = Requested.find( Owner );

            if ( Group == Requested.end() )
                return;

            for ( const auto &[iIndex, iLine] : Group->second )
            {
                if ( iIndex >= Records.size() || Records[iIndex].iLine != iLine )
                    return;
            }

            std::size_t iIndex{};
            iRemoved += std::erase_if( Records, [&]( const auto & )
                                       {
                                           return Group->second.contains( iIndex++ );
                                       } );
        };

        fnRemove( {}, Metadata.RetainedBrushes );
        VisitEntityRecords( Metadata.Objects, fnRemove );

        if ( iRemoved != LocationsValue.size() )
            return {};

        const auto fnPrune = [&]( const auto &fnSelf, std::vector<MapObject_t> &ObjectsValue ) -> void
        {
            std::erase_if( ObjectsValue, [&]( const MapObject_t &Object )
                           {
                               const auto *pEntity = std::get_if<MapEntity_t>( &Object.Data );

                               return pEntity && Requested.contains( pEntity->ID ) && pEntity->RetainedBrushes.empty() && std::ranges::none_of( pEntity->Solids, [&]( const auto &Solid )
                                                                                                                                                {
                                                                                                                                                    return Document.FindBrush( std::get<ObjectID_t>( Solid.Geometry ) );
                                                                                                                                                } );
                           } );

            for ( auto &Object : ObjectsValue )
                if ( auto *pGroup = std::get_if<MapGroup_t>( &Object.Data ) )
                    fnSelf( fnSelf, pGroup->Objects );
        };

        fnPrune( fnPrune, Metadata.Objects );

        auto Edit = Document.BeginEdit();
        Edit.SetMetadata( std::move( Metadata ) );

        return Document.Commit( Edit );
    }

    bool LoadMapGeometry( MapFile_t &Detached, CDocument &Fresh )
    {
        if ( Fresh.Version().iRevision != 0 )
        {
            return false;
        }

        if ( Detached == MapFile_t{} )
        {
            return true;
        }

        auto Edit = Fresh.BeginEdit();
        Edit.SetMetadata( Detached );

        return FinishImport( Fresh, Fresh.Commit( Edit, &Detached ) );
    }

    bool ImportMap( MapFile_t Detached, CDocument &Fresh )
    {
        if ( Fresh.Version().iRevision != 0 )
        {
            return false;
        }

        if ( Detached == MapFile_t{} )
        {
            return true;
        }

        auto Edit = Fresh.BeginEdit();
        Edit.SetMetadata( std::move( Detached ) );

        return FinishImport( Fresh, Fresh.Commit( Edit ) );
    }

    std::optional<MapSolid_t> SnapshotSolid( const CDocument &Document, ObjectID_t ID )
    {
        const auto *pBrush = Document.FindBrush( ID );

        return pBrush ? std::optional{ DetachSolid( Document.BrushRecord( ID ), *pBrush, false ) } : std::nullopt;
    }

    MapFile_t SnapshotMap( const MapFile_t &Attached, const CDocument &Document, const std::set<ObjectID_t> *pExcluded,
                           bool bIncludeBrushSources, const std::set<EntityId> *pExcludedPoints )
    {
        const auto Groups = pExcluded ? GetVISGroups( Attached ) : VISGroups{};
        Snapshot_t Snapshot{ Document, pExcluded, pExcludedPoints, Groups, bIncludeBrushSources, {} };
        const auto World = WithMembership( Groups, Attached.WorldHeader, {} );
        MapFile_t ResultValue{ Attached.WorldProperties, Snapshot.CopyObjects( Attached.Objects, World ),
                               Attached.WorldHeader, Attached.RMF };

        if ( !pExcluded || !World.bHidden )
            ResultValue.RetainedBrushes = Attached.RetainedBrushes;

        std::map<ObjectID_t, std::size_t> AddedGroups;

        for ( const auto &[ID, Brush] : Document.Brushes() )
        {
            if ( Snapshot.SourceIDs.contains( ID ) || ( pExcluded && pExcluded->contains( ID ) ) )
            {
                continue;
            }

            MapObject_t Object{ DetachSolid( Document.BrushRecord( ID ), Brush, bIncludeBrushSources ) };

            if ( const auto Group = Document.GroupOf( ID ) )
            {
                auto [Position, bInserted] = AddedGroups.try_emplace( *Group, ResultValue.Objects.size() );

                if ( bInserted )
                {
                    ResultValue.Objects.push_back( { MapGroup_t{ MapObjectHeader_t::ForNewGroup( Group->nNumber ), {} } } );
                }

                auto &Target = std::get<MapGroup_t>( ResultValue.Objects[Position->second].Data );
                Target.Objects.push_back( std::move( Object ) );
            }
            else
            {
                ResultValue.Objects.push_back( std::move( Object ) );
            }
        }

        return ResultValue;
    }

    MapFile_t SnapshotMap( const CDocument &Document, const std::set<ObjectID_t> *pExcluded, bool bIncludeBrushSources,
                           const std::set<EntityId> *pExcludedPoints )
    {
        return SnapshotMap( Document.Metadata(), Document, pExcluded, bIncludeBrushSources, pExcludedPoints );
    }

    MapBrushVisibility_t MapBrushVisibility( const MapFile_t &Attached, const CDocument &Document, const std::set<std::int32_t> &Revealed )
    {
        const auto Groups = GetVISGroups( Attached, Revealed );
        MapBrushVisibility_t ResultValue;
        const auto World = WithMembership( Groups, Attached.WorldHeader, {} );
        CollectVisibility( Attached.Objects, Document, Groups, World, &ResultValue, nullptr );

        if ( World.bMember )
        {
            for ( const auto &[ID, Brush] : Document.Brushes() )
            {
                ResultValue.Members.insert( ID );
                ResultValue.Colors.try_emplace( ID, World.vecColor );

                if ( World.bHidden )
                    ResultValue.Hidden.insert( ID );
            }
        }

        return ResultValue;
    }

    MapBrushVisibility_t MapBrushVisibility( const CDocument &Document )
    {
        return MapBrushVisibility( Document.Metadata(), Document );
    }

    std::set<EntityId> HiddenPointEntities( const CDocument &Document, const std::set<std::int32_t> &Revealed )
    {
        const auto &Map = Document.Metadata();
        const auto Groups = GetVISGroups( Map, Revealed );
        std::set<EntityId> ResultValue;
        CollectVisibility( Map.Objects, Document, Groups, WithMembership( Groups, Map.WorldHeader, {} ), nullptr, &ResultValue );

        return ResultValue;
    }
}
