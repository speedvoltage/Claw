#include "terrain_groups.h"
#include "core/terrain.h"

#include <algorithm>
#include <charconv>
#include <cmath>

namespace pble
{
    namespace
    {
        constexpr std::string_view KEY_PREFIX = "_projectw_terrain_v1_";
        constexpr std::string_view GRID_PREFIX = "_projectw_terrain_grid_";
        constexpr std::size_t CHUNK_SIZE = 224;
        constexpr std::size_t MAX_CHUNKS = 1 + ( 64 + 78 * ( 6 * MAX_TERRAIN_CELLS * MAX_TERRAIN_CELLS + 2 ) ) / CHUNK_SIZE;

        template <typename Number>
        bool ReadNumber( std::string_view &strText, Number &Value )
        {
            const auto strToken = strText.substr( 0, strText.find( ' ' ) );

            if ( strToken.empty() )
                return false;

            const auto [End, Error] = std::from_chars( strToken.data(), strToken.data() + strToken.size(), Value );

            if ( Error != std::errc{} || End != strToken.data() + strToken.size() )
                return false;

            strText.remove_prefix( strToken.size() );

            if ( !strText.empty() )
                strText.remove_prefix( 1 );

            return true;
        }

        std::string ChunkKey( std::size_t iFirst, std::size_t iPart )
        {
            return std::string( GRID_PREFIX ) + std::to_string( iFirst ) + "_" + std::to_string( iPart );
        }

        template <typename Objects, typename Visitor>
        void VisitGroups( Objects &ObjectsValue, std::size_t &nSolidCount, const Visitor &fnVisit, std::size_t iDepth = 0 )
        {
            for ( auto &Obj : ObjectsValue )
            {
                if ( std::holds_alternative<MapSolid_t>( Obj.Data ) )
                {
                    ++nSolidCount;
                }
                else if ( auto *pGroup = std::get_if<MapGroup_t>( &Obj.Data ); pGroup && iDepth < MAX_MAP_GROUP_DEPTH )
                {
                    const auto iFirst = nSolidCount;
                    VisitGroups( pGroup->Objects, nSolidCount, fnVisit, iDepth + 1 );

                    if ( !pGroup->Objects.empty() && std::ranges::all_of( pGroup->Objects, []( const MapObject_t &Child )
                                                                          {
                                                                              return std::holds_alternative<MapSolid_t>( Child.Data );
                                                                          } ) )
                        fnVisit( *pGroup, iFirst, nSolidCount - iFirst );
                }
            }
        }
    }

    TerrainGroupRanges GetTerrainGroupRanges( const MapFile_t &Map )
    {
        TerrainGroupRanges Ranges;
        std::size_t iNext{};
        VisitGroups( Map.Objects, iNext, [&]( const MapGroup_t &Group, std::size_t iFirst, std::size_t nCount )
                     {
                         if ( Group.iTerrainCells > 0 && Group.iTerrainCells <= MAX_TERRAIN_CELLS )
                             Ranges.emplace( iFirst, TerrainGroupRange_t{ nCount, Group.iTerrainCells, Group.TerrainLayout, Group.TerrainSurface } );
                     } );

        return Ranges;
    }

    std::string TerrainRangeText( std::size_t iFirst, const TerrainGroupRange_t &Range )
    {
        auto strText = std::to_string( iFirst ) + " " + std::to_string( Range.nCount ) + " " + std::to_string( Range.iCells );
        const auto fnAppend = [&]( double dblCoordinate )
        {
            std::array<char, 32> Digits{};
            const auto ResultValue = std::to_chars( Digits.data(), Digits.data() + Digits.size(), dblCoordinate, std::chars_format::general );
            strText.push_back( ' ' );
            strText.append( Digits.data(), ResultValue.ptr );
        };

        for ( const Vec2_t vecUV : Range.Layout )
        {
            fnAppend( vecUV.dblX );
            fnAppend( vecUV.dblY );
        }

        for ( const Vec3 vecP : Range.Surface )
        {
            fnAppend( vecP.dblX );
            fnAppend( vecP.dblY );
            fnAppend( vecP.dblZ );
        }

        return strText;
    }

