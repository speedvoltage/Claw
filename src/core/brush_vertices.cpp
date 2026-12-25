#include "brush_vertices.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <cmath>
#include <limits>
#include <map>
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

constexpr std::size_t MAX_STAGED_VERTICES = 4 * CBrush::MAX_FACES;
constexpr double HULL_TOLERANCE = 64 * std::numeric_limits<double>::epsilon();

struct HullPoint_t
{
    Vec3 vecPosition;
    Vec3 vecLocal;
    vector<std::size_t> Sources;
};

struct Triangle_t
{
    std::array<std::size_t, 3> Corners;
    Vec3 vecNormal;
    double dblArea;
};

struct FaceRecipe_t
{
    BrushFace_t Definition;
    optional<std::size_t> SourceValue;
    bool bOriginalPlane{};
};

double LargestComponent( Vec3 vecValue )
{
    return std::max( { std::abs( vecValue.dblX ), std::abs( vecValue.dblY ), std::abs( vecValue.dblZ ) } );
}

double Length( Vec3 vecValue )
{
    return std::hypot( vecValue.dblX, vecValue.dblY, vecValue.dblZ );
}

Vec3 Divided( Vec3 vecValue, double dblDivisor )
{
    return { vecValue.dblX / dblDivisor, vecValue.dblY / dblDivisor, vecValue.dblZ / dblDivisor };
}

double PlaneError( Plane_t Plane, Vec3 vecPoint )
{
    return std::fma( Plane.vecNormal.dblX, vecPoint.dblX,
                     std::fma( Plane.vecNormal.dblY, vecPoint.dblY, std::fma( Plane.vecNormal.dblZ, vecPoint.dblZ, -Plane.dblDistance ) ) );
}

auto Coordinates( Vec3 vecPosition )
{
    return std::tuple{ vecPosition.dblX, vecPosition.dblY, vecPosition.dblZ };
}

optional<Triangle_t> GetTriangle( const vector<HullPoint_t> &Points, std::size_t iA, std::size_t iB, std::size_t iC,
                                  Vec3 vecInterior )
{
    const auto vecOrigin = Points[iA].vecLocal;
    const auto vecAb = Points[iB].vecLocal - vecOrigin;
    const auto vecAc = Points[iC].vecLocal - vecOrigin;
    const auto vecNormal = Cross( vecAb, vecAc );
    const auto dblArea = Length( vecNormal );

    if ( dblArea <= HULL_TOLERANCE * Length( vecAb ) * Length( vecAc ) )
    {
        return {};
    }

    const auto vecDirection = Divided( vecNormal, dblArea );
    const auto dblSide = Dot( vecDirection, vecInterior - vecOrigin );

    if ( dblSide == 0 )
    {
        return {};
    }

    if ( dblSide > 0 )
    {
        return Triangle_t{ { iA, iC, iB }, vecDirection * -1, dblArea };
    }

    return Triangle_t{ { iA, iB, iC }, vecDirection, dblArea };
}

double SignedDistance( const Triangle_t &Face, const vector<HullPoint_t> &Points, Vec3 vecPoint )
{
    return Dot( Face.vecNormal, vecPoint - Points[Face.Corners[0]].vecLocal );
}

optional<std::array<std::size_t, 4>> SeedTetrahedron( const vector<HullPoint_t> &Points, double dblTolerance )
{
    const auto fnFarthest = [&]( const auto &fnMeasure )
    {
        std::size_t iIndex = 0;
        double dblMaximum = 0;

        for ( std::size_t iLoopIndex = 1; iLoopIndex < Points.size(); ++iLoopIndex )
        {
            const auto Distance = fnMeasure( Points[iLoopIndex].vecLocal );

            if ( Distance > dblMaximum )
            {
                dblMaximum = Distance;
                iIndex = iLoopIndex;
            }
        }

        return std::pair{ iIndex, dblMaximum };
    };

    const auto vecOrigin = Points.front().vecLocal;
    const auto [iB, dblSquareLength] = fnFarthest( [&]( Vec3 vecPoint )
                                                   {
                                                       const auto vecOffset = vecPoint - vecOrigin;

                                                       return Dot( vecOffset, vecOffset );
                                                   } );

    if ( dblSquareLength <= dblTolerance * dblTolerance )
    {
        return {};
    }

    const auto vecAb = Points[iB].vecLocal - vecOrigin;
    const auto [iC, dblSquareArea] = fnFarthest( [&]( Vec3 vecPoint )
                                                 {
                                                     const auto vecArea = Cross( vecAb, vecPoint - vecOrigin );

                                                     return Dot( vecArea, vecArea );
                                                 } );

    if ( dblSquareArea <= dblSquareLength * dblTolerance * dblTolerance )
    {
        return {};
    }

    const auto vecNormal = Divided( Cross( vecAb, Points[iC].vecLocal - vecOrigin ), std::sqrt( dblSquareArea ) );
    const auto [iD, dblHeight] = fnFarthest( [&]( Vec3 vecPoint )
                                             {
                                                 return std::abs( Dot( vecNormal, vecPoint - vecOrigin ) );
                                             } );

    if ( dblHeight <= dblTolerance )
    {
        return {};
    }

    return std::array<std::size_t, 4>{ 0, iB, iC, iD };
}

