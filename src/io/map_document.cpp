#include "map_document.h"
#include "map_import.h"
#include "source_plane.h"

#include <algorithm>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <tuple>
#include <vector>

namespace claw
{

using std::optional;
using std::set;
using std::vector;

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

VISGroups GetVISGroups( const MapFile_t &Map, const set<std::int32_t> &Revealed = {} )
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
    MapSolid_t Copy{ Brush, SourceValue.Header, {}, bIncludeBrushSource ? optional{ ID } : std::nullopt };

    Copy.pEntityTerrain = SourceValue.pEntityTerrain;
    Copy.nSourceIdentity = SourceValue.nSourceIdentity;
    Copy.pJMFAdjustment = SourceValue.pJMFAdjustment;

    if ( SourceValue.pJMFSamples && SourceValue.pJMFSamples->Vertices.size() == Brush.Vertices().size() &&
         SourceValue.pJMFSamples->Supports.size() == Brush.Faces().size() )
        Copy.pJMFSamples = SourceValue.pJMFSamples;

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
    const set<ObjectID_t> *pExcluded;
    const set<EntityId> *pExcludedPoints;
    const VISGroups &Groups;
    bool bIncludeBrushSources;
    set<ObjectID_t> SourceIDs;

    optional<MapSolid_t> CopySolid( const MapSolid_t &SourceValue )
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

