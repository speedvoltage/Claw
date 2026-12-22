#include "map_import.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <format>
#include <set>

namespace claw
{

namespace
{

// Peter: The on-disk magic is JHMF. Version 122 adds three background records before the group table.
// https://github.com/pwitvoet/mess/blob/master/MESS/Formats/JMF/JmfFormat.cs
class CJMFReader
{
public:
    explicit CJMFReader( std::string_view strBytes )
        : m_strBytes( strBytes )
    {
    }

    MapReadResult Read( std::vector<std::string> *pWarnings )
    {
        try
        {
            if ( m_strBytes.size() > MAX_MAP_FILE_BYTES )
                throw MapFileError_t{ "File exceeds the JMF size limit." };

            if ( Take( 4 ) != "JHMF" )
                throw MapFileError_t{ "Expected JHMF signature." };

            const auto iVersion = Integer();

            if ( iVersion != 121 && iVersion != 122 )
                throw MapFileError_t{ "Unsupported version " + std::to_string( iVersion ) };

            m_Data.Map.RMF.emplace();

            for ( auto n = Count( 4 ); n; --n )
            {
                String();
                ++m_Data.Warnings["Export paths ignored"];
            }

            if ( iVersion == 122 )
            {
                for ( int i = 0; i < 3; ++i )
                {
                    if ( !String().empty() )
                        ++m_Data.Warnings["Background images ignored"];

                    const auto iLow = std::uint32_t( Integer() );
                    const auto iHigh = std::uint64_t( Integer() );

                    if ( !std::isfinite( std::bit_cast<double>( ( iHigh << 32 ) | iLow ) ) )
                        throw MapFileError_t{ "Non-finite background scale." };

                    Take( 24 );
                }
            }

            Groups();
            const auto vecMin = Point();
            const auto vecMax = Point();

            if ( vecMin != Vec3{} || vecMax != Vec3{} )
                ++m_Data.Warnings["Cordon bounds ignored"];

            Cameras();

            for ( auto n = Count( 24 ); n; --n )
                Path();

            while ( m_iOffset < m_strBytes.size() )
                Entity();

            for ( auto &[iID, Group] : m_Groups )
                if ( !Group.iParent )
                    m_Data.Map.Objects.push_back( { Assemble( iID ) } );

            return m_Data.Finish( pWarnings );
        }
        catch ( const MapFileError_t &Error )
        {
            return MapFileError_t{ std::format( "JMF byte {}{}: {}", m_iOffset, m_strContext, Error.strMessage ) };
        }
    }

private:
    struct Group_t
    {
        int iParent{};
        MapGroup_t Group;
        std::vector<int> Children;
        bool bHidden{};
    };

    std::string_view Take( std::size_t nBytes )
    {
        if ( nBytes > m_strBytes.size() - m_iOffset )
            throw MapFileError_t{ "Truncated record." };

        const auto Bytes = m_strBytes.substr( m_iOffset, nBytes );
        m_iOffset += nBytes;

        return Bytes;
    }

    std::int32_t Integer()
    {
        const auto Bytes = Take( 4 );
        std::uint32_t iValue = 0;

        for ( unsigned i = 0; i < 4; ++i )
            iValue |= std::uint32_t( std::uint8_t( Bytes[i] ) ) << ( 8 * i );

        return std::bit_cast<std::int32_t>( iValue );
    }

    std::size_t Count( std::size_t nSize, std::size_t nLimit = MAX_MAP_OBJECTS )
    {
        const int n = Integer();

        if ( n < 0 || std::size_t( n ) > nLimit || std::size_t( n ) > ( m_strBytes.size() - m_iOffset ) / nSize )
            throw MapFileError_t{ "Invalid count or truncated list." };

        return n;
    }

    double Number()
    {
        const auto flValue = std::bit_cast<float>( Integer() );

        if ( !std::isfinite( flValue ) )
            throw MapFileError_t{ "Non-finite number." };

        return flValue;
    }

