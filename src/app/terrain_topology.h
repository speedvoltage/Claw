#pragma once

#include "core/terrain.h"

#include <algorithm>
#include <numeric>

namespace claw
{
    class CTerrainComponents
    {
    public:
        explicit CTerrainComponents( std::size_t nCount )
            : m_Parent( nCount )
        {
            std::iota( m_Parent.begin(), m_Parent.end(), std::size_t{} );
        }

        std::size_t Root( std::size_t iLoopIndex )
        {
            while ( m_Parent[iLoopIndex] != iLoopIndex )
            {
                m_Parent[iLoopIndex] = m_Parent[m_Parent[iLoopIndex]];
                iLoopIndex = m_Parent[iLoopIndex];
            }

            return iLoopIndex;
        }

        void Join( std::size_t iA, std::size_t iB )
        {
            iA = Root( iA );
            iB = Root( iB );
            m_Parent[std::max( iA, iB )] = std::min( iA, iB );
        }

    private:
        std::vector<std::size_t> m_Parent;
    };

    inline std::vector<std::size_t> TerrainFaceGridIndices( const TerrainPatch_t &Patch, TerrainFace Face )
    {
        if ( Patch.iCells < 1 || Patch.iCells > MAX_TERRAIN_CELLS )
            return {};

        std::vector<bool> Used( Patch.Surface.empty() ? 6 * Patch.iCells * Patch.iCells + 2 : Patch.Surface.size() );

        for ( const auto &Tri : TerrainSurfaceTriangles( Patch, Face ) )
            for ( auto iLoopIndex : Tri )
                Used[iLoopIndex] = true;

        std::vector<std::size_t> ResultValue;

        for ( std::size_t iLoopIndex = 0; iLoopIndex < Used.size(); ++iLoopIndex )
            if ( Used[iLoopIndex] )
                ResultValue.push_back( iLoopIndex );

        return ResultValue;
    }
}
