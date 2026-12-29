#pragma once

#include "map_import.h"
#include "core/number_token.h"

#include <algorithm>

namespace claw
{

class CMapBlockReader
{
protected:
    explicit CMapBlockReader( std::string_view strBytes )
        : m_strText( strBytes ), m_nBytes( strBytes.size() )
    {
    }

    // Peter: Sledge writes properties first, followed by typed children. Keep only the current block's fields.
    // https://github.com/LogicAndTrick/sledge/blob/90a9fdab/Sledge.Common/Transport/SerialisedObjectFormatter.cs
    using Fields = std::vector<std::pair<std::string_view, std::string_view>>;

    static std::string_view Field( const Fields &Values, std::string_view strName, std::string_view strFallback = {} )
    {
        for ( const auto &[strKey, strValue] : Values )
            if ( strName == strKey )
                return strValue;

        return strFallback;
    }

    template <typename Number>
    static Number Numeric( std::string_view strValue )
    {
        const auto Parsed = ParseFiniteNumber<Number>( strValue );

        if ( !Parsed )
            throw MapFileError_t{ "Invalid or missing finite number." };

        return *Parsed;
    }

    static Vec3 Vector( std::string_view strValue )
    {
        Vec3 vecPoint;

        for ( auto pAxis : { &vecPoint.dblX, &vecPoint.dblY, &vecPoint.dblZ } )
        {
            const auto iStart = strValue.find_first_not_of( " \t" );

            if ( iStart == std::string_view::npos )
                throw MapFileError_t{ "Expected three vector coordinates." };

            strValue.remove_prefix( iStart );
            const auto strNumber = strValue.substr( 0, strValue.find_first_of( " \t" ) );
            *pAxis = Numeric<double>( strNumber );
            strValue.remove_prefix( strNumber.size() );
        }

        if ( strValue.find_first_not_of( " \t" ) != std::string_view::npos )
            throw MapFileError_t{ "Unexpected extra vector components." };

        return vecPoint;
    }

    static MapColor Color( std::string_view strValue )
    {
        const auto vecColor = Vector( strValue );

        for ( auto dblValue : { vecColor.dblX, vecColor.dblY, vecColor.dblZ } )
            if ( dblValue < 0 || dblValue > 255 || dblValue != int( dblValue ) )
                throw MapFileError_t{ "Invalid RGB color." };

        return { std::uint8_t( vecColor.dblX ), std::uint8_t( vecColor.dblY ), std::uint8_t( vecColor.dblZ ) };
    }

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

    std::string_view Block()
    {
        Space();
        const auto strName = m_strText.substr( 0, m_strText.find_first_of( "{}\" \t\r\n/" ) );

        if ( strName.empty() || strName.size() > 256 || strName.find( '\0' ) != std::string_view::npos )
            throw MapFileError_t{ "Expected a block name or closing brace." };

        if ( !ValidMapUTF8( strName ) )
            throw MapFileError_t{ "Invalid UTF-8 block name." };

        Advance( strName.size() );
        Space();

        if ( !m_strText.starts_with( '{' ) )
            throw MapFileError_t{ "Expected opening brace after block name." };

        Advance( 1 );

        if ( strName.find( "Displacement" ) != std::string_view::npos || strName == "Patch" || strName == "Mesh" || strName == "Terrain" )
            throw MapFileError_t{ "Unsupported geometry: " + std::string( strName ) };

        return strName;
    }

    std::string_view Quoted()
    {
        if ( !m_strText.starts_with( '"' ) )
            throw MapFileError_t{ "Expected a quoted value." };

        Advance( 1 );
        const auto n = m_strText.find_first_of( "\"\r\n\0", 0, 4 );

        if ( n == std::string_view::npos || m_strText[n] != '"' )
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

    bool ResumeBlock( std::string_view strBody, std::size_t iLine )
    {
        const auto Size = BlockExtent( strBody );

        if ( !Size || *Size < strBody.size() - m_strText.size() )
            return false;

        m_strText = strBody;
        const auto strSkipped = strBody.substr( 0, *Size );
        m_iLine = iLine + std::ranges::count( strSkipped, '\n' );
        m_iColumn = *Size - strSkipped.rfind( '\n' );
        m_strText.remove_prefix( *Size );

        return true;
    }

    std::string_view m_strText;
    std::size_t m_nBytes;
    std::size_t m_iLine = 1;
    std::size_t m_iColumn = 1;
};

}
