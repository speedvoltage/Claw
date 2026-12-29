#include "map_file.h"
#include "map_import.h"
#include "editor_metadata.h"
#include "terrain_groups.h"
#include "core/entity_editing.h"
#include "core/entity_links.h"
#include "core/entity_names.h"
#include "core/map_path_camera.h"
#include "core/number_token.h"
#include "source_plane.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace claw
{

using std::optional;
using std::string_view;
using std::vector;

namespace
{

enum class MapDialect
{
    Axial,
    Valve220
};

constexpr string_view WORLD_CLASS_NAME = "worldspawn";
constexpr string_view ENTITY_COMMENT = "// PBLE note ";
constexpr string_view PALETTE_COMMENT = "// Project-W color palette ";
constexpr string_view FACET_COMMENT = "// Project-W facet ";
constexpr string_view TERRAIN_COMMENT = "// Project-W terrain v1 ";
constexpr string_view SCULPTED_GRID_COMMENT = "// Project-W terrain v2 ";
constexpr string_view TERRAIN_SURFACE_COMMENT = "// Project-W terrain v3 ";

enum class BrushEncoding
{
    Corners,
    Wide,
    Loops,
    CenteredLoops
};

std::array<Vec3, 3> ExportPlanePoints( const MapSolid_t &Solid, const CBrush &Brush, std::size_t iIndex, BrushEncoding Encoding )
{
    const auto &Face = Brush.Faces()[iIndex];
    const bool bUseCorners = Encoding == BrushEncoding::Corners;

    if ( bUseCorners && Solid.SourcePlanePoints.size() == Brush.Faces().size() &&
         SourcePlaneMatches( Solid.SourcePlanePoints[iIndex], Face.Plane ) )
    {
        auto SourceValue = Solid.SourcePlanePoints[iIndex];

        if ( Dot( MapFacePlane( SourceValue )->vecNormal, Face.Plane.vecNormal ) < 0 )
            std::swap( SourceValue[1], SourceValue[2] );

        return SourceValue;
    }

    const auto &Vertices = Brush.Vertices();
    const auto &Winding = Face.Winding;
    const std::array<Vec3, 3> Points{ Vertices[Winding[0]], Vertices[Winding[2]], Vertices[Winding[1]] };
    const auto vecNormal = Face.Plane.vecNormal;
    const auto vecFirst = Points.front();
    const double dblScale = std::max( { 1.0, std::abs( vecFirst.dblX ), std::abs( vecFirst.dblY ), std::abs( vecFirst.dblZ ) } );
    const auto dblResidual = Face.Plane.dblDistance - Dot( vecNormal, vecFirst );

    const auto Plane = bUseCorners ? MapFacePlane( Points ) : std::nullopt;

    if ( Plane )
    {
        if ( const auto Unit = Plane->Unit() )
        {
            const auto vecDifference = Unit->vecNormal - vecNormal;

            if ( Dot( vecDifference, vecDifference ) <= 1e-24 &&
                 std::abs( dblResidual ) <= 32 * std::numeric_limits<double>::epsilon() * dblScale )
                return Points;
        }
    }

    auto vecOrigin = vecFirst + vecNormal * dblResidual;

    // Peter: A translated loop can sit at one end of the allowable plane
    // error. Center the anchors between its extremes if rounding the
    // original support fails the read-back check.
    if ( Encoding == BrushEncoding::CenteredLoops )
    {
        double dblMin = 0;
        double dblMax = 0;

        for ( auto iCorner : Winding )
        {
            const auto dblDistance = Dot( vecNormal, Vertices[iCorner] - vecFirst );
            dblMin = std::min( dblMin, dblDistance );
            dblMax = std::max( dblMax, dblDistance );
        }

        vecOrigin = vecFirst + vecNormal * ( 0.5 * ( dblMin + dblMax ) );
    }
    const auto vecAxis = std::abs( vecNormal.dblZ ) < 0.75 ? Vec3{ 0, 0, 1 } : Vec3{ 1, 0, 0 };
    const auto vecTangent = Cross( vecNormal, vecAxis );
    const auto dblSpan = std::max( 128.0, dblScale / 128 );

    return { vecOrigin, vecOrigin + Cross( vecNormal, vecTangent ) * dblSpan, vecOrigin + vecTangent * dblSpan };
}

class CMapTextError final : public std::runtime_error
{
public:
    using std::runtime_error::runtime_error;
};

bool Space( char iCh )
{
    return iCh == ' ' || iCh == '\t' || iCh == '\r' || iCh == '\n';
}

bool Control( unsigned char iCh )
{
    return ( iCh < 32 && iCh != '\t' ) || iCh == 127;
}

bool Punctuation( char iCh )
{
    return string_view{ "{}()[]\"" }.find( iCh ) != string_view::npos;
}

string_view Trim( string_view strValue )
{
    while ( !strValue.empty() && Space( strValue.front() ) )
        strValue.remove_prefix( 1 );

    while ( !strValue.empty() && Space( strValue.back() ) )
        strValue.remove_suffix( 1 );

    return strValue;
}

optional<MapDialect> MapVersion( string_view strValue )
{
    const auto Version = ParseFiniteNumber<int>( Trim( strValue ) );

    if ( Version == 100 )
        return MapDialect::Axial;

    if ( Version == 220 )
        return MapDialect::Valve220;

    return {};
}

const char *WorldVersionError( optional<MapDialect> Version, optional<MapDialect> Previous )
{
    if ( !Version )
        return "The world entity has an unsupported mapversion.";

    if ( Previous && Previous != Version )
        return "The world entity has conflicting mapversion properties.";

    return nullptr;
}

class CMapReader
{
public:
    explicit CMapReader( string_view strInput, MapRecovery_t *pRepairs = nullptr )
        : m_strInput( strInput ), m_nBytes( strInput.size() ), m_pRepairs( pRepairs )
    {
    }

    bool MatchesSolid( const CBrush &Original )
    {
        vector<MapRetainedBrush_t> Retained;
        const auto Parsed = Solid( Retained );

        if ( !Parsed )
            return false;

        const auto &Rebuilt = std::get<CBrush>( Parsed->Geometry );

        if ( Rebuilt.Faces().size() != Original.Faces().size() || Rebuilt.Vertices().size() != Original.Vertices().size() )
            return false;

        const auto &Bounds = Original.Bounds();
        const double dblScale = std::max( { 1.0, std::abs( Bounds.vecMins.dblX ), std::abs( Bounds.vecMins.dblY ), std::abs( Bounds.vecMins.dblZ ),
                                            std::abs( Bounds.vecMaxs.dblX ), std::abs( Bounds.vecMaxs.dblY ), std::abs( Bounds.vecMaxs.dblZ ) } );
        const double dblTolerance = 8192 * std::numeric_limits<double>::epsilon() * dblScale;
        vector<Vec3> Points;

        for ( std::size_t iFace = 0; iFace < Original.Faces().size(); ++iFace )
        {
            const auto &Face = Original.Faces()[iFace];
            const auto &Other = Rebuilt.Faces()[iFace];
            Points.clear();

            for ( auto iVertex : Face.Winding )
                Points.push_back( Original.Vertices()[iVertex] );

            if ( Face.Texture != Other.Texture || !MapWindingMatches( Points, Rebuilt.Vertices(), Other, dblTolerance ) )
                return false;
        }

        return true;
    }

    MapFile_t Read()
    {
        if ( m_strInput.size() > MAX_MAP_FILE_BYTES )
            Fail( "The file exceeds the MAP size limit." );

        if ( m_strInput.starts_with( "\xef\xbb\xbf" ) )
            m_strInput.remove_prefix( 3 );

        MapFile_t Map;
        const auto strFirstLine = Trim( m_strInput.substr( 0, m_strInput.find_first_of( "\r\n" ) ) );

        if ( strFirstLine.starts_with( PALETTE_COMMENT ) )
        {
            if ( auto PaletteValue = DecodePalette( strFirstLine.substr( PALETTE_COMMENT.size() ) ) )
                Map.RMF.emplace().ColorPalette = std::move( *PaletteValue );
        }

        SkipTrivia();
        bool bWorld = true;

        do
        {
            const auto strStart = m_strInput;
            const auto iLine = m_iLine;
            MapEntity_t Owner;
            bool bMore = true;

            try
            {
                Entity( bWorld, Owner );
            }
            catch ( const CMapTextError &Error )
            {
                if ( !m_pRepairs )
                    throw;

                m_pRepairs->Incomplete( Error.what(), m_nBytes - strStart.size() );
                bMore = Resume( strStart, iLine );
            }

            // Peter: Keep every completed child even when a later property
            // or the closing brace is damaged. Never infer a different owner.
            if ( bWorld && ( Owner.strClassName.empty() || Owner.strClassName == WORLD_CLASS_NAME ) )
            {
                Map.WorldProperties = std::move( Owner.Properties );
                Map.RetainedBrushes = std::move( Owner.RetainedBrushes );

                for ( auto &Brush : Owner.Solids )
                    Map.Objects.push_back( { std::move( Brush ) } );
            }
            else if ( !Owner.strClassName.empty() || !Owner.Properties.empty() || !Owner.Solids.empty() || !Owner.RetainedBrushes.empty() )
                Map.Objects.push_back( { std::move( Owner ) } );

            bWorld = false;

            if ( !bMore )
                break;

            SkipTrivia();
        } while ( !m_strInput.empty() );

        if ( m_pRepairs && m_pRepairs->nRetained && !m_TerrainRanges.empty() )
            m_pRepairs->Incomplete( "Terrain indexing suspended until source brushes are resolved.", 0 );
        else
            GroupTerrainMapSolids( Map, m_TerrainRanges );

        return Map;
    }

private:
    [[noreturn]] void Fail( string_view strReason ) const
    {
        throw CMapTextError( "MAP line " + std::to_string( m_iLine ) + ", column " + std::to_string( m_iColumn ) +
                             ". " + std::string( strReason ) );
    }

    void Advance()
    {
        m_strInput.remove_prefix( 1 );
        ++m_iColumn;
    }

    void SkipTrivia()
    {
        while ( !m_strInput.empty() )
        {
            if ( m_strInput.front() == '\r' || m_strInput.front() == '\n' )
            {
                m_strInput.remove_prefix( m_strInput.starts_with( "\r\n" ) ? 2 : 1 );
                ++m_iLine;
                m_iColumn = 1;
            }
            else if ( Space( m_strInput.front() ) )
            {
                Advance();
            }
            else if ( m_strInput.starts_with( "//" ) )
            {
                if ( !m_iObjects && !m_bInsideSolid && ( m_strInput.starts_with( TERRAIN_COMMENT ) || m_strInput.starts_with( SCULPTED_GRID_COMMENT ) || m_strInput.starts_with( TERRAIN_SURFACE_COMMENT ) ) )
                {
                    const auto strLine = m_strInput.substr( 0, m_strInput.find_first_of( "\r\n" ) );
                    const bool bShell = strLine.starts_with( TERRAIN_SURFACE_COMMENT );
                    const auto strPrefix = bShell ? TERRAIN_SURFACE_COMMENT : strLine.starts_with( TERRAIN_COMMENT ) ? TERRAIN_COMMENT
                                                                                                                     : SCULPTED_GRID_COMMENT;
                    ReadTerrainRange( m_TerrainRanges, Trim( strLine.substr( strPrefix.size() ) ), bShell );
                }

                if ( !m_bInsideSolid && m_strInput.starts_with( ENTITY_COMMENT ) )
                {
                    const auto strLine = m_strInput.substr( 0, m_strInput.find_first_of( "\r\n" ) );
                    m_strNotes.append( strLine.substr( ENTITY_COMMENT.size() ) );
                    m_strNotes += '\n';
                }

                if ( m_bInsideSolid && m_strInput.starts_with( FACET_COMMENT ) && m_FacetRecords.size() <= CBrush::MAX_FACES )
                {
                    const auto strLine = m_strInput.substr( 0, m_strInput.find_first_of( "\r\n" ) );
                    m_FacetRecords.push_back( strLine.substr( FACET_COMMENT.size() ) );
                }

                while ( !m_strInput.empty() && m_strInput.front() != '\r' && m_strInput.front() != '\n' )
                {
                    if ( Control( static_cast<unsigned char>( m_strInput.front() ) ) )
                        Fail( "A comment contains an invalid control character." );

                    Advance();
                }
            }
            else
            {
                return;
            }
        }
    }

    bool At( char iCh )
    {
        SkipTrivia();

        return m_strInput.starts_with( iCh );
    }

    bool Take( char iCh )
    {
        if ( !At( iCh ) )
            return false;

        Advance();

        return true;
    }

    void Expect( char iCh )
    {
        if ( !Take( iCh ) )
            Fail( std::string( "Expected '" ) + iCh + "'." );
    }

    string_view Quoted()
    {
        if ( !Take( '"' ) )
            Fail( "Expected a quoted entity property or material name." );

        const auto strStart = m_strInput;

        while ( !m_strInput.empty() && m_strInput.front() != '"' )
        {
            if ( Control( static_cast<unsigned char>( m_strInput.front() ) ) )
                Fail( "Unterminated quoted string or invalid control character." );

            Advance();
        }

        if ( m_strInput.empty() )
            Fail( "Unterminated quoted string." );

        const auto strValue = strStart.substr( 0, strStart.size() - m_strInput.size() );
        Advance();

        return strValue;
    }

    string_view Word()
    {
        const auto strStart = m_strInput;

        while ( !m_strInput.empty() && !Space( m_strInput.front() ) && !Punctuation( m_strInput.front() ) &&
                !m_strInput.starts_with( "//" ) )
        {
            if ( Control( static_cast<unsigned char>( m_strInput.front() ) ) )
                Fail( "Invalid control character in a token." );

            Advance();
        }

        return strStart.substr( 0, strStart.size() - m_strInput.size() );
    }

    std::string Material()
    {
        if ( At( '"' ) )
        {
            const auto strValue = Quoted();

            if ( strValue.empty() )
                Fail( "A brush face has no material name." );

            return std::string( strValue );
        }

        const bool bMasked = m_strInput.starts_with( '{' );

        if ( bMasked )
            Advance();

        const auto strName = Word();

        if ( strName.empty() )
            Fail( "Expected a brush face material name." );

        return bMasked ? '{' + std::string( strName ) : std::string( strName );
    }

    double Number()
    {
        SkipTrivia();
        const auto TypedValue = ParseFiniteNumber<double>( Word() );

        if ( !TypedValue )
            Fail( "Expected a finite decimal number in the brush face." );

        return *TypedValue;
    }

    Vec3 Vector()
    {
        return { Number(), Number(), Number() };
    }

    Vec3 Point()
    {
        Expect( '(' );
        const auto vecValue = Vector();
        Expect( ')' );

        return vecValue;
    }

    Vec3 TextureAxis( double &dblOffset )
    {
        Expect( '[' );
        const auto vecAxis = Vector();
        dblOffset = Number();
        Expect( ']' );

        return vecAxis;
    }

    void Repair( std::size_t iLine, string_view strReason )
    {
        if ( m_pRepairs->Details.size() < 64 )
            m_pRepairs->Details.push_back( "MAP line " + std::to_string( iLine ) + ". " + std::string( strReason ) );
    }

    void SelectDialect( MapDialect Dialect )
    {
        if ( m_Dialect && *m_Dialect != Dialect )
        {
            if ( !m_pRepairs )
                Fail( "The map contains conflicting axial and Valve 220 syntax." );

            Repair( m_iLine, "Mixed MAP dialects. Used the explicit syntax of each face." );
        }

        m_Dialect = Dialect;
    }

    double Scale( bool &bInvalid )
    {
        SkipTrivia();
        const auto strToken = Word();

        if ( const auto Value = ParseFiniteNumber<double>( strToken ) )
            return *Value;

        if ( !m_pRepairs || ( strToken != "1.#INF00" && strToken != "-1.#INF00" ) )
            Fail( "Expected a finite decimal number in the brush face." );

        bInvalid = true;

        return 0;
    }

    FacePlane_t Face( std::array<Vec3, 3> &Points )
    {
        Points = { Point(), Point(), Point() };
        const auto Plane = MapFacePlane( Points );

        if ( !Plane && !m_pRepairs )
            Fail( "Face points do not describe a finite, noncollinear plane." );

        TextureProjection_t Texture;
        const auto strName = Material();

        if ( At( '[' ) )
        {
            SelectDialect( MapDialect::Valve220 );
            Texture.vecUAxis = TextureAxis( Texture.vecOffset.dblX );
            Texture.vecVAxis = TextureAxis( Texture.vecOffset.dblY );
            Texture.dblRotation = Number();
        }
        else
        {
            SelectDialect( MapDialect::Axial );
            if ( Plane )
                Texture = TextureProjection_t::ForNormal( Plane->vecNormal );

            Texture.vecOffset = { Number(), Number() };
            Texture.dblRotation = Number();
            const auto Rotation = BrushTransform_t::Rotation( Cross( Texture.vecVAxis, Texture.vecUAxis ) * Texture.dblRotation );
            Texture.vecUAxis = Rotation.Apply( Texture.vecUAxis );
            Texture.vecVAxis = Rotation.Apply( Texture.vecVAxis );
        }

        Texture.strName = strName;
        bool bInvalidScale = false;
        Texture.vecScale = { Scale( bInvalidScale ), Scale( bInvalidScale ) };

        if ( Texture.vecScale.dblX == 0 || Texture.vecScale.dblY == 0 )
        {
            if ( !m_pRepairs )
                Fail( "A brush face uses a zero texture scale." );

            bInvalidScale = true;
        }

        if ( m_pRepairs && ( bInvalidScale || !Texture.ProjectionNormal() ) )
            m_bInvalidTexture = true;

        return { Plane.value_or( Plane_t{} ), std::move( Texture ) };
    }

    void CountObject()
    {
        CheckImportCancellation();

        if ( ++m_iObjects > MAX_MAP_OBJECTS )
            Fail( "The map exceeds the object limit." );
    }

    // Peter: Nearly parallel supports can lose a corner when intersected a
    // second time. A complete set of facet loops supplies the intersections,
    // but every plane and projection must still come from the actual MAP.
    optional<CBrush> ReadSupportLoops( const vector<FacePlane_t> &Planes, const vector<std::array<Vec3, 3>> &Anchors )
    {
        vector<Vec3> Vertices;
        vector<BrushFace_t> Faces;
        const auto nMaxVertices = 2 * Planes.size() - 4;
        auto nRemaining = 6 * Planes.size() - 12;

        for ( auto strText : m_FacetRecords )
        {
            CMapReader Record( strText );
            const auto Group = ParseFiniteNumber<std::size_t>( Record.Word() );
            Record.SkipTrivia();
            const auto Count = ParseFiniteNumber<std::size_t>( Record.Word() );

            if ( !Group || *Group != Faces.size() || !Count || *Count < 3 || *Count > nMaxVertices || *Count > nRemaining )
                return {};

            nRemaining -= *Count;
            const auto &Support = Planes[*Group];
            const auto Plane = Support.Plane.Unit();

            if ( !Plane )
                return {};

            auto &Face = Faces.emplace_back( BrushFace_t{ *Plane, Support.Texture, {} } );

            for ( std::size_t i = 0; i < *Count; ++i )
            {
                const auto vecPoint = Record.Point();
                const auto Found = std::ranges::find( Vertices, vecPoint );
                Face.Winding.push_back( std::size_t( Found - Vertices.begin() ) );

                if ( Found == Vertices.end() )
                {
                    if ( Vertices.size() == nMaxVertices )
                        return {};

                    Vertices.push_back( vecPoint );
                }
            }

            std::array<Vec3, 3> Points;
            const auto Description = Record.Face( Points );
            Record.SkipTrivia();

            if ( !Record.m_strInput.empty() || Points != Anchors[*Group] || Description.Texture != Support.Texture )
                return {};
        }

        auto Brush = CBrush::FromStoredHull( Vertices, Faces );

        if ( !Brush || Brush->HasSubdividedFaces() )
            return {};

        for ( std::size_t i = 0; i < Faces.size(); ++i )
        {
            vector<Vec3> Loop;

            for ( auto iVertex : Faces[i].Winding )
                Loop.push_back( Vertices[iVertex] );

            if ( !MapWindingMatches( Loop, Brush->Vertices(), Brush->Faces()[i], 0 ) )
                return {};
        }

        return Brush;
    }

    bool Resume( string_view strStart, std::size_t iLine )
    {
        if ( !strStart.starts_with( '{' ) )
            return false;

        const auto Size = BlockExtent( strStart.substr( 1 ), true );

        if ( !Size || *Size + 1 < strStart.size() - m_strInput.size() )
            return false;

        const auto strBlock = strStart.substr( 0, *Size + 1 );
        m_iLine = iLine + std::ranges::count( strBlock, '\n' );
        m_iColumn = strBlock.size() - strBlock.rfind( '\n' );
        m_strInput = strStart.substr( strBlock.size() );
        m_bInsideSolid = false;

        return true;
    }

    optional<MapSolid_t> Solid( vector<MapRetainedBrush_t> &Retained )
    {
        const auto iStart = m_iLine;
        const auto iOffset = m_nBytes - m_strInput.size();
        m_bInvalidTexture = false;
        Expect( '{' );
        m_FacetRecords.clear();
        m_bInsideSolid = true;
        CountObject();
        vector<FacePlane_t> Planes;
        vector<std::array<Vec3, 3>> Points;

        while ( !Take( '}' ) )
        {
            if ( !At( '(' ) )
                Fail( "Expected a brush plane or '}'. This brush record is unsupported or incomplete." );

            if ( Planes.size() == CBrush::MAX_HALF_SPACES )
                Fail( "The brush exceeds the face limit." );

            Planes.push_back( Face( Points.emplace_back() ) );
        }

        m_bInsideSolid = false;
        const auto iFaces = Planes.size();
        const auto iWork = iFaces * iFaces * iFaces;

        if ( iWork > MAX_MAP_PLANE_WORK - m_iPlaneWork )
            Fail( "The map exceeds the brush construction limit." );

        m_iPlaneWork += iWork;

        if ( iFaces >= 4 && iFaces <= CBrush::MAX_FACES && m_FacetRecords.size() == iFaces )
        {
            try
            {
                if ( auto Explicit = ReadSupportLoops( Planes, Points ) )
                {
                    MapSolid_t SolidValue{ std::move( *Explicit ), MapObjectHeader_t::ForNewBrush( m_iObjects ), {} };
                    SolidValue.SourcePlanePoints = std::move( Points );

                    return SolidValue;
                }
            }
            catch ( const CMapTextError & )
            {
                // Peter: A stale or damaged comment cannot replace the plane records.
            }
        }

        HalfSpaceIntersection_t Intersection;
        auto Brush = CBrush::FromHalfSpaces( Planes, Intersection );

        if ( !Brush || m_bInvalidTexture )
        {
            if ( !m_pRepairs && iFaces > CBrush::MAX_FACES )
                Fail( "The brush exceeds the face limit or its extra planes do not bound an editable solid." );

            if ( !m_pRepairs && !Intersection.bBoundedWithoutVolume )
                Fail( "The brush beginning on line " + std::to_string( iStart ) +
                      " has invalid convex geometry or unusable texture axes." );

            auto &Record = Retained.emplace_back( MapRetainedBrush_t{ iStart, {} } );

            if ( m_pRepairs )
            {
                const auto *pszReason = m_bInvalidTexture ? "Invalid texture projection." : Intersection.bBoundedWithoutVolume ? "Zero volume."
                                                                                                                               : "Planes do not bound a convex solid.";
                m_pRepairs->Retain( Record, "MAP line " + std::to_string( iStart ) + ". " + pszReason, iOffset, m_nBytes - m_strInput.size(), 0 );
            }

            for ( std::size_t iLoopIndex = 0; iLoopIndex < iFaces; ++iLoopIndex )
                Record.Faces.push_back( { Points[iLoopIndex], std::move( Planes[iLoopIndex].Texture ) } );

            return {};
        }

        MapSolid_t ResultValue{ std::move( *Brush ), MapObjectHeader_t::ForNewBrush( m_iObjects ), {} };

        for ( std::size_t iLoopIndex = 0; iLoopIndex < iFaces; ++iLoopIndex )
        {
            if ( std::ranges::binary_search( Intersection.Redundant, iLoopIndex ) )
                ResultValue.RedundantPlanes.push_back( { Points[iLoopIndex], std::move( Planes[iLoopIndex].Texture ) } );
            else
                ResultValue.SourcePlanePoints.push_back( Points[iLoopIndex] );
        }

        if ( m_FacetRecords.size() > ResultValue.SourcePlanePoints.size() && m_FacetRecords.size() <= CBrush::MAX_FACES )
        {
            try
            {
                RestoreFacets( ResultValue );
            }
            catch ( const CMapTextError & )
            {
            }
        }

        return ResultValue;
    }

    void RestoreFacets( MapSolid_t &Solid )
    {
        const auto &Hull = std::get<CBrush>( Solid.Geometry );
        vector<BrushFace_t> FacetsValue;
        vector<std::array<Vec3, 3>> Anchors;

        for ( const auto strText : m_FacetRecords )
        {
            CMapReader Record( strText );
            const auto Group = ParseFiniteNumber<std::size_t>( Record.Word() );
            Record.SkipTrivia();
            const auto Count = ParseFiniteNumber<std::size_t>( Record.Word() );

            if ( !Group || *Group >= Hull.Faces().size() || !Count || *Count < 3 || *Count > Hull.Vertices().size() )
                return;

            const auto &Support = Hull.Faces()[*Group];
            vector<std::size_t> Winding;

            for ( std::size_t iLoopIndex = 0; iLoopIndex < *Count; ++iLoopIndex )
            {
                const auto vecPoint = Record.Point();
                const auto fnDistance = [&]( std::size_t iIndex )
                {
                    const auto vecD = Hull.Vertices()[iIndex] - vecPoint;

                    return Dot( vecD, vecD );
                };

                const auto Closest = std::ranges::min_element( Support.Winding, {}, fnDistance );

                if ( fnDistance( *Closest ) > 1e-12 )
                    return;

                Winding.push_back( *Closest );
            }

            std::array<Vec3, 3> Points;
            auto Description = Record.Face( Points );
            Record.SkipTrivia();
            const auto fnLiesOnSupport = [&]( Vec3 vecP )
            {
                const auto vecN = Support.Plane.vecNormal;
                const double dblScale = std::abs( vecN.dblX * vecP.dblX ) + std::abs( vecN.dblY * vecP.dblY ) + std::abs( vecN.dblZ * vecP.dblZ ) + std::abs( Support.Plane.dblDistance );

                return std::abs( Dot( vecN, vecP ) - Support.Plane.dblDistance ) <= 64 * std::numeric_limits<double>::epsilon() * std::max( 1.0, dblScale );
            };

            if ( !Record.m_strInput.empty() || !std::ranges::all_of( Points, fnLiesOnSupport ) )
                return;

            FacetsValue.push_back( { Support.Plane, std::move( Description.Texture ), std::move( Winding ) } );
            Anchors.push_back( Solid.SourcePlanePoints[*Group] );
        }

        if ( auto Mesh = CBrush::FromStoredHull( Hull.Vertices(), FacetsValue ) )
        {
            Solid.Geometry = std::move( *Mesh );
            Solid.SourcePlanePoints = std::move( Anchors );
        }
    }

    void Entity( bool bWorld, MapEntity_t &ResultValue )
    {
        Expect( '{' );
        CountObject();
        m_strNotes.clear();
        const auto nStart = m_iProperties;
        optional<MapDialect> DeclaredVersion;

        while ( !Take( '}' ) )
        {
            if ( At( '{' ) )
            {
                const auto iLine = m_iLine;
                const auto strStart = m_strInput;
                auto &Records = ResultValue.RetainedBrushes;
                const auto iOrder = ResultValue.Solids.size() + Records.size();

                try
                {
                    if ( auto Brush = Solid( Records ) )
                        ResultValue.Solids.push_back( std::move( *Brush ) );
                    else if ( m_pRepairs )
                        Records.back().iOrder = iOrder;
                }
                catch ( const CMapTextError &Error )
                {
                    if ( !m_pRepairs || m_iObjects > MAX_MAP_OBJECTS )
                        throw;

                    const bool bComplete = Resume( strStart, iLine );
                    auto &Record = Records.emplace_back();
                    Record.iLine = iLine;
                    Record.bOpaque = true;
                    const auto iStart = m_nBytes - strStart.size();
                    m_pRepairs->Retain( Record, Error.what(), iStart, bComplete ? m_nBytes - m_strInput.size() : m_nBytes, iOrder );

                    if ( !bComplete )
                    {
                        m_pRepairs->Incomplete( Error.what(), iStart );
                        m_strInput = {};
                        break;
                    }
                }

                continue;
            }

            if ( !At( '"' ) )
                Fail( "Expected an entity property, a brush block or '}'." );

            if ( ++m_iProperties > MAX_MAP_PROPERTIES || m_iProperties - nStart > MAX_RECORD_PROPERTIES )
                Fail( "The map exceeds the entity property limit." );

            const auto strKey = Quoted();

            if ( m_pRepairs && bWorld && strKey == "wad" && At( '"' ) )
            {
                const auto iEnd = m_strInput.find( '"', 1 );
                const auto iBreak = m_strInput.find_first_of( "\r\n" );

                if ( iBreak < iEnd && iEnd != string_view::npos && m_strInput.substr( iBreak, iEnd - iBreak ).ends_with( ".wad;" ) )
                {
                    Repair( m_iLine, "Removed a broken line break in the WAD list." );
                    std::string strList;

                    for ( auto ch : m_strInput.substr( 1, iEnd - 1 ) )
                    {
                        if ( ch == '\n' )
                            ++m_iLine;

                        if ( !Control( ch ) )
                            strList += ch;
                    }

                    Advance();
                    m_strInput.remove_prefix( iEnd );
                    m_iColumn = iEnd - iBreak + 1;
                    ResultValue.Properties.emplace_back( strKey, std::move( strList ) );
                    continue;
                }
            }

            const auto strValue = Quoted();

            if ( strKey == "classname" )
            {
                if ( strValue.empty() )
                    Fail( "An entity has an empty classname property." );

                if ( ResultValue.strClassName.empty() )
                {
                    ResultValue.strClassName = strValue;
                }
                else if ( ResultValue.strClassName != strValue )
                {
                    Fail( "An entity has conflicting classname properties." );
                }
                else if ( !bWorld || strValue != WORLD_CLASS_NAME )
                {
                    Fail( "An entity has duplicate classname properties." );
                }
            }
            else
            {
                if ( bWorld && strKey == "mapversion" )
                {
                    const auto Version = MapVersion( strValue );

                    if ( const auto *pszError = WorldVersionError( Version, DeclaredVersion ) )
                        Fail( pszError );

                    if ( DeclaredVersion )
                        continue;

                    SelectDialect( *Version );
                    DeclaredVersion = Version;
                }

                ResultValue.Properties.emplace_back( strKey, strValue );
            }
        }

        if ( ResultValue.strClassName.empty() )
            Fail( "An entity is missing its classname property." );

        if ( bWorld && ResultValue.strClassName != WORLD_CLASS_NAME )
            Fail( "The first entity must be worldspawn." );

        if ( !bWorld && ResultValue.strClassName == WORLD_CLASS_NAME )
            Fail( "A MAP file must contain only one worldspawn entity." );

        if ( !bWorld && !m_strNotes.empty() )
        {
            m_strNotes.pop_back();
            ResultValue.strEditorComments = std::move( m_strNotes );
        }
    }

    string_view m_strInput;
    std::size_t m_nBytes;
    MapRecovery_t *m_pRepairs{};
    bool m_bInvalidTexture{};
    std::string m_strNotes;
    TerrainGroupRanges m_TerrainRanges;
    bool m_bInsideSolid{};
    vector<string_view> m_FacetRecords;
    optional<MapDialect> m_Dialect;
    std::size_t m_iLine = 1;
    std::size_t m_iColumn = 1;
    std::size_t m_iObjects{};
    std::size_t m_iProperties{};
    std::size_t m_iPlaneWork{};
};

optional<std::uint32_t> ParseFlags( string_view strValue )
{
    const auto Number = ParseFiniteNumber<std::int64_t>( Trim( strValue ) );

    if ( !Number || *Number < std::numeric_limits<std::int32_t>::min() ||
         *Number > std::numeric_limits<std::uint32_t>::max() )
        return {};

    return static_cast<std::uint32_t>( *Number );
}

bool CanUseBareMaterial( string_view strName )
{
    if ( strName.starts_with( '{' ) )
        strName.remove_prefix( 1 );

    return !strName.empty() && strName.find( "//" ) == string_view::npos &&
           std::none_of( strName.begin(), strName.end(), []( char iCh )
                         {
                             return Punctuation( iCh ) || Space( iCh );
                         } );
}

std::string Decimal( double dblValue )
{
    if ( !std::isfinite( dblValue ) )
        throw CMapTextError( "MAP export encountered a nonfinite number." );

    std::array<char, 64> Buffer;
    const auto ResultValue = std::to_chars( Buffer.data(), Buffer.data() + Buffer.size(), dblValue == 0 ? 0 : dblValue );

    if ( ResultValue.ec != std::errc{} )
        throw CMapTextError( "A number could not be represented in MAP text." );

    return { Buffer.data(), ResultValue.ptr };
}

std::string Coordinates( Vec3 vecValue )
{
    return Decimal( vecValue.dblX ) + ' ' + Decimal( vecValue.dblY ) + ' ' + Decimal( vecValue.dblZ );
}

class CMapWriter
{
public:
    std::string Write( const MapFile_t &Map, MapTextPurpose Purpose )
    {
        m_Purpose = Purpose;
        Collect( Map.Objects, 0 );

        if ( Purpose == MapTextPurpose::Editable && Map.RMF && !Map.RMF->ColorPalette.empty() )
        {
            Append( PALETTE_COMMENT );
            Append( EncodePalette( Map.RMF->ColorPalette ) );
            Append( "\n" );
        }

        if ( Purpose == MapTextPurpose::Editable )
        {
            for ( const auto &[iFirst, Range] : GetTerrainGroupRanges( Map ) )
            {
                Append( !Range.Surface.empty() ? TERRAIN_SURFACE_COMMENT : Range.Layout.empty() ? TERRAIN_COMMENT
                                                                                                : SCULPTED_GRID_COMMENT );
                Append( TerrainRangeText( iFirst, Range ) );
                Append( "\n" );
            }
        }

        vector<MapEntity_t> PathEntities;

        if ( Map.RMF && !Map.RMF->Paths.empty() )
        {
            auto Expansion = ExpandMapPaths( Map.RMF->Paths, m_Entities, Map.WorldProperties );

            if ( const auto *pError = std::get_if<MapPathExportError_t>( &Expansion ) )
                throw CMapTextError( pError->strMessage );

            PathEntities = std::get<vector<MapEntity_t>>( std::move( Expansion ) );
        }

        Append( "{\n" );
        const auto iWorldFlags = Map.RMF ? Map.RMF->iWorldSpawnFlags : 0;
        Properties( Map.WorldProperties, WORLD_CLASS_NAME, {}, iWorldFlags == 0 ? std::nullopt : optional{ iWorldFlags } );

        for ( const auto *pSolid : m_WorldSolids )
            Brush( *pSolid );

        Retained( Map.RetainedBrushes );
        Append( "}\n" );

        for ( const auto *pEntity : m_Entities )
            WriteEntity( *pEntity );

        for ( const auto &Entity : PathEntities )
        {
            CountObject();
            WriteEntity( Entity );
        }

        return std::move( m_strBytes );
    }

    optional<ObjectID_t> BrushSourceAt( const MapFile_t &Map, std::size_t nEntityNumber, std::size_t nBrushNumber )
    {
        Collect( Map.Objects, 0 );

        if ( nEntityNumber == 0 )
        {
            if ( nBrushNumber < m_WorldSolids.size() )
                return m_WorldSolids[nBrushNumber]->SourceBrushID;
        }
        else if ( nEntityNumber <= m_Entities.size() )
        {
            const auto &Solids = m_Entities[nEntityNumber - 1]->Solids;

            if ( nBrushNumber < Solids.size() )
                return Solids[nBrushNumber].SourceBrushID;
        }

        return {};
    }

private:
    void WriteEntity( const MapEntity_t &Entity )
    {
        if ( Entity.strClassName.empty() || Entity.strClassName == WORLD_CLASS_NAME )
            throw CMapTextError( "A MAP entity needs a nonempty classname distinct from worldspawn." );

        Append( "{\n" );
        auto Origin = Entity.RMFOrigin;

        if ( Entity.TransformKeys().strOrigin != "origin" && !EntityProperty( Entity, Entity.TransformKeys().strOrigin ).empty() )
            Origin.reset();

        if ( !Entity.IsPoint() && Origin == Vec3{} )
            Origin.reset();

        if ( m_Purpose == MapTextPurpose::Editable && !Entity.strEditorComments.empty() )
        {
            string_view strNotes = Entity.strEditorComments;

            for ( ;; )
            {
                const auto iEnd = strNotes.find( '\n' );
                const auto strLine = strNotes.substr( 0, iEnd );

                if ( std::any_of( strLine.begin(), strLine.end(), Control ) )
                    throw CMapTextError( "An entity comment contains an invalid control character." );

                Append( ENTITY_COMMENT );
                Append( strLine );
                Append( "\n" );

                if ( iEnd == string_view::npos )
                    break;

                strNotes.remove_prefix( iEnd + 1 );
            }
        }

        Properties( Entity.Properties, Entity.strClassName, Origin, Entity.RMFSpawnFlags );

        if ( m_Purpose == MapTextPurpose::Compiler || m_Purpose == MapTextPurpose::ValveCSG )
        {
            const auto strBrightness = MissingLightBrightness( Entity );

            if ( !strBrightness.empty() )
                Property( "_light", strBrightness );
        }

        for ( const auto &Solid : Entity.Solids )
        {
            CountObject();
            Brush( Solid );
        }

        Retained( Entity.RetainedBrushes );
        Append( "}\n" );
    }

    void Append( string_view strText )
    {
        if ( strText.size() > MAX_MAP_FILE_BYTES - m_strBytes.size() )
            throw CMapTextError( "The MAP export exceeds the file size limit." );

        m_strBytes.append( strText );
    }

    void CountObject()
    {
        if ( ++m_iObjects > MAX_MAP_OBJECTS )
            throw CMapTextError( "The MAP export exceeds the object limit." );
    }

    void Collect( const vector<MapObject_t> &Objects, std::size_t iDepth )
    {
        for ( const auto &Object : Objects )
        {
            CountObject();

            if ( const auto *pSolid = std::get_if<MapSolid_t>( &Object.Data ) )
            {
                m_WorldSolids.push_back( pSolid );
            }
            else if ( const auto *pEntity = std::get_if<MapEntity_t>( &Object.Data ) )
            {
                m_Entities.push_back( pEntity );
            }
            else
            {
                if ( iDepth == MAX_MAP_GROUP_DEPTH )
                    throw CMapTextError( "The map contains too many levels of editor groups." );

                Collect( std::get<MapGroup_t>( Object.Data ).Objects, iDepth + 1 );
            }
        }
    }

    void Quote( string_view strText )
    {
        if ( strText.find( '"' ) != string_view::npos || std::any_of( strText.begin(), strText.end(), Control ) )
            throw CMapTextError( "A string contains a quote or control character unsupported by MAP." );

        Append( "\"" );
        Append( strText );
        Append( "\"" );
    }

    void Property( string_view strKey, string_view strValue )
    {
        if ( ++m_iProperties > MAX_MAP_PROPERTIES || m_iProperties - m_iRecordStart > MAX_RECORD_PROPERTIES )
            throw CMapTextError( "The MAP export exceeds the entity property limit." );

        Quote( strKey );
        Append( " " );
        Quote( strValue );
        Append( "\n" );
    }

    void Properties( const MapProperties &Keys, string_view strClassName, optional<Vec3> Origin,
                     optional<std::int32_t> Flags )
    {
        m_iRecordStart = m_iProperties;
        Property( "classname", strClassName );
        const bool bWorld = strClassName == WORLD_CLASS_NAME;
        optional<MapDialect> DeclaredVersion;
        bool bHasOrigin = false;
        bool bHasFlags = false;

        if ( bWorld && std::none_of( Keys.begin(), Keys.end(), []( const auto &Key )
                                     {
                                         return Key.first == "mapversion";
                                     } ) )
            Property( "mapversion", "220" );

        for ( const auto &[strKey, strValue] : Keys )
        {
            if ( strKey == "classname" )
            {
                if ( strValue.empty() )
                    throw CMapTextError( "An entity has an empty classname property." );

                if ( strValue != strClassName )
                    throw CMapTextError( "An entity has conflicting classname properties." );

                if ( !bWorld )
                    throw CMapTextError( "An entity has duplicate classname properties." );

                continue;
            }

            if ( bWorld && strKey == "mapversion" )
            {
                const auto Version = MapVersion( strValue );

                if ( const auto *pszError = WorldVersionError( Version, DeclaredVersion ) )
                    throw CMapTextError( pszError );

                if ( !DeclaredVersion )
                    Property( strKey, "220" );

                DeclaredVersion = Version;

                continue;
            }

            if ( strKey == "origin" )
            {
                if ( Origin && !MatchesRMFOrigin( strValue, *Origin ) )
                    throw CMapTextError( "An entity origin property differs from its stored RMF position." );

                bHasOrigin = true;
            }
            else if ( strKey == "spawnflags" )
            {
                if ( Flags && ParseFlags( strValue ) != static_cast<std::uint32_t>( *Flags ) )
                    throw CMapTextError( "An entity spawnflags property differs from its stored RMF flags." );

                bHasFlags = true;
            }

            if ( EntityNameError( strKey ) || EntityNameError( strValue ) )
            {
                MapEntity_t Owner;
                Owner.strClassName = strClassName;
                const auto strError = EntityPropertyError( Owner, strKey, strValue );

                throw CMapTextError( Owner.strClassName + " - " + ( strError.empty() ? strKey + " contains a quote or control character unsupported by MAP." : strError ) );
            }

            Property( strKey, strValue );
        }

        if ( Origin && !bHasOrigin )
            Property( "origin", Coordinates( *Origin ) );

        if ( Flags && *Flags != 0 && !bHasFlags )
            Property( "spawnflags", std::to_string( *Flags ) );
    }

    void WriteFace( std::array<Vec3, 3> Points, const TextureProjection_t &Texture )
    {
        const auto Plane = MapFacePlane( Points );

        if ( !Plane || !Texture.ProjectionNormal() )
            throw CMapTextError( "A brush plane or its texture axes could not be represented as MAP coordinates." );

        if ( Texture.strName.empty() )
            throw CMapTextError( "Apply a material to each brush face before exporting a MAP." );

        for ( const auto vecPoint : Points )
        {
            Append( "( " );
            Append( Coordinates( vecPoint ) );
            Append( " ) " );
        }

        auto strMaterial = Texture.strName;

        if ( m_Purpose == MapTextPurpose::ValveCSG )
            for ( auto &iC : strMaterial )
                if ( iC >= 'a' && iC <= 'z' )
                    iC = char( iC - 'a' + 'A' );

        if ( CanUseBareMaterial( strMaterial ) )
            Append( strMaterial );
        else
            Quote( strMaterial );

        Append( " [ " );
        Append( Coordinates( Texture.vecUAxis ) );
        Append( " " );
        Append( Decimal( Texture.vecOffset.dblX ) );
        Append( " ] [ " );
        Append( Coordinates( Texture.vecVAxis ) );
        Append( " " );
        Append( Decimal( Texture.vecOffset.dblY ) );
        Append( " ] " );
        Append( Decimal( Texture.dblRotation ) );
        Append( " " );
        Append( Decimal( Texture.vecScale.dblX ) );
        Append( " " );
        Append( Decimal( Texture.vecScale.dblY ) );
        Append( "\n" );
    }

    void CountPlanes( std::size_t iFaces, std::size_t nLimit )
    {
        if ( iFaces < 4 || iFaces > nLimit )
            throw CMapTextError( "A brush has an invalid number of MAP plane records." );

        const auto iWork = iFaces * iFaces * iFaces;

        if ( iWork > MAX_MAP_PLANE_WORK - m_iPlaneWork )
            throw CMapTextError( "The MAP export exceeds the brush construction limit." );

        m_iPlaneWork += iWork;
    }

    void Retained( const vector<MapRetainedBrush_t> &Records )
    {
        for ( const auto &Record : Records )
        {
            CountObject();
            CountPlanes( Record.Faces.size(), CBrush::MAX_FACES );
            Append( "{\n" );

            for ( const auto &Face : Record.Faces )
                WriteFace( Face.Points, Face.Texture );

            Append( "}\n" );
        }
    }

    void Brush( const MapSolid_t &Solid )
    {
        const auto *pGeometry = std::get_if<CBrush>( &Solid.Geometry );

        if ( !pGeometry || pGeometry->Faces().size() < 4 || pGeometry->Faces().size() > CBrush::MAX_FACES )
            throw CMapTextError( "A brush has missing or invalid geometry for MAP export." );

        if ( !Solid.FaceFields.empty() && Solid.FaceFields.size() != pGeometry->Faces().size() )
            throw CMapTextError( "A brush has texture fields that no longer match its faces." );

        const auto iFaces = pGeometry->Faces().size();

        if ( Solid.RedundantPlanes.size() > CBrush::MAX_REDUNDANT_PLANES )
            throw CMapTextError( "Too many redundant MAP plane records." );

        CountPlanes( iFaces + Solid.RedundantPlanes.size(), CBrush::MAX_HALF_SPACES );

        const auto iStart = m_strBytes.size();
        WriteSolid( Solid, *pGeometry, BrushEncoding::Corners );

        if ( m_Purpose != MapTextPurpose::Editable )
            return;

        // Peter: A tiny cut face can lose a corner when its three points become a plane again.
        // Check the emitted text before replacing the file or marking the document saved.
        for ( auto Encoding : { BrushEncoding::Corners, BrushEncoding::Wide, BrushEncoding::Loops, BrushEncoding::CenteredLoops } )
        {
            if ( Encoding != BrushEncoding::Corners )
            {
                m_strBytes.resize( iStart );
                WriteSolid( Solid, *pGeometry, Encoding );
            }

            try
            {
                if ( CMapReader( string_view( m_strBytes ).substr( iStart ) ).MatchesSolid( *pGeometry ) )
                    return;
            }
            catch ( const CMapTextError & )
            {
                // Peter: Try wider anchors, then retain the exact loops with those anchors.
            }
        }

        throw CMapTextError( "Cannot safely reopen the MAP brush near " + Coordinates( pGeometry->Bounds().vecMins ) +
                             ". Its corners or texture mapping change when read back. The file was not replaced." );
    }

    void WriteSolid( const MapSolid_t &Solid, const CBrush &Geometry, BrushEncoding Encoding )
    {
        Append( "{\n" );
        const bool bKeepLoops = Encoding == BrushEncoding::Loops || Encoding == BrushEncoding::CenteredLoops;
        vector<Plane_t> Supports;

        for ( std::size_t iLoopIndex = 0; iLoopIndex < Geometry.Faces().size(); ++iLoopIndex )
        {
            const auto &Face = Geometry.Faces()[iLoopIndex];
            auto Points = ExportPlanePoints( Solid, Geometry, iLoopIndex, Encoding );

            if ( m_Purpose == MapTextPurpose::Compiler || m_Purpose == MapTextPurpose::ValveCSG )
            {
                // Peter: Short edges can round to the same point during compilation.
                // Use wider anchors on the existing plane for a sub-unit altitude.
                const auto vecA = Points[1] - Points[0];
                const auto vecB = Points[2] - Points[0];
                const auto vecC = Points[2] - Points[1];
                const auto vecNormal = Cross( vecA, vecB );

                if ( Dot( vecNormal, vecNormal ) < std::max( { Dot( vecA, vecA ), Dot( vecB, vecB ), Dot( vecC, vecC ) } ) )
                    Points = ExportPlanePoints( Solid, Geometry, iLoopIndex, BrushEncoding::Wide );
            }

            if ( bKeepLoops || Geometry.HasSubdividedFaces() )
            {
                const auto Found = std::ranges::find( Supports, Face.Plane );
                const auto iIndex = std::size_t( Found - Supports.begin() );

                if ( m_Purpose == MapTextPurpose::Editable )
                {
                    Append( FACET_COMMENT );
                    Append( std::to_string( iIndex ) + " " + std::to_string( Face.Winding.size() ) + " " );

                    for ( auto iCorner : Face.Winding )
                        Append( "( " + Coordinates( Geometry.Vertices()[iCorner] ) + " ) " );

                    WriteFace( Points, Face.Texture );
                }

                if ( Found != Supports.end() )
                    continue;

                Supports.push_back( Face.Plane );
            }

            WriteFace( Points, Face.Texture );
        }

        for ( const auto &Plane : Solid.RedundantPlanes )
            if ( ContainsBrush( Plane, Geometry ) )
                WriteFace( Plane.Points, Plane.Texture );

        Append( "}\n" );
    }

    MapTextPurpose m_Purpose = MapTextPurpose::GameExport;
    std::size_t m_iObjects = 1;
    std::size_t m_iRecordStart{};
    std::size_t m_iProperties{};
    std::size_t m_iPlaneWork{};
    vector<const MapSolid_t *> m_WorldSolids;
    vector<const MapEntity_t *> m_Entities;
    std::string m_strBytes;
};

}

MapReadResult ReadMap( string_view strBytes )
{
    try
    {
        return CMapReader( strBytes ).Read();
    }
    catch ( const CMapTextError &Error )
    {
        return MapFileError_t{ Error.what() };
    }
}

MapReadResult ReadDecompiledMap( string_view strBytes, MapRecovery_t &Recovery )
{
    try
    {
        return CMapReader( strBytes, &Recovery ).Read();
    }
    catch ( const CMapTextError &Error )
    {
        return MapFileError_t{ Error.what() };
    }
}

MapWriteResult WriteMap( const MapFile_t &Map, MapTextPurpose Purpose )
{
    if ( ( Map.pSource || Purpose == MapTextPurpose::Compiler || Purpose == MapTextPurpose::ValveCSG ) && NeedsRecoveryCopy( Map ) )
        return MapFileError_t{ "Unresolved source brushes or partial records require a Claw recovery copy. See Map > Check for Problems." };

    try
    {
        return CMapWriter().Write( Map, Purpose );
    }
    catch ( const CMapTextError &Error )
    {
        return MapFileError_t{ Error.what() };
    }
}

MapResult<optional<ObjectID_t>> MapBrushSourceAt( const MapFile_t &Map, std::size_t nEntityNumber,
                                                  std::size_t nBrushNumber )
{
    try
    {
        return CMapWriter().BrushSourceAt( Map, nEntityNumber, nBrushNumber );
    }
    catch ( const CMapTextError &Error )
    {
        return MapFileError_t{ Error.what() };
    }
}

}
