#include "dxf.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <limits>

namespace pble
{
    namespace
    {
        constexpr std::string_view HEADER = "0\nSECTION\n2\nHEADER\n9\n$ACADVER\n1\nAC1008\n";
        constexpr std::string_view ENTITIES_SECTION = "0\nENDSEC\n0\nSECTION\n2\nENTITIES\n";
        constexpr std::string_view FOOTER = "0\nENDSEC\n0\nEOF\n";
        constexpr std::string_view ZERO_POINT = "10\n0\n20\n0\n30\n0\n";
        constexpr std::size_t MAX_POLYFACE_COUNT = std::numeric_limits<std::int16_t>::max();

        class CDxfWriter
        {
        public:
            MapWriteResult Write( const MapFile_t &Snapshot, Bounds_t DrawingBounds )
            {
                if ( !AppendHeaderBounds( DrawingBounds ) || !AppendObjects( Snapshot.Objects, 0 ) )
                    return MapFileError_t{ std::string( m_strError ) };

                m_strOutput.append( FOOTER );

                return std::move( m_strOutput );
            }

        private:
            bool Fail( std::string_view strMessage )
            {
                m_strError = strMessage;

                return false;
            }

            bool AppendHeaderBounds( Bounds_t Bounds )
            {
                if ( !IsFinite( Bounds.vecMins ) || !IsFinite( Bounds.vecMaxs ) || Bounds.vecMins.dblX > Bounds.vecMaxs.dblX ||
                     Bounds.vecMins.dblY > Bounds.vecMaxs.dblY || Bounds.vecMins.dblZ > Bounds.vecMaxs.dblZ )
                    return Fail( "DXF export found invalid drawing bounds." );

                m_strOutput.append( "9\n$EXTMIN\n" );

                if ( !AppendPoint( Bounds.vecMins ) )
                    return false;

                m_strOutput.append( "9\n$EXTMAX\n" );

                if ( !AppendPoint( Bounds.vecMaxs ) )
                    return false;

                m_strOutput.append( ENTITIES_SECTION );

                return true;
            }

            bool CountObject()
            {
                if ( m_nObjectCount == MAX_MAP_OBJECTS )
                    return Fail( "DXF export exceeds the map object limit." );

                ++m_nObjectCount;

                return true;
            }

            bool AppendObjects( const std::vector<MapObject_t> &Objects, std::size_t iDepth )
            {
                for ( const auto &Object : Objects )
                {
                    if ( !CountObject() )
                        return false;

                    if ( const auto *pSolid = std::get_if<MapSolid_t>( &Object.Data ) )
                    {
                        if ( !AppendSolid( *pSolid ) )
                            return false;
                    }
                    else if ( const auto *pEntity = std::get_if<MapEntity_t>( &Object.Data ) )
                    {
                        for ( const auto &Solid : pEntity->Solids )
                            if ( !CountObject() || !AppendSolid( Solid ) )
                                return false;
                    }
                    else if ( const auto *pGroup = std::get_if<MapGroup_t>( &Object.Data ) )
                    {
                        if ( iDepth == MAX_MAP_GROUP_DEPTH )
                            return Fail( "DXF export exceeds the map group depth limit." );

                        if ( !AppendObjects( pGroup->Objects, iDepth + 1 ) )
                            return false;
                    }
                    else
                    {
                        return Fail( "DXF export found an invalid map object." );
                    }
                }

                return true;
            }

