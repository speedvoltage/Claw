#include "map_file.h"
#include "map_import.h"
#include "editor_metadata.h"
#include "terrain_groups.h"
#include "source_plane.h"
#include "opening_check.h"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <limits>
#include <numbers>
#include <numeric>
#include <set>
#include <span>
#include <string_view>
#include <tuple>
#include <vector>

namespace claw
{

using std::array;
using std::string_view;
using std::vector;

namespace
{

static_assert( sizeof( float ) == sizeof( std::uint32_t ) && std::numeric_limits<float>::is_iec559 );

constexpr float RMF_VERSION = 2.2f;
constexpr double MAX_INTERCEPT = 65536;
constexpr double SLOPE_SPAN = MAX_INTERCEPT / 8;
constexpr string_view CAMERA_TAG{ "DOCINFO\0", 8 };
constexpr std::size_t POINT_BYTES = 12;
using binary::MAX_POSITION_DRIFT;
using binary::MAX_TEXEL_DRIFT;
using binary::MAX_ANGLE_DRIFT;
using binary::MAX_NORMAL_DRIFT;
using binary::MaxComponent;
using binary::PositionTolerance;
using binary::Length;
using binary::FloatPoint;
using binary::RoundedCorners;

struct RMFFailure_t
{
    MapFileError_t Error;
};

[[noreturn]] void FailAt( std::size_t iOffset, string_view strReason )
{
    throw RMFFailure_t{ { "RMF byte " + std::to_string( iOffset ) + ": " + std::string( strReason ) } };
}

bool ReserveBudget( std::size_t &iUsed, std::size_t iAmount, std::size_t nLimit )
{
    if ( iAmount > nLimit - iUsed )
        return false;

    iUsed += iAmount;

    return true;
}

struct StoredFace_t
{
    TextureProjection_t Texture;
    MapFaceFields_t Fields;
    vector<Vec3> PolygonValue;
    array<Vec3, 3> PlanePoints;
};

Vec3 AnchorNormal( const array<Vec3, 3> &Points )
{
    return Cross( Points[2] - Points[0], Points[1] - Points[0] );
}

Vec3 WindingCenter( std::span<const StoredFace_t> Faces )
{
    Vec3 vecCenter;
    std::size_t nPointCount{};

    for ( const auto &Face : Faces )
    {
        for ( auto vecPoint : Face.PolygonValue )
            vecCenter = vecCenter + vecPoint;

        nPointCount += Face.PolygonValue.size();
    }

    return vecCenter * ( 1.0 / double( nPointCount ) );
}

enum class Orientation
{
    Center,
    Clockwise,
    Source
};

std::optional<CBrush> ConstructBrush( std::span<const StoredFace_t> Faces, Orientation Direction = Orientation::Center,
                                      std::span<const BrushFace_t> Source = {} )
{
    const auto vecCenter = Direction == Orientation::Center ? WindingCenter( Faces ) : Vec3{};

    vector<FacePlane_t> Definitions;
    Definitions.reserve( Faces.size() );

    for ( const auto &Face : Faces )
    {
        const auto &P = Face.PlanePoints;
        auto vecNormal = AnchorNormal( P );

        if ( vecNormal == Vec3{} )
            return {};

        bool bReverse;

        if ( Direction == Orientation::Source )
            bReverse = Dot( vecNormal, Source[Definitions.size()].Plane.vecNormal ) < 0;
        else if ( Direction == Orientation::Clockwise )
        {
            const auto &Points = Face.PolygonValue;
            bReverse = Dot( vecNormal, Cross( Points[2] - Points[0], Points[1] - Points[0] ) ) < 0;
        }
        else
            bReverse = Dot( vecNormal, vecCenter - P[0] ) > 0;

        if ( bReverse )
            vecNormal = vecNormal * -1;

        Definitions.push_back( { { vecNormal, Dot( vecNormal, P[0] ) }, Face.Texture } );
    }

    if ( auto Ordinary = CBrush::FromPlanes( Definitions ); Ordinary && Ordinary->Faces().size() == Faces.size() )
        return Ordinary;

    vector<FacePlane_t> Supports;
    vector<Plane_t> Planes;
    vector<std::size_t> Owner;

    for ( const auto &Face : Definitions )
    {
        const auto Plane = Face.Plane.Unit();

        if ( !Plane )
            return {};

        const auto Found = std::ranges::find_if( Planes, [&]( const Plane_t &Other )
                                                 {
                                                     return MaxComponent( Other.vecNormal - Plane->vecNormal ) <= 1e-10 &&
                                                            std::abs( Other.dblDistance - Plane->dblDistance ) <= 1e-9 * std::max( 1.0, std::abs( Plane->dblDistance ) );
                                                 } );

        Owner.push_back( std::size_t( Found - Planes.begin() ) );

        if ( Found == Planes.end() )
        {
            Planes.push_back( *Plane );
            Supports.push_back( Face );
        }
    }

    if ( Supports.size() == Faces.size() )
        return {};

    const auto Hull = CBrush::FromPlanes( Supports );

    if ( !Hull )
        return {};

    const double dblTolerance = PositionTolerance( *Hull );
    vector<BrushFace_t> FacetsValue;

    for ( std::size_t iLoopIndex = 0; iLoopIndex < Faces.size(); ++iLoopIndex )
    {
        const auto &Support = Hull->Faces()[Owner[iLoopIndex]];
        auto &Facet = FacetsValue.emplace_back( BrushFace_t{ Support.Plane, Faces[iLoopIndex].Texture, {} } );

        for ( const auto vecPoint : Faces[iLoopIndex].PolygonValue )
        {
            const auto Corner = std::ranges::min_element( Support.Winding, {}, [&]( std::size_t iIndex )
                                                          {
                                                              return MaxComponent( Hull->Vertices()[iIndex] - vecPoint );
                                                          } );

            if ( MaxComponent( Hull->Vertices()[*Corner] - vecPoint ) > dblTolerance )
                return {};

            Facet.Winding.push_back( *Corner );
        }
    }

    return CBrush::FromStoredHull( Hull->Vertices(), FacetsValue );
}

using binary::CornerFaces;
using binary::IncidentFaces;

vector<int> PlaneAnchorPriorities( const CBrush &Brush, const CornerFaces &Incident, std::size_t &iWeakest )
{
    vector<int> Priorities;
    double dblSmallest = std::numeric_limits<double>::max();
    iWeakest = Incident.size();

    for ( const auto &Faces : Incident )
    {
        if ( Faces.size() > 3 )
        {
            Priorities.push_back( 4 );
        }
        else
        {
            const auto fnNormal = [&]( std::size_t iLoopIndex )
            {
                return Brush.Faces()[Faces[iLoopIndex]].Plane.vecNormal;
            };

            const double dblDeterminant = std::abs( Dot( fnNormal( 0 ), Cross( fnNormal( 1 ), fnNormal( 2 ) ) ) );
            if ( dblDeterminant < dblSmallest )
            {
                dblSmallest = dblDeterminant;
                iWeakest = Priorities.size();
            }

            Priorities.push_back( dblDeterminant < 1.0 / 128 ? 1 : 0 );
        }
    }

    return Priorities;
}

array<Vec3, 3> ConsecutiveAnchors( std::span<const Vec3> PolygonValue, std::size_t iStart )
{
    return { PolygonValue[iStart], PolygonValue[( iStart + 1 ) % PolygonValue.size()], PolygonValue[( iStart + 2 ) % PolygonValue.size()] };
}

std::size_t BestWindingStart( std::span<const Vec3> PolygonValue, std::optional<Vec3> Outward = {} )
{
    std::size_t iStart{};
    std::pair<bool, double> Best{ false, 0 };

    for ( std::size_t iLoopIndex = 0; iLoopIndex < PolygonValue.size(); ++iLoopIndex )
    {
        const auto vecNormal = AnchorNormal( ConsecutiveAnchors( PolygonValue, iLoopIndex ) );
        const auto dblArea = Length( vecNormal );
        const bool bFaithful = !Outward || ( dblArea > 0 && Length( vecNormal * ( 1.0 / dblArea ) - *Outward ) <= MAX_NORMAL_DRIFT );

        if ( const auto Score = std::pair{ bFaithful, dblArea }; Score > Best )
        {
            Best = Score;
            iStart = iLoopIndex;
        }
    }

    return iStart;
}

// Peter: Residual adds the X term last. If a tip crosses a power of
// two, the spacing between X values doubles. A rounded slope can then
// leave a width which cannot survive a translation across that edge.
bool LostTipWidth( const CBrush &Brush, const CBrush &Rebuilt )
{
    const auto &Bounds = Brush.Bounds();
    const double dblNear = std::min( std::abs( Bounds.vecMins.dblX ), std::abs( Bounds.vecMaxs.dblX ) );
    const double dblFar = std::max( std::abs( Bounds.vecMins.dblX ), std::abs( Bounds.vecMaxs.dblX ) );
    if ( !( dblNear > 0 ) || std::ilogb( dblNear ) == std::ilogb( dblFar ) )
        return false;

    const auto dblStep = std::nextafter( dblFar, std::numeric_limits<double>::infinity() ) - dblFar;
    const auto &After = Rebuilt.Bounds();
    return std::remainder( Bounds.vecMaxs.dblX - Bounds.vecMins.dblX, 2 * dblStep ) == 0 &&
           std::remainder( After.vecMaxs.dblX - After.vecMins.dblX, dblStep ) != 0;
}

// Peter: Keep an exact edge through the X intercept. Span the slope
// to the next float and use the free coordinate for the remainder.
// Both half-spans must fit the coarser spacing. Accept this plane
// only if the reader will recover every original corner exactly.
bool FitTipEdge( const CBrush &Brush, vector<StoredFace_t> &Faces )
{
    const auto &Vertices = Brush.Vertices();

    for ( std::size_t iFace = 0; iFace < Faces.size(); ++iFace )
    {
        const auto &Face = Brush.Faces()[iFace];
        if ( Face.Winding.size() != 3 || SourcePlaneMatches( Faces[iFace].PlanePoints, Face.Plane ) )
            continue;
        for ( std::size_t i = 0; i < 3; ++i )
        {
            const auto vecA = Vertices[Face.Winding[i]];
            const auto vecB = Vertices[Face.Winding[( i + 1 ) % 3]];
            const auto vecC = Vertices[Face.Winding[( i + 2 ) % 3]];
            if ( vecA.dblX != vecB.dblX || vecC.dblX == vecA.dblX || vecA.dblY != -vecB.dblY || vecA.dblZ != -vecB.dblZ ||
                 FloatPoint( vecA ) != vecA || FloatPoint( vecC ) == vecC )
                continue;

            const auto vecNormal = Cross( vecB - vecA, vecC - vecA );
            if ( vecNormal.dblY == 0 || vecNormal.dblZ == 0 || std::abs( vecNormal.dblX ) != MaxComponent( vecNormal ) )
                continue;

            const auto pFirst = std::abs( vecNormal.dblY ) >= std::abs( vecNormal.dblZ ) ? &Vec3::dblY : &Vec3::dblZ;
            const auto pOther = pFirst == &Vec3::dblY ? &Vec3::dblZ : &Vec3::dblY;
            const float flTarget = vecC.dblX > vecA.dblX ? float( MAX_INTERCEPT ) : -float( MAX_INTERCEPT );
            Vec3 vecPoint;
            vecPoint.dblX = std::nextafter( float( vecA.dblX ), flTarget );
            if ( std::abs( vecPoint.dblX - vecA.dblX ) < std::abs( vecC.dblX - vecA.dblX ) )
                continue;

            const double dblHeight = ( vecA.dblX - vecPoint.dblX ) * vecNormal.dblX;
            const double dblAlong = dblHeight / ( vecNormal.*pFirst );
            if ( !( std::abs( dblAlong ) <= MAX_INTERCEPT ) )
                continue;
            vecPoint.*pFirst = float( dblAlong );
            const double dblRest = std::fma( -( vecPoint.*pFirst ), vecNormal.*pFirst, dblHeight ) / ( vecNormal.*pOther );
            if ( !( std::abs( dblRest ) <= MAX_INTERCEPT ) )
                continue;
            vecPoint.*pOther = float( dblRest );

            array Points{ vecA, vecB, vecPoint };
            const auto Plane = MapFacePlane( Points );

            if ( !Plane )
                continue;
            if ( Dot( Plane->vecNormal, Face.Plane.vecNormal ) < 0 )
                std::swap( Points[0], Points[1] );

            Faces[iFace].PlanePoints = Points;
            return true;
        }
    }
    return false;
}

enum class AnchorFit
{
    Ordinary,
    Compensate,
    Refine
};

// Peter: Rounding three corners independently can give the same shared
// plane two different slopes. Use the axis intercepts to keep adjacent
// solids on the same support, including when their windings differ.
array<Vec3, 3> SharedPlanePoints( Plane_t Plane, const array<Vec3, 3> &Corners, double dblSpan = 0, AnchorFit Fit = AnchorFit::Ordinary )
{
    const bool bCompensate = Fit != AnchorFit::Ordinary;
    const bool bRefine = Fit == AnchorFit::Refine;
    const auto [vecNormal, dblDistance] = Plane;
    array Axes{ &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ };
    std::ranges::sort( Axes, std::greater{}, [&]( auto pAxis )
                       {
                           return std::abs( vecNormal.*pAxis );
                       } );

    const auto [pMajor, pMiddle, pMinor] = Axes;
    constexpr double ROUNDOFF = 64 * std::numeric_limits<double>::epsilon();

    // Peter: Keep the original triangle if float storage left it on the
    // face. Normalizing the same slope twice can differ by a few ulps.
    const auto fnOnPlane = [&]( Vec3 vecPoint )
    {
        const double dblScale = std::abs( dblDistance ) + MaxComponent( vecPoint );
        return std::abs( Dot( vecNormal, vecPoint ) - dblDistance ) <= ROUNDOFF * dblScale;
    };

    const bool bFlat = std::abs( vecNormal.*pMiddle ) <= ROUNDOFF;

    // Peter: If a short edge rounded to one point, even an axial face
    // needs a triangle independent of its stored polygon.
    const bool bCollapsed = bCompensate && AnchorNormal( Corners ) == Vec3{};

    if ( !bCollapsed && ( bFlat || ( !bRefine && std::ranges::all_of( Corners, fnOnPlane ) ) ) )
        return Corners;

    constexpr double ANCHOR_SPAN = 128;
    array<Vec3, 3> Points{};

    if ( bRefine && !bFlat )
    {
        if ( std::abs( dblDistance ) > MAX_INTERCEPT * std::abs( vecNormal.*pMiddle ) )
            dblSpan = SLOPE_SPAN;
        else if ( std::abs( dblDistance ) <= ROUNDOFF * ANCHOR_SPAN )
            dblSpan = ANCHOR_SPAN;
    }

    if ( bFlat )
    {
        if ( vecNormal.*pMiddle != 0 || std::abs( dblDistance ) > MAX_INTERCEPT )
            return Corners;

        Points[0].*pMajor = float( dblDistance / ( vecNormal.*pMajor ) );
        Points[1] = Points[0];
        Points[2] = Points[0];
        Points[1].*pMiddle = ANCHOR_SPAN;
        Points[2].*pMinor = ANCHOR_SPAN;
    }
    else if ( dblSpan != 0 )
    {
        // Peter: A nearly level wall can have an intercept outside the
        // anchor range. Span the face instead. Choose a representable
        // height first and solve for the position along the slope.
        const double dblHeight = vecNormal.*pMajor;
        const double dblSlope = vecNormal.*pMiddle;

        for ( std::size_t i = 0; i < Points.size(); ++i )
        {
            auto &Point = Points[i];
            Point.*pMinor = i == 2 ? dblSpan : 0;
            const double dblBase = std::fma( -( vecNormal.*pMinor ), Point.*pMinor, dblDistance );
            const double dblValue = std::fma( -dblSlope, i == 1 ? dblSpan : 0, dblBase ) / dblHeight;

            if ( std::abs( dblValue ) > MAX_INTERCEPT )
                return Corners;

            float flValue = static_cast<float>( dblValue );

            if ( i == 1 && flValue == Points[0].*pMajor )
                flValue = std::nextafter( flValue, -std::copysign( static_cast<float>( MAX_INTERCEPT ), static_cast<float>( dblSlope * dblHeight * dblSpan ) ) );

            Point.*pMajor = flValue;
            const double dblAlong = std::fma( -dblHeight, Point.*pMajor, dblBase ) / dblSlope;

            if ( std::abs( dblAlong ) > MAX_INTERCEPT )
                return Corners;

            Point.*pMiddle = static_cast<float>( dblAlong );

            // Peter: The first two anchors have a free coordinate. Absorb
            // the remaining height error there so a shallow plane still
            // intersects the other faces at the intended corners.
            if ( bCompensate && i != 2 && std::abs( vecNormal.*pMinor ) > ROUNDOFF )
            {
                const double dblRest = std::fma( -dblSlope, Point.*pMiddle, std::fma( -dblHeight, Point.*pMajor, dblDistance ) );
                const double dblMinor = dblRest / ( vecNormal.*pMinor );

                if ( std::abs( dblMinor ) < std::abs( dblSpan ) / 8 )
                    Point.*pMinor = static_cast<float>( dblMinor );
            }
        }
    }
    else if ( std::abs( dblDistance ) <= ROUNDOFF * ANCHOR_SPAN )
    {
        if ( std::abs( vecNormal.*pMinor ) > ROUNDOFF )
            return Corners;

        // Peter: At the origin the intercepts coincide. Span the free axis
        // and use the same slope for both orientations of the shared edge.
        Points[0].*pMajor = float( dblDistance / ( vecNormal.*pMajor ) );
        Points[1].*pMiddle = ANCHOR_SPAN;
        Points[1].*pMajor = float( ( dblDistance - ANCHOR_SPAN * ( vecNormal.*pMiddle ) ) / ( vecNormal.*pMajor ) );
        Points[2] = Points[0];
        Points[2].*pMinor = ANCHOR_SPAN;
    }
    else
    {
        for ( std::size_t i = 0; i < Axes.size(); ++i )
        {
            const auto pAxis = Axes[i];
            auto &Point = Points[i];

            if ( std::abs( vecNormal.*pAxis ) <= ROUNDOFF )
            {
                Point = Points[0];
                Point.*pAxis = ANCHOR_SPAN;

                continue;
            }

            double dblIntercept = dblDistance / ( vecNormal.*pAxis );

            // Peter: With two good intercepts we can put the last anchor
            // on a parallel section and solve for both other coordinates.
            if ( std::abs( dblIntercept ) > MAX_INTERCEPT )
            {
                if ( !bRefine || i != 2 )
                    return Corners;

                dblIntercept = SLOPE_SPAN;
            }

            // Peter: Carry the float rounding residual in the other two
            // coordinates instead of shifting the plane by that amount.
            const auto pSecond = i == 0 ? pMiddle : pMajor;
            const auto pThird = i == 2 ? pMiddle : pMinor;
            Point.*pAxis = float( dblIntercept );
            const double dblError = std::fma( -( vecNormal.*pAxis ), Point.*pAxis, dblDistance );
            Point.*pSecond = float( dblError / ( vecNormal.*pSecond ) );

            if ( std::abs( vecNormal.*pThird ) > ROUNDOFF )
                Point.*pThird = float( std::fma( -( vecNormal.*pSecond ), Point.*pSecond, dblError ) / ( vecNormal.*pThird ) );
        }
    }

    for ( const auto vecPoint : Points )
        if ( !IsFinite( vecPoint ) || MaxComponent( vecPoint ) > MAX_INTERCEPT )
            return Corners;

    const auto Support = MapFacePlane( Points );

    if ( !Support )
        return Corners;

    if ( Dot( Support->vecNormal, vecNormal ) < 0 )
        std::swap( Points[1], Points[2] );

    return Points;
}

// Peter: Independent intercepts can split a corner where four or more
// faces meet. Keep those corners common, then span the rest of each
// plane with distant points to avoid amplifying roundoff on a short edge.
array<Vec3, 3> JunctionPlanePoints( const BrushFace_t &Face, std::span<const Vec3> Corners,
                                    const CornerFaces &Incident, std::size_t iWeakest )
{
    array<Vec3, 3> Result{};
    std::size_t nFixed{};

    for ( auto iCorner : Face.Winding )
    {
        if ( Incident[iCorner].size() > 3 || iCorner == iWeakest )
            Result[nFixed++] = Corners[iCorner];

        if ( nFixed == Result.size() )
            break;
    }

    if ( nFixed < Result.size() )
    {
        const auto Points = SharedPlanePoints( Face.Plane, { Corners[Face.Winding[2]], Corners[Face.Winding[1]], Corners[Face.Winding[0]] } );

        if ( nFixed == 0 )
            return Points;

        double dblBestArea{};

        for ( std::size_t i = 0; i < Points.size(); ++i )
        {
            auto TriangleValue = Result;

            if ( nFixed == 1 )
                TriangleValue[1] = Points[( i + 1 ) % Points.size()];

            TriangleValue[2] = Points[i];
            const double dblArea = Length( AnchorNormal( TriangleValue ) );

            if ( dblArea > dblBestArea )
            {
                dblBestArea = dblArea;
                Result = TriangleValue;
            }
        }
    }

    if ( Dot( AnchorNormal( Result ), Face.Plane.vecNormal ) < 0 )
        std::swap( Result[1], Result[2] );

    return Result;
}

array<Vec3, 3> ConditionedPlane( const BrushFace_t &Face, std::span<const Vec3> Vertices,
                                 std::span<const int> Priority, double dblTolerance, double dblSpan, double dblTilt )
{
    array<Vec3, 3> ResultValue{};
    std::pair<int, double> BestTriangle{ -1, 0 };
    std::pair<int, double> BestEdge{ -1, 0 };
    std::size_t iFirst{};
    std::size_t iSecond{};

    for ( std::size_t iLoopIndex = 0; iLoopIndex < Face.Winding.size(); ++iLoopIndex )
    {
        const auto iA = Face.Winding[iLoopIndex];

        for ( std::size_t iInnerIndex = iLoopIndex + 1; iInnerIndex < Face.Winding.size(); ++iInnerIndex )
        {
            const auto iB = Face.Winding[iInnerIndex];
            const auto vecAb = Vertices[iB] - Vertices[iA];
            const auto EdgeValue = std::pair{ Priority[iA] + Priority[iB], Length( vecAb ) };

            if ( EdgeValue > BestEdge )
            {
                BestEdge = EdgeValue;
                iFirst = Priority[iA] >= Priority[iB] ? iA : iB;
                iSecond = iFirst == iA ? iB : iA;
            }

            for ( std::size_t iThirdIndex = iInnerIndex + 1; iThirdIndex < Face.Winding.size(); ++iThirdIndex )
            {
                const auto iC = Face.Winding[iThirdIndex];
                const double dblArea = Length( Cross( vecAb, Vertices[iC] - Vertices[iA] ) );
                const auto TriangleValue = std::pair{ EdgeValue.first + Priority[iC], dblArea };

                if ( dblArea > 0 && TriangleValue > BestTriangle )
                {
                    BestTriangle = TriangleValue;
                    ResultValue = { Vertices[iA], Vertices[iB], Vertices[iC] };
                }
            }
        }
    }

    const auto vecNormal = Face.Plane.vecNormal;
    const auto angTriangleNormal = AnchorNormal( ResultValue );
    const auto dblArea = Length( angTriangleNormal );
    const double dblSign = Dot( angTriangleNormal, vecNormal ) < 0 ? -1.0 : 1.0;
    const bool bFaithful = dblArea > 0 && Length( angTriangleNormal * ( dblSign / dblArea ) - vecNormal ) * dblSpan <= dblTolerance;

    if ( !bFaithful || BestTriangle.second <= 4 * dblTolerance * BestEdge.second )
    {
        const auto vecP = Vertices[iFirst];

        if ( BestEdge.second > 4 * dblTolerance )
        {
            const auto vecQ = Vertices[iSecond];
            const auto vecSide = Cross( vecNormal, vecQ - vecP );

            if ( Length( vecSide ) > 0 )
                ResultValue = { vecP, vecQ, FloatPoint( vecP + vecSide * ( dblSpan / Length( vecSide ) ) ) };
        }
        else
        {
            const auto vecAxis = std::abs( vecNormal.dblZ ) < 0.8 ? Vec3{ 0, 0, 1 } : Vec3{ 1, 0, 0 };
            const auto vecTangent = Cross( vecNormal, vecAxis );
            const auto vecU = vecTangent * ( 1.0 / Length( vecTangent ) );
            const auto vecV = Cross( vecU, vecNormal );
            ResultValue = { vecP, FloatPoint( vecP + ( vecU + vecNormal * dblTilt ) * dblSpan ), FloatPoint( vecP + vecV * dblSpan ) };
        }
    }

    if ( Dot( Cross( ResultValue[2] - ResultValue[0], ResultValue[1] - ResultValue[0] ), vecNormal ) < 0 )
        std::swap( ResultValue[1], ResultValue[2] );

    return ResultValue;
}

// Peter: Several faces can meet at a single corner on a rotated sphere.
// Rounding each latitude independently can split that corner. Describe
// each support by its intercept on the polar axis and two spokes from
// the widest ring. The decoded hull still has to match every corner.
bool RadialAnchors( const CBrush &Brush, double Vec3::*pAxis, std::span<StoredFace_t> Faces )
{
    const auto fnProject = [&]( Vec3 vecPoint )
    {
        vecPoint.*pAxis = 0;
        return vecPoint;
    };

    const auto &Vertices = Brush.Vertices();
    const auto [Low, High] = std::ranges::minmax_element( Vertices, {}, pAxis );
    const auto vecCenter = fnProject( *Low );

    if ( vecCenter != fnProject( *High ) )
        return false;

    const auto Widest = std::ranges::max_element( Vertices, {}, [&]( Vec3 vecPoint )
                                                  {
                                                      return Length( fnProject( vecPoint ) - vecCenter );
                                                  } );
    vector<Vec3> Rim;

    for ( auto vecPoint : Vertices )
        if ( vecPoint.*pAxis == ( *Widest ).*pAxis )
            Rim.push_back( fnProject( vecPoint ) );

    if ( Rim.size() < 3 || std::ranges::find( Rim, vecCenter ) != Rim.end() )
        return false;

    for ( std::size_t i = 0; i < Faces.size(); ++i )
    {
        const auto &Face = Brush.Faces()[i];
        const auto [vecNormal, dblDistance] = Face.Plane;

        if ( vecNormal.*pAxis == 0 )
            return false;

        auto &Points = Faces[i].PlanePoints;
        Points[0] = vecCenter;
        std::size_t nUsed = 1;

        for ( auto iVertex : Face.Winding )
        {
            const auto vecSpoke = fnProject( Vertices[iVertex] ) - vecCenter;

            if ( vecSpoke == Vec3{} )
                continue;

            const auto vecAnchor = *std::ranges::max_element( Rim, {}, [&]( Vec3 vecPoint )
                                                              {
                                                                  const auto vecRay = vecPoint - vecCenter;
                                                                  return Dot( vecRay, vecSpoke ) / Length( vecRay );
                                                              } );

            if ( std::find( Points.begin(), Points.begin() + nUsed, vecAnchor ) != Points.begin() + nUsed )
                continue;

            if ( nUsed == Points.size() )
                return false;

            Points[nUsed++] = vecAnchor;
        }

        if ( nUsed != Points.size() )
            return false;

        for ( auto &vecPoint : Points )
        {
            vecPoint.*pAxis = ( dblDistance - Dot( vecNormal, vecPoint ) ) / ( vecNormal.*pAxis );

            if ( !IsFinite( vecPoint ) || MaxComponent( vecPoint ) > MAX_INTERCEPT )
                return false;

            vecPoint = binary::FloatPoint( vecPoint );
        }

        if ( Dot( AnchorNormal( Points ), vecNormal ) < 0 )
            std::swap( Points[1], Points[2] );
    }

    return true;
}

bool PlanesAgree( const CBrush &SourceValue, const CBrush &Rebuilt, double dblTolerance )
{
    for ( std::size_t iLoopIndex = 0; iLoopIndex < SourceValue.Faces().size(); ++iLoopIndex )
    {
        const auto A = SourceValue.Faces()[iLoopIndex].Plane;
        const auto B = Rebuilt.Faces()[iLoopIndex].Plane;

        if ( Length( A.vecNormal - B.vecNormal ) > MAX_NORMAL_DRIFT )
            return false;

        for ( auto vecPoint : SourceValue.Vertices() )
            if ( std::abs( Dot( A.vecNormal - B.vecNormal, vecPoint ) - ( A.dblDistance - B.dblDistance ) ) > dblTolerance )
                return false;
    }

    return true;
}

vector<Vec3> RoundedPolygon( const CBrush &Brush, const BrushFace_t &Face )
{
    vector<Vec3> PolygonValue;
    PolygonValue.reserve( Face.Winding.size() );

    for ( auto Corner = Face.Winding.rbegin(); Corner != Face.Winding.rend(); ++Corner )
        PolygonValue.push_back( FloatPoint( Brush.Vertices()[*Corner] ) );

    return PolygonValue;
}

// Peter: Cap the coordinated rounding search at 3^6 height choices.
constexpr std::size_t MAX_CACHE_CORNERS = 6;

// Peter: On a thin solid the rounded endpoints can coincide. A single
// change can also put the cached centre outside the face planes. Try
// nearest and adjacent floats together along the narrowest dimension.
// The same corner, texture, turn and orientation checks apply throughout.
template <class Store>
bool TryThinCache( const CBrush &Brush, double dblTolerance, bool &bReversed, const Store &fnStore )
{
    const auto vecExtent = Brush.Bounds().vecMaxs - Brush.Bounds().vecMins;
    const array Axes{ &Vec3::dblZ, &Vec3::dblX, &Vec3::dblY };
    const auto pAxis = *std::ranges::min_element( Axes, {}, [&]( auto pComponent )
                                                  {
                                                      return vecExtent.*pComponent;
                                                  } );

    if ( vecExtent.*pAxis > 2 * dblTolerance )
        return false;

    const auto Rounded = RoundedCorners( Brush, 0 );
    const auto &Exact = Brush.Vertices();
    auto Points = Rounded;
    std::size_t nChoices = 1;

    for ( std::size_t i = 0; i < Points.size(); ++i )
        nChoices *= 3;

    for ( std::size_t iChoice = 1; iChoice < nChoices; ++iChoice )
    {
        auto nDigits = iChoice;

        for ( std::size_t i = 0; i < Points.size(); ++i )
        {
            const double dblValue = Rounded[i].*pAxis;
            const auto iStep = nDigits % 3;
            Points[i].*pAxis = iStep ? binary::OtherFloat( dblValue, Exact[i].*pAxis, iStep == 1 ) : dblValue;
            nDigits /= 3;
        }

        bReversed = false;

        if ( fnStore( Points ) )
            return true;

        // Peter: Only a remaining centre ambiguity needs a lateral step.
        if ( !bReversed )
            continue;

        for ( auto pSide : Axes )
        {
            if ( pSide == pAxis )
                continue;

            for ( std::size_t i = 0; i < Points.size(); ++i )
            {
                const double dblValue = Rounded[i].*pSide;

                for ( bool bTowards : { true, false } )
                {
                    Points[i].*pSide = binary::OtherFloat( dblValue, Exact[i].*pSide, bTowards );

                    if ( fnStore( Points ) )
                        return true;
                }

                Points[i].*pSide = dblValue;
            }
        }
    }

    return false;
}

// Peter: A small absolute change on a narrow face can consume its entire
// texture span. Require the extra fit to preserve even the short dimensions
// to the same relative precision as a rigid edit.
bool PreservesSpans( const CBrush &Brush, const CBrush &Rebuilt, std::span<const std::size_t> Correspondence )
{
    constexpr double RELATIVE = 1e-10;

    if ( std::abs( Rebuilt.Volume() - Brush.Volume() ) > RELATIVE * Brush.Volume() )
        return false;

    // Peter: Keep the original fit if the entire solid lies within
    // the combined rounding range of two opposing boundaries. A tiny
    // shift there can prevent a later move from preserving thickness.
    const double dblRange = 2 * PositionTolerance( Brush );

    for ( const auto &Face : Brush.Faces() )
    {
        const auto fnNear = [&]( Vec3 vecPoint )
        {
            return Face.Plane.dblDistance - Dot( Face.Plane.vecNormal, vecPoint ) <= dblRange;
        };

        if ( std::ranges::all_of( Brush.Vertices(), fnNear ) )
            return false;
    }

    const Vec3 vecExtent = Brush.Bounds().vecMaxs - Brush.Bounds().vecMins;

    for ( std::size_t i = 0; i < Correspondence.size(); ++i )
    {
        const Vec3 vecNew = Rebuilt.Vertices()[Correspondence[i]];
        const Vec3 vecDelta = vecNew - Brush.Vertices()[i];

        for ( auto pAxis : { &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ } )
        {
            if ( vecNew.*pAxis != 0 && float( vecNew.*pAxis ) == 0 )
                return false;

            if ( std::abs( vecDelta.*pAxis ) > RELATIVE * ( vecExtent.*pAxis ) )
                return false;
        }
    }

    for ( const auto &Face : Brush.Faces() )
    {
        for ( auto pAxis : { &Vec2_t::dblX, &Vec2_t::dblY } )
        {
            double dblLow = std::numeric_limits<double>::max();
            double dblHigh = -dblLow;
            double dblError = 0;

            for ( auto i : Face.Winding )
            {
                const double dblBefore = Face.Texture.Texels( Brush.Vertices()[i] ).*pAxis;
                const double dblAfter = Face.Texture.Texels( Rebuilt.Vertices()[Correspondence[i]] ).*pAxis;
                dblLow = std::min( dblLow, dblBefore );
                dblHigh = std::max( dblHigh, dblBefore );
                dblError = std::max( dblError, std::abs( dblAfter - dblBefore ) );
            }

            if ( dblError > RELATIVE * ( dblHigh - dblLow ) )
                return false;
        }
    }

    return true;
}

bool StoreRoundedWindings( const CBrush &SourceValue, const CornerFaces &Incident, const CBrush &Rebuilt, std::span<StoredFace_t> Stored, bool bFitCache = false, bool bRefine = false )
{
    const double dblTolerance = std::min( PositionTolerance( SourceValue ), PositionTolerance( Rebuilt ) );

    if ( SourceValue.Vertices().size() != Rebuilt.Vertices().size() || !PlanesAgree( SourceValue, Rebuilt, dblTolerance ) )
        return false;

    const auto Correspondence = binary::MatchCorners( Incident, Rebuilt );

    if ( Correspondence.empty() || ( bRefine && !PreservesSpans( SourceValue, Rebuilt, Correspondence ) ) )
        return false;

    const auto fnMatches = [&]( std::span<const Vec3> Points )
    {
        for ( std::size_t iLoopIndex = 0; iLoopIndex < SourceValue.Faces().size(); ++iLoopIndex )
        {
            const auto &Face = SourceValue.Faces()[iLoopIndex];

            for ( auto iCorner : Face.Winding )
            {
                const auto vecP = SourceValue.Vertices()[iCorner];
                const auto vecQ = Points[Correspondence[iCorner]];
                const auto vecBefore = Face.Texture.Texels( vecP );
                const auto vecAfter = Stored[iLoopIndex].Texture.Texels( vecQ );

                if ( !( MaxComponent( vecQ - vecP ) <= dblTolerance && std::abs( vecAfter.dblX - vecBefore.dblX ) <= MAX_TEXEL_DRIFT && std::abs( vecAfter.dblY - vecBefore.dblY ) <= MAX_TEXEL_DRIFT ) )
                    return false;
            }
        }

        return true;
    };

    if ( !fnMatches( Rebuilt.Vertices() ) )
        return false;

    bool bReversed = false;
    const auto fnStore = [&]( std::span<const Vec3> Points )
    {
        if ( !fnMatches( Points ) )
            return false;

        for ( const auto &Face : Rebuilt.Faces() )
        {
            if ( !binary::ConvexWinding( Face, Points ) )
                return false;

            for ( auto iVertex : Face.Winding )
                if ( MaxComponent( Points[iVertex] - Rebuilt.Vertices()[iVertex] ) > dblTolerance )
                    return false;
        }

        for ( std::size_t iLoopIndex = 0; iLoopIndex < Stored.size(); ++iLoopIndex )
        {
            auto &PolygonValue = Stored[iLoopIndex].PolygonValue;
            PolygonValue.clear();
            const auto &Winding = Rebuilt.Faces()[iLoopIndex].Winding;

            for ( auto It = Winding.rbegin(); It != Winding.rend(); ++It )
                PolygonValue.push_back( Points[*It] );

            const auto iStart = BestWindingStart( PolygonValue, Rebuilt.Faces()[iLoopIndex].Plane.vecNormal );
            std::rotate( PolygonValue.begin(), PolygonValue.begin() + iStart, PolygonValue.end() );
        }

        // Peter: Check the exact winding order that the reader will sum.
        // On a thin wedge, rounding just one height can flip a support.
        const auto vecCenter = WindingCenter( Stored );

        for ( std::size_t i = 0; i < Stored.size(); ++i )
        {
            const auto &PointsValue = Stored[i].PlanePoints;
            const auto vecNormal = AnchorNormal( PointsValue );

            if ( ( Dot( vecNormal, vecCenter - PointsValue[0] ) > 0 ) != ( Dot( vecNormal, Rebuilt.Faces()[i].Plane.vecNormal ) < 0 ) )
            {
                bReversed = true;

                return false;
            }
        }

        return true;
    };

    for ( double dblFraction : { 0.0, 1.0 / 32, 1.0 / 16, 1.0 / 8, 1.0 / 4, 1.0 / 2 } )
        if ( fnStore( RoundedCorners( Rebuilt, dblFraction * dblTolerance ) ) )
            return true;

    // Peter: Reuse the same choices when the stored supports already
    // reproduce every point, including on the next save after reopening.
    bFitCache = bFitCache || ( Correspondence.size() <= MAX_CACHE_CORNERS && Rebuilt.Vertices() == SourceValue.Vertices() );

    if ( Correspondence.size() > MAX_CACHE_CORNERS && Correspondence.size() <= 16 &&
         std::abs( Rebuilt.Volume() - SourceValue.Volume() ) <= binary::VOLUME_NOTICE * SourceValue.Volume() )
    {
        const auto Points = binary::FitWindingTurns( Rebuilt );

        if ( !Points.empty() && fnStore( Points ) )
            return true;
    }

    if ( !bReversed && !bFitCache )
        return false;

    // Peter: Try the other bounding float for a single coordinate.
    // The usual corner, texture and convexity checks still apply.
    if ( Correspondence.size() <= 16 )
    {
        auto Points = RoundedCorners( Rebuilt, 0 );

        for ( std::size_t i = 0; i < Points.size(); ++i )
        {
            const auto vecRounded = Points[i];
            const auto vecExact = Rebuilt.Vertices()[i];

            for ( auto pAxis : { &Vec3::dblZ, &Vec3::dblX, &Vec3::dblY } )
            {
                if ( vecRounded.*pAxis == vecExact.*pAxis )
                    continue;

                Points[i].*pAxis = binary::OtherFloat( vecRounded.*pAxis, vecExact.*pAxis );

                if ( fnStore( Points ) )
                    return true;

                Points[i] = vecRounded;
            }
        }
    }

    if ( bFitCache && Correspondence.size() <= MAX_CACHE_CORNERS &&
         TryThinCache( Rebuilt, dblTolerance, bReversed, fnStore ) )
        return true;

    // Peter: Later anchor attempts need the original cache.
    for ( std::size_t i = 0; i < Stored.size(); ++i )
        Stored[i].PolygonValue = RoundedPolygon( SourceValue, SourceValue.Faces()[i] );

    return false;
}

using Triangle = array<Vec3, 3>;

bool NearTriangle( Vec3 vecPoint, const Triangle &TriangleValue, double dblSquaredTolerance )
{
    const auto vecNormal = Cross( TriangleValue[1] - TriangleValue[0], TriangleValue[2] - TriangleValue[0] );
    const double dblArea = Dot( vecNormal, vecNormal );
    const double dblDistance = Dot( vecPoint - TriangleValue[0], vecNormal );

    if ( dblArea == 0 || dblDistance * dblDistance > dblSquaredTolerance * dblArea )
        return false;

    bool bInside = true;

    for ( std::size_t iLoopIndex = 0; iLoopIndex < 3; ++iLoopIndex )
    {
        const auto vecStart = TriangleValue[iLoopIndex];
        const auto vecEdge = TriangleValue[( iLoopIndex + 1 ) % 3] - vecStart;
        const auto vecOffset = vecPoint - vecStart;
        bInside &= Dot( Cross( vecEdge, vecOffset ), vecNormal ) >= 0;
        const auto vecClosest = vecEdge * std::clamp( Dot( vecOffset, vecEdge ) / Dot( vecEdge, vecEdge ), 0.0, 1.0 );
        const auto vecGap = vecOffset - vecClosest;

        if ( Dot( vecGap, vecGap ) <= dblSquaredTolerance )
            return true;
    }

    return bInside;
}

bool SurfacesAgree( std::span<const StoredFace_t> Faces, const CBrush &Brush, double dblTolerance )
{
    vector<Triangle> CachedSurface;
    vector<Triangle> RebuiltSurface;
    Bounds_t CacheBounds{ Faces.front().PolygonValue.front(), Faces.front().PolygonValue.front() };
    const double dblPositionUncertainty = std::sqrt( 3.0 ) * dblTolerance;
    double dblMeasuredWarp{};

    for ( std::size_t iLoopIndex = 0; iLoopIndex < Faces.size(); ++iLoopIndex )
    {
        const auto &PolygonValue = Faces[iLoopIndex].PolygonValue;
        const auto &Face = Brush.Faces()[iLoopIndex];
        const auto &Vertices = Brush.Vertices();

        for ( auto vecV : PolygonValue )
        {
            CacheBounds.Include( vecV );

            const auto dblDisplacement = std::abs( Dot( Face.Plane.vecNormal, vecV ) - Face.Plane.dblDistance );

            if ( dblDisplacement > dblPositionUncertainty )
                return false;

            dblMeasuredWarp = std::max( dblMeasuredWarp, dblDisplacement );
        }

        for ( std::size_t iInnerIndex = 2; iInnerIndex < PolygonValue.size(); ++iInnerIndex )
            CachedSurface.push_back( { PolygonValue[0], PolygonValue[iInnerIndex - 1], PolygonValue[iInnerIndex] } );

        for ( std::size_t iInnerIndex = 2; iInnerIndex < Face.Winding.size(); ++iInnerIndex )
            RebuiltSurface.push_back( { Vertices[Face.Winding[0]], Vertices[Face.Winding[iInnerIndex - 1]], Vertices[Face.Winding[iInnerIndex]] } );
    }

    if ( MaxComponent( CacheBounds.vecMins - Brush.Bounds().vecMins ) > dblTolerance ||
         MaxComponent( CacheBounds.vecMaxs - Brush.Bounds().vecMaxs ) > dblTolerance )
        return false;

    const auto dblSurfaceTolerance = dblPositionUncertainty + dblMeasuredWarp;
    const double dblSquaredTolerance = dblSurfaceTolerance * dblSurfaceTolerance;
    const auto fnNear = [&]( Vec3 vecVertex, const auto &Triangles )
    {
        return std::ranges::any_of( Triangles, [&]( const auto &TriangleValue )
                                    {
                                        return NearTriangle( vecVertex, TriangleValue, dblSquaredTolerance );
                                    } );
    };

    for ( auto vecV : Brush.Vertices() )
        if ( !fnNear( vecV, CachedSurface ) )
            return false;

    for ( const auto &Face : Faces )
        for ( auto vecV : Face.PolygonValue )
            if ( !fnNear( vecV, RebuiltSurface ) )
                return false;

    return true;
}

bool ConsistentFaceCache( std::span<const StoredFace_t> Faces, const CBrush &Brush )
{
    struct Edge_t
    {
        std::size_t iFace;
        std::size_t iNext;
        Vec3 vecFrom;
        Vec3 vecTo;
    };

    std::size_t nCornerCount{};
    bool bIntegral = true;

    for ( const auto &Face : Faces )
    {
        nCornerCount += Face.PolygonValue.size();

        for ( auto vecV : Face.PolygonValue )
            bIntegral &= vecV == Vec3{ std::round( vecV.dblX ), std::round( vecV.dblY ), std::round( vecV.dblZ ) };

        for ( auto vecAnchor : Face.PlanePoints )
            if ( std::ranges::find( Face.PolygonValue, vecAnchor ) == Face.PolygonValue.end() )
                return false;
    }

    if ( nCornerCount % 2 || nCornerCount > 6 * Faces.size() - 12 )
        return false;

    const double dblTolerance = bIntegral ? 1.0 : 1.0 / 8;
    vector<Edge_t> Edges;
    Edges.reserve( nCornerCount );

    for ( std::size_t iLoopIndex = 0; iLoopIndex < Faces.size(); ++iLoopIndex )
    {
        const auto &PolygonValue = Faces[iLoopIndex].PolygonValue;
        const auto vecOrigin = PolygonValue.front();
        Vec3 vecNormal{};

        for ( std::size_t iA = 1; iA + 1 < PolygonValue.size(); ++iA )
        {
            for ( std::size_t iB = iA + 1; iB < PolygonValue.size(); ++iB )
            {
                const auto vecArea = Cross( PolygonValue[iA] - vecOrigin, PolygonValue[iB] - vecOrigin );

                if ( Dot( vecArea, vecArea ) > Dot( vecNormal, vecNormal ) )
                    vecNormal = vecArea;
            }
        }

        if ( vecNormal == Vec3{} )
            return false;

        if ( Dot( vecNormal, Brush.Faces()[iLoopIndex].Plane.vecNormal ) < 0 )
            vecNormal = vecNormal * -1;

        const double dblSlab = dblTolerance * ( std::abs( vecNormal.dblX ) + std::abs( vecNormal.dblY ) + std::abs( vecNormal.dblZ ) );
        const double dblSpatialSlab = std::sqrt( 3.0 * Dot( vecNormal, vecNormal ) ) * dblTolerance;

        for ( const auto iCorner : Brush.Faces()[iLoopIndex].Winding )
            if ( std::abs( Dot( vecNormal, Brush.Vertices()[iCorner] - vecOrigin ) ) > dblSpatialSlab )
                return false;

        for ( std::size_t iInnerIndex = 0; iInnerIndex < Faces.size(); ++iInnerIndex )
        {
            for ( auto vecPoint : Faces[iInnerIndex].PolygonValue )
            {
                const double dblDistance = Dot( vecNormal, vecPoint - vecOrigin );

                if ( dblDistance > dblSlab || ( iInnerIndex == iLoopIndex && dblDistance < -dblSlab ) )
                    return false;
            }
        }

        const bool bReversed = Dot( Cross( PolygonValue[1] - vecOrigin, PolygonValue[2] - PolygonValue[1] ), vecNormal ) < 0;
        const auto fnCorner = [&]( std::size_t iInnerIndex )
        {
            iInnerIndex %= PolygonValue.size();

            return PolygonValue[bReversed ? PolygonValue.size() - 1 - iInnerIndex : iInnerIndex];
        };

        const auto iFirst = Edges.size();

        for ( std::size_t iInnerIndex = 0; iInnerIndex < PolygonValue.size(); ++iInnerIndex )
        {
            const auto vecA = fnCorner( iInnerIndex );
            const auto vecB = fnCorner( iInnerIndex + 1 );

            for ( std::size_t iThirdIndex = 2; iThirdIndex < PolygonValue.size(); ++iThirdIndex )
                if ( !( Dot( Cross( vecB - vecA, fnCorner( iInnerIndex + iThirdIndex ) - vecA ), vecNormal ) > 0 ) )
                    return false;

            Edges.push_back( { iLoopIndex, iFirst + ( iInnerIndex + 1 ) % PolygonValue.size(), vecA, vecB } );
        }
    }

    vector<std::tuple<double, std::size_t, std::size_t>> Candidates;

    for ( std::size_t iLoopIndex = 0; iLoopIndex < Edges.size(); ++iLoopIndex )
    {
        for ( std::size_t iInnerIndex = 0; iInnerIndex < iLoopIndex; ++iInnerIndex )
        {
            if ( Edges[iLoopIndex].iFace == Edges[iInnerIndex].iFace )
                continue;

            const auto dblGap = std::max( MaxComponent( Edges[iLoopIndex].vecFrom - Edges[iInnerIndex].vecTo ), MaxComponent( Edges[iLoopIndex].vecTo - Edges[iInnerIndex].vecFrom ) );

            if ( dblGap <= dblTolerance )
                Candidates.emplace_back( dblGap, iLoopIndex, iInnerIndex );
        }
    }

    std::ranges::sort( Candidates );
    vector<bool> Matched( nCornerCount );
    vector<std::size_t> Vertices( nCornerCount );
    std::iota( Vertices.begin(), Vertices.end(), 0 );
    const auto fnRoot = [&]( std::size_t iV )
    {
        while ( iV != Vertices[iV] )
        {
            Vertices[iV] = Vertices[Vertices[iV]];
            iV = Vertices[iV];
        }

        return iV;
    };

    std::size_t iPairs{};

    for ( const auto &[dblGap, iLoopIndex, iInnerIndex] : Candidates )
    {
        if ( Matched[iLoopIndex] || Matched[iInnerIndex] )
            continue;

        Matched[iLoopIndex] = Matched[iInnerIndex] = true;
        Vertices[fnRoot( iLoopIndex )] = fnRoot( Edges[iInnerIndex].iNext );
        Vertices[fnRoot( iInnerIndex )] = fnRoot( Edges[iLoopIndex].iNext );
        ++iPairs;
    }

    if ( 2 * iPairs != nCornerCount )
        return false;

    std::size_t nVertexCount{};

    for ( std::size_t iLoopIndex = 0; iLoopIndex < nCornerCount; ++iLoopIndex )
    {
        if ( fnRoot( iLoopIndex ) == fnRoot( Edges[iLoopIndex].iNext ) )
            return false;

        nVertexCount += fnRoot( iLoopIndex ) == iLoopIndex;
    }

    return nVertexCount + Faces.size() == iPairs + 2 && SurfacesAgree( Faces, Brush, dblTolerance );
}

bool SharedCacheMatches( const vector<StoredFace_t> &Faces, const CBrush &Brush )
{
    vector<Vec3> Points;
    CornerFaces Incident;
    vector<vector<std::size_t>> Windings( Faces.size() );

    for ( std::size_t iLoopIndex = 0; iLoopIndex < Faces.size(); ++iLoopIndex )
    {
        if ( Faces[iLoopIndex].PolygonValue.size() != Brush.Faces()[iLoopIndex].Winding.size() )
            return false;

        for ( auto vecPoint : Faces[iLoopIndex].PolygonValue )
        {
            const auto Found = std::ranges::find( Points, vecPoint );
            const auto iIndex = std::size_t( Found - Points.begin() );

            if ( Found == Points.end() )
            {
                Points.push_back( vecPoint );
                Incident.emplace_back();
            }

            Incident[iIndex].push_back( iLoopIndex );
            Windings[iLoopIndex].push_back( iIndex );
        }
    }

    const auto Target = IncidentFaces( Brush );

    if ( Points.size() != Target.size() )
        return false;

    const auto dblTolerance = PositionTolerance( Brush );
    vector<std::size_t> Corresponding;

    for ( std::size_t iLoopIndex = 0; iLoopIndex < Points.size(); ++iLoopIndex )
    {
        const auto Found = std::ranges::find( Target, Incident[iLoopIndex] );
        const auto iIndex = std::size_t( Found - Target.begin() );

        if ( Found == Target.end() || std::ranges::find( Corresponding, iIndex ) != Corresponding.end() || MaxComponent( Points[iLoopIndex] - Brush.Vertices()[iIndex] ) > dblTolerance )
            return false;

        Corresponding.push_back( iIndex );
    }

    for ( std::size_t iLoopIndex = 0; iLoopIndex < Faces.size(); ++iLoopIndex )
    {
        const auto &Winding = Brush.Faces()[iLoopIndex].Winding;
        const auto &PolygonValue = Faces[iLoopIndex].PolygonValue;
        const auto Start = std::ranges::find( Winding, Corresponding[Windings[iLoopIndex].front()] );

        if ( Start == Winding.end() )
            return false;

        for ( std::size_t iInnerIndex = 0; iInnerIndex < PolygonValue.size(); ++iInnerIndex )
        {
            if ( Winding[( std::size_t( Start - Winding.begin() ) + Winding.size() - iInnerIndex ) % Winding.size()] != Corresponding[Windings[iLoopIndex][iInnerIndex]] )
                return false;

            const auto iNext = ( iInnerIndex + 1 ) % PolygonValue.size();

            for ( std::size_t iThirdIndex = 0; iThirdIndex < PolygonValue.size(); ++iThirdIndex )
                if ( iThirdIndex != iInnerIndex && iThirdIndex != iNext && !( Dot( Cross( PolygonValue[iNext] - PolygonValue[iInnerIndex], PolygonValue[iThirdIndex] - PolygonValue[iInnerIndex] ), Brush.Faces()[iLoopIndex].Plane.vecNormal ) < 0 ) )
                    return false;
        }
    }

    return true;
}

std::optional<CBrush> RefitHammerWindings( vector<StoredFace_t> &Stored )
{
    auto Alternative = Stored;
    bool bChanged = false;

    for ( auto &Face : Alternative )
    {
        if ( Face.PlanePoints != ConsecutiveAnchors( Face.PolygonValue, 0 ) )
            return {};

        const auto Points = ConsecutiveAnchors( Face.PolygonValue, BestWindingStart( Face.PolygonValue ) );

        if ( Length( AnchorNormal( Points ) ) > 16 * Length( AnchorNormal( Face.PlanePoints ) ) )
        {
            Face.PlanePoints = Points;
            bChanged = true;
        }
    }

    if ( !bChanged )
        return {};

    auto Rebuilt = ConstructBrush( Alternative );

    if ( !Rebuilt || !SharedCacheMatches( Alternative, *Rebuilt ) )
        return {};

    Stored = std::move( Alternative );

    return Rebuilt;
}

class CRMFReader
{
public:
    CRMFReader( string_view strBytes, MapRecovery_t *pRecovery )
        : m_strBytes( strBytes ), m_pRecovery( pRecovery )
    {
    }

