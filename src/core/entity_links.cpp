#include "entity_links.h"

#include "map_path_camera.h"

#include <algorithm>
#include <string>
#include <string_view>

namespace claw
{

using std::string;
using std::string_view;

namespace
{

char Lower( char iC )
{
    return iC >= 'A' && iC <= 'Z' ? static_cast<char>( iC + 'a' - 'A' ) : iC;
}

bool Same( string_view strA, string_view strB )
{
    return std::ranges::equal( strA, strB, []( char iLeft, char iRight )
                               {
                                   return Lower( iLeft ) == Lower( iRight );
                               } );
}

}

string FoldedEntityName( string_view strText )
{
    string strResult( strText );
    std::ranges::transform( strResult, strResult.begin(), Lower );

    return strResult;
}

string_view EntityProperty( const MapEntity_t &Entity, string_view strKey )
{
    for ( auto It = Entity.Properties.rbegin(); It != Entity.Properties.rend(); ++It )
        if ( Same( It->first, strKey ) )
            return It->second;

    return {};
}

void AssignEntityProperty( MapEntity_t &Entity, string_view strKey, string strValue )
{
    bool bFound = false;

    for ( auto &[strName, strOld] : Entity.Properties )
        if ( Same( strName, strKey ) )
        {
            strOld = strValue;
            bFound = true;
        }

    if ( !bFound )
        Entity.Properties.emplace_back( strKey, std::move( strValue ) );
}

EntityLinkRole GetEntityLinkRole( const MapEntity_t &Entity, string_view strKey, const EntityLinkSchema &fnSchema )
{
    if ( Same( strKey, "targetname" ) )
        return EntityLinkRole::Name;

    if ( Same( strKey, "target" ) || Same( strKey, "killtarget" ) || Same( strKey, "master" ) )
        return EntityLinkRole::Target;

    if ( ( Same( Entity.strClassName, "env_beam" ) && ( Same( strKey, "LightningStart" ) || Same( strKey, "LightningEnd" ) ) ) ||
         ( Same( Entity.strClassName, "env_laser" ) && Same( strKey, "LaserTarget" ) ) )
        return EntityLinkRole::Target;

    if ( Same( Entity.strClassName, "path_track" ) && Same( strKey, "altpath" ) )
        return EntityLinkRole::Target;

    if ( Same( strKey, "NextKey" ) && PathLinkKey( Entity ) == "NextKey" )
        return EntityLinkRole::Target;

    return fnSchema ? fnSchema( Entity, strKey ) : EntityLinkRole::None;
}

string_view PathLinkKey( const MapEntity_t &Entity, bool bPath )
{
    if ( Same( Entity.strClassName, "path_corner" ) || Same( Entity.strClassName, "path_track" ) ||
         Same( Entity.strClassName, "env_rope" ) || Same( Entity.strClassName, "rope_segment" ) )
        return "target";

    if ( Same( Entity.strClassName, "move_rope" ) || Same( Entity.strClassName, "keyframe_rope" ) )
        return "NextKey";

    if ( bPath && Entity.IsPoint() )
        return "target";

    return {};
}

std::set<string> ReservedEntityNames( const CDocument &Document, const EntityLinkSchema &fnSchema )
{
    std::set<string> Names;
    const auto &Map = Document.Metadata();
    std::vector<const MapEntity_t *> Ordinary;

    for ( const auto &[ID, pEntity] : Document.Entities() )
    {
        Ordinary.push_back( pEntity );

        for ( const auto &[strKey, strValue] : pEntity->Properties )
            if ( !strValue.empty() && GetEntityLinkRole( *pEntity, strKey, fnSchema ) == EntityLinkRole::Name )
                Names.insert( FoldedEntityName( strValue ) );
    }

    for ( const auto &[strKey, strValue] : Map.WorldProperties )
        if ( Same( strKey, "targetname" ) )
            Names.insert( FoldedEntityName( strValue ) );

    if ( Map.RMF && !Map.RMF->Paths.empty() )
    {
        const auto Assigned = MapPathNodeNames( Map.RMF->Paths, Ordinary, Map.WorldProperties );

        if ( const auto *pNodes = std::get_if<std::vector<string>>( &Assigned ) )
            for ( const auto &strName : *pNodes )
                Names.insert( FoldedEntityName( strName ) );
    }

    return Names;
}

std::optional<string_view> ManagerTargetName( const MapEntity_t &Entity, string_view strKey )
{
    if ( FoldedEntityName( Entity.strClassName ) != "multi_manager" )
        return {};

    const auto strTarget = strKey.substr( 0, strKey.find( '#' ) );

    if ( strTarget.empty() )
        return {};

    const auto strField = FoldedEntityName( strKey );
    static const std::set<string> Reserved{ "classname", "origin", "angles", "angle", "targetname", "target",
                                            "master", "killtarget", "wait", "spawnflags", "model", "rendercolor", "renderamt", "renderfx", "rendermode",
                                            "message", "health", "speed", "skin", "body", "frame", "scale", "framerate", "effects", "delay", "globalname" };

    if ( Reserved.contains( strField ) )
        return {};

    return strTarget;
}

const char *EntityNameError( string_view strText )
{
    if ( strText.find( '"' ) != string_view::npos )
        return "Entity names cannot contain double quotation marks (\").";

    for ( const unsigned char iCharacter : strText )
        if ( ( iCharacter < 32 && iCharacter != '\t' ) || iCharacter == 127 )
            return "Entity names cannot contain line breaks or unsupported control characters.";

    return nullptr;
}

string EntityPropertyError( const MapEntity_t &Entity, string_view strKey, string_view strValue,
                            const EntityLinkSchema &fnSchema, const ManagerKeyResolver &fnManagerKey )
{
    if ( const auto *pszError = EntityNameError( strValue ); pszError && GetEntityLinkRole( Entity, strKey, fnSchema ) != EntityLinkRole::None )
        return string( strKey ) + " - " + pszError;

    if ( const auto *pszError = EntityNameError( strKey ); pszError && ( fnManagerKey ? fnManagerKey( Entity, strKey ) : ManagerTargetName( Entity, strKey ) ) )
        return string( "multi_manager target - " ) + pszError;

    return {};
}

string ChangedNameError( const MapEntity_t &Entity, const MapEntity_t *pPrevious,
                         const EntityLinkSchema &fnSchema, const ManagerKeyResolver &fnManagerKey )
{
    std::map<std::pair<string, string>, std::size_t> Existing;
    bool bIndexed = false;

    for ( const auto &Property : Entity.Properties )
    {
        const auto strError = EntityPropertyError( Entity, Property.first, Property.second, fnSchema, fnManagerKey );

        if ( strError.empty() )
            continue;

        // Peter: I count repeated fields so an unchanged legacy value can
        // stay on its original entity without allowing a second copy.
        if ( pPrevious && pPrevious->strClassName == Entity.strClassName )
        {
            if ( !bIndexed )
            {
                for ( const auto &Old : pPrevious->Properties )
                    ++Existing[Old];

                bIndexed = true;
            }

            auto &nRemaining = Existing[Property];

            if ( nRemaining )
            {
                --nRemaining;
                continue;
            }
        }

        return Entity.strClassName + " - " + strError;
    }

    return {};
}

string PathNameError( const MapPath_t &Path, const MapPath_t *pPrevious, const EntityLinkSchema &fnSchema )
{
    if ( const auto *pszError = EntityNameError( Path.strName ); pszError && ( !pPrevious || Path.strName != pPrevious->strName ) )
        return string( "Path name - " ) + pszError;

    for ( std::size_t iNode = 0; iNode < Path.Nodes.size(); ++iNode )
    {
        const auto &Node = Path.Nodes[iNode];
        const auto *pOld = pPrevious && iNode < pPrevious->Nodes.size() ? &pPrevious->Nodes[iNode] : nullptr;

        if ( const auto *pszError = EntityNameError( Node.strNameOverride ); pszError && ( !pOld || Node.strNameOverride != pOld->strNameOverride ) )
            return string( "Path node " ) + std::to_string( iNode + 1 ) + " - " + pszError;

        MapEntity_t Entity;
        Entity.strClassName = Path.strClassName;
        Entity.Properties = Node.Properties;
        MapEntity_t Old;

        if ( pOld )
        {
            Old.strClassName = pPrevious->strClassName;
            Old.Properties = pOld->Properties;
        }

        if ( auto strError = ChangedNameError( Entity, pOld ? &Old : nullptr, fnSchema ); !strError.empty() )
            return "Path node " + std::to_string( iNode + 1 ) + " - " + strError;
    }

    return {};
}

bool IsLiteralEntityName( string_view strName )
{
    return !strName.empty() && strName.find_first_of( "!*$@" ) != 0 && !EntityNameError( strName );
}

void ReserveEntityLinks( std::set<string> &Names, const MapEntity_t &Entity, const EntityLinkSchema &fnSchema, const ManagerKeyResolver &fnManagerKey )
{
    for ( const auto &[strKey, strValue] : Entity.Properties )
    {
        if ( !strValue.empty() && GetEntityLinkRole( Entity, strKey, fnSchema ) != EntityLinkRole::None )
            Names.insert( FoldedEntityName( strValue ) );

        if ( const auto Target = fnManagerKey ? fnManagerKey( Entity, strKey ) : ManagerTargetName( Entity, strKey ) )
            Names.insert( FoldedEntityName( *Target ) );
    }
}

std::set<string> ReservedLinkNames( const CDocument &Document, const EntityLinkSchema &fnSchema, const ManagerKeyResolver &fnManagerKey )
{
    auto Names = ReservedEntityNames( Document, fnSchema );

    for ( const auto &[ID, pEntity] : Document.Entities() )
        ReserveEntityLinks( Names, *pEntity, fnSchema, fnManagerKey );

    const auto &Map = Document.Metadata();

    if ( Map.RMF )
    {
        for ( const auto &Path : Map.RMF->Paths )
        {
            MapEntity_t Entity;
            Entity.strClassName = Path.strClassName;

            for ( const auto &Node : Path.Nodes )
            {
                Entity.Properties = Node.Properties;
                ReserveEntityLinks( Names, Entity, fnSchema, fnManagerKey );
            }
        }
    }

    return Names;
}

string CEntityNameAllocator::Next( string strBase )
{
    if ( EntityNameError( strBase ) )
        return {};

    const auto iLast = strBase.find_last_not_of( "0123456789" );
    const auto iDigits = iLast == string::npos ? 0 : iLast + 1;
    auto strSuffix = strBase.substr( iDigits );
    strBase.resize( iDigits );
    std::vector<string> Occupied;
    const auto fnIncrement = [&]
    {
        auto iDigit = strSuffix.size();

        while ( iDigit && strSuffix[iDigit - 1] == '9' )
            strSuffix[--iDigit] = '0';

        if ( iDigit )
            ++strSuffix[iDigit - 1];
        else
            strSuffix.insert( strSuffix.begin(), '1' );
    };

    fnIncrement();

    for ( ;; )
    {
        auto strCandidate = FoldedEntityName( strBase + strSuffix );

        if ( m_Reserved.insert( strCandidate ).second )
            break;

        const auto Found = m_OccupiedSuffixes.find( strCandidate );
        Occupied.push_back( std::move( strCandidate ) );

        if ( Found != m_OccupiedSuffixes.end() )
            strSuffix = Found->second;
        else
            fnIncrement();
    }

    for ( auto &strName : Occupied )
        m_OccupiedSuffixes.insert_or_assign( std::move( strName ), strSuffix );

    return strBase + strSuffix;
}

}
