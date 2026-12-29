#pragma once

#include "map_metadata.h"

#include <functional>
#include <string_view>

namespace claw
{

enum class EntityLinkRole
{
    None,
    Name,
    Target
};

using EntityLinkSchema = std::function<EntityLinkRole( const MapEntity_t &, std::string_view )>;
using PathKeyResolver = std::function<std::string_view( const MapEntity_t & )>;
using ManagerKeyResolver = std::function<std::optional<std::string_view>( const MapEntity_t &, std::string_view )>;

const char *EntityNameError( std::string_view strText );
std::string PathNameError( const MapPath_t &Path, const MapPath_t *pPrevious, const EntityLinkSchema &fnSchema = {} );
std::string EntityPropertyError( const MapEntity_t &Entity, std::string_view strKey, std::string_view strValue,
                                 const EntityLinkSchema &fnSchema = {}, const ManagerKeyResolver &fnManagerKey = {} );
std::string ChangedNameError( const MapEntity_t &Entity, const MapEntity_t *pPrevious,
                              const EntityLinkSchema &fnSchema = {}, const ManagerKeyResolver &fnManagerKey = {} );

}
