#include "patch_radiosity.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <map>
#include <numbers>
#include <thread>

namespace claw
{
    namespace
    {
        std::vector<Vec3> Clip( const std::vector<Vec3> &PolygonValue, Vec3 vecAxis, double dblEdge )
        {
            std::vector<Vec3> ResultValue;

            if ( PolygonValue.empty() )
                return ResultValue;

            auto vecA = PolygonValue.back();
            double dblDa = Dot( vecA, vecAxis ) - dblEdge;

            for ( const auto vecB : PolygonValue )
            {
                const double dblDb = Dot( vecB, vecAxis ) - dblEdge;

                if ( ( dblDa < 0 ) != ( dblDb < 0 ) )
                    ResultValue.push_back( vecA + ( vecB - vecA ) * ( dblDa / ( dblDa - dblDb ) ) );

                if ( dblDb >= 0 )
                    ResultValue.push_back( vecB );

                vecA = vecB;
                dblDa = dblDb;
            }

            return ResultValue;
        }

        double Peak( Vec3 vecA )
        {
            return std::max( { vecA.dblX, vecA.dblY, vecA.dblZ } );
        }

        Vec3 Product( Vec3 vecA, Vec3 vecB )
        {
            return { vecA.dblX * vecB.dblX, vecA.dblY * vecB.dblY, vecA.dblZ * vecB.dblZ };
        }

        using Polygon = std::vector<Vec3>;

        std::vector<Polygon> ExposedPolygons( Polygon PolygonValue, Vec3 vecNormal, std::span<const CBrush *const> Neighbors,
                                              const std::atomic_bool &Canceled )
        {
            std::vector<Polygon> Regions{ std::move( PolygonValue ) };

            for ( const CBrush *pNeighbor : Neighbors )
            {
                const auto vecSize = pNeighbor->Bounds().vecMaxs - pNeighbor->Bounds().vecMins;
                std::vector<Plane_t> Planes;

                for ( const auto &Cut : pNeighbor->Faces() )
                    Planes.push_back( Cut.Plane );

                const auto fnSpan = [vecSize]( const Plane_t &Plane )
                {
                    const auto vecN = Plane.vecNormal;

                    return std::abs( vecN.dblX ) * vecSize.dblX + std::abs( vecN.dblY ) * vecSize.dblY + std::abs( vecN.dblZ ) * vecSize.dblZ;
                };

                std::ranges::stable_sort( Planes, std::greater{}, fnSpan );
                std::vector<Polygon> Next;

                for ( auto &Region : Regions )
                {
                    if ( Canceled )
                        return {};

                    Polygon Covered = Region;
                    const auto iFirstPiece = Next.size();

                    for ( const auto &Plane : Planes )
                    {
                        const auto dblEdge = Plane.dblDistance - Dot( vecNormal, Plane.vecNormal ) * 0.125;
                        const auto fnSignedDistance = [&]( Vec3 vecP )
                        {
                            return Dot( vecP, Plane.vecNormal ) - dblEdge;
                        };

                        const auto [Low, High] = std::ranges::minmax_element( Covered, {}, fnSignedDistance );

                        if ( fnSignedDistance( *Low ) >= -1e-7 )
                        {
                            Covered.clear();

                            break;
                        }

                        if ( fnSignedDistance( *High ) <= 1e-7 )
                            continue;

                        auto Outside = Clip( Covered, Plane.vecNormal, dblEdge );

                        if ( Outside.size() >= 3 )
                            Next.push_back( std::move( Outside ) );

                        Covered = Clip( Covered, Plane.vecNormal * -1, -dblEdge );

                        if ( Covered.size() < 3 )
                        {
                            Covered.clear();

                            break;
                        }
                    }

                    if ( Covered.empty() )
                    {
                        Next.resize( iFirstPiece );
                        Next.push_back( std::move( Region ) );
                    }
                }

                Regions = std::move( Next );
            }

            return Regions;
        }

