#include "material_preview.h"
#include "bsp_lighting.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <random>
#include <sstream>

namespace claw
{
    namespace
    {
        bool FrameLetter( QChar Frame )
        {
            const auto Lower = Frame.toLower();

            return Lower >= 'a' && Lower <= 'j';
        }

        struct MaterialFrames_t
        {
            QString strFirst;
            int nCount;
        };

        MaterialFrames_t MaterialFrames( const QString &strName, bool bLetters, const std::function<bool( const QString & )> &fnAvailable )
        {
            const auto Authored = strName[1];

            if ( !( Authored >= '0' && Authored <= '9' ) && !FrameLetter( Authored ) )
                return { strName, 0 };

            auto strKey = strName;
            strKey[1] = bLetters ? 'a' : '0';

            if ( !fnAvailable( strKey ) )
            {
                strKey[1] = FrameLetter( Authored ) ? 'a' : '0';

                if ( !fnAvailable( strKey ) )
                    return { strName, 0 };
            }

            const auto strFirst = strKey;
            int nCount = 1;

            for ( ; nCount < 10; ++nCount )
            {
                strKey[1] = QChar( strFirst[1].unicode() + nCount );

                if ( !fnAvailable( strKey ) )
                    break;
            }

            return { strFirst, nCount };
        }

        QString FrameName( QString strFirst, int iIndex )
        {
            strFirst[1] = QChar( strFirst[1].unicode() + iIndex );

            return strFirst;
        }

        using Polygon = std::vector<Vec3>;

        bool HasSurfaceArea( const Polygon &PolygonValue, Vec3 vecNormal )
        {
            double dblTwiceArea = 0;

            for ( std::size_t iLoopIndex = 2; iLoopIndex < PolygonValue.size(); ++iLoopIndex )
                dblTwiceArea += Dot( Cross( PolygonValue[iLoopIndex - 1] - PolygonValue[0], PolygonValue[iLoopIndex] - PolygonValue[0] ), vecNormal );

            return std::abs( dblTwiceArea ) > 2e-9;
        }

        std::pair<Polygon, Polygon> SplitPolygon( const Polygon &PolygonValue, Vec3 vecInward, Vec3 vecStart )
        {
            Polygon Inside;
            Polygon Outside;
            bool bPositive = false;
            bool bNegative = false;
            const double dblTolerance = 1e-7 * std::sqrt( Dot( vecInward, vecInward ) );
            const auto fnDistance = [&]( Vec3 vecPoint )
            {
                const double dblValue = Dot( vecPoint - vecStart, vecInward );

                return std::abs( dblValue ) <= dblTolerance ? 0.0 : dblValue;
            };

            auto vecA = PolygonValue.back();
            double dblDa = fnDistance( vecA );

            for ( const auto vecB : PolygonValue )
            {
                const double dblDb = fnDistance( vecB );
                bPositive |= dblDb > 0;
                bNegative |= dblDb < 0;

                if ( ( dblDa < 0 && dblDb > 0 ) || ( dblDa > 0 && dblDb < 0 ) )
                {
                    const auto vecCut = vecA + ( vecB - vecA ) * ( dblDa / ( dblDa - dblDb ) );
                    Inside.push_back( vecCut );
                    Outside.push_back( vecCut );
                }

                if ( dblDb >= 0 )
                    Inside.push_back( vecB );

                if ( dblDb <= 0 )
                    Outside.push_back( vecB );

                vecA = vecB;
                dblDa = dblDb;
            }

            if ( !bNegative )
                Outside.clear();
            else if ( !bPositive )
                Inside.clear();

            return { std::move( Inside ), std::move( Outside ) };
        }
    }

