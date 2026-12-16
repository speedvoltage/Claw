#include "primitives.h"
#include "brush_vertices.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <numeric>
#include <random>
#include <tuple>
#include <utility>

namespace pble
{
    namespace
    {
        using Component = double Vec3::*;

        struct AxisFrame_t
        {
            Component pU;
            Component pV;
            Component pDepth;

            Vec3 Local( Vec3 vecWorld ) const
            {
                return { vecWorld.*pU, vecWorld.*pV, vecWorld.*pDepth };
            }

            Vec3 World( Vec3 vecLocal ) const
            {
                Vec3 vecPoint;
                vecPoint.*pU = vecLocal.dblX;
                vecPoint.*pV = vecLocal.dblY;
                vecPoint.*pDepth = vecLocal.dblZ;

                return vecPoint;
            }

            Plane_t Through( Vec3 vecDirection, Vec3 vecPoint ) const
            {
                const auto vecNormal = World( vecDirection );

                return { vecNormal, Dot( vecNormal, World( vecPoint ) ) };
            }
        };

        std::optional<AxisFrame_t> CreationFrame( BuildAxis AxisValue )
        {
            switch ( AxisValue )
            {
            case BuildAxis::X:
                return AxisFrame_t{ &Vec3::dblY, &Vec3::dblZ, &Vec3::dblX };
            case BuildAxis::Y:
                return AxisFrame_t{ &Vec3::dblX, &Vec3::dblZ, &Vec3::dblY };
            case BuildAxis::Z:
                return AxisFrame_t{ &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ };
            }

            return {};
        }

        bool ValidBounds( Bounds_t Bounds )
        {
            const auto vecSize = Bounds.vecMaxs - Bounds.vecMins;

            return IsFinite( Bounds.vecMins ) && IsFinite( Bounds.vecMaxs ) && IsFinite( vecSize ) && vecSize.dblX > 0 && vecSize.dblY > 0 && vecSize.dblZ > 0;
        }

        struct Rectangle_t
        {
            Vec2_t vecMins;
            Vec2_t vecMaxs;

            void Include( Vec2_t vecPoint )
            {
                vecMins = { std::min( vecMins.dblX, vecPoint.dblX ), std::min( vecMins.dblY, vecPoint.dblY ) };
                vecMaxs = { std::max( vecMaxs.dblX, vecPoint.dblX ), std::max( vecMaxs.dblY, vecPoint.dblY ) };
            }
        };

        Rectangle_t Footprint( Bounds_t Local )
        {
            return { { Local.vecMins.dblX, Local.vecMins.dblY }, { Local.vecMaxs.dblX, Local.vecMaxs.dblY } };
        }

        Rectangle_t EnclosedRectangle( std::span<const Vec2_t> Points )
        {
            Rectangle_t Rectangle{ Points.front(), Points.front() };

            for ( const auto vecPoint : Points )
                Rectangle.Include( vecPoint );

            return Rectangle;
        }

        Vec2_t Fit( Vec2_t vecPoint, Rectangle_t SourceValue, Rectangle_t Target )
        {
            return { std::lerp( Target.vecMins.dblX, Target.vecMaxs.dblX, ( vecPoint.dblX - SourceValue.vecMins.dblX ) / ( SourceValue.vecMaxs.dblX - SourceValue.vecMins.dblX ) ),
                     std::lerp( Target.vecMins.dblY, Target.vecMaxs.dblY, ( vecPoint.dblY - SourceValue.vecMins.dblY ) / ( SourceValue.vecMaxs.dblY - SourceValue.vecMins.dblY ) ) };
        }

        Vec2_t Direction( double dblDegrees )
        {
            const double dblAngle = std::remainder( dblDegrees, 360.0 );

            if ( dblAngle == 0 )
                return { 1, 0 };

            if ( std::abs( dblAngle ) == 90 )
                return { 0, std::copysign( 1.0, dblAngle ) };

            if ( std::abs( dblAngle ) == 180 )
                return { -1, 0 };

            const double dblRadians = dblAngle * ( std::numbers::pi / 180 );

            return { std::cos( dblRadians ), std::sin( dblRadians ) };
        }

        Vec3 ScaledDirection( Vec3 vecDirection )
        {
            const double dblFactor = std::max( { std::abs( vecDirection.dblX ), std::abs( vecDirection.dblY ), std::abs( vecDirection.dblZ ) } );

            if ( !( dblFactor > 0 ) || !std::isfinite( dblFactor ) )
                return {};

            return { vecDirection.dblX / dblFactor, vecDirection.dblY / dblFactor, vecDirection.dblZ / dblFactor };
        }

        std::optional<CBrush> Build( std::span<const Plane_t> Planes, std::string_view strMaterial )
        {
            if ( strMaterial.empty() )
                return CBrush::FromPlanes( Planes );

            std::vector<FacePlane_t> Faces;
            Faces.reserve( Planes.size() );

            for ( const auto &Plane : Planes )
            {
                auto Texture = TextureProjection_t::ForNormal( Plane.vecNormal );
                Texture.strName = strMaterial;
                Faces.push_back( { Plane, std::move( Texture ) } );
            }

            return CBrush::FromPlanes( Faces );
        }

        std::optional<CBrush> Wedge( const AxisFrame_t &Frame, Bounds_t Local, std::string_view strMaterial )
        {
            const auto vecSize = Local.vecMaxs - Local.vecMins;
            const Vec3 vecSlope = ScaledDirection( { -vecSize.dblZ, 0, vecSize.dblX } );
            const std::array<Plane_t, 5> Planes{ { { Frame.World( { 0, 0, -1 } ), -Local.vecMins.dblZ }, { Frame.World( { 1, 0, 0 } ), Local.vecMaxs.dblX }, { Frame.World( { 0, -1, 0 } ), -Local.vecMins.dblY }, { Frame.World( { 0, 1, 0 } ), Local.vecMaxs.dblY }, Frame.Through( vecSlope, Local.vecMins ) } };

            return Build( Planes, strMaterial );
        }

        std::optional<CBrush> Prism( const AxisFrame_t &Frame, std::span<const Vec2_t> Points, double dblLower, double dblUpper,
                                     std::string_view strMaterial )
        {
            if ( !std::isfinite( dblLower ) || !std::isfinite( dblUpper ) || !( dblUpper > dblLower ) )
                return {};

            std::vector<Plane_t> Planes;
            Planes.reserve( Points.size() + 2 );
            Planes.push_back( { Frame.World( { 0, 0, -1 } ), -dblLower } );
            Planes.push_back( { Frame.World( { 0, 0, 1 } ), dblUpper } );

            for ( std::size_t iLoopIndex = 0; iLoopIndex < Points.size(); ++iLoopIndex )
            {
                const auto vecA = Points[iLoopIndex];
                const auto vecB = Points[( iLoopIndex + 1 ) % Points.size()];
                const auto vecNormal = ScaledDirection( { vecB.dblY - vecA.dblY, vecA.dblX - vecB.dblX, 0 } );
                const auto vecAnchor = std::tie( vecA.dblX, vecA.dblY ) < std::tie( vecB.dblX, vecB.dblY ) ? vecA : vecB;
                Planes.push_back( Frame.Through( vecNormal, { vecAnchor.dblX, vecAnchor.dblY, 0 } ) );
            }

            return Build( Planes, strMaterial );
        }

