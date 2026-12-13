#pragma once

#include "map_file.h"

namespace pble
{
    MapWriteResult WriteRecoveryPayload( const MapFile_t &Snapshot );
    MapReadResult ReadRecoveryPayload( std::string_view strBytes );
}