            bool AppendSolid( const MapSolid_t &Solid )
            {
                const auto *pBrush = std::get_if<CBrush>( &Solid.Geometry );

                if ( !pBrush || pBrush->Faces().empty() )
                    return Fail( "DXF export requires brush geometry for every solid." );

                const auto &Vertices = pBrush->Vertices();
                std::size_t nTriangleCount = 0;

                for ( const auto &Face : pBrush->Faces() )
                {
                    const auto &Winding = Face.Winding;

                    if ( Winding.size() < 3 || std::ranges::any_of( Winding, [&]( std::size_t iIndex )
                                                                    {
                                                                        return iIndex >= Vertices.size();
                                                                    } ) )
                        return Fail( "DXF export found an invalid face winding." );

                    nTriangleCount += Winding.size() - 2;
                }

                if ( std::max( Vertices.size(), nTriangleCount ) > MAX_POLYFACE_COUNT )
                    return Fail( "DXF export exceeds the polyface mesh size limit." );

                const auto strOrdinal = std::to_string( m_nSolidCount++ );
                std::string strLayer = "OBJECT";

                if ( strOrdinal.size() < 3 )
                    strLayer.append( 3 - strOrdinal.size(), '0' );

                strLayer.append( strOrdinal );

                AppendRecord( "POLYLINE", strLayer );
                m_strOutput.append( "66\n1\n" );
                m_strOutput.append( ZERO_POINT );
                m_strOutput.append( "70\n64\n" );
                AppendInteger( "71\n", static_cast<int>( Vertices.size() ) );
                AppendInteger( "72\n", static_cast<int>( nTriangleCount ) );

                for ( const auto &vecVertex : Vertices )
                    if ( !AppendVertex( vecVertex, strLayer ) )
                        return false;

                for ( const auto &Face : pBrush->Faces() )
                {
                    const auto &Winding = Face.Winding;
                    const int iFirst = static_cast<int>( Winding.front() + 1 );

                    for ( std::size_t iLoopIndex = 1; iLoopIndex + 1 < Winding.size(); ++iLoopIndex )
                    {
                        const int iSecond = static_cast<int>( Winding[iLoopIndex] + 1 );
                        const int iThird = static_cast<int>( Winding[iLoopIndex + 1] + 1 );
                        const int iFirstEdge = iLoopIndex == 1 ? iFirst : -iFirst;
                        const int iLastEdge = iLoopIndex + 2 == Winding.size() ? iThird : -iThird;

                        if ( !AppendTriangle( strLayer, iFirstEdge, iSecond, iLastEdge ) )
                            return false;
                    }
                }

                AppendRecord( "SEQEND", strLayer );

                return CheckFileSize();
            }

            void AppendRecord( std::string_view strType, std::string_view strLayer )
            {
                m_strOutput.append( "0\n" );
                m_strOutput.append( strType );
                m_strOutput.append( "\n8\n" );
                m_strOutput.append( strLayer );
                m_strOutput.push_back( '\n' );
            }

            void AppendInteger( std::string_view strCode, int iValue )
            {
                m_strOutput.append( strCode );
                m_strOutput.append( std::to_string( iValue ) );
                m_strOutput.push_back( '\n' );
            }

            bool AppendPoint( Vec3 vecPoint )
            {
                constexpr std::array<std::string_view, 3> CODES{ "10\n", "20\n", "30\n" };
                const std::array Coordinates{ vecPoint.dblX, vecPoint.dblY, vecPoint.dblZ };

                for ( std::size_t iAxis = 0; iAxis < Coordinates.size(); ++iAxis )
                {
                    std::array<char, 32> Buffer;
                    const auto [pszEnd, Error] = std::to_chars( Buffer.data(), Buffer.data() + Buffer.size(),
                                                                Coordinates[iAxis], std::chars_format::general );

                    if ( Error != std::errc{} )
                        return Fail( "DXF export cannot represent a coordinate." );

                    m_strOutput.append( CODES[iAxis] );
                    m_strOutput.append( Buffer.data(), static_cast<std::size_t>( pszEnd - Buffer.data() ) );
                    m_strOutput.push_back( '\n' );
                }

                return true;
            }

            bool AppendVertex( Vec3 vecVertex, std::string_view strLayer )
            {
                if ( !IsFinite( vecVertex ) )
                    return Fail( "DXF export found a non-finite vertex." );

                AppendRecord( "VERTEX", strLayer );

                if ( !AppendPoint( vecVertex ) )
                    return false;

                m_strOutput.append( "70\n192\n" );

                return CheckFileSize();
            }

            bool AppendTriangle( std::string_view strLayer, int iFirst, int iSecond, int iThird )
            {
                AppendRecord( "VERTEX", strLayer );
                m_strOutput.append( ZERO_POINT );
                m_strOutput.append( "70\n128\n" );
                AppendInteger( "71\n", iFirst );
                AppendInteger( "72\n", iSecond );
                AppendInteger( "73\n", iThird );
                m_strOutput.append( "74\n0\n" );

                return CheckFileSize();
            }

            bool CheckFileSize()
            {
                if ( m_strOutput.size() > MAX_MAP_FILE_BYTES - FOOTER.size() )
                    return Fail( "DXF export exceeds the map file size limit." );

                return true;
            }

            std::string m_strOutput{ HEADER };
            std::string_view m_strError;
            std::size_t m_nObjectCount{};
            std::size_t m_nSolidCount{};
        };
    }

    MapWriteResult WriteDxf( const MapFile_t &Snapshot, Bounds_t DrawingBounds )
    {
        return CDxfWriter{}.Write( Snapshot, DrawingBounds );
    }
}