    MapFile_t Read()
    {
        if ( m_strBytes.size() > MAX_MAP_FILE_BYTES )
            Fail( "file exceeds the size limit" );

        m_flVersion = Floating();

        if ( m_flVersion != RMF_VERSION && m_flVersion != 2.1f && m_flVersion != 1.8f && m_flVersion != 1.6f && m_flVersion != 0.9f )
            FailAt( 0, "unsupported RMF version; expected 0.9, 1.6, 1.8, 2.1 or 2.2" );

        Signature( "RMF" );

        MapFile_t Map;
        auto &Editor = Map.RMF.emplace();
        const auto nVISGroupCount = m_flVersion == 0.9f ? 0 : Count( 0, MAX_MAP_OBJECTS, 140, "invalid visibility group count" );
        Editor.VISGroupsValue.reserve( nVISGroupCount );

        for ( std::size_t iLoopIndex = 0; iLoopIndex < nVISGroupCount; ++iLoopIndex )
            Editor.VISGroupsValue.push_back( VISGroup() );

        ExpectString( "CMapWorld" );
        Map.WorldHeader = Header();
        try
        {
            Objects( 0, Map.Objects, Map.RetainedBrushes );
            ExpectString( "worldspawn" );
            Editor.WorldClassFields = Raw<4>();
            Editor.iWorldSpawnFlags = Integer();
            Map.WorldProperties = Properties();

            if ( m_flVersion == 0.9f )
            {
                if ( Raw<4>() != array<std::uint8_t, 4>{} || !Remaining().empty() )
                    Fail( "unsupported RMF 0.9 world trailer" );

                return Map;
            }

            Editor.WorldTrailingFields = Raw<12>();
            const auto nPathCount = Count( 0, MAX_MAP_OBJECTS, 264, "invalid path count" );
            Editor.Paths.reserve( nPathCount );

            for ( std::size_t iLoopIndex = 0; iLoopIndex < nPathCount; ++iLoopIndex )
                Editor.Paths.push_back( Path() );

            if ( !Remaining().empty() )
                Editor.Cameras = Cameras();

            if ( !Remaining().empty() )
                Fail( "unexpected bytes after camera records" );
        }
        catch ( const RMFFailure_t &Failure )
        {
            if ( !m_pRecovery )
                throw;

            m_pRecovery->Incomplete( Failure.Error.strMessage, m_iOffset );
        }

        return Map;
    }

private:
    string_view Remaining() const
    {
        return m_strBytes.substr( m_iOffset );
    }

