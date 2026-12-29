#include "map_file.h"
#include "map_import.h"
#include "source_plane.h"
#include "opening_check.h"
#include "core/entity_editing.h"
#include "core/entity_links.h"
#include "core/number_token.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <format>
#include <limits>
#include <set>
#include <sstream>

namespace claw
{

namespace
{

struct GroupRecord_t
{
    const MapGroup_t *pGroup;
    int iParent;
    int iRoot;
};

struct SolidRecord_t
{
    const MapSolid_t *pSolid;
    int iGroup;
};

struct EntityRecord_t
{
    const MapEntity_t *pEntity;
    int iGroup;
};

std::string_view Property( const MapProperties &Fields, std::string_view strKey )
{
    for ( const auto &[strName, strValue] : Fields )
        if ( strName == strKey )
            return strValue;

    return {};
}

Vec3 Angles( const MapProperties &Fields, std::string_view strKey = "angles" )
{
    std::istringstream Input{ std::string( Property( Fields, "angles" ) ) };
    Input.imbue( std::locale::classic() );
    Vec3 vecAngles{};

    if ( !( Input >> vecAngles.dblX >> vecAngles.dblY >> vecAngles.dblZ ) )
        vecAngles = { 0, ParseFiniteNumber<double>( Property( Fields, "angle" ) ).value_or( 0 ), 0 };

    if ( strKey != "angles" )
    {
        std::istringstream Override{ std::string( Property( Fields, strKey ) ) };
        Override.imbue( std::locale::classic() );

        for ( auto *pChannel : { &vecAngles.dblX, &vecAngles.dblY, &vecAngles.dblZ } )
        {
            double dblValue;

            if ( !( Override >> dblValue ) || !std::isfinite( dblValue ) )
                break;

            *pChannel = dblValue;
        }
    }

    return vecAngles;
}

// Peter: A readable JMF can still have a collapsed corner or a rotated
// bevel. Match corners by the planes that meet there, then check every loop
// and its projection against the encoded and decoded positions.
bool MatchesJMF( const CBrush &Brush, const CBrush &Copy, std::span<const Vec3> Points,
                 const binary::CornerFaces &Incident, std::size_t &iFace )
{
    if ( Brush.Faces().size() != Copy.Faces().size() )
        return false;

    const auto Corners = binary::MatchCorners( Incident, Copy );

    if ( Corners.empty() )
        return false;

    const double dblTolerance = std::min( binary::PositionTolerance( Brush ), binary::PositionTolerance( Copy ) );
    std::vector<Vec3> Loop;

    for ( iFace = 0; iFace < Brush.Faces().size(); ++iFace )
    {
        const auto &From = Brush.Faces()[iFace];
        const auto &To = Copy.Faces()[iFace];
        const auto &Texture = To.Texture;

        if ( !binary::ConvexWinding( From, Points ) || From.Texture.strName != Texture.strName ||
             std::abs( From.Texture.dblRotation - Texture.dblRotation ) > binary::MAX_ANGLE_DRIFT ||
             binary::Length( From.Plane.vecNormal - To.Plane.vecNormal ) > binary::MAX_NORMAL_DRIFT ||
             Dot( To.Plane.vecNormal, Cross( Texture.vecUAxis, Texture.vecVAxis ) ) == 0 )
            return false;

        Loop.clear();

        for ( auto iVertex : From.Winding )
        {
            const auto vecPoint = Brush.Vertices()[iVertex];
            Loop.push_back( vecPoint );
            const auto Before = From.Texture.Texels( vecPoint );

            for ( auto vecRounded : { Points[iVertex], Copy.Vertices()[Corners[iVertex]] } )
            {
                const auto After = Texture.Texels( vecRounded );

                if ( !( binary::MaxComponent( vecRounded - vecPoint ) <= dblTolerance &&
                        std::abs( After.dblX - Before.dblX ) <= binary::MAX_TEXEL_DRIFT &&
                        std::abs( After.dblY - Before.dblY ) <= binary::MAX_TEXEL_DRIFT ) )
                    return false;
            }
        }

        if ( !MapWindingMatches( Loop, Copy.Vertices(), To, dblTolerance ) )
            return false;
    }

    return true;
}

// Peter: Nearest rounding can turn a convex corner inward. Try only
// the other bounding float on one component, keeping the closest fit.
bool RestoreTurn( const CBrush &Brush, const BrushFace_t &Face, std::vector<Vec3> &Points )
{
    double dblBest = std::numeric_limits<double>::max();
    std::size_t iBest = 0;
    Vec3 vecBest;

    for ( auto i : Face.Winding )
    {
        const auto vecExact = Brush.Vertices()[i];
        const auto vecRounded = Points[i];

        for ( auto C : { &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ } )
        {
            if ( vecRounded.*C == vecExact.*C )
                continue;

            Points[i].*C = binary::OtherFloat( vecRounded.*C, vecExact.*C );
            const double dblError = std::abs( Points[i].*C - vecExact.*C );

            if ( dblError < dblBest && binary::ConvexWinding( Face, Points ) )
            {
                dblBest = dblError;
                iBest = i;
                vecBest = Points[i];
            }

            Points[i] = vecRounded;
        }
    }

    if ( dblBest == std::numeric_limits<double>::max() )
        return false;

    Points[iBest] = vecBest;

    return true;
}

// Peter: Rounding a quad can leave a shared tip off the triangle used
// to read its plane. Try starting there without changing any samples.
std::vector<MapJMFSamples_t::Support_t> AnchorSharedTips( const CBrush &Brush, const binary::CornerFaces &Incident,
                                                          std::span<const Vec3> Points, std::optional<std::size_t> iAnchor = {} )
{
    std::vector<MapJMFSamples_t::Support_t> Supports;
    std::vector<Vec3> Loop;
    bool bChanged = false;

    for ( const auto &Face : Brush.Faces() )
    {
        Supports.push_back( { Face.Plane, 0 } );

        if ( Face.Winding.size() <= 3 )
            continue;

        Loop.clear();

        for ( auto iVertex : Face.Winding )
            Loop.push_back( Points[iVertex] );

        const auto Triangle = FaceTriangle( Loop );

        for ( std::size_t i = 1; i < Loop.size(); ++i )
        {
            const auto iVertex = Face.Winding[i];
            const bool bAnchor = iAnchor ? iVertex == *iAnchor : Incident[iVertex].size() > 3 && std::ranges::find( Triangle, Loop[i] ) == Triangle.end();

            if ( bAnchor )
            {
                Supports.back().iStart = i;
                bChanged = true;
                break;
            }
        }
    }

    if ( !bChanged )
        Supports.clear();

    return Supports;
}

// Peter: Only replace an accepted result if every corresponding corner
// agrees at double precision, including the tips of very thin brushes.
bool SameDecodedCorners( const CBrush &First, const CBrush &Second )
{
    const auto Corners = binary::MatchCorners( binary::IncidentFaces( First ), Second );

    if ( Corners.empty() )
        return false;

    for ( std::size_t i = 0; i < Corners.size(); ++i )
    {
        const auto vecPoint = First.Vertices()[i];
        const double dblScale = std::max( 1.0, binary::MaxComponent( vecPoint ) );

        if ( binary::MaxComponent( vecPoint - Second.Vertices()[Corners[i]] ) > 64 * std::numeric_limits<double>::epsilon() * dblScale )
            return false;
    }

    return true;
}

// Peter: JMF lists groups before the world, then stores world brushes and each brush entity separately.
// https://github.com/pwitvoet/mess/blob/master/MESS/Formats/JMF/JmfFormat.cs
class CJMFWriter
{
public:
    explicit CJMFWriter( const JMFClassKeys &fnKeys )
        : m_fnKeys( fnKeys )
    {
    }

