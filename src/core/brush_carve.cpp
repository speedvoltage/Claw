#include "brush_partition.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <limits>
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

struct PrismSweep_t
{
    std::size_t iAxis;
    vector<double> Levels;
};

optional<PrismSweep_t> PrismSweep( const CBrush &Cutter )
{
    for ( std::size_t iDepth = 0; iDepth < AXES.size(); ++iDepth )
    {
        const auto nCapCount = std::ranges::count_if( Cutter.Faces(), [&]( const BrushFace_t &Face )
                                                      {
                                                          return std::abs( Face.Plane.vecNormal.*COMPONENTS[iDepth] ) == 1;
                                                      } );

        if ( nCapCount != 2 || !std::ranges::all_of( Cutter.Faces(), [&]( const BrushFace_t &Face )
                                                     {
                                                         const double dblN = std::abs( Face.Plane.vecNormal.*COMPONENTS[iDepth] );

                                                         return dblN == 0 || dblN == 1;
                                                     } ) )
            continue;

        const std::size_t iSweep = iDepth == 2 ? 1 : 2;
        const auto pCoord = COMPONENTS[iSweep];
        vector<double> Levels;

        for ( const auto vecPoint : Cutter.Vertices() )
            Levels.push_back( vecPoint.*pCoord );

        std::ranges::sort( Levels );
        const double dblRoundoff = 64 * std::numeric_limits<double>::epsilon() * ( std::abs( Levels.front() ) + std::abs( Levels.back() ) + Levels.back() - Levels.front() );
        vector<double> Distinct;

        for ( const double dblLevel : Levels )
            if ( Distinct.empty() || dblLevel - Distinct.back() > dblRoundoff )
                Distinct.push_back( dblLevel );

        if ( Distinct.size() > 2 )
            return PrismSweep_t{ iSweep, std::move( Distinct ) };
    }

    return {};
}

vector<Plane_t> FacePlanes( const CBrush &Cutter, const PrismSweep_t *pSweep = nullptr, double dblSample = 0 )
{
    vector<Plane_t> First;
    vector<Plane_t> Rest;

    for ( const auto &Face : Cutter.Faces() )
    {
        bool bActive = false;

        if ( pSweep )
        {
            const auto [iLow, iHigh] = std::ranges::minmax( Face.Winding, {}, [&]( std::size_t iLoopIndex )
                                                            {
                                                                return Cutter.Vertices()[iLoopIndex].*COMPONENTS[pSweep->iAxis];
                                                            } );

            bActive = Cutter.Vertices()[iLow].*COMPONENTS[pSweep->iAxis] < dblSample && Cutter.Vertices()[iHigh].*COMPONENTS[pSweep->iAxis] > dblSample;
        }

        ( bActive ? First : Rest ).push_back( Face.Plane );
    }

    std::ranges::sort( First, PlaneLess );
    std::ranges::sort( Rest, PlaneLess );
    First.insert( First.end(), Rest.begin(), Rest.end() );

    return First;
}

optional<Pieces> LocalizedCut( const BrushFragment_t &SourceValue, const CBrush &Cutter, std::string_view strMaterial )
{
    if ( !Overlaps( SourceValue.Brush.Bounds(), Cutter.Bounds() ) )
        return Pieces{ SourceValue };

    Pieces Outside;
    optional<BrushFragment_t> Core{ SourceValue };

    if ( !Trim( Core, BoxPlanes( Cutter.Bounds() ), &Outside, strMaterial ) )
        return {};

    if ( !Core )
        return Pieces{ SourceValue };

    const auto Sweep = PrismSweep( Cutter );
    const std::size_t iBands = Sweep ? Sweep->Levels.size() - 1 : 1;
    bool bChanged = false;

    for ( std::size_t iLoopIndex = 0; iLoopIndex < iBands && Core; ++iLoopIndex )
    {
        auto Band = std::move( Core );
        Core.reset();

        if ( iLoopIndex + 1 < iBands )
        {
            auto Split = partition::SplitFragment( *Band, { AXES[Sweep->iAxis], Sweep->Levels[iLoopIndex + 1] }, strMaterial );

            if ( !Split )
                return {};

            Band = std::move( Split->Behind );
            Core = std::move( Split->Beyond );
        }

        if ( !Band )
            continue;

        const double dblSample = Sweep ? std::midpoint( Sweep->Levels[iLoopIndex], Sweep->Levels[iLoopIndex + 1] ) : 0;
        auto Parts = partition::SubtractConvex( *Band, Cutter, FacePlanes( Cutter, Sweep ? &*Sweep : nullptr, dblSample ), strMaterial );

        if ( !Parts )
            return {};

        bChanged |= Parts->size() != 1 || Parts->front().Brush != Band->Brush;
        std::ranges::move( *Parts, std::back_inserter( Outside ) );
    }

    return bChanged ? std::move( Outside ) : Pieces{ SourceValue };
}

