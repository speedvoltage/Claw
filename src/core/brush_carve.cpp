#include "brush_partition.h"
#include "float_winding.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <limits>
#include <map>
#include <numbers>
#include <numeric>
#include <optional>
#include <span>
#include <tuple>
#include <vector>

namespace claw
{

using std::optional;
using std::span;
using std::vector;

namespace
{

using Pieces = vector<BrushFragment_t>;
using Cutters = span<const CBrush *const>;
constexpr std::array COMPONENTS{ &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ };
constexpr std::array<Vec3, 3> AXES{ { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } } };

double Length( Vec3 vecV )
{
    return std::hypot( vecV.dblX, vecV.dblY, vecV.dblZ );
}

bool Overlaps( Bounds_t A, Bounds_t B )
{
    return std::ranges::all_of( COMPONENTS, [&]( auto C )
                                {
                                    return A.vecMins.*C < B.vecMaxs.*C && A.vecMaxs.*C > B.vecMins.*C;
                                } );
}

bool Append( Pieces &To, Pieces From, std::size_t nLimit )
{
    if ( To.size() > nLimit || From.size() > nLimit - To.size() )
        return false;

    std::ranges::move( From, std::back_inserter( To ) );

    return true;
}

Plane_t Flipped( Plane_t P )
{
    return { P.vecNormal * -1, -P.dblDistance };
}

bool PlaneLess( Plane_t A, Plane_t B )
{
    return std::tie( A.vecNormal.dblX, A.vecNormal.dblY, A.vecNormal.dblZ, A.dblDistance ) < std::tie( B.vecNormal.dblX, B.vecNormal.dblY, B.vecNormal.dblZ, B.dblDistance );
}

vector<Plane_t> BoxPlanes( Bounds_t Bounds )
{
    vector<Plane_t> Planes;

    for ( std::size_t iLoopIndex = 0; iLoopIndex < AXES.size(); ++iLoopIndex )
    {
        Planes.push_back( { AXES[iLoopIndex] * -1, -( Bounds.vecMins.*COMPONENTS[iLoopIndex] ) } );
        Planes.push_back( { AXES[iLoopIndex], Bounds.vecMaxs.*COMPONENTS[iLoopIndex] } );
    }

    return Planes;
}

bool Trim( optional<BrushFragment_t> &Piece, span<const Plane_t> Planes, Pieces *pOutside,
           std::string_view strMaterial )
{
    vector<Plane_t> Retry;

    for ( const auto Plane : Planes )
    {
        if ( !Piece )
            return true;

        auto Split = partition::SplitFragment( *Piece, Plane, strMaterial );

        if ( !Split )
        {
            Retry.push_back( Plane );

            continue;
        }

        if ( pOutside && Split->Beyond )
            pOutside->push_back( std::move( *Split->Beyond ) );

        Piece = std::move( Split->Behind );
    }

    if ( !Piece || Retry.empty() )
        return true;

    return Retry.size() < Planes.size() && Trim( Piece, Retry, pOutside, strMaterial );
}

vector<Plane_t> FacePlanes( const CBrush &Brush )
{
    vector<Plane_t> Planes;

    for ( const auto &Face : Brush.Faces() )
        Planes.push_back( Face.Plane );

    return Planes;
}

struct Joint_t
{
    std::size_t iFace;
    std::size_t iNeighbor;
    Plane_t Plane;
    bool bShared;
};

struct Sector_t
{
    const CBrush *pCutter;
    vector<Joint_t> Joints;
};

struct Ring_t
{
    vector<Sector_t> Sectors;
    Vec3 vecAxis;
    Vec3 vecOrigin;
};

Vec3 FaceCenter( const CBrush &Brush, const BrushFace_t &Face )
{
    Vec3 vecCenter;

    for ( const auto iLoopIndex : Face.Winding )
        vecCenter = vecCenter + Brush.Vertices()[iLoopIndex];

    return vecCenter * ( 1.0 / Face.Winding.size() );
}

using CutIndex = std::multimap<Plane_t, std::size_t, decltype( &PlaneLess )>;

bool JoinNeighbour( Pieces &Parts, std::size_t i, const CutIndex &Cuts,
                    vector<bool> &Consumed, std::size_t &nWork )
{
    const auto &Piece = Parts[i];

    for ( std::size_t k = 0; k < Piece.SourceFaces.size(); ++k )
    {
        if ( Piece.SourceFaces[k] )
            continue;

        const auto [First, Last] = Cuts.equal_range( Flipped( Piece.Brush.Faces()[k].Plane ) );

        for ( auto Match = First; Match != Last; ++Match )
        {
            const auto j = Match->second;

            if ( !nWork )
                return false;

            --nWork;

            if ( Consumed[j] || Parts[j].BatchGroup != Piece.BatchGroup )
                continue;

            const auto &A = Piece.Brush.Bounds();
            const auto &B = Parts[j].Brush.Bounds();

            if ( std::ranges::any_of( COMPONENTS, [&]( auto C )
                                      {
                                          return A.vecMins.*C > B.vecMaxs.*C || B.vecMins.*C > A.vecMaxs.*C;
                                      } ) )
                continue;

            const auto nCost = Piece.SourceFaces.size() * Parts[j].SourceFaces.size();

            if ( nCost > nWork )
                continue;

            nWork -= nCost;
            auto Joined = partition::JoinFragments( Parts[j], Piece );

            if ( Joined )
            {
                Joined->BatchGroup = Piece.BatchGroup;
                Parts[i] = std::move( *Joined );
                Consumed[j] = true;

                return true;
            }
        }
    }

    return false;
}

void JoinNeighbours( Pieces &Parts )
{
    // Peter: Only opposite cut planes can disappear. Index finished pieces
    // once and revisit just the piece which grew after a successful join.
    CutIndex Cuts( &PlaneLess );
    vector<bool> Consumed( Parts.size() );
    std::size_t nWork = 1024 * 1024;

    for ( std::size_t i = 0; i < Parts.size() && nWork; ++i )
    {
        while ( JoinNeighbour( Parts, i, Cuts, Consumed, nWork ) )
        {
        }

        for ( std::size_t k = 0; k < Parts[i].SourceFaces.size() && nWork; ++k )
        {
            --nWork;

            if ( !Parts[i].SourceFaces[k] )
                Cuts.emplace( Parts[i].Brush.Faces()[k].Plane, i );
        }
    }

    std::size_t nKept = 0;

    for ( std::size_t i = 0; i < Parts.size(); ++i )
    {
        if ( Consumed[i] )
            continue;

        if ( nKept != i )
            Parts[nKept] = std::move( Parts[i] );

        ++nKept;
    }

    Parts.erase( Parts.begin() + nKept, Parts.end() );
}

bool MeetsPlane( const CBrush &Brush, const BrushFace_t &Face, Plane_t Plane, double dblRoundoff )
{
    const auto [iLow, iHigh] = std::ranges::minmax( Face.Winding, {}, [&]( std::size_t iLoopIndex )
                                                    {
                                                        return Dot( Plane.vecNormal, Brush.Vertices()[iLoopIndex] );
                                                    } );

    return Dot( Plane.vecNormal, Brush.Vertices()[iLow] ) <= Plane.dblDistance + dblRoundoff && Dot( Plane.vecNormal, Brush.Vertices()[iHigh] ) >= Plane.dblDistance - dblRoundoff;
}

bool FindRingJoints( Ring_t &Ring, Cutters CuttersValue, double &dblRoundoff )
{
    struct EndFace_t
    {
        Vec3 vecCenter;
        std::size_t iSector;
        std::size_t iFace;
    };

    vector<EndFace_t> Faces;
    double dblMagnitude = 1;

    for ( std::size_t iLoopIndex = 0; iLoopIndex < CuttersValue.size(); ++iLoopIndex )
    {
        const auto &Brush = *CuttersValue[iLoopIndex];
        dblMagnitude = std::max( { dblMagnitude, Length( Brush.Bounds().vecMins ), Length( Brush.Bounds().vecMaxs ) } );
        Ring.Sectors.push_back( { &Brush, {} } );

        for ( std::size_t iF = 0; iF < Brush.Faces().size(); ++iF )
            Faces.push_back( { FaceCenter( Brush, Brush.Faces()[iF] ), iLoopIndex, iF } );
    }

    // Peter: Float precision only locates candidate neighbours. Authorize a
    // common partition plane only at the precision of the live brush.
    const double dblTolerance = 8 * std::numeric_limits<float>::epsilon() * dblMagnitude;
    dblRoundoff = 256 * std::numeric_limits<double>::epsilon() * dblMagnitude;

    std::ranges::sort( Faces, {}, []( const EndFace_t &F )
                       {
                           return F.vecCenter.dblX;
                       } );

    for ( auto A = Faces.begin(); A != Faces.end(); ++A )
    {
        const auto &Brush = *CuttersValue[A->iSector];
        const auto &Face = Brush.Faces()[A->iFace];

        for ( auto B = std::next( A ); B != Faces.end() && B->vecCenter.dblX - A->vecCenter.dblX <= dblTolerance; ++B )
        {
            if ( A->iSector == B->iSector || Length( B->vecCenter - A->vecCenter ) > dblTolerance )
                continue;

            const auto &Other = *CuttersValue[B->iSector];
            const auto &Opposite = Other.Faces()[B->iFace];

            if ( Face.Winding.size() != Opposite.Winding.size() ||
                 Dot( Face.Plane.vecNormal, Opposite.Plane.vecNormal ) > -0.999999 ||
                 !MeetsPlane( Brush, Face, Opposite.Plane, dblRoundoff ) ||
                 !MeetsPlane( Other, Opposite, Face.Plane, dblRoundoff ) )
                continue;

            const auto fnMatchesVertex = [&]( std::size_t iVertex )
            {
                for ( const auto iOther : Opposite.Winding )
                {
                    if ( Length( Brush.Vertices()[iVertex] - Other.Vertices()[iOther] ) <= dblTolerance )
                        return true;
                }

                return false;
            };

            if ( !std::ranges::all_of( Face.Winding, fnMatchesVertex ) )
                continue;

            const auto vecNormal = Plane_t{ Face.Plane.vecNormal - Opposite.Plane.vecNormal, 0 }.Unit()->vecNormal;
            const Plane_t Seam{ vecNormal, Dot( vecNormal, ( A->vecCenter + B->vecCenter ) * 0.5 ) };
            const bool bShared = Face.Plane == Flipped( Opposite.Plane );
            Ring.Sectors[A->iSector].Joints.push_back( { A->iFace, B->iSector, Seam, bShared } );
            Ring.Sectors[B->iSector].Joints.push_back( { B->iFace, A->iSector, Flipped( Seam ), bShared } );
        }
    }

    return std::ranges::all_of( Ring.Sectors, []( const Sector_t &Sector )
                                {
                                    return Sector.Joints.size() == 2 && Sector.Joints[0].iNeighbor != Sector.Joints[1].iNeighbor;
                                } );
}

optional<Ring_t> ClosedRing( Cutters CuttersValue )
{
    Ring_t Ring;
    double dblTolerance = 0;

    if ( CuttersValue.size() < 3 || !FindRingJoints( Ring, CuttersValue, dblTolerance ) )
        return {};

    double dblSweep = 0;
    Vec3 vecReference;
    std::size_t iIndex = 0;
    std::size_t iPrevious = CuttersValue.size();
    std::size_t iVisited = 0;

    do
    {
        const auto &Sector = Ring.Sectors[iIndex];
        const auto &A = Sector.Joints[0];
        const auto &B = Sector.Joints[1];
        auto vecAxis = Cross( A.Plane.vecNormal, B.Plane.vecNormal );

        if ( Length( vecAxis ) < 1e-6 )
            return {};

        if ( Dot( vecAxis, Ring.vecAxis ) < 0 )
            vecAxis = vecAxis * -1;

        Ring.vecAxis = Ring.vecAxis + vecAxis;
        dblSweep += std::atan2( Length( vecAxis ), -Dot( A.Plane.vecNormal, B.Plane.vecNormal ) );
        vecReference = vecReference + FaceCenter( *Sector.pCutter, Sector.pCutter->Faces()[A.iFace] );
        const auto iNext = A.iNeighbor == iPrevious ? B.iNeighbor : A.iNeighbor;
        iPrevious = iIndex;
        iIndex = iNext;
        ++iVisited;
    } while ( iIndex != 0 && iVisited < CuttersValue.size() );

    if ( iIndex != 0 || iVisited != CuttersValue.size() || std::abs( dblSweep - 2 * std::numbers::pi ) > 1e-5 )
        return {};

    Ring.vecAxis = Plane_t{ Ring.vecAxis, 0 }.Unit()->vecNormal;
    const auto pMajor = std::ranges::max( COMPONENTS, {}, [&]( auto C )
                                          {
                                              return std::abs( Ring.vecAxis.*C );
                                          } );

    if ( Ring.vecAxis.*pMajor < 0 )
        Ring.vecAxis = Ring.vecAxis * -1;

    vecReference = vecReference * ( 1.0 / iVisited );
    const auto vecU = Ring.Sectors.front().Joints.front().Plane.vecNormal;
    const auto vecV = Plane_t{ Cross( Ring.vecAxis, vecU ), 0 }.Unit()->vecNormal;
    const auto vecHorizontal = Cross( vecV, Ring.vecAxis );
    double dblXx = 0;
    double dblXY = 0;
    double dblYy = 0;
    double dblDx = 0;
    double dblDy = 0;

    for ( const auto &Sector : Ring.Sectors )
    {
        for ( const auto &Joint : Sector.Joints )
        {
            const auto [vecN, dblD] = Joint.Plane;
            const double dblX = Dot( vecN, vecHorizontal );
            const double dblY = Dot( vecN, vecV );
            const double dblOffset = dblD - Dot( vecN, vecReference );
            dblXx += dblX * dblX;
            dblXY += dblX * dblY;
            dblYy += dblY * dblY;
            dblDx += dblX * dblOffset;
            dblDy += dblY * dblOffset;
        }
    }

    const double dblDeterminant = dblXx * dblYy - dblXY * dblXY;

    if ( !( dblDeterminant > 0 ) )
        return {};

    Ring.vecOrigin = vecReference + vecHorizontal * ( ( dblDx * dblYy - dblDy * dblXY ) / dblDeterminant ) + vecV * ( ( dblDy * dblXx - dblDx * dblXY ) / dblDeterminant );

    for ( auto &Sector : Ring.Sectors )
    {
        for ( auto &Joint : Sector.Joints )
        {
            const auto vecN = Joint.Plane.vecNormal;
            const auto vecNormal = Plane_t{ vecN - Ring.vecAxis * Dot( vecN, Ring.vecAxis ), 0 }.Unit()->vecNormal;
            const auto &Face = Sector.pCutter->Faces()[Joint.iFace];
            Joint.Plane = Joint.bShared ? Face.Plane : Plane_t{ vecNormal, Dot( vecNormal, Ring.vecOrigin ) };

            if ( !std::ranges::all_of( Face.Winding, [&]( std::size_t iLoopIndex )
                                       {
                                           return std::abs( Dot( vecNormal, Sector.pCutter->Vertices()[iLoopIndex] - Ring.vecOrigin ) ) <= dblTolerance;
                                       } ) )
                return {};
        }
    }

    return Ring;
}

Bounds_t RingBounds( const Ring_t &Ring )
{
    auto Bounds = Ring.Sectors.front().pCutter->Bounds();

    for ( const auto &Sector : Ring.Sectors )
        Bounds.Include( Sector.pCutter->Bounds() );

    return Bounds;
}

vector<Plane_t> RingEnvelope( const CBrush &SourceValue, const Ring_t &Ring )
{
    vector<Plane_t> Planes;

    for ( const auto &Face : Ring.Sectors.front().pCutter->Faces() )
    {
        if ( std::abs( Dot( Face.Plane.vecNormal, Ring.vecAxis ) ) < 1 - 1e-10 )
            continue;

        if ( std::ranges::all_of( Ring.Sectors, [&]( const Sector_t &S )
                                  {
                                      return std::ranges::any_of( S.pCutter->Faces(), [&]( const BrushFace_t &Other )
                                                                  {
                                                                      return Length( Other.Plane.vecNormal - Face.Plane.vecNormal ) < 1e-13 && std::abs( Other.Plane.dblDistance - Face.Plane.dblDistance ) < 1e-13 * ( 1 + std::abs( Face.Plane.dblDistance ) );
                                                                  } );
                                  } ) )
            Planes.push_back( Face.Plane );
    }

    const double dblTolerance = 8 * std::numeric_limits<float>::epsilon() * std::max( { 1.0, Length( SourceValue.Bounds().vecMins ), Length( SourceValue.Bounds().vecMaxs ) } );
    optional<Vec3> RadialEnd;
    bool bFollowsRing = false;

    for ( const auto &Face : SourceValue.Faces() )
    {
        const auto vecNormal = Face.Plane.vecNormal;
        const double dblAlongAxis = Dot( vecNormal, Ring.vecAxis );

        if ( Face.Winding.size() >= 5 && std::abs( dblAlongAxis ) > 1 - 1e-10 &&
             Length( Cross( FaceCenter( SourceValue, Face ) - Ring.vecOrigin, Ring.vecAxis ) ) <= dblTolerance )
        {
            bFollowsRing = true;

            break;
        }

        if ( std::abs( dblAlongAxis ) <= 1e-5 && std::abs( Dot( vecNormal, Ring.vecOrigin ) - Face.Plane.dblDistance ) <= dblTolerance )
        {
            if ( RadialEnd && Length( Cross( *RadialEnd, vecNormal ) ) > 1e-5 )
            {
                bFollowsRing = true;

                break;
            }

            RadialEnd = vecNormal;
        }
    }

    if ( !bFollowsRing )
    {
        const auto Enclosure = BoxPlanes( RingBounds( Ring ) );
        Planes.insert( Planes.end(), Enclosure.begin(), Enclosure.end() );
    }

    return Planes;
}

std::pair<double, double> AxialRange( const CBrush &Brush, Vec3 vecOrigin, Vec3 vecAxis )
{
    const auto fnPosition = [&]( Vec3 vecPoint )
    {
        return Dot( vecPoint - vecOrigin, vecAxis );
    };

    const auto [vecLow, vecHigh] = std::ranges::minmax( Brush.Vertices(), {}, fnPosition );

    return { fnPosition( vecLow ), fnPosition( vecHigh ) };
}

Vec3 ProfileAnchor( const CBrush &Core, const Ring_t &Ring )
{
    auto [dblLow, dblHigh] = AxialRange( *Ring.Sectors.front().pCutter, Ring.vecOrigin, Ring.vecAxis );

    for ( const auto &Sector : Ring.Sectors )
    {
        const auto [dblStart, dblEnd] = AxialRange( *Sector.pCutter, Ring.vecOrigin, Ring.vecAxis );
        dblLow = std::min( dblLow, dblStart );
        dblHigh = std::max( dblHigh, dblEnd );
    }

    const auto [dblHostLow, dblHostHigh] = AxialRange( Core, Ring.vecOrigin, Ring.vecAxis );
    const double dblBottom = std::max( dblLow, dblHostLow );
    const double dblTop = std::min( dblHigh, dblHostHigh );
    const double dblLevel = dblBottom - dblLow <= dblHigh - dblTop ? dblBottom : dblTop;

    return Ring.vecOrigin + Ring.vecAxis * dblLevel;
}

struct RadialProfile_t
{
    vector<Plane_t> Planes;
    vector<std::size_t> InnerFaces;
    std::size_t nOuterPlanes{};
};

RadialProfile_t RadialProfile( const Sector_t &Sector, const Ring_t &Ring, Vec3 vecAnchor )
{
    const auto &Cutter = *Sector.pCutter;
    const auto vecRadial = Plane_t{ ( Sector.Joints[0].Plane.vecNormal + Sector.Joints[1].Plane.vecNormal ) * -1, 0 }.Unit()->vecNormal;

    struct Support_t
    {
        int iSide;
        double dblDepth;
        Plane_t Plane;
        std::size_t iFace;
    };

    vector<Support_t> Supports;

    for ( std::size_t iLoopIndex = 0; iLoopIndex < Cutter.Faces().size(); ++iLoopIndex )
    {
        if ( iLoopIndex == Sector.Joints[0].iFace || iLoopIndex == Sector.Joints[1].iFace )
            continue;

        const auto &Face = Cutter.Faces()[iLoopIndex];
        const auto &P = Face.Plane;
        const double dblN = Dot( vecRadial, P.vecNormal );
        const int iSide = dblN < -1e-5 ? -1 : dblN > 1e-5 ? 1
                                                          : 0;
        const double dblRadius = iSide ? ( P.dblDistance - Dot( P.vecNormal, vecAnchor ) ) / dblN : 0;
        Supports.push_back( { iSide, iSide * dblRadius, P, iLoopIndex } );
    }

    std::ranges::sort( Supports, []( const Support_t &A, const Support_t &B )
                       {
                           const auto AKey = std::tie( A.iSide, A.dblDepth );
                           const auto BKey = std::tie( B.iSide, B.dblDepth );

                           return AKey != BKey ? AKey < BKey : PlaneLess( A.Plane, B.Plane );
                       } );

    if ( Supports.empty() || Supports.front().iSide != -1 || std::ranges::none_of( Supports, [&]( const Support_t &S )
                                                                                   {
                                                                                       return S.iSide == -1 && Dot( S.Plane.vecNormal, Ring.vecOrigin ) > S.Plane.dblDistance;
                                                                                   } ) )
        return {};

    RadialProfile_t ResultValue;

    for ( const auto &Support : Supports )
    {
        ResultValue.Planes.push_back( Support.Plane );

        if ( Support.iSide == -1 )
            ResultValue.InnerFaces.push_back( Support.iFace );
        else if ( Support.iSide == 1 )
            ++ResultValue.nOuterPlanes;
    }

    return ResultValue;
}

struct WallSlope_t
{
    double dblSlope;
    double dblIntercept;
    double dblStart;
    std::size_t iFace;

