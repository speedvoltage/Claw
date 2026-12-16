#include "terrain.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <iterator>
#include <limits>
#include <map>
#include <numeric>
#include <set>

namespace pble
{
    namespace
    {
        using Cell = std::array<int, 3>;
        using Triangle = std::array<int, 3>;
        constexpr std::array SIDES{ TerrainFace::Top, TerrainFace::Bottom, TerrainFace::West, TerrainFace::East,
                                    TerrainFace::South, TerrainFace::North };

        int CubeIndex( Cell P, int nCount )
        {
            return ( P[2] * ( nCount + 1 ) + P[1] ) * ( nCount + 1 ) + P[0];
        }

        int ShellIndex( Cell P, int nCount )
        {
            const auto [iX, iY, iZ] = P;
            const int iStride = nCount + 1;

            if ( iZ == 0 )
                return iY * iStride + iX;

            const int iLayer = iStride * iStride + ( iZ - 1 ) * 4 * nCount;

            if ( iZ == nCount || iY == 0 )
                return iLayer + iY * iStride + iX;

            if ( iY == nCount )
                return iLayer + iStride + 2 * ( nCount - 1 ) + iX;

            return iLayer + iStride + 2 * ( iY - 1 ) + ( iX == nCount );
        }

        template <typename Emit>
        void FaceGrid( Cell Lo, Cell Hi, TerrainFace Face, int nCount, Emit fnEmit )
        {
            const bool bHorizontal = Face == TerrainFace::Top || Face == TerrainFace::Bottom;
            const bool bAcrossYZ = Face == TerrainFace::East || Face == TerrainFace::West;
            const int iU = bAcrossYZ ? 1 : 0;
            const int iV = bHorizontal ? 1 : 2;
            const int iNormal = 3 - iU - iV;

            const bool bPositive = Face == TerrainFace::Top || Face == TerrainFace::East || Face == TerrainFace::North;
            const bool bReverse = Face == TerrainFace::Bottom || Face == TerrainFace::West || Face == TerrainFace::North;

            Cell P = Lo;
            P[iNormal] = bPositive ? Hi[iNormal] : Lo[iNormal];

            for ( P[iV] = Lo[iV]; P[iV] < Hi[iV]; ++P[iV] )
            {
                for ( P[iU] = Lo[iU]; P[iU] < Hi[iU]; ++P[iU] )
                {
                    Cell B = P;
                    Cell D = P;
                    ++B[iU];
                    ++D[iV];
                    Cell C = B;
                    ++C[iV];

                    if ( bReverse )
                        std::swap( B, D );

                    const int iLayerParity = P[iNormal] == 0 ? 0 : nCount;

                    if ( ( P[0] + P[1] + P[2] + iLayerParity ) % 2 == 0 )
                    {
                        fnEmit( P, B, C );
                        fnEmit( P, C, D );
                    }
                    else
                    {
                        fnEmit( P, B, D );
                        fnEmit( B, C, D );
                    }
                }
            }
        }

        Vec3 Mix( Vec3 vecA, Vec3 vecB, double dblT )
        {
            return { std::lerp( vecA.dblX, vecB.dblX, dblT ), std::lerp( vecA.dblY, vecB.dblY, dblT ), std::lerp( vecA.dblZ, vecB.dblZ, dblT ) };
        }

        struct Tile_t
        {
            Triangle Points;
            int iMaterial;

            Triangle Key() const
            {
                auto Value = Points;
                std::ranges::sort( Value );

                return Value;
            }
        };

        struct Part_t
        {
            std::vector<Tile_t> Tiles;
            CBrush Brush;
        };

        class CSolidGrid
        {
        public:
            CSolidGrid( const TerrainPatch_t &Patch, const std::vector<Vec3> &Shell, const CBrush &SourceValue )
                : m_nCount( Patch.iCells ), m_Patch( Patch )
            {
                if ( !Patch.Borders.empty() )
                    m_Points = Shell;
                else
                    FillGrid( Shell );

                for ( const Vec3 vecP : m_Points )
                    m_dblTolerance = std::max( m_dblTolerance, 128 * std::numeric_limits<double>::epsilon() *
                                                                   std::max( { std::abs( vecP.dblX ), std::abs( vecP.dblY ), std::abs( vecP.dblZ ) } ) );

                for ( const auto Side : SIDES )
                {
                    const auto iSide = static_cast<std::size_t>( Side );

                    if ( Patch.SurfaceTextures.size() == SIDES.size() )
                    {
                        m_Materials[iSide] = &Patch.SurfaceTextures[iSide];

                        continue;
                    }

                    const auto Face = std::ranges::max_element( SourceValue.Faces(), {}, [&]( const BrushFace_t &Candidate )
                                                                {
                                                                    return Dot( TerrainFaceNormal( Side ), Candidate.Plane.vecNormal );
                                                                } );
                    m_Materials[iSide] = &Face->Texture;
                }
            }

            std::optional<std::vector<CBrush>> Brushes()
            {
                if ( !std::ranges::all_of( m_Points, IsFinite ) )
                    return {};

                const Cell Lo{};
                const Cell Hi{ m_nCount, m_nCount, m_nCount };
                std::vector<Tile_t> Shell;

                if ( m_Patch.Borders.empty() )
                    Shell = BoxTiles( Lo, Hi );
                else
                    for ( auto Side : SIDES )
                        for ( const auto &Tri : TerrainSurfaceTriangles( m_Patch, Side ) )
                            Shell.push_back( { { int( Tri[0] ), int( Tri[1] ), int( Tri[2] ) }, int( Side ) } );

                if ( !EmbeddedSurface( Shell ) )
                    return {};

                // Peter: A sculpted surface can still enclose a single convex brush. Try that before introducing any internal faces.
                if ( auto Whole = ConvexBrush( Shell ) )
                    return std::vector<CBrush>{ std::move( *Whole ) };

                if ( m_Patch.Borders.empty() )
                    for ( auto SideValue : SIDES )
                        if ( auto Columns = Extrude( SideValue ) )
                            return Columns;

                const auto nOriginal = m_Points.size();

                if ( RaisedSurface( Shell ) )
                    return MergedBrushes();

                m_Parts.clear();
                m_Points.resize( nOriginal );

                if ( !m_Patch.Borders.empty() )
                    return Fan( Shell );

                for ( int iZ = 0; iZ < m_nCount; ++iZ )
                    for ( int iY = 0; iY < m_nCount; ++iY )
                        for ( int iX = 0; iX < m_nCount; ++iX )
                            if ( !NeedsCenter( { iX, iY, iZ } ) )
                                for ( const auto &T : Tetrahedra( { iX, iY, iZ } ) )
                                    if ( Determinant( T ) <= 0 )
                                        return Fan( Shell );

                if ( !Partition( Lo, Hi, Shell ) )
                    return Fan( Shell );

                auto Cells = MergedBrushes();

                if ( std::ranges::none_of( m_Parts, []( const Part_t &Part )
                                           {
                                               return !Part.Tiles.empty() && !HasExterior( Part.Tiles );
                                           } ) )
                    return Cells;

                // Peter: For a dent or a bent rim, try connecting the surface to a common interior point instead of keeping buried cells.
                auto Alternative = Fan( Shell );

                if ( !Alternative || Alternative->size() > Cells.size() )
                    return Cells;

                const auto fnCountFaces = []( const std::vector<CBrush> &Brushes )
                {
                    std::size_t nFaces = 0;

                    for ( const auto &Brush : Brushes )
                        nFaces += Brush.Faces().size();

                    return nFaces;
                };

                if ( fnCountFaces( *Alternative ) <= fnCountFaces( Cells ) )
                    return Alternative;

                return Cells;
            }