        void SplitTextureSpan( std::vector<Polygon> &Regions, Vec3 vecAxis, const std::atomic_bool &Canceled )
        {
            std::vector<Polygon> Divided;

            for ( auto &Region : Regions )
            {
                if ( Canceled )
                    return;

                const auto fnCoordinate = [vecAxis]( Vec3 vecP )
                {
                    return Dot( vecP, vecAxis );
                };

                const auto [Lo, Hi] = std::ranges::minmax_element( Region, {}, fnCoordinate );
                const auto dblStart = fnCoordinate( *Lo );
                const auto dblEnd = fnCoordinate( *Hi );
                const auto dblStep = 224.0 * std::max( 1.0, std::ceil( ( dblEnd - dblStart ) / ( 224.0 * 64 ) ) );

                for ( int iCut = 1; iCut < 64 && dblEnd - ( dblStart + iCut * dblStep ) > 16; ++iCut )
                {
                    const double dblEdge = dblStart + iCut * dblStep;
                    auto Front = Clip( Region, vecAxis * -1, -dblEdge );

                    if ( Front.size() >= 3 )
                        Divided.push_back( std::move( Front ) );

                    Region = Clip( Region, vecAxis, dblEdge );

                    if ( Region.size() < 3 )
                        break;
                }

                if ( Region.size() >= 3 )
                    Divided.push_back( std::move( Region ) );
            }

            Regions = std::move( Divided );
        }

