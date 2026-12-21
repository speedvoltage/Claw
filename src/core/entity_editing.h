#pragma once

#include "map_organization.h"

#include <string_view>

namespace claw
{
    std::optional<Vec3> EntityOrigin( const MapEntity_t &Entity );
    std::string_view MissingLightBrightness( const MapEntity_t &Entity );
    bool SetEntityOrigin( MapEntity_t &Entity, Vec3 vecOrigin );
    BrushTransform_t EntityBasis( const MapEntity_t &Entity );
    std::string AnglesFor( const BrushTransform_t &Basis );
    void RotatePointHandle( MapEntity_t &Entity, const BrushTransform_t &Transform );

    enum class BrushOriginSource
    {
        Center,
        Property,
        Brush
    };

    struct BrushEntityFrame_t
    {
        Bounds_t Bounds;
        Vec3 vecOrigin;
        BrushOriginSource OriginSource{};
    };

    std::optional<BrushEntityFrame_t> BrushEntityFrame( const MapEntity_t &Entity, const CDocument *pDocument = nullptr );

    inline std::optional<BrushEntityFrame_t> BrushEntityFrame( const CDocument &Document, const MapEntity_t &Entity )
    {
        return BrushEntityFrame( Entity, &Document );
    }

    bool SetBrushEntityOrigin( MapEntity_t &Entity, Vec3 vecOrigin );
    bool StageEntityTransforms( const CDocument &Document, CBrushEdit &Edit,
                                const std::map<ObjectID_t, BrushTransform_t> &BrushTransforms,
                                std::map<EntityId, MapEntity_t> ChangedEntities = {} );
    std::optional<EditResult> MoveBrushEntityOrigin( CDocument &Document, EntityId ID, Vec3 vecOrigin );
    bool MatchesRMFOrigin( std::string_view strValue, Vec3 vecStored );

    struct PointOriginProblem_t
    {
        std::optional<std::size_t> Property;
        std::optional<std::string> RepairValue;
    };

    std::optional<PointOriginProblem_t> PointOriginProblem( const MapEntity_t &Entity );
    std::optional<EditResult> RepairPointOrigins( CDocument &Document, EntityId Selected, bool bAll );
    std::optional<std::uint32_t> EntitySpawnFlags( const MapEntity_t &Entity );
    void SetEntitySpawnFlags( MapEntity_t &Entity, std::uint32_t iFlags );
    std::optional<EditResult> CreatePointEntity( CDocument &Document, MapEntity_t Entity, Vec3 vecPosition );
    std::optional<EditResult> MovePointEntity( CDocument &Document, EntityId ID, Vec3 vecPosition );
    std::optional<EditResult> ReplaceEntity( CDocument &Document, EntityId ID, MapEntity_t Replacement,
                                             const VISGroupChoice_t &Group = {},
                                             const std::map<EntityId, std::string> &NameTargets = {}, bool bOriginHelper = false );
    bool SharedEntityKeyEditable( std::string_view strKey );
    std::optional<EditResult> ApplySharedEntityProperties( CDocument &Document, const std::set<EntityId> &Entities,
                                                           const MapProperties &Changes, const VISGroupChoice_t &Group = {},
                                                           const std::map<EntityId, std::string> &NameTargets = {},
                                                           std::uint32_t iClearFlags = 0,
                                                           const std::map<EntityId, std::pair<std::string, std::string>> &Angles = {} );
    std::optional<EditResult> RemovePointEntity( CDocument &Document, EntityId ID );
    std::optional<EditResult> RemoveMapObjects( CDocument &Document, std::span<const ObjectID_t> Brushes,
                                                std::span<const EntityId> Entities );
    std::optional<EditResult> TieBrushes( CDocument &Document, std::span<const ObjectID_t> Brushes, MapEntity_t Entity,
                                          const VISGroupChoice_t &VISGroup = {}, bool bOriginHelper = false );
    std::optional<EditResult> TieBrushes( CDocument &Document, std::span<const ObjectID_t> Brushes, EntityId Entity );
    std::optional<EditResult> ReturnBrushesToWorld( CDocument &Document, std::span<const ObjectID_t> Brushes );
}
