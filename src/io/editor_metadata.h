#pragma once

#include "core/map_metadata.h"
#include <string_view>

namespace claw
{
    MapProperties PropertiesWithComments( const MapEntity_t &Entity );
    void ReadEntityComments( MapEntity_t &Entity );
    std::string EncodePalette( const std::vector<MapColor> &Colors );
    std::optional<std::vector<MapColor>> DecodePalette( std::string_view strValue );
    std::optional<MapFile_t> EncodeEditorMetadata( const MapFile_t &SourceValue );
    void DecodeEditorMetadata( MapFile_t &Map );
}