        LightPatchGrid_t PatchGrid( Polygon PolygonValue, const BrushFace_t &Face, double dblSpacing, const AddLightPatch &fnAddPatch,
                                    const std::atomic_bool &Canceled, bool bBisect, bool bModern = false )
        {
            LightPatchGrid_t Grid;
            const auto vecNormal = Face.Plane.vecNormal;
            const auto vecTangent = Cross( std::abs( vecNormal.dblZ ) > 0.9 ? Vec3{ 0, 1, 0 } : Vec3{ 0, 0, 1 }, vecNormal );
            Grid.vecU = vecTangent * ( 1 / std::sqrt( Dot( vecTangent, vecTangent ) ) );
            Grid.vecV = Cross( vecNormal, Grid.vecU );

            if ( bModern )
            {
                const auto fnAxis = [&]( Vec3 vecTexture )
                {
                    const auto vecProjected = vecTexture - vecNormal * Dot( vecTexture, vecNormal );

                    return vecProjected * ( 1 / std::sqrt( Dot( vecProjected, vecProjected ) ) );
                };

                Grid.vecU = fnAxis( Face.Texture.vecUAxis );
                Grid.vecV = fnAxis( Face.Texture.vecVAxis );
            }

            const auto vecFirst = PolygonValue.front();
            Grid.vecMins = { Dot( vecFirst, Grid.vecU ), Dot( vecFirst, Grid.vecV ) };
            Vec2_t vecMaxs = Grid.vecMins;
            LuxelBounds_t Luxels{ Face.Texture.Texels( vecFirst ), Face.Texture.Texels( vecFirst ) };

            for ( const auto vecP : PolygonValue )
            {
                const Vec2_t vecUV{ Dot( vecP, Grid.vecU ), Dot( vecP, Grid.vecV ) };
                Grid.vecMins = { std::min( Grid.vecMins.dblX, vecUV.dblX ), std::min( Grid.vecMins.dblY, vecUV.dblY ) };
                vecMaxs = { std::max( vecMaxs.dblX, vecUV.dblX ), std::max( vecMaxs.dblY, vecUV.dblY ) };
                const auto vecTexel = Face.Texture.Texels( vecP );
                Luxels.vecMins = { std::min( Luxels.vecMins.dblX, vecTexel.dblX ), std::min( Luxels.vecMins.dblY, vecTexel.dblY ) };
                Luxels.vecMaxs = { std::max( Luxels.vecMaxs.dblX, vecTexel.dblX ), std::max( Luxels.vecMaxs.dblY, vecTexel.dblY ) };
            }

            Luxels.vecMins = { 16 * std::floor( Luxels.vecMins.dblX / 16 ), 16 * std::floor( Luxels.vecMins.dblY / 16 ) };
            Luxels.vecMaxs = { 16 * std::ceil( Luxels.vecMaxs.dblX / 16 ), 16 * std::ceil( Luxels.vecMaxs.dblY / 16 ) };
            const auto fnCount = [&]( double dblSpan )
            {
                return int( std::clamp( std::ceil( ( dblSpan - ( bModern ? 1.2 : 0.0 ) ) / dblSpacing ), 1.0, 64.0 ) );
            };

            Grid.nWidth = fnCount( vecMaxs.dblX - Grid.vecMins.dblX );
            Grid.nHeight = fnCount( vecMaxs.dblY - Grid.vecMins.dblY );

            if ( bBisect )
            {
                Grid.nWidth = int( std::bit_ceil( unsigned( Grid.nWidth ) ) );
                Grid.nHeight = int( std::bit_ceil( unsigned( Grid.nHeight ) ) );
            }

            Grid.vecCell = { std::max( 1e-8, ( vecMaxs.dblX - Grid.vecMins.dblX ) / Grid.nWidth ), std::max( 1e-8, ( vecMaxs.dblY - Grid.vecMins.dblY ) / Grid.nHeight ) };

            if ( bModern )
            {
                Grid.vecCell = { std::max( dblSpacing, Grid.vecCell.dblX ), std::max( dblSpacing, Grid.vecCell.dblY ) };
                Grid.vecMins = { ( Grid.vecMins.dblX + vecMaxs.dblX - Grid.nWidth * Grid.vecCell.dblX ) * 0.5, ( Grid.vecMins.dblY + vecMaxs.dblY - Grid.nHeight * Grid.vecCell.dblY ) * 0.5 };
            }

            Grid.Patches.assign( Grid.nWidth * Grid.nHeight, -1 );

            for ( int iY = 0; iY < Grid.nHeight; ++iY )
            {
                if ( Canceled )
                    return {};

                const double dblT = Grid.vecMins.dblY + Grid.vecCell.dblY * iY;
                const auto Strip = Clip( Clip( PolygonValue, Grid.vecV, dblT ), Grid.vecV * -1, -( dblT + Grid.vecCell.dblY ) );

                if ( Strip.size() < 3 )
                    continue;

                for ( int iX = 0; iX < Grid.nWidth; ++iX )
                {
                    const double dblS = Grid.vecMins.dblX + Grid.vecCell.dblX * iX;
                    const auto Part = Clip( Clip( Strip, Grid.vecU, dblS ), Grid.vecU * -1, -( dblS + Grid.vecCell.dblX ) );

                    if ( Part.size() < 3 )
                        continue;

                    Vec3 vecCentroid;
                    double dblArea{};

                    for ( size_t iInnerIndex = 2; iInnerIndex < Part.size(); ++iInnerIndex )
                    {
                        const double dblTriangle = std::abs( Dot( vecNormal, Cross( Part[iInnerIndex - 1] - Part[0], Part[iInnerIndex] - Part[0] ) ) ) * 0.5;
                        vecCentroid = vecCentroid + ( Part[0] + Part[iInnerIndex - 1] + Part[iInnerIndex] ) * ( dblTriangle / 3 );
                        dblArea += dblTriangle;
                    }

                    if ( dblArea > 0.01 )
                        Grid.Patches[iY * Grid.nWidth + iX] = fnAddPatch( vecCentroid * ( 1 / dblArea ), dblArea, Part, Luxels );
                }
            }

            Grid.Boundary = std::move( PolygonValue );

            return Grid;
        }
    }