bool AddPoint( vector<Triangle_t> &Hull, const vector<HullPoint_t> &Points,
               std::size_t iIndex, Vec3 vecInterior, double dblTolerance )
{
    using Edge = std::pair<std::size_t, std::size_t>;
    std::map<Edge, Edge> Horizon;
    vector<Triangle_t> Retained;
    Retained.reserve( Hull.size() );
    bool bVisible = false;

    for ( const auto &Face : Hull )
    {
        if ( SignedDistance( Face, Points, Points[iIndex].vecLocal ) <= dblTolerance )
        {
            Retained.push_back( Face );

            continue;
        }

        bVisible = true;

        for ( std::size_t iLoopIndex = 0; iLoopIndex < Face.Corners.size(); ++iLoopIndex )
        {
            const auto iFirst = Face.Corners[iLoopIndex];
            const auto iSecond = Face.Corners[( iLoopIndex + 1 ) % Face.Corners.size()];
            const auto [Found, bInserted] = Horizon.try_emplace( std::minmax( iFirst, iSecond ), iFirst, iSecond );

            if ( !bInserted )
            {
                if ( Found->second.first == iFirst )
                {
                    return false;
                }

                Horizon.erase( Found );
            }
        }
    }

    if ( !bVisible )
    {
        return true;
    }

    if ( Horizon.size() < 3 || Horizon.size() + Retained.size() > 2 * Points.size() - 4 )
    {
        return false;
    }

    for ( const auto &EdgeValue : Horizon )
    {
        const auto [iFirst, iSecond] = EdgeValue.second;
        const auto Face = GetTriangle( Points, iFirst, iSecond, iIndex, vecInterior );

        if ( !Face || Face->Corners[1] != iSecond )
        {
            return false;
        }

        Retained.push_back( *Face );
    }

    Hull.swap( Retained );

    return true;
}

using Facets = std::map<vector<std::size_t>, Triangle_t>;

optional<Facets> BuildFacets( const vector<HullPoint_t> &Points, double dblTolerance )
{
    const auto Seed = SeedTetrahedron( Points, dblTolerance );

    if ( !Seed )
    {
        return {};
    }

    const auto [iA, iB, iC, iD] = *Seed;
    const auto vecInterior = ( Points[iA].vecLocal + Points[iB].vecLocal + Points[iC].vecLocal + Points[iD].vecLocal ) * 0.25;
    vector<Triangle_t> Hull;

    for ( const auto &Initial : { GetTriangle( Points, iA, iB, iC, vecInterior ), GetTriangle( Points, iA, iB, iD, vecInterior ),
                                  GetTriangle( Points, iA, iC, iD, vecInterior ), GetTriangle( Points, iB, iC, iD, vecInterior ) } )
    {
        if ( !Initial )
        {
            return {};
        }

        Hull.push_back( *Initial );
    }

    for ( std::size_t iLoopIndex = 0; iLoopIndex < Points.size(); ++iLoopIndex )
    {
        if ( std::ranges::find( *Seed, iLoopIndex ) == Seed->end() && !AddPoint( Hull, Points, iLoopIndex, vecInterior, dblTolerance ) )
        {
            return {};
        }
    }

    Facets FacetsValue;

    for ( const auto &Face : Hull )
    {
        vector<std::size_t> Incident;

        for ( std::size_t iLoopIndex = 0; iLoopIndex < Points.size(); ++iLoopIndex )
        {
            const auto dblDistance = SignedDistance( Face, Points, Points[iLoopIndex].vecLocal );

            if ( dblDistance > 4 * dblTolerance )
            {
                return {};
            }

            if ( std::abs( dblDistance ) <= 4 * dblTolerance )
            {
                Incident.push_back( iLoopIndex );
            }
        }

        if ( Incident.size() < 3 )
        {
            return {};
        }

        auto [Stored, bInserted] = FacetsValue.try_emplace( std::move( Incident ), Face );

        if ( !bInserted && Stored->second.dblArea < Face.dblArea )
        {
            Stored->second = Face;
        }
    }

    if ( FacetsValue.size() < 4 || FacetsValue.size() > CBrush::MAX_FACES )
    {
        return {};
    }

    return FacetsValue;
}