    MapWriteResult Write( const MapFile_t &Map, std::vector<std::string> &Warnings )
    {
        if ( !Map.RetainedBrushes.empty() )
            return MapFileError_t{ "JMF cannot represent retained plane-only brushes." };

        Gather( Map.Objects, 0, 0 );
        const MapRMFData_t Empty;
        const auto &Data = Map.RMF ? *Map.RMF : Empty;

        Bytes( "JHMF" );
        Int( 122 );
        Int( 0 );

        for ( int i : { 2, 1, 0 } )
        {
            const auto &Image = Data.Backgrounds[i];
            String( Image.strPath );
            const auto iBits = std::bit_cast<std::uint64_t>( Image.dblScale );
            Int( std::uint32_t( iBits ) );
            Int( std::uint32_t( iBits >> 32 ) );
            Int( Image.iBrightness );
            Int( Image.iFilter );
            Int( Image.iInvert );
            Int( Image.iX );
            Int( Image.iY );
            Int( 0 );
        }

        Count( m_Groups.size() );
        int iID = 0;

        for ( const auto &Record : m_Groups )
        {
            Int( ++iID );
            Int( Record.iParent );
            Int( 0 );
            Count( Record.pGroup->Objects.size() );
            Color( Record.pGroup->Header.Color );
        }

        Count( Data.VISGroupsValue.size() );

        for ( const auto &Group : Data.VISGroupsValue )
        {
            String( Group.strName );
            Int( Group.iID );

            for ( auto iChannel : Group.Color )
                Byte( iChannel );

            Byte( Group.bVisible );
        }

        const auto Cordon = Data.Cordon.value_or( Bounds_t{} );
        Point( Cordon.vecMins );
        Point( Cordon.vecMaxs );

        Count( Data.Cameras ? Data.Cameras->Cameras.size() : 0 );

        if ( Data.Cameras )
        {
            int i = 0;

            for ( const auto &Camera : Data.Cameras->Cameras )
            {
                Point( Camera.vecEye );
                Point( Camera.vecTarget );
                Int( i++ == Data.Cameras->iActive ? 2 : 0 );
                Color( { 96, 192, 255 } );
            }
        }

        if ( !Data.ColorPalette.empty() )
            m_Warnings.insert( "The editor colour palette is not stored." );

        Count( Data.Paths.size() );

        for ( const auto &Path : Data.Paths )
        {
            String( Path.strClassName );
            String( Path.strName );
            Int( Path.iType );
            Int( 0 );
            Color( { 255, 192, 0 } );
            Count( Path.Nodes.size() );
            int iNode = 0;

            for ( const auto &Node : Path.Nodes )
            {
                if ( Node.iIndex != ++iNode )
                    m_Warnings.insert( "Path node indices will follow the stored path order." );

                String( Node.strNameOverride );
                String( Property( Node.Properties, "message" ) );
                Point( Node.vecPosition );
                Point( Angles( Node.Properties ) );
                Int( 0 );
                Color( { 255, 192, 0 } );
                Properties( Node.Properties );
            }
        }

        MapEntity_t World;
        World.strClassName = "worldspawn";
        World.Header = Map.WorldHeader;
        World.Properties = Map.WorldProperties;

        if ( Data.iWorldSpawnFlags )
            World.RMFSpawnFlags = Data.iWorldSpawnFlags;

        Entity( World, 0, true );

        for ( const auto &Record : m_Entities )
            Entity( *Record.pEntity, Record.iGroup, false );

        // Peter: Check the float32 boundary before publishing the file. A rejected solid aborts the export.
        std::string strOpening;

        if ( auto strIssue = m_Openings.Check( strOpening ); !strIssue.empty() )
            return MapFileError_t{ "JMF export verification failed. " + strIssue };

        if ( !strOpening.empty() )
            m_Warnings.insert( strOpening );

        std::vector<std::string> Notices;
        const auto Copy = ReadJMF( m_strData, &Notices );

        if ( const auto pError = std::get_if<MapFileError_t>( &Copy ) )
            return MapFileError_t{ "JMF export verification failed. " + pError->strMessage };

        for ( const auto &strNotice : Notices )
            if ( !strNotice.starts_with( "Reference images need" ) && !strNotice.starts_with( "JMF byte " ) )
                m_Warnings.insert( strNotice );

        Warnings.insert( Warnings.end(), m_Warnings.begin(), m_Warnings.end() );

        return std::move( m_strData );
    }

private:
    void Gather( const std::vector<MapObject_t> &Objects, int iParent, std::size_t nDepth )
    {
        if ( nDepth > MAX_MAP_GROUP_DEPTH )
            throw MapFileError_t{ "JMF group nesting limit exceeded." };

        for ( const auto &Object : Objects )
        {
            if ( const auto pSolid = std::get_if<MapSolid_t>( &Object.Data ) )
                m_World.push_back( { pSolid, iParent } );
            else if ( const auto pEntity = std::get_if<MapEntity_t>( &Object.Data ) )
                m_Entities.push_back( { pEntity, iParent } );
            else
            {
                const auto &Group = std::get<MapGroup_t>( Object.Data );
                const int iGroup = int( m_Groups.size() ) + 1;
                m_Groups.push_back( { &Group, iParent, iParent ? m_Groups[iParent - 1].iRoot : iGroup } );

                if ( Group.Header.iVISGroupID || !Group.Header.AdditionalVISGroups.empty() )
                    m_Warnings.insert( "Group VisGroups will be applied to their members." );

                if ( Group.iTerrainCells )
                    m_Warnings.insert( "Terrain remains editable as brushes. Terrain handles are not stored." );

                Gather( Group.Objects, iGroup, nDepth + 1 );
            }
        }
    }

