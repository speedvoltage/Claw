#pragma once

#include "view_state.h"

namespace pble
{
    enum class PlanePick
    {
        Face,
        Edge,
        Vertex,
        Origin
    };

    enum class SnapSpace
    {
        InPlane,
        Projected,
        Spatial
    };

    struct ConstructionSettings_t
    {
        bool bAutoGrid = true;
        bool bLocked{};
        bool bSurfaceGrid{};
        bool bLimitFace{};
        bool bUseIn2D = true;
        double dblSurfaceStep = 16;
        bool bMidpoints{};
        bool bFaces{};
        SnapSpace Space = SnapSpace::InPlane;
    };

    bool ConstructionPointValid( Vec3 vecPoint, double dblLimit = 32768 );

    struct SurfaceWorkplane_t
    {
        FaceID_t Face;
        BrushTransform_t Basis;
        Vec3 vecCenter;

        Vec3 Local( Vec3 vecPoint ) const;
        Plane_t Plane() const;
        static std::optional<SurfaceWorkplane_t> Define( Vec3 vecOrigin, Vec3 vecNormal, Vec3 vecHeading );
        static std::optional<SurfaceWorkplane_t> FromFace( const CDocument &Document, FaceHit HitValue );
    };
}
