#include "map_blocks.h"
#include "source_plane.h"

#include <format>
#include <limits>
#include <set>

namespace claw
{

using std::string_view;

namespace
{

class CVMFReader : private CMapBlockReader
{
public:
    explicit CVMFReader( string_view strBytes )
        : CMapBlockReader( strBytes )
    {
    }

    MapReadResult Read( std::vector<std::string> *pWarnings, MapRecovery_t *pRecovery )
    {
        m_pRecovery = pRecovery;

        try
        {
            if ( m_strText.size() > MAX_MAP_FILE_BYTES )
                throw MapFileError_t{ "File exceeds the VMF size limit." };

            if ( m_strText.starts_with( "\xef\xbb\xbf" ) )
                Advance( 3 );

            m_Data.Map.RMF.emplace();
            Space();

            while ( !m_strText.empty() )
            {
                const auto strBlock = Block();
                const auto strBody = m_strText;
                const auto iStartLine = m_iLine;

                try
                {

                    if ( strBlock == "world" )
                        Entity( true, false );
                    else if ( strBlock == "entity" )
                        Entity( false, false );
                    else if ( strBlock == "hidden" )
                    {
                        while ( !End() )
                        {
                            if ( Block() != "entity" )
                                throw MapFileError_t{ "Expected a hidden entity." };

                            Entity( false, true );
                        }
                    }
                    else if ( strBlock == "visgroups" )
                        Visgroups( 0 );
                    else if ( strBlock == "cameras" )
                        Cameras();
                    else if ( strBlock == "versioninfo" || strBlock == "viewsettings" || strBlock == "cordon" || strBlock == "cordons" || strBlock == "quickhide" )
                    {
                        if ( strBlock.starts_with( "cordon" ) || strBlock == "quickhide" )
                            ++m_Data.Warnings["Source cordon or temporary visibility ignored"];

                        Metadata( 0 );
                    }
                    else
                        throw MapFileError_t{ "Unsupported top-level block: " + std::string( strBlock ) };
                }
                catch ( const MapFileError_t &Error )
                {
                    if ( !m_pRecovery || m_Data.nObjects > MAX_MAP_OBJECTS || !ResumeBlock( strBody, iStartLine ) )
                        throw;

                    m_pRecovery->Incomplete( std::format( "VMF line {}{}. {}", iStartLine, m_strContext, Error.strMessage ), m_nBytes - strBody.size() );
                    m_strContext.clear();
                }

                Space();
            }

            for ( int iID : m_UsedVis )
                if ( !m_Vis.contains( iID ) )
                    throw MapFileError_t{ "Missing VisGroup " + std::to_string( iID ) };

            AssembleGroups();

            if ( pWarnings )
                pWarnings->push_back( "VMF geometry import. Check Source entity classes, materials and outputs before compiling. See Messages." );

            return m_Data.Finish( pWarnings );
        }
        catch ( const MapFileError_t &Error )
        {
            if ( m_pRecovery )
            {
                m_pRecovery->Incomplete( std::format( "VMF line {}{}. {}", m_iLine, m_strContext, Error.strMessage ), m_nBytes - m_strText.size() );

                if ( !m_bAssembled )
                {
                    // Peter: Preserve populated group containers if the
                    // missing parentage prevents assembling the hierarchy.
                    for ( auto &[iID, Record] : m_Groups )
                    {
                        if ( !Record.Group.Objects.empty() || !Record.Group.RetainedBrushes.empty() )
                            m_Data.Map.Objects.push_back( { std::move( Record.Group ) } );
                    }
                }

                return std::move( m_Data.Map );
            }

            return MapFileError_t{ std::format( "VMF line {}, column {}{}: {}", m_iLine, m_iColumn, m_strContext, Error.strMessage ) };
        }
    }

private:
    struct Group_t
    {
        MapGroup_t Group;
        int iParent{};
        bool bDefined{};
    };

    static string_view Trim( string_view strValue )
    {
        const auto iFirst = strValue.find_first_not_of( " \t" );

        if ( iFirst == string_view::npos )
            return {};

        return strValue.substr( iFirst, strValue.find_last_not_of( " \t" ) - iFirst + 1 );
    }