struct Joint_t
{
    std::size_t iFace;
    std::size_t iNeighbor;
    Plane_t Plane;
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

optional<Pieces> PyramidCut( const BrushFragment_t &Source, const CBrush &Cutter, std::string_view strMaterial )
{
    const auto &Faces = Cutter.Faces();
    const auto &Vertices = Cutter.Vertices();

    if ( Vertices.size() < 4 || Faces.size() != Vertices.size() )
        return {};

    const auto Base = std::ranges::find_if( Faces, [&]( const BrushFace_t &Face )
                                            {
                                                return Face.Winding.size() + 1 == Vertices.size();
                                            } );

    if ( Base == Faces.end() )
        return {};

    const auto &Rim = Base->Winding;
    std::size_t iApex = 0;

    while ( std::ranges::find( Rim, iApex ) != Rim.end() )
        ++iApex;

    const auto vecCenter = FaceCenter( Cutter, *Base );
    const auto vecAxis = Vertices[iApex] - vecCenter;
    vector<Plane_t> Seams;

    // Peter: Share each seam between the two adjacent sides of the spike.
    // The seams run along its axis, so they line up at both ends of a through cut.
    for ( std::size_t i = 0; i < Rim.size(); ++i )
    {
        const auto vecRay = Vertices[Rim[i]] - vecCenter;
        auto vecN = Cross( vecAxis, vecRay );

        if ( Dot( vecN, Vertices[Rim[( i + 1 ) % Rim.size()]] - vecCenter ) > 0 )
            vecN = vecN * -1;

        const auto Plane = Plane_t{ vecN, Dot( vecN, vecCenter ) }.Unit();

        if ( !Plane )
            return {};

        Seams.push_back( *Plane );
    }

    Pieces Outside;
    optional<BrushFragment_t> Core{ Source };

    if ( !Trim( Core, std::array{ Base->Plane }, &Outside, strMaterial ) || !Core )
        return {};

    double dblCovered = 0;
    bool bChanged = false;

    for ( std::size_t i = 0; i < Rim.size(); ++i )
    {
        const auto j = ( i + 1 ) % Rim.size();
        const auto Side = std::ranges::find_if( Faces, [&]( const BrushFace_t &Face )
                                                {
                                                    const auto &Loop = Face.Winding;

                                                    return Loop.size() == 3 && std::ranges::find( Loop, iApex ) != Loop.end() &&
                                                           std::ranges::find( Loop, Rim[i] ) != Loop.end() && std::ranges::find( Loop, Rim[j] ) != Loop.end();
                                                } );
        auto Sector = Core;

        if ( Side == Faces.end() || !Trim( Sector, std::array{ Seams[i], Flipped( Seams[j] ) }, nullptr, strMaterial ) )
            return {};

        if ( !Sector )
            continue;

        dblCovered += Sector->Brush.Volume();
        auto Split = partition::SplitFragment( *Sector, Side->Plane, strMaterial );

        if ( !Split )
            return {};

        bChanged |= Split->Behind.has_value();

        if ( Split->Beyond )
            Outside.push_back( std::move( *Split->Beyond ) );
    }

    if ( !bChanged || std::abs( dblCovered - Core->Brush.Volume() ) > 1e-8 * Core->Brush.Volume() )
        return {};

    return Outside;
}

void JoinNeighbours( Pieces &Parts )
{
    // Peter: Bound the pair search when carving a large selection into one solid.
    std::size_t nWork = 1024 * 1024;

    std::size_t i = 1;

    while ( i < Parts.size() )
    {
        std::size_t iNext = i + 1;

        for ( std::size_t j = 0; j < i; ++j )
        {
            const auto nCost = Parts[i].Brush.Faces().size() * Parts[j].Brush.Faces().size();

            if ( nCost > nWork )
                return;

            nWork -= nCost;
            auto Joined = partition::JoinFragments( Parts[j], Parts[i] );

            if ( !Joined )
                continue;

            Parts[j] = std::move( *Joined );
            Parts.erase( Parts.begin() + i );
            iNext = j;

            break;
        }

        i = iNext;
    }
}

bool MeetsPlane( const CBrush &Brush, const BrushFace_t &Face, Plane_t Plane, double dblRoundoff )
{
    const auto [iLow, iHigh] = std::ranges::minmax( Face.Winding, {}, [&]( std::size_t iLoopIndex )
                                                    {
                                                        return Dot( Plane.vecNormal, Brush.Vertices()[iLoopIndex] );
                                                    } );

    return Dot( Plane.vecNormal, Brush.Vertices()[iLow] ) <= Plane.dblDistance + dblRoundoff && Dot( Plane.vecNormal, Brush.Vertices()[iHigh] ) >= Plane.dblDistance - dblRoundoff;
}

bool FindRingJoints( Ring_t &Ring, Cutters CuttersValue, double &dblTolerance )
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

