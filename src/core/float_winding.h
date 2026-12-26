#pragma once

#include "geometry.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <span>
#include <vector>

namespace claw::binary
{

constexpr double MAX_POSITION_DRIFT = 1.0 / 128;
constexpr double MAX_TEXEL_DRIFT = 1.0 / 32;
constexpr double MAX_ANGLE_DRIFT = 1.0 / 128;

// Peter: A shallow solid can lose thickness even when all its edges
// are long. Flag a relative volume change above one part in 1024.
constexpr double VOLUME_NOTICE = 1.0 / 1024;

using CornerFaces = std::vector<std::vector<std::size_t>>;

inline CornerFaces IncidentFaces( const CBrush &Brush )
{
    CornerFaces ResultValue( Brush.Vertices().size() );

    for ( std::size_t iLoopIndex = 0; iLoopIndex < Brush.Faces().size(); ++iLoopIndex )
        for ( auto iCorner : Brush.Faces()[iLoopIndex].Winding )
            ResultValue[iCorner].push_back( iLoopIndex );

    return ResultValue;
}

inline std::vector<std::size_t> MatchCorners( const CornerFaces &Incident, const CBrush &Rebuilt )
{
    if ( Incident.size() != Rebuilt.Vertices().size() )
        return {};

    const auto Target = IncidentFaces( Rebuilt );
    std::vector<std::size_t> Correspondence;

    for ( const auto &Faces : Incident )
    {
        const auto Found = std::ranges::find( Target, Faces );

        if ( Found == Target.end() )
            return {};

        Correspondence.push_back( std::size_t( Found - Target.begin() ) );
    }

    return Correspondence;
}

inline double MaxComponent( Vec3 vecPoint )
{
    return std::max( { std::abs( vecPoint.dblX ), std::abs( vecPoint.dblY ), std::abs( vecPoint.dblZ ) } );
}

inline double PositionTolerance( const CBrush &Brush )
{
    const double dblScale = std::max( { 1.0, MaxComponent( Brush.Bounds().vecMins ), MaxComponent( Brush.Bounds().vecMaxs ) } );

    return std::min( MAX_POSITION_DRIFT, 8.0 * std::numeric_limits<float>::epsilon() * dblScale );
}

inline double Length( Vec3 vecDirection )
{
    return std::hypot( vecDirection.dblX, vecDirection.dblY, vecDirection.dblZ );
}

inline int CountWindingErrors( const BrushFace_t &Face, std::span<const Vec3> Points, bool bStopAtFirst )
{
    int nErrors = 0;
    auto iPrevious = Face.Winding.back();

    for ( auto iVertex : Face.Winding )
    {
        const auto vecStart = Points[iPrevious];
        const auto vecEdge = Points[iVertex] - vecStart;

        for ( auto iOther : Face.Winding )
            if ( iOther != iPrevious && iOther != iVertex &&
                 !( Dot( Cross( vecEdge, Points[iOther] - vecStart ), Face.Plane.vecNormal ) > 0 ) )
            {
                if ( bStopAtFirst )
                    return 1;

                ++nErrors;
            }

        iPrevious = iVertex;
    }

    return nErrors;
}

inline bool ConvexWinding( const BrushFace_t &Face, std::span<const Vec3> Points )
{
    return CountWindingErrors( Face, Points, true ) == 0;
}

constexpr double MAX_NORMAL_DRIFT = MAX_ANGLE_DRIFT * std::numbers::pi / 180;

inline Vec3 FloatPoint( Vec3 vecP )
{
    const auto fnComponent = []( double dblValue ) -> double
    {
        if ( std::abs( dblValue ) > std::numeric_limits<float>::max() )
            return std::copysign( std::numeric_limits<double>::infinity(), dblValue );

        return static_cast<float>( dblValue );
    };

    return { fnComponent( vecP.dblX ), fnComponent( vecP.dblY ), fnComponent( vecP.dblZ ) };
}

inline double OtherFloat( double dblRounded, double dblExact, bool bTowards = true )
{
    constexpr auto LIMIT = std::numeric_limits<float>::max();
    const bool bUp = ( dblExact > dblRounded ) == bTowards;

    return std::nextafter( static_cast<float>( dblRounded ), bUp ? LIMIT : -LIMIT );
}

inline std::vector<Vec3> RoundedCorners( const CBrush &Brush, double dblSeparation )
{
    const auto &Vertices = Brush.Vertices();
    std::vector<Vec3> Directions( Vertices.size() );
    std::vector<bool> NearEdge( Vertices.size() );

    if ( dblSeparation > 0 )
    {
        const double dblThreshold = 2 * PositionTolerance( Brush );

        for ( const auto &Face : Brush.Faces() )
        {
            for ( std::size_t iLoopIndex = 0; iLoopIndex < Face.Winding.size(); ++iLoopIndex )
            {
                const auto iA = Face.Winding[iLoopIndex];
                const auto iB = Face.Winding[( iLoopIndex + 1 ) % Face.Winding.size()];
                const auto vecEdge = Vertices[iB] - Vertices[iA];
                const auto dblDistance = Length( vecEdge );

                if ( dblDistance < dblThreshold )
                    NearEdge[iA] = true;
                else
                    Directions[iA] = Directions[iA] + vecEdge * ( 1.0 / dblDistance );
            }
        }
    }

    std::vector<Vec3> ResultValue;
    ResultValue.reserve( Vertices.size() );

    for ( std::size_t iLoopIndex = 0; iLoopIndex < Vertices.size(); ++iLoopIndex )
    {
        const double dblSize = Length( Directions[iLoopIndex] );
        const auto vecOffset = NearEdge[iLoopIndex] && dblSize > 0 ? Directions[iLoopIndex] * ( dblSeparation / dblSize ) : Vec3{};
        ResultValue.push_back( FloatPoint( Vertices[iLoopIndex] + vecOffset ) );
    }

    return ResultValue;
}

// Peter: Rounding a shallow bend can put three corners on one line.
// Change at most one coordinate per pass and require fewer failed
// half-space tests across all faces that share the corner.
inline std::vector<Vec3> FitWindingTurns( const CBrush &Brush )
{
    const auto &Exact = Brush.Vertices();

    if ( Exact.size() > 16 )
        return {};

    auto Points = RoundedCorners( Brush, 0 );
    const auto Incident = IncidentFaces( Brush );
    std::vector<int> Errors( Brush.Faces().size() );

    for ( std::size_t iPass = 0; iPass < Points.size(); ++iPass )
    {
        int nTotal = 0;

        for ( std::size_t iFace = 0; iFace < Errors.size(); ++iFace )
        {
            Errors[iFace] = CountWindingErrors( Brush.Faces()[iFace], Points, false );
            nTotal += Errors[iFace];
        }

        if ( !nTotal )
            return {};

        int nBest = 0;
        double dblBestDistance = std::numeric_limits<double>::infinity();
        std::size_t iBest = 0;
        Vec3 vecBest{};

        for ( std::size_t i = 0; i < Points.size(); ++i )
        {
            int nBefore = 0;

            for ( auto iFace : Incident[i] )
                nBefore += Errors[iFace];

            if ( !nBefore )
                continue;

            const auto vecPrevious = Points[i];
            const auto vecNearest = FloatPoint( Exact[i] );

            for ( auto pAxis : { &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ } )
            {
                if ( vecPrevious.*pAxis == Exact[i].*pAxis || vecPrevious.*pAxis != vecNearest.*pAxis )
                    continue;

                Points[i].*pAxis = OtherFloat( vecPrevious.*pAxis, Exact[i].*pAxis );
                int nGain = nBefore;

                for ( auto iFace : Incident[i] )
                    nGain -= CountWindingErrors( Brush.Faces()[iFace], Points, false );

                const double dblDistance = std::abs( Points[i].*pAxis - Exact[i].*pAxis );

                if ( nGain > nBest || ( nGain == nBest && dblDistance < dblBestDistance ) )
                {
                    nBest = nGain;
                    dblBestDistance = dblDistance;
                    iBest = i;
                    vecBest = Points[i];
                }

                Points[i] = vecPrevious;
            }
        }

        if ( !nBest )
            return {};

        Points[iBest] = vecBest;

        if ( nBest == nTotal )
            return Points;
    }

    return {};
}

}