    static string_view Enclosed( string_view &strText, char cStart, char cEnd )
    {
        strText = Trim( strText );
        const auto iEnd = strText.find( cEnd );

        if ( !strText.starts_with( cStart ) || iEnd == string_view::npos )
            throw MapFileError_t{ "Expected a delimited coordinate list." };

        const auto strValue = Trim( strText.substr( 1, iEnd - 1 ) );
        strText = Trim( strText.substr( iEnd + 1 ) );

        return strValue;
    }

    void Axis( string_view strText, Vec3 &vecAxis, double &dblShift, double &dblScale )
    {
        const auto strValue = Enclosed( strText, '[', ']' );
        const auto iSplit = strValue.find_last_of( " \t" );

        if ( iSplit == string_view::npos )
            throw MapFileError_t{ "Expected texture axis and shift." };

        vecAxis = Vector( strValue.substr( 0, iSplit ) );
        dblShift = Numeric<double>( strValue.substr( iSplit + 1 ) );
        dblScale = Numeric<double>( strText );

        if ( !dblScale && !m_pRecovery )
            throw MapFileError_t{ "Texture scale cannot be zero." };
    }

    std::string Material( string_view strPath )
    {
        if ( const auto iSlash = strPath.find_last_of( "/\\" ); iSlash != string_view::npos )
        {
            strPath.remove_prefix( iSlash + 1 );
            ++m_Data.Warnings["Source material paths reduced to WAD names"];
        }

        if ( strPath.ends_with( ".vmt" ) || strPath.ends_with( ".VMT" ) )
            strPath.remove_suffix( 4 );

        if ( strPath.empty() )
            throw MapFileError_t{ "Missing material." };

        std::string strUpper( strPath );

        for ( char &c : strUpper )
            if ( c >= 'a' && c <= 'z' )
                c = char( c - 'a' + 'A' );

        if ( strUpper == "TOOLSSKYBOX" || strUpper == "TOOLSSKYBOX2D" )
            return "SKY";

        if ( strUpper == "TOOLSNODRAW" )
            return "NULL";

        if ( strUpper == "TOOLSCLIP" || strUpper == "TOOLSPLAYERCLIP" )
            return "CLIP";

        if ( strUpper == "TOOLSTRIGGER" )
            return "AAATRIGGER";

        if ( strUpper == "TOOLSORIGIN" || strUpper == "TOOLSHINT" || strUpper == "TOOLSSKIP" )
            return strUpper.substr( 5 );

        if ( strPath.size() > 15 || strPath.find_first_of( " \t" ) != string_view::npos )
            ++m_Data.Warnings["Material names need replacement for GoldSrc"];

        return std::string( strPath );
    }

    void Metadata( std::size_t nDepth )
    {
        if ( nDepth > MAX_MAP_GROUP_DEPTH )
            throw MapFileError_t{ "Metadata nesting limit exceeded." };

        Properties();

        while ( !End() )
        {
            const auto strName = Block();

            if ( strName != "cordon" && strName != "box" && strName != "vertex" && strName != "vertices_plus" )
                throw MapFileError_t{ "Unsupported nested block: " + std::string( strName ) };

            Metadata( nDepth + 1 );
        }
    }

    Fields Leaf()
    {
        auto Values = Properties();

        if ( !End() )
            throw MapFileError_t{ "Unexpected nested block: " + std::string( Block() ) };

        return Values;
    }

    FacePlane_t Side( std::array<Vec3, 3> &Points )
    {
        const auto Values = Properties();

        while ( !End() )
        {
            const auto strBlock = Block();

            if ( strBlock == "dispinfo" )
                throw MapFileError_t{ "Displacements are unsupported. Importing the base brush would lose the surface." };

            if ( strBlock != "vertex" && strBlock != "vertices_plus" )
                throw MapFileError_t{ "Unsupported side block: " + std::string( strBlock ) };

            Metadata( 0 );
            ++m_Data.Warnings["Cached side vertices superseded by VMF planes"];
        }

        auto strPlane = Field( Values, "plane" );

        for ( auto &Point : Points )
            Point = Vector( Enclosed( strPlane, '(', ')' ) );

        const auto Plane = MapFacePlane( Points );

        if ( ( !Plane && !m_pRecovery ) || !strPlane.empty() )
            throw MapFileError_t{ "Invalid side plane." };

        TextureProjection_t Texture;
        Texture.strName = Material( Field( Values, "material" ) );
        Axis( Field( Values, "uaxis" ), Texture.vecUAxis, Texture.vecOffset.dblX, Texture.vecScale.dblX );
        Axis( Field( Values, "vaxis" ), Texture.vecVAxis, Texture.vecOffset.dblY, Texture.vecScale.dblY );
        Texture.dblRotation = Numeric<double>( Field( Values, "rotation", "0" ) );

        if ( !Field( Values, "lightmapscale" ).empty() || !Field( Values, "smoothing_groups" ).empty() )
            ++m_Data.Warnings["Source lightmap scales and smoothing groups ignored"];

        return { Plane.value_or( Plane_t{} ), std::move( Texture ) };
    }

