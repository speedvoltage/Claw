#pragma once

#include "map_file.h"

namespace pble
{
    inline constexpr std::size_t MAX_POINTFILE_BYTES = 16 * 1024 * 1024;
    inline constexpr std::size_t MAX_POINTFILE_POINTS = 262'144;

    MapResult<std::vector<Vec3>> ReadPointfile( std::string_view strBytes );
}