    Vec3 Point()
    {
        return { Number(), Number(), Number() };
    }

    std::string String()
    {
        const int n = Integer();

        if ( n < -1 )
            throw MapFileError_t{ "Invalid string length." };

        if ( n <= 0 )
            return {};

        const auto Bytes = Take( n );

        if ( Bytes.find( '\0' ) != std::string_view::npos )
            throw MapFileError_t{ "Embedded null in string." };

        if ( !ValidMapUTF8( Bytes ) )
            ++m_Data.Warnings["Non-UTF-8 strings preserved as original bytes. Display may differ"];

        m_Data.Charge( n );

        return std::string( Bytes );
    }

    MapColor Color()
    {
        const auto Bytes = Take( 4 );

        return { std::uint8_t( Bytes[0] ), std::uint8_t( Bytes[1] ), std::uint8_t( Bytes[2] ) };
    }

    MapProperties Properties()
    {
        MapProperties Fields;

        for ( auto n = Count( 8, MAX_RECORD_PROPERTIES ); n; --n )
        {
            m_Data.Charge( sizeof( MapProperties::value_type ) );
            auto strName = String();
            Fields.emplace_back( std::move( strName ), String() );
        }

        return Fields;
    }

    int Root( int iID )
    {
        int iRoot = 0;

        for ( std::size_t i = 0; iID; ++i )
        {
            const auto Found = m_Groups.find( iID );

            if ( Found == m_Groups.end() || i >= MAX_MAP_GROUP_DEPTH )
                throw MapFileError_t{ "Invalid, cyclic or overly deep group reference." };

            iRoot = iID;
            iID = Found->second.iParent;
        }

        return iRoot;
    }

    void Groups()
    {
        for ( auto n = Count( 20 ); n; --n )
        {
            m_Data.CountObject();
            const int iID = Integer();

            if ( iID <= 0 || m_Groups.contains( iID ) )
                throw MapFileError_t{ "Invalid or duplicate group ID." };

            auto &Record = m_Groups[iID];
            Record.iParent = Integer();
            const int iFlags = Integer();

            if ( Integer() < 0 )
                throw MapFileError_t{ "Negative group size." };

            Record.Group.Header.Color = Color();

            Record.bHidden = ( iFlags & 8 ) != 0;
        }

        for ( const auto &[iID, Group] : m_Groups )
        {
            Root( iID );

            if ( Group.iParent )
                m_Groups.at( Group.iParent ).Children.push_back( iID );
        }

        for ( auto n = Count( 13 ); n; --n )
        {
            auto &VIS = m_Data.Map.RMF->VISGroupsValue.emplace_back();
            VIS.strName = String();
            VIS.iID = Integer();

            if ( VIS.iID <= 0 || !m_VIS.insert( VIS.iID ).second )
                throw MapFileError_t{ "Invalid or duplicate VIS group ID." };

            const auto Bytes = Take( 4 );
            std::copy( Bytes.begin(), Bytes.end(), VIS.Color.begin() );
            VIS.bVisible = Take( 1 )[0] != 0;
        }
    }

    void Hide( MapObjectHeader_t &Header )
    {
        if ( !m_iHidden )
        {
            auto &Groups = m_Data.Map.RMF->VISGroupsValue;

            if ( Groups.size() >= MAX_MAP_OBJECTS )
                throw MapFileError_t{ "No space for hidden object membership." };

            m_iHidden = 1;

            while ( m_VIS.contains( m_iHidden ) )
                ++m_iHidden;

            auto &Group = Groups.emplace_back();
            Group.strName = "JMF hidden objects";
            Group.iID = m_iHidden;
            Group.bVisible = false;
        }

        if ( Header.iVISGroupID )
            Header.AdditionalVISGroups.push_back( m_iHidden );
        else
            Header.iVISGroupID = m_iHidden;

        ++m_Data.Warnings["Individual hidden flags represented by a hidden VIS group"];
    }

