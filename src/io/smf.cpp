#include "map_import.h"

#include "core/map_path_camera.h"
#include "core/number_token.h"

#include <algorithm>
#include <format>
#include <limits>
#include <set>

namespace claw
{

using std::string_view;

namespace
{

// Peter: Sledge writes properties first, followed by typed children. Keep only the current block's fields.
// https://github.com/LogicAndTrick/sledge/blob/90a9fdab/Sledge.Common/Transport/SerialisedObjectFormatter.cs
using Fields = std::vector<std::pair<string_view, string_view>>;

string_view Field( const Fields &Values, string_view strName, string_view strFallback = {} )
{
    for ( const auto &[strKey, strValue] : Values )
        if ( strName == strKey )
            return strValue;

    return strFallback;
}

std::string Decode( string_view strText )
{
    std::string strValue( strText );
    std::replace( strValue.begin(), strValue.end(), char( 96 ), '"' );

    return strValue;
}

template <typename Number>
Number Numeric( string_view strValue )
{
    const auto Parsed = ParseFiniteNumber<Number>( strValue );

    if ( !Parsed )
        throw MapFileError_t{ "Invalid or missing finite number." };

    return *Parsed;
}

bool Boolean( string_view strValue )
{
    if ( strValue == "True" || strValue == "true" || strValue == "1" )
        return true;

    if ( strValue == "False" || strValue == "false" || strValue == "0" )
        return false;

    throw MapFileError_t{ "Invalid boolean." };
}

Vec3 Vector( string_view strValue )
{
    Vec3 vecPoint;

    for ( auto pAxis : { &vecPoint.dblX, &vecPoint.dblY, &vecPoint.dblZ } )
    {
        const auto iStart = strValue.find_first_not_of( " \t" );

        if ( iStart == string_view::npos )
            throw MapFileError_t{ "Expected three vector coordinates." };

        strValue.remove_prefix( iStart );
        const auto strNumber = strValue.substr( 0, strValue.find_first_of( " \t" ) );
        *pAxis = Numeric<double>( strNumber );
        strValue.remove_prefix( strNumber.size() );
    }

    if ( strValue.find_first_not_of( " \t" ) != string_view::npos )
        throw MapFileError_t{ "Unexpected extra vector components." };

    return vecPoint;
}

MapColor Color( string_view strValue )
{
    const auto vecColor = Vector( strValue );

    for ( auto dblValue : { vecColor.dblX, vecColor.dblY, vecColor.dblZ } )
        if ( dblValue < 0 || dblValue > 255 || dblValue != int( dblValue ) )
            throw MapFileError_t{ "Invalid RGB color." };

    return { std::uint8_t( vecColor.dblX ), std::uint8_t( vecColor.dblY ), std::uint8_t( vecColor.dblZ ) };
}

class CSMFReader
{
public:
    explicit CSMFReader( string_view strBytes )
        : m_strText( strBytes )
    {
    }

    MapReadResult Read( std::vector<std::string> *pWarnings, MapRecovery_t *pRecovery )
    {
        m_pRecovery = pRecovery;

        try
        {
            if ( m_strText.size() > MAX_SMF_FILE_BYTES )
                throw MapFileError_t{ "File exceeds the SMF size limit." };

            if ( m_strText.starts_with( "\xef\xbb\xbf" ) )
                m_strText.remove_prefix( 3 );

            m_Data.Map.RMF.emplace();
            Space();

            while ( !m_strText.empty() )
            {
                const auto strName = Block();

                if ( strName == "Root" )
                {
                    if ( m_Data.bWorld )
                        throw MapFileError_t{ "Duplicate Root." };

                    Object( strName, {}, 0, m_Data.Map.Objects );
                }
                else if ( strName == "Visgroup" )
                    Visgroup( Leaf() );
                else if ( strName == "Camera" )
                    Camera( Leaf() );
                else if ( strName == "CordonBounds" )
                {
                    const auto Values = Leaf();
                    Vector( Field( Values, "Start" ) );
                    Vector( Field( Values, "End" ) );

                    if ( Boolean( Field( Values, "Enabled", "False" ) ) )
                        ++m_Data.Warnings["Cordon bounds ignored"];
                }
                else
                    Unknown( strName );

                Space();
            }

            if ( !m_Data.bWorld )
                throw MapFileError_t{ "Expected one Sledge Root block." };

            ResolveVisibility();

            return m_Data.Finish( pWarnings );
        }
        catch ( const MapFileError_t &Error )
        {
            return MapFileError_t{ std::format( "SMF line {}, column {}{}: {}", m_iLine, m_iColumn, m_strContext, Error.strMessage ) };
        }
    }

private:
    void Advance( std::size_t n )
    {
        m_strText.remove_prefix( n );
        m_iColumn += n;
    }