    dblTolerance = 8 * std::numeric_limits<float>::epsilon() * dblMagnitude;
    const double dblRoundoff = 256 * std::numeric_limits<double>::epsilon() * dblMagnitude;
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
            Ring.Sectors[A->iSector].Joints.push_back( { A->iFace, B->iSector, Seam } );
            Ring.Sectors[B->iSector].Joints.push_back( { B->iFace, A->iSector, Flipped( Seam ) } );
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
            Joint.Plane = { vecNormal, Dot( vecNormal, Ring.vecOrigin ) };
            const auto &Face = Sector.pCutter->Faces()[Joint.iFace];

            if ( !std::ranges::all_of( Face.Winding, [&]( std::size_t iLoopIndex )
                                       {
                                           return std::abs( Dot( vecNormal, Sector.pCutter->Vertices()[iLoopIndex] - Ring.vecOrigin ) ) <= dblTolerance;
                                       } ) )
                return {};
        }
    }

    return Ring;
}

optional<Plane_t> MatchingRimPlane( const CBrush &SourceValue, const Ring_t &Ring, const Joint_t &Joint, Vec3 vecRay,
                                    double dblTolerance )
{
    const auto fnOnSeam = [&]( Vec3 vecPoint )
    {
        return std::abs( Dot( Joint.Plane.vecNormal, vecPoint ) - Joint.Plane.dblDistance ) <= dblTolerance;
    };

    for ( const auto &Face : SourceValue.Faces() )
    {
        if ( std::abs( Dot( Face.Plane.vecNormal, Joint.Plane.vecNormal ) ) >= 1 - 1e-10 &&
             Dot( FaceCenter( SourceValue, Face ) - Ring.vecOrigin, vecRay ) > 0 &&
             std::ranges::all_of( Face.Winding, [&]( std::size_t iLoopIndex )
                                  {
                                      return fnOnSeam( SourceValue.Vertices()[iLoopIndex] );
                                  } ) )
            return Dot( Face.Plane.vecNormal, Joint.Plane.vecNormal ) > 0 ? Face.Plane : Flipped( Face.Plane );
    }

    for ( const auto &Face : SourceValue.Faces() )
    {
        for ( std::size_t iE = 0; iE < Face.Winding.size(); ++iE )
        {
            const auto iA = Face.Winding[iE];
            const auto iB = Face.Winding[( iE + 1 ) % Face.Winding.size()];

            if ( iA >= iB )
                continue;

            const auto vecFirst = SourceValue.Vertices()[iA];
            const auto vecSecond = SourceValue.Vertices()[iB];
            const auto vecEdge = vecSecond - vecFirst;

            if ( Dot( vecFirst - Ring.vecOrigin, vecRay ) <= 0 || !fnOnSeam( vecFirst ) || !fnOnSeam( vecSecond ) ||
                 Length( Cross( vecEdge, Ring.vecAxis ) ) > 1e-4 * Length( vecEdge ) )
                continue;

            auto vecNormal = Cross( vecEdge, vecFirst - Ring.vecOrigin );

            if ( Dot( vecNormal, Joint.Plane.vecNormal ) < 0 )
                vecNormal = vecNormal * -1;

            if ( auto Plane = Plane_t{ vecNormal, Dot( vecNormal, vecFirst ) }.Unit() )
                return Plane;
        }
    }

    return {};
}