    double Radius( double dblHeight ) const
    {
        return std::fma( dblSlope, dblHeight, dblIntercept );
    }
};

struct InnerWall_t
{
    Vec3 vecOutward;
    vector<WallSlope_t> Slopes;

    double Radius( double dblHeight ) const
    {
        const auto Next = std::ranges::upper_bound( Slopes, dblHeight, {}, &WallSlope_t::dblStart );

        return ( Next == Slopes.begin() ? Slopes.front() : *std::prev( Next ) ).Radius( dblHeight );
    }
};

optional<InnerWall_t> InnerWall( const Sector_t &Sector, Vec3 vecOrigin, Vec3 vecAxis, const RadialProfile_t &Profile,
                                 double dblBottom, double dblTop, double dblTolerance )
{
    const auto vecNormal = Profile.Planes.front().vecNormal * -1;
    const auto Horizontal = Plane_t{ vecNormal - vecAxis * Dot( vecNormal, vecAxis ), 0 }.Unit();

    if ( !Horizontal )
        return {};

    const auto vecOutward = Horizontal->vecNormal;
    vector<WallSlope_t> Lines;

    for ( std::size_t iLoopIndex = 0; iLoopIndex < Profile.InnerFaces.size(); ++iLoopIndex )
    {
        const auto P = Flipped( Profile.Planes[iLoopIndex] );
        const double dblAcross = Dot( P.vecNormal, vecOutward );

        if ( dblAcross <= 1e-5 )
            return {};

        const double dblSlope = -Dot( P.vecNormal, vecAxis ) / dblAcross;
        const double dblIntercept = ( P.dblDistance - Dot( P.vecNormal, vecOrigin ) ) / dblAcross;
        const auto vecTangent = P.vecNormal - vecOutward * dblAcross - vecAxis * Dot( P.vecNormal, vecAxis );

        if ( std::ranges::any_of( Sector.pCutter->Vertices(), [&]( Vec3 vecVertex )
                                  {
                                      return std::abs( Dot( vecTangent, vecVertex - vecOrigin ) ) > dblTolerance;
                                  } ) )
            return {};

        Lines.push_back( { dblSlope, dblIntercept, 0, Profile.InnerFaces[iLoopIndex] } );
    }

    std::ranges::sort( Lines, []( const WallSlope_t &A, const WallSlope_t &B )
                       {
                           return std::tie( A.dblSlope, A.dblIntercept ) < std::tie( B.dblSlope, B.dblIntercept );
                       } );

    InnerWall_t Wall{ vecOutward, {} };

    for ( auto Line : Lines )
    {
        while ( !Wall.Slopes.empty() )
        {
            const auto &Last = Wall.Slopes.back();

            if ( Line.dblSlope > Last.dblSlope )
            {
                Line.dblStart = ( Last.dblIntercept - Line.dblIntercept ) / ( Line.dblSlope - Last.dblSlope );

                if ( Line.dblStart > Last.dblStart )
                    break;
            }

            Wall.Slopes.pop_back();
        }

        if ( Wall.Slopes.empty() )
            Line.dblStart = -std::numeric_limits<double>::infinity();

        Wall.Slopes.push_back( Line );
    }

    const auto First = std::ranges::upper_bound( Wall.Slopes, dblBottom + dblTolerance, {}, &WallSlope_t::dblStart );
    Wall.Slopes.erase( Wall.Slopes.begin(), std::prev( First ) );
    const auto Last = std::ranges::lower_bound( Wall.Slopes, dblTop - dblTolerance, {}, &WallSlope_t::dblStart );
    Wall.Slopes.erase( Last, Wall.Slopes.end() );

    return Wall;
}

bool InsideWall( const CBrush &Brush, span<const Plane_t> Inward )
{
    const auto &Points = Brush.Vertices();

    return std::ranges::any_of( Inward, [&]( Plane_t Plane )
                                {
                                    const double dblRoundoff = 256 * std::numeric_limits<double>::epsilon() * ( 1 + std::abs( Plane.dblDistance ) + Length( Brush.Bounds().vecMins ) + Length( Brush.Bounds().vecMaxs ) );

                                    return std::ranges::all_of( Points, [&]( Vec3 vecVertex )
                                                                {
                                                                    return Dot( Plane.vecNormal, vecVertex ) >= Plane.dblDistance - dblRoundoff;
                                                                } );
                                } );
}

optional<double> CrestHeight( const Ring_t &Ring, const vector<InnerWall_t> &Walls, std::size_t iTier,
                              Vec3 vecAxis, double dblTolerance )
{
    double dblLow = std::numeric_limits<double>::infinity();
    double dblHigh = -dblLow;

    for ( std::size_t iLoopIndex = 0; iLoopIndex < Walls.size(); ++iLoopIndex )
    {
        const auto &Sector = Ring.Sectors[iLoopIndex];
        const auto &Slopes = Walls[iLoopIndex].Slopes;
        const auto &Faces = Sector.pCutter->Faces();
        const auto &Lower = Faces[Slopes[iTier - 1].iFace].Winding;
        const auto &Upper = Faces[Slopes[iTier].iFace].Winding;

        for ( const auto &Joint : Sector.Joints )
        {
            const auto &End = Faces[Joint.iFace].Winding;
            const auto Corner = std::ranges::find_if( End, [&]( std::size_t iV )
                                                      {
                                                          return std::ranges::find( Lower, iV ) != Lower.end() && std::ranges::find( Upper, iV ) != Upper.end();
                                                      } );

            if ( Corner == End.end() )
                return {};

            const double dblHeight = Dot( Sector.pCutter->Vertices()[*Corner] - Ring.vecOrigin, vecAxis );

            if ( std::abs( dblHeight - Slopes[iTier].dblStart ) > dblTolerance )
                return {};

            dblLow = std::min( dblLow, dblHeight );
            dblHigh = std::max( dblHigh, dblHeight );
        }
    }

    return dblHigh - dblLow <= dblTolerance ? optional{ std::midpoint( dblLow, dblHigh ) } : std::nullopt;
}

bool ConvexRim( const Ring_t &Ring, Vec3 vecAxis, const vector<InnerWall_t> &Walls, double dblHeight, double dblTolerance )
{
    const auto vecOrigin = Ring.vecOrigin + vecAxis * dblHeight;
    vector<double> Radii;

    for ( const auto &Wall : Walls )
        Radii.push_back( Wall.Radius( dblHeight ) );

    for ( std::size_t iLoopIndex = 0; iLoopIndex < Walls.size(); ++iLoopIndex )
    {
        const auto vecOutward = Walls[iLoopIndex].vecOutward;

        for ( const auto &Joint : Ring.Sectors[iLoopIndex].Joints )
        {
            const auto vecSpoke = Cross( Joint.Plane.vecNormal, vecAxis );
            const double dblDeterminant = Dot( vecOutward, vecSpoke );

            if ( std::abs( dblDeterminant ) < 1e-5 )
                return false;

            const double dblOffset = Joint.Plane.dblDistance - Dot( Joint.Plane.vecNormal, vecOrigin );
            const auto vecCorner = ( vecSpoke * Radii[iLoopIndex] + Cross( vecAxis, vecOutward ) * dblOffset ) * ( 1 / dblDeterminant );

            for ( std::size_t iInnerIndex = 0; iInnerIndex < Walls.size(); ++iInnerIndex )
                if ( Dot( Walls[iInnerIndex].vecOutward, vecCorner ) > Radii[iInnerIndex] + dblTolerance )
                    return false;
        }
    }

    return true;
}

double TotalVolume( const Pieces &Parts )
{
    double dblResult = 0;

    for ( const auto &Part : Parts )
        dblResult += Part.Brush.Volume();

    return dblResult;
}

optional<Pieces> WholeTiers( const BrushFragment_t &Core, const Ring_t &Ring,
                             const vector<RadialProfile_t> &Profiles, const Pieces &Island,
                             std::string_view strMaterial )
{
    if ( Island.size() < 2 )
        return {};

    double dblMagnitude = 1;

    for ( const auto &Sector : Ring.Sectors )
    {
        const auto Bounds = Sector.pCutter->Bounds();

        for ( const auto pC : COMPONENTS )
            dblMagnitude = std::max( { dblMagnitude, std::abs( Bounds.vecMins.*pC ), std::abs( Bounds.vecMaxs.*pC ) } );
    }

    const double dblTolerance = 256 * std::numeric_limits<double>::epsilon() * dblMagnitude;
    auto vecAxis = Ring.vecAxis;
    const double dblExtent = Length( Core.Brush.Bounds().vecMaxs - Core.Brush.Bounds().vecMins );

    for ( const auto &Face : Core.Brush.Faces() )
    {
        auto vecNormal = Face.Plane.vecNormal;

        if ( std::abs( Dot( vecNormal, vecAxis ) ) > 1 - 1e-10 && Length( Cross( vecAxis, vecNormal ) ) * dblExtent <= dblTolerance )
        {
            vecAxis = Dot( vecNormal, vecAxis ) < 0 ? vecNormal * -1 : vecNormal;

            break;
        }
    }

    const auto [dblLow, dblHigh] = AxialRange( Core.Brush, Ring.vecOrigin, vecAxis );
    vector<InnerWall_t> Walls;

    for ( std::size_t iLoopIndex = 0; iLoopIndex < Ring.Sectors.size(); ++iLoopIndex )
    {
        const auto &Profile = Profiles[iLoopIndex];
        auto Wall = InnerWall( Ring.Sectors[iLoopIndex], Ring.vecOrigin, vecAxis, Profile, dblLow, dblHigh, dblTolerance );

        if ( !Wall || Wall->Slopes.empty() || ( !Walls.empty() && Wall->Slopes.size() != Walls.front().Slopes.size() ) )
            return {};

        Walls.push_back( std::move( *Wall ) );
    }

    vector<double> Levels{ dblLow };

    for ( std::size_t iLoopIndex = 1; iLoopIndex < Walls.front().Slopes.size(); ++iLoopIndex )
    {
        const auto Level = CrestHeight( Ring, Walls, iLoopIndex, vecAxis, dblTolerance );

        if ( !Level || *Level <= Levels.back() || *Level >= dblHigh )
            return {};

        Levels.push_back( *Level );
    }

    Levels.push_back( dblHigh );

    if ( !std::ranges::all_of( Levels, [&]( double dblH )
                               {
                                   return ConvexRim( Ring, vecAxis, Walls, dblH, dblTolerance );
                               } ) )
        return {};

    auto Remainder = optional{ Core };
    Pieces Tiers;
    double dblArea = 0;

    for ( std::size_t iLoopIndex = 0; iLoopIndex + 1 < Levels.size() && Remainder; ++iLoopIndex )
    {
        auto Tier = std::move( Remainder );
        Remainder.reset();

        if ( iLoopIndex + 2 < Levels.size() )
        {
            const Plane_t Cap{ vecAxis, Dot( vecAxis, Ring.vecOrigin ) + Levels[iLoopIndex + 1] };
            auto Split = partition::SplitFragment( *Tier, Cap, strMaterial );

            if ( !Split )
                return {};

            Tier = std::move( Split->Behind );
            Remainder = std::move( Split->Beyond );
        }

        if ( !Tier )
            continue;

        vector<Plane_t> Sides;

        for ( const auto &Wall : Walls )
        {
            const double dblA = Wall.Radius( Levels[iLoopIndex] );
            const double dblB = Wall.Radius( Levels[iLoopIndex + 1] );
            const double dblSlope = ( dblB - dblA ) / ( Levels[iLoopIndex + 1] - Levels[iLoopIndex] );
            const auto vecN = Wall.vecOutward - vecAxis * dblSlope;

            for ( const auto &Line : Wall.Slopes )
                if ( Line.dblStart > Levels[iLoopIndex] && Line.dblStart < Levels[iLoopIndex + 1] && std::abs( std::fma( dblSlope, Line.dblStart - Levels[iLoopIndex], dblA ) - Line.Radius( Line.dblStart ) ) > dblTolerance * Length( vecN ) )
                    return {};

            Sides.push_back( { vecN, Dot( vecN, Ring.vecOrigin ) + dblA - dblSlope * Levels[iLoopIndex] } );
        }

        vector<FacePlane_t> Boundaries;

        for ( const auto &Face : Tier->Brush.Faces() )
            Boundaries.push_back( { Face.Plane, Face.Texture } );

        for ( const auto SideValue : Sides )
        {
            const auto Plane = SideValue.Unit();

            if ( !Plane )
                return {};

            auto Texture = TextureProjection_t::ForNormal( Plane->vecNormal );
            Texture.strName = strMaterial;
            Boundaries.push_back( { *Plane, std::move( Texture ) } );
        }

        HalfSpaceIntersection_t Intersection;
        auto Solid = CBrush::FromHalfSpaces( Boundaries, Intersection );

        if ( !Solid && !Intersection.bBoundedWithoutVolume )
            return {};

        if ( Solid )
        {
            vector<optional<std::size_t>> Lineage;

            for ( std::size_t iThirdIndex = 0; iThirdIndex < Boundaries.size(); ++iThirdIndex )
                if ( !std::ranges::binary_search( Intersection.Redundant, iThirdIndex ) )
                    Lineage.push_back( iThirdIndex < Tier->SourceFaces.size() ? Tier->SourceFaces[iThirdIndex] : std::nullopt );

            Tier = BrushFragment_t{ std::move( *Solid ), std::move( Lineage ) };

            for ( const auto &Face : Tier->Brush.Faces() )
            {
                const auto &Points = Tier->Brush.Vertices();

                for ( std::size_t iInnerIndex = 2; iInnerIndex < Face.Winding.size(); ++iInnerIndex )
                    dblArea += 0.5 * Length( Cross( Points[Face.Winding[iInnerIndex - 1]] - Points[Face.Winding.front()],
                                                    Points[Face.Winding[iInnerIndex]] - Points[Face.Winding.front()] ) );
            }

            Tiers.push_back( std::move( *Tier ) );
        }
    }

    if ( Tiers.empty() || Tiers.size() >= Island.size() || std::abs( TotalVolume( Tiers ) - TotalVolume( Island ) ) > dblTolerance * dblArea )
        return {};

    return Tiers;
}

struct AxialProfile_t
{
    const CBrush *pBrush;
    vector<Plane_t> Caps;
    vector<Plane_t> Sides;
    vector<const BrushFace_t *> Walls;
    optional<Vec3> StraightCenter;
};

optional<AxialProfile_t> AxialProfile( const CBrush &Cutter )
{
    const auto &Faces = Cutter.Faces();
    const auto nVertices = Cutter.Vertices().size();
    const BrushFace_t *pBase = nullptr;
    const BrushFace_t *pEnd = nullptr;

    // Peter: A pair of parallel rims or a rim and a single tip define
    // an axis along which we can keep all the wall joints lined up.
    for ( const auto &Base : Faces )
    {
        if ( Base.Winding.size() * 2 < nVertices )
            continue;

        if ( Base.Winding.size() + 1 == nVertices )
        {
            pBase = &Base;

            break;
        }

        const auto End = std::ranges::find_if( Faces, [&]( const BrushFace_t &Face )
                                               {
                                                   return Face.Winding.size() + Base.Winding.size() == nVertices &&
                                                          Length( Face.Plane.vecNormal + Base.Plane.vecNormal ) < 1e-5;
                                               } );

        if ( End != Faces.end() )
        {
            pBase = &Base;
            pEnd = &*End;

            break;
        }
    }

    if ( !pBase )
        return {};

    const auto vecAxis = pBase->Plane.vecNormal;
    AxialProfile_t Profile{ &Cutter, { pBase->Plane }, {}, {}, {} };

    if ( pEnd )
        Profile.Caps.push_back( pEnd->Plane );

    double dblMinSlope = 1;
    double dblMaxSlope = -1;

    for ( const auto &Face : Faces )
    {
        if ( &Face == pBase || &Face == pEnd )
            continue;

        const double dblSlope = Dot( vecAxis, Face.Plane.vecNormal );
        dblMinSlope = std::min( dblMinSlope, dblSlope );
        dblMaxSlope = std::max( dblMaxSlope, dblSlope );
        Profile.Sides.push_back( Face.Plane );
        Profile.Walls.push_back( &Face );
    }

    // Peter: Leave boxes, wedges and sheared blocks on the usual cut path.
    if ( pEnd && pBase->Winding.size() <= 4 && dblMinSlope <= 1e-5 && dblMaxSlope >= -1e-5 )
        return {};

    if ( pEnd && dblMinSlope >= -1e-5 && dblMaxSlope <= 1e-5 )
        Profile.StraightCenter = ( FaceCenter( Cutter, *pBase ) + FaceCenter( Cutter, *pEnd ) ) * 0.5;

    return Profile;
}

Plane_t AnchorSeam( Plane_t Seam, const AxialProfile_t &Profile, std::size_t i, std::size_t j )
{
    // Peter: Visit the shared corners in the same order on both sides of the seam.
    const auto &A = *Profile.Walls[std::min( i, j )];
    const auto &B = *Profile.Walls[std::max( i, j )];
    const auto vecAxis = Profile.Caps.front().vecNormal;

    if ( Dot( vecAxis, A.Plane.vecNormal ) * Dot( vecAxis, B.Plane.vecNormal ) <= 0 )
        return Seam;

    // Peter: Snapping one rim can split a wall into nearly coplanar triangles.
    // Use their actual edge to avoid leaving a thin extra face at the joint.
    optional<Vec3> First;

    for ( const auto iVertex : A.Winding )
    {
        if ( std::ranges::find( B.Winding, iVertex ) == B.Winding.end() )
            continue;

        const auto vecPoint = Profile.pBrush->Vertices()[iVertex];

        if ( !First )
        {
            First = vecPoint;
            Seam.dblDistance = Dot( Seam.vecNormal, vecPoint );

            continue;
        }

        auto vecNormal = Cross( vecPoint - *First, vecAxis );

        if ( Dot( vecNormal, Seam.vecNormal ) < 0 )
            vecNormal = vecNormal * -1;

        return Plane_t{ vecNormal, Dot( vecNormal, vecPoint ) }.Unit().value_or( Seam );
    }

    return Seam;
}

optional<Pieces> PartitionSides( const BrushFragment_t &Core, span<const Plane_t> Sides,
                                 std::string_view strMaterial, Vec3 vecAxis, const AxialProfile_t *pProfile = nullptr )
{
    Pieces Parts;
    vector<double> Weights;

    for ( const auto &Face : Sides )
    {
        if ( pProfile && pProfile->StraightCenter )
            Weights.push_back( Face.dblDistance - Dot( *pProfile->StraightCenter, Face.vecNormal ) );
        else
            Weights.push_back( std::abs( Dot( Face.vecNormal, vecAxis ) ) );
    }

    // Peter: Give each outside point to the face it is farthest beyond.
    // Comparing the weighted distances in pairs puts each seam through
    // the actual edge shared by the faces.
    for ( std::size_t i = 0; i < Sides.size(); ++i )
    {
        const auto &Face = Sides[i];
        const double dblWeight = Weights[i];
        vector<Plane_t> Planes{ Flipped( Face ) };

        for ( std::size_t j = 0; j < Sides.size(); ++j )
        {
            if ( i == j )
                continue;

            const auto &Other = Sides[j];
            const double dblOther = Weights[j];

            // Peter: An upright wall already is the seam. Reuse its exact
            // plane so a rounded RMF normal cannot create a second tiny face.
            if ( dblOther <= 1e-5 )
            {
                if ( dblWeight <= 1e-5 )
                    return {};

                Planes.push_back( Other );

                continue;
            }

            if ( dblWeight <= 1e-5 )
                continue;

            const auto vecNormal = Other.vecNormal * dblWeight - Face.vecNormal * dblOther;
            const auto Seam = Plane_t{ vecNormal, Other.dblDistance * dblWeight - Face.dblDistance * dblOther }.Unit();

            if ( !Seam )
                return {};

            if ( pProfile && !pProfile->StraightCenter )
                Planes.push_back( AnchorSeam( *Seam, *pProfile, i, j ) );
            else
                Planes.push_back( *Seam );
        }

        optional<BrushFragment_t> Part{ Core };

        if ( !Trim( Part, Planes, nullptr, strMaterial ) )
            return {};

        if ( Part )
            Parts.push_back( std::move( *Part ) );
    }

    return Parts;
}

void SeparateBevels( optional<BrushFragment_t> Wedge, const RadialProfile_t &Profile, Vec3 vecAxis,
                     std::string_view strMaterial, Pieces &Rim )
{
    // Peter: The wedge is already clipped by the first inner face.
    const auto Remaining = span( Profile.Planes ).subspan( 1 );
    const auto Outer = Remaining.last( Profile.nOuterPlanes );
    const auto Inner = Remaining.first( Remaining.size() - Outer.size() );

    // Peter: A tilted cap can leave real material beyond an inner plane.
    // Repartition only if no part of the existing rim would be clipped.
    for ( const auto &Piece : Rim )
    {
        for ( const auto Plane : Inner )
        {
            const auto [dblMin, dblMax] = AxialRange( Piece.Brush, {}, Plane.vecNormal );

            if ( dblMax > Plane.dblDistance + 256 * std::numeric_limits<double>::epsilon() * ( 1 + std::abs( dblMin ) + std::abs( dblMax ) ) )
                return;
        }
    }

    if ( !Trim( Wedge, Inner, nullptr, strMaterial ) || !Wedge )
        return;

    auto Bevels = PartitionSides( *Wedge, Outer, strMaterial, vecAxis );
    const double dblVolume = TotalVolume( Rim );

    if ( !Bevels || Bevels->empty() || Bevels->size() > Rim.size() || std::abs( TotalVolume( *Bevels ) - dblVolume ) > 1e-8 * dblVolume )
        return;

    Rim = std::move( *Bevels );
}

optional<Pieces> RadialCut( const BrushFragment_t &SourceValue, const Ring_t &Ring, std::string_view strMaterial,
                            std::size_t nLimit, span<const Plane_t> Enclosure, bool bReverseRim = false )
{
    optional<BrushFragment_t> Core{ SourceValue };
    Pieces PiecesValue;
    Pieces Island;

    if ( !Trim( Core, Enclosure, &PiecesValue, strMaterial ) )
        return {};

    if ( !Core )
        return Pieces{ SourceValue };

    double dblSectorVolume = 0;
    bool bChanged = false;
    vector<RadialProfile_t> Profiles;
    const auto vecAnchor = ProfileAnchor( Core->Brush, Ring );
    const bool bCanJoin = Ring.Sectors.size() + Core->Brush.Faces().size() + 2 <= CBrush::MAX_HALF_SPACES;

    for ( const auto &Sector : Ring.Sectors )
    {
        auto Wedge = Core;
        const auto &Cutter = *Sector.pCutter;
        Profiles.push_back( RadialProfile( Sector, Ring, vecAnchor ) );
        const auto &Profile = Profiles.back();

        if ( Profile.Planes.empty() )
            return {};

        const auto Inner = Profile.Planes.front();
        const std::array Seams{ Sector.Joints[0].Plane, Sector.Joints[1].Plane };

        if ( !Trim( Wedge, Seams, nullptr, strMaterial ) )
            return {};

        if ( !Wedge )
            continue;

        dblSectorVolume += Wedge->Brush.Volume();

        if ( !Trim( Wedge, std::array{ Inner }, &Island, strMaterial ) )
            return {};

        if ( !Wedge )
            continue;

        vector<Plane_t> Planes( std::next( Profile.Planes.begin() ), Profile.Planes.end() );
        if ( bReverseRim )
            std::reverse( Planes.end() - Profile.nOuterPlanes, Planes.end() );

        auto Outside = partition::SubtractConvex( *Wedge, Cutter, std::move( Planes ), strMaterial );

        if ( !Outside )
            return {};

        bChanged |= Outside->size() != 1 || Outside->front().Brush != Wedge->Brush;

        Pieces Rim;

        for ( auto &Piece : *Outside )
        {
            if ( Profile.InnerFaces.size() > 1 && InsideWall( Piece.Brush, span( Profile.Planes ).first( Profile.InnerFaces.size() ) ) )
                Island.push_back( std::move( Piece ) );
            else
                Rim.push_back( std::move( Piece ) );
        }

        if ( Rim.size() > 1 && Profile.nOuterPlanes > 1 )
        {
            if ( !bReverseRim )
                SeparateBevels( std::move( Wedge ), Profile, Ring.vecAxis, strMaterial, Rim );

            // Peter: The outside of a rounded cut is concave. Keep the solids
            // convex and let the mapper pick the whole section in Groups mode.
            if ( Rim.size() > 1 )
                for ( auto &Part : Rim )
                    Part.BatchGroup = Profiles.size();
        }

        if ( !Append( PiecesValue, std::move( Rim ), nLimit ) )
            return {};

        if ( bChanged && ( PiecesValue.size() > nLimit || ( PiecesValue.size() == nLimit && !Island.empty() ) || ( !bCanJoin && Island.size() > nLimit - PiecesValue.size() ) ) )
            return {};
    }

    if ( std::abs( dblSectorVolume - Core->Brush.Volume() ) > 1e-8 * Core->Brush.Volume() )
        return {};

    if ( !bChanged )
        return Pieces{ SourceValue };

    if ( bCanJoin )
    {
        if ( auto Tiers = WholeTiers( *Core, Ring, Profiles, Island, strMaterial ) )
            Island = std::move( *Tiers );
    }

    if ( !Append( PiecesValue, std::move( Island ), nLimit ) )
        return {};

    return PiecesValue;
}

optional<double> OpeningVolume( const BrushFragment_t &Core, const AxialProfile_t &Profile, std::string_view strMaterial )
{
    if ( Core.Brush.Faces().size() + Profile.Sides.size() <= CBrush::MAX_FACES )
    {
        auto Removed = optional{ Core };

        if ( !Trim( Removed, Profile.Sides, nullptr, strMaterial ) )
            return {};

        return Removed ? Removed->Brush.Volume() : 0.0;
    }

    // Peter: Two end caps can take the temporary opening past the face limit
    // even though each wall is simple. Measure it in two halves, without
    // introducing a divider into the editable pieces.
    const auto &Cutter = *Profile.pBrush;
    const auto vecMiddle = ( Cutter.Bounds().vecMins + Cutter.Bounds().vecMaxs ) * 0.5;
    const auto vecSide = Cross( Profile.Caps.front().vecNormal, Profile.Sides.front().vecNormal );
    const Plane_t Divider{ vecSide, Dot( vecMiddle, vecSide ) };
    vector<FacePlane_t> Planes;

    for ( const auto *pBrush : { &Core.Brush, &Cutter } )
        for ( const auto &Face : pBrush->Faces() )
            Planes.push_back( { Face.Plane, Face.Texture } );

    double dblVolume = 0;

    for ( const auto Plane : { Divider, Flipped( Divider ) } )
    {
        Planes.push_back( { Plane, TextureProjection_t::ForNormal( Plane.vecNormal ) } );
        HalfSpaceIntersection_t Result;
        const auto Half = CBrush::FromHalfSpaces( Planes, Result );

        if ( !Half && !Result.bBoundedWithoutVolume )
            return {};

        if ( Half )
            dblVolume += Half->Volume();

        Planes.pop_back();
    }

    return dblVolume;
}

optional<Pieces> AxialCut( const BrushFragment_t &Source, const AxialProfile_t &Profile, std::string_view strMaterial )
{
    if ( !Overlaps( Source.Brush.Bounds(), Profile.pBrush->Bounds() ) )
        return Pieces{ Source };

    Pieces Outside;
    optional<BrushFragment_t> Core{ Source };

    if ( !Trim( Core, Profile.Caps, &Outside, strMaterial ) || !Core )
        return {};

    const auto Removed = OpeningVolume( *Core, Profile, strMaterial );

    if ( !Removed )
        return {};

    if ( *Removed == 0 )
        return Pieces{ Source };

    // Peter: Measuring along the cut axis keeps both rims lined up,
    // including the extra facets from snapping a resized end to the grid.
    auto Walls = PartitionSides( *Core, Profile.Sides, strMaterial, Profile.Caps.front().vecNormal, &Profile );
    const double dblVolume = Core->Brush.Volume();

    if ( !Walls || std::abs( TotalVolume( *Walls ) + *Removed - dblVolume ) > 1e-8 * dblVolume )
        return {};

    std::ranges::move( *Walls, std::back_inserter( Outside ) );

    return Outside;
}

Vec3 OpeningCenter( const CBrush &Opening, const CBrush &Host, bool bShared )
{
    const auto fnInside = [&]( Vec3 vecPoint )
    {
        for ( const auto &Face : Opening.Faces() )
            if ( Face.Plane.dblDistance - Dot( Face.Plane.vecNormal, vecPoint ) <= 1e-5 )
                return false;

        return true;
    };

    // Peter: Keep symmetric cuts centred. On an irregular opening, the box
    // centre may be outside, but the mean of the vertices is always inside.
    auto vecInside = ( Opening.Bounds().vecMins + Opening.Bounds().vecMaxs ) * 0.5;

    if ( !fnInside( vecInside ) )
    {
        const auto &Vertices = Opening.Vertices();
        vecInside = std::accumulate( Vertices.begin(), Vertices.end(), Vec3{} ) * ( 1.0 / Vertices.size() );
    }

    // Peter: Overlapping cuts can leave almost coincident seams. Bias their
    // common point towards the middle of the remaining piece, keeping it
    // inside the opening so only the internal seams change.
    if ( bShared )
    {
        const auto vecMiddle = ( Host.Bounds().vecMins + Host.Bounds().vecMaxs ) * 0.5;
        const auto vecCandidate = vecInside + ( vecMiddle - vecInside ) * 0.25;

        if ( fnInside( vecCandidate ) )
            return vecCandidate;
    }

    return vecInside;
}

optional<Pieces> BoundaryCut( const BrushFragment_t &Source, const CBrush &Cutter, std::string_view strMaterial, bool bShared = false )
{
    if ( !Overlaps( Source.Brush.Bounds(), Cutter.Bounds() ) )
        return Pieces{ Source };

    // Peter: Clip the cutter first. Only the faces left inside the workpiece
    // can form walls. New caps lie on the outside of the workpiece.
    optional<BrushFragment_t> Removed{ BrushFragment_t{ Cutter, {} } };

    if ( !Trim( Removed, FacePlanes( Source.Brush ), nullptr, strMaterial ) )
        return {};

    if ( !Removed )
        return Pieces{ Source };

    const auto &Opening = Removed->Brush;
    const auto &Vertices = Opening.Vertices();
    const auto vecInside = OpeningCenter( Opening, Source.Brush, bShared );
    Pieces Parts;

    // Peter: A cap belongs to the host. Beyond the opening wall, its plane
    // already bounds this wedge. Only edges between two walls need a seam.
    vector<std::pair<std::size_t, std::size_t>> CapEdges;

    for ( std::size_t i = 0; i < Opening.Faces().size(); ++i )
    {
        if ( Removed->SourceFaces[i] )
            continue;

        const auto &Winding = Opening.Faces()[i].Winding;
        auto iPrevious = Winding.back();

        for ( auto iVertex : Winding )
        {
            CapEdges.emplace_back( iVertex, iPrevious );
            iPrevious = iVertex;
        }
    }

    std::ranges::sort( CapEdges );

    // Peter: Each ray from inside a convex opening leaves through one face.
    // Extend its edges through that same inside point to give neighbouring
    // walls a shared seam instead of extending each plane across the block.
    for ( std::size_t i = 0; i < Opening.Faces().size(); ++i )
    {
        if ( !Removed->SourceFaces[i] )
            continue;

        const auto &Face = Opening.Faces()[i];
        const auto vecCenter = FaceCenter( Opening, Face );
        vector<Plane_t> Planes;
        Planes.reserve( Face.Winding.size() + 1 );
        auto iPrevious = Face.Winding.back();

        for ( const auto iVertex : Face.Winding )
        {
            if ( std::ranges::binary_search( CapEdges, std::pair{ iPrevious, iVertex } ) )
            {
                iPrevious = iVertex;
                continue;
            }

            const auto vecA = Vertices[std::min( iPrevious, iVertex )];
            const auto vecB = Vertices[std::max( iPrevious, iVertex )];
            auto vecNormal = Cross( vecB - vecA, vecInside - vecA );

            if ( Dot( vecNormal, vecCenter - vecA ) > 0 )
                vecNormal = vecNormal * -1;

            auto Seam = Plane_t{ vecNormal, Dot( vecNormal, vecA ) }.Unit();

            if ( !Seam )
                return {};

            // Peter: All three points can share an exact grid coordinate.
            // Scaling and dividing it by the edge length can otherwise give
            // adjacent seams different distances on the same axial plane.
            for ( auto pAxis : { &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ } )
                if ( vecA.*pAxis == vecB.*pAxis && vecA.*pAxis == vecInside.*pAxis )
                    Seam->dblDistance = Seam->vecNormal.*pAxis * ( vecA.*pAxis );

            Planes.push_back( *Seam );
            iPrevious = iVertex;
        }

        // Peter: Establish the seam on the host first. Otherwise a rounded
        // wall crossing can be cut twice at the same enclosure corner.
        Planes.push_back( Flipped( Face.Plane ) );
        optional<BrushFragment_t> Part{ Source };

        if ( !Trim( Part, Planes, nullptr, strMaterial ) )
            return {};

        if ( Part )
            Parts.push_back( std::move( *Part ) );
    }

    const double dblVolume = Source.Brush.Volume();

    if ( std::abs( TotalVolume( Parts ) + Opening.Volume() - dblVolume ) > 1e-8 * dblVolume )
        return {};

    return Parts;
}

// Peter: An enclosure can split the retained end of an angled trim.
// This only chooses the cut order. Subtraction still tests every plane.
bool SingleWallTrim( const CBrush &Source, const CBrush &Cutter )
{
    bool bExposed = false;

    for ( const auto &Face : Cutter.Faces() )
    {
        const auto [vecNormal, dblDistance] = Face.Plane;

        for ( auto vecPoint : Source.Vertices() )
        {
            if ( Dot( vecNormal, vecPoint ) <= dblDistance )
                continue;

            if ( bExposed )
                return false;

            bExposed = true;
            break;
        }
    }

    return bExposed;
}

bool OrthogonalFaces( const CBrush &Brush )
{
    for ( const auto &Face : Brush.Faces() )
    {
        for ( const auto &Other : Brush.Faces() )
        {
            const double dblAlignment = std::abs( Dot( Face.Plane.vecNormal, Other.Plane.vecNormal ) );

            if ( dblAlignment > 1e-5 && dblAlignment < 1 - 1e-5 )
                return false;
        }
    }

    return true;
}

optional<Bounds_t> CutEnclosure( const Bounds_t &Host, Bounds_t Bounds, bool bAligned )
{
    const auto vecRoom = Host.vecMaxs - Host.vecMins;
    const auto vecSize = Bounds.vecMaxs - Bounds.vecMins;
    const auto nNarrow = std::ranges::count_if( COMPONENTS, [&]( auto C )
                                                {
                                                    return 2 * ( vecSize.*C ) <= vecRoom.*C;
                                                } );

    if ( nNarrow < 2 )
        return {};

    // Peter: Keep seams local on a large block. A tight enclosure can graze
    // individual corners of a faceted surface and leave hairline edges.
    if ( !bAligned )
    {
        for ( auto C : COMPONENTS )
        {
            const double dblMargin = ( vecSize.*C ) * 0.25;

            if ( Bounds.vecMins.*C - dblMargin > Host.vecMins.*C + 1 )
                Bounds.vecMins.*C -= dblMargin;

            if ( Bounds.vecMaxs.*C + dblMargin < Host.vecMaxs.*C - 1 )
                Bounds.vecMaxs.*C += dblMargin;
        }
    }

    return Bounds;
}

double ShortestEdge( const Pieces &Parts )
{
    double dblShortestSquared = std::numeric_limits<double>::max();

    for ( const auto &Part : Parts )
    {
        const auto &Vertices = Part.Brush.Vertices();

        for ( const auto &Face : Part.Brush.Faces() )
        {
            auto iPrevious = Face.Winding.back();

            for ( auto iVertex : Face.Winding )
            {
                if ( iVertex > iPrevious )
                {
                    const auto vecEdge = Vertices[iVertex] - Vertices[iPrevious];
                    dblShortestSquared = std::min( dblShortestSquared, Dot( vecEdge, vecEdge ) );
                }

                iPrevious = iVertex;
            }
        }
    }

    return std::sqrt( dblShortestSquared );
}

struct SeamQuality_t
{
    std::size_t nShortEdges{};
    double dblSmallestArea = std::numeric_limits<double>::max();
    bool bCollapsed{};
};

SeamQuality_t MeasureSeams( const Pieces &Parts, double dblGoal )
{
    SeamQuality_t Quality;

    for ( const auto &Part : Parts )
    {
        const auto &Points = Part.Brush.Vertices();

        for ( const auto &Face : Part.Brush.Faces() )
        {
            const auto vecBase = Points[Face.Winding.front()];
            auto iPrevious = Face.Winding.back();
            auto vecPrevious = binary::FloatPoint( Points[iPrevious] );
            auto vecLastEdge = vecPrevious - binary::FloatPoint( Points[Face.Winding[Face.Winding.size() - 2]] );
            Vec3 vecArea;

            for ( auto iVertex : Face.Winding )
            {
                const auto vecA = Points[iPrevious];
                const auto vecB = Points[iVertex];
                vecArea = vecArea + Cross( vecA - vecBase, vecB - vecBase );

                if ( iVertex > iPrevious )
                    Quality.nShortEdges += Length( vecB - vecA ) < dblGoal;

                const auto vecRounded = binary::FloatPoint( vecB );
                const auto vecEdge = vecRounded - vecPrevious;
                Quality.bCollapsed |= !( Dot( Cross( vecLastEdge, vecEdge ), Face.Plane.vecNormal ) > 0 );
                vecLastEdge = vecEdge;
                vecPrevious = vecRounded;
                iPrevious = iVertex;
            }

            Quality.dblSmallestArea = std::min( Quality.dblSmallestArea, 0.5 * Length( vecArea ) );
        }
    }

    return Quality;
}

double MinimumSpan( const Pieces &Parts );

vector<Plane_t> ThroughWalls( const CBrush &Source, const CBrush &Cutter )
{
    const auto &Faces = Cutter.Faces();
    const auto nWalls = Faces.size() - 2;

    if ( nWalls < 3 || Cutter.Vertices().size() != 2 * nWalls )
        return {};

    const auto fnCovers = [&]( const BrushFace_t &Face )
    {
        return Face.Winding.size() == nWalls && std::ranges::all_of( Source.Vertices(), [&]( Vec3 vecPoint )
                                                                     {
                                                                         return Dot( Face.Plane.vecNormal, vecPoint ) < Face.Plane.dblDistance;
                                                                     } );
    };

    for ( const auto &Cap : Faces )
    {
        if ( !fnCovers( Cap ) )
            continue;

        // Peter: Opposite caps must bracket the entire source. Every other
        // face must connect an edge on each cap, in the same cyclic order.
        const auto Other = std::ranges::find_if( Faces, [&]( const auto &Face )
                                                 {
                                                     return Face.Plane.vecNormal == Cap.Plane.vecNormal * -1 && fnCovers( Face );
                                                 } );

        if ( Other == Faces.end() )
            continue;

        vector<Plane_t> Walls;

        for ( auto iVertex : Cap.Winding )
        {
            const auto Wall = std::ranges::find_if( Faces, [&]( const BrushFace_t &Face )
                                                    {
                                                        const auto &Loop = Face.Winding;

                                                        if ( Loop.size() != 4 )
                                                            return false;

                                                        const auto It = std::ranges::find( Loop, iVertex );

                                                        if ( It == Loop.end() )
                                                            return false;

                                                        const auto i = std::size_t( It - Loop.begin() );
                                                        const auto &End = Other->Winding;
                                                        const auto iPrevious = Cap.Winding[( Walls.size() + nWalls - 1 ) % nWalls];

                                                        return Loop[( i + 1 ) % 4] == iPrevious &&
                                                               std::ranges::find( End, Loop[( i + 2 ) % 4] ) != End.end() &&
                                                               std::ranges::find( End, Loop[( i + 3 ) % 4] ) != End.end();
                                                    } );

            if ( Wall == Faces.end() )
                return {};

            Walls.push_back( Wall->Plane );
        }

        return Walls;
    }

    return {};
}

// Peter: From outside a convex cross section the visible walls form
// one continuous run. Each exterior point lies beyond its last visible
// wall and behind the next. Stop each strip at that next wall.
Pieces ThroughStrips( const BrushFragment_t &Source, span<const Plane_t> Walls, std::string_view strMaterial )
{
    Pieces Parts;
    auto Previous = Walls.back();

    for ( auto Wall : Walls )
    {
        optional<BrushFragment_t> Part{ Source };

        if ( !Trim( Part, std::array{ Flipped( Previous ), Wall }, nullptr, strMaterial ) )
            return {};

        if ( Part )
            Parts.push_back( std::move( *Part ) );

        Previous = Wall;
    }

    return Parts;
}

void ReviewThroughCut( const BrushFragment_t &Source, const CBrush &Cutter, std::string_view strMaterial, Pieces &Parts )
{
    auto Walls = ThroughWalls( Source.Brush, Cutter );

    if ( Walls.empty() )
        return;

    const auto Before = MeasureSeams( Parts, binary::MAX_POSITION_DRIFT );
    const double dblVolume = TotalVolume( Parts );
    const double dblSpan = MinimumSpan( Parts );

    // Peter: Try both strip directions first. Then start a conventional
    // subtraction at each wall in turn, walking around the opening.
    for ( std::size_t i = 0; i < 2 + 2 * Walls.size(); ++i )
    {
        Pieces Alternative;

        if ( i < 2 )
        {
            std::ranges::reverse( Walls );
            Alternative = ThroughStrips( Source, Walls, strMaterial );
        }
        else
        {
            if ( i == 2 + Walls.size() )
                std::ranges::reverse( Walls );

            std::ranges::rotate( Walls, std::next( Walls.begin() ) );
            optional<BrushFragment_t> Core{ Source };

            if ( !Trim( Core, Walls, &Alternative, strMaterial ) || !Core )
                continue;
        }

        if ( Alternative.size() < 2 || Alternative.size() > Parts.size() || ShortestEdge( Alternative ) < binary::MAX_POSITION_DRIFT ||
             MinimumSpan( Alternative ) < std::min( 1.0, dblSpan ) || std::abs( TotalVolume( Alternative ) - dblVolume ) > 1e-8 * dblVolume )
            continue;

        const auto After = MeasureSeams( Alternative, binary::MAX_POSITION_DRIFT );

        if ( !After.bCollapsed && After.dblSmallestArea >= Before.dblSmallestArea )
        {
            Parts = std::move( Alternative );

            return;
        }
    }
}

void ReviewEnclosure( const BrushFragment_t &Source, const CBrush &Cutter, std::string_view strMaterial, Pieces &Parts )
{
    // Peter: A box around the opening can just graze an existing corner.
    // Use the short edge only to rank layouts. A real narrow gap must survive
    // every ordering of the same cutter planes.
    const auto vecSize = Cutter.Bounds().vecMaxs - Cutter.Bounds().vecMins;
    const double dblGoal = std::min( { 1.0, vecSize.dblX / 128, vecSize.dblY / 128, vecSize.dblZ / 128 } );
    double dblBest = ShortestEdge( Parts );

    if ( dblBest >= dblGoal )
        return;

    const double dblVolume = TotalVolume( Parts );
    double dblSpan = std::min( dblGoal, MinimumSpan( Parts ) );
    auto Planes = FacePlanes( Cutter );
    const auto nAttempts = std::min<std::size_t>( 12, Planes.size() );

    for ( std::size_t i = 0; i < nAttempts && dblBest < dblGoal; ++i )
    {
        auto Alternative = partition::SubtractConvex( Source, Cutter, Planes, strMaterial );
        std::ranges::rotate( Planes, std::next( Planes.begin() ) );

        if ( !Alternative || Alternative->empty() || Alternative->size() > Parts.size() ||
             ( Alternative->size() == 1 && Alternative->front().Brush == Source.Brush ) ||
             std::abs( TotalVolume( *Alternative ) - dblVolume ) > 1e-8 * dblVolume )
            continue;

        const double dblLength = ShortestEdge( *Alternative );
        const double dblNewSpan = std::min( dblGoal, MinimumSpan( *Alternative ) );

        // Peter: A short edge on a full-sized brush is preferable to a
        // separate shaving. Compare thickness first up to the search goal.
        if ( dblNewSpan > dblSpan || ( dblNewSpan == dblSpan && dblLength > dblBest ) )
        {
            dblBest = dblLength;
            dblSpan = dblNewSpan;
            Parts = std::move( *Alternative );
        }
    }

    // Peter: Equally thick layouts can differ at a nearly straight corner.
    // Try the opposite plane order if rounding a turn would flatten it.
    if ( dblBest < binary::MAX_POSITION_DRIFT && Planes.size() <= nAttempts && MeasureSeams( Parts, binary::MAX_POSITION_DRIFT ).bCollapsed )
    {
        std::ranges::reverse( Planes );

        for ( std::size_t i = 0; i < nAttempts; ++i )
        {
            auto Alternative = partition::SubtractConvex( Source, Cutter, Planes, strMaterial );
            std::ranges::rotate( Planes, std::next( Planes.begin() ) );

            if ( !Alternative || Alternative->size() < 2 || Alternative->size() > Parts.size() ||
                 std::abs( TotalVolume( *Alternative ) - dblVolume ) > 1e-8 * dblVolume ||
                 MinimumSpan( *Alternative ) < dblSpan || ShortestEdge( *Alternative ) < dblBest )
                continue;

            if ( !MeasureSeams( *Alternative, binary::MAX_POSITION_DRIFT ).bCollapsed )
            {
                Parts = std::move( *Alternative );

                return;
            }
        }
    }

    if ( dblBest >= dblGoal || OrthogonalFaces( Cutter ) )
        return;

    // Peter: A wall extended past the opening can shave a triangular face
    // off a distant corner. Try seams from the opening itself. Avoid trading
    // that triangle for extra short edges or corners that coincide in float.
    auto Alternative = BoundaryCut( Source, Cutter, strMaterial );

    if ( !Alternative || Alternative->size() < 2 || Alternative->size() > Parts.size() ||
         std::abs( TotalVolume( *Alternative ) - dblVolume ) > 1e-8 * dblVolume || MinimumSpan( *Alternative ) <= MinimumSpan( Parts ) )
        return;

    // Peter: Count edges within the binary formats' maximum position error
    // separately from the much larger scale used to trigger the search.
    const auto Before = MeasureSeams( Parts, binary::MAX_POSITION_DRIFT );
    const auto After = MeasureSeams( *Alternative, binary::MAX_POSITION_DRIFT );

    if ( !After.bCollapsed && After.nShortEdges <= Before.nShortEdges && After.dblSmallestArea > Before.dblSmallestArea )
        Parts = std::move( *Alternative );
}

optional<Pieces> LocalizedCut( const BrushFragment_t &Source, const CBrush &Cutter, std::string_view strMaterial, bool bAligned )
{
    Pieces Outside;
    optional<BrushFragment_t> Core{ Source };
    const bool bStraight = OrthogonalFaces( Cutter );
    const auto Enclosure = bStraight ? Cutter.Bounds() : CutEnclosure( Source.Brush.Bounds(), Cutter.Bounds(), bAligned );

    if ( Enclosure && !Trim( Core, BoxPlanes( *Enclosure ), &Outside, strMaterial ) )
        return {};

    if ( !Core )
        return Pieces{ Source };

    optional<Pieces> Parts;

    if ( !bStraight )
        Parts = BoundaryCut( *Core, Cutter, strMaterial );

    if ( !Parts )
        Parts = partition::SubtractConvex( *Core, Cutter, FacePlanes( Cutter ), strMaterial );

    if ( !Parts )
        return {};

    if ( Parts->size() == 1 && Parts->front().Brush == Core->Brush )
        return Pieces{ Source };

    std::ranges::move( *Parts, std::back_inserter( Outside ) );

    // Peter: Bound the extra split work on high-sided primitives.
    if ( Enclosure && Outside.size() > 1 && Cutter.Faces().size() <= 32 )
        ReviewEnclosure( Source, Cutter, strMaterial, Outside );

    return Outside;
}

double MinimumSpan( const Pieces &Parts )
{
    double dblSmallest = std::numeric_limits<double>::max();

    for ( const auto &Part : Parts )
    {
        for ( const auto &Face : Part.Brush.Faces() )
        {
            const auto [dblLow, dblHigh] = AxialRange( Part.Brush, Part.Brush.Vertices().front(), Face.Plane.vecNormal );
            dblSmallest = std::min( dblSmallest, dblHigh - dblLow );
        }
    }

    return dblSmallest;
}

void ReviewRing( const BrushFragment_t &Source, const Ring_t &Ring, std::string_view strMaterial, Pieces &Parts,
                 std::size_t nFragmentLimit, bool bEnclosed )
{
    // Peter: The box around a tilted ring can leave a thin strip at a cap.
    // Try both bevel orders without the box. If the box failed to clip,
    // the forward order already supplied the fallback.
    const auto dblVolume = TotalVolume( Parts );
    const auto nLimit = Parts.size();
    constexpr double GOAL = binary::MAX_POSITION_DRIFT;

    for ( bool bReverse : { false, true } )
    {
        if ( !bReverse && !bEnclosed )
            continue;

        auto Alternative = RadialCut( Source, Ring, strMaterial, nLimit, {}, bReverse );

        if ( !Alternative || Alternative->empty() || std::abs( TotalVolume( *Alternative ) - dblVolume ) > 1e-8 * dblVolume )
            continue;

        const auto Before = MeasureSeams( Parts, GOAL );
        const auto After = MeasureSeams( *Alternative, GOAL );
        const double dblSpan = std::min( GOAL, MinimumSpan( Parts ) );
        const double dblNewSpan = std::min( GOAL, MinimumSpan( *Alternative ) );

        // Peter: Ignore roundoff-sized differences when ranking the span.
        const bool bThicker = dblNewSpan - dblSpan > 1e-8 * dblSpan;

        // Peter: An enclosure can add dividers that float32 cannot store
        // exactly. Prefer fewer pieces when all seam measures hold up.
        const bool bSimpler = Alternative->size() < Parts.size() && !After.bCollapsed && dblNewSpan == GOAL &&
                              After.nShortEdges <= Before.nShortEdges && After.dblSmallestArea >= Before.dblSmallestArea &&
                              ShortestEdge( *Alternative ) >= ShortestEdge( Parts );

        if ( bSimpler || ( bThicker && After.dblSmallestArea > Before.dblSmallestArea ) ||
             ( dblNewSpan == GOAL && dblSpan < GOAL ) ||
             ( dblNewSpan == GOAL && After.dblSmallestArea > Before.dblSmallestArea && ShortestEdge( *Alternative ) > ShortestEdge( Parts ) ) )
            Parts = std::move( *Alternative );
    }

    // Peter: A radial seam can graze a distant corner of the source. Stop it
    // halfway across the clear space outside the ring. Allow up to two
    // extra pieces only if both the shortest edge and smallest face improve.
    const auto Before = MeasureSeams( Parts, GOAL );

    if ( !Before.bCollapsed )
        return;

    const auto Host = Source.Brush.Bounds();
    const auto dblEdge = ShortestEdge( Parts );
    const auto dblSpan = MinimumSpan( Parts );
    const auto dblRoundoff = 8 * std::numeric_limits<double>::epsilon() * Length( Host.vecMaxs - Host.vecMins );

    // Peter: Keep an already thin layout unless its smallest edge is
    // at the rounding scale of the source. Never discard the thin piece.
    if ( dblSpan < GOAL && dblEdge > dblRoundoff )
        return;

    const auto Bounds = RingBounds( Ring );
    const auto nBudget = std::min( nFragmentLimit, Parts.size() + 2 );

    for ( std::size_t i = 0; i < COMPONENTS.size(); ++i )
    {
        if ( std::abs( Dot( AXES[i], Ring.vecAxis ) ) > 0.5 )
            continue;

        const auto C = COMPONENTS[i];
        vector<Plane_t> Planes;

        if ( Bounds.vecMaxs.*C + 2 < Host.vecMaxs.*C )
            Planes.push_back( { AXES[i], std::midpoint( Bounds.vecMaxs.*C, Host.vecMaxs.*C ) } );

        if ( Bounds.vecMins.*C - 2 > Host.vecMins.*C )
            Planes.push_back( { AXES[i] * -1, -std::midpoint( Bounds.vecMins.*C, Host.vecMins.*C ) } );

        if ( Planes.empty() )
            continue;

        for ( bool bReverse : { false, true } )
        {
            auto Alternative = RadialCut( Source, Ring, strMaterial, nBudget, Planes, bReverse );

            if ( !Alternative || Alternative->empty() || std::abs( TotalVolume( *Alternative ) - dblVolume ) > 1e-8 * dblVolume )
                continue;

            const auto After = MeasureSeams( *Alternative, GOAL );

            if ( After.nShortEdges < Before.nShortEdges && After.dblSmallestArea > 2 * Before.dblSmallestArea &&
                 ShortestEdge( *Alternative ) > 2 * dblEdge && MinimumSpan( *Alternative ) >= std::min( dblSpan, 1.0 ) * ( 1 - 1e-8 ) )
            {
                Parts = std::move( *Alternative );

                return;
            }
        }
    }
}

Pieces CutterRegions( const BrushFragment_t &Source, Cutters Nearby, std::string_view strMaterial )
{
    auto Bounds = Nearby.front()->Bounds();
    bool bAligned = true;

    for ( const auto *pCutter : Nearby )
    {
        if ( OrthogonalFaces( *pCutter ) || partition::Separated( Source.Brush, *pCutter ) )
            return { Source };

        Bounds.Include( pCutter->Bounds() );
        bAligned &= AxialProfile( *pCutter ).has_value();
    }

    if ( Nearby.size() == 2 && Nearby.front()->Bounds() == Nearby.back()->Bounds() )
        return { Source };

    const auto Enclosure = CutEnclosure( Source.Brush.Bounds(), Bounds, bAligned );
    optional<BrushFragment_t> Core{ Source };
    Pieces Outside;

    if ( Enclosure && ( !Trim( Core, BoxPlanes( *Enclosure ), &Outside, strMaterial ) || !Core || MinimumSpan( Outside ) < 1 ) )
        return { Source };

    // Peter: Where there's a gap, give each hole its own side of the block.
    // Otherwise one opening's seams can run straight through the other.
    if ( Nearby.size() == 2 )
    {
        const auto &A = Nearby.front()->Bounds();
        const auto &B = Nearby.back()->Bounds();

        for ( std::size_t i = 0; i < AXES.size(); ++i )
        {
            const auto C = COMPONENTS[i];
            const double dblLow = std::min( A.vecMaxs.*C, B.vecMaxs.*C );
            const double dblHigh = std::max( A.vecMins.*C, B.vecMins.*C );

            if ( dblLow >= dblHigh )
                continue;

            auto Split = partition::SplitFragment( *Core, { AXES[i], std::midpoint( dblLow, dblHigh ) }, strMaterial );

            if ( Split && Split->Behind && Split->Beyond )
            {
                Outside.push_back( std::move( *Split->Behind ) );
                Outside.push_back( std::move( *Split->Beyond ) );

                return Outside;
            }
        }
    }

    Outside.push_back( std::move( *Core ) );

    return Outside;
}

// Peter: A near-parallel split may be ill-conditioned until another face has
// shortened the piece. Only change the order, never the cutter half-spaces.
optional<Pieces> SubtractPiece( const BrushFragment_t &Piece, const CBrush &Cutter, vector<Plane_t> Planes,
                                std::string_view strMaterial )
{
    const auto nAttempts = std::min<std::size_t>( 12, Planes.size() );

    for ( std::size_t i = 0; i < nAttempts; ++i )
    {
        if ( auto Parts = partition::SubtractConvex( Piece, Cutter, Planes, strMaterial ) )
            return Parts;

        if ( !i && partition::Separated( Piece.Brush, Cutter ) )
            return Pieces{ Piece };

        std::ranges::rotate( Planes, std::next( Planes.begin() ) );
    }

    return {};
}

enum class CutOrder
{
    Boundary,
    Ends,
    InsideOut,
    OutsideIn,
    Reverse,
    Direct
};

optional<Pieces> CutSelection( Pieces Parts, Cutters Nearby, std::string_view strMaterial,
                               std::size_t nLimit, CutOrder Order )
{
    const bool bEndsFirst = Order == CutOrder::Ends;
    const bool bDirect = Order != CutOrder::Boundary && !bEndsFirst;
    auto Envelope = Nearby.front()->Bounds();

    for ( const auto *pBrush : Nearby )
        Envelope.Include( pBrush->Bounds() );

    const auto vecMiddle = ( Envelope.vecMins + Envelope.vecMaxs ) * 0.5;

    for ( const auto pCutter : Nearby )
    {
        auto Planes = FacePlanes( *pCutter );

        if ( Order == CutOrder::InsideOut || Order == CutOrder::OutsideIn )
        {
            std::ranges::stable_sort( Planes, {}, [&]( Plane_t Plane )
                                      {
                                          const auto dblRadius = Plane.dblDistance - Dot( Plane.vecNormal, vecMiddle );

                                          return Order == CutOrder::InsideOut ? dblRadius : -std::abs( dblRadius );
                                      } );
        }
        else if ( Order == CutOrder::Reverse )
            std::ranges::reverse( Planes );
        else if ( bEndsFirst )
        {
            const auto &Bounds = pCutter->Bounds();
            const auto vecCenter = ( Bounds.vecMins + Bounds.vecMaxs ) * 0.5;
            std::ranges::stable_sort( Planes, std::greater{}, [&]( Plane_t Plane )
                                      {
                                          return Plane.dblDistance - Dot( Plane.vecNormal, vecCenter );
                                      } );
        }

        // Peter: Right-angled faces already give straight cuts that can
        // continue across a joint between two neighbouring cutters.
        const auto Profile = bDirect ? std::nullopt : AxialProfile( *pCutter );
        const bool bShared = !bDirect && std::ranges::any_of( Nearby, [&]( const auto *pOther )
                                                              {
                                                                  return pOther != pCutter && Overlaps( pCutter->Bounds(), pOther->Bounds() );
                                                              } );
        const bool bProject = !bDirect && ( !bEndsFirst || !bShared ) && !OrthogonalFaces( *pCutter );
        Pieces Updated;
        Updated.reserve( Parts.size() );

        for ( auto &Piece : Parts )
        {
            // Peter: This pass owns the pieces. Move disjoint ones through
            // without copying their face loops and textures for each cutter.
            if ( !Overlaps( Piece.Brush.Bounds(), pCutter->Bounds() ) )
            {
                if ( Updated.size() >= nLimit )
                    return {};

                Updated.push_back( std::move( Piece ) );
                continue;
            }

            optional<Pieces> Carved;

            if ( bDirect && partition::Separated( Piece.Brush, *pCutter ) )
                Carved = Pieces{ Piece };
            else if ( Profile )
                Carved = AxialCut( Piece, *Profile, strMaterial );
            else if ( bProject )
                Carved = BoundaryCut( Piece, *pCutter, strMaterial, bShared );

            if ( !Carved )
                Carved = SubtractPiece( Piece, *pCutter, Planes, strMaterial );

            if ( !Carved || !Append( Updated, std::move( *Carved ), nLimit ) )
                return {};
        }

        Parts = std::move( Updated );
    }

    JoinNeighbours( Parts );

    return Parts;
}

}

