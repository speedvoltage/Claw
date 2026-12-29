#pragma once

#include "map_file.h"

#include <set>

namespace claw
{

struct MapBrushVisibility_t
{
    std::set<ObjectID_t> Members;
    std::set<ObjectID_t> Hidden;
    std::map<ObjectID_t, Vec3> Colors;
};

struct RetainedMapBrushLocation_t
{
    std::optional<EntityId> Owner;
    std::size_t iIndex{};
    std::size_t iLine{};
    std::optional<ObjectID_t> Group{};
    std::uint64_t nIdentity{};

    bool operator==( const RetainedMapBrushLocation_t & ) const = default;
};

struct RetainedView_t
{
    RetainedMapBrushLocation_t Location;
    const MapRetainedBrush_t *pRecord;
    bool bHidden;
};

enum class RepairBasis
{
    PlanePoints,
    StoredPlanes,
    Windings
};

std::vector<RetainedView_t> RetainedMapRecords( const MapFile_t &Map, const std::set<std::int32_t> &Revealed = {} );
MapResult<MapSolid_t> PreviewRetainedBrush( const MapRetainedBrush_t &Draft, RepairBasis Basis );
std::optional<EditResult> EditRetainedMapBrush( CDocument &Document, const RetainedMapBrushLocation_t &Location,
                                                MapRetainedBrush_t Draft, std::optional<RepairBasis> Basis );

std::vector<RetainedMapBrushLocation_t> RetainedMapBrushes( const MapFile_t &Map );
std::optional<EditResult> RemoveRetainedMapBrushes( CDocument &Document,
                                                    std::span<const RetainedMapBrushLocation_t> LocationsValue );

bool LoadMapGeometry( MapFile_t &Detached, CDocument &Fresh );
bool ImportMap( MapFile_t Detached, CDocument &Fresh );
std::optional<MapSolid_t> SnapshotSolid( const CDocument &Document, ObjectID_t ID );
MapFile_t SnapshotMap( const MapFile_t &Attached, const CDocument &Document,
                       const std::set<ObjectID_t> *pExcluded = nullptr, bool bIncludeBrushSources = false,
                       const std::set<EntityId> *pExcludedPoints = nullptr );
MapFile_t SnapshotMap( const CDocument &Document, const std::set<ObjectID_t> *pExcluded = nullptr,
                       bool bIncludeBrushSources = false, const std::set<EntityId> *pExcludedPoints = nullptr );
MapBrushVisibility_t MapBrushVisibility( const MapFile_t &Attached, const CDocument &Document, const std::set<std::int32_t> &Revealed = {} );
MapBrushVisibility_t MapBrushVisibility( const CDocument &Document );
std::set<EntityId> HiddenPointEntities( const CDocument &Document, const std::set<std::int32_t> &Revealed = {} );

}