        std::optional<CBrush> Spike( const AxisFrame_t &Frame, std::span<const Vec2_t> Points, Bounds_t Local,
                                     std::string_view strMaterial )
        {
            const Vec3 vecApex{ std::midpoint( Local.vecMins.dblX, Local.vecMaxs.dblX ), std::midpoint( Local.vecMins.dblY, Local.vecMaxs.dblY ), Local.vecMaxs.dblZ };
            std::vector<Plane_t> Planes;
            Planes.reserve( Points.size() + 1 );
            Planes.push_back( { Frame.World( { 0, 0, -1 } ), -Local.vecMins.dblZ } );

            for ( std::size_t iLoopIndex = 0; iLoopIndex < Points.size(); ++iLoopIndex )
            {
                const auto vecA = Points[iLoopIndex];
                const auto vecB = Points[( iLoopIndex + 1 ) % Points.size()];
                const auto vecAlongEdge = ScaledDirection( { vecB.dblX - vecA.dblX, vecB.dblY - vecA.dblY, 0 } );
                const auto vecTowardApex = ScaledDirection( vecApex - Vec3{ vecA.dblX, vecA.dblY, Local.vecMins.dblZ } );
                Planes.push_back( Frame.Through( Cross( vecAlongEdge, vecTowardApex ), vecApex ) );
            }

            return Build( Planes, strMaterial );
        }

        std::optional<CBrush> Sphere( Bounds_t Bounds, std::size_t nSubdivisions, std::string_view strMaterial )
        {
            if ( nSubdivisions < 1 || nSubdivisions > 4 )
                return {};

            const int nSteps = static_cast<int>( nSubdivisions );
            const auto vecRadius = ( Bounds.vecMaxs - Bounds.vecMins ) * 0.5;
            const auto vecCenter = Bounds.vecMins + vecRadius;
            std::vector<Vec3> Points;

            for ( int iX = -nSteps; iX <= nSteps; ++iX )
            {
                const int iRemaining = nSteps - std::abs( iX );

                for ( int iY = -iRemaining; iY <= iRemaining; ++iY )
                {
                    const int iZ = iRemaining - std::abs( iY );
                    const double dblLength = std::sqrt( double( iX * iX + iY * iY + iZ * iZ ) );
                    const auto fnCorner = [&]( int nHeight )
                    {
                        return SnapPrimitivePoint( vecCenter + Vec3{ vecRadius.dblX * iX / dblLength, vecRadius.dblY * iY / dblLength, vecRadius.dblZ * nHeight / dblLength } );
                    };

                    Points.push_back( fnCorner( iZ ) );

                    if ( iZ )
                        Points.push_back( fnCorner( -iZ ) );
                }
            }

            return ConvexBrushFromPoints( Points, strMaterial );
        }

        std::vector<Vec2_t> FittedCircle( std::size_t nCount, double dblStart = 0 )
        {
            std::vector<Vec2_t> Points;

            for ( std::size_t iLoopIndex = 0; iLoopIndex < nCount; ++iLoopIndex )
                Points.push_back( Direction( dblStart + 360.0 * iLoopIndex / nCount ) );

            const auto SourceValue = EnclosedRectangle( Points );

            for ( auto &vecPoint : Points )
                vecPoint = Fit( vecPoint, SourceValue, { { -1, -1 }, { 1, 1 } } );

            return Points;
        }
    }

    std::optional<CBrush> MakePrimitive( Bounds_t Bounds, PrimitiveKind KindValue, std::size_t nSides, BuildAxis AxisValue,
                                         std::string_view strMaterial )
    {
        const auto Frame = CreationFrame( AxisValue );

        if ( !Frame || !ValidBounds( Bounds ) )
            return {};

        if ( KindValue == PrimitiveKind::Sphere )
            return Sphere( Bounds, nSides, strMaterial );

        if ( KindValue == PrimitiveKind::Block )
        {
            auto Block = CBrush::FromBox( Bounds.vecMins, Bounds.vecMaxs );

            if ( Block && !strMaterial.empty() )
                return Block->WithTextureName( std::string( strMaterial ) );

            return Block;
        }

        const Bounds_t Local{ Frame->Local( Bounds.vecMins ), Frame->Local( Bounds.vecMaxs ) };

        if ( KindValue == PrimitiveKind::Wedge )
            return Wedge( *Frame, Local, strMaterial );

        const bool bCylinder = KindValue == PrimitiveKind::Cylinder;

        if ( ( !bCylinder && KindValue != PrimitiveKind::Spike ) || nSides < 3 || nSides > CBrush::MAX_FACES - ( bCylinder ? 2 : 1 ) )
            return {};

        std::vector<Vec2_t> Points;
        Points.reserve( nSides );

        for ( std::size_t iLoopIndex = 0; iLoopIndex < nSides; ++iLoopIndex )
            Points.push_back( Direction( 360 * static_cast<double>( iLoopIndex ) / static_cast<double>( nSides ) ) );

        const auto SourceValue = EnclosedRectangle( Points );
        const auto Target = Footprint( Local );

        for ( auto &vecPoint : Points )
            vecPoint = Fit( vecPoint, SourceValue, Target );

        if ( bCylinder )
            return Prism( *Frame, Points, Local.vecMins.dblZ, Local.vecMaxs.dblZ, strMaterial );

        return Spike( *Frame, Points, Local, strMaterial );
    }