    PatchFace_t SplitLightFace( const CBrush &Brush, const BrushFace_t &Face, double dblSpacing, const AddLightPatch &fnAddPatch,
                                const std::atomic_bool &Canceled, bool bStock, std::span<const CBrush *const> Neighbors, bool bModern )
    {
        Polygon PolygonValue;

        for ( const auto iIndex : Face.Winding )
            PolygonValue.push_back( Brush.Vertices()[iIndex] );

        PatchFace_t ResultValue;

        if ( PolygonValue.size() < 3 || Canceled )
            return ResultValue;

        if ( !bStock && !bModern )
        {
            ResultValue.Regions.push_back( PatchGrid( std::move( PolygonValue ), Face, dblSpacing, fnAddPatch, Canceled, false ) );

            return ResultValue;
        }

        auto Regions = ExposedPolygons( std::move( PolygonValue ), Face.Plane.vecNormal, Neighbors, Canceled );
        SplitTextureSpan( Regions, Face.Texture.vecUAxis * ( 1 / Face.Texture.vecScale.dblX ), Canceled );
        SplitTextureSpan( Regions, Face.Texture.vecVAxis * ( 1 / Face.Texture.vecScale.dblY ), Canceled );

        for ( auto &Region : Regions )
            ResultValue.Regions.push_back( PatchGrid( std::move( Region ), Face, dblSpacing, fnAddPatch, Canceled, bStock, bModern ) );

        return ResultValue;
    }

    RadiatingPolygon_t::RadiatingPolygon_t( const std::vector<Vec3> &PolygonValue, Vec3 vecCentroid, Vec3 vecFaceNormal, double dblPatchArea, bool bNearField )
        : Vertices( PolygonValue ), vecCenter( vecCentroid ), vecNormal( vecFaceNormal ), dblArea( dblPatchArea )
    {
        if ( bNearField )
        {
            double dblRadiusSquared{};

            for ( const auto vecP : Vertices )
                dblRadiusSquared = std::max( dblRadiusSquared, Dot( vecP - vecCenter, vecP - vecCenter ) );

            dblRange = 4 * std::sqrt( std::min( dblRadiusSquared, 80 * dblArea ) );
        }
    }

    double RadiatingPolygon_t::ProjectedArea( Vec3 vecReceiver, Vec3 vecReceiverNormal, double dblRangeScale ) const
    {
        const auto vecDelta = vecCenter - vecReceiver;
        const auto dblDistanceSquared = Dot( vecDelta, vecDelta );
        const auto dblDistance = std::sqrt( dblDistanceSquared );
        const auto dblFacing = -Dot( vecDelta, vecNormal );

        if ( dblDistance < 1e-6 || dblFacing < 0.01 )
            return 0;

        if ( vecReceiverNormal == Vec3{} )
            vecReceiverNormal = vecDelta * ( 1 / dblDistance );

        const auto dblCosine = Dot( vecDelta, vecReceiverNormal );
        const auto dblPoint = std::clamp( dblArea * dblCosine * dblFacing / ( dblDistanceSquared * dblDistanceSquared ), 0.0, dblRangeScale > 1 ? 0.4 : 0.8 );
        const auto dblReach = dblRange * dblRangeScale;

        if ( dblDistance >= dblReach )
            return dblPoint;

        const auto fnHorizon = [&]( Vec3 vecP )
        {
            return Dot( vecP - vecReceiver, vecReceiverNormal );
        };

        std::span<const Vec3> Contour = Vertices;
        std::vector<Vec3> Clipped;

        if ( std::ranges::any_of( Vertices, [&]( Vec3 vecP )
                                  {
                                      return fnHorizon( vecP ) < 0;
                                  } ) )
        {
            Clipped = Clip( Vertices, vecReceiverNormal, Dot( vecReceiverNormal, vecReceiver ) );
            Contour = Clipped;
        }

        if ( Contour.size() < 3 )
            return 0;

        auto vecA = Contour.back() - vecReceiver;
        double dblProjected{};

        for ( const auto vecVertex : Contour )
        {
            const auto vecB = vecVertex - vecReceiver;
            const auto vecAxis = Cross( vecA, vecB );
            const auto dblSine = std::sqrt( Dot( vecAxis, vecAxis ) );

            if ( dblSine > 1e-10 )
                dblProjected += Dot( vecReceiverNormal, vecAxis ) * ( std::atan2( dblSine, Dot( vecA, vecB ) ) / dblSine );

            vecA = vecB;
        }

        return std::lerp( 0.5 * std::abs( dblProjected ), dblPoint, std::clamp( 2 * dblDistance / dblReach - 1, 0., 1. ) );
    }