    [[noreturn]] void Fail( string_view strReason ) const
    {
        FailAt( m_iOffset, strReason );
    }

    string_view Take( std::size_t nSize )
    {
        if ( nSize > Remaining().size() )
            Fail( "truncated record" );

        const auto strResult = m_strBytes.substr( m_iOffset, nSize );
        m_iOffset += nSize;

        return strResult;
    }

    template <std::size_t nSize>
    array<std::uint8_t, nSize> Raw()
    {
        array<std::uint8_t, nSize> ResultValue{};
        const auto strData = Take( nSize );
        std::copy_n( strData.begin(), nSize, ResultValue.begin() );

        return ResultValue;
    }

    std::uint32_t Word()
    {
        const auto BytesValue = Raw<4>();
        std::uint32_t iResult{};

        for ( std::size_t iLoopIndex = 0; iLoopIndex < BytesValue.size(); ++iLoopIndex )
            iResult |= std::uint32_t( BytesValue[iLoopIndex] ) << ( 8 * iLoopIndex );

        return iResult;
    }

    std::int32_t Integer()
    {
        return std::bit_cast<std::int32_t>( Word() );
    }

    float Floating()
    {
        const auto flResult = std::bit_cast<float>( Word() );

        if ( !std::isfinite( flResult ) )
        {
            if ( !m_pRecovery || !m_bInSolid )
                FailAt( m_iOffset - sizeof( flResult ), "nonfinite number" );

            m_bInvalidNumber = true;

            return 0;
        }

        return flResult;
    }

