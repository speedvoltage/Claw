#pragma once

#include "map_file.h"

namespace pble
{
    MapWriteResult WriteDxf( const MapFile_t &Snapshot, Bounds_t DrawingBounds );
}