TextureProjection_t DefaultProjection( Vec3 vecNormal, const TextureProjection_t &Donor )
{
    auto Texture = TextureProjection_t::ForNormal( vecNormal );
    Texture.strName = Donor.strName;

    return Texture;
}

vector<std::size_t> OuterCorners( Vec3 vecNormal, const vector<HullPoint_t> &Points,
                                  const vector<std::size_t> &Incident, double dblTolerance )
{
    struct FlatPoint_t
    {
        Vec2_t vecPosition;
        double dblHeight;
        std::size_t iIndex;
    };

    const std::array Components{ vecNormal.dblX, vecNormal.dblY, vecNormal.dblZ };
    const auto Major = std::ranges::max_element( Components, {}, []( double dblValue )
                                                 {
                                                     return std::abs( dblValue );
                                                 } );

    const auto iAxis = static_cast<std::size_t>( Major - Components.begin() );
    const auto iFirst = ( iAxis + 1 ) % 3;
    const auto iSecond = ( iAxis + 2 ) % 3;
    vector<FlatPoint_t> Flat;

    for ( const auto iLoopIndex : Incident )
    {
        const auto vecPoint = Points[iLoopIndex].vecLocal;
        const std::array Coordinates{ vecPoint.dblX, vecPoint.dblY, vecPoint.dblZ };
        Flat.push_back( { { Coordinates[iFirst], Coordinates[iSecond] }, -*Major * Coordinates[iAxis], iLoopIndex } );
    }

    std::ranges::sort( Flat, {}, []( const FlatPoint_t &Point )
                       {
                           return std::tuple{ Point.vecPosition.dblX, Point.vecPosition.dblY, Point.dblHeight, Point.iIndex };
                       } );

    const auto Repeated = std::ranges::unique( Flat, {}, &FlatPoint_t::vecPosition );
    Flat.erase( Repeated.begin(), Repeated.end() );

    if ( Flat.size() < 3 )
    {
        return {};
    }

    const auto fnLeftTurn = [dblTolerance]( Vec2_t vecA, Vec2_t vecB, Vec2_t vecC )
    {
        const Vec2_t vecAb{ vecB.dblX - vecA.dblX, vecB.dblY - vecA.dblY };
        const Vec2_t vecAc{ vecC.dblX - vecA.dblX, vecC.dblY - vecA.dblY };
        const auto dblArea = vecAb.dblX * vecAc.dblY - vecAb.dblY * vecAc.dblX;
        const auto dblAllowance = dblTolerance * ( std::abs( vecAb.dblX ) + std::abs( vecAb.dblY ) ) * ( std::abs( vecAc.dblX ) + std::abs( vecAc.dblY ) );

        return dblArea > dblAllowance;
    };

    const auto fnWriteHalf = [&]( auto Begin, auto End, vector<std::size_t> &Winding )
    {
        vector<FlatPoint_t> Half;

        for ( auto Current = Begin; Current != End; ++Current )
        {
            while ( Half.size() >= 2 && !fnLeftTurn( Half[Half.size() - 2].vecPosition, Half.back().vecPosition, Current->vecPosition ) )
            {
                Half.pop_back();
            }

            Half.push_back( *Current );
        }

        Half.pop_back();

        for ( const auto &Corner : Half )
        {
            Winding.push_back( Corner.iIndex );
        }
    };

    vector<std::size_t> Winding;
    fnWriteHalf( Flat.begin(), Flat.end(), Winding );
    fnWriteHalf( Flat.rbegin(), Flat.rend(), Winding );

    return Winding;
}

