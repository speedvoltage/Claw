#pragma once

#include "brush_cuts.h"

namespace claw::partition
{

bool Separated( const CBrush &First, const CBrush &Second );
std::optional<BrushFragment_t> JoinFragments( const BrushFragment_t &First, const BrushFragment_t &Second );
std::optional<BrushSplit_t> SplitFragment( const BrushFragment_t &SourceValue, Plane_t Plane, std::string_view strMaterial );
std::optional<std::vector<BrushFragment_t>> SubtractConvex( const BrushFragment_t &SourceValue, const CBrush &Cutter,
                                                            std::vector<Plane_t> Planes, std::string_view strMaterial );

}
