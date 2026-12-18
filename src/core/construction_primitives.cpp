#include "primitives.h"
#include "brush_vertices.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace pble
{
    std::optional<std::vector<CBrush>> MakeStairs( Bounds_t Bounds, BuildAxis Axis, const StairParameters_t &Settings, bool bCurved,
                                                   bool bRamp, std::string_view strMaterial )
    {
        const auto Span = Bounds.vecMaxs - Bounds.vecMins;
        const double dblU = Axis == BuildAxis::X ? Span.dblY : Span.dblX;
        const double dblV = Axis == BuildAxis::Z ? Span.dblY : Span.dblZ;
        const double dblRise = Axis == BuildAxis::X ? Span.dblX : Axis == BuildAxis::Y ? Span.dblY
                                                                                       : Span.dblZ;
        const int nCount = bRamp && !bCurved ? 1 : Settings.nSteps;
        const double dblTurn = std::abs( Settings.dblTurn );
        const double dblThickness = Settings.dblThickness;

        if ( !IsFinite( Span ) || std::min( { dblU, dblV, dblRise } ) < 0.01 || nCount < 1 || nCount > 128 )
            return {};

        if ( Settings.bOpen && ( !std::isfinite( dblThickness ) || dblThickness < 0.01 || dblThickness >= dblRise || ( !bRamp && dblThickness > dblRise / nCount ) ) )
            return {};

        if ( bCurved )
        {
            if ( !std::isfinite( dblTurn ) || !std::isfinite( Settings.dblStart ) || !std::isfinite( Settings.dblWidth ) ||
                 dblTurn < 1 || dblTurn > 1440 || dblTurn >= 180 * nCount || Settings.dblWidth < 0.01 || 2 * Settings.dblWidth >= std::min( dblU, dblV ) )
                return {};

            if ( dblTurn > 360 && ( !Settings.bOpen || ( dblRise - dblThickness ) * ( 360 / dblTurn - 1.0 / nCount ) <= dblThickness ) )
                return {};
        }

        const auto fnPoint = [&]( int i, bool bOuter, double dblZ )
        {
            const double dblFraction = double( i ) / nCount;
            double dblX = bOuter ? dblU : 0;
            double dblY = dblFraction * dblV;

            if ( bCurved )
            {
                const double dblAngle = ( Settings.dblStart + dblFraction * Settings.dblTurn ) * std::numbers::pi / 180;
                const double dblInset = bOuter ? 0 : Settings.dblWidth;
                dblX = dblU * 0.5 + ( dblU * 0.5 - dblInset ) * std::cos( dblAngle );
                dblY = dblV * 0.5 + ( dblV * 0.5 - dblInset ) * std::sin( dblAngle );
            }

            if ( Axis == BuildAxis::X )
                return Bounds.vecMins + Vec3{ dblZ, dblX, dblY };

            if ( Axis == BuildAxis::Y )
                return Bounds.vecMins + Vec3{ dblX, dblZ, dblY };

            return Bounds.vecMins + Vec3{ dblX, dblY, dblZ };
        };

        std::vector<CBrush> Result;
        const double dblBase = Settings.bOpen && bRamp ? dblThickness : 0;
        const double dblStep = ( dblRise - dblBase ) / nCount;

        for ( int i = 0; i < nCount; ++i )
        {
            const int iStart = Settings.bReverse ? nCount - i : i;
            const int iEnd = Settings.bReverse ? iStart - 1 : iStart + 1;
            const double dblHigh = dblBase + dblStep * ( i + 1 );
            const double dblLow = bRamp ? dblBase + dblStep * i : dblHigh;
            const std::array Top{ fnPoint( iStart, false, dblLow ), fnPoint( iStart, true, dblLow ),
                                  fnPoint( iEnd, true, dblHigh ), fnPoint( iEnd, false, dblHigh ) };
            const auto fnPart = [&]( std::initializer_list<int> Corners )
            {
                std::vector<Vec3> Points;
                Points.reserve( 8 );

                for ( int iCorner : Corners )
                {
                    auto P = Top[iCorner];
                    Points.push_back( P );
                    const double dblDrop = Settings.bOpen ? dblThickness : ( iCorner < 2 ? dblLow : dblHigh );

                    if ( dblDrop == 0 )
                        continue;

                    if ( Axis == BuildAxis::X )
                        P.dblX -= dblDrop;
                    else if ( Axis == BuildAxis::Y )
                        P.dblY -= dblDrop;
                    else
                        P.dblZ -= dblDrop;

                    Points.push_back( P );
                }

                auto Part = ConvexBrushFromPoints( Points, strMaterial );

                if ( !Part )
                    return false;

                Result.push_back( std::move( *Part ) );

                return true;
            };

            // Peter: The inner and outer arcs rise at different slopes. Split along the shared diagonal.
            if ( bRamp && bCurved )
            {
                if ( !fnPart( { 0, 1, 2 } ) || !fnPart( { 0, 2, 3 } ) )
                    return {};
            }
            else if ( !fnPart( { 0, 1, 2, 3 } ) )
                return {};
        }

        return Result;
    }
}