optional<FaceRecipe_t> DescribeFace( span<const BrushFace_t> OriginalFaces, const vector<HullPoint_t> &Points,
                                     const Triangle_t &Face, const vector<std::size_t> &Incident,
                                     const vector<std::bitset<CBrush::MAX_FACES>> &Sources,
                                     double dblTolerance, double dblWorldTolerance, std::string_view strMaterial )
{
    auto Winding = OuterCorners( Face.vecNormal, Points, Incident, dblTolerance );

    if ( Winding.size() < 3 )
    {
        return {};
    }

    std::array<std::size_t, CBrush::MAX_FACES> Overlap{};

    for ( const auto iLoopIndex : Winding )
    {
        std::bitset<CBrush::MAX_FACES> Matched;

        for ( const auto iVertex : Points[iLoopIndex].Sources )
        {
            Matched |= Sources[iVertex];
        }

        for ( std::size_t iInnerIndex = 0; iInnerIndex < OriginalFaces.size(); ++iInnerIndex )
        {
            if ( Matched.test( iInnerIndex ) )
            {
                ++Overlap[iInnerIndex];
            }
        }
    }

    std::size_t iDonor = 0;
    double dblBestAlignment = -2;

    for ( std::size_t iLoopIndex = 0; iLoopIndex < OriginalFaces.size(); ++iLoopIndex )
    {
        const auto &Original = OriginalFaces[iLoopIndex];
        const auto dblAlignment = Dot( Original.Plane.vecNormal, Face.vecNormal );

        if ( dblAlignment > 0 && Length( Cross( Original.Plane.vecNormal, Face.vecNormal ) ) <= 8 * dblTolerance && std::ranges::all_of( Incident, [&]( std::size_t iVertex )
                                                                                                                                         {
                                                                                                                                             return std::abs( PlaneError( Original.Plane, Points[iVertex].vecPosition ) ) <= dblWorldTolerance;
                                                                                                                                         } ) &&
             std::ranges::none_of( Points, [&]( const HullPoint_t &Point )
                                   {
                                       return PlaneError( Original.Plane, Point.vecPosition ) > dblWorldTolerance;
                                   } ) )
        {
            return FaceRecipe_t{ { Original.Plane, Original.Texture, std::move( Winding ) }, iLoopIndex, true };
        }

        if ( Overlap[iLoopIndex] > Overlap[iDonor] || ( Overlap[iLoopIndex] == Overlap[iDonor] && dblAlignment > dblBestAlignment ) )
        {
            iDonor = iLoopIndex;
            dblBestAlignment = dblAlignment;
        }
    }

    const auto vecPoint = Points[Face.Corners[0]].vecPosition;
    const auto fnDistanceFromOrigin = [&]( Vec3 vecNormal )
    {
        return std::fma( vecNormal.dblX, vecPoint.dblX, std::fma( vecNormal.dblY, vecPoint.dblY, vecNormal.dblZ * vecPoint.dblZ ) );
    };

    auto vecN = Cross( Points[Face.Corners[1]].vecPosition - vecPoint, Points[Face.Corners[2]].vecPosition - vecPoint );
    auto dblDistance = fnDistanceFromOrigin( vecN );

    if ( !IsFinite( vecN ) || vecN == Vec3{} || !std::isfinite( dblDistance ) )
    {
        vecN = Face.vecNormal;
        dblDistance = fnDistanceFromOrigin( vecN );
    }

    if ( !std::isfinite( dblDistance ) )
    {
        return {};
    }

    if ( OriginalFaces.empty() )
    {
        auto Texture = TextureProjection_t::ForNormal( vecN );
        Texture.strName = strMaterial;

        return FaceRecipe_t{ { { vecN, dblDistance }, std::move( Texture ), std::move( Winding ) }, {}, false };
    }

    const auto &OldTexture = OriginalFaces[iDonor].Texture;
    auto Texture = OldTexture.ValidForNormal( vecN ) ? OldTexture : DefaultProjection( vecN, OldTexture );
    const auto SourceValue = Overlap[iDonor] >= 3 ? optional{ iDonor } : std::nullopt;

    return FaceRecipe_t{ { { vecN, dblDistance }, std::move( Texture ), std::move( Winding ) }, SourceValue, false };
}

optional<CBrush> RebuildBrush( const vector<FaceRecipe_t> &Recipes, const vector<HullPoint_t> &Points )
{
    vector<bool> Used( Points.size() );

    for ( const auto &Recipe : Recipes )
    {
        for ( const auto iIndex : Recipe.Definition.Winding )
        {
            Used[iIndex] = true;
        }
    }

    vector<Vec3> Positions;
    vector<std::size_t> Remap( Points.size() );

    for ( std::size_t iLoopIndex = 0; iLoopIndex < Points.size(); ++iLoopIndex )
    {
        if ( Used[iLoopIndex] )
        {
            Remap[iLoopIndex] = Positions.size();
            Positions.push_back( Points[iLoopIndex].vecPosition );
        }
    }

    vector<BrushFace_t> Definitions;
    Definitions.reserve( Recipes.size() );

    for ( const auto &Recipe : Recipes )
    {
        Definitions.push_back( Recipe.Definition );

        for ( auto &iIndex : Definitions.back().Winding )
        {
            iIndex = Remap[iIndex];
        }
    }

    if ( auto Brush = CBrush::FromHull( Positions, Definitions ) )
    {
        return Brush;
    }

    for ( auto &Definition : Definitions )
    {
        Definition.Texture = DefaultProjection( Definition.Plane.vecNormal, Definition.Texture );
    }

    auto Brush = CBrush::FromHull( Positions, Definitions );

    if ( !Brush )
    {
        return {};
    }

    for ( std::size_t iLoopIndex = 0; iLoopIndex < Recipes.size(); ++iLoopIndex )
    {
        const std::array Change{ FaceTextureChange_t{ iLoopIndex, Recipes[iLoopIndex].Definition.Texture } };

        if ( auto Restored = Brush->WithFaceTextures( Change ) )
        {
            Brush = std::move( Restored );
        }
        else if ( Recipes[iLoopIndex].bOriginalPlane )
        {
            return {};
        }
    }

    return Brush;
}