    void Bytes( std::string_view strValue )
    {
        if ( strValue.size() > MAX_MAP_FILE_BYTES - m_strData.size() )
            throw MapFileError_t{ "JMF exceeds the map file size limit." };

        m_strData.append( strValue );
    }

    void Byte( std::uint8_t i )
    {
        const char ch = char( i );
        Bytes( { &ch, 1 } );
    }

    void Int( std::uint32_t i )
    {
        for ( int j = 0; j < 4; ++j )
            Byte( std::uint8_t( i >> ( j * 8 ) ) );
    }

    void Count( std::size_t n )
    {
        if ( n > MAX_MAP_FILE_BYTES )
            throw MapFileError_t{ "JMF record is too large." };

        Int( std::uint32_t( n ) );
    }

    void Number( double dblValue )
    {
        if ( !std::isfinite( float( dblValue ) ) )
            throw MapFileError_t{ "Value outside the JMF float range." };

        Int( std::bit_cast<std::uint32_t>( float( dblValue ) ) );
    }

    void Point( Vec3 vecPoint )
    {
        Number( vecPoint.dblX );
        Number( vecPoint.dblY );
        Number( vecPoint.dblZ );
    }

    void Color( MapColor RGB, std::uint8_t iAlpha = 255 )
    {
        for ( auto i : RGB )
            Byte( i );

        Byte( iAlpha );
    }