    MapGroup_t Assemble( int iID )
    {
        auto &Record = m_Groups.at( iID );

        if ( Record.bHidden )
            Hide( Record.Group.Header );

        for ( int iChild : Record.Children )
            Record.Group.Objects.push_back( { Assemble( iChild ) } );

        return std::move( Record.Group );
    }

    std::vector<MapObject_t> &Members( int iID )
    {
        return iID ? m_Groups.at( iID ).Group.Objects : m_Data.Map.Objects;
    }

    int Header( MapObjectHeader_t &Value, bool &bHidden )
    {
        const int iFlags = Integer();
        const int iGroup = Integer();
        const int iRoot = Integer();

        if ( Root( iGroup ) != iRoot )
            throw MapFileError_t{ "Invalid root group reference." };

        Value.Color = Color();

        bHidden = ( iFlags & 8 ) != 0;

        return iGroup;
    }

    void Membership( MapObjectHeader_t &Header )
    {
        std::set<int> Seen;

        for ( auto n = Count( 4, m_VIS.size() ); n; --n )
        {
            const int iID = Integer();

            if ( !m_VIS.contains( iID ) || !Seen.insert( iID ).second )
                throw MapFileError_t{ "Unknown or duplicate VIS membership." };

            if ( !Header.iVISGroupID )
                Header.iVISGroupID = iID;
            else
                Header.AdditionalVISGroups.push_back( iID );
        }
    }

    void Cameras()
    {
        const auto n = Count( 32 );

        if ( !n )
            return;

        auto &Set = m_Data.Map.RMF->Cameras.emplace();
        Set.flVersion = 0.2f;

        for ( std::size_t i = 0; i < n; ++i )
        {
            Set.Cameras.push_back( { Point(), Point() } );

            if ( Integer() & 2 )
                Set.iActive = int( i );

            Take( 4 );
        }
    }

    void Path()
    {
        auto &Path = m_Data.Map.RMF->Paths.emplace_back();
        Path.strClassName = String();
        Path.strName = String();
        Path.iType = Integer();

        if ( Path.iType < 0 || Path.iType > 2 )
            throw MapFileError_t{ "Invalid path direction." };

        Take( 8 );

        for ( auto n = Count( 44, MAX_MAP_OBJECTS - m_Data.nNodes ); n; --n )
        {
            ++m_Data.nNodes;
            auto &Node = Path.Nodes.emplace_back();
            Node.iIndex = int( Path.Nodes.size() );
            Node.strNameOverride = String();
            auto strMessage = String();
            Node.vecPosition = Point();
            const auto vecAngles = Point();
            Take( 8 );
            Node.Properties = Properties();

            if ( !strMessage.empty() && std::ranges::none_of( Node.Properties, []( const auto &Field )
                                                              {
                                                                  return Field.first == "message";
                                                              } ) )
                Node.Properties.emplace_back( "message", std::move( strMessage ) );

            if ( vecAngles != Vec3{} && std::ranges::none_of( Node.Properties, []( const auto &Field )
                                                              {
                                                                  return Field.first == "angles";
                                                              } ) )
                Node.Properties.emplace_back( "angles", std::format( "{} {} {}", vecAngles.dblX, vecAngles.dblY, vecAngles.dblZ ) );

            m_Data.nProperties += Node.Properties.size();

            if ( Node.Properties.size() > MAX_RECORD_PROPERTIES )
                throw MapFileError_t{ "Too many path node properties." };
        }
    }