    bool ReadTerrainRange( TerrainGroupRanges &Ranges, std::string_view strText, bool bShell )
    {
        unsigned iFirst{};
        unsigned nCount{};
        unsigned iCells{};

        if ( !ReadNumber( strText, iFirst ) || !ReadNumber( strText, nCount ) || !ReadNumber( strText, iCells ) ||
             !iCells || iCells > MAX_TERRAIN_CELLS || !nCount || nCount > ( bShell ? 12 * iCells : 2U ) * iCells * iCells ||
             iFirst >= MAX_MAP_OBJECTS || nCount > MAX_MAP_OBJECTS - iFirst )
            return false;

        TerrainGroupRange_t Range{ nCount, static_cast<int>( iCells ) };
        const auto fnCoordinate = [&]( double &dblValue )
        {
            return ReadNumber( strText, dblValue ) && std::isfinite( dblValue ) && dblValue >= 0 && dblValue <= 1;
        };

        if ( bShell )
        {
            for ( unsigned iLoopIndex = 0; iLoopIndex < 6 * iCells * iCells + 2; ++iLoopIndex )
            {
                Vec3 vecP;

                if ( !fnCoordinate( vecP.dblX ) || !fnCoordinate( vecP.dblY ) || !fnCoordinate( vecP.dblZ ) )
                    return false;

                Range.Surface.push_back( vecP );
            }
        }
        else if ( !strText.empty() )
        {
            const auto iNodes = ( iCells + 1 ) * ( iCells + 1 );

            for ( unsigned iLoopIndex = 0; iLoopIndex < iNodes; ++iLoopIndex )
            {
                Vec2_t vecUV;

                if ( !fnCoordinate( vecUV.dblX ) || !fnCoordinate( vecUV.dblY ) )
                    return false;

                Range.Layout.push_back( vecUV );
            }
        }

        return strText.empty() && Ranges.emplace( iFirst, std::move( Range ) ).second;
    }

    void GroupTerrainMapSolids( MapFile_t &Map, const TerrainGroupRanges &Ranges )
    {
        if ( Ranges.empty() )
            return;

        std::vector<MapObject_t> ObjectsValue;
        ObjectsValue.reserve( Map.Objects.size() );

        for ( std::size_t iLoopIndex = 0; iLoopIndex < Map.Objects.size(); )
        {
            const auto It = Ranges.find( iLoopIndex );

            if ( It == Ranges.end() || It->second.nCount > Map.Objects.size() - iLoopIndex )
            {
                ObjectsValue.push_back( std::move( Map.Objects[iLoopIndex++] ) );

                continue;
            }

            MapGroup_t Group{ MapObjectHeader_t::ForNewGroup( iLoopIndex + 1 ), {}, {}, It->second.iCells, It->second.Layout, It->second.Surface };
            const auto iEnd = iLoopIndex + It->second.nCount;

            while ( iLoopIndex < iEnd )
            {
                std::get<MapSolid_t>( Map.Objects[iLoopIndex].Data ).Header.Color = Group.Header.Color;
                Group.Objects.push_back( std::move( Map.Objects[iLoopIndex++] ) );
            }

            ObjectsValue.push_back( { std::move( Group ) } );
        }

        Map.Objects = std::move( ObjectsValue );
    }

    MapProperties TerrainWorldProperties( const MapFile_t &Map )
    {
        auto Properties = Map.WorldProperties;

        for ( const auto &[iFirst, Range] : GetTerrainGroupRanges( Map ) )
        {
            const auto strKey = std::string( KEY_PREFIX ) + std::to_string( iFirst );
            const auto strText = TerrainRangeText( iFirst, Range );

            if ( Range.Layout.empty() && Range.Surface.empty() )
            {
                Properties.emplace_back( strKey, "PW1 " + strText );
            }
            else
            {
                const auto iChunks = ( strText.size() + CHUNK_SIZE - 1 ) / CHUNK_SIZE;
                Properties.emplace_back( strKey, ( Range.Surface.empty() ? "PW2 " : "PW3 " ) + std::to_string( iChunks ) );

                for ( std::size_t iPart = 0; iPart < iChunks; ++iPart )
                    Properties.emplace_back( ChunkKey( iFirst, iPart ), "XY2 " + strText.substr( iPart * CHUNK_SIZE, CHUNK_SIZE ) );
            }
        }

        return Properties;
    }