    std::optional<CBrush> MakeSphereWithSides( Bounds_t Bounds, std::size_t nSides, std::string_view strMaterial )
    {
        Bounds = { SnapPrimitivePoint( Bounds.vecMins ), SnapPrimitivePoint( Bounds.vecMaxs ) };

        if ( !ValidBounds( Bounds ) || nSides < 3 || nSides > 16 )
            return {};

        const auto vecRadius = ( Bounds.vecMaxs - Bounds.vecMins ) * 0.5;
        const auto vecCenter = Bounds.vecMins + vecRadius;
        const auto dblMagnitude = std::max( { 1.0, std::abs( Bounds.vecMins.dblX ), std::abs( Bounds.vecMaxs.dblX ),
                                              std::abs( Bounds.vecMins.dblY ), std::abs( Bounds.vecMaxs.dblY ), std::abs( Bounds.vecMins.dblZ ), std::abs( Bounds.vecMaxs.dblZ ) } );
        const double dblUnit = std::ldexp( 1.0, std::ilogb( dblMagnitude ) - std::numeric_limits<float>::digits + 1 );
        double dblRadialSteps = 1024;

        while ( dblRadialSteps > 32 && dblRadialSteps * dblUnit > std::min( vecRadius.dblX, vecRadius.dblY ) / 256 )
            dblRadialSteps *= 0.5;

        const double dblSpokeStep = std::max( 1.0 / 256, dblRadialSteps * dblUnit );
        const auto fnRounded = []( double dblValue, double dblStep )
        {
            return std::round( dblValue / dblStep ) * dblStep;
        };

        std::vector<Vec2_t> Rim;

        for ( std::size_t iLongitude = 0; iLongitude < nSides; ++iLongitude )
        {
            const auto vecAxis = Direction( 360.0 * iLongitude / nSides );
            Rim.push_back( { fnRounded( vecAxis.dblY * vecRadius.dblX, dblSpokeStep ), fnRounded( vecAxis.dblX * vecRadius.dblY, dblSpokeStep ) } );
        }

        std::vector<Vec3> Vertices{ { vecCenter.dblX, vecCenter.dblY, Bounds.vecMins.dblZ } };

        for ( std::size_t iLatitude = 1; iLatitude < nSides; ++iLatitude )
        {
            const auto vecAxis = Direction( 180.0 * iLatitude / nSides );
            const double dblScale = std::round( vecAxis.dblY * dblRadialSteps ) / dblRadialSteps;
            const double dblZ = fnRounded( vecCenter.dblZ - vecAxis.dblX * vecRadius.dblZ, dblUnit );

            for ( auto vecSpoke : Rim )
                Vertices.push_back( { vecCenter.dblX + dblScale * vecSpoke.dblX, vecCenter.dblY + dblScale * vecSpoke.dblY, dblZ } );
        }

        const auto iNorth = Vertices.size();
        Vertices.push_back( { vecCenter.dblX, vecCenter.dblY, Bounds.vecMaxs.dblZ } );
        const auto fnCorner = [nSides]( std::size_t iRing, std::size_t iLongitude )
        {
            return 1 + ( iRing - 1 ) * nSides + iLongitude % nSides;
        };

        std::vector<BrushFace_t> Faces;
        Faces.reserve( nSides * nSides );

        for ( std::size_t iBand = 0; iBand < nSides; ++iBand )
        {
            for ( std::size_t iInnerIndex = 0; iInnerIndex < nSides; ++iInnerIndex )
            {
                std::vector<std::size_t> Winding;

                if ( iBand == 0 )
                    Winding = { 0, fnCorner( 1, iInnerIndex + 1 ), fnCorner( 1, iInnerIndex ) };
                else if ( iBand + 1 == nSides )
                    Winding = { fnCorner( iBand, iInnerIndex ), fnCorner( iBand, iInnerIndex + 1 ), iNorth };
                else
                    Winding = { fnCorner( iBand, iInnerIndex ), fnCorner( iBand, iInnerIndex + 1 ), fnCorner( iBand + 1, iInnerIndex + 1 ), fnCorner( iBand + 1, iInnerIndex ) };

                const auto vecFirst = Vertices[Winding.front()];
                auto vecNormal = Cross( Vertices[Winding[1]] - vecFirst, Vertices[Winding[2]] - vecFirst );

                if ( Dot( vecNormal, vecFirst - vecCenter ) < 0 )
                {
                    vecNormal = vecNormal * -1;
                    std::ranges::reverse( Winding );
                }

                auto Texture = TextureProjection_t::ForNormal( vecNormal );
                Texture.strName = strMaterial;
                Faces.push_back( { { vecNormal, Dot( vecNormal, vecFirst ) }, std::move( Texture ), std::move( Winding ) } );
            }
        }

        return CBrush::FromHull( Vertices, Faces );
    }

    namespace
    {
        std::optional<CBrush> FacetedHull( Bounds_t Bounds, std::size_t nFaceCount, std::string_view strMaterial, std::optional<std::uint32_t> Seed )
        {
            const auto vecLo = Bounds.vecMins;
            const auto vecHi = Bounds.vecMaxs;
            const bool bSquareCap = nFaceCount % 2 != 0;
            const auto nVertexCount = ( nFaceCount + 4 + std::size_t( bSquareCap ) ) / 2;
            const double dblGoldenAngle = std::numbers::pi * ( 3 - std::sqrt( 5.0 ) );
            std::vector<Vec3> Points( nVertexCount );
            std::minstd_rand Random( Seed.value_or( 1 ) );
            const auto fnJitter = [&Random]
            {
                return double( Random() ) / Random.max() - 0.5;
            };

            for ( int iAttempt = 0; iAttempt < 12; ++iAttempt )
            {
                Bounds_t Extent;
                const double dblPhase = Seed ? fnJitter() * 2.0 * std::numbers::pi : 0.0;
                const double dblScatter = ( iAttempt < 6 ? 1.15 : 0.6 ) / std::sqrt( double( nVertexCount ) );

                for ( std::size_t iLoopIndex = 0; iLoopIndex < nVertexCount; ++iLoopIndex )
                {
                    const bool bCapCorner = bSquareCap && iLoopIndex < 4;
                    const double dblLevel = bCapCorner ? 4.0 : 2.0 * iLoopIndex + 1.0;
                    const double dblZ = iLoopIndex + 1 == nVertexCount ? -1.0 : 1.0 - dblLevel / nVertexCount;
                    const double dblAzimuth = ( bCapCorner ? 0.5 * std::numbers::pi * iLoopIndex : dblGoldenAngle * iLoopIndex ) + iAttempt * dblGoldenAngle + dblPhase;
                    const double dblRadial = std::sqrt( 1.0 - dblZ * dblZ );
                    Points[iLoopIndex] = { dblRadial * std::cos( dblAzimuth ), dblRadial * std::sin( dblAzimuth ), dblZ };

                    if ( Seed )
                    {
                        // Peter: Keep four vertices coplanar for odd face counts. Other facets are triangles.
                        auto &Point = Points[iLoopIndex];
                        Point.dblX += dblScatter * fnJitter();
                        Point.dblY += dblScatter * fnJitter();

                        if ( !bCapCorner )
                            Point.dblZ += dblScatter * fnJitter();
                    }

                    if ( iLoopIndex == 0 )
                        Extent = { Points[iLoopIndex], Points[iLoopIndex] };

                    for ( auto pComponent : { &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ } )
                    {
                        Extent.vecMins.*pComponent = std::min( Extent.vecMins.*pComponent, Points[iLoopIndex].*pComponent );
                        Extent.vecMaxs.*pComponent = std::max( Extent.vecMaxs.*pComponent, Points[iLoopIndex].*pComponent );
                    }
                }

                for ( auto &vecPoint : Points )
                {
                    for ( auto pComponent : { &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ } )
                        vecPoint.*pComponent = std::lerp( vecLo.*pComponent, vecHi.*pComponent,
                                                          ( vecPoint.*pComponent - Extent.vecMins.*pComponent ) / ( Extent.vecMaxs.*pComponent - Extent.vecMins.*pComponent ) );

                    vecPoint = SnapPrimitivePoint( vecPoint );
                }

                auto Brush = ConvexBrushFromPoints( Points, strMaterial );

                if ( Brush && Brush->Faces().size() == nFaceCount )
                    return Brush;
            }

            return {};
        }

    }

    std::optional<CBrush> MakeRock( Bounds_t Bounds, std::size_t nFaces, std::uint32_t nSeed, std::string_view strMaterial )
    {
        Bounds = { SnapPrimitivePoint( Bounds.vecMins ), SnapPrimitivePoint( Bounds.vecMaxs ) };

        if ( !ValidBounds( Bounds ) || nFaces < 4 || nFaces > 64 )
            return {};

        return FacetedHull( Bounds, nFaces, strMaterial, nSeed );
    }