    Vec3 Point()
    {
        return { Floating(), Floating(), Floating() };
    }

    std::size_t Count( std::size_t iMinimum, std::size_t nLimit, std::size_t nRecordBytes,
                       string_view strReason )
    {
        const auto iStart = m_iOffset;
        const auto nSignedCount = Integer();

        if ( nSignedCount < 0 )
            FailAt( iStart, strReason );

        const auto iAmount = std::size_t( nSignedCount );

        if ( iAmount < iMinimum || iAmount > nLimit || iAmount > Remaining().size() / nRecordBytes )
            FailAt( iStart, strReason );

        return iAmount;
    }

    std::string Prefixed()
    {
        auto strValue = Take( Raw<1>()[0] );

        if ( !strValue.empty() && strValue.back() == '\0' )
            strValue.remove_suffix( 1 );

        if ( strValue.find( '\0' ) != string_view::npos )
            Fail( "embedded NUL in a length-prefixed string" );

        return std::string( strValue );
    }

    std::string Fixed( std::size_t nSize )
    {
        const auto strValue = Take( nSize );
        const auto iEnd = strValue.find( '\0' );

        if ( iEnd == string_view::npos )
            FailAt( m_iOffset - nSize, "unterminated fixed-width string" );

        return std::string( strValue.substr( 0, iEnd ) );
    }