bool MatchesHull( const CBrush &Brush, const vector<HullPoint_t> &Points, double dblAllowance )
{
    for ( const auto &Face : Brush.Faces() )
    {
        if ( std::ranges::any_of( Points, [&]( const HullPoint_t &Point )
                                  {
                                      return !( PlaneError( Face.Plane, Point.vecPosition ) <= dblAllowance );
                                  } ) )
        {
            return false;
        }
    }

    return true;
}

optional<BrushFragment_t> ConvexHull( const CBrush *pSource, span<const MappedVertex_t> Vertices, std::string_view strMaterial = {} )
{
    if ( Vertices.size() < 4 )
    {
        return {};
    }

    const auto OriginalFaces = pSource ? span<const BrushFace_t>( pSource->Faces() ) : span<const BrushFace_t>{};
    vector<bool> Supplied( pSource ? pSource->Vertices().size() : 0 );
    std::size_t iUnchanged = 0;

    for ( const auto &Vertex : Vertices )
    {
        if ( !IsFinite( Vertex.vecPosition ) )
        {
            return {};
        }

        if ( Vertex.SourceValue )
        {
            if ( *Vertex.SourceValue >= Supplied.size() || Supplied[*Vertex.SourceValue] )
            {
                return {};
            }

            Supplied[*Vertex.SourceValue] = true;

            if ( Vertex.vecPosition == pSource->Vertices()[*Vertex.SourceValue] )
            {
                ++iUnchanged;
            }
        }
    }

    if ( pSource && iUnchanged == pSource->Vertices().size() && std::ranges::all_of( Vertices, [&]( const MappedVertex_t &Vertex )
                                                                                     {
                                                                                         return Vertex.SourceValue || std::ranges::all_of( OriginalFaces, [&]( const BrushFace_t &Face )
                                                                                                                                           {
                                                                                                                                               const double dblPositionScale = std::max( LargestComponent( Vertex.vecPosition ), std::abs( Face.Plane.dblDistance ) );

                                                                                                                                               return PlaneError( Face.Plane, Vertex.vecPosition ) <= HULL_TOLERANCE * dblPositionScale;
                                                                                                                                           } );
                                                                                     } ) )
    {
        BrushFragment_t ResultValue{ *pSource, {} };

        for ( std::size_t iLoopIndex = 0; iLoopIndex < OriginalFaces.size(); ++iLoopIndex )
        {
            ResultValue.SourceFaces.push_back( iLoopIndex );
        }

        return ResultValue;
    }

    auto Sorted = vector<MappedVertex_t>( Vertices.begin(), Vertices.end() );
    std::ranges::sort( Sorted, []( const MappedVertex_t &A, const MappedVertex_t &B )
                       {
                           return Coordinates( A.vecPosition ) < Coordinates( B.vecPosition );
                       } );

    vector<HullPoint_t> Points;
    const auto vecOrigin = Sorted.front().vecPosition;
    double dblSpan = 0;
    double dblMagnitude = 0;

    for ( const auto &Vertex : Sorted )
    {
        if ( Points.empty() || Points.back().vecPosition != Vertex.vecPosition )
        {
            const auto vecOffset = Vertex.vecPosition - vecOrigin;

            if ( !IsFinite( vecOffset ) )
            {
                return {};
            }

            dblSpan = std::max( dblSpan, LargestComponent( vecOffset ) );
            dblMagnitude = std::max( dblMagnitude, LargestComponent( Vertex.vecPosition ) );
            Points.push_back( { Vertex.vecPosition, vecOffset, {} } );
        }

        if ( Vertex.SourceValue )
        {
            Points.back().Sources.push_back( *Vertex.SourceValue );
        }
    }

    if ( Points.size() < 4 || dblSpan == 0 )
    {
        return {};
    }

    for ( auto &Point : Points )
    {
        Point.vecLocal = Divided( Point.vecLocal, dblSpan );
    }

    const auto dblRelativeError = 4 * std::numeric_limits<double>::epsilon() * ( dblMagnitude / dblSpan );
    const auto dblTolerance = std::max( HULL_TOLERANCE, dblRelativeError );
    const auto FacetsValue = BuildFacets( Points, dblTolerance );

    if ( !FacetsValue )
    {
        return {};
    }

    vector<std::bitset<CBrush::MAX_FACES>> Incident( Supplied.size() );

    for ( std::size_t iLoopIndex = 0; iLoopIndex < OriginalFaces.size(); ++iLoopIndex )
    {
        for ( const auto iVertex : OriginalFaces[iLoopIndex].Winding )
        {
            Incident[iVertex].set( iLoopIndex );
        }
    }

    const double dblWorldTolerance = HULL_TOLERANCE * std::max( dblSpan, dblMagnitude );
    vector<FaceRecipe_t> Recipes;
    Recipes.reserve( FacetsValue->size() );

    for ( const auto &[Support, TriangleValue] : *FacetsValue )
    {
        auto Recipe = DescribeFace( OriginalFaces, Points, TriangleValue, Support, Incident, dblTolerance, dblWorldTolerance, strMaterial );

        if ( !Recipe )
        {
            return {};
        }

        Recipes.push_back( std::move( *Recipe ) );
    }

    std::ranges::stable_sort( Recipes, {}, []( const FaceRecipe_t &Recipe )
                              {
                                  return Recipe.SourceValue.value_or( CBrush::MAX_FACES );
                              } );

    auto Reshaped = RebuildBrush( Recipes, Points );

    if ( !Reshaped || !MatchesHull( *Reshaped, Points, 8 * dblWorldTolerance ) )
    {
        return {};
    }

    BrushFragment_t ResultValue{ std::move( *Reshaped ), {} };

    for ( const auto &Recipe : Recipes )
    {
        ResultValue.SourceFaces.push_back( Recipe.SourceValue );
    }

    return ResultValue;
}

}