    double LightPatchGrid_t::DistanceSquared( Vec3 vecPoint ) const
    {
        double dblNearest = std::numeric_limits<double>::infinity();
        bool bPositive = false;
        bool bNegative = false;
        const auto vecNormal = Cross( vecU, vecV );

        for ( size_t iLoopIndex = 0; iLoopIndex < Boundary.size(); ++iLoopIndex )
        {
            const auto vecStart = Boundary[iLoopIndex];
            const auto vecEdge = Boundary[( iLoopIndex + 1 ) % Boundary.size()] - vecStart;
            const double dblSide = Dot( Cross( vecEdge, vecPoint - vecStart ), vecNormal );
            bPositive |= dblSide > 1e-6;
            bNegative |= dblSide < -1e-6;
            const auto vecDelta = vecPoint - vecStart - vecEdge * std::clamp( Dot( vecPoint - vecStart, vecEdge ) / std::max( 1e-12, Dot( vecEdge, vecEdge ) ), 0., 1. );
            dblNearest = std::min( dblNearest, Dot( vecDelta, vecDelta ) );
        }

        return bPositive && bNegative ? dblNearest : 0.;
    }

    void PatchFace_t::ConnectPatches( std::span<const LightPatch_t> Mesh )
    {
        std::map<double, std::vector<std::pair<double, int>>> Nodes;

        for ( const auto &Region : Regions )
            for ( const auto iIndex : Region.Patches )
            {
                if ( iIndex < 0 )
                    continue;

                const auto vecP = Mesh[iIndex].vecCenter;
                const auto dblU = std::round( Dot( vecP, Region.vecU ) * 1e5 ) * 1e-5;
                Nodes[dblU].emplace_back( Dot( vecP, Region.vecV ), iIndex );
            }

        for ( auto &[dblU, Rows] : Nodes )
        {
            std::ranges::sort( Rows );
            Columns.push_back( { dblU, std::move( Rows ) } );
        }
    }

    Vec3 PatchFace_t::Indirect( Vec3 vecPoint, const std::vector<LightPatch_t> &Mesh ) const
    {
        if ( Regions.empty() )
            return {};

        if ( !Columns.empty() )
        {
            const auto dblU = Dot( vecPoint, Regions.front().vecU );
            const auto dblV = Dot( vecPoint, Regions.front().vecV );
            const auto fnMix = []( Vec3 vecA, Vec3 vecB, double dblT )
            {
                return vecA + ( vecB - vecA ) * dblT;
            };

            const auto fnAlongV = [&]( const Column_t &Col )
            {
                const auto Upper = std::ranges::lower_bound( Col.Rows, dblV, {}, &std::pair<double, int>::first );

                if ( Upper == Col.Rows.end() )
                    return Mesh[Col.Rows.back().second].vecIndirect;

                if ( Upper == Col.Rows.begin() )
                    return Mesh[Upper->second].vecIndirect;

                const auto Lower = std::prev( Upper );

                return fnMix( Mesh[Lower->second].vecIndirect, Mesh[Upper->second].vecIndirect, ( dblV - Lower->first ) / ( Upper->first - Lower->first ) );
            };

            const auto Upper = std::ranges::lower_bound( Columns, dblU, {}, &Column_t::dblU );

            if ( Upper == Columns.end() )
                return fnAlongV( Columns.back() );

            if ( Upper == Columns.begin() )
                return fnAlongV( *Upper );

            const auto Lower = std::prev( Upper );

            return fnMix( fnAlongV( *Lower ), fnAlongV( *Upper ), ( dblU - Lower->dblU ) / ( Upper->dblU - Lower->dblU ) );
        }

        if ( Regions.size() == 1 )
            return Regions.front().Indirect( vecPoint, Mesh );

        const LightPatchGrid_t *pSelected = &Regions.front();
        double dblNearest = std::numeric_limits<double>::infinity();

        for ( const auto &Region : Regions )
        {
            const auto dblDistance = Region.DistanceSquared( vecPoint );

            if ( dblDistance < dblNearest )
            {
                dblNearest = dblDistance;
                pSelected = &Region;
            }

            if ( dblDistance == 0 )
                break;
        }

        return pSelected->Indirect( vecPoint, Mesh );
    }

