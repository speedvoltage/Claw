#pragma once

#include "map_file.h"
#include "core/float_winding.h"

#include <algorithm>
#include <format>
#include <tuple>
#include <vector>

namespace claw::binary
{

// Peter: Two individually valid brushes can close an opening when both
// walls round to the same plane. Index opposite supports of the immutable
// snapshot and compare the actual decoded faces before replacing a file.
class COpeningCheck
{
    struct Wall_t
    {
        const CBrush *pBrush;
        const BrushFace_t *pFace;
        double dblInner;
        bool bSameNormal;
    };

    static auto Key( Plane_t Plane )
    {
        const auto n = Plane.vecNormal;

        return std::tuple{ n.dblX, n.dblY, n.dblZ, Plane.dblDistance };
    }

    // Peter: The normals are opposite. Project along the common normal,
    // checking the inward half-plane at every edge of both polygons.
    static bool Separated( const Wall_t &A, const Wall_t &B )
    {
        const auto &Points = A.pBrush->Vertices();
        const auto &Other = B.pBrush->Vertices();
        auto iPrevious = A.pFace->Winding.back();

        for ( auto iVertex : A.pFace->Winding )
        {
            const auto vecFrom = Points[iPrevious];
            const auto vecIn = Cross( A.pFace->Plane.vecNormal, Points[iVertex] - vecFrom );

            if ( std::ranges::none_of( B.pFace->Winding, [&]( auto i )
                                       {
                                           return Dot( vecIn, Other[i] - vecFrom ) > 0;
                                       } ) )
                return true;

            iPrevious = iVertex;
        }

        return false;
    }

    static bool HasClearance( const Wall_t &A, const Wall_t &B )
    {
        const auto fnOuter = []( const Wall_t &Wall )
        {
            double dblMax = -std::numeric_limits<double>::max();

            for ( auto i : Wall.pFace->Winding )
                dblMax = std::max( dblMax, Dot( Wall.pFace->Plane.vecNormal, Wall.pBrush->Vertices()[i] ) );

            return dblMax;
        };

        // Peter: Each support includes a three-component dot product and
        // a reconstructed plane. Bound double roundoff here, independently
        // of the much larger float spacing used by the output format.
        const auto fnScale = []( const Wall_t &Wall )
        {
            const auto &Bounds = Wall.pBrush->Bounds();
            const auto n = Wall.pFace->Plane.vecNormal;
            const auto a = Bounds.vecMins;
            const auto b = Bounds.vecMaxs;

            return std::abs( n.dblX ) * std::max( std::abs( a.dblX ), std::abs( b.dblX ) ) +
                   std::abs( n.dblY ) * std::max( std::abs( a.dblY ), std::abs( b.dblY ) ) +
                   std::abs( n.dblZ ) * std::max( std::abs( a.dblZ ), std::abs( b.dblZ ) );
        };

        const double dblScale = std::max( { fnScale( A ), fnScale( B ), std::abs( A.pFace->Plane.dblDistance ), std::abs( B.pFace->Plane.dblDistance ) } );
        const double dblNoise = 16 * std::numeric_limits<double>::epsilon() * dblScale;
        const double dblGap = -A.pFace->Plane.dblDistance - B.pFace->Plane.dblDistance;

        return dblGap > dblNoise && -fnOuter( A ) - fnOuter( B ) > dblNoise;
    }

public:
    void Record( const CBrush &Original, const CBrush &Rebuilt )
    {
        const double dblChange = ( Rebuilt.Volume() - Original.Volume() ) / Original.Volume();

        if ( std::abs( dblChange ) > std::abs( m_dblVolumeChange ) )
        {
            m_dblVolumeChange = dblChange;
            m_vecVolumePoint = Original.Bounds().vecMins;
        }

        std::vector<std::size_t> Corners;

        for ( std::size_t i = 0; i < Original.Faces().size(); ++i )
        {
            const auto &Face = Original.Faces()[i];
            // Peter: The position budget of two corners can exceed
            // the entire length of a small edge. Report the measured
            // change even when both corners pass the format checks.
            auto iPrevious = Face.Winding.back();

            for ( auto iVertex : Face.Winding )
            {
                const auto vecFrom = Original.Vertices()[iPrevious];
                const auto vecEdge = Original.Vertices()[iVertex] - vecFrom;
                constexpr double LIMIT = 2 * MAX_POSITION_DRIFT;

                if ( iVertex > iPrevious && Dot( vecEdge, vecEdge ) <= 3 * LIMIT * LIMIT )
                {
                    if ( Corners.empty() )
                        Corners = MatchCorners( IncidentFaces( Original ), Rebuilt );

                    if ( !Corners.empty() )
                    {
                        const auto vecA = Rebuilt.Vertices()[Corners[iPrevious]];
                        const auto vecB = Rebuilt.Vertices()[Corners[iVertex]];
                        ObserveEdge( vecFrom, vecEdge, vecA, vecB );
                    }
                }

                iPrevious = iVertex;
            }

            const auto n = Face.Plane.vecNormal;
            double dblMin = std::numeric_limits<double>::max();

            for ( auto j : Rebuilt.Faces()[i].Winding )
                dblMin = std::min( dblMin, Dot( n, Rebuilt.Vertices()[j] ) );

            auto &Walls = Key( Face.Plane ) < Key( {} ) ? m_Negative : m_Positive;
            Walls.push_back( { &Original, &Face, dblMin, Rebuilt.Faces()[i].Plane.vecNormal == n } );
        }
    }