    void Space()
    {
        while ( !m_strText.empty() )
        {
            if ( m_strText.starts_with( "//" ) )
                Advance( std::min( m_strText.size(), m_strText.find( '\n' ) ) );
            else if ( m_strText.front() == '\n' )
            {
                Advance( 1 );
                ++m_iLine;
                m_iColumn = 1;
            }
            else if ( m_strText.front() == ' ' || m_strText.front() == '\t' || m_strText.front() == '\r' )
                Advance( 1 );
            else
                break;
        }
    }

    bool End()
    {
        Space();

        if ( !m_strText.starts_with( '}' ) )
            return false;

        Advance( 1 );

        return true;
    }

    string_view Block()
    {
        Space();
        const auto strName = m_strText.substr( 0, m_strText.find_first_of( "{}\" \t\r\n/" ) );

        if ( strName.empty() || strName.size() > 256 || strName.find( '\0' ) != string_view::npos )
            throw MapFileError_t{ "Expected a block name or closing brace." };

        if ( !ValidMapUTF8( strName ) )
            throw MapFileError_t{ "Invalid UTF-8 block name." };

        Advance( strName.size() );
        Space();

        if ( !m_strText.starts_with( '{' ) )
            throw MapFileError_t{ "Expected opening brace after block name." };

        Advance( 1 );

        if ( strName.find( "Displacement" ) != string_view::npos || strName == "Patch" || strName == "Mesh" || strName == "Terrain" )
            throw MapFileError_t{ "Unsupported geometry: " + std::string( strName ) };

        return strName;
    }

    string_view Quoted()
    {
        if ( !m_strText.starts_with( '"' ) )
            throw MapFileError_t{ "Expected a quoted value." };

        Advance( 1 );
        const auto n = m_strText.find_first_of( "\"\r\n\0", 0, 4 );

        if ( n == string_view::npos || m_strText[n] != '"' )
            throw MapFileError_t{ "Unterminated quoted string." };

        const auto strValue = m_strText.substr( 0, n );
        if ( !ValidMapUTF8( strValue ) )
            throw MapFileError_t{ "Invalid UTF-8 string." };

        Advance( n + 1 );

        return strValue;
    }

    Fields Properties()
    {
        Fields Values;
        Space();

        while ( m_strText.starts_with( '"' ) )
        {
            if ( Values.size() >= MAX_RECORD_PROPERTIES )
                throw MapFileError_t{ "Too many fields in a block." };

            const auto strName = Quoted();
            Space();
            const auto strValue = Quoted();
            Values.emplace_back( strName, strValue );
            Space();
        }

        return Values;
    }

    Fields Leaf()
    {
        auto Values = Properties();

        while ( !End() )
            Unknown( Block() );

        return Values;
    }

    void Unknown( string_view strName, std::size_t nDepth = 0 )
    {
        if ( nDepth > MAX_MAP_GROUP_DEPTH )
            throw MapFileError_t{ "Metadata nesting limit exceeded." };

        if ( strName == "Solid" || strName == "Face" || strName == "Entity" || strName == "Group" || strName == "Root" || strName == "Vertex" )
            throw MapFileError_t{ "Unexpected geometry block: " + std::string( strName ) };

        if ( !nDepth )
        {
            m_Data.Charge( strName.size() + 64 );
            ++m_Data.Warnings["Unsupported " + std::string( strName ) + " blocks"];
        }

        Properties();

        while ( !End() )
            Unknown( Block(), nDepth + 1 );
    }

    void GameProperty( MapProperties &Values, string_view strName, string_view strValue )
    {
        m_Data.Charge( strName.size() + strValue.size() + sizeof( MapProperties::value_type ) );
        Values.emplace_back( Decode( strName ), Decode( strValue ) );
    }

    void EntityData( MapEntity_t &Entity )
    {
        for ( auto [strKey, strValue] : Leaf() )
        {
            if ( strKey == "Name" )
                Entity.strClassName = Decode( strValue );
            else if ( strKey == "Flags" )
                Entity.RMFSpawnFlags = Numeric<std::int32_t>( strValue );
            else
                GameProperty( Entity.Properties, strKey, strValue );
        }
    }

