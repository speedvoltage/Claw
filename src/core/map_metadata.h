#pragma once

#include "geometry.h"

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace claw
{

inline constexpr std::size_t MAX_MAP_OBJECTS = 65536;
inline constexpr std::size_t MAX_MAP_GROUP_DEPTH = 32;

// Peter: Large maps can have many small entities. Bound individual records separately.
inline constexpr std::size_t MAX_RECORD_PROPERTIES = 16'384;
inline constexpr std::size_t MAX_MAP_PROPERTIES = 131'072;

inline constexpr std::size_t MAX_ENTITY_COMMENT_BYTES = 250;

struct ObjectID_t
{
    std::uint64_t iDocumentID{};
    std::uint64_t nNumber{};

    auto operator<=>( const ObjectID_t & ) const = default;
};

struct EntityId
{
    std::uint64_t iDocumentID{};
    std::uint64_t nNumber{};

    auto operator<=>( const EntityId & ) const = default;
};

using MapProperties = std::vector<std::pair<std::string, std::string>>;
using MapColor = std::array<std::uint8_t, 3>;

struct MapObjectHeader_t
{
    std::int32_t iVISGroupID{};
    MapColor Color{ 255, 255, 255 };
    std::vector<std::int32_t> AdditionalVISGroups{};

    static MapObjectHeader_t ForNewBrush( std::uint64_t nNumber );
    static MapObjectHeader_t ForNewGroup( std::uint64_t nNumber );

    bool operator==( const MapObjectHeader_t & ) const = default;
};

struct MapFaceFields_t
{
    std::array<std::uint8_t, 4> RMFTextureFields{};
    std::array<std::uint8_t, 16> RMFSurfaceFields{};

    bool operator==( const MapFaceFields_t & ) const = default;
};

struct MapSourceFace_t
{
    std::array<Vec3, 3> Points;
    TextureProjection_t Texture;

    bool operator==( const MapSourceFace_t & ) const = default;
};

// Peter: Source samples are never CBrush geometry. Only finite, bounded
// samples are used for inspection. The immutable file owns the exact bytes.
struct MapSourceLoop_t
{
    std::vector<Vec3> Vertices;
    std::optional<Plane_t> Plane;
    std::vector<Vec3> TextureCoordinates;
    MapFaceFields_t Fields;

    bool operator==( const MapSourceLoop_t & ) const = default;
};

struct MapSource_t
{
    std::string strFormat;
    std::string strVersion;
    std::string strPath;
    std::string strBytes;
    std::string strFailure;
    std::size_t iUndecoded{};
    std::uint32_t nUncompressed{};

    bool operator==( const MapSource_t & ) const = default;
};

struct MapRetainedBrush_t
{
    std::size_t iLine{};
    std::vector<MapSourceFace_t> Faces;
    MapObjectHeader_t Header{};
    std::vector<MapSourceLoop_t> Loops{};
    std::string strProblem{};
    std::size_t iStart{};
    std::size_t iEnd{};
    std::size_t iOrder{};
    std::uint64_t nIdentity{};
    bool bOpaque{};
    bool bEdited{};

    bool operator==( const MapRetainedBrush_t & ) const = default;
};

struct TerrainGroupRange_t
{
    std::size_t nCount;
    int iCells;
    std::vector<Vec2_t> Layout{};
    std::vector<Vec3> Surface{};
    std::vector<std::vector<std::size_t>> Borders{};
    bool bEntity{};

    bool operator==( const TerrainGroupRange_t & ) const = default;
};

// Peter: Repeatedly fitting a plane to rounded vertices can move both
// sides of a seam. Keep just the original geometric samples. The writer
// checks them against the live brush before reusing them.
struct MapJMFSamples_t
{
    struct Support_t
    {
        Plane_t Plane;
        std::size_t iStart;

        bool operator==( const Support_t & ) const = default;
    };

    std::vector<Vec3> Vertices;
    std::vector<Support_t> Supports;

    bool operator==( const MapJMFSamples_t & ) const = default;
};

struct MapSolid_t
{
    std::variant<CBrush, ObjectID_t> Geometry;
    MapObjectHeader_t Header;
    std::vector<MapFaceFields_t> FaceFields;
    std::optional<ObjectID_t> SourceBrushID{};
    std::vector<MapSourceFace_t> RedundantPlanes{};
    std::vector<std::array<Vec3, 3>> SourcePlanePoints{};

    // Peter: Entity solids cannot contain groups. Their pieces share one immutable patch until the next stroke.
    std::shared_ptr<const TerrainGroupRange_t> pEntityTerrain{};
    std::shared_ptr<const MapJMFSamples_t> pJMFSamples{};
    std::uint64_t nSourceIdentity{};
    std::shared_ptr<const std::string> pJMFAdjustment{};

    bool operator==( const MapSolid_t &Other ) const
    {
        if ( pEntityTerrain != Other.pEntityTerrain && ( !pEntityTerrain || !Other.pEntityTerrain || *pEntityTerrain != *Other.pEntityTerrain ) )
            return false;

        if ( pJMFSamples != Other.pJMFSamples && ( !pJMFSamples || !Other.pJMFSamples || *pJMFSamples != *Other.pJMFSamples ) )
            return false;

        if ( pJMFAdjustment != Other.pJMFAdjustment && ( !pJMFAdjustment || !Other.pJMFAdjustment || *pJMFAdjustment != *Other.pJMFAdjustment ) )
            return false;

        return nSourceIdentity == Other.nSourceIdentity && Geometry == Other.Geometry && Header == Other.Header && FaceFields == Other.FaceFields && RedundantPlanes == Other.RedundantPlanes && SourcePlanePoints == Other.SourcePlanePoints;
    }
};

MapSolid_t RemapSolidFaces( const MapSolid_t &SourceValue, std::size_t nOldFaceCount, const CBrush &Brush,
                            std::span<const std::optional<std::size_t>> SourceFaces, ObjectID_t ID );

struct EntityTransformKeys_t
{
    std::string strOrigin = "origin";
    std::string strAngles = "angles";
    std::string strScale = "scale";

    bool operator==( const EntityTransformKeys_t & ) const = default;
};

struct MapEntity_t
{
    std::string strClassName;
    MapProperties Properties;
    std::vector<MapSolid_t> Solids;
    MapObjectHeader_t Header;
    std::optional<Vec3> RMFOrigin;
    std::optional<std::int32_t> RMFSpawnFlags;
    std::array<std::uint8_t, 4> RMFClassFields{};
    std::array<std::uint8_t, 14> RMFPointFields{};
    std::array<std::uint8_t, 4> RMFTrailingFields{};
    EntityId ID{};
    std::vector<MapRetainedBrush_t> RetainedBrushes{};
    std::string strEditorComments{};
    std::shared_ptr<const EntityTransformKeys_t> pTransformKeys{};

    const EntityTransformKeys_t &TransformKeys() const
    {
        static const EntityTransformKeys_t Standard;

        return pTransformKeys ? *pTransformKeys : Standard;
    }

    bool IsPoint() const
    {
        return Solids.empty() && RetainedBrushes.empty();
    }

    bool operator==( const MapEntity_t &Other ) const
    {
        // Peter: Game data changes how the editor interprets the same record.
        // An FGD reload must not manufacture a map edit.
        const auto fnStored = []( const MapEntity_t &Value )
        {
            return std::tie( Value.strClassName, Value.Properties, Value.Solids, Value.Header, Value.RMFOrigin,
                             Value.RMFSpawnFlags, Value.RMFClassFields, Value.RMFPointFields, Value.RMFTrailingFields,
                             Value.ID, Value.RetainedBrushes, Value.strEditorComments );
        };

        return fnStored( *this ) == fnStored( Other );
    }
};

struct MapObject_t;

struct MapGroup_t
{
    MapObjectHeader_t Header;
    std::vector<MapObject_t> Objects;
    ObjectID_t ID{};
    int iTerrainCells{};
    std::vector<Vec2_t> TerrainLayout{};
    std::vector<Vec3> TerrainSurface{};
    std::vector<std::vector<std::size_t>> TerrainBorders{};

    std::vector<MapRetainedBrush_t> RetainedBrushes{};

    bool operator==( const MapGroup_t & ) const = default;
};

struct MapObject_t
{
    std::variant<MapSolid_t, MapEntity_t, MapGroup_t> Data;

    bool operator==( const MapObject_t & ) const = default;
};

// Peter: Visit groups in file order. A failed edit stops the walk before the next entity.
template <typename Objects, typename Visitor>
bool VisitMapEntities( Objects &Members, const Visitor &fnVisit )
{
    for ( auto &Object : Members )
    {
        if ( auto pEntity = std::get_if<MapEntity_t>( &Object.Data ) )
        {
            if ( !fnVisit( *pEntity ) )
                return false;
        }
        else if ( auto pGroup = std::get_if<MapGroup_t>( &Object.Data ) )
        {
            if ( !VisitMapEntities( pGroup->Objects, fnVisit ) )
                return false;
        }
    }

    return true;
}

struct MapVISGroup_t
{
    std::string strName;
    std::array<std::uint8_t, 4> Color{};
    std::int32_t iID{};
    bool bVisible = true;
    std::array<std::uint8_t, 3> Reserved{};

    bool operator==( const MapVISGroup_t & ) const = default;
};

struct MapPathNode_t
{
    Vec3 vecPosition;
    std::int32_t iIndex{};
    std::string strNameOverride;
    MapProperties Properties;

    bool operator==( const MapPathNode_t & ) const = default;
};

struct MapPath_t
{
    std::string strName;
    std::string strClassName;
    std::int32_t iType{};
    std::vector<MapPathNode_t> Nodes;

    bool operator==( const MapPath_t & ) const = default;
};

struct MapCamera_t
{
    Vec3 vecEye;
    Vec3 vecTarget;

    bool operator==( const MapCamera_t & ) const = default;
};

struct MapCameras_t
{
    float flVersion{};
    std::int32_t iActive = -1;
    std::vector<MapCamera_t> Cameras;

    bool operator==( const MapCameras_t & ) const = default;
};

struct MapBackground_t
{
    std::string strPath;
    double dblScale{ 1 };
    std::int32_t iBrightness{ 255 };
    std::int32_t iFilter{}, iInvert{}, iX{}, iY{};

    bool operator==( const MapBackground_t & ) const = default;
};

struct MapRMFData_t
{
    std::array<std::uint8_t, 4> WorldClassFields{};
    std::int32_t iWorldSpawnFlags{};
    std::array<std::uint8_t, 12> WorldTrailingFields{};
    std::vector<MapVISGroup_t> VISGroupsValue;
    std::vector<MapPath_t> Paths;
    std::optional<MapCameras_t> Cameras;
    std::vector<MapColor> ColorPalette{};
    std::array<MapBackground_t, 3> Backgrounds{};
    std::optional<Bounds_t> Cordon{};

    bool operator==( const MapRMFData_t & ) const = default;
};

struct MapFile_t
{
    MapProperties WorldProperties;
    std::vector<MapObject_t> Objects;
    MapObjectHeader_t WorldHeader;
    std::optional<MapRMFData_t> RMF;
    std::vector<MapRetainedBrush_t> RetainedBrushes{};

    std::shared_ptr<const MapSource_t> pSource{};

    bool operator==( const MapFile_t &Other ) const
    {
        return ( pSource == Other.pSource || ( pSource && Other.pSource && *pSource == *Other.pSource ) ) &&
               WorldProperties == Other.WorldProperties && Objects == Other.Objects && WorldHeader == Other.WorldHeader &&
               RMF == Other.RMF && RetainedBrushes == Other.RetainedBrushes;
    }
};

}
