#pragma once

#include "document.h"

#include <span>

namespace claw
{
    enum class MapPathTopology : std::int32_t
    {
        OneWay = 0,
        Circular = 1,
        PingPong = 2
    };

    struct MapPathSettings_t
    {
        std::string strName;
        std::string strClassName = "path_corner";
        MapPathTopology Topology = MapPathTopology::OneWay;
    };

    struct MapPathNodeSettings_t
    {
        std::string strName;
        std::int32_t iSpeed{};
        std::int32_t iYawSpeed{};
        std::int32_t iWait{};
        bool bWaitForRetrigger{};

        bool operator==( const MapPathNodeSettings_t & ) const = default;
    };

    std::optional<EditResult> AddMapPath( CDocument &Document, MapPathSettings_t Settings, Vec3 vecStart, Vec3 vecEnd );
    std::optional<EditResult> SetMapPathSettings( CDocument &Document, std::size_t iPath, MapPathSettings_t Settings );
    std::optional<EditResult> InsertMapPathNode( CDocument &Document, std::size_t iPath, std::int32_t iAfterNode, Vec3 vecPosition );
    std::optional<EditResult> MoveMapPathNode( CDocument &Document, std::size_t iPath, std::int32_t iNode, Vec3 vecPosition );
    std::optional<EditResult> SetMapPathNodeName( CDocument &Document, std::size_t iPath, std::int32_t iNode, std::string strName );
    MapPathNodeSettings_t MapPathNodeSettings( const MapPathNode_t &Node );
    std::optional<EditResult> SetMapPathNodeSettings( CDocument &Document, std::size_t iPath, std::int32_t iNode,
                                                      MapPathNodeSettings_t Settings );
    std::optional<EditResult> RemoveMapPathNode( CDocument &Document, std::size_t iPath, std::int32_t iNode );
    std::optional<EditResult> RemoveMapPath( CDocument &Document, std::size_t iPath );

    enum class MapCameraEndpoint
    {
        Eye,
        Target
    };

    std::optional<EditResult> AddMapCamera( CDocument &Document, Vec3 vecEye, Vec3 vecTarget );
    std::optional<EditResult> MoveMapCameraEndpoint( CDocument &Document, std::size_t iCamera, MapCameraEndpoint EndpointValue,
                                                     Vec3 vecPosition );
    std::optional<EditResult> RemoveMapCamera( CDocument &Document, std::size_t iCamera );
    std::optional<EditResult> ActivateMapCamera( CDocument &Document, std::size_t iCamera );

    struct MapPathExportError_t
    {
        std::string strMessage;
    };

    using MapPathExportResult = std::variant<std::vector<MapEntity_t>, MapPathExportError_t>;
    using MapPathNamesResult = std::variant<std::vector<std::string>, MapPathExportError_t>;

    MapPathNamesResult MapPathNodeNames( std::span<const MapPath_t> Paths, std::span<const MapEntity_t *const> OrdinaryEntities,
                                         std::span<const MapProperties::value_type> WorldProperties = {} );
    MapPathExportResult ExpandMapPaths( std::span<const MapPath_t> Paths, std::span<const MapEntity_t *const> OrdinaryEntities,
                                        std::span<const MapProperties::value_type> WorldProperties = {} );
}