static optional<BrushFragment_t> ReshapeHull( const CBrush &Brush, span<const MappedVertex_t> Vertices )
{
    if ( Vertices.size() > MAX_STAGED_VERTICES )
        return {};

    if ( Brush.HasSubdividedFaces() && Vertices.size() == Brush.Vertices().size() )
    {
        vector<Vec3> Moved( Vertices.size() );
        vector<bool> Assigned( Vertices.size() );

        for ( const auto &Vertex : Vertices )
        {
            if ( !Vertex.SourceValue || *Vertex.SourceValue >= Moved.size() || Assigned[*Vertex.SourceValue] )
                break;

            Assigned[*Vertex.SourceValue] = true;
            Moved[*Vertex.SourceValue] = Vertex.vecPosition;
        }

        if ( std::ranges::all_of( Assigned, []( bool bSet )
                                  {
                                      return bSet;
                                  } ) )
        {
            auto Faces = Brush.Faces();

            for ( auto &Face : Faces )
            {
                const auto vecA = Moved[Face.Winding[0]];
                const auto vecB = Moved[Face.Winding[1]];
                const auto vecC = Moved[Face.Winding[2]];
                const auto vecNormal = Cross( vecB - vecA, vecC - vecA );
                Face.Plane = { vecNormal, Dot( vecNormal, vecA ) };
            }

            if ( auto Reshaped = CBrush::FromHull( Moved, Faces ) )
            {
                BrushFragment_t Kept{ std::move( *Reshaped ), {} };

                for ( std::size_t iLoopIndex = 0; iLoopIndex < Faces.size(); ++iLoopIndex )
                    Kept.SourceFaces.push_back( iLoopIndex );

                return Kept;
            }
        }
    }

    return ConvexHull( &Brush, Vertices );
}