        private:
            void FillGrid( const std::vector<Vec3> &Shell )
            {
                m_Points.resize( ( m_nCount + 1 ) * ( m_nCount + 1 ) * ( m_nCount + 1 ) );
                const auto fnBoundary = [&]( int iX, int iY, int iZ )
                {
                    return Shell[ShellIndex( { iX, iY, iZ }, m_nCount )];
                };

                for ( int iZ = 0; iZ <= m_nCount; ++iZ )
                {
                    const double dblW = double( iZ ) / m_nCount;
                    const auto fnColumn = [&]( int iX, int iY )
                    {
                        return Mix( fnBoundary( iX, iY, 0 ), fnBoundary( iX, iY, m_nCount ), dblW );
                    };

                    const auto fnCorrection = [&]( int iX, int iY )
                    {
                        return fnBoundary( iX, iY, iZ ) - fnColumn( iX, iY );
                    };

                    for ( int iY = 0; iY <= m_nCount; ++iY )
                    {
                        for ( int iX = 0; iX <= m_nCount; ++iX )
                        {
                            auto &vecP = m_Points[CubeIndex( { iX, iY, iZ }, m_nCount )];

                            if ( iX == 0 || iX == m_nCount || iY == 0 || iY == m_nCount || iZ == 0 || iZ == m_nCount )
                            {
                                vecP = fnBoundary( iX, iY, iZ );

                                continue;
                            }

                            const double dblU = double( iX ) / m_nCount;
                            const double dblV = double( iY ) / m_nCount;

                            const auto vecCorners = Mix( Mix( fnCorrection( 0, 0 ), fnCorrection( m_nCount, 0 ), dblU ),
                                                         Mix( fnCorrection( 0, m_nCount ), fnCorrection( m_nCount, m_nCount ), dblU ), dblV );

                            vecP = fnColumn( iX, iY ) + Mix( fnCorrection( 0, iY ), fnCorrection( m_nCount, iY ), dblU ) + Mix( fnCorrection( iX, 0 ), fnCorrection( iX, m_nCount ), dblV ) - vecCorners;
                        }
                    }
                }
            }

            std::vector<CBrush> MergedBrushes()
            {
                while ( MergePass() )
                {
                }

                std::vector<CBrush> ResultValue;

                for ( auto &Part : m_Parts )
                    if ( !Part.Tiles.empty() )
                        ResultValue.push_back( std::move( Part.Brush ) );

                return ResultValue;
            }

