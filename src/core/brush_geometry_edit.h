#pragma once

#include "brush_cuts.h"
#include "document.h"

namespace pble
{
    struct BrushGeometryReplacement_t
    {
        ObjectID_t SourceValue;
        std::vector<BrushFragment_t> Parts;
    };

    struct GeometryEditBaseline_t
    {
        struct Source_t
        {
            CBrush Brush;
            std::vector<std::optional<std::size_t>> CurrentFaceSources;
            std::optional<MapSolid_t> OriginalRecord{};
        };

        MapFile_t Metadata;
        std::map<ObjectID_t, Source_t> Sources;
        DocumentVersion_t Version;
        bool bStarted{};
    };

    std::optional<EditResult> ReplaceBrushGeometry( CDocument &Document, std::vector<BrushGeometryReplacement_t> Replacements,
                                                    GeometryEditBaseline_t *pBaseline = nullptr );
}