    EntityAppearance_t EntityAppearance( const MapEntity_t &Entity )
    {
        EntityAppearance_t Style;
        Style.dblPhase = double( Entity.ID.nNumber % 257 ) * 0.387;
        const bool bConveyor = QString::fromStdString( Entity.strClassName ).compare( "func_conveyor", Qt::CaseInsensitive ) == 0;
        const bool bWater = QString::fromStdString( Entity.strClassName ).compare( "func_water", Qt::CaseInsensitive ) == 0;

        if ( bConveyor )
            Style.dblConveyor = 100;

        for ( const auto &[strKey, strValue] : Entity.Properties )
        {
            const auto strName = QString::fromStdString( strKey ).toCaseFolded();
            const auto strText = QString::fromStdString( strValue );
            bool bOk = false;
            const auto dblNumber = strText.toDouble( &bOk );

            if ( strName == "rendercolor" )
            {
                std::istringstream Input( strValue );
                Input.imbue( std::locale::classic() );
                Vec3 vecColor;

                if ( Input >> vecColor.dblX >> vecColor.dblY >> vecColor.dblZ && IsFinite( vecColor ) )
                    Style.vecColor = { std::clamp( vecColor.dblX, 0.0, 255.0 ) / 255, std::clamp( vecColor.dblY, 0.0, 255.0 ) / 255,
                                       std::clamp( vecColor.dblZ, 0.0, 255.0 ) / 255 };
            }

            if ( !bOk || !std::isfinite( dblNumber ) )
                continue;

            if ( strName == "rendermode" )
                Style.iMode = int( std::clamp( dblNumber, 0.0, 5.0 ) );
            else if ( strName == "renderfx" )
                Style.iEffect = int( std::clamp( dblNumber, 0.0, 20.0 ) );
            else if ( strName == "renderamt" )
                Style.dblAmount = std::clamp( dblNumber, 0.0, 255.0 ) / 255;
            else if ( strName == "speed" && bConveyor )
                Style.dblConveyor = dblNumber;
            else if ( strName == "waveheight" && bWater )
                Style.dblWaveHeight = std::clamp( dblNumber, -4096.0, 4096.0 );
            else if ( strName == "frame" )
                Style.bAlternate = dblNumber != 0;
        }

        if ( Style.iEffect == 19 )
            Style.dblShellWidth = std::max( 0.5, Style.dblAmount * 4 );

        return Style;
    }

    SpriteBlend EntityAppearance_t::Blend() const
    {
        if ( iMode == 3 || iMode == 5 )
            return SpriteBlend::Additive;

        if ( ( iEffect >= 1 && iEffect <= 13 ) || iEffect == 15 || iEffect == 16 || iMode == 1 || iMode == 2 ||
             ( iMode == 4 && dblAmount < 1 ) )
            return SpriteBlend::Alpha;

        return SpriteBlend::Opaque;
    }

    double EntityAppearance_t::Opacity( double dblSeconds, double dblDepth ) const
    {
        const double dblBase = iMode == 0 && ( iEffect == 0 || iEffect >= 17 ) ? 1 : dblAmount;
        const auto fnWave = [&]( double dblHz )
        {
            return std::sin( dblSeconds * dblHz + dblPhase );
        };

        double dblAlpha = dblBase;

        switch ( iEffect )
        {
        case 1:
        case 2:
        case 3:
        case 4:
            dblAlpha += fnWave( ( iEffect & 1 ) ? 2 : 8 ) * ( iEffect <= 2 ? 16 : 64 ) / 255;

            break;
        case 5:
        case 6:
            dblAlpha -= dblSeconds * ( iEffect == 5 ? 20 : 80 ) / 255;

            break;
        case 7:
        case 8:
            dblAlpha += dblSeconds * ( iEffect == 7 ? 20 : 80 ) / 255;

            break;
        case 9:
        case 10:
        case 11:
            dblAlpha *= fnWave( iEffect == 9 ? 4 : iEffect == 10 ? 16
                                                                 : 36 ) >= 0;

            break;
        case 12:
        case 13:
            dblAlpha *= fnWave( iEffect == 12 ? 2 : 16 ) + fnWave( iEffect == 12 ? 17 : 23 ) >= 0;

            break;
        case 15:
        case 16:
        {
            const double dblFlicker = std::sin( std::floor( dblSeconds * 24 ) * 37 + dblPhase ) * 22;
            dblAlpha = ( 180.0 + dblFlicker ) / 255;

            if ( iEffect == 16 )
                dblAlpha *= std::clamp( ( 512.0 - dblDepth ) / 412.0, 0.0, 1.0 );

            break;
        }
        default:
            break;
        }

        if ( iMode == 3 && iEffect != 14 && dblDepth > 0 )
            dblAlpha *= std::clamp( 19000.0 / ( dblDepth * dblDepth ), 0.05, 1.0 );

        return std::clamp( dblAlpha, MINIMUM_OPACITY, 1.0 );
    }

