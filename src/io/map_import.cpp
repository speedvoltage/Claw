#include "map_import.h"

#include "core/entity_editing.h"
#include "source_plane.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>

namespace claw
{

// Peter: UTF-8 byte ranges exclude overlong sequences, surrogates and code points beyond U+10FFFF.
// https://www.rfc-editor.org/rfc/rfc3629#section-4
bool ValidMapUTF8( std::string_view strBytes )
{
    while ( !strBytes.empty() )
    {
        const auto iLead = std::uint8_t( strBytes.front() );
        strBytes.remove_prefix( 1 );

        if ( iLead < 0x80 )
            continue;

        if ( iLead < 0xc2 || iLead > 0xf4 )
            return false;

        const std::size_t nFollowing = iLead < 0xe0 ? 1 : iLead < 0xf0 ? 2
                                                                       : 3;

        if ( nFollowing > strBytes.size() )
            return false;

        const auto iSecond = std::uint8_t( strBytes.front() );

        if ( ( iLead == 0xe0 && iSecond < 0xa0 ) || ( iLead == 0xed && iSecond >= 0xa0 ) ||
             ( iLead == 0xf0 && iSecond < 0x90 ) || ( iLead == 0xf4 && iSecond >= 0x90 ) )
            return false;

        for ( auto ch : strBytes.substr( 0, nFollowing ) )
            if ( ( ch & 0xc0 ) != 0x80 )
                return false;

        strBytes.remove_prefix( nFollowing );
    }

    return true;
}

bool MapWindingMatches( std::span<const Vec3> Points, std::span<const Vec3> Vertices, const BrushFace_t &Face,
                        double dblTolerance )
{
    const auto nCount = Face.Winding.size();

    if ( nCount != Points.size() )
        return false;

    for ( auto Corner = Points.begin(); Corner != Points.end(); ++Corner )
        if ( std::find( Points.begin(), Corner, *Corner ) != Corner )
            return false;

    for ( std::size_t iStart = 0; iStart < nCount; ++iStart )
    {
        for ( bool bReverse : { false, true } )
        {
            bool bMatches = true;

            for ( std::size_t iLoopIndex = 0; iLoopIndex < nCount; ++iLoopIndex )
            {
                const auto iIndex = bReverse ? ( iStart + nCount - iLoopIndex ) % nCount : ( iStart + iLoopIndex ) % nCount;
                const Vec3 vecActual = Vertices[Face.Winding[iIndex]];

                const auto vecError = vecActual - Points[iLoopIndex];

                if ( std::max( { std::abs( vecError.dblX ), std::abs( vecError.dblY ), std::abs( vecError.dblZ ) } ) > dblTolerance )
                {
                    bMatches = false;

                    break;
                }
            }

            if ( bMatches )
                return true;
        }
    }

    return false;
}

void MapRecovery_t::OmitSolid( const std::string &strWhere, const std::string &strReason )
{
    ++nOmittedSolids;
    Details.push_back( strWhere + ". Omitted solid. " + strReason );
}

void MapRecovery_t::OmitEntity( const std::string &strWhere, const std::string &strClass )
{
    ++nOmittedEntities;
    Details.push_back( strWhere + ". Omitted empty brush entity " + strClass );
}

void MapImport_t::Charge( std::size_t nBytes )
{
    constexpr std::size_t MAX_DECODED_BYTES = 512 * 1024 * 1024;

    if ( nBytes > MAX_DECODED_BYTES - nDecodedBytes )
        throw MapFileError_t{ "Decoded map exceeds the memory budget." };

    nDecodedBytes += nBytes;
}

void MapImport_t::CountObject()
{
    if ( ++nObjects > MAX_MAP_OBJECTS )
        throw MapFileError_t{ "Too many map objects." };

    Charge( sizeof( MapObject_t ) );
}

void MapImport_t::EntityFields( MapEntity_t &Entity, bool bWorldspawn )
{
    if ( Entity.strClassName.empty() )
        throw MapFileError_t{ "Missing entity class." };

    const auto StoredOrigin = Entity.RMFOrigin;
    const auto StoredFlags = Entity.RMFSpawnFlags;
    Entity.RMFOrigin.reset();
    Entity.RMFSpawnFlags.reset();
    bool bOrigin = false;
    bool bFlags = false;

    for ( const auto &[strKey, strValue] : Entity.Properties )
    {
        if ( strKey == "classname" && strValue != Entity.strClassName )
            throw MapFileError_t{ "Conflicting class names." };

        bOrigin |= strKey == "origin";
        bFlags |= strKey == "spawnflags";
    }

    std::erase_if( Entity.Properties, []( const auto &Field )
                   {
                       return Field.first == "classname";
                   } );

    nProperties += Entity.Properties.size();

    const auto Origin = EntityOrigin( Entity );
    const auto Flags = EntitySpawnFlags( Entity );

    if ( !Origin || !Flags )
        throw MapFileError_t{ "Invalid entity origin or spawnflags." };

    Entity.RMFOrigin = StoredOrigin;
    Entity.RMFSpawnFlags = StoredFlags;

    if ( bOrigin )
    {
        if ( StoredOrigin && *Origin != *StoredOrigin )
            ++Warnings["Explicit origins used instead of differing cached values"];

        Entity.RMFOrigin = Origin;
    }

    if ( bFlags )
    {
        if ( StoredFlags && std::uint32_t( *StoredFlags ) != *Flags )
            ++Warnings["Explicit spawnflags used instead of differing cached values"];

        Entity.RMFSpawnFlags = std::bit_cast<std::int32_t>( *Flags );
    }

    if ( bWorldspawn )
    {
        if ( bWorld || Entity.strClassName != "worldspawn" )
            throw MapFileError_t{ "Expected exactly one worldspawn." };

        bWorld = true;
        Map.WorldHeader = std::move( Entity.Header );
        Map.WorldProperties = std::move( Entity.Properties );
        Map.RMF->iWorldSpawnFlags = Entity.RMFSpawnFlags.value_or( 0 );
    }
    else if ( Entity.strClassName == "worldspawn" )
        throw MapFileError_t{ "Unexpected nested worldspawn." };
}

std::optional<CBrush> MapImport_t::BuildBrush( std::span<const FacePlane_t> Planes )
{
    const auto nWork = Planes.size() * Planes.size() * Planes.size();

    if ( nWork > MAX_MAP_PLANE_WORK - nPlaneWork )
        throw MapFileError_t{ "Brush construction budget exceeded." };

    nPlaneWork += nWork;

    return CBrush::FromPlanes( Planes );
}

// Peter: Use a long baseline and the point furthest from it. Three consecutive vertices can be almost collinear.
std::array<Vec3, 3> FaceTriangle( const std::vector<Vec3> &Points, bool bKeepEdge )
{
    std::array<Vec3, 3> Result{ Points.front(), Points.front(), Points.front() };
    double dblBest = 0;

    if ( bKeepEdge )
        Result[1] = Points[1];
    else
    {
        for ( auto vecPoint : Points )
        {
            const auto vecDelta = vecPoint - Result[0];
            const double dblLength = Dot( vecDelta, vecDelta );

            if ( dblLength > dblBest )
            {
                Result[1] = vecPoint;
                dblBest = dblLength;
            }
        }
    }

    dblBest = 0;

    for ( auto vecPoint : Points )
    {
        const auto vecArea = Cross( vecPoint - Result[0], Result[1] - Result[0] );
        const double dblArea = Dot( vecArea, vecArea );

        if ( dblArea > dblBest )
        {
            Result[2] = vecPoint;
            dblBest = dblArea;
        }
    }

    return Result;
}

// Peter: Rounding a shared vertex can split it into two adjacent corners. Match the entire boundary
// in cyclic order in either direction, including every point of both windings.
bool MatchesBoundary( const std::vector<Vec3> &Points, const CBrush &Brush, const BrushFace_t &Face )
{
    constexpr double TOLERANCE = 1.0 / 128;
    const auto &Winding = Face.Winding;
    const auto &Vertices = Brush.Vertices();

    if ( MapWindingMatches( Points, Vertices, Face, TOLERANCE ) )
        return true;

    for ( auto It = Points.begin(); It != Points.end(); ++It )
        if ( std::find( Points.begin(), It, *It ) != It )
            return false;

    for ( std::size_t iStart = 0; iStart < Winding.size(); ++iStart )
    {
        for ( bool bReverse : { false, true } )
        {
            const auto fnNear = [&]( std::size_t i, std::size_t j )
            {
                const auto n = Winding.size();
                const auto vecDelta = Points[i % Points.size()] - Vertices[Winding[( iStart + ( bReverse ? n - j : j ) ) % n]];

                return std::max( { std::abs( vecDelta.dblX ), std::abs( vecDelta.dblY ), std::abs( vecDelta.dblZ ) } ) <= TOLERANCE;
            };

            std::size_t i = 0;
            std::size_t j = 0;

            while ( fnNear( i, j ) )
            {
                if ( i == Points.size() && j == Winding.size() )
                    return true;

                if ( i < Points.size() && j < Winding.size() && fnNear( i + 1, j + 1 ) )
                {
                    ++i;
                    ++j;
                }
                else if ( i < Points.size() && fnNear( i + 1, j ) )
                    ++i;
                else if ( j < Winding.size() && fnNear( i, j + 1 ) )
                    ++j;
                else
                    break;
            }
        }
    }

    return false;
}

MapResult<MapSolid_t> MapImport_t::Solid( const std::vector<ImportFace_t> &Faces, MapObjectHeader_t Header, bool bMatchNormal )
{
    const auto nFaces = Faces.size();

    if ( nFaces < 4 || nFaces > CBrush::MAX_FACES )
        throw MapFileError_t{ "Invalid number of brush faces." };

    Vec3 vecCenter;
    std::size_t nPoints = 0;

    for ( const auto &Face : Faces )
    {
        if ( Face.Points.size() < 3 || Face.Points.size() > CBrush::MAX_FACES )
            throw MapFileError_t{ "Invalid face vertex count." };

        for ( auto vecPoint : Face.Points )
            vecCenter = vecCenter + vecPoint;

        nPoints += Face.Points.size();
    }

    Charge( nFaces * ( sizeof( BrushFace_t ) + sizeof( MapSourceFace_t ) ) + nPoints * sizeof( Vec3 ) );
    vecCenter = vecCenter * ( 1.0 / double( nPoints ) );
    std::vector<FacePlane_t> Planes;
    std::vector<std::array<Vec3, 3>> Anchors;
    bool bStored = false;

    for ( const auto &Face : Faces )
    {
        auto Triangle = FaceTriangle( Face.Points );

        // Peter: Opposite corners can give equally strong triangles. A tiny
        // tilt on one can split an edge in a later cut. Break a float32 tie
        // with the stored normal only when three actual corners support it.
        if ( bMatchNormal && Face.Plane && Face.Plane->vecNormal != Vec3{} && Face.Points.size() > 3 )
        {
            const auto vecBase = Triangle[1] - Triangle[0];
            const auto vecArea = Cross( Triangle[2] - Triangle[0], vecBase );
            const double dblMinimum = Dot( vecArea, vecArea ) * ( 1 - 8 * std::numeric_limits<float>::epsilon() );

            for ( auto vecPoint : Face.Points )
            {
                const auto vecOther = Cross( vecPoint - Triangle[0], vecBase );

                if ( dblMinimum > 0 && std::abs( Dot( vecOther, vecArea ) ) >= dblMinimum && Cross( vecOther, Face.Plane->vecNormal ) == Vec3{} )
                {
                    Triangle[2] = vecPoint;
                    break;
                }
            }
        }

        const auto Plane = MapFacePlane( Triangle );
        auto Unit = Plane ? Plane->Unit() : std::nullopt;

        if ( !Unit )
            return MapFileError_t{ "Degenerate polygon on face " + std::to_string( Planes.size() + 1 ) };

        if ( Dot( Unit->vecNormal, vecCenter ) > Unit->dblDistance )
            Unit = Plane_t{ Unit->vecNormal * -1, -Unit->dblDistance };

        if ( !Face.Texture.ProjectionNormal() )
            return MapFileError_t{ "Invalid texture axes or zero scale on face " + std::to_string( Planes.size() + 1 ) };

        Anchors.push_back( Triangle );
        Planes.push_back( { *Unit, Face.Texture } );

        if ( Face.Plane )
        {
            auto Stored = Face.Plane->Unit();

            if ( Stored && Dot( Stored->vecNormal, Unit->vecNormal ) < 0 )
                Stored = Plane_t{ Stored->vecNormal * -1, -Stored->dblDistance };

            if ( Stored && Dot( Stored->vecNormal, Unit->vecNormal ) > 0.99999 &&
                 std::ranges::all_of( Face.Points, [&]( Vec3 vecPoint )
                                      {
                                          return std::abs( Dot( Stored->vecNormal, vecPoint ) - Stored->dblDistance ) <= 1.0 / 128;
                                      } ) )
            {
                bStored = true;
                Planes.back().Plane = *Stored;
            }
            else
                ++Warnings["Stale face planes rebuilt from vertices"];
        }
    }

    enum class PlaneSource
    {
        FloatVertices,
        NearIntegers,
        Stored,
        OriginalVertices
    };

    // Peter: Respect fractional coordinates. Retry near-integer anchors only when float roundoff
    // split a corner or the brush failed validation. Never accept a change to the outline.
    const auto StoredPlanes = Planes;
    const auto Original = Anchors;
    std::optional<MapSolid_t> Split;
    std::size_t nSplit = 0;
    std::optional<std::size_t> Mismatch;

    for ( auto Source : { PlaneSource::FloatVertices, PlaneSource::NearIntegers, PlaneSource::Stored, PlaneSource::OriginalVertices } )
    {
        if ( Source == PlaneSource::Stored )
        {
            if ( Split )
                return std::move( *Split );

            if ( !bStored )
                continue;

            Planes = StoredPlanes;
        }
        else
        {
            bool bValid = true;
            Anchors = Original;

            for ( std::size_t i = 0; i < nFaces; ++i )
            {
                auto &Triangle = Anchors[i];

                if ( Source != PlaneSource::OriginalVertices )
                {
                    for ( auto &Point : Triangle )
                    {
                        for ( auto pAxis : { &Point.dblX, &Point.dblY, &Point.dblZ } )
                        {
                            const double dblRounded = std::round( *pAxis );
                            const double dblError = std::min( 1.0 / 128, 8.0 * std::numeric_limits<float>::epsilon() * std::max( 1.0, std::abs( *pAxis ) ) );

                            if ( Source == PlaneSource::NearIntegers && std::abs( *pAxis - dblRounded ) <= dblError )
                                *pAxis = dblRounded;
                            else if ( std::abs( *pAxis ) <= std::numeric_limits<float>::max() )
                                *pAxis = float( *pAxis );
                        }
                    }
                }

                const auto Candidate = MapFacePlane( Triangle );

                if ( !Candidate )
                {
                    bValid = false;
                    break;
                }

                auto Plane = *Candidate;

                if ( Dot( Plane.vecNormal, vecCenter ) > Plane.dblDistance )
                    Plane = { Plane.vecNormal * -1, -Plane.dblDistance };

                Planes[i].Plane = Plane;
            }

            if ( !bValid )
                continue;
        }

        auto Brush = BuildBrush( Planes );

        if ( !Brush || Brush->Faces().size() != nFaces )
            continue;

        std::size_t nDifference = 0;

        std::size_t iMismatch = 0;

        for ( ; iMismatch < nFaces; ++iMismatch )
        {
            const auto &Points = Faces[iMismatch].Points;
            const auto &Face = Brush->Faces()[iMismatch];

            if ( !MatchesBoundary( Points, *Brush, Face ) )
                break;

            nDifference += std::max( Points.size(), Face.Winding.size() ) - std::min( Points.size(), Face.Winding.size() );
        }

        if ( iMismatch != nFaces )
        {
            Mismatch = iMismatch;

            continue;
        }

        MapSolid_t Solid{ std::move( *Brush ), Header, {} };

        if ( Source != PlaneSource::Stored )
            Solid.SourcePlanePoints = std::move( Anchors );

        if ( nDifference && Source == PlaneSource::FloatVertices )
        {
            nSplit = nDifference;
            Split = std::move( Solid );
            continue;
        }

        if ( Split && nDifference >= nSplit )
            return std::move( *Split );

        return Solid;
    }

    if ( !Mismatch )
        return MapFileError_t{ "Could not construct a closed convex solid from the face planes." };

    return MapFileError_t{ "Reconstructed boundary disagrees with the winding on face " + std::to_string( *Mismatch + 1 ) + "." };
}

MapFile_t MapImport_t::Finish( std::vector<std::string> *pWarnings )
{
    if ( !bWorld )
        throw MapFileError_t{ "Missing worldspawn." };

    if ( nProperties > MAX_MAP_PROPERTIES )
        throw MapFileError_t{ "Map contains " + std::to_string( nProperties ) + " properties. The document limit is " +
                              std::to_string( MAX_MAP_PROPERTIES ) + "." };

    if ( pWarnings )
        for ( const auto &[strFeature, nCount] : Warnings )
            pWarnings->push_back( strFeature + " (" + std::to_string( nCount ) + ")" );

    return std::move( Map );
}

}