optional<BrushFragment_t> ReshapeBrush( const CBrush &Brush, span<const MappedVertex_t> Vertices, bool bLockUV )
{
    auto Result = ReshapeHull( Brush, Vertices );

    if ( !Result || !bLockUV )
        return Result;

    vector<FaceTextureChange_t> Changes;
    vector<optional<Vec3>> Moved( Brush.Vertices().size() );

    for ( const auto &Vertex : Vertices )
        if ( Vertex.SourceValue && *Vertex.SourceValue < Moved.size() )
            Moved[*Vertex.SourceValue] = Vertex.vecPosition;

    for ( std::size_t iFace = 0; iFace < Result->SourceFaces.size(); ++iFace )
    {
        if ( !Result->SourceFaces[iFace] )
            continue;

        const auto &Source = Brush.Faces()[*Result->SourceFaces[iFace]];
        const auto &Face = Result->Brush.Faces()[iFace];
        const auto vecNormal = Face.Plane.vecNormal;
        vector<std::size_t> Shared;
        Vec3 vecOldCenter{};
        Vec3 vecNewCenter{};
        bool bChanged = false;

        for ( auto iVertex : Source.Winding )
        {
            if ( !Moved[iVertex] )
                continue;

            const auto vecNew = *Moved[iVertex];

            if ( std::none_of( Face.Winding.begin(), Face.Winding.end(), [&]( auto iIndex )
                               {
                                   return Result->Brush.Vertices()[iIndex] == vecNew;
                               } ) )
                continue;

            Shared.push_back( iVertex );
            vecNewCenter = vecNewCenter + vecNew;
            vecOldCenter = vecOldCenter + Brush.Vertices()[iVertex];
            bChanged |= vecNew != Brush.Vertices()[iVertex];
        }

        if ( !bChanged || Shared.size() < 3 )
            continue;

        // Peter: One affine map fits triangles exactly. Minimize the texel error on non-affine edits to larger faces.
        vecOldCenter = vecOldCenter * ( 1.0 / double( Shared.size() ) );
        vecNewCenter = vecNewCenter * ( 1.0 / double( Shared.size() ) );
        const auto vecX = *Moved[Shared.front()] - vecNewCenter;
        const auto vecY = Cross( vecNormal, vecX );
        const auto vecUV = Source.Texture.Texels( vecOldCenter );
        double dblXX = 0;
        double dblXY = 0;
        double dblYY = 0;
        Vec2_t vecU{}, vecV{};

        for ( auto iVertex : Shared )
        {
            const auto vecDelta = *Moved[iVertex] - vecNewCenter;
            const auto dblX = Dot( vecDelta, vecX );
            const auto dblY = Dot( vecDelta, vecY );
            const auto vecOriginal = Source.Texture.Texels( Brush.Vertices()[iVertex] );
            dblXX += dblX * dblX;
            dblXY += dblX * dblY;
            dblYY += dblY * dblY;
            vecU.dblX += dblX * ( vecOriginal.dblX - vecUV.dblX );
            vecU.dblY += dblY * ( vecOriginal.dblX - vecUV.dblX );
            vecV.dblX += dblX * ( vecOriginal.dblY - vecUV.dblY );
            vecV.dblY += dblY * ( vecOriginal.dblY - vecUV.dblY );
        }

        const auto dblDet = dblXX * dblYY - dblXY * dblXY;

        if ( dblDet <= 1e-12 * dblXX * dblYY )
            continue;

        auto Texture = Source.Texture;
        const auto fnGradient = [&]( Vec2_t vecValues )
        {
            return ( vecX * ( dblYY * vecValues.dblX - dblXY * vecValues.dblY ) +
                     vecY * ( dblXX * vecValues.dblY - dblXY * vecValues.dblX ) ) *
                   ( 1.0 / dblDet );
        };

        Texture.vecUAxis = fnGradient( vecU ) * Texture.vecScale.dblX;
        Texture.vecVAxis = fnGradient( vecV ) * Texture.vecScale.dblY;
        Texture.vecOffset = { vecUV.dblX - Dot( Texture.vecUAxis, vecNewCenter ) / Texture.vecScale.dblX,
                              vecUV.dblY - Dot( Texture.vecVAxis, vecNewCenter ) / Texture.vecScale.dblY };

        if ( Texture.ValidForNormal( vecNormal ) )
            Changes.push_back( { iFace, std::move( Texture ) } );
    }

    if ( !Changes.empty() )
    {
        auto Locked = Result->Brush.WithFaceTextures( Changes );

        if ( !Locked )
            return {};

        Result->Brush = std::move( *Locked );
    }

    return Result;
}

optional<CBrush> ConvexBrushFromPoints( span<const Vec3> Vertices, std::string_view strMaterial )
{
    if ( Vertices.size() > MAX_STAGED_VERTICES )
        return {};

    vector<MappedVertex_t> Points;
    Points.reserve( Vertices.size() );

    for ( const auto vecP : Vertices )
        Points.push_back( { vecP, {} } );

    auto Hull = ConvexHull( nullptr, Points, strMaterial );

    return Hull ? optional( std::move( Hull->Brush ) ) : std::nullopt;
}

Vec3 SnapPrimitivePoint( Vec3 vecPoint )
{
    const auto fnUnit = []( double dblValue )
    {
        const auto dblHalf = std::floor( dblValue ) + 0.5;

        if ( std::abs( dblValue - dblHalf ) <= 64 * std::numeric_limits<double>::epsilon() * std::max( 1.0, std::abs( dblValue ) ) )
            dblValue = dblHalf;

        return std::round( dblValue );
    };

    return { fnUnit( vecPoint.dblX ), fnUnit( vecPoint.dblY ), fnUnit( vecPoint.dblZ ) };
}

optional<CBrush> SnapPrimitiveVertices( const CBrush &Brush )
{
    vector<MappedVertex_t> Points;

    for ( const auto vecP : Brush.Vertices() )
        Points.push_back( { SnapPrimitivePoint( vecP ), Points.size() } );

    auto Hull = ConvexHull( &Brush, Points );

    if ( !Hull )
        return {};

    return std::move( Hull->Brush );
}