    void String( std::string_view strValue )
    {
        Count( strValue.size() );
        Bytes( strValue );
    }

    void Properties( const MapProperties &Fields )
    {
        Count( Fields.size() );

        for ( const auto &[strKey, strValue] : Fields )
        {
            String( strKey );
            String( strValue );
        }
    }

    void Header( const MapObjectHeader_t &Value, int iGroup, int iFlags )
    {
        Int( iFlags );
        Int( iGroup );
        Int( iGroup ? m_Groups[iGroup - 1].iRoot : 0 );
        Color( Value.Color );
    }

    void Membership( const MapObjectHeader_t &Header, int iGroup )
    {
        std::vector<int> IDs;
        std::set<int> Seen;
        const auto fnAppend = [&]( const MapObjectHeader_t &Value )
        {
            if ( Value.iVISGroupID && Seen.insert( Value.iVISGroupID ).second )
                IDs.push_back( Value.iVISGroupID );

            for ( int i : Value.AdditionalVISGroups )
                if ( Seen.insert( i ).second )
                    IDs.push_back( i );
        };

        fnAppend( Header );

        while ( iGroup )
        {
            const auto &Group = m_Groups[iGroup - 1];
            fnAppend( Group.pGroup->Header );
            iGroup = Group.iParent;
        }

        Count( IDs.size() );

        for ( auto i : IDs )
            Int( i );
    }

