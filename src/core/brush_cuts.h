#pragma once

#include "geometry.h"

#include <optional>
#include <string_view>
#include <vector>

namespace pble
{
    struct BrushFragment_t
    {
        CBrush Brush;
        std::vector<std::optional<std::size_t>> SourceFaces;
    };

    enum class PlaneContact
    {
        Separate,
        Touching,
        CoincidentFace,
        Crossing
    };

    struct BrushSplit_t
    {
        std::optional<BrushFragment_t> Behind;
        std::optional<BrushFragment_t> Beyond;
        PlaneContact Contact;
    };

    std::optional<BrushFragment_t> MergeExtrusion( const CBrush &Source, std::size_t iFace, const CBrush &Prism );
    std::optional<BrushSplit_t> SplitBrush( const CBrush &Brush, Plane_t Plane, std::string_view strCutMaterial = {} );
    std::optional<BrushSplit_t> ClipBrush( const CBrush &Brush, Plane_t Plane );
    std::optional<std::vector<BrushFragment_t>> SubtractBrush( const CBrush &Brush, const CBrush &Cutter,
                                                               std::string_view strCutMaterial = {} );
    std::optional<std::vector<BrushFragment_t>> CarveBrush( const CBrush &SourceValue, std::span<const CBrush *const> CuttersValue,
                                                            std::string_view strMaterial, std::size_t nFragmentLimit );
    std::optional<std::vector<BrushFragment_t>> HollowBrush( const CBrush &Brush, double dblSignedThickness,
                                                             std::string_view strCutMaterial = {} );
}