    Vec3 LightPatchGrid_t::Indirect( Vec3 vecPoint, const std::vector<LightPatch_t> &Mesh ) const
    {
        if ( Patches.empty() )
            return {};

        const double dblS = std::clamp( ( Dot( vecPoint, vecU ) - vecMins.dblX ) / vecCell.dblX - 0.5, 0.0, double( nWidth - 1 ) );
        const double dblT = std::clamp( ( Dot( vecPoint, vecV ) - vecMins.dblY ) / vecCell.dblY - 0.5, 0.0, double( nHeight - 1 ) );
        Vec3 vecColor;
        double dblWeights{};

        for ( int iRow = 0; iRow <= 1; ++iRow )
            for ( int iCol = 0; iCol <= 1; ++iCol )
            {
                const int iX = std::min( int( dblS ) + iCol, nWidth - 1 );
                const int iY = std::min( int( dblT ) + iRow, nHeight - 1 );
                const auto iPatch = Patches[iY * nWidth + iX];

                if ( iPatch < 0 )
                    continue;

                const double dblW = ( iRow ? dblT - int( dblT ) : 1 - ( dblT - int( dblT ) ) ) * ( iCol ? dblS - int( dblS ) : 1 - ( dblS - int( dblS ) ) );
                vecColor = vecColor + Mesh[iPatch].vecIndirect * dblW;
                dblWeights += dblW;
            }

        return dblWeights > 1e-8 ? vecColor * ( 1 / dblWeights ) : Vec3{};
    }

