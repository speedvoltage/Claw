#pragma once

#include "map_file.h"

namespace pble
{
    bool TouchesCordon( Bounds_t Bounds, Bounds_t Region );
    bool TouchesCordon( const CBrush &Brush, Bounds_t Region );
    bool TouchesCordon( Vec3 vecFrom, Vec3 vecTo, Bounds_t Region );
    MapResult<MapFile_t> CordonMap( MapFile_t Detached, Bounds_t Interior, double dblWallThickness, std::string_view strWallMaterial );
}
