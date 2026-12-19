#pragma once

#include "terrain_edit.h"
#include "terrain_sewing.h"

#include <memory>

namespace pble
{
    struct TerrainBrushSettings_t;

    struct TerrainBrushLayer_t
    {
        explicit TerrainBrushLayer_t( TerrainTarget_t Initial )
            : Target( std::move( Initial ) ), Draft( Target.Patch ),
              Vertices( TerrainSurfaceVertices( Draft ) )
        {
        }

        TerrainTarget_t Target;
        TerrainPatch_t Draft;
        std::vector<Vec3> Vertices;
        std::shared_ptr<const std::vector<CBrush>> pGenerated;
    };

    struct TerrainInteraction_t
    {
        std::vector<TerrainBrushLayer_t> Layers;
        std::set<ObjectID_t> SelectionValue;
        TerrainBrushDomain_t Domain;
        std::vector<std::pair<std::size_t, double>> Footprint;
        TerrainFace Face = TerrainFace::Top;
        Vec3 vecNormal{ 0, 0, 1 };
        Vec3 vecHit;
        std::size_t iVertex{};
        QPointF Press;
        QPointF GripPixel;
        std::optional<Plane_t> AxisPlane;
        double dblUnitsPerPixel{};
        QString strIssue;
        bool bShiftFlatten{};
        bool bEnrollOnClick{};

        bool Preview( const TerrainBrushSettings_t &Brush, Vec3 vecAxis, double dblDelta, double dblStep, bool &bRefresh );
    };
}