    void Visgroups( std::size_t nDepth )
    {
        if ( nDepth > MAX_MAP_GROUP_DEPTH )
            throw MapFileError_t{ "VisGroup nesting limit exceeded." };

        auto &Groups = m_Data.Map.RMF->VISGroupsValue;

        while ( !End() )
        {
            if ( Block() != "visgroup" || Groups.size() >= MAX_MAP_OBJECTS )
                throw MapFileError_t{ "Expected a VisGroup within the map count limit." };

            const auto Values = Properties();
            const auto iID = Numeric<int>( Field( Values, "visgroupid" ) );

            if ( iID <= 0 || iID == HIDDEN_ID || !m_Vis.insert( iID ).second )
                throw MapFileError_t{ "Invalid or duplicate VisGroup ID." };

            const auto RGB = Color( Field( Values, "color", "255 255 255" ) );
            Groups.push_back( { std::string( Field( Values, "name" ) ), { RGB[0], RGB[1], RGB[2], 0 }, iID } );

            if ( nDepth )
                ++m_Data.Warnings["Nested VisGroups flattened"];

            Visgroups( nDepth + 1 );
        }
    }

    int Editor( MapObjectHeader_t &Header, const Fields &Values, bool bHidden )
    {
        if ( const auto strColor = Field( Values, "color" ); !strColor.empty() )
            Header.Color = Color( strColor );

        std::set<int> Memberships;

        for ( const auto &[strKey, strValue] : Values )
        {
            if ( strKey != "visgroupid" )
                continue;

            const int iID = Numeric<int>( strValue );

            if ( iID <= 0 || iID == HIDDEN_ID )
                throw MapFileError_t{ "Invalid VisGroup membership." };

            m_UsedVis.insert( iID );
            Memberships.insert( iID );
        }

        if ( bHidden || Field( Values, "visgroupshown" ) == "0" || Field( Values, "visgroupautoshown" ) == "0" )
        {
            auto &Groups = m_Data.Map.RMF->VISGroupsValue;

            if ( m_Vis.insert( HIDDEN_ID ).second )
            {
                if ( Groups.size() >= MAX_MAP_OBJECTS )
                    throw MapFileError_t{ "Too many VisGroups." };

                Groups.push_back( { "VMF hidden objects", {}, HIDDEN_ID, false } );
            }

            Memberships.insert( HIDDEN_ID );
        }

        if ( !Memberships.empty() )
        {
            Header.iVISGroupID = *Memberships.begin();
            Header.AdditionalVISGroups.assign( std::next( Memberships.begin() ), Memberships.end() );
        }

        const auto iGroup = Numeric<int>( Field( Values, "groupid", "0" ) );

        if ( iGroup < 0 )
            throw MapFileError_t{ "Invalid group reference." };

        return iGroup;
    }

    std::vector<MapObject_t> &Members( int iGroup )
    {
        return iGroup ? m_Groups[iGroup].Group.Objects : m_Data.Map.Objects;
    }

    void Group()
    {
        m_Data.CountObject();
        const int iID = Numeric<int>( Field( Properties(), "id" ) );

        if ( iID <= 0 || m_Groups[iID].bDefined )
            throw MapFileError_t{ "Invalid or duplicate group." };

        auto &Record = m_Groups[iID];
        Record.bDefined = true;

        if ( !End() )
        {
            if ( Block() != "editor" )
                throw MapFileError_t{ "Expected group editor data." };

            Record.iParent = Editor( Record.Group.Header, Leaf(), false );

            if ( !End() )
                throw MapFileError_t{ "Unexpected group child." };
        }
    }

