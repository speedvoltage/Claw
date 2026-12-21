#include "pointfile.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>

namespace claw
{
    namespace
    {
        constexpr std::string_view LINE_WHITESPACE = " \t\r\v\f";

        void TrimStart( std::string_view &strLine )
        {
            const auto iFirst = strLine.find_first_not_of( LINE_WHITESPACE );
            strLine.remove_prefix( iFirst == std::string_view::npos ? strLine.size() : iFirst );
        }

        bool ReadCoordinate( std::string_view &strLine, double &dblValue )
        {
            TrimStart( strLine );
            const auto iLastSpace = strLine.find_first_of( LINE_WHITESPACE );
            auto strCoordinate = strLine.substr( 0, iLastSpace );
            strLine.remove_prefix( strCoordinate.size() );

            if ( strCoordinate.starts_with( '+' ) )
            {
                strCoordinate.remove_prefix( 1 );

                if ( strCoordinate.starts_with( '-' ) )
                    return false;
            }

            if ( strCoordinate.empty() )
                return false;

            const auto *pszLast = strCoordinate.data() + strCoordinate.size();
            const auto Parsed = std::from_chars( strCoordinate.data(), pszLast, dblValue, std::chars_format::general );

            return Parsed.ec == std::errc{} && Parsed.ptr == pszLast && std::isfinite( dblValue );
        }

        void RemoveLeakMarker( std::vector<Vec3> &Points )
        {
            constexpr std::size_t STROKES = 13;
            constexpr std::size_t SAMPLES = 49;

            if ( Points.size() < STROKES * SAMPLES + 2 )
                return;

            const auto iFirst = Points.size() - STROKES * SAMPLES;
            const auto vecCenter = Points[iFirst + SAMPLES / 2];
            const auto fnNear = []( Vec3 vecA, Vec3 vecB )
            {
                const auto vecD = vecA - vecB;

                return std::max( { std::abs( vecD.dblX ), std::abs( vecD.dblY ), std::abs( vecD.dblZ ) } ) < 0.00001;
            };

            std::array<bool, 27> Seen{};

            for ( std::size_t iStart = iFirst; iStart < Points.size(); iStart += SAMPLES )
            {
                const auto vecDelta = Points[iStart + 1] - Points[iStart];
                const Vec3 vecDirection{ std::round( vecDelta.dblX / 2 ), std::round( vecDelta.dblY / 2 ), std::round( vecDelta.dblZ / 2 ) };

                if ( !fnNear( vecDelta, vecDirection * 2 ) ||
                     std::max( { std::abs( vecDirection.dblX ), std::abs( vecDirection.dblY ), std::abs( vecDirection.dblZ ) } ) != 1 )
                    return;

                const int iAxis = static_cast<int>( vecDirection.dblX + 3 * vecDirection.dblY + 9 * vecDirection.dblZ );

                if ( Seen[13 + iAxis] )
                    return;

                Seen[13 + iAxis] = Seen[13 - iAxis] = true;

                for ( std::size_t iLoopIndex = 0; iLoopIndex < SAMPLES; ++iLoopIndex )
                {
                    if ( !fnNear( Points[iStart + iLoopIndex], vecCenter + vecDirection * ( 2.0 * iLoopIndex - 48.0 ) ) )
                        return;
                }
            }

            Points.resize( iFirst );
        }
    }

    MapResult<std::vector<Vec3>> ReadPointfile( std::string_view strBytes )
    {
        if ( strBytes.size() > MAX_POINTFILE_BYTES )
            return MapFileError_t{ "The pointfile exceeds the size limit." };

        std::vector<Vec3> Points;
        std::size_t nLineNumber{};
        std::size_t nPointCount{};

        while ( !strBytes.empty() )
        {
            ++nLineNumber;
            const auto iNewline = strBytes.find( '\n' );
            auto strLine = strBytes.substr( 0, iNewline );
            strBytes.remove_prefix( strLine.size() + ( iNewline != std::string_view::npos ) );
            TrimStart( strLine );

            if ( strLine.empty() )
                continue;

            if ( ++nPointCount > MAX_POINTFILE_POINTS )
                return MapFileError_t{ "The pointfile exceeds the coordinate count limit." };

            const auto fnReadPoint = [&]( Vec3 &vecPoint )
            {
                return ReadCoordinate( strLine, vecPoint.dblX ) && ReadCoordinate( strLine, vecPoint.dblY ) && ReadCoordinate( strLine, vecPoint.dblZ );
            };

            Vec3 vecPoint;
            Vec3 vecEnd;
            const bool bTriple = fnReadPoint( vecPoint );
            TrimStart( strLine );
            const bool bSegment = strLine.starts_with( '-' ) && strLine.size() > 1 && LINE_WHITESPACE.find( strLine[1] ) != LINE_WHITESPACE.npos;

            if ( bSegment )
            {
                strLine.remove_prefix( 1 );

                if ( !fnReadPoint( vecEnd ) || ( !Points.empty() && Points.back() != vecPoint ) )
                    return MapFileError_t{ "Invalid or disconnected segment on pointfile line " + std::to_string( nLineNumber ) + "." };

                TrimStart( strLine );

                if ( ++nPointCount > MAX_POINTFILE_POINTS )
                    return MapFileError_t{ "The pointfile exceeds the coordinate count limit." };
            }

            if ( !bTriple || !strLine.empty() )
                return MapFileError_t{ "Expected three finite coordinates on pointfile line " + std::to_string( nLineNumber ) + "." };

            if ( Points.empty() || Points.back() != vecPoint )
                Points.push_back( vecPoint );

            if ( bSegment && vecEnd != vecPoint )
                Points.push_back( vecEnd );
        }

        RemoveLeakMarker( Points );

        if ( Points.size() < 2 )
            return MapFileError_t{ "The pointfile needs at least two distinct points to draw a leak path." };

        return Points;
    }
}