            std::optional<std::vector<CBrush>> Extrude( TerrainFace SideValue ) const
            {
                const auto vecAxis = TerrainFaceNormal( SideValue );
                const int iDepth = vecAxis.dblX ? 0 : vecAxis.dblY ? 1
                                                                   : 2;
                const int iSign = vecAxis.dblX + vecAxis.dblY + vecAxis.dblZ > 0 ? 1 : -1;
                const int iU = ( iDepth + ( iSign > 0 ? 1 : 2 ) ) % 3;
                const int iV = 3 - iU - iDepth;
                const auto fnLookup = [&]( int iLoopIndex, int iInnerIndex, int iThirdIndex )
                {
                    Cell Pos{};
                    Pos[iU] = iLoopIndex;
                    Pos[iV] = iInnerIndex;
                    Pos[iDepth] = iSign > 0 ? iThirdIndex : m_nCount - iThirdIndex;
                    const auto [dblX, dblY, dblZ] = m_Points[CubeIndex( Pos, m_nCount )];
                    const std::array XYZ{ dblX, dblY, dblZ };

                    return Vec3{ XYZ[iU], XYZ[iV], iSign * XYZ[iDepth] };
                };

                const auto fnWorld = [&]( Vec3 vecP )
                {
                    std::array<double, 3> XYZ;
                    XYZ[iU] = vecP.dblX;
                    XYZ[iV] = vecP.dblY;
                    XYZ[iDepth] = iSign * vecP.dblZ;

                    return Vec3{ XYZ[0], XYZ[1], XYZ[2] };
                };

                const auto vecFirst = fnLookup( 0, 0, 0 );
                TerrainPatch_t Cap{ { vecFirst, vecFirst }, m_nCount };

                for ( int iInnerIndex = 0; iInnerIndex <= m_nCount; ++iInnerIndex )
                {
                    for ( int iLoopIndex = 0; iLoopIndex <= m_nCount; ++iLoopIndex )
                    {
                        const auto vecA = fnLookup( iLoopIndex, iInnerIndex, 0 );
                        const auto vecB = fnLookup( iLoopIndex, iInnerIndex, m_nCount );

                        if ( std::abs( vecA.dblZ - vecFirst.dblZ ) > m_dblTolerance || std::abs( vecA.dblX - vecB.dblX ) > m_dblTolerance ||
                             std::abs( vecA.dblY - vecB.dblY ) > m_dblTolerance || vecB.dblZ <= vecFirst.dblZ )
                            return {};

                        if ( iLoopIndex == 0 || iLoopIndex == m_nCount || iInnerIndex == 0 || iInnerIndex == m_nCount )
                        {
                            double dblLast = vecA.dblZ;

                            for ( int iThirdIndex = 1; iThirdIndex < m_nCount; ++iThirdIndex )
                            {
                                const auto vecP = fnLookup( iLoopIndex, iInnerIndex, iThirdIndex );

                                if ( std::abs( vecP.dblX - vecA.dblX ) > m_dblTolerance || std::abs( vecP.dblY - vecA.dblY ) > m_dblTolerance ||
                                     vecP.dblZ <= dblLast || vecP.dblZ >= vecB.dblZ )
                                    return {};

                                dblLast = vecP.dblZ;
                            }
                        }

                        Cap.Bounds.vecMins.dblX = std::min( Cap.Bounds.vecMins.dblX, vecA.dblX );
                        Cap.Bounds.vecMins.dblY = std::min( Cap.Bounds.vecMins.dblY, vecA.dblY );
                        Cap.Bounds.vecMaxs.dblX = std::max( Cap.Bounds.vecMaxs.dblX, vecB.dblX );
                        Cap.Bounds.vecMaxs.dblY = std::max( Cap.Bounds.vecMaxs.dblY, vecB.dblY );
                        Cap.Bounds.vecMaxs.dblZ = std::max( Cap.Bounds.vecMaxs.dblZ, vecB.dblZ );
                        Cap.Heights.push_back( vecB.dblZ );
                        Cap.Positions.push_back( { vecB.dblX, vecB.dblY } );
                    }
                }

                const auto Block = CBrush::FromBox( Cap.Bounds.vecMins, Cap.Bounds.vecMaxs );

                if ( !Block )
                    return {};

                const auto Columns = BuildTerrainBrushes( Cap, *Block );

                if ( !Columns )
                    return {};

                std::vector<CBrush> ResultValue;

                for ( const auto &Column : *Columns )
                {
                    std::vector<FacePlane_t> Planes;

                    for ( const auto &Face : Column.Faces() )
                    {
                        const auto vecNormal = fnWorld( Face.Plane.vecNormal );

                        if ( Face.Texture.strName == "SOLIDHINT" )
                        {
                            Planes.push_back( { { vecNormal, Face.Plane.dblDistance }, TerrainSplitTexture( vecNormal ) } );

                            continue;
                        }

                        const auto vecLogical = Face.Plane.vecNormal.dblZ != 0 ? vecAxis * ( Face.Plane.vecNormal.dblZ > 0 ? 1 : -1 ) : fnWorld( TerrainBoundaryDirection( Cap, Column, Face ).value_or( Face.Plane.vecNormal ) );
                        const auto Side = std::ranges::find( SIDES, vecLogical, TerrainFaceNormal );

                        if ( Side == SIDES.end() )
                            return {};

                        Planes.push_back( { { vecNormal, Face.Plane.dblDistance }, Project( *m_Materials[Side - SIDES.begin()], vecNormal ) } );
                    }

                    auto Brush = CBrush::FromPlanes( Planes );

                    if ( !Brush )
                        return {};

                    ResultValue.push_back( std::move( *Brush ) );
                }

                return ResultValue;
            }

            static TextureProjection_t Project( TextureProjection_t Texture, Vec3 vecNormal )
            {
                if ( !Texture.ValidForNormal( vecNormal ) )
                {
                    const auto Axes = TextureProjection_t::ForNormal( vecNormal );
                    Texture.vecUAxis = Axes.vecUAxis;
                    Texture.vecVAxis = Axes.vecVAxis;
                }

                return Texture;
            }

            std::vector<Tile_t> BoxTiles( Cell Lo, Cell Hi ) const
            {
                std::vector<Tile_t> Tiles;

                for ( auto SideValue : SIDES )
                {
                    const int iAxis = SideValue == TerrainFace::Top || SideValue == TerrainFace::Bottom ? 2 : SideValue == TerrainFace::West || SideValue == TerrainFace::East ? 0
                                                                                                                                                                               : 1;
                    const bool bOuter = SideValue == TerrainFace::Top || SideValue == TerrainFace::North || SideValue == TerrainFace::East
                                            ? Hi[iAxis] == m_nCount
                                            : Lo[iAxis] == 0;

                    FaceGrid( Lo, Hi, SideValue, m_nCount, [&]( Cell A, Cell B, Cell C )
                              {
                                  Tiles.push_back( { { CubeIndex( A, m_nCount ), CubeIndex( B, m_nCount ), CubeIndex( C, m_nCount ) }, bOuter ? static_cast<int>( SideValue ) : -1 } );
                              } );
                }

                return Tiles;
            }

            std::optional<Plane_t> Plane( Triangle T ) const
            {
                const Vec3 vecA = m_Points[T[0]];
                const auto vecNormal = Cross( m_Points[T[1]] - vecA, m_Points[T[2]] - vecA );

                return Plane_t{ vecNormal, Dot( vecNormal, vecA ) }.Unit();
            }

            struct Support_t
            {
                Plane_t Plane;
                int iMaterial;
            };

            std::optional<CBrush> ConvexBrush( const std::vector<Tile_t> &Tiles ) const
            {
                std::vector<Support_t> Supports;

                for ( const auto &Tile : Tiles )
                {
                    const auto Candidate = Plane( Tile.Points );

                    if ( !Candidate )
                        return {};

                    const auto Found = std::ranges::find_if( Supports, [&]( const Support_t &S )
                                                             {
                                                                 const auto vecDn = S.Plane.vecNormal - Candidate->vecNormal;

                                                                 return Dot( vecDn, vecDn ) < 1e-22 && std::abs( S.Plane.dblDistance - Candidate->dblDistance ) <= m_dblTolerance;
                                                             } );

                    if ( Found != Supports.end() )
                    {
                        if ( Found->iMaterial >= 0 && Tile.iMaterial >= 0 && Found->iMaterial != Tile.iMaterial )
                            return {};

                        Found->iMaterial = std::max( Found->iMaterial, Tile.iMaterial );
                    }
                    else
                    {
                        if ( Supports.size() == CBrush::MAX_FACES )
                            return {};

                        Supports.push_back( { *Candidate, Tile.iMaterial } );
                    }
                }

                std::vector<FacePlane_t> Planes;

                for ( const auto &Support : Supports )
                {
                    const auto &P = Support.Plane;

                    for ( const auto &Tile : Tiles )
                        for ( const auto iLoopIndex : Tile.Points )
                            if ( Dot( P.vecNormal, m_Points[iLoopIndex] ) - P.dblDistance > m_dblTolerance )
                                return {};

                    Planes.push_back( { P, Support.iMaterial >= 0 ? Project( *m_Materials[Support.iMaterial], P.vecNormal )
                                                                  : TerrainSplitTexture( P.vecNormal ) } );
                }

                auto Brush = CBrush::FromPlanes( Planes );

                if ( !Brush )
                    return {};

                std::vector<Vec3> Exact;
                Exact.reserve( Brush->Vertices().size() );

                for ( const Vec3 vecP : Brush->Vertices() )
                {
                    std::optional<Vec3> Original;
                    double dblBest = m_dblTolerance * m_dblTolerance * 64;

                    for ( const auto &Tile : Tiles )
                    {
                        for ( const int iIndex : Tile.Points )
                        {
                            const auto vecD = m_Points[iIndex] - vecP;
                            const double dblError = Dot( vecD, vecD );

                            if ( dblError <= dblBest )
                            {
                                dblBest = dblError;
                                Original = m_Points[iIndex];
                            }
                        }
                    }

                    if ( !Original )
                        return {};

                    Exact.push_back( *Original );
                }

                return CBrush::FromStoredHull( Exact, Brush->Faces() );
            }

