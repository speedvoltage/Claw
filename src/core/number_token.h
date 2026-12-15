#pragma once

#include <charconv>
#include <cmath>
#include <optional>
#include <string_view>
#include <type_traits>

namespace pble
{
    template <typename Number>
    std::optional<Number> ParseFiniteNumber( std::string_view strToken )
    {
        if ( strToken.starts_with( '+' ) )
        {
            strToken.remove_prefix( 1 );

            if ( strToken.starts_with( '-' ) )
                return {};
        }

        if ( strToken.empty() )
            return {};

        Number Value{};
        const auto *pszEnd = strToken.data() + strToken.size();
        const auto Parsed = std::from_chars( strToken.data(), pszEnd, Value );

        if ( Parsed.ec != std::errc{} || Parsed.ptr != pszEnd )
            return {};

        if constexpr ( std::is_floating_point_v<Number> )
        {
            if ( !std::isfinite( Value ) )
                return {};
        }

        return Value;
    }
}