    void Entity( const MapEntity_t &Value, int iGroup, bool bWorld )
    {
        if ( !Value.RetainedBrushes.empty() )
            throw MapFileError_t{ "JMF cannot represent retained plane-only brushes in " + Value.strClassName };

        const auto Origin = EntityOrigin( Value );
        const auto Flags = EntitySpawnFlags( Value );

        if ( !Origin || !Flags )
            throw MapFileError_t{ "Invalid origin or flags in " + Value.strClassName };

        if ( !Value.strEditorComments.empty() )
            m_Warnings.insert( "Claw entity comments are not stored." );

        String( Value.strClassName );
        Point( *Origin );
        Header( Value.Header, iGroup, bWorld ? 32 : Value.IsPoint() ? 1
                                                                    : 0 );

        const auto Keys = m_fnKeys ? m_fnKeys( Value.strClassName ) : JMFEntityKeys_t{};

        for ( const auto strKey : Keys.Names )
            String( strKey );

        const auto iMode = ParseFiniteNumber<int>( EntityProperty( Value, "rendermode" ) ).value_or( 0 );
        const auto dblAmount = ParseFiniteNumber<double>( EntityProperty( Value, "renderamt" ) ).value_or( 255 );
        const auto iAmount = std::uint8_t( std::clamp( dblAmount, 0.0, 255.0 ) );
        const auto iPreviewMode = Keys.bAlpha && !iMode && iAmount > 0 && iAmount < 255 ? 5 : iMode;
        MapColor RGB{ 255, 255, 255 };
        const auto strColor = EntityProperty( Value, "rendercolor" );

        if ( !strColor.empty() )
        {
            std::istringstream Input{ std::string( strColor ) };
            Input.imbue( std::locale::classic() );

            for ( auto &Channel : RGB )
            {
                double dblValue;

                if ( !( Input >> dblValue ) || !std::isfinite( dblValue ) )
                    break;

                Channel = std::uint8_t( std::clamp( dblValue, 0.0, 255.0 ) );
            }
        }

        Int( *Flags );
        Point( Angles( Value.Properties, Keys.Names[2] ) );
        // Peter: These are the six appearance words from controlled GoldSrc
        // exports in J.A.C.K. I keep them separate from the authored keys.
        constexpr int APPEARANCE[]{ 0x100, 0x40065, 0x40065, 0x25, 0x40165, 0x25 };
        Int( iPreviewMode >= 0 && std::size_t( iPreviewMode ) < std::size( APPEARANCE ) ? APPEARANCE[iPreviewMode] : APPEARANCE[0] );
        Color( RGB, iPreviewMode == 4 && iAmount ? 255 : iAmount );
        Int( iPreviewMode );
        Int( ParseFiniteNumber<int>( EntityProperty( Value, "renderfx" ) ).value_or( 0 ) );
        const auto iBody = ParseFiniteNumber<int>( EntityProperty( Value, "body" ) ).value_or( 0 );
        const auto iSkin = ParseFiniteNumber<int>( EntityProperty( Value, "skin" ) ).value_or( 0 );
        Int( std::uint16_t( iBody ) | ( std::uint32_t( iSkin ) << 16 ) );
        Int( ParseFiniteNumber<int>( EntityProperty( Value, "sequence" ) ).value_or( 0 ) );
        Number( ParseFiniteNumber<double>( EntityProperty( Value, "framerate" ) ).value_or( 10 ) );
        const auto Scale = ParseFiniteNumber<double>( EntityProperty( Value, Keys.Names[3] ) );
        Number( Scale.value_or( ParseFiniteNumber<double>( EntityProperty( Value, "scale" ) ).value_or( 1 ) ) );
        Number( ParseFiniteNumber<double>( EntityProperty( Value, "radius" ) ).value_or( 0 ) );
        Bytes( std::string( 28, 0 ) );

        // Peter: Preserve a numeric RMF pivot across JMF conversion when
        // there is no authored key or ORIGIN brush to carry it.
        const bool bStoredPivot = !Value.IsPoint() && Value.RMFOrigin && *Origin != Vec3{} &&
                                  std::ranges::none_of( Value.Properties, []( const auto &Field )
                                                        {
                                                            return Field.first == "origin";
                                                        } );
        const auto Frame = bStoredPivot ? BrushEntityFrame( Value ) : std::nullopt;

        if ( Frame && Frame->OriginSource == BrushOriginSource::Property )
        {
            auto Fields = Value.Properties;
            Fields.emplace_back( "origin", std::format( "{} {} {}", Origin->dblX, Origin->dblY, Origin->dblZ ) );
            Properties( Fields );
        }
        else
            Properties( Value.Properties );

        Membership( Value.Header, iGroup );
        Count( bWorld ? m_World.size() : Value.Solids.size() );

        if ( bWorld )
        {
            for ( const auto &Record : m_World )
                Solid( *Record.pSolid, Record.iGroup );
        }
        else
        {
            for ( const auto &Brush : Value.Solids )
                Solid( Brush, iGroup );
        }
    }