    void Signature( string_view strExpected )
    {
        if ( Take( strExpected.size() ) != strExpected )
            FailAt( m_iOffset - strExpected.size(), "unexpected file signature or trailer" );
    }

    void ExpectString( string_view strExpected )
    {
        const auto iStart = m_iOffset;

        if ( Prefixed() != strExpected )
            FailAt( iStart, "expected " + std::string( strExpected ) );
    }

    MapObjectHeader_t Header()
    {
        if ( m_flVersion == 0.9f )
        {
            if ( Integer() != 8 || Raw<8>() != array<std::uint8_t, 8>{} )
                Fail( "unsupported RMF 0.9 object mask" );

            return { 0, Raw<3>() };
        }

        return { Integer(), Raw<3>() };
    }

    MapProperties Properties()
    {
        const auto nSize = Count( 0, std::min( MAX_RECORD_PROPERTIES, MAX_MAP_PROPERTIES - m_iPropertiesRead ), 2, "invalid property count" );
        m_iPropertiesRead += nSize;

        MapProperties ResultValue;
        ResultValue.reserve( nSize );

        for ( std::size_t iLoopIndex = 0; iLoopIndex < nSize; ++iLoopIndex )
        {
            auto strKey = Prefixed();
            auto strValue = Prefixed();
            ResultValue.emplace_back( std::move( strKey ), std::move( strValue ) );
        }

        return ResultValue;
    }

    MapVISGroup_t VISGroup()
    {
        auto strName = Fixed( 128 );
        const auto Color = Raw<4>();
        const auto iID = Integer();
        const auto iVisible = Raw<1>()[0];

        if ( iVisible > 1 )
            FailAt( m_iOffset - 1, "invalid visibility value" );

        return { std::move( strName ), Color, iID, iVisible != 0, Raw<3>() };
    }

    void RecordObject()
    {
        CheckImportCancellation();

        if ( !ReserveBudget( m_iObjectsRead, 1, MAX_MAP_OBJECTS ) )
            Fail( "map object limit exceeded" );
    }

    void Objects( std::size_t iDepth, vector<MapObject_t> &ResultValue, vector<MapRetainedBrush_t> &Retained )
    {
        const auto nSize = Count( 0, MAX_MAP_OBJECTS - m_iObjectsRead, 21, "invalid child object count" );
        for ( std::size_t iLoopIndex = 0; iLoopIndex < nSize; ++iLoopIndex )
        {
            const auto iStart = m_iOffset;
            const auto strTag = Prefixed();
            RecordObject();

            if ( strTag == "CMapSolid" )
            {
                if ( auto Brush = Solid( Retained, iLoopIndex ) )
                    ResultValue.push_back( { std::move( *Brush ) } );
            }
            else if ( strTag == "CMapEntity" )
            {
                auto &Owner = std::get<MapEntity_t>( ResultValue.emplace_back( MapEntity_t{} ).Data );
                Entity( Owner );
            }
            else if ( strTag == "CMapGroup" )
            {
                if ( iDepth == MAX_MAP_GROUP_DEPTH )
                    FailAt( iStart, "group nesting limit exceeded" );

                auto &Group = std::get<MapGroup_t>( ResultValue.emplace_back( MapGroup_t{ Header(), {} } ).Data );
                Objects( iDepth + 1, Group.Objects, Group.RetainedBrushes );
            }
            else
            {
                FailAt( iStart, "unsupported map object type" );
            }
        }
    }

    void Entity( MapEntity_t &ResultValue )
    {
        const auto iStart = m_iOffset;
        ResultValue.Header = Header();
        const auto nSize = Count( 0, MAX_MAP_OBJECTS - m_iObjectsRead, m_pRecovery ? 25 : 25 + 4 * MinimumFaceSize(),
                                  "invalid entity brush count" );

        for ( std::size_t iLoopIndex = 0; iLoopIndex < nSize; ++iLoopIndex )
        {
            ExpectString( "CMapSolid" );
            RecordObject();

            if ( auto Brush = Solid( ResultValue.RetainedBrushes, iLoopIndex ) )
                ResultValue.Solids.push_back( std::move( *Brush ) );
        }

        ResultValue.strClassName = Prefixed();

        if ( ResultValue.strClassName.empty() )
        {
            if ( !m_pRecovery )
                Fail( "empty entity classname" );

            m_pRecovery->Incomplete( "Missing RMF entity classname.", iStart );
        }

        ResultValue.RMFClassFields = Raw<4>();
        ResultValue.RMFSpawnFlags = Integer();
        ResultValue.Properties = Properties();
        ReadEntityComments( ResultValue );

        if ( m_flVersion == 0.9f )
        {
            const auto Flags = Raw<2>();
            std::ranges::copy( Flags, ResultValue.RMFPointFields.end() - Flags.size() );
        }
        else
        {
            ResultValue.RMFPointFields = Raw<14>();
        }

        ResultValue.RMFOrigin = Point();
        ResultValue.RMFTrailingFields = Raw<4>();

        for ( auto &Record : ResultValue.RetainedBrushes )
            Record.strProblem += " Owner " + ResultValue.strClassName + " at RMF byte " + std::to_string( iStart ) + ". ";
    }

    std::size_t MinimumFaceSize() const
    {
        if ( m_flVersion == 0.9f )
            return 64 + 6 * POINT_BYTES;

        if ( m_flVersion == 1.6f )
            return 68 + 6 * POINT_BYTES;

        if ( m_flVersion < RMF_VERSION )
            return 300 + 6 * POINT_BYTES;

        return 324 + 6 * POINT_BYTES;
    }