    bool HasMovedEdge() const
    {
        return m_dblMovement > 0;
    }

    std::string Check( std::string &strNotice )
    {
        const auto fnKey = []( const Wall_t &Wall )
        {
            return Key( Wall.pFace->Plane );
        };

        std::ranges::sort( m_Positive, {}, fnKey );
        auto nWork = MAX_MAP_PLANE_WORK;

        for ( const auto &A : m_Negative )
        {
            const auto &Plane = A.pFace->Plane;
            const auto n = Plane.vecNormal * -1;
            // Peter: Each coordinate may move by the binary position
            // budget. The maximum combined motion along a unit normal
            // is twice sqrt(3) times that budget.
            const auto Upper = Key( { n, -Plane.dblDistance } );
            const auto Lower = Key( { n, -Plane.dblDistance - 4 * MAX_POSITION_DRIFT } );
            auto It = std::ranges::lower_bound( m_Positive, Lower, {}, fnKey );

            for ( ; It != m_Positive.end() && fnKey( *It ) < Upper; ++It )
            {
                const auto &B = *It;

                if ( nWork == 0 )
                    return "Opening comparison budget exceeded.";

                --nWork;

                if ( A.dblInner + B.dblInner < 0 )
                    continue;

                const auto nTests = 2 * A.pFace->Winding.size() * B.pFace->Winding.size();

                if ( nTests > nWork )
                    return "Opening comparison budget exceeded.";

                nWork -= nTests;

                if ( !HasClearance( A, B ) || Separated( A, B ) || Separated( B, A ) )
                    continue;

                const auto p = A.pBrush->Vertices()[A.pFace->Winding.front()];
                const double dblGap = -Plane.dblDistance - B.pFace->Plane.dblDistance;

                // Peter: An oblique seam may move in either direction when
                // its normal changes. Report the risk separately from a
                // complete closure of two previously separated loops.
                if ( !A.bSameNormal || !B.bSameNormal )
                {
                    if ( strNotice.empty() )
                        strNotice = std::format( "Float32 rounding may close a {:.8g}-unit seam near ({:.8g}, {:.8g}, {:.8g}). Check the opening or save an editable MAP.",
                                                 dblGap, p.dblX, p.dblY, p.dblZ );

                    continue;
                }

                return std::format( "Float32 rounding closes a {:.8g}-unit opening near ({:.8g}, {:.8g}, {:.8g}). Save an editable MAP to preserve this gap.",
                                    dblGap, p.dblX, p.dblY, p.dblZ );
            }
        }

        if ( strNotice.empty() && m_dblMovement > 0 )
            strNotice = std::format( "Float32 rounding moves a corner by {:.6g} units beside a {:.6g}-unit edge near ({:.8g}, {:.8g}, {:.8g}). "
                                     "Check adjoining brushes or save an editable MAP to preserve the cut.",
                                     m_dblMovement, m_dblLength, m_vecPoint.dblX, m_vecPoint.dblY, m_vecPoint.dblZ );

        if ( std::abs( m_dblVolumeChange ) > VOLUME_NOTICE )
        {
            if ( !strNotice.empty() )
                strNotice += "\n";

            strNotice += std::format( "Float32 rounding changes the volume of a solid near ({:.8g}, {:.8g}, {:.8g}) by {:+.3f}%. "
                                      "Check its thickness or save an editable MAP to preserve the shape.",
                                      m_vecVolumePoint.dblX, m_vecVolumePoint.dblY, m_vecVolumePoint.dblZ, m_dblVolumeChange * 100 );
        }

        return {};
    }

private:
    void ObserveEdge( Vec3 vecFrom, Vec3 vecEdge, Vec3 vecA, Vec3 vecB )
    {
        const double dblFirst = Length( vecFrom - vecA );
        const double dblSecond = Length( vecFrom + vecEdge - vecB );
        const double dblMovement = std::max( dblFirst, dblSecond );
        const double dblLength = Length( vecEdge );
        const double dblScale = std::max( { 1.0, MaxComponent( vecFrom ), MaxComponent( vecB ) } );

        if ( dblMovement <= 64 * std::numeric_limits<double>::epsilon() * dblScale ||
             dblMovement * m_dblLength <= m_dblMovement * dblLength )
            return;

        m_vecPoint = dblFirst > dblSecond ? vecFrom : vecFrom + vecEdge;
        m_dblLength = dblLength;
        m_dblMovement = dblMovement;
    }

    double m_dblVolumeChange{};
    Vec3 m_vecVolumePoint;
    Vec3 m_vecPoint;
    double m_dblLength{ 1 };
    double m_dblMovement{};
    std::vector<Wall_t> m_Negative;
    std::vector<Wall_t> m_Positive;
};

}