    std::optional<CBrush> MakeSphereWithFaceCount( Bounds_t Bounds, std::size_t nFaceCount, std::string_view strMaterial )
    {
        Bounds = { SnapPrimitivePoint( Bounds.vecMins ), SnapPrimitivePoint( Bounds.vecMaxs ) };

        if ( !ValidBounds( Bounds ) || nFaceCount < 4 || nFaceCount > MAX_EXACT_SPHERE_FACES )
            return {};

        for ( std::size_t iDivisions = 1; iDivisions <= 4; ++iDivisions )
            if ( 8 * iDivisions * iDivisions == nFaceCount )
            {
                auto Regular = Sphere( Bounds, iDivisions, strMaterial );

                if ( Regular && Regular->Faces().size() == nFaceCount )
                    return Regular;
            }

        const auto vecLo = Bounds.vecMins;
        const auto vecHi = Bounds.vecMaxs;

        if ( nFaceCount == 4 )
        {
            const std::array<Vec3, 4> Corners{ { vecLo, { vecLo.dblX, vecHi.dblY, vecHi.dblZ }, { vecHi.dblX, vecLo.dblY, vecHi.dblZ }, { vecHi.dblX, vecHi.dblY, vecLo.dblZ } } };

            return ConvexBrushFromPoints( Corners, strMaterial );
        }

        if ( nFaceCount == 6 )
            return MakePrimitive( Bounds, PrimitiveKind::Block, 0, BuildAxis::Z, strMaterial );

        return FacetedHull( Bounds, nFaceCount, strMaterial, std::nullopt );
    }

    std::optional<std::vector<CBrush>> MakeArch( Bounds_t Bounds, BuildAxis AxisValue, const ArchParameters_t &Parameters,
                                                 std::string_view strMaterial )
    {
        const auto Frame = CreationFrame( AxisValue );

        if ( !Frame || !ValidBounds( Bounds ) || Parameters.nSegments == 0 || Parameters.nSegments > CBrush::MAX_FACES ||
             !std::isfinite( Parameters.dblWallThickness ) || Parameters.dblWallThickness == 0 ||
             !std::isfinite( Parameters.dblStartDegrees ) || !std::isfinite( Parameters.dblSweepDegrees ) ||
             !std::isfinite( Parameters.dblRisePerSegment ) )
            return {};

        const double dblSweep = std::abs( Parameters.dblSweepDegrees );
        const auto dblSegmentCount = static_cast<double>( Parameters.nSegments );

        if ( dblSweep == 0 || dblSweep > 360 || dblSweep / dblSegmentCount >= 180 )
            return {};

        const Bounds_t Local{ Frame->Local( Bounds.vecMins ), Frame->Local( Bounds.vecMaxs ) };
        const auto vecSize = Local.vecMaxs - Local.vecMins;
        const double dblStart = std::remainder( Parameters.dblStartDegrees, 360.0 );
        std::vector<Vec2_t> Inner;
        std::vector<Vec2_t> Outer;
        Inner.reserve( Parameters.nSegments + 1 );
        Outer.reserve( Parameters.nSegments + 1 );

        for ( std::size_t iLoopIndex = 0; iLoopIndex <= Parameters.nSegments; ++iLoopIndex )
        {
            if ( iLoopIndex == Parameters.nSegments && dblSweep == 360 )
            {
                Inner.push_back( Inner.front() );
                Outer.push_back( Outer.front() );

                break;
            }

            const auto vecUnit = Direction( dblStart + Parameters.dblSweepDegrees * ( static_cast<double>( iLoopIndex ) / dblSegmentCount ) );
            const Vec2_t vecRim{ vecSize.dblX * 0.5 * vecUnit.dblX, vecSize.dblY * 0.5 * vecUnit.dblY };
            const double dblRadius = std::hypot( vecRim.dblX, vecRim.dblY );
            const double dblAdjusted = dblRadius - Parameters.dblWallThickness;

            if ( !( dblRadius > 0 ) || !std::isfinite( dblRadius ) || !( dblAdjusted > 0 ) || !std::isfinite( dblAdjusted ) )
                return {};

            const Vec2_t vecOpposite{ ( vecRim.dblX / dblRadius ) * dblAdjusted, ( vecRim.dblY / dblRadius ) * dblAdjusted };
            const bool bInward = Parameters.dblWallThickness > 0;
            Inner.push_back( bInward ? vecOpposite : vecRim );
            Outer.push_back( bInward ? vecRim : vecOpposite );
        }

        if ( Parameters.bStretchToBounds )
        {
            auto SourceValue = EnclosedRectangle( Outer );

            for ( const auto vecPoint : Inner )
                SourceValue.Include( vecPoint );

            const double dblWidth = SourceValue.vecMaxs.dblX - SourceValue.vecMins.dblX;
            const double dblHeight = SourceValue.vecMaxs.dblY - SourceValue.vecMins.dblY;

            if ( !( dblWidth > 0 ) || !std::isfinite( dblWidth ) || !( dblHeight > 0 ) || !std::isfinite( dblHeight ) )
                return {};

            const auto Target = Footprint( Local );

            for ( auto &vecPoint : Inner )
                vecPoint = Fit( vecPoint, SourceValue, Target );

            for ( auto &vecPoint : Outer )
                vecPoint = Fit( vecPoint, SourceValue, Target );
        }
        else
        {
            const Vec2_t vecCenter{ std::midpoint( Local.vecMins.dblX, Local.vecMaxs.dblX ), std::midpoint( Local.vecMins.dblY, Local.vecMaxs.dblY ) };

            for ( auto &vecPoint : Inner )
                vecPoint = { vecPoint.dblX + vecCenter.dblX, vecPoint.dblY + vecCenter.dblY };

            for ( auto &vecPoint : Outer )
                vecPoint = { vecPoint.dblX + vecCenter.dblX, vecPoint.dblY + vecCenter.dblY };
        }

        std::vector<CBrush> Brushes;
        Brushes.reserve( Parameters.nSegments );

        for ( std::size_t iLoopIndex = 0; iLoopIndex < Parameters.nSegments; ++iLoopIndex )
        {
            std::array SectionValue{ Inner[iLoopIndex], Outer[iLoopIndex], Outer[iLoopIndex + 1], Inner[iLoopIndex + 1] };

            if ( Parameters.dblSweepDegrees < 0 )
                std::reverse( SectionValue.begin(), SectionValue.end() );

            const double dblRise = Parameters.dblRisePerSegment * static_cast<double>( iLoopIndex );
            auto Brush = Prism( *Frame, SectionValue, Local.vecMins.dblZ + dblRise, Local.vecMaxs.dblZ + dblRise, strMaterial );

            if ( !Brush )
                return {};

            Brushes.push_back( std::move( *Brush ) );
        }

        return Brushes;
    }

    namespace
    {
        using Sections = std::vector<std::vector<Vec3>>;

        double Turn( Vec2_t vecA, Vec2_t vecB, Vec2_t vecC )
        {
            return ( vecB.dblX - vecA.dblX ) * ( vecC.dblY - vecB.dblY ) - ( vecB.dblY - vecA.dblY ) * ( vecC.dblX - vecB.dblX );
        }