    void AssembleGroups()
    {
        // Peter: Groups may be declared after their members. Attach children
        // before moving their parents into the next level.
        std::array<std::vector<int>, MAX_MAP_GROUP_DEPTH> Levels;

        for ( const auto &[iID, Record] : m_Groups )
        {
            std::size_t nDepth = 0;

            for ( int i = iID; i; )
            {
                const auto Found = m_Groups.find( i );

                if ( Found == m_Groups.end() || !Found->second.bDefined || nDepth == Levels.size() )
                    throw MapFileError_t{ "Missing, cyclic or overly deep group " + std::to_string( iID ) };

                i = Found->second.iParent;
                ++nDepth;
            }

            Levels[nDepth - 1].push_back( iID );
        }

        m_bAssembled = true;

        for ( auto It = Levels.rbegin(); It != Levels.rend(); ++It )
            for ( auto iID : *It )
            {
                auto &Record = m_Groups.at( iID );
                Members( Record.iParent ).push_back( { std::move( Record.Group ) } );
            }
    }

    void Solid( MapEntity_t *pOwner, bool bHidden )
    {
        m_Data.CountObject();
        const auto strPrevious = m_strContext;
        const auto strBody = m_strText;
        const auto iLine = m_iLine;
        MapSolid_t Result{ ObjectID_t{}, MapObjectHeader_t::ForNewBrush( m_Data.nObjects ), {} };
        Fields Settings;
        std::vector<FacePlane_t> Planes;

        int iGroup = 0;

        try
        {
            m_strContext += ", solid " + std::string( Field( Properties(), "id", "?" ) );

            while ( !End() )
            {
                const auto strName = Block();

                if ( strName == "editor" )
                    Settings = Leaf();
                else if ( strName == "side" )
                {
                    if ( Planes.size() >= CBrush::MAX_FACES )
                        throw MapFileError_t{ "Too many sides." };

                    m_Data.Charge( 512 );
                    Planes.push_back( Side( Result.SourcePlanePoints.emplace_back() ) );
                }
                else
                    throw MapFileError_t{ "Unsupported solid child: " + std::string( strName ) };
            }

            iGroup = Editor( Result.Header, Settings, bHidden );
            auto Brush = m_Data.BuildBrush( Planes );

            if ( !Brush || Brush->Faces().size() != Planes.size() )
                throw MapFileError_t{ "Sides do not bound an editable convex solid. Check planes and texture axes." };

            Result.Geometry = std::move( *Brush );

            if ( pOwner )
            {
                if ( iGroup )
                    ++m_Data.Warnings["Entity solids kept with their owner instead of a separate group"];

                pOwner->Solids.push_back( std::move( Result ) );
            }
            else
                Members( iGroup ).push_back( { std::move( Result ) } );
        }
        catch ( const MapFileError_t &Error )
        {
            if ( !m_pRecovery )
                throw;

            const auto strReason = std::format( "VMF line {}{}. {}", m_iLine, m_strContext, Error.strMessage );
            const bool bComplete = ResumeBlock( strBody, iLine );
            auto &Records = pOwner ? pOwner->RetainedBrushes : iGroup ? m_Groups[iGroup].Group.RetainedBrushes
                                                                      : m_Data.Map.RetainedBrushes;
            MapRetainedBrush_t Record{ iLine, {} };
            Record.Header = Result.Header;
            Record.bOpaque = !bComplete || Result.SourcePlanePoints.size() != Planes.size() || strReason.find( "Unsupported" ) != std::string::npos;

            for ( std::size_t i = 0; i < Planes.size(); ++i )
                Record.Faces.push_back( { Result.SourcePlanePoints[i], Planes[i].Texture } );

            m_pRecovery->Retain( Record, strReason, m_nBytes - strBody.size(), bComplete ? m_nBytes - m_strText.size() : m_nBytes, ( pOwner ? pOwner->Solids.size() : Members( iGroup ).size() ) + Records.size() );
            Records.push_back( std::move( Record ) );

            if ( !bComplete )
                throw;
        }

        m_strContext = strPrevious;
    }