            using Tetrahedron = std::array<int, 4>;

            bool NeedsCenter( Cell Lo ) const
            {
                return m_nCount % 2 && ( Lo[0] == 0 || Lo[1] == 0 || Lo[2] == 0 );
            }

            std::array<Tetrahedron, 5> Tetrahedra( Cell Lo ) const
            {
                std::array<Tetrahedron, 5> ResultValue;
                int iEar = 0;
                int iCenter = 0;
                const auto fnCorner = [&]( int iMask )
                {
                    return CubeIndex( { Lo[0] + ( iMask & 1 ), Lo[1] + ( ( iMask >> 1 ) & 1 ), Lo[2] + ( ( iMask >> 2 ) & 1 ) }, m_nCount );
                };

                for ( int iMask = 0; iMask < 8; ++iMask )
                {
                    const int iParity = ( Lo[0] + Lo[1] + Lo[2] + m_nCount + std::popcount( static_cast<unsigned>( iMask ) ) ) % 2;

                    if ( iParity == 0 )
                    {
                        ResultValue[4][iCenter++] = fnCorner( iMask );
                    }
                    else
                    {
                        auto &T = ResultValue[iEar++];
                        T = { fnCorner( iMask ), fnCorner( iMask ^ 1 ), fnCorner( iMask ^ 2 ), fnCorner( iMask ^ 4 ) };

                        if ( std::popcount( static_cast<unsigned>( iMask ) ) % 2 )
                            std::swap( T[1], T[2] );
                    }
                }

                if ( ( Lo[0] + Lo[1] + Lo[2] + m_nCount ) % 2 == 0 )
                    std::swap( ResultValue[4][1], ResultValue[4][2] );

                return ResultValue;
            }

            double Determinant( const Tetrahedron &T ) const
            {
                const auto vecA = m_Points[T[0]];

                return Dot( m_Points[T[1]] - vecA, Cross( m_Points[T[2]] - vecA, m_Points[T[3]] - vecA ) );
            }

            void AddPart( std::vector<Tile_t> Tiles, CBrush Brush )
            {
                std::ranges::sort( Tiles, {}, &Tile_t::Key );
                m_Parts.push_back( { std::move( Tiles ), std::move( Brush ) } );
            }

            bool AddCones( const std::vector<Tile_t> &Faces, Vec3 vecCenter )
            {
                const auto iApex = static_cast<int>( m_Points.size() );
                m_Points.push_back( vecCenter );

                for ( const auto &Face : Faces )
                {
                    const auto [iA, iB, iC] = Face.Points;
                    std::vector<Tile_t> Cone{ Face, { { iB, iA, iApex }, -1 }, { { iC, iB, iApex }, -1 }, { { iA, iC, iApex }, -1 } };
                    auto Brush = ConvexBrush( Cone );

                    if ( !Brush )
                        return false;

                    AddPart( std::move( Cone ), std::move( *Brush ) );
                }

                return true;
            }

            std::optional<std::vector<CBrush>> Fan( const std::vector<Tile_t> &Faces )
            {
                m_Parts.clear();
                Vec3 vecCenter{};
                std::vector<Plane_t> Planes;

                for ( const auto &Face : Faces )
                {
                    vecCenter = vecCenter + m_Points[Face.Points[0]];
                    Planes.push_back( *Plane( Face.Points ) );
                }

                vecCenter = vecCenter * ( 1.0 / Faces.size() );

                for ( int iAttempt = 0; iAttempt < 64; ++iAttempt )
                {
                    bool bInside = true;

                    for ( const auto &Plane : Planes )
                    {
                        const double dblDistance = Dot( Plane.vecNormal, vecCenter ) - Plane.dblDistance;

                        if ( dblDistance >= -m_dblTolerance )
                        {
                            vecCenter = vecCenter - Plane.vecNormal * ( dblDistance + 8 * m_dblTolerance );
                            bInside = false;
                        }
                    }

                    if ( bInside )
                        return AddCones( Faces, vecCenter ) ? std::optional{ MergedBrushes() } : std::nullopt;
                }

                return {};
            }

            static bool HasExterior( const std::vector<Tile_t> &Tiles )
            {
                return std::ranges::any_of( Tiles, []( const Tile_t &Tile )
                                            {
                                                return Tile.iMaterial >= 0;
                                            } );
            }