void AlignRimJoints( const CBrush &SourceValue, Ring_t &Ring )
{
    const double dblTolerance = 8 * std::numeric_limits<float>::epsilon() * std::max( { 1.0, Length( SourceValue.Bounds().vecMins ), Length( SourceValue.Bounds().vecMaxs ) } );

    for ( std::size_t iLoopIndex = 0; iLoopIndex < Ring.Sectors.size(); ++iLoopIndex )
    {
        auto &Sector = Ring.Sectors[iLoopIndex];

        for ( auto &Joint : Sector.Joints )
        {
            if ( iLoopIndex > Joint.iNeighbor )
                continue;

            const auto vecSpoke = FaceCenter( *Sector.pCutter, Sector.pCutter->Faces()[Joint.iFace] ) - Ring.vecOrigin;

            if ( auto Fit = MatchingRimPlane( SourceValue, Ring, Joint, vecSpoke - Ring.vecAxis * Dot( vecSpoke, Ring.vecAxis ), dblTolerance ) )
            {
                Joint.Plane = *Fit;

                const auto Mate = std::ranges::find( Ring.Sectors[Joint.iNeighbor].Joints, iLoopIndex, &Joint_t::iNeighbor );
                Mate->Plane = Flipped( *Fit );
            }
        }
    }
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
        auto Bounds = Ring.Sectors.front().pCutter->Bounds();

        for ( const auto &Sector : Ring.Sectors )
            Bounds.Include( Sector.pCutter->Bounds() );

        const auto Enclosure = BoxPlanes( Bounds );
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

struct AxialContact_t
{
    Plane_t Plane;
    double dblTolerance;
    bool bTangent;
};

vector<AxialContact_t> AxialContacts( const CBrush &SourceValue, const Ring_t &Ring )
{
    const double dblTolerance = 4 * std::numeric_limits<float>::epsilon() * std::max( { 1.0, Length( SourceValue.Bounds().vecMins ), Length( SourceValue.Bounds().vecMaxs ) } );
    const double dblRoundoff = dblTolerance * std::numeric_limits<float>::epsilon() * 64;
    vector<AxialContact_t> Contacts;

    for ( const auto &Face : SourceValue.Faces() )
    {
        const auto Plane = Face.Plane;

        if ( std::abs( Dot( Plane.vecNormal, Ring.vecAxis ) ) < 1 - 1e-10 )
            continue;

        double dblLow = dblTolerance;
        double dblHigh = -dblTolerance;
        const bool bShared = std::ranges::all_of( Ring.Sectors, [&]( const Sector_t &Sector )
                                                  {
                                                      for ( const auto &Joint : Sector.Joints )
                                                      {
                                                          bool bMeets = false;

                                                          for ( const auto iVertex : Sector.pCutter->Faces()[Joint.iFace].Winding )
                                                          {
                                                              const double dblOffset = Dot( Plane.vecNormal, Sector.pCutter->Vertices()[iVertex] ) - Plane.dblDistance;

                                                              if ( std::abs( dblOffset ) <= dblTolerance )
                                                              {
                                                                  bMeets = true;
                                                                  dblLow = std::min( dblLow, dblOffset );
                                                                  dblHigh = std::max( dblHigh, dblOffset );
                                                              }
                                                          }

                                                          if ( !bMeets )
                                                              return false;
                                                      }

                                                      return true;
                                                  } );

        if ( bShared && dblLow <= dblRoundoff && dblHigh >= -dblRoundoff )
        {
            const bool bTangent = std::ranges::all_of( Ring.Sectors, [&]( const Sector_t &Sector )
                                                       {
                                                           return std::ranges::all_of( Sector.pCutter->Vertices(), [&]( Vec3 vecVertex )
                                                                                       {
                                                                                           return Dot( Plane.vecNormal, vecVertex ) - Plane.dblDistance <= dblTolerance;
                                                                                       } );
                                                       } );

            Contacts.push_back( { Plane, dblTolerance, bTangent } );
        }
    }

    return Contacts;
}

Vec3 ContactVertex( const Sector_t &Sector, std::size_t iVertex, const AxialContact_t &Contact,
                    span<const Plane_t> Envelope )
{
    const auto vecOriginal = Sector.pCutter->Vertices()[iVertex];
    const auto [vecNormal, dblDistance] = Contact.Plane;
    auto vecPoint = vecOriginal + vecNormal * ( dblDistance - Dot( vecNormal, vecOriginal ) );

    for ( const auto &Joint : Sector.Joints )
    {
        const auto &End = Sector.pCutter->Faces()[Joint.iFace].Winding;

        if ( std::ranges::find( End, iVertex ) == End.end() )
            continue;

        const auto vecN = Joint.Plane.vecNormal;
        const auto vecPerpendicular = vecN - vecNormal * Dot( vecNormal, vecN );
        vecPoint = vecPoint + vecPerpendicular * ( ( Joint.Plane.dblDistance - Dot( vecN, vecPoint ) ) / Dot( vecN, vecPerpendicular ) );
        const auto vecEdge = Cross( vecNormal, vecN );

        for ( const auto P : Envelope )
        {
            const auto dblAcross = Dot( vecEdge, P.vecNormal );

            if ( std::abs( dblAcross ) < 1e-5 || std::abs( Dot( P.vecNormal, vecOriginal ) - P.dblDistance ) > Contact.dblTolerance )
                continue;

            const auto vecCandidate = vecPoint + vecEdge * ( ( P.dblDistance - Dot( P.vecNormal, vecPoint ) ) / dblAcross );

            if ( Length( vecCandidate - vecOriginal ) <= Contact.dblTolerance )
                return vecCandidate;
        }

        break;
    }

    return vecPoint;
}

optional<Plane_t> ProfilePlane( const Sector_t &Sector, const BrushFace_t &Face,
                                span<const AxialContact_t> Contacts, span<const Plane_t> Envelope )
{
    const auto &Cutter = *Sector.pCutter;
    Plane_t ResultValue = Face.Plane;
    bool bTangentFit = false;

    for ( const auto &Contact : Contacts )
    {
        const auto Plane = Contact.Plane;
        vector<Vec3> EdgeValue;
        Vec3 vecRest;
        std::size_t nCount = 0;
        bool bEnters = false;

        for ( const auto iLoopIndex : Face.Winding )
        {
            const auto vecV = Cutter.Vertices()[iLoopIndex];
            const double dblOffset = Dot( Plane.vecNormal, vecV ) - Plane.dblDistance;

            if ( std::abs( dblOffset ) <= Contact.dblTolerance )
            {
                EdgeValue.push_back( ContactVertex( Sector, iLoopIndex, Contact, Envelope ) );
            }
            else
            {
                vecRest = vecRest + vecV;
                ++nCount;
                bEnters |= dblOffset < 0;
            }
        }

        if ( !bEnters )
            return {};

        if ( EdgeValue.size() != 2 || nCount == 0 || bTangentFit )
            continue;

        auto vecNormal = Cross( EdgeValue[1] - EdgeValue[0], vecRest * ( 1.0 / nCount ) - EdgeValue[0] );

        if ( Dot( vecNormal, ResultValue.vecNormal ) < 0 )
            vecNormal = vecNormal * -1;

        const auto Fit = Plane_t{ vecNormal, Dot( vecNormal, EdgeValue[0] ) }.Unit();

        if ( Fit && std::ranges::all_of( Face.Winding, [&]( std::size_t iLoopIndex )
                                         {
                                             return std::abs( Dot( Fit->vecNormal, Cutter.Vertices()[iLoopIndex] ) - Fit->dblDistance ) <= Contact.dblTolerance;
                                         } ) )
        {
            ResultValue = *Fit;
            bTangentFit = Contact.bTangent;
        }
    }

    return ResultValue;
}

struct RadialProfile_t
{
    vector<Plane_t> Planes;
    vector<std::size_t> InnerFaces;
    std::size_t nOuterPlanes{};
};

RadialProfile_t RadialProfile( const Sector_t &Sector, const Ring_t &Ring, Vec3 vecAnchor,
                               span<const AxialContact_t> Contacts, span<const Plane_t> Envelope )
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
        const auto Fit = ProfilePlane( Sector, Face, Contacts, Envelope );

        if ( !Fit )
            continue;

        const auto P = *Fit;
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

    const auto First = std::ranges::upper_bound( Wall.Slopes, dblBottom, {}, &WallSlope_t::dblStart );
    Wall.Slopes.erase( Wall.Slopes.begin(), std::prev( First ) );
    const auto Last = std::ranges::lower_bound( Wall.Slopes, dblTop, {}, &WallSlope_t::dblStart );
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

    const float flCoordinate = static_cast<float>( dblMagnitude );

    if ( !std::isfinite( flCoordinate ) )
        return {};

    const double dblUlp = std::nextafter( flCoordinate, std::numeric_limits<float>::infinity() ) - double( flCoordinate );
    const double dblTolerance = std::min( 2 * dblUlp, 1.0 / 1024 );

    if ( 64 * std::numeric_limits<double>::epsilon() * dblMagnitude > dblTolerance )
        return {};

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

struct Cylinder_t
{
    const CBrush *pBrush;
    std::array<Plane_t, 2> Caps;
    vector<Plane_t> Sides;
    vector<const BrushFace_t *> Walls;
    optional<Vec3> StraightCenter;
};

optional<Cylinder_t> CylinderProfile( const CBrush &Cutter )
{
    const auto &Faces = Cutter.Faces();
    const auto nVertices = Cutter.Vertices().size();
    const BrushFace_t *pBase = nullptr;
    const BrushFace_t *pEnd = nullptr;

    // Peter: The two parallel rims must account for every vertex. On a
    // triangular or square taper a wall can have as many corners as a rim.
    for ( const auto &Base : Faces )
    {
        if ( Base.Winding.size() * 2 < nVertices )
            continue;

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
    Cylinder_t Profile{ &Cutter, { pBase->Plane, pEnd->Plane }, {}, {}, {} };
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
    if ( pBase->Winding.size() <= 4 && dblMinSlope <= 1e-5 && dblMaxSlope >= -1e-5 )
        return {};

    if ( dblMinSlope >= -1e-5 && dblMaxSlope <= 1e-5 )
        Profile.StraightCenter = ( FaceCenter( Cutter, *pBase ) + FaceCenter( Cutter, *pEnd ) ) * 0.5;

    return Profile;
}

Plane_t AnchorSeam( Plane_t Seam, const Cylinder_t &Cylinder, std::size_t i, std::size_t j )
{
    // Peter: Visit the shared corners in the same order on both sides of the seam.
    const auto &A = *Cylinder.Walls[std::min( i, j )];
    const auto &B = *Cylinder.Walls[std::max( i, j )];
    const auto vecAxis = Cylinder.Caps.front().vecNormal;

    if ( Dot( vecAxis, A.Plane.vecNormal ) * Dot( vecAxis, B.Plane.vecNormal ) <= 0 )
        return Seam;

    // Peter: Snapping one rim can split a wall into nearly coplanar triangles.
    // Use their actual edge to avoid leaving a thin extra face at the joint.
    optional<Vec3> First;

    for ( const auto iVertex : A.Winding )
    {
        if ( std::ranges::find( B.Winding, iVertex ) == B.Winding.end() )
            continue;

        const auto vecPoint = Cylinder.pBrush->Vertices()[iVertex];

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
                                 std::string_view strMaterial, Vec3 vecAxis, const Cylinder_t *pCylinder = nullptr )
{
    Pieces Parts;
    vector<double> Weights;

    for ( const auto &Face : Sides )
    {
        if ( pCylinder && pCylinder->StraightCenter )
            Weights.push_back( Face.dblDistance - Dot( *pCylinder->StraightCenter, Face.vecNormal ) );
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

            if ( pCylinder && !pCylinder->StraightCenter )
                Planes.push_back( AnchorSeam( *Seam, *pCylinder, i, j ) );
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

    if ( !Trim( Wedge, Inner, nullptr, strMaterial ) || !Wedge )
        return;

    auto Bevels = PartitionSides( *Wedge, Outer, strMaterial, vecAxis );
    const double dblVolume = TotalVolume( Rim );

    if ( !Bevels || Bevels->empty() || Bevels->size() > Rim.size() || std::abs( TotalVolume( *Bevels ) - dblVolume ) > 1e-8 * dblVolume )
        return;

    Rim = std::move( *Bevels );
}

optional<Pieces> RadialCut( const BrushFragment_t &SourceValue, const Ring_t &Ring, std::string_view strMaterial,
                            std::size_t nLimit )
{
    optional<BrushFragment_t> Core{ SourceValue };
    Pieces PiecesValue;
    Pieces Island;
    const auto Envelope = RingEnvelope( SourceValue.Brush, Ring );

    if ( !Trim( Core, Envelope, &PiecesValue, strMaterial ) )
        return {};

    if ( !Core )
        return Pieces{ SourceValue };

    double dblSectorVolume = 0;
    bool bChanged = false;
    vector<RadialProfile_t> Profiles;
    const auto Contacts = AxialContacts( SourceValue.Brush, Ring );
    const auto vecAnchor = ProfileAnchor( Core->Brush, Ring );
    const bool bCanJoin = Ring.Sectors.size() + Core->Brush.Faces().size() + 2 <= CBrush::MAX_HALF_SPACES;

    for ( const auto &Sector : Ring.Sectors )
    {
        auto Wedge = Core;
        const auto &Cutter = *Sector.pCutter;
        Profiles.push_back( RadialProfile( Sector, Ring, vecAnchor, Contacts, Envelope ) );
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

optional<Pieces> CylinderCut( const BrushFragment_t &Source, const Cylinder_t &Cylinder, std::string_view strMaterial )
{
    if ( !Overlaps( Source.Brush.Bounds(), Cylinder.pBrush->Bounds() ) )
        return Pieces{ Source };

    Pieces Outside;
    optional<BrushFragment_t> Core{ Source };

    if ( !Trim( Core, Cylinder.Caps, &Outside, strMaterial ) || !Core )
        return {};

    auto Removed = Core;

    if ( !Trim( Removed, Cylinder.Sides, nullptr, strMaterial ) )
        return {};

    if ( !Removed )
        return Pieces{ Source };

    // Peter: Measuring along the cylinder axis keeps both rims lined up,
    // including the extra facets from snapping a resized end to the grid.
    auto Walls = PartitionSides( *Core, Cylinder.Sides, strMaterial, Cylinder.Caps.front().vecNormal, &Cylinder );
    const double dblVolume = Core->Brush.Volume();

    if ( !Walls || std::abs( TotalVolume( *Walls ) + Removed->Brush.Volume() - dblVolume ) > 1e-8 * dblVolume )
        return {};

    std::ranges::move( *Walls, std::back_inserter( Outside ) );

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

Pieces CylinderRegions( const BrushFragment_t &Source, Cutters Nearby, std::string_view strMaterial )
{
    auto Bounds = Nearby.front()->Bounds();

    for ( const auto *pCutter : Nearby )
    {
        if ( !CylinderProfile( *pCutter ) || partition::Separated( Source.Brush, *pCutter ) )
            return { Source };

        Bounds.Include( pCutter->Bounds() );
    }

    if ( Nearby.size() == 2 && Nearby.front()->Bounds() == Nearby.back()->Bounds() )
        return { Source };

    // Peter: Keep a small cluster's seams inside one common box. Leave wide
    // cuts alone where boxing them would just add narrow strips at the edges.
    const auto &Host = Source.Brush.Bounds();
    const auto vecRoom = Host.vecMaxs - Host.vecMins;
    const auto vecSize = Bounds.vecMaxs - Bounds.vecMins;
    const auto nNarrow = std::ranges::count_if( COMPONENTS, [&]( auto C )
                                                {
                                                    return 2 * ( vecSize.*C ) <= vecRoom.*C;
                                                } );

    optional<BrushFragment_t> Core{ Source };
    Pieces Outside;

    if ( nNarrow >= 2 && ( !Trim( Core, BoxPlanes( Bounds ), &Outside, strMaterial ) || !Core || MinimumSpan( Outside ) < 1 ) )
        return { Source };

    // Peter: Where there's a gap, give each hole its own side of the block.
    // Otherwise one cylinder's seams can run straight through the other.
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

optional<Pieces> CutSelection( Pieces Parts, Cutters Nearby, std::string_view strMaterial,
                               std::size_t nLimit, bool bEndsFirst )
{
    for ( const auto pCutter : Nearby )
    {
        vector<Plane_t> Planes;

        for ( const auto &Face : pCutter->Faces() )
            Planes.push_back( Face.Plane );

        if ( bEndsFirst )
        {
            const auto &Bounds = pCutter->Bounds();
            const auto vecCenter = ( Bounds.vecMins + Bounds.vecMaxs ) * 0.5;
            std::ranges::stable_sort( Planes, std::greater{}, [&]( Plane_t Plane )
                                      {
                                          return Plane.dblDistance - Dot( Plane.vecNormal, vecCenter );
                                      } );
        }

        const auto Cylinder = CylinderProfile( *pCutter );
        Pieces Updated;

        for ( const auto &Piece : Parts )
        {
            optional<Pieces> Carved;

            if ( Cylinder )
                Carved = CylinderCut( Piece, *Cylinder, strMaterial );

            if ( !Carved )
                Carved = partition::SubtractConvex( Piece, *pCutter, Planes, strMaterial );

            if ( !Carved && partition::Separated( Piece.Brush, *pCutter ) )
                Carved = Pieces{ Piece };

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

    auto Ring = ClosedRing( CuttersValue );

    if ( !Ring && Nearby.size() != CuttersValue.size() )
        Ring = ClosedRing( Nearby );

    if ( Ring )
    {
        AlignRimJoints( SourceValue, *Ring );

        if ( auto ResultValue = RadialCut( Original, *Ring, strMaterial, nFragmentLimit ) )
            return ResultValue;
    }

    if ( Nearby.size() == 1 )
    {
        const auto &Cutter = *Nearby.front();
        auto Parts = PyramidCut( Original, Cutter, strMaterial );

        if ( !Parts )
        {
            const auto Cylinder = CylinderProfile( Cutter );

            if ( Cylinder && !Cylinder->StraightCenter )
                Parts = CylinderCut( Original, *Cylinder, strMaterial );
        }

        if ( !Parts )
            Parts = LocalizedCut( Original, Cutter, strMaterial );

        if ( !Parts && partition::Separated( SourceValue, Cutter ) )
            return Pieces{ std::move( Original ) };

        if ( !Parts || Parts->size() > nFragmentLimit )
            return {};

        return Parts;
    }

    // Peter: Cutting a box around each separate brush splits the neighbours at
    // unrelated coordinates. Cut on the actual faces and rejoin convex neighbours.
    std::ranges::stable_sort( Nearby, {}, []( const CBrush *pBrush )
                              {
                                  const auto &[A, B] = pBrush->Bounds();

                                  return std::tuple{ A.dblX, A.dblY, A.dblZ, B.dblX, B.dblY, B.dblZ };
                              } );

    const auto Regions = CylinderRegions( Original, Nearby, strMaterial );

    // Peter: Try the cut from both ends. If a nearly flush joint leaves a
    // shaving, try the end planes first too. Prefer fewer solids once each is
    // at least one unit thick. A real narrow gap must survive every ordering.
    optional<Pieces> Best;
    double dblBestSpan = 0;

    for ( const bool bReverse : { false, true } )
    {
        if ( bReverse )
            std::ranges::reverse( Nearby );

        for ( const bool bEndsFirst : { false, true } )
        {
            auto Parts = CutSelection( Regions, Nearby, strMaterial, nFragmentLimit, bEndsFirst );

            if ( !Parts && Regions.size() > 1 )
                Parts = CutSelection( { Original }, Nearby, strMaterial, nFragmentLimit, bEndsFirst );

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

    return Best;
}

}