        bool ConvexSection( std::span<const Vec2_t> Corners )
        {
            for ( std::size_t iLoopIndex = 0; iLoopIndex < Corners.size(); ++iLoopIndex )
                if ( !( Turn( Corners[iLoopIndex], Corners[( iLoopIndex + 1 ) % Corners.size()], Corners[( iLoopIndex + 2 ) % Corners.size()] ) > 0 ) )
                    return false;

            return true;
        }

        struct TubeSweep_t
        {
            AxisFrame_t Frame;
            Vec3 vecCenter;
            Vec3 vecRadius;
            std::vector<Vec2_t> Rim;
            std::vector<Vec2_t> Profile;
            std::optional<double> WallThickness;
            bool bClockwise;
        };

        bool ShellSection( std::span<const Vec2_t> Outside, std::span<const Vec2_t> Inside )
        {
            if ( !ConvexSection( Inside ) )
                return false;

            for ( std::size_t iLoopIndex = 0; iLoopIndex < Outside.size(); ++iLoopIndex )
            {
                const auto iNext = ( iLoopIndex + 1 ) % Outside.size();
                const std::array Wall{ Outside[iLoopIndex], Outside[iNext], Inside[iNext], Inside[iLoopIndex] };

                if ( !ConvexSection( Wall ) )
                    return false;
            }

            return true;
        }

        std::optional<std::vector<Vec2_t>> BoreSection( std::span<const Vec2_t> Outside, double dblRadiusUnit, double dblHeightUnit,
                                                        double dblThickness )
        {
            std::vector<Vec2_t> Normals;

            for ( std::size_t iLoopIndex = 0; iLoopIndex < Outside.size(); ++iLoopIndex )
            {
                const auto vecA = Outside[iLoopIndex];
                const auto vecB = Outside[( iLoopIndex + 1 ) % Outside.size()];
                const double dblDx = ( vecB.dblX - vecA.dblX ) * dblRadiusUnit;
                const double dblDy = vecB.dblY - vecA.dblY;
                const double dblLength = std::hypot( dblDx, dblDy );
                Normals.push_back( { -dblDy / dblLength, dblDx / dblLength } );
            }

            std::vector<Vec2_t> Inset;

            for ( std::size_t iLoopIndex = 0; iLoopIndex < Outside.size(); ++iLoopIndex )
            {
                const auto vecPrevious = Normals[( iLoopIndex + Normals.size() - 1 ) % Normals.size()];
                const auto vecNext = Normals[iLoopIndex];
                const double dblScale = dblThickness / ( 1 + vecPrevious.dblX * vecNext.dblX + vecPrevious.dblY * vecNext.dblY );
                Inset.push_back(
                    { Outside[iLoopIndex].dblX + ( vecPrevious.dblX + vecNext.dblX ) * dblScale / dblRadiusUnit, Outside[iLoopIndex].dblY + ( vecPrevious.dblY + vecNext.dblY ) * dblScale } );
            }

            if ( !ShellSection( Outside, Inset ) )
                return {};

            for ( double dblPrecision = 1; dblPrecision <= 65536; dblPrecision *= 2 )
            {
                std::vector<Vec2_t> Bore;

                for ( const auto vecP : Inset )
                    Bore.push_back( { std::round( vecP.dblX * dblPrecision ) / dblPrecision,
                                      std::round( vecP.dblY / dblHeightUnit * dblPrecision ) * dblHeightUnit / dblPrecision } );

                if ( ShellSection( Outside, Bore ) )
                    return Bore;
            }

            return {};
        }

        std::optional<Sections> SampleSweep( const TubeSweep_t &Sweep, double dblUnit, double dblDivisions, bool bFixedGrid,
                                             double &dblMaxError )
        {
            const double dblStride = dblUnit * dblDivisions;
            const auto fnOnLattice = []( double dblPosition, double dblStep )
            {
                return dblPosition == std::round( dblPosition / dblStep ) * dblStep;
            };

            if ( bFixedGrid &&
                 ( !fnOnLattice( Sweep.vecCenter.dblX, dblUnit ) || !fnOnLattice( Sweep.vecCenter.dblY, dblUnit ) || !fnOnLattice( Sweep.vecRadius.dblX, dblStride ) ||
                   !fnOnLattice( Sweep.vecRadius.dblY, dblStride ) || !fnOnLattice( Sweep.vecCenter.dblZ - Sweep.vecRadius.dblZ, dblUnit ) ||
                   !fnOnLattice( Sweep.vecCenter.dblZ + Sweep.vecRadius.dblZ, dblUnit ) ) )
                return {};

            const Vec2_t vecCenter{ std::round( Sweep.vecCenter.dblX / dblUnit ) * dblUnit, std::round( Sweep.vecCenter.dblY / dblUnit ) * dblUnit };

            std::vector<Vec2_t> Profile;

            for ( const auto vecPoint : Sweep.Profile )
                Profile.push_back( { std::round( vecPoint.dblX * dblDivisions ), std::round( vecPoint.dblY / dblUnit ) * dblUnit } );

            if ( std::ranges::any_of( Profile, []( Vec2_t vecP )
                                      {
                                          return vecP.dblX <= 0;
                                      } ) ||
                 !ConvexSection( Profile ) )
                return {};

            if ( Sweep.WallThickness )
            {
                const double dblRadiusUnit = std::min( Sweep.vecRadius.dblX, Sweep.vecRadius.dblY ) / dblDivisions;
                const auto Bore = BoreSection( Profile, dblRadiusUnit, dblUnit, *Sweep.WallThickness );

                if ( !Bore )
                    return {};

                Profile.insert( Profile.end(), Bore->begin(), Bore->end() );
            }

            Sections SectionsValue;
            double dblError = 0;
            Vec2_t vecPrevious;

            for ( const auto vecRim : Sweep.Rim )
            {
                const Vec2_t vecSpoke{ std::round( vecRim.dblX / dblStride ) * dblUnit, std::round( vecRim.dblY / dblStride ) * dblUnit };

                if ( !SectionsValue.empty() && Turn( {}, vecPrevious, vecSpoke ) * ( Sweep.bClockwise ? -1 : 1 ) <= 0 )
                    return {};

                vecPrevious = vecSpoke;
                auto &SectionValue = SectionsValue.emplace_back();
                SectionValue.reserve( Profile.size() );

                for ( std::size_t iLoopIndex = 0; iLoopIndex < Profile.size(); ++iLoopIndex )
                {
                    const auto [dblR, dblZ] = Profile[iLoopIndex];

                    if ( iLoopIndex < Sweep.Profile.size() )
                    {
                        const auto vecTarget = Sweep.Profile[iLoopIndex];
                        const Vec3 vecDelta{ vecSpoke.dblX * dblR - vecRim.dblX * vecTarget.dblX, vecSpoke.dblY * dblR - vecRim.dblY * vecTarget.dblX, dblZ - vecTarget.dblY };
                        dblError = std::max( dblError, Dot( vecDelta, vecDelta ) );

                        if ( dblError > dblMaxError )
                            return {};
                    }

                    SectionValue.push_back( Sweep.Frame.World( { vecCenter.dblX + vecSpoke.dblX * dblR, vecCenter.dblY + vecSpoke.dblY * dblR, dblZ } ) );
                }
            }

            dblMaxError = dblError;

            return SectionsValue;
        }