    std::optional<CBrush> TryWinding( const CBrush &Brush, const binary::CornerFaces &Incident, std::size_t iStart,
                                      std::span<const Vec3> Points, std::span<const MapJMFSamples_t::Support_t> Supports )
    {
        m_strData.resize( iStart );
        Faces( Brush, Points, Supports );
        bool bAdjusted = false;
        auto Copy = ReopenJMFFaces( std::string_view( m_strData ).substr( iStart ), Brush.Faces().size(), bAdjusted );
        std::size_t iFace = 0;

        if ( !Copy || bAdjusted || !MatchesJMF( Brush, *Copy, Points, Incident, iFace ) )
            return {};

        return Copy;
    }

    std::optional<CBrush> FitThickness( const CBrush &Brush, const binary::CornerFaces &Incident, std::size_t iStart )
    {
        const auto vecExtent = Brush.Bounds().vecMaxs - Brush.Bounds().vecMins;
        auto pAxis = &Vec3::dblZ;

        for ( auto pOther : { &Vec3::dblX, &Vec3::dblY } )
            if ( vecExtent.*pOther < vecExtent.*pAxis )
                pAxis = pOther;

        // Peter: Rounding a shallow tip to the nearer float can erase
        // most of its height. Keep the existing record unless one
        // bounding sample also restores the volume on a fresh decode.
        const auto strOriginal = m_strData.substr( iStart );
        auto Points = binary::RoundedCorners( Brush, 0 );

        for ( std::size_t i = 0; i < Points.size(); ++i )
        {
            const double dblExact = Brush.Vertices()[i].*pAxis;
            const double dblRounded = Points[i].*pAxis;

            if ( dblExact == dblRounded )
                continue;

            Points[i].*pAxis = binary::OtherFloat( dblRounded, dblExact );
            auto Trial = TryWinding( Brush, Incident, iStart, Points, {} );

            if ( Trial && std::abs( Trial->Volume() - Brush.Volume() ) <= binary::VOLUME_NOTICE * Brush.Volume() )
                return Trial;

            Points[i].*pAxis = dblRounded;
        }

        m_strData.resize( iStart );
        m_strData += strOriginal;

        return {};
    }

    std::optional<CBrush> RetryCorners( const CBrush &Brush, const binary::CornerFaces &Incident, std::size_t iStart,
                                        const CBrush &First )
    {
        const auto Corners = binary::MatchCorners( Incident, First );

        if ( Corners.empty() )
            return {};

        auto Points = binary::RoundedCorners( Brush, 0 );

        for ( const auto &Face : Brush.Faces() )
        {
            if ( !binary::ConvexWinding( Face, Points ) )
            {
                if ( !RestoreTurn( Brush, Face, Points ) )
                    return {};

                return TryWinding( Brush, Incident, iStart, Points, {} );
            }
        }

        const auto Supports = AnchorSharedTips( Brush, Incident, Points );

        if ( !Supports.empty() )
        {
            if ( auto Copy = TryWinding( Brush, Incident, iStart, Points, Supports ) )
                return Copy;
        }

        // Peter: Almost parallel faces can amplify the rounding on a
        // different corner. Anchor the most displaced point itself.
        std::size_t iWorst = 0;
        double dblWorst = 0;

        for ( std::size_t i = 0; i < Corners.size(); ++i )
        {
            const double dblGap = binary::MaxComponent( Brush.Vertices()[i] - First.Vertices()[Corners[i]] );

            if ( dblGap > dblWorst )
            {
                dblWorst = dblGap;
                iWorst = i;
            }
        }

        if ( dblWorst <= binary::PositionTolerance( Brush ) )
            return {};

        const auto Starts = AnchorSharedTips( Brush, Incident, Points, iWorst );

        if ( !Starts.empty() && Starts != Supports )
        {
            if ( auto Copy = TryWinding( Brush, Incident, iStart, Points, Starts ) )
                return Copy;
        }

        const auto vecRounded = Points[iWorst];
        const auto vecExact = Brush.Vertices()[iWorst];

        for ( auto C : { &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ } )
        {
            if ( vecRounded.*C == vecExact.*C )
                continue;

            Points[iWorst] = vecRounded;
            Points[iWorst].*C = binary::OtherFloat( vecRounded.*C, vecExact.*C );

            if ( auto Copy = TryWinding( Brush, Incident, iStart, Points, {} ) )
                return Copy;
        }

        return {};
    }

