#pragma once

#include "geometry.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace claw
{
    enum class PrimitiveKind
    {
        Block,
        Wedge,
        Cylinder,
        Spike,
        Sphere
    };
    enum class PolygonFit
    {
        Outline,
        ConvexHull,
        Box
    };

    enum class BuildAxis
    {
        X,
        Y,
        Z
    };

    struct ArchParameters_t
    {
        std::size_t nSegments = 8;
        double dblWallThickness = 16;
        double dblStartDegrees{};
        double dblSweepDegrees = 180;
        double dblRisePerSegment{};
        bool bStretchToBounds{};

        bool operator==( const ArchParameters_t & ) const = default;
    };

    struct TorusParameters_t
    {
        std::size_t nSegments = 12;
        std::size_t nSides = 8;
        double dblTubePercent = 50;
        bool bHollow{};
        double dblWallThickness = 4;
        double dblSweepDegrees = 360;
        bool bTriangulate{};

        bool operator==( const TorusParameters_t & ) const = default;
    };

    struct StairParameters_t
    {
        int nSteps = 16;
        double dblWidth = 32;
        double dblStart{};
        double dblTurn = 180;
        double dblThickness = 4;
        bool bOpen{};
        bool bReverse{};
    };

    std::optional<std::vector<CBrush>> MakeStairs( Bounds_t Bounds, BuildAxis Axis, const StairParameters_t &Settings, bool bCurved,
                                                   bool bRamp, std::string_view strMaterial );

    using PrimitiveEdges = std::vector<std::array<Vec3, 2>>;

    inline constexpr std::size_t MAX_EXACT_SPHERE_FACES = 128;
    std::optional<CBrush> MakeSphereWithSides( Bounds_t Bounds, std::size_t nSides, std::string_view strMaterial = {} );

    std::optional<CBrush> MakePrimitive( Bounds_t Bounds, PrimitiveKind KindValue, std::size_t nSides, BuildAxis AxisValue,
                                         std::string_view strMaterial = {} );
    std::optional<CBrush> MakeRock( Bounds_t Bounds, std::size_t nFaces, std::uint32_t nSeed, std::string_view strMaterial = {} );
    std::optional<std::vector<CBrush>> MakePolygon( Bounds_t Bounds, BuildAxis AxisValue, std::span<const Vec3> Nodes, std::string_view strMaterial = {}, PolygonFit *pFit = nullptr );
    std::optional<CBrush> MakeSphereWithFaceCount( Bounds_t Bounds, std::size_t nFaceCount, std::string_view strMaterial = {} );
    std::optional<std::vector<CBrush>> MakeArch( Bounds_t Bounds, BuildAxis AxisValue, const ArchParameters_t &Parameters,
                                                 std::string_view strMaterial = {} );
    std::optional<std::vector<CBrush>> MakeTorus( Bounds_t Bounds, BuildAxis AxisValue, const TorusParameters_t &Parameters,
                                                  std::string_view strMaterial = {}, PrimitiveEdges *pEdges = nullptr );
    PrimitiveEdges TorusWireframe( Bounds_t Bounds, BuildAxis AxisValue, const TorusParameters_t &Parameters );
}
