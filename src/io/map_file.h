#pragma once

#include "core/document.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <atomic>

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
inline constexpr std::size_t MAX_RECOVERY_BYTES = MAX_SMF_FILE_BYTES + MAX_MAP_FILE_BYTES;

bool HasRetainedGeometry( const MapFile_t &Map );
bool NeedsRecoveryCopy( const MapFile_t &Map );
MapFile_t OpenMapSource( std::string_view strFormat, std::string_view strBytes, std::string strPath, std::vector<std::string> &Warnings, const std::atomic_bool *pCancel = nullptr );
void CheckImportCancellation();

struct MapRecovery_t
{
    std::vector<std::string> Details;
    std::size_t nRetained{};
    std::string strFailure;
    std::size_t iUndecoded{};

    void Retain( MapRetainedBrush_t &Record, std::string strReason, std::size_t iStart, std::size_t iEnd, std::size_t iOrder );
    void Incomplete( std::string strReason, std::size_t iOffset );
};

MapReadResult ReadJMF( std::string_view strBytes, std::vector<std::string> *pWarnings = nullptr, MapRecovery_t *pRecovery = nullptr );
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
struct JMFEntityKeys_t
{
    std::array<std::string_view, 13> Names{ "spawnflags", "origin", "angles", "scale", "targetname", "target", "skyname", "model", "model", "texture", "model", "model", "script" };
    bool bAlpha{};
};

using JMFClassKeys = std::function<JMFEntityKeys_t( std::string_view )>;
MapWriteResult WriteJMF( const MapFile_t &Map, std::vector<std::string> &Warnings, const JMFClassKeys &fnKeys = {} );
MapWriteResult WriteRMF( const MapFile_t &Map );
MapWriteResult WriteRMF( const MapFile_t &Map, std::string &strNotice );

}