    void Camera( const Fields &Values )
    {
        auto &Set = m_Data.Map.RMF->Cameras;

        if ( !Set )
            Set.emplace().flVersion = 0.2f;

        if ( Set->Cameras.size() >= MAX_MAP_OBJECTS )
            throw MapFileError_t{ "Too many cameras." };

        if ( Boolean( Field( Values, "IsActive", "False" ) ) )
            Set->iActive = int( Set->Cameras.size() );

        Set->Cameras.push_back( { Vector( Field( Values, "EyePosition" ) ), Vector( Field( Values, "LookPosition" ) ) } );
    }

    int VisibilityID( std::int64_t iID )
    {
        if ( const auto It = m_VIS.find( iID ); It != m_VIS.end() )
            return It->second;

        if ( m_VIS.size() >= MAX_MAP_OBJECTS )
            throw MapFileError_t{ "Too many VIS groups." };

        int iNew = iID > 0 && iID <= INT32_MAX ? int( iID ) : 0;

        if ( !iNew || m_Used.contains( iNew ) )
        {
            while ( m_Used.contains( m_iNext ) )
                ++m_iNext;

            iNew = m_iNext;
        }

        m_Used.insert( iNew );
        m_VIS.emplace( iID, iNew );

        return iNew;
    }

    void Visgroup( const Fields &Values )
    {
        const int iID = VisibilityID( Numeric<std::int64_t>( Field( Values, "ID" ) ) );
        auto &Groups = m_Data.Map.RMF->VISGroupsValue;

        if ( !m_GroupIndex.emplace( iID, Groups.size() ).second )
            throw MapFileError_t{ "Duplicate VIS group." };

        auto &Group = Groups.emplace_back();
        Group.iID = iID;
        Group.strName = Decode( Field( Values, "Name" ) );
        Group.bVisible = Boolean( Field( Values, "Visible", "True" ) );
        const auto RGB = Color( Field( Values, "Colour", "255 255 255" ) );
        std::copy( RGB.begin(), RGB.end(), Group.Color.begin() );
        const auto strParent = Field( Values, "ParentID" );

        if ( !strParent.empty() )
            m_Parents.emplace( iID, VisibilityID( Numeric<std::int64_t>( strParent ) ) );
    }

    void ResolveVisibility()
    {
        if ( m_GroupIndex.size() != m_VIS.size() )
            throw MapFileError_t{ "Missing VIS group reference." };

        auto &Groups = m_Data.Map.RMF->VISGroupsValue;

        for ( auto &Group : Groups )
        {
            int iID = Group.iID;

            for ( std::size_t i = 0; m_Parents.contains( iID ); ++i )
            {
                if ( i >= MAX_MAP_GROUP_DEPTH )
                    throw MapFileError_t{ "Cyclic or overly deep VIS hierarchy." };

                iID = m_Parents.at( iID );
                Group.bVisible &= Groups[m_GroupIndex.at( iID )].bVisible;
            }
        }

        if ( !m_Parents.empty() )
            m_Data.Warnings["Nested VIS groups flattened with inherited visibility"] = m_Parents.size();
    }

    void Path()
    {
        auto &Paths = m_Data.Map.RMF->Paths;

        if ( Paths.size() >= MAX_MAP_OBJECTS )
            throw MapFileError_t{ "Too many paths." };

        auto &Path = Paths.emplace_back();
        const auto Values = Properties();
        Path.strClassName = Decode( Field( Values, "Type" ) );
        Path.strName = Decode( Field( Values, "Name" ) );
        const auto strDirection = Field( Values, "Direction", "OneWay" );

        if ( strDirection == "Circular" )
            Path.iType = int( MapPathTopology::Circular );
        else if ( strDirection == "PingPong" )
            Path.iType = int( MapPathTopology::PingPong );
        else if ( strDirection != "OneWay" )
            throw MapFileError_t{ "Unknown path direction." };

        std::set<std::int64_t> IDs;

        while ( !End() )
        {
            const auto strName = Block();

            if ( strName != "Node" && strName != "PathNode" )
            {
                Unknown( strName );
                continue;
            }

            if ( ++m_Data.nNodes > MAX_MAP_OBJECTS )
                throw MapFileError_t{ "Too many path nodes." };

            m_Data.Charge( sizeof( MapPathNode_t ) );
            auto &Node = Path.Nodes.emplace_back();
            const auto Data = Leaf();
            Node.vecPosition = Vector( Field( Data, "Position" ) );
            Node.strNameOverride = Decode( Field( Data, "Name" ) );
            const auto iID = Numeric<std::int64_t>( Field( Data, "ID" ) );

            if ( !IDs.insert( iID ).second )
                throw MapFileError_t{ "Duplicate node ID." };

            if ( iID < INT32_MIN || iID > INT32_MAX )
                throw MapFileError_t{ "Path node ID does not fit RMF." };

            Node.iIndex = int( iID );

            for ( const auto &[strKey, strValue] : Data )
                if ( strKey != "ID" && strKey != "Position" && strKey != "Name" )
                    GameProperty( Node.Properties, strKey, strValue );

            m_Data.nProperties += Node.Properties.size();
        }
    }