    void Solid( const MapSolid_t &Value, int iGroup )
    {
        const auto pBrush = std::get_if<CBrush>( &Value.Geometry );

        if ( !pBrush )
            throw MapFileError_t{ "JMF requires a detached brush snapshot." };

        if ( !Value.RedundantPlanes.empty() )
            m_Warnings.insert( "Redundant planes without faces cannot be represented in JMF." );

        if ( Value.pEntityTerrain )
            m_Warnings.insert( "Terrain remains editable as brushes. Terrain handles are not stored." );

        if ( std::ranges::any_of( Value.FaceFields, []( const auto &Face )
                                  {
                                      return Face != MapFaceFields_t{};
                                  } ) )
            m_Warnings.insert( "RMF-specific face fields are not stored." );

        Int( 0 );
        Header( Value.Header, iGroup, 0 );
        Membership( Value.Header, iGroup );
        Count( pBrush->Faces().size() );

        const auto iStart = m_strData.size();
        const auto Incident = binary::IncidentFaces( *pBrush );
        const double dblTolerance = binary::PositionTolerance( *pBrush );
        std::vector<Vec3> Previous;
        std::size_t iFace = pBrush->Faces().size();
        bool bAdjusted = false;

        // Peter: Reuse the old samples only if decoding reproduces the
        // live brush exactly. Moving or editing a face invalidates this
        // shortcut, even when the change is below one float step.
        if ( const auto &pSource = Value.pJMFSamples;
             pSource && pSource->Vertices.size() == pBrush->Vertices().size() && pSource->Supports.size() == pBrush->Faces().size() )
        {
            Faces( *pBrush, pSource->Vertices, pSource->Supports );
            const auto Rebuilt = ReopenJMFFaces( std::string_view( m_strData ).substr( iStart ), pBrush->Faces().size(), bAdjusted );

            if ( Rebuilt && *Rebuilt == *pBrush && MatchesJMF( *pBrush, *Rebuilt, pSource->Vertices, Incident, iFace ) )
            {
                m_Openings.Record( *pBrush, *Rebuilt );

                return;
            }

            m_strData.resize( iStart );
        }

        std::optional<CBrush> First;

        for ( double dblFraction : { 0.0, 1.0 / 32, 1.0 / 16, 1.0 / 8, 1.0 / 4, 1.0 / 2, 1.0 / 64, 3.0 / 32, 3.0 / 16, 3.0 / 8, 5.0 / 8, 3.0 / 4, 7.0 / 8 } )
        {
            auto Points = binary::RoundedCorners( *pBrush, dblFraction * dblTolerance );

            if ( Previous == Points )
                continue;

            m_strData.resize( iStart );
            Faces( *pBrush, Points );
            auto Rebuilt = ReopenJMFFaces( std::string_view( m_strData ).substr( iStart ), pBrush->Faces().size(), bAdjusted );

            if ( Rebuilt && MatchesJMF( *pBrush, *Rebuilt, Points, Incident, iFace ) )
            {
                if ( bAdjusted && pBrush->Faces().size() <= 32 )
                {
                    const auto Supports = AnchorSharedTips( *pBrush, Incident, Points );

                    if ( !Supports.empty() )
                    {
                        auto Retry = TryWinding( *pBrush, Incident, iStart, Points, Supports );

                        if ( Retry && SameDecodedCorners( *Rebuilt, *Retry ) )
                            Rebuilt = std::move( Retry );
                        else
                        {
                            m_strData.resize( iStart );
                            Faces( *pBrush, Points );
                        }
                    }
                }

                if ( Points.size() <= 16 && pBrush->Faces().size() <= 32 &&
                     std::abs( Rebuilt->Volume() - pBrush->Volume() ) > binary::VOLUME_NOTICE * pBrush->Volume() )
                {
                    if ( auto Trial = FitThickness( *pBrush, Incident, iStart ) )
                        Rebuilt = std::move( Trial );
                }

                m_Openings.Record( *pBrush, *Rebuilt );

                return;
            }

            if ( dblFraction == 0 )
                First = std::move( Rebuilt );

            Previous = std::move( Points );
        }

        // Peter: Limit the extra work to small solids. After all ordinary
        // samples fail, try at most two cyclic starts and three coordinates.
        if ( First && pBrush->Vertices().size() <= 16 )
        {
            if ( auto Retry = RetryCorners( *pBrush, Incident, iStart, *First ) )
            {
                m_Openings.Record( *pBrush, *Retry );

                return;
            }
        }

        if ( const auto Points = binary::FitWindingTurns( *pBrush ); !Points.empty() )
        {
            auto Retry = TryWinding( *pBrush, Incident, iStart, Points, {} );

            if ( !Retry )
            {
                const auto Supports = AnchorSharedTips( *pBrush, Incident, Points );

                if ( !Supports.empty() )
                    Retry = TryWinding( *pBrush, Incident, iStart, Points, Supports );
            }

            if ( Retry && std::abs( Retry->Volume() - pBrush->Volume() ) <= binary::VOLUME_NOTICE * pBrush->Volume() )
            {
                m_Openings.Record( *pBrush, *Retry );

                return;
            }
        }

        const auto vecLocation = pBrush->Bounds().vecMins;
        const auto strFace = iFace < pBrush->Faces().size() ? std::format( ", face {}", iFace + 1 ) : std::string{};
        throw MapFileError_t{ std::format( "JMF byte {}, brush near ({:g}, {:g}, {:g}){}: float32 cannot preserve the corners, planes or texture projection. "
                                           "Check short edges or save an editable MAP copy.",
                                           iStart, vecLocation.dblX, vecLocation.dblY, vecLocation.dblZ, strFace ) };
    }