    ImportFace_t Face()
    {
        ImportFace_t Value;
        const int iFlags = Integer();
        const auto nVertices = Count( 24, CBrush::MAX_FACES );
        auto &Texture = Value.Texture;
        Texture.vecUAxis = Point();
        Texture.vecOffset.dblX = Number();
        Texture.vecVAxis = Point();
        Texture.vecOffset.dblY = Number();
        Texture.vecScale = { Number(), Number() };
        Texture.dblRotation = Number();
        Take( 4 );
        const auto Surface = Take( 16 );

        if ( iFlags || Surface.find_first_not_of( '\0' ) != std::string_view::npos )
            ++m_Data.Warnings["Unsupported surface attributes"];

        const auto Name = Take( 64 );
        Texture.strName = Name.substr( 0, Name.find( '\0' ) );
        if ( !ValidMapUTF8( Texture.strName ) )
            ++m_Data.Warnings["Non-UTF-8 texture names preserved as original bytes. Display may differ"];

        Value.Plane = Plane_t{ Point(), Number() };
        Take( 4 );

        for ( std::size_t i = 0; i < nVertices; ++i )
        {
            Value.Points.push_back( Point() );
            Number();
            Number();
            Take( 4 );
        }

        return Value;
    }

    void Entity()
    {
        m_strContext = std::format( ", entity {}", ++m_nEntities );
        m_Data.CountObject();
        MapEntity_t Entity;
        Entity.strClassName = String();
        const bool bWorld = Entity.strClassName == "worldspawn";
        Entity.RMFOrigin = Point();
        bool bHidden = false;
        const int iGroup = Header( Entity.Header, bHidden );

        if ( bWorld && iGroup )
            throw MapFileError_t{ "World cannot belong to a group." };

        for ( int i = 0; i < 13; ++i )
            String();

        Entity.RMFSpawnFlags = Integer();
        Point();
        Take( 24 );
        Number();
        Number();
        Number();
        Take( 28 );
        Entity.Properties = Properties();
        Membership( Entity.Header );

        if ( bHidden )
            Hide( Entity.Header );

        const auto nBrushes = Count( 28 );

        for ( std::size_t i = 0; i < nBrushes; ++i )
        {
            m_strContext = std::format( ", entity {}, brush {}", m_nEntities, i + 1 );
            m_Data.CountObject();
            const int iKind = Integer();

            if ( iKind )
                throw MapFileError_t{ "Unsupported brush kind " + std::to_string( iKind ) };

            MapObjectHeader_t HeaderValue;
            const int iBrushGroup = Header( HeaderValue, bHidden );
            Membership( HeaderValue );

            if ( bHidden )
                Hide( HeaderValue );

            const auto nFaces = Count( 228, CBrush::MAX_FACES );
            std::vector<ImportFace_t> Faces;

            for ( std::size_t j = 0; j < nFaces; ++j )
            {
                m_strContext = std::format( ", entity {}, brush {}, face {}", m_nEntities, i + 1, j + 1 );
                Faces.push_back( Face() );
            }

            m_strContext = std::format( ", entity {}, brush {}", m_nEntities, i + 1 );
            auto Result = m_Data.Solid( Faces, std::move( HeaderValue ) );

            if ( auto pError = std::get_if<MapFileError_t>( &Result ) )
                throw *pError;

            auto &Solid = std::get<MapSolid_t>( Result );

            if ( bWorld )
                Members( iBrushGroup ).push_back( { std::move( Solid ) } );
            else
            {
                if ( iBrushGroup && iBrushGroup != iGroup )
                    ++m_Data.Warnings["Group assignments flattened inside brush entities"];

                Entity.Solids.push_back( std::move( Solid ) );
            }
        }

        m_Data.EntityFields( Entity, bWorld );

        if ( !bWorld )
            Members( iGroup ).push_back( { std::move( Entity ) } );
    }

    std::string_view m_strBytes;
    std::size_t m_iOffset{};
    std::size_t m_nEntities{};
    std::string m_strContext;
    MapImport_t m_Data;
    std::map<int, Group_t> m_Groups;
    std::set<int> m_VIS;
    int m_iHidden{};
};

}

MapReadResult ReadJMF( std::string_view strBytes, std::vector<std::string> *pWarnings )
{
    return CJMFReader( strBytes ).Read( pWarnings );
}

}
