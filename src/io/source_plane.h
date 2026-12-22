#pragma once

#include "core/map_metadata.h"

#include <cmath>
#include <limits>

namespace claw
{

bool MapWindingMatches( std::span<const Vec3> Points, std::span<const Vec3> Vertices, const BrushFace_t &Face,
                        double dblTolerance );

inline std::optional<Plane_t> MapFacePlane( const std::array<Vec3, 3> &Points )
{
    const auto vecNormal = Cross( Points[2] - Points[0], Points[1] - Points[0] );
    const double dblDistance = Dot( vecNormal, Points[0] );

    if ( !IsFinite( vecNormal ) || vecNormal == Vec3{} || !std::isfinite( dblDistance ) )
        return {};

    return Plane_t{ vecNormal, dblDistance };
}

inline bool SourcePlaneMatches( const std::array<Vec3, 3> &Points, const Plane_t &Face )
{
    const auto Plane = MapFacePlane( Points );
    const auto Unit = Plane ? Plane->Unit() : std::nullopt;

    return Unit && ( *Unit == Face || ( Unit->vecNormal * -1 == Face.vecNormal && -Unit->dblDistance == Face.dblDistance ) );
}

inline bool ContainsBrush( const MapSourceFace_t &SourceValue, const CBrush &Brush )
{
    const auto Plane = MapFacePlane( SourceValue.Points );

    if ( !Plane )
        return false;

    const auto Unit = Plane->Unit();

    if ( !Unit )
        return false;

    for ( const auto vecPoint : Brush.Vertices() )
    {
        const auto vecN = Unit->vecNormal;
        const double dblMagnitude = std::abs( vecN.dblX * vecPoint.dblX ) + std::abs( vecN.dblY * vecPoint.dblY ) + std::abs( vecN.dblZ * vecPoint.dblZ ) + std::abs( Unit->dblDistance );

        if ( Dot( vecN, vecPoint ) - Unit->dblDistance > 32 * std::numeric_limits<double>::epsilon() * dblMagnitude )
            return false;
    }

    return true;
}

}