    void Faces( const CBrush &Brush, std::span<const Vec3> Points, std::span<const MapJMFSamples_t::Support_t> Source = {} )
    {
        for ( std::size_t i = 0; i < Brush.Faces().size(); ++i )
        {
            const auto &Face = Brush.Faces()[i];
            const auto &Texture = Face.Texture;

            if ( Texture.strName.size() > 63 || Texture.strName.find( '\0' ) != std::string::npos )
                throw MapFileError_t{ "A texture name cannot fit the JMF name field. " + Texture.strName };

            Int( 0 );
            Count( Face.Winding.size() );
            Point( Texture.vecUAxis );
            Number( Texture.vecOffset.dblX );
            Point( Texture.vecVAxis );
            Number( Texture.vecOffset.dblY );
            Number( Texture.vecScale.dblX );
            Number( Texture.vecScale.dblY );
            Number( Texture.dblRotation );
            Bytes( std::string( 20, 0 ) );
            Bytes( Texture.strName );
            Bytes( std::string( 64 - Texture.strName.size(), 0 ) );
            const auto &Plane = Source.empty() ? Face.Plane : Source[i].Plane;
            const auto vecNormal = Plane.vecNormal;
            Point( vecNormal );
            Number( Plane.dblDistance );
            Int( std::abs( vecNormal.dblX ) == 1 ? 0 : std::abs( vecNormal.dblY ) == 1 ? 1
                                                   : std::abs( vecNormal.dblZ ) == 1   ? 2
                                                                                       : 3 );

            const auto iStart = Source.empty() ? 0 : Source[i].iStart;

            for ( std::size_t j = 0; j < Face.Winding.size(); ++j )
            {
                const auto vecPoint = Points[Face.Winding[( iStart + j ) % Face.Winding.size()]];
                Point( vecPoint );
                const auto UV = Texture.Texels( vecPoint );
                Number( UV.dblX );
                Number( UV.dblY );
                Int( 0 );
            }
        }
    }

    binary::COpeningCheck m_Openings;
    std::string m_strData;
    std::vector<GroupRecord_t> m_Groups;
    std::vector<SolidRecord_t> m_World;
    std::vector<EntityRecord_t> m_Entities;
    const JMFClassKeys &m_fnKeys;
    std::set<std::string> m_Warnings;
};

}

MapWriteResult WriteJMF( const MapFile_t &Map, std::vector<std::string> &Warnings, const JMFClassKeys &fnKeys )
{
    if ( ( Map.pSource || Map.RetainedBrushes.empty() ) && NeedsRecoveryCopy( Map ) )
        return MapFileError_t{ "Unresolved source brushes or partial records require a Claw recovery copy. See Map > Check for Problems." };

    try
    {
        return CJMFWriter( fnKeys ).Write( Map, Warnings );
    }
    catch ( const MapFileError_t &Error )
    {
        return Error;
    }
}

}
