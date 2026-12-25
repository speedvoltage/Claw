#include "map_file.h"
#include "core/entity_editing.h"
#include "core/entity_links.h"
#include "core/number_token.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <format>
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

Vec3 Angles( const MapProperties &Fields )
{
    std::istringstream Input{ std::string( Property( Fields, "angles" ) ) };
    Input.imbue( std::locale::classic() );
    Vec3 vecAngles{};

    if ( Input >> vecAngles.dblX >> vecAngles.dblY >> vecAngles.dblZ )
        return vecAngles;

    return { 0, ParseFiniteNumber<double>( Property( Fields, "angle" ) ).value_or( 0 ), 0 };
}

// Peter: JMF lists groups before the world, then stores world brushes and each brush entity separately.
// https://github.com/pwitvoet/mess/blob/master/MESS/Formats/JMF/JmfFormat.cs
class CJMFWriter
{
public:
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

    void Color( MapColor RGB )
    {
        for ( auto i : RGB )
            Byte( i );

        Byte( 255 );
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

        for ( const auto pszKey : { "spawnflags", "origin", "angles", "scale", "targetname", "target", "skyname", "model", "model", "texture", "model", "model", "script" } )
            String( pszKey );

        Int( *Flags );
        Point( Angles( Value.Properties ) );
        Int( 256 );
        Color( { 255, 255, 255 } );
        Int( ParseFiniteNumber<int>( EntityProperty( Value, "rendermode" ) ).value_or( 0 ) );
        Int( ParseFiniteNumber<int>( EntityProperty( Value, "renderfx" ) ).value_or( 0 ) );
        const auto iBody = ParseFiniteNumber<int>( EntityProperty( Value, "body" ) ).value_or( 0 );
        const auto iSkin = ParseFiniteNumber<int>( EntityProperty( Value, "skin" ) ).value_or( 0 );
        Int( std::uint16_t( iBody ) | ( std::uint32_t( iSkin ) << 16 ) );
        Int( ParseFiniteNumber<int>( EntityProperty( Value, "sequence" ) ).value_or( 0 ) );
        Number( ParseFiniteNumber<double>( EntityProperty( Value, "framerate" ) ).value_or( 10 ) );
        Number( ParseFiniteNumber<double>( EntityProperty( Value, "scale" ) ).value_or( 1 ) );
        Number( ParseFiniteNumber<double>( EntityProperty( Value, "radius" ) ).value_or( 0 ) );
        Bytes( std::string( 28, 0 ) );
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

        for ( const auto &Face : pBrush->Faces() )
        {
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
            const auto vecNormal = Face.Plane.vecNormal;
            Point( vecNormal );
            Number( Face.Plane.dblDistance );
            Int( std::abs( vecNormal.dblX ) == 1 ? 0 : std::abs( vecNormal.dblY ) == 1 ? 1
                                                   : std::abs( vecNormal.dblZ ) == 1   ? 2
                                                                                       : 3 );

            for ( auto i : Face.Winding )
            {
                const auto vecPoint = pBrush->Vertices()[i];
                Point( vecPoint );
                const auto UV = Texture.Texels( vecPoint );
                Number( UV.dblX );
                Number( UV.dblY );
                Int( 0 );
            }
        }
    }

    std::string m_strData;
    std::vector<GroupRecord_t> m_Groups;
    std::vector<SolidRecord_t> m_World;
    std::vector<EntityRecord_t> m_Entities;
    std::set<std::string> m_Warnings;
};

}

MapWriteResult WriteJMF( const MapFile_t &Map, std::vector<std::string> &Warnings )
{
    try
    {
        return CJMFWriter().Write( Map, Warnings );
    }
    catch ( const MapFileError_t &Error )
    {
        return Error;
    }
}

}
