#pragma once

#include "map_file.h"

namespace claw
{
    MapWriteResult WriteDxf( const MapFile_t &Snapshot, Bounds_t DrawingBounds );
}