        std::optional<Sections> TorusSections( Bounds_t Bounds, BuildAxis AxisValue, const TorusParameters_t &P )
        {
            const auto Frame = CreationFrame( AxisValue );

            if ( !Frame || !ValidBounds( Bounds ) || P.nSegments < 1 || P.nSegments > 32 || P.nSides < 3 || P.nSides > 16 ||
                 !std::isfinite( P.dblTubePercent ) || P.dblTubePercent <= 0 || P.dblTubePercent >= 100 || !std::isfinite( P.dblSweepDegrees ) ||
                 P.dblSweepDegrees == 0 || std::abs( P.dblSweepDegrees ) > 360 || std::abs( P.dblSweepDegrees ) / P.nSegments >= 180 )
                return {};

            const auto vecLow = Frame->Local( Bounds.vecMins );
            const auto vecHigh = Frame->Local( Bounds.vecMaxs );
            const auto vecRadius = ( vecHigh - vecLow ) * 0.5;
            const auto vecCenter = vecLow + vecRadius;
            const double dblTube = P.dblTubePercent / 200;
            const double dblMinorRadius = std::min( vecRadius.dblX, vecRadius.dblY );

            if ( P.bHollow && ( !std::isfinite( P.dblWallThickness ) || P.dblWallThickness <= 0 ||
                                P.dblWallThickness >= std::min( dblMinorRadius * dblTube, vecRadius.dblZ ) ) )
                return {};

            const bool bClosed = std::abs( P.dblSweepDegrees ) == 360;
            TubeSweep_t Sweep{ *Frame, vecCenter, vecRadius, {}, {}, {}, P.dblSweepDegrees < 0 };

            if ( bClosed )
            {
                for ( const auto vecPoint : FittedCircle( P.nSegments, -180.0 / P.nSegments ) )
                    Sweep.Rim.push_back( { vecRadius.dblX * vecPoint.dblX, ( Sweep.bClockwise ? -vecRadius.dblY : vecRadius.dblY ) * vecPoint.dblY } );

                Sweep.Rim.push_back( Sweep.Rim.front() );
            }
            else
            {
                for ( std::size_t iLoopIndex = 0; iLoopIndex <= P.nSegments; ++iLoopIndex )
                {
                    const auto vecPoint = Direction( P.dblSweepDegrees * iLoopIndex / P.nSegments );
                    Sweep.Rim.push_back( { vecRadius.dblX * vecPoint.dblX, vecRadius.dblY * vecPoint.dblY } );
                }
            }

            for ( const auto vecPoint : FittedCircle( P.nSides ) )
                Sweep.Profile.push_back( { 1 - dblTube + dblTube * vecPoint.dblX, vecCenter.dblZ + vecRadius.dblZ * vecPoint.dblY } );

            if ( P.bHollow )
                Sweep.WallThickness = P.dblWallThickness;

            for ( const double dblGrid : { 1.0, 0.5, 0.25, 0.125, 0.0625 } )
            {
                const double dblTolerance =
                    dblGrid == 1 ? std::clamp( dblMinorRadius * 0.095, 1.0, 10.0 ) : std::clamp( dblMinorRadius * 0.045, 0.5, 3.0 );
                double dblBestError = dblTolerance * dblTolerance;
                std::optional<Sections> Best;

                for ( int iDivisions = 3; iDivisions <= 128; ++iDivisions )
                    if ( auto Better = SampleSweep( Sweep, dblGrid, iDivisions, true, dblBestError ) )
                        Best = std::move( Better );

                if ( Best )
                    return Best;
            }

            const double dblMagnitude = std::max(
                { std::abs( vecLow.dblX ), std::abs( vecLow.dblY ), std::abs( vecLow.dblZ ), std::abs( vecHigh.dblX ), std::abs( vecHigh.dblY ), std::abs( vecHigh.dblZ ), 1.0 } );
            const double dblUnit = std::ldexp( 1.0, std::ilogb( dblMagnitude ) - 22 );
            double dblDivisions = std::exp2( std::floor( 0.5 * std::log2( std::max( vecRadius.dblX, vecRadius.dblY ) / dblUnit ) ) );

            while ( dblUnit * dblDivisions > 0.5 &&
                    ( std::fmod( vecRadius.dblX, dblUnit * dblDivisions ) != 0 || std::fmod( vecRadius.dblY, dblUnit * dblDivisions ) != 0 ) )
                dblDivisions *= 0.5;

            double dblUnbounded = std::numeric_limits<double>::infinity();

            while ( dblDivisions >= 1 )
            {
                if ( auto Refined = SampleSweep( Sweep, dblUnit, dblDivisions, false, dblUnbounded ) )
                    return Refined;

                dblDivisions *= 0.5;
            }

            return {};
        }

        std::optional<CBrush> SweptBrush( std::span<const Vec3> From, std::span<const Vec3> To, bool bTriangulate,
                                          std::string_view strMaterial )
        {
            std::vector<Vec3> Points( From.begin(), From.end() );
            Points.insert( Points.end(), To.begin(), To.end() );
            Vec3 vecCenter{};

            for ( const auto vecP : Points )
                vecCenter = vecCenter + vecP;

            vecCenter = vecCenter * ( 1.0 / Points.size() );
            std::vector<BrushFace_t> Faces;
            const auto fnAddFace = [&]( std::vector<std::size_t> Winding )
            {
                const auto vecOrigin = Points[Winding.front()];
                Vec3 vecNormal{};

                for ( std::size_t iLoopIndex = 2; iLoopIndex < Winding.size(); ++iLoopIndex )
                    vecNormal = vecNormal + Cross( Points[Winding[iLoopIndex - 1]] - vecOrigin, Points[Winding[iLoopIndex]] - vecOrigin );

                if ( Dot( vecNormal, vecCenter - vecOrigin ) > 0 )
                {
                    std::reverse( std::next( Winding.begin() ), Winding.end() );
                    vecNormal = vecNormal * -1;
                }

                auto Texture = TextureProjection_t::ForNormal( vecNormal );

                if ( !strMaterial.empty() )
                    Texture.strName = strMaterial;

                const Plane_t Plane{ vecNormal, Dot( vecNormal, vecOrigin ) };

                if ( bTriangulate )
                {
                    const auto First = std::ranges::min_element(
                        Winding, {}, [&]( std::size_t iLoopIndex )
                        {
                            return std::tuple{ Points[iLoopIndex].dblX, Points[iLoopIndex].dblY, Points[iLoopIndex].dblZ };
                        } );
                    std::rotate( Winding.begin(), First, Winding.end() );

                    for ( std::size_t iLoopIndex = 2; iLoopIndex < Winding.size(); ++iLoopIndex )
                        Faces.push_back( { Plane, Texture, { Winding[0], Winding[iLoopIndex - 1], Winding[iLoopIndex] } } );
                }
                else
                {
                    Faces.push_back( { Plane, std::move( Texture ), std::move( Winding ) } );
                }
            };

            const auto nCount = From.size();
            std::vector<std::size_t> Cap( nCount );
            std::iota( Cap.begin(), Cap.end(), 0 );
            fnAddFace( Cap );
            std::iota( Cap.begin(), Cap.end(), nCount );
            fnAddFace( std::move( Cap ) );

            for ( std::size_t iInnerIndex = 0; iInnerIndex < nCount; ++iInnerIndex )
            {
                const auto iNext = ( iInnerIndex + 1 ) % nCount;
                fnAddFace( { iInnerIndex, iNext, nCount + iNext, nCount + iInnerIndex } );
            }

            return CBrush::FromHull( Points, Faces );
        }

