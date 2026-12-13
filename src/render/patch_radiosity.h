#pragma once

#include "geometry.h"

#include <atomic>
#include <functional>

namespace pble
{
    struct RadiatingPolygon_t
    {
        std::vector<Vec3> Vertices;
        Vec3 vecCenter;
        Vec3 vecNormal;
        double dblArea{};
        double dblRange{};
        RadiatingPolygon_t( const std::vector<Vec3> &PolygonValue, Vec3 vecCentroid, Vec3 vecFaceNormal, double dblPatchArea, bool bNearField );
        double ProjectedArea( Vec3 vecReceiver, Vec3 vecReceiverNormal, double dblRangeScale = 1 ) const;

        bool operator==( const RadiatingPolygon_t & ) const = default;
    };

    struct LightPatch_t
    {
        Vec3 vecCenter;
        Vec3 vecNormal;
        Vec3 vecDirect;
        Vec3 vecReflectance;
        Vec3 vecIndirect;
        double dblArea{};
        std::optional<RadiatingPolygon_t> Emitter;
    };

    struct LightPatchGrid_t
    {
        Vec3 vecU;
        Vec3 vecV;
        Vec2_t vecMins;
        Vec2_t vecCell;
        int nWidth{};
        int nHeight{};
        std::vector<int> Patches;
        std::vector<Vec3> Boundary;
        Vec3 Indirect( Vec3 vecPoint, const std::vector<LightPatch_t> &Mesh ) const;
        double DistanceSquared( Vec3 vecPoint ) const;
    };

    struct PatchFace_t
    {
        std::vector<LightPatchGrid_t> Regions;

        struct Column_t
        {
            double dblU;
            std::vector<std::pair<double, int>> Rows;
        };

        std::vector<Column_t> Columns;
        void ConnectPatches( std::span<const LightPatch_t> Mesh );
        Vec3 Indirect( Vec3 vecPoint, const std::vector<LightPatch_t> &Mesh ) const;
    };

    struct LuxelBounds_t
    {
        Vec2_t vecMins;
        Vec2_t vecMaxs;
    };

    using AddLightPatch = std::function<int( Vec3, double, const std::vector<Vec3> &, const LuxelBounds_t & )>;
    PatchFace_t SplitLightFace( const CBrush &Brush, const BrushFace_t &Face, double dblSpacing, const AddLightPatch &fnAddPatch,
                                const std::atomic_bool &Canceled, bool bStock = false, std::span<const CBrush *const> Neighbors = {},
                                bool bModern = false );
    void BounceLight( std::vector<LightPatch_t> &Patches, int iBounces, const std::function<bool( Vec3, Vec3 )> &fnVisible,
                      const std::atomic_bool &Canceled, bool bStockTransfers = false );
}