    void ReadTerrainWorldProperties( MapFile_t &Map )
    {
        struct Marker_t
        {
            TerrainGroupRange_t Range;
            std::vector<std::size_t> Properties;
        };

        std::map<std::string_view, std::size_t> Chunks;

        for ( std::size_t iLoopIndex = 0; iLoopIndex < Map.WorldProperties.size(); ++iLoopIndex )
            if ( Map.WorldProperties[iLoopIndex].first.starts_with( GRID_PREFIX ) && Map.WorldProperties[iLoopIndex].second.starts_with( "XY2 " ) )
                Chunks.insert_or_assign( Map.WorldProperties[iLoopIndex].first, iLoopIndex );

        std::map<std::size_t, Marker_t> Markers;

        for ( std::size_t iLoopIndex = 0; iLoopIndex < Map.WorldProperties.size(); ++iLoopIndex )
        {
            const auto &[strKey, strValue] = Map.WorldProperties[iLoopIndex];

            if ( !strKey.starts_with( KEY_PREFIX ) )
                continue;

            auto strSuffix = std::string_view( strKey ).substr( KEY_PREFIX.size() );
            std::size_t iFirst{};

            if ( !ReadNumber( strSuffix, iFirst ) || !strSuffix.empty() || strKey != std::string( KEY_PREFIX ) + std::to_string( iFirst ) )
                continue;

            std::vector<std::size_t> IndicesValue{ iLoopIndex };
            std::string strJoined;
            auto strText = std::string_view( strValue );
            const bool bShell = strText.starts_with( "PW3 " );

            if ( strText.starts_with( "PW1 " ) )
            {
                strText.remove_prefix( 4 );
            }
            else if ( strText.starts_with( "PW2 " ) || bShell )
            {
                strText.remove_prefix( 4 );
                std::size_t nCount{};

                if ( !ReadNumber( strText, nCount ) || !strText.empty() || !nCount || nCount > MAX_CHUNKS )
                    continue;

                for ( std::size_t iPart = 0; iPart < nCount; ++iPart )
                {
                    const auto Found = Chunks.find( ChunkKey( iFirst, iPart ) );

                    if ( Found == Chunks.end() )
                        break;

                    const auto &strChunk = Map.WorldProperties[Found->second].second;

                    if ( strChunk.size() > CHUNK_SIZE + 4 )
                        break;

                    strJoined.append( strChunk, 4 );
                    IndicesValue.push_back( Found->second );
                }

                if ( IndicesValue.size() != nCount + 1 )
                    continue;

                strText = strJoined;
            }
            else
            {
                continue;
            }

            TerrainGroupRanges Parsed;

            if ( ReadTerrainRange( Parsed, strText, bShell ) && Parsed.contains( iFirst ) &&
                 ( bShell || Parsed.at( iFirst ).Layout.empty() == ( IndicesValue.size() == 1 ) ) )
                Markers.insert_or_assign( iFirst, Marker_t{ std::move( Parsed.at( iFirst ) ), std::move( IndicesValue ) } );
        }

        if ( Markers.empty() )
            return;

        std::vector<bool> Used( Map.WorldProperties.size() );
        std::size_t iNext{};
        VisitGroups( Map.Objects, iNext, [&]( MapGroup_t &Group, std::size_t iFirst, std::size_t nCount )
                     {
                         const auto Found = Markers.find( iFirst );

                         if ( Found != Markers.end() && Found->second.Range.nCount == nCount )
                         {
                             Group.iTerrainCells = Found->second.Range.iCells;
                             Group.TerrainLayout = Found->second.Range.Layout;
                             Group.TerrainSurface = Found->second.Range.Surface;

                             for ( auto iIndex : Found->second.Properties )
                                 Used[iIndex] = true;
                         }
                     } );

        std::size_t iLoopIndex{};
        std::erase_if( Map.WorldProperties, [&]( const auto & )
                       {
                           return Used[iLoopIndex++];
                       } );
    }
}