        void AddFanDiagonals( PrimitiveEdges &Edges, std::span<const Vec3> PolygonValue )
        {
            const auto First = std::ranges::min_element( PolygonValue, {}, []( Vec3 vecP )
                                                         {
                                                             return std::tuple{ vecP.dblX, vecP.dblY, vecP.dblZ };
                                                         } );

            const auto iCorner = static_cast<std::size_t>( First - PolygonValue.begin() );

            for ( std::size_t iLoopIndex = 2; iLoopIndex + 1 < PolygonValue.size(); ++iLoopIndex )
                Edges.push_back( { *First, PolygonValue[( iCorner + iLoopIndex ) % PolygonValue.size()] } );
        }

        PrimitiveEdges SurfaceEdges( const Sections &SectionsValue, const TorusParameters_t &P )
        {
            PrimitiveEdges ResultValue;
            const bool bOpen = std::abs( P.dblSweepDegrees ) < 360;

            for ( std::size_t iLoopIndex = 0; iLoopIndex < SectionsValue.size(); ++iLoopIndex )
            {
                const auto &From = SectionsValue[iLoopIndex];
                const bool bAtEnd = iLoopIndex + 1 == SectionsValue.size();

                if ( bAtEnd && !bOpen )
                    break;

                const bool bCap = bOpen && ( iLoopIndex == 0 || bAtEnd );

                if ( bCap && !P.bHollow && P.bTriangulate )
                    AddFanDiagonals( ResultValue, From );

                for ( std::size_t iInnerIndex = 0; iInnerIndex < From.size(); ++iInnerIndex )
                {
                    const auto iLoop = ( iInnerIndex / P.nSides ) * P.nSides;
                    const auto iNext = iLoop + ( iInnerIndex + 1 ) % P.nSides;
                    ResultValue.push_back( { From[iInnerIndex], From[iNext] } );

                    if ( !bAtEnd )
                    {
                        const auto &To = SectionsValue[iLoopIndex + 1];
                        ResultValue.push_back( { From[iInnerIndex], To[iInnerIndex] } );

                        if ( P.bTriangulate )
                            AddFanDiagonals( ResultValue, std::array{ From[iInnerIndex], From[iNext], To[iNext], To[iInnerIndex] } );
                    }

                    if ( bCap && P.bHollow && !iLoop )
                    {
                        ResultValue.push_back( { From[iInnerIndex], From[iInnerIndex + P.nSides] } );

                        if ( P.bTriangulate )
                            AddFanDiagonals( ResultValue, std::array{ From[iInnerIndex], From[iNext], From[iNext + P.nSides], From[iInnerIndex + P.nSides] } );
                    }
                }
            }

            return ResultValue;
        }
    }

    PrimitiveEdges TorusWireframe( Bounds_t Bounds, BuildAxis AxisValue, const TorusParameters_t &Parameters )
    {
        const auto SectionsValue = TorusSections( Bounds, AxisValue, Parameters );

        return SectionsValue ? SurfaceEdges( *SectionsValue, Parameters ) : PrimitiveEdges{};
    }

    static void RemoveStraightCorners( std::vector<Vec2_t> &Points )
    {
        if ( Points.front() == Points.back() )
            Points.pop_back();

        // Peter: Remove only stops along an edge. A turn back over the same edge needs the hull fallback.
        for ( std::size_t i = 0; i < Points.size() && Points.size() >= 3; )
        {
            const auto A = Points[( i + Points.size() - 1 ) % Points.size()];
            const auto B = Points[i];
            const auto C = Points[( i + 1 ) % Points.size()];

            if ( Turn( A, B, C ) == 0 && B.dblX >= std::min( A.dblX, C.dblX ) && B.dblX <= std::max( A.dblX, C.dblX ) &&
                 B.dblY >= std::min( A.dblY, C.dblY ) && B.dblY <= std::max( A.dblY, C.dblY ) )
            {
                Points.erase( Points.begin() + i );
                i = 0;
            }
            else
            {
                ++i;
            }
        }
    }

    static bool SegmentsMeet( Vec2_t A, Vec2_t B, Vec2_t C, Vec2_t D )
    {
        if ( std::max( A.dblX, B.dblX ) < std::min( C.dblX, D.dblX ) || std::max( C.dblX, D.dblX ) < std::min( A.dblX, B.dblX ) ||
             std::max( A.dblY, B.dblY ) < std::min( C.dblY, D.dblY ) || std::max( C.dblY, D.dblY ) < std::min( A.dblY, B.dblY ) )
            return false;

        return Turn( A, B, C ) * Turn( A, B, D ) <= 0 && Turn( C, D, A ) * Turn( C, D, B ) <= 0;
    }

    // Peter: Prefer a short internal diagonal that removes two inward corners, then one.
    static std::optional<std::pair<std::size_t, std::size_t>> ConvexSplit( std::span<const Vec2_t> Points )
    {
        const auto nCount = Points.size();
        std::optional<std::pair<std::size_t, std::size_t>> Best;
        double dblBestDistance = std::numeric_limits<double>::infinity();
        bool bDouble = false;

        for ( std::size_t i = 0; i < nCount; ++i )
        {
            const auto A = Points[( i + nCount - 1 ) % nCount];
            const auto B = Points[i];
            const auto C = Points[( i + 1 ) % nCount];

            if ( Turn( A, B, C ) >= 0 )
                continue;

            for ( std::size_t j = 0; j < nCount; ++j )
            {
                const auto D = Points[j];

                if ( D == A || D == B || D == C || Turn( A, B, D ) < 0 || Turn( D, B, C ) < 0 )
                    continue;

                const auto E = Points[( j + nCount - 1 ) % nCount];
                const auto F = Points[( j + 1 ) % nCount];
                const bool bSecond = Turn( E, D, F ) < 0;
                const double dblDistance = std::hypot( B.dblX - D.dblX, B.dblY - D.dblY );

                if ( Turn( E, D, B ) < 0 || Turn( B, D, F ) < 0 || ( bDouble && !bSecond ) ||
                     ( bSecond == bDouble && dblDistance >= dblBestDistance ) )
                    continue;

                bool bBlocked = false;

                for ( std::size_t k = 0; k < nCount; ++k )
                {
                    const auto iNext = ( k + 1 ) % nCount;

                    if ( k != i && k != j && iNext != i && iNext != j && SegmentsMeet( B, D, Points[k], Points[iNext] ) )
                    {
                        bBlocked = true;
                        break;
                    }
                }

                if ( bBlocked )
                    continue;

                Best = std::minmax( i, j );
                dblBestDistance = dblDistance;
                bDouble = bSecond;
            }
        }

        return Best;
    }

