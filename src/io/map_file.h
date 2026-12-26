#pragma once

#include "core/document.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace claw
{

inline constexpr std::size_t MAX_MAP_FILE_BYTES = 64 * 1024 * 1024;
inline constexpr std::size_t MAX_MAP_PLANE_WORK = 250'000'000;

struct MapFileError_t
{
    std::string strMessage;
};

template <typename Value>
using MapResult = std::variant<Value, MapFileError_t>;

using MapReadResult = MapResult<MapFile_t>;
using MapWriteResult = MapResult<std::string>;

inline constexpr std::size_t MAX_SMF_FILE_BYTES = 256 * 1024 * 1024;

struct MapRecovery_t
{
    std::vector<std::string> Details;
    std::size_t nOmittedSolids{};
    std::size_t nOmittedEntities{};

    void OmitSolid( const std::string &strWhere, const std::string &strReason );
    void OmitEntity( const std::string &strWhere, const std::string &strClass );
};

MapReadResult ReadJMF( std::string_view strBytes, std::vector<std::string> *pWarnings = nullptr );
MapReadResult ReadVMF( std::string_view strBytes, std::vector<std::string> *pWarnings = nullptr );
MapReadResult ReadSMF( std::string_view strBytes, std::vector<std::string> *pWarnings = nullptr, MapRecovery_t *pRecovery = nullptr );
MapReadResult ReadMap( std::string_view strBytes );
MapReadResult ReadDecompiledMap( std::string_view strBytes, MapRecovery_t &Recovery );

enum class MapTextPurpose
{
    GameExport,
    Editable,
    ValveCSG,
    Compiler
};
MapWriteResult WriteMap( const MapFile_t &Map, MapTextPurpose Purpose = MapTextPurpose::GameExport );
MapResult<std::optional<ObjectID_t>> MapBrushSourceAt( const MapFile_t &Map, std::size_t nEntityNumber,
                                                       std::size_t nBrushNumber );
MapReadResult ReadRMF( std::string_view strBytes );
MapReadResult ReadRecoveredRMF( std::string_view strBytes, MapRecovery_t &Recovery );
MapWriteResult WriteJMF( const MapFile_t &Map, std::vector<std::string> &Warnings );
MapWriteResult WriteRMF( const MapFile_t &Map );
MapWriteResult WriteRMF( const MapFile_t &Map, std::string &strNotice );

}