    vector<MapObject_t> CopyObjects( const vector<MapObject_t> &ObjectsValue, Visibility_t Inherited )
    {
        vector<MapObject_t> ResultValue;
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
                    ResultValue.push_back( { MapGroup_t{ Group.Header, std::move( Children ), {}, iCells, iCells ? Group.TerrainLayout : vector<Vec2_t>{}, iCells ? Group.TerrainSurface : vector<Vec3>{}, iCells ? Group.TerrainBorders : vector<vector<std::size_t>>{} } } );
                    std::get<MapGroup_t>( ResultValue.back().Data ).RetainedBrushes = Group.RetainedBrushes;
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

void CollectVisibility( const vector<MapObject_t> &ObjectsValue, const CDocument &Document, const VISGroups &Groups,
                        Visibility_t Inherited, MapBrushVisibility_t *pBrushes, set<EntityId> *pHiddenPoints )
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

bool FinishImport( CDocument &Document, const optional<EditResult> &ResultValue )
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

using BrushRemovals = std::map<optional<EntityId>, std::map<std::size_t, std::size_t>>;

void PruneEmptyOwners( vector<MapObject_t> &Objects, const BrushRemovals &Requested, const CDocument &Document )
{
    const auto fnEmptyOwner = [&]( const MapObject_t &Object )
    {
        const auto *pEntity = std::get_if<MapEntity_t>( &Object.Data );

        if ( !pEntity || !Requested.contains( pEntity->ID ) || !pEntity->RetainedBrushes.empty() )
            return false;

        for ( const auto &Solid : pEntity->Solids )
            if ( Document.FindBrush( std::get<ObjectID_t>( Solid.Geometry ) ) )
                return false;

        return true;
    };

    std::erase_if( Objects, fnEmptyOwner );

    for ( auto &Object : Objects )
        if ( auto pGroup = std::get_if<MapGroup_t>( &Object.Data ) )
            PruneEmptyOwners( pGroup->Objects, Requested, Document );
}

}

vector<RetainedView_t> RetainedMapRecords( const MapFile_t &Map, const set<std::int32_t> &Revealed )
{
    vector<RetainedView_t> Results;

    if ( !HasRetainedGeometry( Map ) )
        return Results;

    const auto Groups = GetVISGroups( Map, Revealed );
    const auto fnCollect = [&]( optional<EntityId> Owner, optional<ObjectID_t> Group, const auto &Records, Visibility_t Visibility )
    {
        for ( std::size_t i = 0; i < Records.size(); ++i )
        {
            const auto &Record = Records[i];
            Results.push_back( { { Owner, i, Record.iLine, Group, Record.nIdentity }, &Record, WithMembership( Groups, Record.Header, Visibility ).bHidden } );
        }
    };
    const auto fnVisit = [&]( const auto &fnSelf, const vector<MapObject_t> &Objects, Visibility_t Visibility ) -> void
    {
        for ( const auto &Object : Objects )
        {
            if ( const auto *pGroup = std::get_if<MapGroup_t>( &Object.Data ) )
            {
                const auto Members = WithMembership( Groups, pGroup->Header, Visibility );
                fnCollect( {}, pGroup->ID, pGroup->RetainedBrushes, Members );
                fnSelf( fnSelf, pGroup->Objects, Members );
            }
            else if ( const auto *pEntity = std::get_if<MapEntity_t>( &Object.Data ) )
                fnCollect( pEntity->ID, {}, pEntity->RetainedBrushes, WithMembership( Groups, pEntity->Header, Visibility ) );
        }
    };

    const auto World = WithMembership( Groups, Map.WorldHeader, {} );
    fnCollect( {}, {}, Map.RetainedBrushes, World );
    fnVisit( fnVisit, Map.Objects, World );
    std::ranges::sort( Results, {}, []( const auto &Item )
                       {
                           return std::tuple{ Item.Location.iLine, Item.pRecord->iStart, Item.Location.nIdentity };
                       } );

    return Results;
}

vector<RetainedMapBrushLocation_t> RetainedMapBrushes( const MapFile_t &Map )
{
    vector<RetainedMapBrushLocation_t> ResultValue;

    for ( const auto &Item : RetainedMapRecords( Map ) )
        ResultValue.push_back( Item.Location );

    return ResultValue;
}

MapResult<MapSolid_t> PreviewRetainedBrush( const MapRetainedBrush_t &Draft, RepairBasis Basis )
try
{
    if ( Draft.bOpaque )
        return MapFileError_t{ "Unsupported or incomplete data. Only the original record can be preserved." };

    if ( Draft.Faces.size() < 4 || Draft.Faces.size() > CBrush::MAX_FACES )
        return MapFileError_t{ "A closed solid requires at least four faces within the supported face limit." };

    vector<FacePlane_t> Planes;
    vector<ImportFace_t> Faces;
    vector<MapFaceFields_t> Fields;

    for ( std::size_t i = 0; i < Draft.Faces.size(); ++i )
    {
        const auto &Face = Draft.Faces[i];
        const auto *pLoop = i < Draft.Loops.size() ? &Draft.Loops[i] : nullptr;

        if ( pLoop )
            Fields.push_back( pLoop->Fields );

        if ( Basis == RepairBasis::Windings )
        {
            if ( !pLoop || pLoop->Vertices.size() < 3 )
                return MapFileError_t{ "Missing winding on face " + std::to_string( i + 1 ) };

            Faces.push_back( { pLoop->Vertices, {}, Face.Texture } );
            continue;
        }

        const auto Plane = Basis == RepairBasis::PlanePoints ? MapFacePlane( Face.Points ) : pLoop ? pLoop->Plane
                                                                                                   : std::nullopt;
        const auto Unit = Plane ? Plane->Unit() : std::nullopt;

        if ( !Unit )
            return MapFileError_t{ "Invalid or missing plane on face " + std::to_string( i + 1 ) };

        if ( !Face.Texture.ValidForNormal( Unit->vecNormal ) )
            return MapFileError_t{ "Invalid texture projection on face " + std::to_string( i + 1 ) };

        Planes.push_back( { *Unit, Face.Texture } );
    }

    if ( Fields.size() != Draft.Faces.size() )
        Fields.clear();

    if ( Basis == RepairBasis::Windings )
    {
        auto Result = MapImport_t{}.Solid( Faces, Draft.Header );

        if ( auto *pSolid = std::get_if<MapSolid_t>( &Result ) )
            pSolid->FaceFields = std::move( Fields );

        return Result;
    }

    auto Brush = CBrush::FromPlanes( Planes );

    if ( !Brush || Brush->Faces().size() != Planes.size() )
        return MapFileError_t{ "Planes do not form a closed convex solid with every face. Check reversed, duplicate or missing planes." };

    return MapSolid_t{ std::move( *Brush ), Draft.Header, std::move( Fields ) };
}
catch ( const MapFileError_t &Error )
{
    return Error;
}

optional<EditResult> EditRetainedMapBrush( CDocument &Document, const RetainedMapBrushLocation_t &Location,
                                           MapRetainedBrush_t Draft, optional<RepairBasis> Basis )
{
    auto Map = Document.Metadata();
    vector<MapRetainedBrush_t> *pRecords = nullptr;
    auto *pObjects = &Map.Objects;
    MapEntity_t *pOwner = nullptr;

    const auto fnFind = [&]( const auto &fnSelf, vector<MapObject_t> &Objects ) -> void
    {
        for ( auto &Object : Objects )
        {
            if ( auto *pGroup = std::get_if<MapGroup_t>( &Object.Data ) )
            {
                if ( Location.Group == pGroup->ID )
                {
                    pRecords = &pGroup->RetainedBrushes;
                    pObjects = &pGroup->Objects;
                }
                else
                    fnSelf( fnSelf, pGroup->Objects );
            }
            else if ( auto *pEntity = std::get_if<MapEntity_t>( &Object.Data ); pEntity && Location.Owner == pEntity->ID )
            {
                pOwner = pEntity;
                pRecords = &pEntity->RetainedBrushes;
            }
        }
    };

    if ( Location.Owner || Location.Group )
        fnFind( fnFind, Map.Objects );
    else
        pRecords = &Map.RetainedBrushes;

    if ( !pRecords || Location.iIndex >= pRecords->size() )
        return {};

    auto &Record = pRecords->at( Location.iIndex );

    if ( Record.nIdentity != Location.nIdentity || Record.iLine != Location.iLine || Draft.nIdentity != Record.nIdentity ||
         Record.bOpaque || Draft.bOpaque || Draft.Header != Record.Header || Draft.iStart != Record.iStart || Draft.iEnd != Record.iEnd )
        return {};

    if ( Basis )
    {
        auto Result = PreviewRetainedBrush( Draft, *Basis );
        auto *pSolid = std::get_if<MapSolid_t>( &Result );

        if ( !pSolid )
            return {};

        pSolid->nSourceIdentity = Record.nIdentity;
        const auto nEarlier = static_cast<std::size_t>( std::ranges::count_if( *pRecords, [&]( const auto &Other )
                                                                               {
                                                                                   return Other.iOrder < Record.iOrder;
                                                                               } ) );
        const auto iInsert = Record.iOrder - std::min( Record.iOrder, nEarlier );

        if ( pOwner )
            pOwner->Solids.insert( pOwner->Solids.begin() + std::min( iInsert, pOwner->Solids.size() ), std::move( *pSolid ) );
        else
            pObjects->insert( pObjects->begin() + std::min( iInsert, pObjects->size() ), MapObject_t{ std::move( *pSolid ) } );

        pRecords->erase( pRecords->begin() + Location.iIndex );
    }
    else
    {
        Draft.bEdited = true;
        Record = std::move( Draft );
    }

    auto Edit = Document.BeginEdit();
    Edit.SetSourceBrushEdit( std::move( Map ) );

    return Document.Commit( Edit );
}

optional<EditResult> RemoveRetainedMapBrushes( CDocument &Document,
                                               std::span<const RetainedMapBrushLocation_t> LocationsValue )
{
    if ( LocationsValue.empty() )
        return {};

    const auto Current = RetainedMapBrushes( Document.Metadata() );
    const auto fnLess = []( const RetainedMapBrushLocation_t &A, const RetainedMapBrushLocation_t &B )
    {
        return std::tie( A.Owner, A.Group, A.iIndex, A.iLine, A.nIdentity ) < std::tie( B.Owner, B.Group, B.iIndex, B.iLine, B.nIdentity );
    };
    const set<RetainedMapBrushLocation_t, decltype( fnLess )> Available( Current.begin(), Current.end() );
    std::map<ObjectID_t, set<std::size_t>> Groups;
    BrushRemovals Requested;

    for ( const auto &Item : LocationsValue )
    {
        if ( !Available.contains( Item ) )
            return {};

        if ( Item.Group )
        {
            Groups[*Item.Group].insert( Item.iIndex );
            continue;
        }

        if ( !Requested[Item.Owner].emplace( Item.iIndex, Item.iLine ).second )
            return {};
    }

    auto Metadata = Document.Metadata();
    std::size_t nRemoved{};
    const auto fnRemove = [&]( optional<EntityId> Owner, vector<MapRetainedBrush_t> &Records )
    {
        const auto Group = Requested.find( Owner );

        if ( Group == Requested.end() )
            return true;

        for ( const auto &[iIndex, iLine] : Group->second )
        {
            if ( iIndex >= Records.size() || Records[iIndex].iLine != iLine )
                return false;
        }

        std::size_t iIndex{};
        nRemoved += std::erase_if( Records, [&]( const auto & )
                                   {
                                       return Group->second.contains( iIndex++ );
                                   } );

        return true;
    };

    if ( !fnRemove( {}, Metadata.RetainedBrushes ) )
        return {};

    const bool bValid = VisitMapEntities( Metadata.Objects, [&]( MapEntity_t &Entity )
                                          {
                                              return fnRemove( Entity.ID, Entity.RetainedBrushes );
                                          } );

    const auto fnGroups = [&]( const auto &fnSelf, vector<MapObject_t> &Objects ) -> void
    {
        for ( auto &Object : Objects )
        {
            if ( auto *pGroup = std::get_if<MapGroup_t>( &Object.Data ) )
            {
                if ( const auto It = Groups.find( pGroup->ID ); It != Groups.end() )
                {
                    std::size_t iIndex{};
                    nRemoved += std::erase_if( pGroup->RetainedBrushes, [&]( const auto & )
                                               {
                                                   return It->second.contains( iIndex++ );
                                               } );
                }

                fnSelf( fnSelf, pGroup->Objects );
            }
        }
    };
    fnGroups( fnGroups, Metadata.Objects );

    if ( !bValid || nRemoved != LocationsValue.size() )
        return {};

    PruneEmptyOwners( Metadata.Objects, Requested, Document );

    auto Edit = Document.BeginEdit();
    Edit.SetSourceBrushEdit( std::move( Metadata ) );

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

    return FinishImport( Fresh, Fresh.Commit( Edit, &Detached, {}, true ) );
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

    return FinishImport( Fresh, Fresh.Commit( Edit, nullptr, {}, true ) );
}

optional<MapSolid_t> SnapshotSolid( const CDocument &Document, ObjectID_t ID )
{
    const auto *pBrush = Document.FindBrush( ID );

    return pBrush ? optional{ DetachSolid( Document.BrushRecord( ID ), *pBrush, false ) } : std::nullopt;
}

MapFile_t SnapshotMap( const MapFile_t &Attached, const CDocument &Document, const set<ObjectID_t> *pExcluded,
                       bool bIncludeBrushSources, const set<EntityId> *pExcludedPoints )
{
    const auto Groups = pExcluded ? GetVISGroups( Attached ) : VISGroups{};
    Snapshot_t Snapshot{ Document, pExcluded, pExcludedPoints, Groups, bIncludeBrushSources, {} };
    const auto World = WithMembership( Groups, Attached.WorldHeader, {} );
    MapFile_t ResultValue{ Attached.WorldProperties, Snapshot.CopyObjects( Attached.Objects, World ),
                           Attached.WorldHeader, Attached.RMF };
    ResultValue.pSource = Attached.pSource;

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

MapFile_t SnapshotMap( const CDocument &Document, const set<ObjectID_t> *pExcluded, bool bIncludeBrushSources,
                       const set<EntityId> *pExcludedPoints )
{
    return SnapshotMap( Document.Metadata(), Document, pExcluded, bIncludeBrushSources, pExcludedPoints );
}

MapBrushVisibility_t MapBrushVisibility( const MapFile_t &Attached, const CDocument &Document, const set<std::int32_t> &Revealed )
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

set<EntityId> HiddenPointEntities( const CDocument &Document, const set<std::int32_t> &Revealed )
{
    const auto &Map = Document.Metadata();
    const auto Groups = GetVISGroups( Map, Revealed );
    set<EntityId> ResultValue;
    CollectVisibility( Map.Objects, Document, Groups, WithMembership( Groups, Map.WorldHeader, {} ), nullptr, &ResultValue );

    return ResultValue;
}

}