    void BounceLight( std::vector<LightPatch_t> &Patches, int iBounces, const std::function<bool( Vec3, Vec3 )> &fnVisible,
                      const std::atomic_bool &Canceled, bool bStockTransfers )
    {
        struct Transfer_t
        {
            int iTarget;
            float flWeight;
        };

        struct Links_t
        {
            bool bReady{};
            std::vector<Transfer_t> Recipients;
        };

        std::vector<Links_t> Transfers( Patches.size() );
        std::vector<Vec3> Outgoing;
        std::vector<Vec3> Received( Patches.size() );
        Outgoing.reserve( Patches.size() );

        for ( const auto &Patch : Patches )
            Outgoing.push_back( bStockTransfers ? Patch.vecDirect : Product( Patch.vecDirect, Patch.vecReflectance ) );

        constexpr size_t CACHE_LIMIT = 2000000;
        size_t iCached = 0;
        const auto fnBuildRow = [&]( size_t iLoopIndex )
        {
            auto &Links = Transfers[iLoopIndex];

            if ( Links.bReady )
                return;

            const auto &From = Patches[iLoopIndex];
            double dblTotal{};

            for ( size_t iInnerIndex = 0; iInnerIndex < Patches.size(); ++iInnerIndex )
            {
                if ( ( iInnerIndex & 255 ) == 0 && Canceled.load( std::memory_order_relaxed ) )
                    return;

                const auto &To = Patches[iInnerIndex];
                const auto vecDelta = To.vecCenter - From.vecCenter;
                const double dblA = Dot( From.vecNormal, vecDelta );
                const double dblB = -Dot( To.vecNormal, vecDelta );

                if ( dblA <= 0 || dblB <= 0 )
                    continue;

                const double dblD2 = Dot( vecDelta, vecDelta );
                const double dblFactor = bStockTransfers ? std::min( dblA * dblB / ( dblD2 * dblD2 ), 0.4 / To.dblArea ) : dblA * dblB / ( dblD2 * ( std::numbers::pi * dblD2 + 0.25 * std::min( From.dblArea, To.dblArea ) ) );
                const double dblReceive = From.Emitter ? From.Emitter->ProjectedArea( To.vecCenter, To.vecNormal ) / std::numbers::pi : std::min( 1.0, From.dblArea * dblFactor );

                if ( dblReceive < 0.00003 || !fnVisible( From.vecCenter, To.vecCenter ) )
                    continue;

                Links.Recipients.push_back( { int( iInnerIndex ), float( dblReceive ) } );
                dblTotal += dblReceive * To.dblArea / From.dblArea;
            }

            if ( !From.Emitter && ( ( bStockTransfers && dblTotal > 0 ) || dblTotal > 1 ) )
            {
                const float flScale = float( ( bStockTransfers ? 0.5 : 1.0 ) / dblTotal );

                for ( auto &Link : Links.Recipients )
                    Link.flWeight *= flScale;
            }
        };

        const auto iMaxWorkers = std::clamp( std::thread::hardware_concurrency() / 2, 1u, 6u );
        std::vector<size_t> Emitters;
        Emitters.reserve( Patches.size() );

        for ( int iBounce = 0; iBounce < iBounces; ++iBounce )
        {
            Emitters.clear();

            for ( size_t iLoopIndex = 0; iLoopIndex < Patches.size(); ++iLoopIndex )
                if ( Peak( Outgoing[iLoopIndex] ) >= 0.00002 )
                    Emitters.push_back( iLoopIndex );

            if ( Emitters.empty() || Canceled )
                break;

            constexpr size_t BATCH_SIZE = 128;

            for ( size_t iFirst = 0; iFirst < Emitters.size(); iFirst += BATCH_SIZE )
            {
                const auto iLast = std::min( iFirst + BATCH_SIZE, Emitters.size() );
                std::vector<size_t> Missing;

                for ( auto iThirdIndex = iFirst; iThirdIndex < iLast; ++iThirdIndex )
                    if ( !Transfers[Emitters[iThirdIndex]].bReady )
                        Missing.push_back( Emitters[iThirdIndex] );

                std::atomic_size_t Next{};
                const auto fnRun = [&]
                {
                    while ( !Canceled.load( std::memory_order_relaxed ) )
                    {
                        const auto iThirdIndex = Next.fetch_add( 1, std::memory_order_relaxed );

                        if ( iThirdIndex >= Missing.size() )
                            return;

                        fnBuildRow( Missing[iThirdIndex] );
                    }
                };

                const auto iWorkers = std::min( iMaxWorkers, unsigned( ( Missing.size() + 7 ) / 8 ) );

                if ( iWorkers )
                {
                    std::vector<std::jthread> Threads;

                    for ( unsigned iLoopIndex = 1; iLoopIndex < iWorkers; ++iLoopIndex )
                        Threads.emplace_back( fnRun );

                    fnRun();
                }

                if ( Canceled )
                    return;

                for ( auto iThirdIndex = iFirst; iThirdIndex < iLast; ++iThirdIndex )
                {
                    const auto iLoopIndex = Emitters[iThirdIndex];
                    auto &Links = Transfers[iLoopIndex];

                    for ( const auto &Link : Links.Recipients )
                        Received[Link.iTarget] = Received[Link.iTarget] + Outgoing[iLoopIndex] * Link.flWeight;

                    if ( !Links.bReady )
                    {
                        if ( iCached + Links.Recipients.size() <= CACHE_LIMIT )
                        {
                            iCached += Links.Recipients.size();
                            Links.bReady = true;
                        }
                        else
                        {
                            std::vector<Transfer_t>{}.swap( Links.Recipients );
                        }
                    }
                }
            }

            for ( size_t iInnerIndex = 0; iInnerIndex < Patches.size(); ++iInnerIndex )
            {
                Patches[iInnerIndex].vecIndirect = Patches[iInnerIndex].vecIndirect + Received[iInnerIndex];
                Outgoing[iInnerIndex] = bStockTransfers ? Received[iInnerIndex] : Product( Received[iInnerIndex], Patches[iInnerIndex].vecReflectance );
                Received[iInnerIndex] = {};
            }
        }
    }
}