    StoredFace_t Face( std::size_t nFaceCount )
    {
        StoredFace_t ResultValue;

        if ( m_flVersion == RMF_VERSION )
        {
            ResultValue.Texture.strName = Fixed( 256 );
            ResultValue.Fields.RMFTextureFields = Raw<4>();
            ResultValue.Texture.vecUAxis = Point();
            ResultValue.Texture.vecOffset.dblX = Floating();
            ResultValue.Texture.vecVAxis = Point();
            ResultValue.Texture.vecOffset.dblY = Floating();
            ResultValue.Texture.dblRotation = Floating();
        }
        else
        {
            ResultValue.Texture.strName = Fixed( m_flVersion >= 1.8f ? 260 : 40 );
            ResultValue.Texture.dblRotation = Floating();
            ResultValue.Texture.vecOffset = { Floating(), Floating() };
        }

        ResultValue.Texture.vecScale = { Floating(), Floating() };

        if ( m_flVersion == 1.6f )
        {
            const auto Alignment = Raw<4>();
            std::ranges::copy( Alignment, ResultValue.Fields.RMFSurfaceFields.begin() );
        }
        else if ( m_flVersion != 0.9f )
        {
            ResultValue.Fields.RMFSurfaceFields = Raw<16>();
        }

        const auto nSize = Count( m_pRecovery ? 0 : 3, m_pRecovery ? CBrush::MAX_FACES : nFaceCount - 1, POINT_BYTES, "invalid face winding count" );
        ResultValue.PolygonValue.reserve( nSize );

        for ( std::size_t iLoopIndex = 0; iLoopIndex < nSize; ++iLoopIndex )
            ResultValue.PolygonValue.push_back( Point() );

        ResultValue.PlanePoints = { Point(), Point(), Point() };

        if ( m_flVersion != RMF_VERSION )
        {
            const auto &P = ResultValue.PlanePoints;
            const auto Axes = TextureProjection_t::ForNormal( Cross( P[2] - P[0], P[1] - P[0] ) );
            const auto Rotation = BrushTransform_t::Rotation( Cross( Axes.vecVAxis, Axes.vecUAxis ) * ResultValue.Texture.dblRotation );
            ResultValue.Texture.vecUAxis = Rotation.Apply( Axes.vecUAxis );
            ResultValue.Texture.vecVAxis = Rotation.Apply( Axes.vecVAxis );
        }

        return ResultValue;
    }

    std::optional<MapSolid_t> Solid( vector<MapRetainedBrush_t> &Retained, std::size_t iOrder )
    {
        const auto iStart = m_iOffset;
        const auto ObjectHeader = Header();

        if ( Integer() != 0 )
            FailAt( m_iOffset - 4, "unsupported child record in a solid" );

        const auto nSize = Count( m_pRecovery ? 0 : 4, CBrush::MAX_FACES, m_pRecovery ? MinimumFaceSize() - 3 * POINT_BYTES : MinimumFaceSize(), "invalid solid face count" );

        if ( !ReserveBudget( m_iPlaneWork, nSize * nSize * nSize, MAX_MAP_PLANE_WORK ) )
            FailAt( iStart, "brush geometry budget exceeded" );

        vector<StoredFace_t> Stored;
        Stored.reserve( nSize );
        m_bInSolid = true;
        m_bInvalidNumber = false;

        const auto fnRetain = [&]( const std::string &strReason ) -> std::optional<MapSolid_t>
        {
            auto &Record = Retained.emplace_back();
            Record.Header = ObjectHeader;
            Record.bOpaque = m_bInvalidNumber;

            for ( const auto &Face : Stored )
            {
                Record.Faces.push_back( { Face.PlanePoints, Face.Texture } );
                Record.Loops.push_back( { Face.PolygonValue, {}, {}, Face.Fields } );
            }

            m_pRecovery->Retain( Record, "RMF byte " + std::to_string( iStart ) + ", brush " + std::to_string( iOrder + 1 ) + ". " + strReason, iStart, m_iOffset, iOrder );

            return {};
        };

        try
        {
            for ( std::size_t iLoopIndex = 0; iLoopIndex < nSize; ++iLoopIndex )
                Stored.push_back( Face( nSize ) );
        }
        catch ( const RMFFailure_t &Failure )
        {
            if ( m_pRecovery )
            {
                fnRetain( Failure.Error.strMessage );
                Retained.back().bOpaque = true;
                m_pRecovery->Incomplete( Failure.Error.strMessage, iStart );
            }

            throw;
        }

        m_bInSolid = false;

        if ( m_pRecovery && ( m_bInvalidNumber || nSize < 4 || std::ranges::any_of( Stored, []( const auto &Face )
                                                                                    {
                                                                                        return Face.PolygonValue.size() < 3;
                                                                                    } ) ) )
            return fnRetain( m_bInvalidNumber ? "Non-finite face value." : "Missing face or incomplete winding." );

        auto Brush = ConstructBrush( Stored );

        // Peter: A thin solid's rounded winding center can be outside an
        // anchor plane. Only trust clockwise loops if the entire closed
        // cache matches the reconstructed corners, incidence and turns.
        if ( !Brush && m_flVersion == RMF_VERSION && ReserveBudget( m_iPlaneWork, nSize * nSize * nSize, MAX_MAP_PLANE_WORK ) )
        {
            auto Alternative = ConstructBrush( Stored, Orientation::Clockwise );

            if ( Alternative && SharedCacheMatches( Stored, *Alternative ) )
                Brush = std::move( Alternative );
        }

        vector<MapFaceFields_t> Fields;
        Fields.reserve( nSize );
        const auto fnFirstMismatch = [&]( std::span<const Vec3> Vertices, double dblTolerance )
        {
            std::size_t iLoopIndex{};

            while ( iLoopIndex < nSize && MapWindingMatches( Stored[iLoopIndex].PolygonValue, Vertices, Brush->Faces()[iLoopIndex], dblTolerance ) )
                ++iLoopIndex;

            return iLoopIndex;
        };

        auto iMismatch = Brush ? fnFirstMismatch( Brush->Vertices(), m_flVersion == RMF_VERSION ? PositionTolerance( *Brush )
                                                                                                : MAX_POSITION_DRIFT )
                               : 0;

        if ( Brush && iMismatch != nSize && m_flVersion >= 1.6f && m_flVersion < RMF_VERSION )
        {
            auto Snapped = Brush->Vertices();

            for ( auto &vecVertex : Snapped )
                vecVertex = { std::round( vecVertex.dblX ), std::round( vecVertex.dblY ), std::round( vecVertex.dblZ ) };

            if ( fnFirstMismatch( Snapped, 0 ) == nSize )
                iMismatch = nSize;
        }

        if ( iMismatch != nSize && !( Brush && m_flVersion == RMF_VERSION && ConsistentFaceCache( Stored, *Brush ) ) )
        {
            std::optional<CBrush> Refit;

            if ( m_flVersion == RMF_VERSION && ReserveBudget( m_iPlaneWork, nSize * nSize * nSize, MAX_MAP_PLANE_WORK ) )
                Refit = RefitHammerWindings( Stored );

            if ( !Refit && m_pRecovery )
                return fnRetain( Brush ? "Stored winding disagrees with plane on face " + std::to_string( iMismatch + 1 ) + "." : "Invalid solid, plane or texture projection." );

            if ( !Refit )
            {
                if ( !Brush )
                    FailAt( iStart, "brush planes or texture projection do not form a valid solid" );

                FailAt( iStart, "stored face vertices disagree with brush planes on face " + std::to_string( iMismatch + 1 ) + "; the cached faces do not describe the same closed convex solid" );
            }

            Brush = std::move( Refit );
        }

        for ( std::size_t iLoopIndex = 0; iLoopIndex < nSize; ++iLoopIndex )
        {
            Fields.push_back( Stored[iLoopIndex].Fields );
        }

        MapSolid_t ResultValue{ std::move( *Brush ), ObjectHeader, std::move( Fields ) };

        for ( const auto &Face : Stored )
            ResultValue.SourcePlanePoints.push_back( Face.PlanePoints );

        return ResultValue;
    }

    MapPath_t Path()
    {
        MapPath_t ResultValue;
        ResultValue.strName = Fixed( 128 );
        ResultValue.strClassName = Fixed( 128 );
        ResultValue.iType = Integer();
        const auto nSize = Count( 0, MAX_MAP_OBJECTS - m_iPathNodesRead, 148, "invalid path node count" );
        m_iPathNodesRead += nSize;
        ResultValue.Nodes.reserve( nSize );

        for ( std::size_t iLoopIndex = 0; iLoopIndex < nSize; ++iLoopIndex )
            ResultValue.Nodes.push_back( { Point(), Integer(), Fixed( 128 ), Properties() } );

        return ResultValue;
    }

    MapCameras_t Cameras()
    {
        Signature( CAMERA_TAG );

        MapCameras_t ResultValue;
        ResultValue.flVersion = Floating();
        ResultValue.iActive = Integer();
        const auto nSize = Count( 0, MAX_MAP_OBJECTS, 2 * POINT_BYTES, "invalid camera count" );

        if ( ResultValue.iActive < -1 || ( ResultValue.iActive >= 0 && std::size_t( ResultValue.iActive ) >= std::max( nSize, std::size_t( 1 ) ) ) )
            Fail( "active camera index out of range" );

        ResultValue.Cameras.reserve( nSize );

        for ( std::size_t iLoopIndex = 0; iLoopIndex < nSize; ++iLoopIndex )
            ResultValue.Cameras.push_back( { Point(), Point() } );

        return ResultValue;
    }

    string_view m_strBytes;
    bool m_bInSolid{};
    bool m_bInvalidNumber{};
    MapRecovery_t *m_pRecovery;
    float m_flVersion{};
    std::size_t m_iOffset{};
    std::size_t m_iObjectsRead{};
    std::size_t m_iPropertiesRead{};
    std::size_t m_iPathNodesRead{};
    std::size_t m_iPlaneWork{};
};

void TrimLeadingSpace( string_view &strText )
{
    const auto iFirst = strText.find_first_not_of( " \t\r\n\v\f" );
    strText.remove_prefix( iFirst == string_view::npos ? strText.size() : iFirst );
}

template <typename Number>
bool ReadNumber( string_view &strText, Number &iResult )
{
    TrimLeadingSpace( strText );

    if ( strText.starts_with( '+' ) )
    {
        strText.remove_prefix( 1 );

        if ( strText.starts_with( '-' ) )
            return false;
    }

    if ( strText.empty() )
        return false;

    const auto [End, Error] = std::from_chars( strText.data(), strText.data() + strText.size(), iResult );

    if ( Error != std::errc{} )
        return false;

    strText.remove_prefix( std::size_t( End - strText.data() ) );

    return strText.empty() || strText.find_first_of( " \t\r\n\v\f" ) == 0;
}

std::optional<Vec3> ParseOrigin( string_view strText )
{
    Vec3 vecResult;

    if ( !ReadNumber( strText, vecResult.dblX ) || !ReadNumber( strText, vecResult.dblY ) ||
         !ReadNumber( strText, vecResult.dblZ ) || !IsFinite( vecResult ) )
        return {};

    TrimLeadingSpace( strText );

    return strText.empty() ? std::optional{ vecResult } : std::nullopt;
}

std::optional<std::int32_t> ParseFlags( string_view strText )
{
    std::int64_t iResult{};

    if ( !ReadNumber( strText, iResult ) || iResult < std::numeric_limits<std::int32_t>::min() ||
         iResult > std::numeric_limits<std::uint32_t>::max() )
        return {};

    TrimLeadingSpace( strText );

    if ( !strText.empty() )
        return {};

    return std::bit_cast<std::int32_t>( static_cast<std::uint32_t>( iResult ) );
}

class CRMFWriter
{
public:
    std::string Write( const MapFile_t &Map, std::string &strNotice )
    {
        auto strBytes = Serialize( Map, strNotice );

        if ( strNotice.empty() || !m_Openings.HasMovedEdge() )
            return strBytes;

        // Peter: Keep the first bytes and their warning together unless
        // the whole map passes the second fit without any warning.
        CRMFWriter Retry;
        Retry.m_bRefine = true;
        Retry.m_iPlaneWork = m_iPlaneWork;
        std::string strAlternativeNotice;

        try
        {
            auto strAlternative = Retry.Serialize( Map, strAlternativeNotice );

            if ( strAlternativeNotice.empty() )
            {
                strNotice.clear();

                return strAlternative;
            }
        }
        catch ( const RMFFailure_t & )
        {
            return strBytes;
        }

        return strBytes;
    }

private:
    std::string Serialize( const MapFile_t &Map, std::string &strNotice )
    {
        RequireSolidGeometry( Map.RetainedBrushes );
        const MapRMFData_t Empty;
        const auto &Editor = Map.RMF ? *Map.RMF : Empty;
        Floating( RMF_VERSION );
        Append( "RMF" );
        Count( Editor.VISGroupsValue.size(), MAX_MAP_OBJECTS, "visibility group limit exceeded" );

        for ( const auto &Group : Editor.VISGroupsValue )
            VISGroup( Group );

        Prefixed( "CMapWorld" );
        Header( Map.WorldHeader );
        Objects( Map.Objects, 0 );

        if ( auto strIssue = m_Openings.Check( strNotice ); !strIssue.empty() )
            Fail( strIssue );

        Prefixed( "worldspawn" );
        Raw( Editor.WorldClassFields );
        Integer( Map.RMF ? Editor.iWorldSpawnFlags : DerivedFlags( Map.WorldProperties ) );
        Properties( TerrainWorldProperties( Map ) );
        Raw( Editor.WorldTrailingFields );

        Count( Editor.Paths.size(), MAX_MAP_OBJECTS, "path limit exceeded" );

        for ( const auto &Candidate : Editor.Paths )
            Path( Candidate );

        if ( Editor.Cameras )
            Cameras( *Editor.Cameras );

        return std::move( m_strBytes );
    }

    [[noreturn]] void Fail( string_view strReason ) const
    {
        FailAt( m_strBytes.size(), strReason );
    }

    void RequireSolidGeometry( const vector<MapRetainedBrush_t> &Records ) const
    {
        if ( !Records.empty() )
            Fail( "the retained MAP brush from line " + std::to_string( Records.front().iLine ) + " has no volume. Save as MAP to preserve its planes, or remove it in Check for Problems before saving RMF." );
    }

