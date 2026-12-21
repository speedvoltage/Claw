#pragma once

#include "map_file.h"

namespace claw
{
    MapWriteResult WriteRecoveryPayload( const MapFile_t &Snapshot );
    MapReadResult ReadRecoveryPayload( std::string_view strBytes );
}