    QString AnimatedMaterialName( const QString &strName, double dblSeconds, bool bAlternate, Vec3 vecPoint,
                                  const std::function<bool( const QString & )> &fnAvailable )
    {
        if ( strName.size() < 3 || ( strName[0] != '+' && strName[0] != '-' ) )
            return strName;

        const bool bRandom = strName[0] == '-';
        const auto FramesValue = MaterialFrames( strName, !bRandom && ( FrameLetter( strName[1] ) != bAlternate ), fnAvailable );

        if ( FramesValue.nCount == 0 )
            return strName;

        const auto dblTile = std::floor( vecPoint.dblX / 16 ) * 17 + std::floor( vecPoint.dblY / 16 ) * 31 + std::floor( vecPoint.dblZ / 16 ) * 13;
        const auto iIndex = int( std::fmod( std::abs( bRandom ? dblTile : std::floor( dblSeconds * 10 ) ), FramesValue.nCount ) );

        return FrameName( FramesValue.strFirst, iIndex );
    }

    bool IsTiledMaterial( std::string_view strName )
    {
        if ( strName.size() < 3 || strName[0] != '-' )
            return false;

        const auto iFrame = strName[1];

        return ( iFrame >= '0' && iFrame <= '9' ) || ( iFrame >= 'a' && iFrame <= 'j' ) || ( iFrame >= 'A' && iFrame <= 'J' );
    }

    TiledMaterialFamily_t TiledMaterialFamily( const QString &strName, bool bAlternate,
                                               const std::function<QSize( const QString & )> &fnDimensions )
    {
        if ( strName.size() < 3 || strName[0] != '-' )
            return { strName, {}, 0 };

        const auto FramesValue = MaterialFrames( strName, FrameLetter( strName[1] ) != bAlternate,
                                                 [&]( const QString &strKey )
                                                 {
                                                     return !fnDimensions( strKey ).isEmpty();
                                                 } );

        return { FramesValue.strFirst, FramesValue.nCount ? fnDimensions( FramesValue.strFirst ) : QSize{}, FramesValue.nCount };
    }

    QString TiledMaterialFamily_t::At( Vec2_t vecMinimumTexels ) const
    {
        if ( nCount < 2 || Dimensions.isEmpty() || !std::isfinite( vecMinimumTexels.dblX ) || !std::isfinite( vecMinimumTexels.dblY ) )
            return strFirst;

        static const auto Table = []
        {
            std::array<std::array<unsigned, 20>, 20> Values{};
            std::mt19937 Generator;

            for ( auto &Column : Values )
                for ( auto &iEntry : Column )
                    iEntry = Generator() & 0x7fff;

            return Values;
        }();
        const auto fnCell = []( double dblMinimum, int iDimension )
        {
            const double dblAligned = 16 * std::floor( dblMinimum / 16 );
            const double dblWrapped = std::fmod( std::floor( 65536 + dblAligned / iDimension ), 20.0 );

            return static_cast<std::size_t>( dblWrapped < 0 ? dblWrapped + 20 : dblWrapped );
        };

        const auto iEntry = Table[fnCell( vecMinimumTexels.dblX, Dimensions.width() )][fnCell( vecMinimumTexels.dblY, Dimensions.height() )];

        return FrameName( strFirst, int( iEntry % ( 2 * nCount ) ) / 2 );
    }

