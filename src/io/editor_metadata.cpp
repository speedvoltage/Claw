#include "editor_metadata.h"

#include <algorithm>
#include <charconv>
#include <map>
#include <set>
#include <string_view>

namespace claw
{
    namespace
    {
        constexpr std::array<std::uint8_t, 3> MEMBERSHIP_TAG{ 'P', 'W', 1 };
        constexpr std::string_view MEMBERSHIP_PREFIX = "Project-W membership ";
        constexpr std::string_view COMMENT_KEY = "_pble_editor_comments";
        constexpr std::string_view COMMENT_TAG = "PBL\1";
        static_assert( MAX_ENTITY_COMMENT_BYTES + COMMENT_TAG.size() <= 254 );

        constexpr std::string_view PALETTE_KEY = "_projectw_editor_palette";

        template <typename Objects, typename F>
        void ObjectHeaders( Objects &ObjectsValue, const F &fnVisit )
        {
            for ( auto &Object : ObjectsValue )
            {
                std::visit( [&]( auto &Item )
                            {
                                fnVisit( Item.Header );
                            },
                            Object.Data );

                if ( auto pEntity = std::get_if<MapEntity_t>( &Object.Data ) )
                {
                    for ( auto &Solid : pEntity->Solids )
                        fnVisit( Solid.Header );
                }
                else if ( auto pGroup = std::get_if<MapGroup_t>( &Object.Data ) )
                {
                    ObjectHeaders( pGroup->Objects, fnVisit );
                }
            }
        }

        template <typename Map, typename F>
        void Headers( Map &MapValue, const F &fnVisit )
        {
            fnVisit( MapValue.WorldHeader );
            ObjectHeaders( MapValue.Objects, fnVisit );
        }
    }

    // Peter: RMF and recovery keep editor notes in a tagged trailing record, outside the live keyvalues.
    MapProperties PropertiesWithComments( const MapEntity_t &Entity )
    {
        auto Values = Entity.Properties;
        Values.emplace_back( COMMENT_KEY, std::string( COMMENT_TAG ) + Entity.strEditorComments );

        return Values;
    }

    void ReadEntityComments( MapEntity_t &Entity )
    {
        if ( Entity.Properties.empty() )
            return;

        const auto &[strKey, strValue] = Entity.Properties.back();

        if ( strKey != COMMENT_KEY || !strValue.starts_with( COMMENT_TAG ) )
            return;

        Entity.strEditorComments = strValue.substr( COMMENT_TAG.size() );
        Entity.Properties.pop_back();
    }

    std::string EncodePalette( const std::vector<MapColor> &Colors )
    {
        constexpr char HEX[] = "0123456789ABCDEF";
        std::string strResult = "1";

        for ( const auto &Color : Colors )
        {
            strResult += ' ';

            for ( const auto iChannel : Color )
            {
                strResult += HEX[iChannel >> 4];
                strResult += HEX[iChannel & 15];
            }
        }

        return strResult;
    }

    std::optional<std::vector<MapColor>> DecodePalette( std::string_view strValue )
    {
        if ( !strValue.starts_with( "1 " ) || ( strValue.size() - 1 ) % 7 || strValue.size() > 1 + 24 * 7 )
            return {};

        std::vector<MapColor> Colors;

        for ( std::size_t iOffset = 1; iOffset < strValue.size(); iOffset += 7 )
        {
            if ( strValue[iOffset] != ' ' )
                return {};

            MapColor Color{};

            for ( std::size_t iChannel = 0; iChannel < 3; ++iChannel )
            {
                const char *pszStart = strValue.data() + iOffset + 1 + 2 * iChannel;
                const auto [pszEnd, Error] = std::from_chars( pszStart, pszStart + 2, Color[iChannel], 16 );

                if ( Error != std::errc{} || pszEnd != pszStart + 2 )
                    return {};
            }

            Colors.push_back( Color );
        }

        return Colors;
    }

