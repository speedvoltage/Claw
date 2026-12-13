#pragma once

#include "core/map_metadata.h"
#include <string_view>

namespace pble
{
    std::string EncodePalette( const std::vector<MapColor> &Colors );
    std::optional<std::vector<MapColor>> DecodePalette( std::string_view strValue );
    std::optional<MapFile_t> EncodeEditorMetadata( const MapFile_t &SourceValue );
    void DecodeEditorMetadata( MapFile_t &Map );
}