    ImportFace_t Face()
    {
        const auto Values = Properties();

        if ( !Field( Values, "ID" ).empty() )
            Numeric<std::int64_t>( Field( Values, "ID" ) );

        if ( !Field( Values, "VmfLightmapScale" ).empty() || !Field( Values, "VmfSmoothingGroups" ).empty() )
            ++m_Data.Warnings["Unsupported VMF surface attributes"];

        ImportFace_t Face;
        bool bTexture = false;

        while ( !End() )
        {
            const auto strName = Block();

            if ( strName == "Vertex" )
            {
                if ( Face.Points.size() >= CBrush::MAX_FACES )
                    throw MapFileError_t{ "Too many vertices." };

                Face.Points.push_back( Vector( Field( Leaf(), "Position" ) ) );
            }
            else if ( strName == "Plane" && !Face.Plane )
            {
                const auto Data = Leaf();
                Face.Plane = Plane_t{ Vector( Field( Data, "Normal" ) ), Numeric<double>( Field( Data, "DistanceFromOrigin" ) ) };
            }
            else if ( strName == "Texture" && !bTexture )
            {
                bTexture = true;
                const auto Data = Leaf();
                auto &Texture = Face.Texture;
                Texture.strName = Decode( Field( Data, "Name" ) );
                Texture.vecUAxis = Vector( Field( Data, "UAxis", "0 0 -1" ) );
                Texture.vecVAxis = Vector( Field( Data, "VAxis", "1 0 0" ) );
                Texture.vecScale = { Numeric<double>( Field( Data, "XScale", "1" ) ), Numeric<double>( Field( Data, "YScale", "1" ) ) };
                Texture.vecOffset = { Numeric<double>( Field( Data, "XShift", "0" ) ), Numeric<double>( Field( Data, "YShift", "0" ) ) };
                Texture.dblRotation = Numeric<double>( Field( Data, "Rotation", "0" ) );
            }
            else if ( strName == "Plane" || strName == "Texture" )
                throw MapFileError_t{ "Duplicate face plane or texture." };
            else
                Unknown( strName );
        }

        if ( !bTexture )
            throw MapFileError_t{ "Missing face texture." };

        return Face;
    }

