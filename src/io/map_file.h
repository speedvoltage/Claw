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

MapReadResult ReadJMF( std::string_view strBytes, std::vector<std::string> *pWarnings = nullptr );
MapReadResult ReadSMF( std::string_view strBytes, std::vector<std::string> *pWarnings = nullptr );
MapReadResult ReadMap( std::string_view strBytes );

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
MapWriteResult WriteRMF( const MapFile_t &Map );

}