    void Capacity( std::size_t iExtra ) const
    {
        if ( iExtra > MAX_MAP_FILE_BYTES - m_strBytes.size() )
            Fail( "file exceeds the size limit" );
    }

    void Append( string_view strBytes )
    {
        Capacity( strBytes.size() );
        m_strBytes.append( strBytes );
    }

    template <std::size_t nSize>
    void Raw( const array<std::uint8_t, nSize> &BytesValue )
    {
        Append( string_view( reinterpret_cast<const char *>( BytesValue.data() ), nSize ) );
    }

    void Word( std::uint32_t iValue )
    {
        Raw( array{ std::uint8_t( iValue ), std::uint8_t( iValue >> 8 ),
                    std::uint8_t( iValue >> 16 ), std::uint8_t( iValue >> 24 ) } );
    }

    void Integer( std::int32_t iValue )
    {
        Word( std::bit_cast<std::uint32_t>( iValue ) );
    }

    float Narrow( double dblValue ) const
    {
        if ( !std::isfinite( dblValue ) || std::abs( dblValue ) > std::numeric_limits<float>::max() )
            Fail( "number out of float32 range" );

        const auto flNarrowed = static_cast<float>( dblValue );

        if ( dblValue != 0 && flNarrowed == 0 )
            Fail( "number underflows float32" );

        return flNarrowed;
    }

    void Floating( double dblValue )
    {
        Word( std::bit_cast<std::uint32_t>( Narrow( dblValue ) ) );
    }

    Vec3 Narrowed( Vec3 vecPoint ) const
    {
        return { Narrow( vecPoint.dblX ), Narrow( vecPoint.dblY ), Narrow( vecPoint.dblZ ) };
    }

    void Point( Vec3 vecValue )
    {
        Floating( vecValue.dblX );
        Floating( vecValue.dblY );
        Floating( vecValue.dblZ );
    }

    void Position( Vec3 vecValue )
    {
        const auto vecRounded = Narrowed( vecValue );

        if ( MaxComponent( vecValue - vecRounded ) > MAX_POSITION_DRIFT )
            Fail( "position changes at float32 precision" );

        Point( vecRounded );
    }

    void Count( std::size_t nSize, std::size_t nLimit, string_view strReason )
    {
        if ( nSize > nLimit )
            Fail( strReason );

        Integer( static_cast<std::int32_t>( nSize ) );
    }

    void Prefixed( string_view strValue )
    {
        if ( strValue.size() >= 255 || strValue.find( '\0' ) != string_view::npos )
            Fail( "invalid or overlong length-prefixed string (254 byte limit)" );

        Raw( array{ std::uint8_t( strValue.size() + 1 ) } );
        Append( strValue );
        Append( string_view( "\0", 1 ) );
    }

    void Fixed( string_view strValue, std::size_t nWidth )
    {
        if ( strValue.size() >= nWidth || strValue.find( '\0' ) != string_view::npos )
            Fail( "invalid or overlong fixed-width string" );

        Capacity( nWidth );
        m_strBytes.append( strValue );
        m_strBytes.append( nWidth - strValue.size(), '\0' );
    }

    void Header( const MapObjectHeader_t &Value )
    {
        Integer( Value.iVISGroupID );
        Raw( Value.Color );
    }

    void Properties( const MapProperties &Values )
    {
        Count( Values.size(), std::min( MAX_RECORD_PROPERTIES, MAX_MAP_PROPERTIES - m_iPropertiesWritten ), "property limit exceeded" );
        m_iPropertiesWritten += Values.size();

        for ( const auto &[strKey, strValue] : Values )
        {
            Prefixed( strKey );
            Prefixed( strValue );
        }
    }

    void VISGroup( const MapVISGroup_t &Group )
    {
        Fixed( Group.strName, 128 );
        Raw( Group.Color );
        Integer( Group.iID );
        Raw( array{ std::uint8_t( Group.bVisible ) } );
        Raw( Group.Reserved );
    }

    template <typename Number, typename Parse>
    Number DeriveProperty( const MapProperties &Values, string_view strName, Parse fnParse ) const
    {
        std::optional<Number> Property;

        for ( const auto &[strKey, strValue] : Values )
        {
            if ( strKey != strName )
                continue;

            const auto Candidate = fnParse( strValue );

            if ( !Candidate )
                Fail( "invalid " + std::string( strName ) + " property for RMF" );

            if ( Property && *Property != *Candidate )
                Fail( "conflicting " + std::string( strName ) + " properties for RMF" );

            Property = Candidate;
        }

        return Property.value_or( Number{} );
    }

    std::int32_t DerivedFlags( const MapProperties &Values ) const
    {
        return DeriveProperty<std::int32_t>( Values, "spawnflags", ParseFlags );
    }

    void RecordObject()
    {
        if ( !ReserveBudget( m_iObjectsWritten, 1, MAX_MAP_OBJECTS ) )
            Fail( "map object limit exceeded" );
    }

    void Objects( const vector<MapObject_t> &Values, std::size_t iDepth )
    {
        Count( Values.size(), MAX_MAP_OBJECTS - m_iObjectsWritten, "invalid child object count" );

        for ( const auto &Object : Values )
        {
            if ( const auto *pBrush = std::get_if<MapSolid_t>( &Object.Data ) )
            {
                Solid( *pBrush );
            }
            else if ( const auto *pModel = std::get_if<MapEntity_t>( &Object.Data ) )
            {
                Entity( *pModel );
            }
            else
            {
                if ( iDepth == MAX_MAP_GROUP_DEPTH )
                    Fail( "group nesting limit exceeded" );

                const auto &Group = std::get<MapGroup_t>( Object.Data );
                RecordObject();
                Prefixed( "CMapGroup" );
                Header( Group.Header );
                Objects( Group.Objects, iDepth + 1 );
            }
        }
    }

    void Entity( const MapEntity_t &Value )
    {
        RequireSolidGeometry( Value.RetainedBrushes );
        RecordObject();
        Prefixed( "CMapEntity" );
        Header( Value.Header );
        Count( Value.Solids.size(), MAX_MAP_OBJECTS - m_iObjectsWritten, "invalid entity brush count" );

        for ( const auto &Brush : Value.Solids )
            Solid( Brush );

        if ( Value.strClassName.empty() )
            Fail( "empty entity classname" );

        Prefixed( Value.strClassName );
        Raw( Value.RMFClassFields );
        Integer( Value.RMFSpawnFlags ? *Value.RMFSpawnFlags : DerivedFlags( Value.Properties ) );

        if ( Value.strEditorComments.empty() )
            Properties( Value.Properties );
        else
            Properties( PropertiesWithComments( Value ) );

        Raw( Value.RMFPointFields );
        Position( Value.RMFOrigin ? *Value.RMFOrigin : DeriveProperty<Vec3>( Value.Properties, "origin", ParseOrigin ) );
        Raw( Value.RMFTrailingFields );
    }

    array<Vec3, 3> PlanePoints( const vector<Vec3> &PolygonValue ) const
    {
        double dblLargestArea{};
        array<Vec3, 3> ResultValue{};

        for ( std::size_t iLoopIndex = 1; iLoopIndex + 1 < PolygonValue.size(); ++iLoopIndex )
        {
            for ( std::size_t iInnerIndex = iLoopIndex + 1; iInnerIndex < PolygonValue.size(); ++iInnerIndex )
            {
                const auto vecArea = Cross( PolygonValue[iLoopIndex] - PolygonValue.front(), PolygonValue[iInnerIndex] - PolygonValue.front() );
                const double dblSize = std::hypot( vecArea.dblX, vecArea.dblY, vecArea.dblZ );

                if ( dblSize > dblLargestArea )
                {
                    dblLargestArea = dblSize;
                    ResultValue = { PolygonValue.front(), PolygonValue[iLoopIndex], PolygonValue[iInnerIndex] };
                }
            }
        }

        return ResultValue;
    }

    StoredFace_t PrepareFace( const CBrush &Brush, std::size_t iIndex, MapFaceFields_t Fields ) const
    {
        const auto &Face = Brush.Faces()[iIndex];
        auto Texture = Face.Texture;
        Texture.vecUAxis = Narrowed( Texture.vecUAxis );
        Texture.vecVAxis = Narrowed( Texture.vecVAxis );
        Texture.vecOffset = { Narrow( Texture.vecOffset.dblX ), Narrow( Texture.vecOffset.dblY ) };
        Texture.vecScale = { Narrow( Texture.vecScale.dblX ), Narrow( Texture.vecScale.dblY ) };

        vector<Vec3> PolygonValue;
        PolygonValue.reserve( Face.Winding.size() );

        for ( auto Corner = Face.Winding.rbegin(); Corner != Face.Winding.rend(); ++Corner )
            PolygonValue.push_back( Narrowed( Brush.Vertices()[*Corner] ) );

        auto Points = SharedPlanePoints( Face.Plane, PlanePoints( PolygonValue ) );

        if ( Dot( Cross( Points[2] - Points[0], Points[1] - Points[0] ), Face.Plane.vecNormal ) <= 0 )
            Points = {};

        const auto flAngle = Narrow( Texture.dblRotation );

        if ( std::abs( Texture.dblRotation - flAngle ) > MAX_ANGLE_DRIFT )
            Fail( "face rotation changes at float32 precision" );

        Texture.dblRotation = flAngle;

        return { std::move( Texture ), Fields, std::move( PolygonValue ), Points };
    }

    void PrepareFacetAnchors( const CBrush &Brush, vector<StoredFace_t> &Faces ) const
    {
        vector<bool> Visited( Faces.size() );

        for ( std::size_t iLoopIndex = 0; iLoopIndex < Faces.size(); ++iLoopIndex )
        {
            if ( Visited[iLoopIndex] )
                continue;

            std::set<std::pair<std::size_t, std::size_t>> Boundary;
            std::size_t nCount = 0;

            for ( std::size_t iInnerIndex = iLoopIndex; iInnerIndex < Faces.size(); ++iInnerIndex )
            {
                const auto &Facet = Brush.Faces()[iInnerIndex];

                if ( Facet.Plane != Brush.Faces()[iLoopIndex].Plane )
                    continue;

                Visited[iInnerIndex] = true;
                ++nCount;

                for ( std::size_t iThirdIndex = 0; iThirdIndex < Facet.Winding.size(); ++iThirdIndex )
                {
                    const auto iStart = Facet.Winding[iThirdIndex];
                    const auto iEnd = Facet.Winding[( iThirdIndex + 1 ) % Facet.Winding.size()];

                    if ( !Boundary.erase( { iEnd, iStart } ) )
                        Boundary.emplace( iStart, iEnd );
                }
            }

            if ( nCount < 2 || Boundary.size() < 3 )
                continue;

            const auto iFirst = Boundary.begin()->first;
            auto iCorner = iFirst;
            vector<Vec3> PolygonValue;

            do
            {
                PolygonValue.push_back( Narrowed( Brush.Vertices()[iCorner] ) );
                const auto EdgeValue = Boundary.lower_bound( { iCorner, 0 } );

                if ( EdgeValue == Boundary.end() || EdgeValue->first != iCorner )
                    break;

                iCorner = EdgeValue->second;
            } while ( iCorner != iFirst && PolygonValue.size() < Boundary.size() );

            if ( iCorner == iFirst && PolygonValue.size() == Boundary.size() )
            {
                std::ranges::reverse( PolygonValue );
                Faces[iLoopIndex].PlanePoints = PlanePoints( PolygonValue );
            }
        }
    }

    void EmitFace( const StoredFace_t &Face )
    {
        Fixed( Face.Texture.strName, 256 );
        Raw( Face.Fields.RMFTextureFields );
        Point( Face.Texture.vecUAxis );
        Floating( Face.Texture.vecOffset.dblX );
        Point( Face.Texture.vecVAxis );
        Floating( Face.Texture.vecOffset.dblY );
        Floating( Face.Texture.dblRotation );
        Floating( Face.Texture.vecScale.dblX );
        Floating( Face.Texture.vecScale.dblY );
        Raw( Face.Fields.RMFSurfaceFields );
        Integer( static_cast<std::int32_t>( Face.PolygonValue.size() ) );

        for ( auto vecVertex : Face.PolygonValue )
            Point( vecVertex );

        for ( auto vecAnchor : Face.PlanePoints )
            Point( vecAnchor );
    }

    void Solid( const MapSolid_t &Value )
    {
        const auto iOrdinal = ++m_iSolidsWritten;

        try
        {
            WriteSolid( Value );
        }
        catch ( RMFFailure_t &Failure )
        {
            if ( const auto *pBrush = std::get_if<CBrush>( &Value.Geometry );
                 pBrush && Failure.Error.strMessage.find( "float32 precision" ) != std::string::npos )
            {
                const auto vecPoint = pBrush->Bounds().vecMins;
                Failure.Error.strMessage += " in brush " + std::to_string( iOrdinal ) + " near (" + std::to_string( vecPoint.dblX ) + ", " + std::to_string( vecPoint.dblY ) + ", " + std::to_string( vecPoint.dblZ ) + "). Save as MAP to preserve this geometry.";
            }

            throw;
        }
    }