    std::optional<MapFile_t> EncodeEditorMetadata( const MapFile_t &SourceValue )
    {
        bool bRequired = SourceValue.RMF && !SourceValue.RMF->ColorPalette.empty();
        Headers( SourceValue, [&]( const auto &Header )
                 {
                     bRequired |= !Header.AdditionalVISGroups.empty();
                 } );

        if ( !bRequired )
            return {};

        auto Encoded = SourceValue;

        if ( !Encoded.RMF )
            Encoded.RMF.emplace();

        auto &Data = *Encoded.RMF;

        if ( !Data.ColorPalette.empty() )
            Encoded.WorldProperties.emplace_back( PALETTE_KEY, EncodePalette( Data.ColorPalette ) );

        std::map<std::int32_t, bool> Visibility;

        for ( const auto &Group : Data.VISGroupsValue )
            Visibility[Group.iID] = Group.bVisible;

        std::set<std::int32_t> Occupied;
        Headers( Encoded, [&]( const auto &Header )
                 {
                     Occupied.insert( Header.iVISGroupID );
                     Occupied.insert( Header.AdditionalVISGroups.begin(), Header.AdditionalVISGroups.end() );
                 } );

        std::int32_t iNext = 1;
        std::map<std::pair<std::int32_t, std::int32_t>, std::int32_t> Combinations;
        Headers( Encoded, [&]( auto &Header )
                 {
                     for ( const auto Extra : Header.AdditionalVISGroups )
                     {
                         const auto Pair = std::pair{ Header.iVISGroupID, Extra };
                         auto [Entry, Added] = Combinations.try_emplace( Pair, 0 );

                         if ( Added )
                         {
                             while ( Occupied.contains( iNext ) || Visibility.contains( iNext ) )
                                 ++iNext;

                             Entry->second = iNext++;
                             const bool bShown = ( !Visibility.contains( Pair.first ) || Visibility[Pair.first] ) &&
                                                 ( !Visibility.contains( Extra ) || Visibility[Extra] );
                             Visibility[Entry->second] = bShown;
                             auto Name = std::string( MEMBERSHIP_PREFIX ) + std::to_string( Pair.first ) + " " + std::to_string( Extra );
                             Data.VISGroupsValue.push_back( { std::move( Name ), { Header.Color[0], Header.Color[1], Header.Color[2], 255 }, Entry->second, bShown, MEMBERSHIP_TAG } );
                         }

                         Header.iVISGroupID = Entry->second;
                     }

                     Header.AdditionalVISGroups.clear();
                 } );

        return Encoded;
    }

    void DecodeEditorMetadata( MapFile_t &MapValue )
    {
        if ( !MapValue.RMF )
            return;

        for ( auto It = MapValue.WorldProperties.end(); It != MapValue.WorldProperties.begin(); )
        {
            --It;

            if ( It->first == PALETTE_KEY )
            {
                if ( auto PaletteValue = DecodePalette( It->second ) )
                {
                    MapValue.RMF->ColorPalette = std::move( *PaletteValue );
                    MapValue.WorldProperties.erase( It );

                    break;
                }
            }
        }

        std::map<std::int32_t, std::pair<std::int32_t, std::int32_t>> Combinations;

        for ( const auto &Group : MapValue.RMF->VISGroupsValue )
        {
            if ( Group.Reserved != MEMBERSHIP_TAG || !Group.strName.starts_with( MEMBERSHIP_PREFIX ) )
                continue;

            const char *pszEnd = Group.strName.data() + Group.strName.size();
            std::int32_t iPrimary{};
            std::int32_t iExtra{};
            const auto First = std::from_chars( Group.strName.data() + MEMBERSHIP_PREFIX.size(), pszEnd, iPrimary );

            if ( First.ec != std::errc{} || First.ptr == pszEnd || *First.ptr != ' ' )
                continue;

            const auto Second = std::from_chars( First.ptr + 1, pszEnd, iExtra );

            if ( Second.ec == std::errc{} && Second.ptr == pszEnd && iExtra != 0 && iPrimary != Group.iID )
                Combinations.emplace( Group.iID, std::pair{ iPrimary, iExtra } );
        }

        if ( Combinations.empty() )
            return;

        std::set<std::int32_t> Decoded;
        Headers( MapValue, [&]( auto &Header )
                 {
                     if ( !Combinations.contains( Header.iVISGroupID ) )
                         return;

                     std::set<std::int32_t> Chain;
                     std::vector<std::int32_t> Extras;
                     auto ID = Header.iVISGroupID;

                     for ( auto It = Combinations.find( ID ); It != Combinations.end(); It = Combinations.find( ID ) )
                     {
                         if ( !Chain.insert( ID ).second )
                             return;

                         Extras.push_back( It->second.second );
                         ID = It->second.first;
                     }

                     Decoded.insert( Chain.begin(), Chain.end() );
                     std::ranges::reverse( Extras );
                     Header.iVISGroupID = ID;
                     Header.AdditionalVISGroups = std::move( Extras );
                 } );

        std::erase_if( MapValue.RMF->VISGroupsValue, [&]( const auto &Group )
                       {
                           return Decoded.contains( Group.iID );
                       } );
    }
}