    void Object( string_view strType, std::optional<std::int64_t> Parent, std::size_t nDepth,
                 std::vector<MapObject_t> &Objects, MapEntity_t *pOwner = nullptr )
    {
        if ( nDepth > MAX_MAP_GROUP_DEPTH + 2 )
            throw MapFileError_t{ "Object nesting limit exceeded." };

        m_Data.CountObject();
        const auto Values = Properties();
        const auto iID = Numeric<std::int64_t>( Field( Values, "ID" ) );
        const auto strParent = Field( Values, "ParentID" );
        const auto strPrevious = m_strContext;
        m_strContext += std::format( ", {} {}", strType, iID );

        // Peter: Older Sledge transfers can reuse a solid ID inside a different owner. Nesting is authoritative.
        if ( !m_Objects.insert( iID ).second )
            ++m_Data.Warnings["Repeated object IDs remapped by ownership"];

        if ( strParent.data() && !( strParent.empty() && !Parent ) &&
             ( !Parent || Numeric<std::int64_t>( strParent ) != *Parent ) )
            throw MapFileError_t{ "ParentID does not match the enclosing object." };

        const bool bRoot = strType == "Root";
        const bool bEntity = strType == "Entity";
        const bool bGroup = strType == "Group";
        const bool bSolid = strType == "Solid";
        MapEntity_t Entity;
        MapGroup_t Group;
        MapObjectHeader_t Header;
        std::vector<ImportFace_t> Faces;
        bool bData = false;
        bool bHadSolids = false;
        const auto iStartLine = m_iLine;
        std::set<int> Memberships;

        while ( !End() )
        {
            const auto strName = Block();

            if ( strName == "ObjectColor" )
                Header.Color = Color( Field( Leaf(), "Color" ) );
            else if ( strName == "VisgroupID" )
            {
                const int iVIS = VisibilityID( Numeric<std::int64_t>( Field( Leaf(), "ID" ) ) );

                if ( !Memberships.insert( iVIS ).second )
                    throw MapFileError_t{ "Duplicate VIS membership." };

                m_Data.Charge( sizeof( int ) );

                if ( !Header.iVISGroupID )
                    Header.iVISGroupID = iVIS;
                else
                {
                    if ( Header.AdditionalVISGroups.size() >= MAX_MAP_OBJECTS )
                        throw MapFileError_t{ "Too many VIS memberships." };

                    Header.AdditionalVISGroups.push_back( iVIS );
                }
            }
            else if ( strName == "EntityData" && ( bEntity || bRoot ) && !bData )
            {
                bData = true;
                EntityData( Entity );
            }
            else if ( strName == "Origin" && bEntity && !Entity.RMFOrigin )
                Entity.RMFOrigin = Vector( Field( Leaf(), "Location" ) );
            else if ( strName == "EntityData" || strName == "Origin" )
                throw MapFileError_t{ "Misplaced or duplicate entity data." };
            else if ( strName == "Path" )
                Path();
            else if ( strName == "Face" && bSolid )
            {
                if ( Faces.size() >= CBrush::MAX_FACES )
                    throw MapFileError_t{ "Brush face limit exceeded." };

                m_strContext += std::format( ", face {}", Faces.size() + 1 );
                Faces.push_back( Face() );
                m_strContext.erase( m_strContext.rfind( ',' ) );
            }
            else if ( !bSolid && ( strName == "Solid" || ( !bEntity && ( strName == "Group" || strName == "Entity" ) ) ) )
            {
                if ( strName == "Group" && nDepth >= MAX_MAP_GROUP_DEPTH )
                    throw MapFileError_t{ "Group nesting limit exceeded." };

                bHadSolids |= strName == "Solid";
                Object( strName, iID, nDepth + 1, bGroup ? Group.Objects : Objects, bEntity ? &Entity : nullptr );
            }
            else
                Unknown( strName );
        }

        if ( bSolid )
        {
            auto Result = m_Data.Solid( Faces, std::move( Header ) );

            if ( auto pError = std::get_if<MapFileError_t>( &Result ) )
            {
                if ( !m_pRecovery )
                    throw *pError;

                m_pRecovery->OmitSolid( "SMF line " + std::to_string( iStartLine ) + m_strContext, pError->strMessage );
            }
            else if ( pOwner )
                pOwner->Solids.push_back( std::get<MapSolid_t>( std::move( Result ) ) );
            else
                Objects.push_back( { std::get<MapSolid_t>( std::move( Result ) ) } );
        }
        else if ( bGroup )
        {
            Group.Header = std::move( Header );
            Objects.push_back( { std::move( Group ) } );
        }
        else
        {
            Entity.Header = std::move( Header );
            m_Data.EntityFields( Entity, bRoot );

            if ( m_pRecovery && bEntity && bHadSolids && Entity.Solids.empty() )
                m_pRecovery->OmitEntity( "SMF line " + std::to_string( iStartLine ) + m_strContext, Entity.strClassName );
            else if ( bEntity )
                Objects.push_back( { std::move( Entity ) } );
        }

        m_strContext = strPrevious;
    }

    string_view m_strText;
    std::size_t m_iLine = 1;
    std::size_t m_iColumn = 1;
    std::string m_strContext;
    MapImport_t m_Data;
    MapRecovery_t *m_pRecovery{};
    std::set<std::int64_t> m_Objects;
    std::map<std::int64_t, int> m_VIS;
    std::set<int> m_Used;
    int m_iNext = 1;
    std::map<int, std::size_t> m_GroupIndex;
    std::map<int, int> m_Parents;
};

}

MapReadResult ReadSMF( string_view strBytes, std::vector<std::string> *pWarnings, MapRecovery_t *pRecovery )
{
    return CSMFReader( strBytes ).Read( pWarnings, pRecovery );
}

}