    void WriteSolid( const MapSolid_t &Value )
    {
        const auto *pBrush = std::get_if<CBrush>( &Value.Geometry );

        if ( !pBrush )
            Fail( "solid refers to an unresolved document object" );

        RecordObject();
        const auto nSize = pBrush->Faces().size();

        if ( nSize < 4 || nSize > CBrush::MAX_FACES )
            Fail( "invalid solid face count" );

        if ( !Value.FaceFields.empty() && Value.FaceFields.size() != nSize )
            Fail( "face metadata count does not match the solid" );

        if ( !ReserveBudget( m_iPlaneWork, nSize * nSize * nSize, MAX_MAP_PLANE_WORK ) )
            Fail( "brush geometry budget exceeded" );

        vector<StoredFace_t> Faces;
        Faces.reserve( nSize );

        for ( std::size_t iLoopIndex = 0; iLoopIndex < nSize; ++iLoopIndex )
            Faces.push_back( PrepareFace( *pBrush, iLoopIndex, Value.FaceFields.empty() ? MapFaceFields_t{} : Value.FaceFields[iLoopIndex] ) );

        if ( pBrush->HasSubdividedFaces() )
            PrepareFacetAnchors( *pBrush, Faces );

        if ( Value.SourcePlanePoints.size() == nSize )
        {
            for ( std::size_t iLoopIndex = 0; iLoopIndex < nSize; ++iLoopIndex )
            {
                auto Points = Value.SourcePlanePoints[iLoopIndex];
                const auto &Plane = pBrush->Faces()[iLoopIndex].Plane;

                if ( !SourcePlaneMatches( Points, Plane ) || !std::ranges::all_of( Points, []( Vec3 vecP )
                                                                                   {
                                                                                       if ( MaxComponent( vecP ) > std::numeric_limits<float>::max() )
                                                                                           return false;

                                                                                       return vecP == Vec3{ float( vecP.dblX ), float( vecP.dblY ), float( vecP.dblZ ) };
                                                                                   } ) )
                    continue;

                if ( Dot( MapFacePlane( Points )->vecNormal, Plane.vecNormal ) < 0 )
                    std::swap( Points[1], Points[2] );

                Faces[iLoopIndex].PlanePoints = Points;
            }
        }

        if ( !PrepareSolidWindings( *pBrush, Faces ) )
            Fail( "solid topology, vertices or texture projection change at float32 precision" );

        Prefixed( "CMapSolid" );
        Header( Value.Header );
        Integer( 0 );
        Integer( static_cast<std::int32_t>( nSize ) );

        for ( const auto &Face : Faces )
            EmitFace( Face );
    }

    bool TryExactTip( const CBrush &Brush, const CBrush &Fit, const CornerFaces &Incident, vector<StoredFace_t> &Faces )
    {
        if ( Faces.size() != 4 || Brush.Vertices().size() != 4 || !LostTipWidth( Brush, Fit ) )
            return false;

        auto Tip = Faces;

        if ( !FitTipEdge( Brush, Tip ) || !ReserveBudget( m_iPlaneWork, Faces.size() * Faces.size() * Faces.size(), MAX_MAP_PLANE_WORK ) )
            return false;

        const auto Exact = ConstructBrush( Tip, Orientation::Source, Brush.Faces() );

        if ( !Exact || !std::ranges::equal( Brush.Vertices(), Exact->Vertices() ) || !StoreRoundedWindings( Brush, Incident, *Exact, Tip, true ) )
            return false;

        Faces = std::move( Tip );
        m_Openings.Record( Brush, *Exact );
        return true;
    }

    bool PrepareSolidWindings( const CBrush &Brush, vector<StoredFace_t> &Faces )
    {
        const auto fnSharePlaneAnchors = [&]
        {
            if ( !Brush.HasSubdividedFaces() )
                return;

            for ( std::size_t iLoopIndex = 0; iLoopIndex < Faces.size(); ++iLoopIndex )
                for ( std::size_t iInnerIndex = 0; iInnerIndex < iLoopIndex; ++iInnerIndex )
                    if ( Brush.Faces()[iInnerIndex].Plane == Brush.Faces()[iLoopIndex].Plane )
                    {
                        Faces[iLoopIndex].PlanePoints = Faces[iInnerIndex].PlanePoints;

                        break;
                    }
        };

        const auto Incident = IncidentFaces( Brush );
        const bool bRefine = m_bRefine && !std::ranges::equal( Faces, Brush.Faces(), []( const auto &Stored, const auto &Face )
                                                               {
                                                                   return SourcePlaneMatches( Stored.PlanePoints, Face.Plane );
                                                               } );

        const auto fnTryAnchors = [&]( bool bRetry, bool bFitCache = false )
        {
            if ( bRetry && !ReserveBudget( m_iPlaneWork, Faces.size() * Faces.size() * Faces.size(), MAX_MAP_PLANE_WORK ) )
                Fail( "brush geometry budget exceeded" );

            fnSharePlaneAnchors();
            const auto Rebuilt = ConstructBrush( Faces, Orientation::Source, Brush.Faces() );

            if ( !Rebuilt || !StoreRoundedWindings( Brush, Incident, *Rebuilt, Faces, bFitCache, bRefine ) )
                return false;

            const double dblChange = std::abs( Rebuilt->Volume() - Brush.Volume() );

            // Peter: Very shallow slopes can amplify the rounding of an
            // intercept. Try spanning the slope before reporting the loss.
            if ( dblChange > binary::VOLUME_NOTICE * Brush.Volume() && Faces.size() <= 16 && !Brush.HasSubdividedFaces() &&
                 ReserveBudget( m_iPlaneWork, Faces.size() * Faces.size() * Faces.size(), MAX_MAP_PLANE_WORK ) )
            {
                auto Alternative = Faces;

                for ( std::size_t i = 0; i < Faces.size(); ++i )
                    Alternative[i].PlanePoints = SharedPlanePoints( Brush.Faces()[i].Plane, Faces[i].PlanePoints, SLOPE_SPAN );

                const auto Fit = ConstructBrush( Alternative, Orientation::Source, Brush.Faces() );

                if ( Fit && std::abs( Fit->Volume() - Brush.Volume() ) < dblChange && StoreRoundedWindings( Brush, Incident, *Fit, Alternative ) )
                {
                    if ( !bRefine && TryExactTip( Brush, *Fit, Incident, Faces ) )
                        return true;

                    Faces = std::move( Alternative );
                    m_Openings.Record( Brush, *Fit );

                    return true;
                }
            }

            m_Openings.Record( Brush, *Rebuilt );

            return true;
        };

        if ( bRefine )
        {
            if ( Brush.HasSubdividedFaces() || Faces.size() > 16 || Brush.Vertices().size() > 16 )
                return false;

            for ( std::size_t i = 0; i < Faces.size(); ++i )
                Faces[i].PlanePoints = SharedPlanePoints( Brush.Faces()[i].Plane, PlanePoints( Faces[i].PolygonValue ), 0, AnchorFit::Refine );

            return fnTryAnchors( false, true );
        }

        if ( fnTryAnchors( false ) )
            return true;

        const bool bHasJunction = std::ranges::any_of( Incident, []( const auto &Set )
                                                       {
                                                           return Set.size() > 3;
                                                       } );

        if ( !Brush.HasSubdividedFaces() && bHasJunction )
        {
            for ( auto pAxis : { &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ } )
            {
                if ( RadialAnchors( Brush, pAxis, Faces ) && fnTryAnchors( true ) )
                    return true;
            }
        }

        std::size_t iWeakest{};
        const auto Priorities = PlaneAnchorPriorities( Brush, Incident, iWeakest );
        const auto dblTolerance = PositionTolerance( Brush );
        const auto dblSpan = std::max( 1.0, MaxComponent( Brush.Bounds().vecMaxs - Brush.Bounds().vecMins ) );
        const auto dblAngularStep = dblTolerance / ( 2 * dblSpan );

        for ( double dblFraction : { 0.0, 1.0 / 32, 1.0 / 16, 1.0 / 8, 1.0 / 4 } )
        {
            const auto Corners = RoundedCorners( Brush, dblFraction * dblTolerance );

            for ( double dblTilt : { 0.0, dblAngularStep, -dblAngularStep } )
            {
                for ( std::size_t iLoopIndex = 0; iLoopIndex < Faces.size(); ++iLoopIndex )
                    Faces[iLoopIndex].PlanePoints = ConditionedPlane( Brush.Faces()[iLoopIndex], Corners, Priorities, dblTolerance, dblSpan, dblTilt );

                if ( fnTryAnchors( true ) )
                    return true;
            }
        }

        for ( std::size_t i = 0; i < Faces.size(); ++i )
            Faces[i].PlanePoints = SharedPlanePoints( Brush.Faces()[i].Plane, PlanePoints( Faces[i].PolygonValue ), SLOPE_SPAN );

        if ( fnTryAnchors( true ) )
            return true;

        // Peter: A shallow slope can round differently on either side
        // of the origin. Keep junctions on their shared anchors.
        if ( Faces.size() <= 16 && !bHasJunction && !Brush.HasSubdividedFaces() )
        {
            for ( double dblReach : { SLOPE_SPAN, SLOPE_SPAN * 2, SLOPE_SPAN * 4, -SLOPE_SPAN, -SLOPE_SPAN * 2, -SLOPE_SPAN * 4 } )
            {
                for ( std::size_t i = 0; i < Faces.size(); ++i )
                    Faces[i].PlanePoints = SharedPlanePoints( Brush.Faces()[i].Plane, PlanePoints( Faces[i].PolygonValue ), dblReach, AnchorFit::Compensate );

                if ( fnTryAnchors( true, true ) )
                    return true;
            }
        }

        if ( !bHasJunction || Brush.HasSubdividedFaces() )
            return false;

        const auto Corners = RoundedCorners( Brush, 0 );

        // Peter: Try the shared tips first. A nearly dependent triple of
        // planes may also need its intersection pinned to the same sample.
        for ( auto iExtra : { Incident.size(), iWeakest } )
        {
            for ( std::size_t i = 0; i < Faces.size(); ++i )
                Faces[i].PlanePoints = JunctionPlanePoints( Brush.Faces()[i], Corners, Incident, iExtra );

            if ( fnTryAnchors( true ) )
                return true;

            if ( iWeakest == Incident.size() )
                break;
        }

        return false;
    }

    void Path( const MapPath_t &Value )
    {
        Fixed( Value.strName, 128 );
        Fixed( Value.strClassName, 128 );
        Integer( Value.iType );
        Count( Value.Nodes.size(), MAX_MAP_OBJECTS - m_iPathNodesWritten, "path node limit exceeded" );
        m_iPathNodesWritten += Value.Nodes.size();

        for ( const auto &Node : Value.Nodes )
        {
            Position( Node.vecPosition );
            Integer( Node.iIndex );
            Fixed( Node.strNameOverride, 128 );
            Properties( Node.Properties );
        }
    }

    void Cameras( const MapCameras_t &Value )
    {
        if ( Value.iActive < -1 || ( Value.iActive >= 0 &&
                                     std::size_t( Value.iActive ) >= std::max( Value.Cameras.size(), std::size_t( 1 ) ) ) )
            Fail( "active camera index out of range" );

        Append( CAMERA_TAG );
        Floating( Value.flVersion );
        Integer( Value.iActive );
        Count( Value.Cameras.size(), MAX_MAP_OBJECTS, "camera limit exceeded" );

        for ( const auto &Camera : Value.Cameras )
        {
            Position( Camera.vecEye );
            Position( Camera.vecTarget );
        }
    }

    std::string m_strBytes;
    std::size_t m_iObjectsWritten{};
    bool m_bRefine{};
    binary::COpeningCheck m_Openings;
    std::size_t m_iSolidsWritten{};
    std::size_t m_iPropertiesWritten{};
    std::size_t m_iPathNodesWritten{};
    std::size_t m_iPlaneWork{};
};

}

static MapReadResult ReadRMFData( string_view strBytes, MapRecovery_t *pRecovery )
{
    try
    {
        auto Map = CRMFReader( strBytes, pRecovery ).Read();
        const auto nProperties = Map.WorldProperties.size();
        const bool bRetained = pRecovery && pRecovery->nRetained;
        ReadTerrainWorldProperties( Map, !bRetained );

        if ( bRetained && Map.WorldProperties.size() != nProperties )
            pRecovery->Details.push_back( "Terrain indexing suspended until the source brushes are resolved." );

        DecodeEditorMetadata( Map );

        return Map;
    }
    catch ( RMFFailure_t &Failure )
    {
        return std::move( Failure.Error );
    }
}

MapReadResult ReadRMF( string_view strBytes )
{
    return ReadRMFData( strBytes, nullptr );
}

MapReadResult ReadRecoveredRMF( string_view strBytes, MapRecovery_t &Recovery )
{
    return ReadRMFData( strBytes, &Recovery );
}

MapWriteResult WriteRMF( const MapFile_t &Map )
{
    std::string strNotice;

    return WriteRMF( Map, strNotice );
}

MapWriteResult WriteRMF( const MapFile_t &Map, std::string &strNotice )
{
    if ( ( Map.pSource || Map.RetainedBrushes.empty() ) && NeedsRecoveryCopy( Map ) )
        return MapFileError_t{ "Unresolved source brushes or partial records require a Claw recovery copy. See Map > Check for Problems." };

    strNotice.clear();

    try
    {
        const auto Encoded = EncodeEditorMetadata( Map );

        return CRMFWriter().Write( Encoded ? *Encoded : Map, strNotice );
    }
    catch ( RMFFailure_t &Failure )
    {
        return std::move( Failure.Error );
    }
}

}