            // Peter: Keep a tapered or rotated base whole when the sculpt only protrudes from its original planes.
            // Projecting each raised triangle back to that plane gives a closed wedge with no interior cells.
            bool RaisedSurface( const std::vector<Tile_t> &Shell )
            {
                std::array<Vec3, 6> Areas{};
                std::array<Vec3, 6> Rim{};
                std::vector<int> Sides( m_Points.size(), -1 );
                std::vector<int> Projected( m_Points.size(), -1 );

                for ( const auto &Tile : Shell )
                {
                    const auto [iA, iB, iC] = Tile.Points;
                    const int iSide = Tile.iMaterial;
                    Areas[iSide] = Areas[iSide] + Cross( m_Points[iB] - m_Points[iA], m_Points[iC] - m_Points[iA] );

                    for ( auto i : Tile.Points )
                    {
                        if ( Sides[i] >= 0 && Sides[i] != iSide )
                        {
                            Rim[Sides[i]] = Rim[iSide] = m_Points[i];
                            Projected[i] = i;
                        }

                        Sides[i] = iSide;
                    }
                }

                std::array<Plane_t, 6> Planes;

                for ( std::size_t i = 0; i < Planes.size(); ++i )
                {
                    const auto PlaneValue = Plane_t{ Areas[i], Dot( Areas[i], Rim[i] ) }.Unit();

                    if ( !PlaneValue )
                        return false;

                    Planes[i] = *PlaneValue;
                }

                for ( std::size_t i = 0; i < Sides.size(); ++i )
                {
                    const int iSide = Sides[i];

                    if ( iSide < 0 || Projected[i] >= 0 )
                        continue;

                    const auto &Support = Planes[iSide];
                    const auto vecP = m_Points[i];
                    const double dblHeight = Dot( Support.vecNormal, vecP ) - Support.dblDistance;

                    if ( dblHeight < -m_dblTolerance )
                        return false;

                    if ( dblHeight <= m_dblTolerance )
                    {
                        Projected[i] = static_cast<int>( i );

                        continue;
                    }

                    // Peter: Protrusions on neighboring sides must stay in separate half-spaces.
                    for ( int j = 0; j < static_cast<int>( Planes.size() ); ++j )
                        if ( j != iSide && Dot( Planes[j].vecNormal, vecP ) - Planes[j].dblDistance > m_dblTolerance )
                            return false;

                    Projected[i] = static_cast<int>( m_Points.size() );
                    m_Points.push_back( vecP - Support.vecNormal * dblHeight );
                }

                std::vector<Tile_t> Base;
                Base.reserve( Shell.size() );

                for ( const auto &Tile : Shell )
                {
                    const auto &Support = Planes[Tile.iMaterial];
                    const auto Normal = Plane( Tile.Points );

                    if ( !Normal || Dot( Normal->vecNormal, Support.vecNormal ) <= 1e-8 )
                        return false;

                    const auto &[iFirst, iSecond, iThird] = Tile.Points;
                    const Triangle Bottom{ Projected[iFirst], Projected[iSecond], Projected[iThird] };

                    for ( auto i : Bottom )
                        if ( std::abs( Dot( Support.vecNormal, m_Points[i] ) - Support.dblDistance ) > m_dblTolerance )
                            return false;

                    if ( Tile.Points == Bottom )
                    {
                        Base.push_back( Tile );

                        continue;
                    }

                    Base.push_back( { Bottom, -1 } );
                    std::vector<Tile_t> Wedge{ Tile, { { Bottom[2], Bottom[1], Bottom[0] }, -1 } };

                    // Peter: Pick the same diagonal on both sides of each shared wall so MergePass can remove it.
                    for ( int i = 0; i < 3; ++i )
                    {
                        const int j = ( i + 1 ) % 3;
                        const int iA = Tile.Points[i];
                        const int iB = Tile.Points[j];

                        if ( iA != Bottom[i] )
                            Wedge.push_back( { { iA, Bottom[i], iA < iB ? Bottom[j] : iB }, -1 } );

                        if ( iB != Bottom[j] )
                            Wedge.push_back( { { iB, iA < iB ? iA : Bottom[i], Bottom[j] }, -1 } );
                    }

                    auto Brush = ConvexBrush( Wedge );

                    if ( !Brush )
                        return false;

                    AddPart( std::move( Wedge ), std::move( *Brush ) );
                }

                if ( !HasExterior( Base ) )
                    return false;

                auto Brush = ConvexBrush( Base );

                if ( !Brush )
                    return false;

                AddPart( std::move( Base ), std::move( *Brush ) );

                return true;
            }

            bool Partition( Cell Lo, Cell Hi, const std::vector<Tile_t> &Faces )
            {
                if ( auto Brush = ConvexBrush( Faces ) )
                {
                    AddPart( Faces, std::move( *Brush ) );

                    return true;
                }

                const Cell Span{ Hi[0] - Lo[0], Hi[1] - Lo[1], Hi[2] - Lo[2] };
                const int iAxis = static_cast<int>( std::ranges::max_element( Span ) - Span.begin() );

                if ( Span[iAxis] > 1 )
                {
                    auto Left = Hi;
                    auto Right = Lo;
                    Left[iAxis] = Right[iAxis] = Lo[iAxis] + Span[iAxis] / 2;

                    return Partition( Lo, Left, BoxTiles( Lo, Left ) ) && Partition( Right, Hi, BoxTiles( Right, Hi ) );
                }

                if ( NeedsCenter( Lo ) )
                {
                    Vec3 vecCenter{};

                    for ( int iZ = Lo[2]; iZ <= Hi[2]; ++iZ )
                        for ( int iY = Lo[1]; iY <= Hi[1]; ++iY )
                            for ( int iX = Lo[0]; iX <= Hi[0]; ++iX )
                                vecCenter = vecCenter + m_Points[CubeIndex( { iX, iY, iZ }, m_nCount )];

                    return AddCones( Faces, vecCenter * 0.125 );
                }

                for ( const auto &T : Tetrahedra( Lo ) )
                {
                    std::vector<Tile_t> Tiles{ { { T[0], T[2], T[1] }, -1 }, { { T[0], T[1], T[3] }, -1 }, { { T[0], T[3], T[2] }, -1 }, { { T[1], T[2], T[3] }, -1 } };

                    for ( auto &Tile : Tiles )
                    {
                        const auto Found = std::ranges::find( Faces, Tile.Key(), &Tile_t::Key );

                        if ( Found != Faces.end() )
                            Tile.iMaterial = Found->iMaterial;
                    }

                    auto Brush = ConvexBrush( Tiles );

                    if ( !Brush )
                        return false;

                    AddPart( std::move( Tiles ), std::move( *Brush ) );
                }

                return true;
            }

            bool MergePass()
            {
                std::map<Triangle, std::size_t> Owners;
                std::set<std::pair<std::size_t, std::size_t>> Neighbors;

                for ( std::size_t iLoopIndex = 0; iLoopIndex < m_Parts.size(); ++iLoopIndex )
                    for ( const auto &Tile : m_Parts[iLoopIndex].Tiles )
                    {
                        const auto [It, bInserted] = Owners.emplace( Tile.Key(), iLoopIndex );

                        if ( !bInserted )
                            Neighbors.emplace( It->second, iLoopIndex );
                    }

                bool bMerged = false;

                for ( const auto [iLoopIndex, iInnerIndex] : Neighbors )
                {
                    auto &A = m_Parts[iLoopIndex];
                    auto &B = m_Parts[iInnerIndex];

                    if ( A.Tiles.empty() || B.Tiles.empty() )
                        continue;

                    std::vector<Tile_t> Joined;
                    std::ranges::set_symmetric_difference( A.Tiles, B.Tiles, std::back_inserter( Joined ),
                                                           std::ranges::less{}, &Tile_t::Key, &Tile_t::Key );

                    if ( auto Brush = ConvexBrush( Joined ) )
                    {
                        A = { std::move( Joined ), std::move( *Brush ) };
                        B.Tiles.clear();
                        bMerged = true;
                    }
                }

                return bMerged;
            }

