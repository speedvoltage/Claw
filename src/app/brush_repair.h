#pragma once

#include "io/map_document.h"

class QWidget;

namespace claw
{

struct GeometryOverlay_t;

std::optional<Bounds_t> DrawRetainedBrush( const MapRetainedBrush_t &Record, bool bSelected, GeometryOverlay_t *pGraph );
void ShowOriginalRecord( QWidget &Parent, const MapSource_t &Source, const MapRetainedBrush_t *pRecord );
std::optional<EditResult> ShowBrushRepair( QWidget &Parent, CDocument &Document, const RetainedView_t &Item );

}