optional<vector<BrushFragment_t>> CarveBrush( const CBrush &SourceValue, Cutters CuttersValue,
                                              std::string_view strMaterial, std::size_t nFragmentLimit )
{
    if ( strMaterial.empty() )
    {
        const auto Face = std::ranges::find_if( SourceValue.Faces(), []( const BrushFace_t &F )
                                                {
                                                    return !F.Texture.strName.empty();
                                                } );

        if ( Face != SourceValue.Faces().end() )
            strMaterial = Face->Texture.strName;
    }

    BrushFragment_t Original{ SourceValue, {} };

    for ( std::size_t iLoopIndex = 0; iLoopIndex < SourceValue.Faces().size(); ++iLoopIndex )
        Original.SourceFaces.push_back( iLoopIndex );

    vector<const CBrush *> Nearby;

    for ( const auto *pCutter : CuttersValue )
        if ( Overlaps( SourceValue.Bounds(), pCutter->Bounds() ) )
            Nearby.push_back( pCutter );

    if ( Nearby.empty() )
        return Pieces{ std::move( Original ) };

    if ( Nearby.size() > 1 )
    {
        // Peter: Nested tools have the same union as their enclosing box.
        // Require all six actual supports before using the bounds as geometry.
        auto Bounds = Nearby.front()->Bounds();

        for ( const auto *pBrush : Nearby )
            Bounds.Include( pBrush->Bounds() );

        const auto Planes = BoxPlanes( Bounds );
        const auto Box = std::ranges::find_if( Nearby, [&]( const auto *pBrush )
                                               {
                                                   return pBrush->Faces().size() == Planes.size() &&
                                                          std::ranges::all_of( Planes, [&]( Plane_t Plane )
                                                                               {
                                                                                   return std::ranges::find( pBrush->Faces(), Plane, &BrushFace_t::Plane ) != pBrush->Faces().end();
                                                                               } );
                                               } );

        if ( Box != Nearby.end() )
            Nearby = { *Box };
    }

    auto Ring = Nearby.size() > 1 ? ClosedRing( CuttersValue ) : std::nullopt;

    if ( !Ring && Nearby.size() != CuttersValue.size() )
        Ring = ClosedRing( Nearby );

    if ( Ring )
    {
        const auto Enclosure = RingEnvelope( Original.Brush, *Ring );
        auto ResultValue = RadialCut( Original, *Ring, strMaterial, nFragmentLimit, Enclosure );
        const bool bEnclosed = ResultValue && !Enclosure.empty();

        if ( !ResultValue && !Enclosure.empty() )
            ResultValue = RadialCut( Original, *Ring, strMaterial, nFragmentLimit, {} );

        if ( ResultValue )
        {
            if ( Ring->Sectors.size() <= 32 && !ResultValue->empty() && ShortestEdge( *ResultValue ) < binary::MAX_POSITION_DRIFT )
                ReviewRing( Original, *Ring, strMaterial, *ResultValue, nFragmentLimit, bEnclosed );

            return ResultValue;
        }
    }

    if ( Nearby.size() == 1 )
    {
        const auto &Cutter = *Nearby.front();
        optional<Pieces> Parts;

        if ( SingleWallTrim( SourceValue, Cutter ) )
            Parts = partition::SubtractConvex( Original, Cutter, FacePlanes( Cutter ), strMaterial );

        const auto Profile = Parts ? std::nullopt : AxialProfile( Cutter );

        if ( Profile && !Profile->StraightCenter )
            Parts = AxialCut( Original, *Profile, strMaterial );

        if ( !Parts )
            Parts = LocalizedCut( Original, Cutter, strMaterial, Profile.has_value() );

        // Peter: Clipping an enclosure first can leave nearly coincident points.
        // Retry on the original solid before giving up on a valid intersection.
        if ( !Parts )
            Parts = partition::SubtractConvex( Original, Cutter, FacePlanes( Cutter ), strMaterial );

        if ( !Parts && partition::Separated( SourceValue, Cutter ) )
            return Pieces{ std::move( Original ) };

        if ( !Parts || Parts->size() > nFragmentLimit )
            return {};

        // Peter: Check the chosen partition, including the fallback used
        // when an enclosure could not be clipped. Bound the work to two
        // strip orders and two starts per wall on small cutters.
        constexpr std::size_t MAX_THROUGH_WALLS = 12;

        if ( Parts->size() >= 2 && Cutter.Faces().size() <= MAX_THROUGH_WALLS + 2 && ShortestEdge( *Parts ) < binary::MAX_POSITION_DRIFT )
            ReviewThroughCut( Original, Cutter, strMaterial, *Parts );

        return Parts;
    }

    // Peter: Cutting a box around each separate brush splits the neighbours at
    // unrelated coordinates. Cut on the actual faces and rejoin convex neighbours.
    const auto InputOrder = Nearby;
    std::ranges::stable_sort( Nearby, {}, []( const CBrush *pBrush )
                              {
                                  const auto &[A, B] = pBrush->Bounds();

                                  return std::tuple{ A.dblX, A.dblY, A.dblZ, B.dblX, B.dblY, B.dblZ };
                              } );

    const auto Regions = CutterRegions( Original, Nearby, strMaterial );

    // Peter: Try the cut from both ends. If a nearly flush joint leaves a
    // shaving, try the end planes first too. Prefer fewer solids once each is
    // at least one unit thick. A real narrow gap must survive every ordering.
    optional<Pieces> Best;
    double dblBestSpan = 0;

    for ( const bool bReverse : { false, true } )
    {
        if ( bReverse )
            std::ranges::reverse( Nearby );

        for ( const auto Order : { CutOrder::Boundary, CutOrder::Ends } )
        {
            auto Parts = CutSelection( Regions, Nearby, strMaterial, nFragmentLimit, Order );

            if ( !Parts && Regions.size() > 1 )
                Parts = CutSelection( { Original }, Nearby, strMaterial, nFragmentLimit, Order );

            if ( !Parts )
                continue;

            const double dblSpan = std::min( 1.0, MinimumSpan( *Parts ) );

            if ( !Best || dblSpan > dblBestSpan || ( dblSpan == dblBestSpan && Parts->size() < Best->size() ) )
            {
                dblBestSpan = dblSpan;
                Best = std::move( Parts );
            }

            if ( dblSpan == 1 )
                break;
        }
    }

    if ( Best )
        return Best;

    // Peter: Projections and enclosures are optional. Start over on the uncut
    // source if a loaded joint cannot be constructed in either direction.
    Nearby = InputOrder;

    for ( int i = 0; i < 2; ++i )
    {
        if ( auto Parts = CutSelection( { Original }, Nearby, strMaterial, nFragmentLimit, CutOrder::InsideOut ) )
            return Parts;

        std::ranges::reverse( Nearby );
    }

    std::ranges::stable_sort( Nearby, {}, []( const auto *pBrush )
                              {
                                  return pBrush->Bounds().vecMins.dblX;
                              } );

    for ( const auto Order : { CutOrder::InsideOut, CutOrder::OutsideIn, CutOrder::Direct, CutOrder::Reverse } )
    {
        for ( int i = 0; i < 2; ++i )
        {
            std::ranges::reverse( Nearby );

            if ( auto Parts = CutSelection( { Original }, Nearby, strMaterial, nFragmentLimit, Order ) )
                return Parts;
        }
    }

    return {};
}

}