            bool EmbeddedSurface( const std::vector<Tile_t> &Shell ) const;

            int m_nCount;
            const TerrainPatch_t &m_Patch;
            std::vector<Vec3> m_Points;
            std::array<const TextureProjection_t *, 6> m_Materials;
            std::vector<Part_t> m_Parts;
            double m_dblTolerance = 1e-10;
        };

        struct SurfaceTriangle_t
        {
            Triangle IDs;
            std::array<Vec3, 3> Points;
            std::array<Vec3, 3> Inward;
            Plane_t Plane;
            Bounds_t Bounds;
        };

        bool TrianglesConflict( const SurfaceTriangle_t &A, const SurfaceTriangle_t &B, double dblTolerance )
        {
            std::array<Vec3, 3> Shared;
            int iCommon = 0;

            for ( int iLoopIndex = 0; iLoopIndex < 3; ++iLoopIndex )
                if ( std::ranges::find( B.IDs, A.IDs[iLoopIndex] ) != B.IDs.end() )
                    Shared[iCommon++] = A.Points[iLoopIndex];

            if ( iCommon == 3 )
                return true;

            if ( iCommon == 2 )
            {
                const auto Ia = std::ranges::find_if( A.IDs, [&]( int iLoopIndex )
                                                      {
                                                          return std::ranges::find( B.IDs, iLoopIndex ) == B.IDs.end();
                                                      } );

                const auto Ib = std::ranges::find_if( B.IDs, [&]( int iLoopIndex )
                                                      {
                                                          return std::ranges::find( A.IDs, iLoopIndex ) == A.IDs.end();
                                                      } );

                const auto vecP = A.Points[Ia - A.IDs.begin()];
                const auto vecQ = B.Points[Ib - B.IDs.begin()];

                if ( std::abs( Dot( A.Plane.vecNormal, vecQ - A.Points[0] ) ) > dblTolerance )
                    return false;

                const auto vecEdge = Shared[1] - Shared[0];

                return Dot( Cross( vecEdge, vecP - Shared[0] ), Cross( vecEdge, vecQ - Shared[0] ) ) >= 0;
            }

            const auto fnIllegal = [&]( Vec3 vecP )
            {
                const auto vecD = iCommon ? vecP - Shared[0] : Vec3{};

                return !iCommon || Dot( vecD, vecD ) > 64 * dblTolerance * dblTolerance;
            };

            const auto fnSnap = [&]( double dblD )
            {
                return std::abs( dblD ) <= dblTolerance ? 0.0 : dblD;
            };

            const auto fnCrossed = [&]( const SurfaceTriangle_t &Edges, const SurfaceTriangle_t &Target )
            {
                for ( int iLoopIndex = 0; iLoopIndex < 3; ++iLoopIndex )
                {
                    const auto vecFrom = Edges.Points[iLoopIndex];
                    const auto vecTo = Edges.Points[( iLoopIndex + 1 ) % 3];
                    const auto dblLow = fnSnap( Dot( Target.Plane.vecNormal, vecFrom - Target.Points[0] ) );
                    const auto dblHigh = fnSnap( Dot( Target.Plane.vecNormal, vecTo - Target.Points[0] ) );

                    if ( ( dblLow > 0 && dblHigh > 0 ) || ( dblLow < 0 && dblHigh < 0 ) )
                        continue;

                    double dblEnter = 0;
                    double dblLeave = 1;

                    if ( dblLow != dblHigh )
                        dblEnter = dblLeave = dblLow / ( dblLow - dblHigh );

                    for ( int iInnerIndex = 0; iInnerIndex < 3; ++iInnerIndex )
                    {
                        const double dblS = fnSnap( Dot( Target.Inward[iInnerIndex], vecFrom - Target.Points[iInnerIndex] ) );
                        const double dblE = fnSnap( Dot( Target.Inward[iInnerIndex], vecTo - Target.Points[iInnerIndex] ) );

                        if ( dblS < 0 && dblE < 0 )
                        {
                            dblEnter = 1;
                            dblLeave = 0;

                            break;
                        }

                        if ( dblS < 0 )
                            dblEnter = std::max( dblEnter, dblS / ( dblS - dblE ) );

                        if ( dblE < 0 )
                            dblLeave = std::min( dblLeave, dblS / ( dblS - dblE ) );
                    }

                    if ( dblEnter <= dblLeave && ( fnIllegal( Mix( vecFrom, vecTo, dblEnter ) ) || fnIllegal( Mix( vecFrom, vecTo, dblLeave ) ) ) )
                        return true;
                }

                return false;
            };

            return fnCrossed( A, B ) || fnCrossed( B, A );
        }

