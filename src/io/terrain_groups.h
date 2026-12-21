#pragma once

#include "core/map_metadata.h"
#include <map>
#include <string_view>

namespace claw
{
    using TerrainGroupRanges = std::map<std::size_t, TerrainGroupRange_t>;
    TerrainGroupRanges GetTerrainGroupRanges( const MapFile_t &Map );
    std::string TerrainRangeText( std::size_t iFirst, const TerrainGroupRange_t &Range );
    bool ReadTerrainRange( TerrainGroupRanges &Ranges, std::string_view strText, bool bShell = false );
    void GroupTerrainMapSolids( MapFile_t &Map, const TerrainGroupRanges &Ranges );
    MapProperties TerrainWorldProperties( const MapFile_t &Map );
    void ReadTerrainWorldProperties( MapFile_t &Map );
}
