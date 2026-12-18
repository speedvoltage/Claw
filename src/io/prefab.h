#pragma once

#include "map_file.h"
#include "core/entity_links.h"

#include <functional>
#include <memory>
#include <set>

namespace pble
{
    enum class PrefabLibraryFormat
    {
        PBLE,
        Worldcraft
    };

    struct WorldcraftPrefabSource_t;
    struct WorldcraftLibrarySource_t;

    struct PrefabEntry_t
    {
        std::string strName;
        std::string strDescription;
        MapFile_t Map;
        std::shared_ptr<const WorldcraftPrefabSource_t> pSource;
        std::optional<MapFileError_t> LoadError;
    };

    struct PrefabLibrary_t
    {
        std::vector<PrefabEntry_t> Entries;
        PrefabLibraryFormat Format{ PrefabLibraryFormat::PBLE };
        std::string strDescription;
        std::shared_ptr<const WorldcraftLibrarySource_t> pOriginalLibrary;
    };

    enum class PastePlacement
    {
        Original,
        Viewport,
        WorldOrigin,
        SelectionCenter
    };

    enum class PasteGrouping
    {
        None,
        Each,
        All
    };

    struct PasteSettings_t
    {
        int iCopies = 1;
        PastePlacement Placement = PastePlacement::Original;
        PasteGrouping Grouping = PasteGrouping::None;
        std::optional<Vec3> SelectionCenter;
        Vec3 vecOffset;
        Vec3 angRotation;
        bool bKeepInternalConnections = false;
        EntityLinkSchema fnSchema;
        ManagerKeyResolver fnManagerKey;
    };

    std::optional<Vec3> FirstPasteCenter( const Bounds_t &Bounds, const PasteSettings_t &Settings, Vec3 vecViewportCenter );

    using PrefabPointBounds = std::function<Bounds_t( const MapEntity_t & )>;

    std::variant<PrefabLibrary_t, MapFileError_t> ReadPrefabLibrary( std::string_view strBytes );
    MapWriteResult WritePrefabLibrary( const PrefabLibrary_t &Library );
    MapWriteResult WritePrefabLibrary( const PrefabLibrary_t &Library, PrefabLibraryFormat Format );
    MapFile_t CapturePrefab( const CDocument &Document, const std::set<ObjectID_t> &SelectedBrushes,
                             const std::set<EntityId> &SelectedPoints );
    std::optional<EditResult> DuplicateSelection( CDocument &Document, const std::set<ObjectID_t> &Brushes,
                                                  const std::set<EntityId> &Points, const BrushTransform_t &Transform,
                                                  bool bTextureLock, bool bKeepGroups, const EntityLinkSchema &fnSchema = {},
                                                  const ManagerKeyResolver &fnManagerKey = {} );
    std::optional<Bounds_t> PrefabBounds( const MapFile_t &Map, const PrefabPointBounds &fnPointBounds = {} );
    std::optional<MapFile_t> TransformPrefabMap( MapFile_t Prefab, const BrushTransform_t &Transform, bool bTextureLock );
    std::optional<EditResult> PastePrefabCopies( CDocument &Document, MapFile_t SourceValue, const PasteSettings_t &Settings,
                                                 Vec3 vecViewportCenter, const PrefabPointBounds &fnPointBounds = {},
                                                 bool bGeometryOnly = false );
    std::optional<EditResult> InsertPrefab( CDocument &Document, MapFile_t Prefab, const BrushTransform_t &Transform,
                                            bool bTextureLock, bool bGroupObjects = true );
}