        bool CSolidGrid::EmbeddedSurface( const std::vector<Tile_t> &Shell ) const
        {
            std::vector<SurfaceTriangle_t> Triangles;
            Triangles.reserve( Shell.size() );

            for ( const auto &Tile : Shell )
            {
                const auto &IDs = Tile.Points;
                const std::array Pts{ m_Points[IDs[0]], m_Points[IDs[1]], m_Points[IDs[2]] };
                const auto Normal = Plane( IDs );

                if ( !Normal )
                    return false;

                SurfaceTriangle_t Tri{ IDs, Pts, {}, *Normal, { Pts[0], Pts[0] } };

                for ( int iLoopIndex = 0; iLoopIndex < 3; ++iLoopIndex )
                {
                    const auto vecEdge = Pts[( iLoopIndex + 1 ) % 3] - Pts[iLoopIndex];
                    Tri.Inward[iLoopIndex] = Cross( Normal->vecNormal, vecEdge ) * ( 1 / std::sqrt( Dot( vecEdge, vecEdge ) ) );
                    Tri.Bounds.vecMins = { std::min( Tri.Bounds.vecMins.dblX, Pts[iLoopIndex].dblX ), std::min( Tri.Bounds.vecMins.dblY, Pts[iLoopIndex].dblY ),
                                           std::min( Tri.Bounds.vecMins.dblZ, Pts[iLoopIndex].dblZ ) };
                    Tri.Bounds.vecMaxs = { std::max( Tri.Bounds.vecMaxs.dblX, Pts[iLoopIndex].dblX ), std::max( Tri.Bounds.vecMaxs.dblY, Pts[iLoopIndex].dblY ),
                                           std::max( Tri.Bounds.vecMaxs.dblZ, Pts[iLoopIndex].dblZ ) };
                }

                Triangles.push_back( Tri );
            }

            std::ranges::sort( Triangles, {}, []( const SurfaceTriangle_t &Tri )
                               {
                                   return Tri.Bounds.vecMins.dblX;
                               } );

            for ( std::size_t iLoopIndex = 0; iLoopIndex < Triangles.size(); ++iLoopIndex )
            {
                const auto &A = Triangles[iLoopIndex].Bounds;

                for ( std::size_t iInnerIndex = iLoopIndex + 1; iInnerIndex < Triangles.size(); ++iInnerIndex )
                {
                    const auto &B = Triangles[iInnerIndex].Bounds;

                    if ( B.vecMins.dblX > A.vecMaxs.dblX + m_dblTolerance )
                        break;

                    if ( B.vecMins.dblY > A.vecMaxs.dblY + m_dblTolerance || A.vecMins.dblY > B.vecMaxs.dblY + m_dblTolerance ||
                         B.vecMins.dblZ > A.vecMaxs.dblZ + m_dblTolerance || A.vecMins.dblZ > B.vecMaxs.dblZ + m_dblTolerance )
                        continue;

                    if ( TrianglesConflict( Triangles[iLoopIndex], Triangles[iInnerIndex], m_dblTolerance ) )
                        return false;
                }
            }

            return true;
        }
    }

    Vec3 TerrainFaceNormal( TerrainFace Face )
    {
        switch ( Face )
        {
        case TerrainFace::Top:
            return { 0, 0, 1 };
        case TerrainFace::Bottom:
            return { 0, 0, -1 };
        case TerrainFace::West:
            return { -1, 0, 0 };
        case TerrainFace::East:
            return { 1, 0, 0 };
        case TerrainFace::South:
            return { 0, -1, 0 };
        case TerrainFace::North:
            return { 0, 1, 0 };
        }

        return {};
    }

    std::size_t TerrainSurfaceSize( int iCells, const std::vector<std::vector<std::size_t>> &Borders )
    {
        if ( iCells < 1 || iCells > MAX_TERRAIN_CELLS )
            return 0;

        if ( Borders.empty() )
            return 6 * iCells * iCells + 2;

        if ( Borders.size() != SIDES.size() || iCells != 4 )
            return 0;

        // Peter: Each pair of perimeter segments has one inner vertex. Every boundary edge must have an opposite winding.
        std::size_t nSegments = 0;

        for ( const auto &Border : Borders )
        {
            if ( Border.size() < 12 || Border.size() > 20 || Border.size() % 4 )
                return 0;

            nSegments += Border.size();
        }

        const auto iFirstBoundary = SIDES.size() + nSegments / 2;
        const auto nSize = nSegments + 2;
        std::set<std::pair<std::size_t, std::size_t>> Edges;
        std::set<std::size_t> Points;

        for ( const auto &Border : Borders )
        {
            for ( std::size_t i = 0; i < Border.size(); ++i )
            {
                const auto iA = Border[i];
                const auto iB = Border[( i + 1 ) % Border.size()];

                if ( iA < iFirstBoundary || iA >= nSize || iA == iB || !Edges.emplace( iA, iB ).second )
                    return 0;

                Points.insert( iA );
            }
        }

        for ( const auto &[iA, iB] : Edges )
            if ( !Edges.contains( { iB, iA } ) )
                return 0;

        return Points.size() + iFirstBoundary == nSize ? nSize : 0;
    }

