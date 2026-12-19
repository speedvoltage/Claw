#include "path_editing.h"
#include "entity_helpers.h"
#include "map_window.h"
#include "assets/fgd.h"
#include "core/entity_editing.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace pble
{
    namespace
    {
        constexpr int MAX_BEVEL_SEGMENTS = 128;

        // Peter: Reserve a slot for worldspawn in the original SDK map budget.
        // https://github.com/ValveSoftware/halflife/blob/master/utils/common/bspfile.h#L11-L18
        constexpr int MAX_PATH_MAP_ENTITIES = 1024;

        double Length( Vec3 vecDelta )
        {
            return std::sqrt( Dot( vecDelta, vecDelta ) );
        }

        Vec3 StoredOrigin( Vec3 P )
        {
            return { float( P.dblX ), float( P.dblY ), float( P.dblZ ) };
        }
    }

    PathDraft_t BevelPath( const std::vector<Vec3> &Controls, double dblRadius, int nSegments, double dblTolerance )
    {
        PathDraft_t Draft;
        Draft.strIssue = "Choose a finite radius and three distinct points.";

        if ( Controls.size() != 3 || !std::isfinite( dblRadius ) || dblRadius <= 0 || !std::isfinite( dblTolerance ) || dblTolerance < 0 )
            return Draft;

        const auto A = Controls[0];
        const auto B = Controls[1];
        const auto C = Controls[2];
        const double dblIn = Length( B - A );
        const double dblOut = Length( C - B );

        if ( !std::isfinite( dblIn + dblOut ) || std::min( dblIn, dblOut ) < 1e-6 )
            return Draft;

        const auto U = ( B - A ) * ( 1 / dblIn );
        const auto V = ( C - B ) * ( 1 / dblOut );
        const double dblCos = std::clamp( Dot( U, V ), -1.0, 1.0 );

        if ( std::abs( dblCos ) >= 1 - 1e-10 )
        {
            Draft.strIssue = "A straight line or reversal has no stable bevel plane.";

            return Draft;
        }

        const double dblAngle = std::acos( dblCos );
        const double dblSlope = std::tan( dblAngle * 0.5 );
        const double R = std::min( dblRadius, std::min( dblIn, dblOut ) / dblSlope );
        const double dblDistance = R * dblSlope;
        const double dblEpsilon = 1e-10 * std::max( dblIn, dblOut );
        const auto S = dblIn - dblDistance <= dblEpsilon ? A : B - U * dblDistance;
        const auto E = dblOut - dblDistance <= dblEpsilon ? C : B + V * dblDistance;
        const auto W = ( V - U * dblCos ) * ( 1 / std::sin( dblAngle ) );
        Draft.dblRadius = R;
        Draft.vecHandle = S;

        if ( dblTolerance > 0 )
        {
            const double dblStep = std::min( std::numbers::pi / 12, 4 * std::asin( std::sqrt( std::min( 1.0, dblTolerance / ( 2 * R ) ) ) ) );
            const double dblCount = std::ceil( dblAngle / dblStep - 1e-12 );

            if ( dblCount > MAX_BEVEL_SEGMENTS )
            {
                Draft.strIssue = QStringLiteral( "%1 nodes exceed the 128-segment limit. Increase deviation." ).arg( dblCount + 1 + ( S != A ) + ( E != C ) );

                return Draft;
            }

            nSegments = std::max( 2, int( dblCount ) );
        }

        if ( nSegments < 2 || nSegments > MAX_BEVEL_SEGMENTS )
        {
            Draft.strIssue = "Use 2 to 128 arc segments.";

            return Draft;
        }

        const auto fnSample = [&]( int i, int n )
        {
            if ( !i )
                return S;

            if ( i == n )
                return E;

            const double a = dblAngle * i / n;

            return S + U * ( R * std::sin( a ) ) + W * ( R * ( 1 - std::cos( a ) ) );
        };

        for ( ; nSegments <= MAX_BEVEL_SEGMENTS; ++nSegments )
        {
            Draft.Nodes.clear();
            Draft.nSegments = nSegments;
            Draft.dblDeviation = 2 * R * std::pow( std::sin( dblAngle / ( 4 * nSegments ) ), 2 );

            if ( S != A )
                Draft.Nodes.push_back( A );

            Draft.iMiddle = Draft.Nodes.size() + nSegments / 2;

            for ( int i = 0; i <= nSegments; ++i )
                Draft.Nodes.push_back( fnSample( i, nSegments ) );

            if ( E != C )
                Draft.Nodes.push_back( C );

            if ( !dblTolerance )
                break;

            // Peter: At the tolerance boundary, allow for endpoint drift at RMF precision.
            double dblDrift = 0;

            for ( const auto P : Draft.Nodes )
                dblDrift = std::max( dblDrift, Length( P - StoredOrigin( P ) ) );

            if ( Draft.dblDeviation + dblDrift <= dblTolerance + 1e-10 )
                break;
        }

        if ( nSegments > MAX_BEVEL_SEGMENTS )
        {
            Draft.strIssue = "The requested deviation cannot be guaranteed at RMF precision within 128 segments.";

            return Draft;
        }

        Draft.strIssue.clear();

        for ( int i = 0; i <= 128; ++i )
            Draft.Guide.push_back( fnSample( i, 128 ) );

        return Draft;
    }

    QString ValidatePath( OpenMap_t &Map, const PathDraft_t &Draft, int nExisting, int nExtent )
    {
        if ( !Draft.strIssue.isEmpty() )
            return Draft.strIssue;

        const auto nTotal = Map.Document.Entities().size() + Map.CurrentEntityTargets().LegacyNodes.size() + 1 + Draft.Nodes.size() - nExisting;

        if ( nTotal > MAX_PATH_MAP_ENTITIES )
            return QStringLiteral( "%1 map entities exceed the SDK limit of 1024. Reduce subdivision." ).arg( nTotal );

        std::optional<Vec3> Previous;

        for ( auto P : Draft.Nodes )
        {
            if ( !IsFinite( P ) || std::max( { std::abs( P.dblX ), std::abs( P.dblY ), std::abs( P.dblZ ) } ) > nExtent )
                return "Generated path exceeds the map boundaries.";

            // Peter: RMF point origins use floats. Reject links that would collapse on reload.
            const Vec3 Stored = StoredOrigin( P );

            if ( Previous && Length( Stored - *Previous ) < 1e-5 )
                return "Two path nodes would coincide at map precision.";

            Previous = Stored;
        }

        return {};
    }
}