    void Outputs( MapEntity_t &Entity, const Fields &Values )
    {
        if ( Values.size() == 1 && Values.front().first == "OnTrigger" &&
             ( Entity.strClassName == "trigger_once" || Entity.strClassName == "trigger_multiple" ) &&
             std::ranges::none_of( Entity.Properties, []( const auto &Pair )
                                   {
                                       return Pair.first == "target";
                                   } ) )
        {
            std::string strOutput( Values.front().second );
            std::replace( strOutput.begin(), strOutput.end(), char( 27 ), ',' );
            const auto iComma = strOutput.find( ',' );

            if ( iComma && iComma != std::string::npos && strOutput.front() != '!' && strOutput.substr( iComma ) == ",Toggle,,0,-1" )
            {
                Entity.Properties.emplace_back( "target", strOutput.substr( 0, iComma ) );
                ++m_Data.Warnings["Simple trigger outputs converted to target"];

                return;
            }
        }

        m_Data.Warnings["Unsupported Source outputs skipped"] += Values.size();
    }

    void Entity( bool bWorld, bool bHidden )
    {
        const auto iOffset = m_nBytes - m_strText.size();
        m_Data.CountObject();
        const auto Values = Properties();
        MapEntity_t Entity;
        Entity.strClassName = Field( Values, "classname" );
        m_strContext = ", " + Entity.strClassName;

        for ( const auto &[strKey, strValue] : Values )
            if ( strKey != "id" && strKey != "classname" && strKey != "mapversion" )
                Entity.Properties.emplace_back( strKey, strValue );

        Fields Settings;

        while ( !End() )
        {
            const auto strName = Block();

            if ( strName == "solid" )
                Solid( bWorld ? nullptr : &Entity, false );
            else if ( strName == "hidden" )
            {
                while ( !End() )
                {
                    if ( Block() != "solid" )
                        throw MapFileError_t{ "Expected a hidden solid." };

                    Solid( bWorld ? nullptr : &Entity, true );
                }
            }
            else if ( strName == "group" && bWorld )
                Group();
            else if ( strName == "editor" )
                Settings = Leaf();
            else if ( strName == "connections" && !bWorld )
                Outputs( Entity, Leaf() );
            else
                throw MapFileError_t{ "Unsupported object child: " + std::string( strName ) };
        }

        const auto iGroup = Editor( Entity.Header, Settings, bHidden );
        m_Data.EntityFields( Entity, bWorld, m_pRecovery, iOffset );

        if ( !bWorld )
            Members( iGroup ).push_back( { std::move( Entity ) } );

        m_strContext.clear();
    }

    void Cameras()
    {
        auto &Set = m_Data.Map.RMF->Cameras;

        if ( Set )
            throw MapFileError_t{ "Duplicate camera set." };

        auto &Data = Set.emplace();
        Data.flVersion = 0.2f;
        const auto iActive = Numeric<int>( Field( Properties(), "activecamera", "-1" ) );

        while ( !End() )
        {
            if ( Block() != "camera" || Data.Cameras.size() >= MAX_MAP_OBJECTS )
                throw MapFileError_t{ "Invalid camera list." };

            const auto Values = Leaf();
            auto strEye = Field( Values, "position" );
            auto strAim = Field( Values, "look" );
            Data.Cameras.push_back( { Vector( Enclosed( strEye, '[', ']' ) ), Vector( Enclosed( strAim, '[', ']' ) ) } );

            if ( !strEye.empty() || !strAim.empty() )
                throw MapFileError_t{ "Unexpected camera components." };
        }

        if ( iActive < -1 || iActive >= int( Data.Cameras.size() ) )
            throw MapFileError_t{ "Invalid active camera index." };

        Data.iActive = iActive;
    }

    static constexpr int HIDDEN_ID = std::numeric_limits<int>::max();
    bool m_bAssembled{};
    MapRecovery_t *m_pRecovery{};
    MapImport_t m_Data;
    std::string m_strContext;
    std::map<int, Group_t> m_Groups;
    std::set<int> m_Vis;
    std::set<int> m_UsedVis;
};

}

MapReadResult ReadVMF( string_view strBytes, std::vector<std::string> *pWarnings, MapRecovery_t *pRecovery )
{
    return CVMFReader( strBytes ).Read( pWarnings, pRecovery );
}

}
