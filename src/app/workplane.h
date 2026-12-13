#pragma once

#include "view_state.h"

namespace pble
{
    struct SurfaceWorkplane_t
    {
        FaceID_t Face;
        BrushTransform_t Basis;
        Vec3 vecCenter;

        static std::optional<SurfaceWorkplane_t> FromFace( const CDocument &Document, FaceHit HitValue );
    };
}