    std::array<std::size_t, 6> InitializeTerrainSurface( TerrainPatch_t &Patch, const CBrush &Brush )
    {
        const auto &Faces = Brush.Faces();
        const auto &Vertices = Brush.Vertices();
        std::array<std::size_t, 6> Order{ 0, 1, 2, 3, 4, 5 };

        if ( Faces.size() != SIDES.size() || Vertices.size() > 8 || Patch.iCells != 4 )
            return {};

        const bool bQuads = std::ranges::all_of( Faces, []( const BrushFace_t &Face )
                                                 {
                                                     return Face.Winding.size() == 4;
                                                 } );

        // Peter: Assign the six logical sides together. Independent normal tests can pick the same face twice on rotated solids.
        std::array<unsigned, 6> Masks{};

        for ( std::size_t i = 0; i < Faces.size(); ++i )
            for ( auto iVertex : Faces[i].Winding )
                Masks[i] |= 1U << iVertex;

        auto Candidate = Order;
        double dblBest = -7;

        do
        {
            const auto fnNormal = [&]( int iSide )
            {
                return Faces[Candidate[iSide]].Plane.vecNormal;
            };

            if ( bQuads && ( ( Masks[Candidate[0]] & Masks[Candidate[1]] ) || ( Masks[Candidate[2]] & Masks[Candidate[3]] ) ||
                             ( Masks[Candidate[4]] & Masks[Candidate[5]] ) ||
                             Dot( Cross( fnNormal( 3 ), fnNormal( 5 ) ), fnNormal( 0 ) ) <= 0 ) )
                continue;

            double dblScore = 0;

            for ( std::size_t i = 0; i < SIDES.size(); ++i )
                dblScore += Dot( TerrainFaceNormal( SIDES[i] ), Faces[Candidate[i]].Plane.vecNormal );

            if ( dblScore > dblBest )
            {
                dblBest = dblScore;
                Order = Candidate;
            }
        } while ( std::next_permutation( Candidate.begin(), Candidate.end() ) );

        for ( auto iFace : Order )
            Patch.SurfaceTextures.push_back( Faces[iFace].Texture );

        if ( bQuads )
        {
            std::array<Vec3, 8> Corners{};

            for ( std::size_t i = 0; i < Vertices.size(); ++i )
            {
                const auto iBit = 1U << i;
                const int iCorner = ( Masks[Order[3]] & iBit ? 1 : 0 ) + ( Masks[Order[5]] & iBit ? 2 : 0 ) + ( Masks[Order[0]] & iBit ? 4 : 0 );
                Corners[iCorner] = Vertices[i];
            }

            const int n = Patch.iCells;
            Patch.Surface.resize( 6 * n * n + 2 );

            for ( int z = 0; z <= n; ++z )
            {
                for ( int y = 0; y <= n; ++y )
                {
                    for ( int x = 0; x <= n; ++x )
                    {
                        if ( x && x < n && y && y < n && z && z < n )
                            continue;

                        const double u = double( x ) / n;
                        const double v = double( y ) / n;
                        const auto vecBase = Mix( Mix( Corners[0], Corners[1], u ), Mix( Corners[2], Corners[3], u ), v );
                        const auto vecTop = Mix( Mix( Corners[4], Corners[5], u ), Mix( Corners[6], Corners[7], u ), v );
                        Patch.Surface[ShellIndex( { x, y, z }, n )] = Mix( vecBase, vecTop, double( z ) / n );
                    }
                }
            }

            return Order;
        }

        // Peter: A six-face solid can have triangles and pentagons. Give each face a center and an inner ring, sharing the perimeter samples.
        std::size_t nInterior = SIDES.size();

        for ( const auto &Face : Faces )
            nInterior += Face.Winding.size() * 2;

        Patch.Surface.resize( nInterior );
        Patch.Surface.insert( Patch.Surface.end(), Vertices.begin(), Vertices.end() );
        std::map<std::pair<std::size_t, std::size_t>, std::size_t> Edges;
        std::size_t iInner = 0;

        for ( auto iFace : Order )
        {
            const auto &Winding = Faces[iFace].Winding;
            auto &Border = Patch.Borders.emplace_back();
            Vec3 vecCenter{};

            for ( std::size_t i = 0; i < Winding.size(); ++i )
            {
                const auto iA = Winding[i];
                const auto iB = Winding[( i + 1 ) % Winding.size()];
                vecCenter = vecCenter + Vertices[iA];
                const auto Edge = std::minmax( iA, iB );
                const auto [It, bNew] = Edges.emplace( Edge, Patch.Surface.size() );

                if ( bNew )
                    for ( int j = 1; j < 4; ++j )
                        Patch.Surface.push_back( Mix( Vertices[Edge.first], Vertices[Edge.second], j / 4.0 ) );

                Border.push_back( nInterior + iA );

                for ( int j = 0; j < 3; ++j )
                    Border.push_back( It->second + ( iA < iB ? j : 2 - j ) );
            }

            vecCenter = vecCenter * ( 1.0 / Winding.size() );
            Patch.Surface[iInner++] = vecCenter;

            for ( std::size_t i = 0; i < Border.size(); i += 2 )
                Patch.Surface[iInner++] = Mix( vecCenter, Patch.Surface[Border[i]], 0.5 );
        }

        return Order;
    }

    std::vector<Vec3> TerrainSurfaceVertices( const TerrainPatch_t &Patch )
    {
        const int nCount = Patch.iCells;

        if ( nCount < 1 || nCount > MAX_TERRAIN_CELLS )
            return {};

        const auto nSize = TerrainSurfaceSize( nCount, Patch.Borders );

        if ( !nSize || ( !Patch.Borders.empty() && Patch.Surface.empty() ) )
            return {};

        if ( !Patch.Surface.empty() )
            return Patch.Surface.size() == nSize && std::ranges::all_of( Patch.Surface, IsFinite ) ? Patch.Surface : std::vector<Vec3>{};

        const auto Top = TerrainVertices( Patch );

        if ( Top.empty() )
            return {};

        std::vector<Vec3> Points;
        Points.reserve( nSize );

        for ( int iZ = 0; iZ <= nCount; ++iZ )
            for ( int iY = 0; iY <= nCount; ++iY )
                for ( int iX = 0; iX <= nCount; ++iX )
                {
                    if ( iZ != 0 && iZ != nCount && iY != 0 && iY != nCount && iX != 0 && iX != nCount )
                        continue;

                    auto vecP = Top[iY * ( nCount + 1 ) + iX];
                    vecP.dblZ = std::lerp( Patch.Bounds.vecMins.dblZ, vecP.dblZ, double( iZ ) / nCount );
                    Points.push_back( vecP );
                }

        return Points;
    }

    std::vector<TerrainTriangle> TerrainSurfaceTriangles( const TerrainPatch_t &Patch, TerrainFace Face )
    {
        const int nCount = Patch.iCells;

        if ( nCount < 1 || nCount > MAX_TERRAIN_CELLS )
            return {};

        std::vector<TerrainTriangle> ResultValue;

        if ( !Patch.Borders.empty() )
        {
            const auto iSide = static_cast<std::size_t>( Face );

            if ( iSide >= Patch.Borders.size() )
                return {};

            std::size_t iCenter = 0;

            for ( std::size_t i = 0; i < iSide; ++i )
                iCenter += 1 + Patch.Borders[i].size() / 2;

            const auto &Border = Patch.Borders[iSide];

            for ( std::size_t i = 0; i + 1 < Border.size(); i += 2 )
            {
                const auto iNext = ( i + 2 ) % Border.size();
                const auto iA = iCenter + 1 + i / 2;
                const auto iB = iCenter + 1 + iNext / 2;
                ResultValue.push_back( { iCenter, iA, iB } );
                ResultValue.push_back( { iA, Border[i], Border[i + 1] } );
                ResultValue.push_back( { iA, Border[i + 1], iB } );
                ResultValue.push_back( { iB, Border[i + 1], Border[iNext] } );
            }

            return ResultValue;
        }

        ResultValue.reserve( 2 * nCount * nCount );
        FaceGrid( { 0, 0, 0 }, { nCount, nCount, nCount }, Face, nCount, [&]( Cell A, Cell B, Cell C )
                  {
                      ResultValue.push_back( { std::size_t( ShellIndex( A, nCount ) ), std::size_t( ShellIndex( B, nCount ) ), std::size_t( ShellIndex( C, nCount ) ) } );
                  } );

        return ResultValue;
    }

    std::optional<std::vector<CBrush>> BuildSurfaceTerrain( const TerrainPatch_t &Patch, const CBrush &SourceValue )
    {
        const auto Points = TerrainSurfaceVertices( Patch );

        if ( Points.empty() || SourceValue.Faces().empty() )
            return {};

        return CSolidGrid( Patch, Points, SourceValue ).Brushes();
    }
}