    static std::optional<std::vector<CBrush>> PolygonPrisms( const AxisFrame_t &Frame, Bounds_t Local, std::vector<Vec2_t> Points, std::string_view strMaterial )
    {
        const auto nCount = Points.size();
        double dblArea = 0;

        for ( std::size_t i = 0; i < nCount; ++i )
        {
            const auto A = Points[i];
            const auto B = Points[( i + 1 ) % nCount];

            if ( A == B || Turn( A, B, Points[( i + 2 ) % nCount] ) == 0 )
                return {};

            dblArea += Turn( Points.front(), A, B );

            for ( std::size_t j = i + 2; j < nCount; ++j )
            {
                if ( !i && j + 1 == nCount )
                    continue;

                const auto C = Points[j];
                const auto D = Points[( j + 1 ) % nCount];

                if ( SegmentsMeet( A, B, C, D ) )
                    return {};
            }
        }

        if ( !std::isfinite( dblArea ) || dblArea == 0 )
            return {};

        if ( dblArea < 0 )
            std::reverse( Points.begin(), Points.end() );

        std::vector<CBrush> Brushes;
        const auto fnAdd = [&]( std::span<const Vec2_t> Corners )
        {
            auto Brush = Prism( Frame, Corners, Local.vecMins.dblZ, Local.vecMaxs.dblZ, strMaterial );

            if ( !Brush )
                return false;

            Brushes.push_back( std::move( *Brush ) );

            return true;
        };

        std::vector<std::vector<Vec2_t>> Pending;

        for ( ;; )
        {
            if ( ConvexSection( Points ) )
            {
                if ( !fnAdd( Points ) )
                    return {};

                if ( Pending.empty() )
                    return Brushes;

                Points = std::move( Pending.back() );
                Pending.pop_back();
                continue;
            }

            if ( const auto Split = ConvexSplit( Points ) )
            {
                const auto [iFirst, iLast] = *Split;
                Pending.emplace_back( Points.begin() + iFirst, Points.begin() + iLast + 1 );
                Points.erase( Points.begin() + iFirst + 1, Points.begin() + iLast );
                RemoveStraightCorners( Points );
                RemoveStraightCorners( Pending.back() );
                continue;
            }

            // Peter: A narrow bend may need an ear removed before a diagonal can resolve it.
            const auto nRemaining = Points.size();

            for ( std::size_t i = 0; i < nRemaining; ++i )
            {
                const auto A = Points[( i + nRemaining - 1 ) % nRemaining];
                const auto B = Points[i];
                const auto C = Points[( i + 1 ) % nRemaining];

                if ( Turn( A, B, C ) <= 0 )
                    continue;

                bool bBlocked = false;

                for ( auto P : Points )
                {
                    if ( P != A && P != B && P != C && Turn( A, B, P ) >= 0 && Turn( B, C, P ) >= 0 && Turn( C, A, P ) >= 0 )
                    {
                        bBlocked = true;
                        break;
                    }
                }

                if ( bBlocked )
                    continue;

                if ( !fnAdd( std::array{ A, B, C } ) )
                    return {};

                Points.erase( Points.begin() + i );
                break;
            }

            if ( Points.size() == nRemaining || Points.size() < 3 )
                return {};

            RemoveStraightCorners( Points );
        }
    }

    std::optional<std::vector<CBrush>> MakePolygon( Bounds_t Bounds, BuildAxis AxisValue, std::span<const Vec3> Nodes, std::string_view strMaterial, PolygonFit *pFit )
    {
        const auto Frame = CreationFrame( AxisValue );

        if ( !Frame || !ValidBounds( Bounds ) || Nodes.size() < 3 || Nodes.size() > CBrush::MAX_FACES - 2 )
            return {};

        const Bounds_t Local{ Frame->Local( Bounds.vecMins ), Frame->Local( Bounds.vecMaxs ) };
        std::vector<Vec2_t> Points;
        Points.reserve( Nodes.size() );

        for ( auto vecNode : Nodes )
        {
            if ( !IsFinite( vecNode ) )
                return {};

            const auto vecLocal = Frame->Local( vecNode );
            Points.push_back( { vecLocal.dblX, vecLocal.dblY } );
        }

        RemoveStraightCorners( Points );

        const auto Source = EnclosedRectangle( Points );
        std::optional<CBrush> Solid;

        if ( Points.size() >= 3 && Source.vecMins.dblX < Source.vecMaxs.dblX && Source.vecMins.dblY < Source.vecMaxs.dblY )
        {
            const auto Target = Footprint( Local );

            for ( auto &vecPoint : Points )
                vecPoint = Fit( vecPoint, Source, Target );

            if ( auto Parts = PolygonPrisms( *Frame, Local, Points, strMaterial ) )
            {
                if ( pFit )
                    *pFit = PolygonFit::Outline;

                return Parts;
            }

            // Peter: Crossed edges have no unique interior. Keep the outside corners of both caps.
            std::vector<Vec3> Vertices;
            Vertices.reserve( Points.size() * 2 );

            for ( auto vecPoint : Points )
                for ( double dblDepth : { Local.vecMins.dblZ, Local.vecMaxs.dblZ } )
                    Vertices.push_back( Frame->World( { vecPoint.dblX, vecPoint.dblY, dblDepth } ) );

            Solid = ConvexBrushFromPoints( Vertices, strMaterial );
        }

        if ( pFit )
            *pFit = Solid ? PolygonFit::ConvexHull : PolygonFit::Box;

        if ( !Solid )
            Solid = MakePrimitive( Bounds, PrimitiveKind::Block, 0, AxisValue, strMaterial );

        if ( !Solid )
            return {};

        std::vector<CBrush> Brushes;
        Brushes.push_back( std::move( *Solid ) );

        return Brushes;
    }

    std::optional<std::vector<CBrush>> MakeTorus( Bounds_t Bounds, BuildAxis AxisValue, const TorusParameters_t &P,
                                                  std::string_view strMaterial, PrimitiveEdges *pEdges )
    {
        const auto SectionsValue = TorusSections( Bounds, AxisValue, P );

        if ( !SectionsValue )
            return {};

        std::vector<CBrush> Brushes;
        Brushes.reserve( P.nSegments * ( P.bHollow ? P.nSides : 1 ) );

        for ( std::size_t iLoopIndex = 0; iLoopIndex < P.nSegments; ++iLoopIndex )
        {
            const auto &From = ( *SectionsValue )[iLoopIndex];
            const auto &To = ( *SectionsValue )[iLoopIndex + 1];

            if ( !P.bHollow )
            {
                auto Piece = SweptBrush( From, To, P.bTriangulate, strMaterial );

                if ( !Piece )
                    return {};

                Brushes.push_back( std::move( *Piece ) );

                continue;
            }

            for ( std::size_t iInnerIndex = 0; iInnerIndex < P.nSides; ++iInnerIndex )
            {
                const auto iNext = ( iInnerIndex + 1 ) % P.nSides;
                const auto fnWall = [&]( const std::vector<Vec3> &Ring )
                {
                    return std::array{ Ring[iInnerIndex], Ring[iNext], Ring[iNext + P.nSides], Ring[iInnerIndex + P.nSides] };
                };

                auto Piece = SweptBrush( fnWall( From ), fnWall( To ), P.bTriangulate, strMaterial );

                if ( !Piece )
                    return {};

                Brushes.push_back( std::move( *Piece ) );
            }
        }

        if ( pEdges )
            *pEdges = SurfaceEdges( *SectionsValue, P );

        return Brushes;
    }
}
