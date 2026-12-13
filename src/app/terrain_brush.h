#pragma once

namespace pble
{
    enum class TerrainBrushMode
    {
        Sculpt,
        Smooth,
        Flatten
    };

    struct TerrainBrushSettings_t
    {
        TerrainBrushMode Mode = TerrainBrushMode::Sculpt;
        int iRadius = 0;
        int iStrength = 100;
        bool bSnap = true;
        bool bSew = true;
        bool bAlwaysGrid = true;

        bool operator==( const TerrainBrushSettings_t & ) const = default;
    };
}
