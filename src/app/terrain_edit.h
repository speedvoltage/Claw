#pragma once

#include "core/terrain.h"
#include "view_state.h"

namespace pble
{
    struct TerrainTarget_t
    {
        DocumentVersion_t Version;
        TerrainPatch_t Patch;
        CBrush SourceValue;
        std::vector<ObjectID_t> Members;
        std::optional<ObjectID_t> Group;
        std::vector<MapFaceFields_t> SourceFields;
        bool bEntityPatch{};

        bool Enrolled() const
        {
            return Group.has_value() || bEntityPatch;
        }
    };

    bool IsTerrainBrush( const CDocument &Document, ObjectID_t ID );
    std::optional<TerrainTarget_t> TerrainTarget( const CDocument &Document, FaceID_t HitValue );
    std::vector<TerrainTarget_t> TerrainSelectedTargets( const CDocument &Document, const std::set<ObjectID_t> &SelectionValue );
    std::vector<TerrainTarget_t> TerrainGridTargets( const CDocument &Document, const std::set<ObjectID_t> &SelectedBoxes );
    std::set<ObjectID_t> PartialTerrainGroups( const CDocument &Document, const std::set<ObjectID_t> &SelectionValue );
    std::set<ObjectID_t> TerrainSelectionAfterEdit( const CDocument &Document, const EditResult &Edit,
                                                    std::set<ObjectID_t> SelectionValue, const std::set<ObjectID_t> &Partial );
    std::optional<EditResult> CreateTerrainPatch( CDocument &Document, const TerrainTarget_t &Target );

    struct TerrainStrokePart_t
    {
        const TerrainTarget_t &Target;
        const TerrainPatch_t &Patch;
        const std::vector<CBrush> &Generated;
    };

    std::optional<EditResult> ApplyTerrainStrokes( CDocument &Document, std::span<const TerrainStrokePart_t> Parts );
}