namespace
{

optional<BrushFragment_t> MergeWithoutEdgePoints( span<const CBrush *const> Brushes, vector<MappedVertex_t> &Points, double dblTolerance )
{
    // Peter: A cut can leave a corner in the middle of a longer hull edge.
    // Rounding at that corner can make one face keep it and the other skip it.
    vector<Vec3> Interior;

    for ( const auto pBrush : Brushes )
    {
        const auto &Vertices = pBrush->Vertices();

        for ( const auto &Face : pBrush->Faces() )
        {
            auto vecA = Vertices[Face.Winding.back()];

            for ( auto i : Face.Winding )
            {
                const auto vecB = Vertices[i];
                const auto vecEdge = vecB - vecA;

                for ( const auto &Point : Points )
                {
                    const auto vecBeyond = Point.vecPosition - vecB;

                    if ( Dot( vecEdge, vecBeyond ) <= 0 || LargestComponent( vecBeyond ) <= dblTolerance )
                        continue;

                    if ( Length( Cross( vecEdge, vecBeyond ) ) <= dblTolerance * Length( Point.vecPosition - vecA ) )
                    {
                        Interior.push_back( vecB );

                        break;
                    }
                }

                vecA = vecB;
            }
        }
    }

    if ( Interior.empty() )
        return {};

    std::erase_if( Points, [&]( const auto &Point )
                   {
                       return std::ranges::find( Interior, Point.vecPosition ) != Interior.end();
                   } );
    auto Hull = ConvexHull( Brushes.front(), Points );

    if ( !Hull )
        return {};

    for ( const auto pBrush : Brushes )
        for ( const auto vecPoint : pBrush->Vertices() )
            for ( const auto &Face : Hull->Brush.Faces() )
                if ( PlaneError( Face.Plane, vecPoint ) > dblTolerance )
                    return {};

    return Hull;
}

}

optional<BrushFragment_t> MergeBrushes( span<const CBrush *const> Brushes )
{
    if ( Brushes.size() < 2 )
        return {};

    vector<MappedVertex_t> Points;

    for ( const auto *pBrush : Brushes )
    {
        if ( !pBrush )
            return {};

        for ( std::size_t iLoopIndex = 0; iLoopIndex < pBrush->Vertices().size(); ++iLoopIndex )
            Points.push_back( { pBrush->Vertices()[iLoopIndex], pBrush == Brushes.front() ? optional{ iLoopIndex } : std::nullopt } );
    }

    auto Hull = ConvexHull( Brushes.front(), Points );

    if ( !Hull && Points.size() > MAX_STAGED_VERTICES )
        return {};

    if ( !Hull )
    {
        // Peter: Adjacent solids can reconstruct the same corner a few ULPs apart from different planes.
        double dblScale = 0;

        for ( const auto &Point : Points )
            dblScale = std::max( dblScale, LargestComponent( Point.vecPosition ) );

        const double dblTolerance = HULL_TOLERANCE * dblScale;
        std::sort( Points.begin(), Points.end(), []( const MappedVertex_t &A, const MappedVertex_t &B )
                   {
                       return Coordinates( A.vecPosition ) < Coordinates( B.vecPosition );
                   } );

        for ( std::size_t i = 0; i < Points.size(); ++i )
        {
            const auto vecPoint = Points[i].vecPosition;

            for ( std::size_t j = i + 1; j < Points.size() && Points[j].vecPosition.dblX - vecPoint.dblX <= dblTolerance; ++j )
                if ( LargestComponent( Points[j].vecPosition - vecPoint ) <= dblTolerance )
                    Points[j].vecPosition = vecPoint;
        }

        Hull = ConvexHull( Brushes.front(), Points );

        if ( !Hull )
            Hull = MergeWithoutEdgePoints( Brushes, Points, dblTolerance );

        if ( !Hull )
            return {};
    }

    vector<FaceTextureChange_t> Textures;

    for ( std::size_t iLoopIndex = 0; iLoopIndex < Hull->Brush.Faces().size(); ++iLoopIndex )
    {
        const auto Plane = Hull->Brush.Faces()[iLoopIndex].Plane;
        bool bMatched = false;

        for ( const auto *pBrush : Brushes )
        {
            for ( std::size_t iInnerIndex = 0; iInnerIndex < pBrush->Faces().size(); ++iInnerIndex )
            {
                const auto &Face = pBrush->Faces()[iInnerIndex];

                if ( Dot( Face.Plane.vecNormal, Plane.vecNormal ) < 1 - 1e-10 ||
                     std::abs( Face.Plane.dblDistance - Plane.dblDistance ) > 1e-8 * std::max( 1.0, std::abs( Plane.dblDistance ) ) )
                    continue;

                Textures.push_back( { iLoopIndex, Face.Texture } );
                Hull->SourceFaces[iLoopIndex] = pBrush == Brushes.front() ? optional{ iInnerIndex } : std::nullopt;
                bMatched = true;

                break;
            }

            if ( bMatched )
                break;
        }
    }

    if ( auto Textured = Hull->Brush.WithFaceTextures( Textures ) )
        Hull->Brush = std::move( *Textured );

    return Hull;
}

}
