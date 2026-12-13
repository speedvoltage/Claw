#pragma once

#include "document.h"

#include <functional>
#include <set>
#include <string_view>

namespace pble
{
    enum class EntityLinkRole
    {
        None,
        Name,
        Target
    };
    using EntityLinkSchema = std::function<EntityLinkRole( const MapEntity_t &, std::string_view )>;

    std::string FoldedEntityName( std::string_view strText );
    std::string_view EntityProperty( const MapEntity_t &Entity, std::string_view strKey );
    void AssignEntityProperty( MapEntity_t &Entity, std::string_view strKey, std::string strValue );
    EntityLinkRole GetEntityLinkRole( const MapEntity_t &Entity, std::string_view strKey, const EntityLinkSchema &fnSchema = {} );
    std::string_view PathLinkKey( const MapEntity_t &Entity );
    std::set<std::string> ReservedEntityNames( const CDocument &Document, const EntityLinkSchema &fnSchema = {} );

    class CEntityNameAllocator
    {
    public:
        explicit CEntityNameAllocator( std::set<std::string> Reserved )
            : m_Reserved( std::move( Reserved ) )
        {
        }

        std::string Next( std::string strBase );

    private:
        std::set<std::string> m_Reserved;
        std::map<std::string, std::string> m_OccupiedSuffixes;
    };
}
