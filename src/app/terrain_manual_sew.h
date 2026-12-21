#pragma once

#include "terrain_edit.h"

namespace claw
{
    struct TerrainManualSewResult_t
    {
        std::optional<EditResult> Edit;
        QString strMessage;
    };

    TerrainManualSewResult_t SewSelectedTerrain( CDocument &Document, const std::vector<TerrainTarget_t> &Targets );
}