    Vec2_t FaceTextureMinimum( const CBrush &Brush, const BrushFace_t &Face )
    {
        auto vecMinimum = Face.Texture.Texels( Brush.Vertices()[Face.Winding.front()] );

        for ( const auto iIndex : Face.Winding )
        {
            const auto vecTexels = Face.Texture.Texels( Brush.Vertices()[iIndex] );
            vecMinimum.dblX = std::min( vecMinimum.dblX, vecTexels.dblX );
            vecMinimum.dblY = std::min( vecMinimum.dblY, vecTexels.dblY );
        }

        return vecMinimum;
    }

    std::vector<TiledMaterialSurface_t> TiledMaterialSurfaces( const CBrush &Brush, const BrushFace_t &Face,
                                                               std::span<const BSPLightFace_t *const> Patches,
                                                               const std::atomic_bool *pCanceled )
    {
        std::vector<TiledMaterialSurface_t> Surfaces;
        std::vector<Polygon> Remaining( 1 );

        for ( const auto iIndex : Face.Winding )
            Remaining.front().push_back( Brush.Vertices()[iIndex] );

        for ( const auto *pPatch : Patches )
        {
            if ( pCanceled && pCanceled->load( std::memory_order_relaxed ) )
                return {};

            if ( Remaining.empty() )
                break;

            const auto &Boundary = pPatch->Winding;

            if ( Boundary.size() < 3 )
                continue;

            Vec3 vecCenter;

            for ( const auto vecP : Boundary )
                vecCenter = vecCenter + vecP;

            vecCenter = vecCenter * ( 1.0 / Boundary.size() );
            std::vector<Polygon> Uncovered;

            for ( auto &PolygonValue : Remaining )
            {
                if ( pCanceled && pCanceled->load( std::memory_order_relaxed ) )
                    return {};

                auto Inside = PolygonValue;
                std::vector<Polygon> Outside;

                for ( std::size_t iLoopIndex = 0; iLoopIndex < Boundary.size() && Inside.size() >= 3; ++iLoopIndex )
                {
                    const auto vecA = Boundary[iLoopIndex];
                    const auto vecEdge = Boundary[( iLoopIndex + 1 ) % Boundary.size()] - vecA;
                    auto vecInward = Cross( Face.Plane.vecNormal, vecEdge );

                    if ( Dot( vecInward, vecInward ) <= 1e-16 )
                        continue;

                    if ( Dot( vecCenter - vecA, vecInward ) < 0 )
                        vecInward = vecInward * -1;

                    auto [Kept, Cut] = SplitPolygon( Inside, vecInward, vecA );

                    if ( HasSurfaceArea( Cut, Face.Plane.vecNormal ) )
                        Outside.push_back( std::move( Cut ) );

                    Inside = std::move( Kept );
                }

                if ( HasSurfaceArea( Inside, Face.Plane.vecNormal ) )
                {
                    Surfaces.push_back( { { 16.0 * pPatch->iS, 16.0 * pPatch->iT }, std::move( Inside ) } );

                    for ( auto &Part : Outside )
                        Uncovered.push_back( std::move( Part ) );
                }
                else
                {
                    Uncovered.push_back( std::move( PolygonValue ) );
                }
            }

            Remaining = std::move( Uncovered );
        }

        if ( !Remaining.empty() )
        {
            const auto vecMinimum = FaceTextureMinimum( Brush, Face );

            for ( auto &Part : Remaining )
                Surfaces.push_back( { vecMinimum, std::move( Part ) } );
        }

        return Surfaces;
    }
}
