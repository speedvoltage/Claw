#include "asset_thumbnail.h"

#include "point_entity_view.h"
#include "stock_entity_visuals.h"

#include <QPainter>

#include <algorithm>
#include <cmath>
#include <limits>

namespace pble
{
    namespace
    {
        struct ThumbnailCamera_t
        {
            Vec3 vecRight;
            Vec3 vecUp;
            Vec3 vecEye;
            double dblScale = 1;
            QPointF Offset;

            explicit ThumbnailCamera_t( ThumbnailOrbit_t Orbit )
                : vecRight{ -std::sin( Orbit.dblYaw ), std::cos( Orbit.dblYaw ), 0 },
                  vecEye{ std::cos( Orbit.dblYaw ) * std::cos( Orbit.dblPitch ), std::sin( Orbit.dblYaw ) * std::cos( Orbit.dblPitch ), std::sin( Orbit.dblPitch ) }
            {
                vecUp = Cross( vecEye, vecRight );
            }

            Vec3 Project( Vec3 vecPoint ) const
            {
                return { Offset.x() + dblScale * Dot( vecPoint, vecRight ), Offset.y() - dblScale * Dot( vecPoint, vecUp ), Dot( vecPoint, vecEye ) };
            }
        };

        struct Interval_t
        {
            double dblLow = std::numeric_limits<double>::infinity();
            double dblHigh = -std::numeric_limits<double>::infinity();

            void Include( double dblValue )
            {
                dblLow = std::min( dblLow, dblValue );
                dblHigh = std::max( dblHigh, dblValue );
            }
        };

        void DrawFloor( QImage &Image, const ThumbnailCamera_t &Camera, Vec3 vecCenter )
        {
            QPainter Painter( &Image );
            Painter.setRenderHint( QPainter::Antialiasing );
            Painter.setPen( QColor( 84, 87, 72 ) );
            const double dblExtent = 3 * std::hypot( Image.width(), Image.height() ) / Camera.dblScale;
            const double dblStep = std::exp2( std::round( std::log2( std::max( Image.width(), Image.height() ) / ( 6 * Camera.dblScale ) ) ) );
            vecCenter.dblX = std::round( vecCenter.dblX / dblStep ) * dblStep;
            vecCenter.dblY = std::round( vecCenter.dblY / dblStep ) * dblStep;
            const auto fnPixel = [&]( double dblX, double dblY )
            {
                const auto vecP = Camera.Project( { vecCenter.dblX + dblX, vecCenter.dblY + dblY, vecCenter.dblZ } );

                return QPointF{ vecP.dblX, vecP.dblY };
            };

            const int iLines = int( std::ceil( dblExtent / dblStep ) );

            for ( int iLoopIndex = -iLines; iLoopIndex <= iLines; ++iLoopIndex )
            {
                const double dblAt = iLoopIndex * dblStep;
                Painter.drawLine( fnPixel( dblAt, -dblExtent ), fnPixel( dblAt, dblExtent ) );
                Painter.drawLine( fnPixel( -dblExtent, dblAt ), fnPixel( dblExtent, dblAt ) );
            }
        }

        void DrawTriangle( QImage &Image, std::vector<double> &Depth, const std::array<PosedStudioVertex_t, 3> &TriangleValue,
                           const StudioTexture_t *pTexture )
        {
            const auto &[A, B, C] = TriangleValue;
            const auto &vecP = A.vecPosition;
            const auto &vecQ = B.vecPosition;
            const auto &vecR = C.vecPosition;
            const double dblArea = ( vecQ.dblY - vecR.dblY ) * ( vecP.dblX - vecR.dblX ) + ( vecR.dblX - vecQ.dblX ) * ( vecP.dblY - vecR.dblY );

            if ( std::abs( dblArea ) < 1e-8 )
                return;

            const int iLeft = std::max( 0, int( std::floor( std::min( { vecP.dblX, vecQ.dblX, vecR.dblX } ) ) ) );
            const int iRight = std::min( Image.width() - 1, int( std::ceil( std::max( { vecP.dblX, vecQ.dblX, vecR.dblX } ) ) ) );
            const int iTop = std::max( 0, int( std::floor( std::min( { vecP.dblY, vecQ.dblY, vecR.dblY } ) ) ) );
            const int iBottom = std::min( Image.height() - 1, int( std::ceil( std::max( { vecP.dblY, vecQ.dblY, vecR.dblY } ) ) ) );
            const double dblDax = ( vecQ.dblY - vecR.dblY ) / dblArea;
            const double dblDay = ( vecR.dblX - vecQ.dblX ) / dblArea;
            const double dblDbx = ( vecR.dblY - vecP.dblY ) / dblArea;
            const double dblDby = ( vecP.dblX - vecR.dblX ) / dblArea;
            constexpr uchar NEUTRAL[]{ 205, 207, 194, 255 };

            for ( int iY = iTop; iY <= iBottom; ++iY )
            {
                double dblWa = dblDax * ( iLeft + 0.5 - vecR.dblX ) + dblDay * ( iY + 0.5 - vecR.dblY );
                double dblWb = dblDbx * ( iLeft + 0.5 - vecR.dblX ) + dblDby * ( iY + 0.5 - vecR.dblY );
                auto *pOut = reinterpret_cast<QRgb *>( Image.scanLine( iY ) );
                auto *pRowDepth = Depth.data() + iY * Image.width();

                for ( int iX = iLeft; iX <= iRight; ++iX, dblWa += dblDax, dblWb += dblDbx )
                {
                    const double dblWc = 1 - dblWa - dblWb;

                    if ( dblWa < 0 || dblWb < 0 || dblWc < 0 )
                        continue;

                    const double dblZ = dblWa * vecP.dblZ + dblWb * vecQ.dblZ + dblWc * vecR.dblZ;

                    if ( dblZ <= pRowDepth[iX] )
                        continue;

                    const uchar *pColor = NEUTRAL;

                    if ( pTexture )
                    {
                        const auto &Skin = pTexture->Image;
                        const int iU = std::clamp( int( dblWa * A.Texel.x() + dblWb * B.Texel.x() + dblWc * C.Texel.x() ), 0, Skin.width() - 1 );
                        const int iV = std::clamp( int( dblWa * A.Texel.y() + dblWb * B.Texel.y() + dblWc * C.Texel.y() ), 0, Skin.height() - 1 );
                        pColor = Skin.constScanLine( iV ) + 4 * iU;

                        if ( !pColor[3] )
                            continue;
                    }

                    const double dblLight = dblWa * A.dblLight + dblWb * B.dblLight + dblWc * C.dblLight;
                    pOut[iX] = qRgb( qRound( dblLight * pColor[0] ), qRound( dblLight * pColor[1] ), qRound( dblLight * pColor[2] ) );
                    pRowDepth[iX] = dblZ;
                }
            }
        }

        QImage ModelThumbnail( const PointStudioView_t &Model, QSize Size, ThumbnailOrbit_t Orbit, double dblSeconds )
        {
            if ( !Model.pPreview )
                return {};

            ThumbnailCamera_t Camera( Orbit );
            const auto ReferencePose = Model.Pose( 0 );
            Interval_t Horizontal;
            Interval_t Vertical;
            double dblFloor = std::numeric_limits<double>::infinity();
            Model.VisitMeshes( [&]( const StudioMesh_t &Mesh, const StudioTexture_t * )
                               {
                                   for ( const auto &Vertex : Mesh.Triangles )
                                   {
                                       const auto vecV = Vertex.vecPosition;
                                       const auto vecWorld = ReferencePose[Vertex.iBone].Apply( { vecV.x(), vecV.y(), vecV.z() } );
                                       const auto vecProjected = Camera.Project( vecWorld );
                                       Horizontal.Include( vecProjected.dblX );
                                       Vertical.Include( vecProjected.dblY );
                                       dblFloor = std::min( dblFloor, vecWorld.dblZ );
                                   }
                               } );

            const double dblDx = Horizontal.dblHigh - Horizontal.dblLow;
            const double dblDy = Vertical.dblHigh - Vertical.dblLow;

            if ( !std::isfinite( dblDx ) || !std::isfinite( dblDy ) || std::max( dblDx, dblDy ) < 1e-8 )
                return {};

            Camera.dblScale = 0.85 * Orbit.dblZoom * std::min( Size.width() / std::max( dblDx, 1e-8 ), Size.height() / std::max( dblDy, 1e-8 ) );
            Camera.Offset = { ( Size.width() - Camera.dblScale * ( Horizontal.dblLow + Horizontal.dblHigh ) ) / 2,
                              ( Size.height() - Camera.dblScale * ( Vertical.dblLow + Vertical.dblHigh ) ) / 2 };

            QImage Image( Size, QImage::Format_RGB32 );
            Image.fill( QColor( 54, 57, 48 ) );
            const auto Bounds = Model.PosedBounds( ReferencePose, {} );
            DrawFloor( Image, Camera, { ( Bounds.vecMins.dblX + Bounds.vecMaxs.dblX ) / 2, ( Bounds.vecMins.dblY + Bounds.vecMaxs.dblY ) / 2, dblFloor } );
            const auto AnimatedPose = dblSeconds != 0 ? Model.Pose( dblSeconds ) : std::vector<BrushTransform_t>{};
            const auto &Pose = dblSeconds != 0 ? AnimatedPose : ReferencePose;
            std::vector<double> Depth( Size.width() * Size.height(), -std::numeric_limits<double>::infinity() );
            Model.VisitMeshes( [&]( const StudioMesh_t &Mesh, const StudioTexture_t *pTexture )
                               {
                                   for ( std::size_t iLoopIndex = 0; iLoopIndex < Mesh.Triangles.size(); iLoopIndex += 3 )
                                   {
                                       auto TriangleValue = PoseStudioTriangle( std::span( Mesh.Triangles ).subspan( iLoopIndex ).first<3>(), Pose, pTexture );

                                       for ( auto &Vertex : TriangleValue )
                                           Vertex.vecPosition = Camera.Project( Vertex.vecPosition );

                                       DrawTriangle( Image, Depth, TriangleValue, pTexture );
                                   }
                               } );

            return Image;
        }

        const QImage &SpriteThumbnailFrame( const SpritePreview_t &Sprite )
        {
            const auto &FramesValue = Sprite.FramesValue;

            if ( FramesValue.size() == 1 )
                return FramesValue.front().Image;

            std::size_t iBest = 0;
            double dblBestCoverage = 0;
            const auto iCandidates = std::min<std::size_t>( FramesValue.size(), 8 );

            for ( std::size_t iLoopIndex = 0; iLoopIndex < iCandidates; ++iLoopIndex )
            {
                const auto iIndex = iLoopIndex * ( FramesValue.size() - 1 ) / ( iCandidates - 1 );
                const auto &Image = FramesValue[iIndex].Image;
                const int nRows = std::min( 24, Image.height() );
                const int nColumns = std::min( 24, Image.width() );
                double dblSum = 0;

                for ( int iY = 0; iY < nRows; ++iY )
                {
                    const auto *pRow = Image.constScanLine( ( 2 * iY + 1 ) * Image.height() / ( 2 * nRows ) );

                    for ( int iX = 0; iX < nColumns; ++iX )
                    {
                        const auto *pPixel = pRow + 4 * ( ( 2 * iX + 1 ) * Image.width() / ( 2 * nColumns ) );
                        const double dblOpacity = pPixel[3] / 255.0;
                        dblSum += Sprite.Format == SpriteTextureFormat::Additive
                                      ? dblOpacity * std::max( { pPixel[0], pPixel[1], pPixel[2] } ) / 255.0
                                      : dblOpacity;
                    }
                }

                const double dblCoverage = dblSum / ( nRows * nColumns );

                if ( iLoopIndex == 0 && dblCoverage >= 0.12 )
                    break;

                if ( dblCoverage > dblBestCoverage )
                {
                    dblBestCoverage = dblCoverage;
                    iBest = iIndex;
                }
            }

            return FramesValue[iBest].Image;
        }

        QImage SpriteThumbnail( const QString &strPath, QSize Size )
        {
            const auto pSprite = ReadSpritePreviewFile( strPath );

            if ( !pSprite || pSprite->FramesValue.empty() )
                return {};

            const auto &Frame = SpriteThumbnailFrame( *pSprite );

            return RenderSpriteThumbnail( Frame, Frame.rect(), Size, pSprite->Format == SpriteTextureFormat::Additive );
        }
    }

    QImage RenderSpriteThumbnail( const QImage &Frame, QRect Canvas, QSize Size, bool bAdditive )
    {
        QImage Image( Size, QImage::Format_RGB32 );
        Image.fill( QColor( 47, 53, 38 ) );
        QPainter Painter( &Image );
        constexpr int SQUARE = 10;

        for ( int iY = 0; iY < Size.height(); iY += SQUARE )
            for ( int iX = ( iY / SQUARE % 2 ) * SQUARE; iX < Size.width(); iX += 2 * SQUARE )
                Painter.fillRect( iX, iY, SQUARE, SQUARE, QColor( 57, 62, 47 ) );

        const double dblScale = 0.88 * std::min( double( Size.width() ) / Canvas.width(), double( Size.height() ) / Canvas.height() );
        Painter.translate( QRectF( Image.rect() ).center() );
        Painter.scale( dblScale, dblScale );
        Painter.translate( -QRectF( Canvas ).center() );

        if ( bAdditive )
            Painter.setCompositionMode( QPainter::CompositionMode_Plus );

        Painter.setRenderHint( QPainter::SmoothPixmapTransform, dblScale < 1 );
        Painter.drawImage( QPointF{}, Frame );

        return Image;
    }

    static std::shared_ptr<const StudioPreview_t> ThumbnailModel( const QString &strPath, const GameProfile_t *pProfile, const QString &strRelative )
    {
        PointEntityAsset_t Asset;
        Asset.strPath = strRelative;

        return pProfile && !strRelative.isEmpty() ? ReadEntityStudioPreview( *pProfile, Asset ) : ReadStudioPreviewFile( strPath );
    }

    QImage RenderModelThumbnail( const PointStudioView_t &Model, QSize Size, ThumbnailOrbit_t Orbit, double dblSeconds )
    {
        if ( Size.isEmpty() )
            return {};

        if ( std::max( Size.width(), Size.height() ) <= 256 )
        {
            const auto Sampled = ModelThumbnail( Model, Size * 2, Orbit, dblSeconds );

            return Sampled.isNull() ? Sampled : Sampled.scaled( Size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation );
        }

        return ModelThumbnail( Model, Size, Orbit, dblSeconds );
    }

    QImage RenderAssetThumbnail( AssetKind KindValue, const QString &strAbsoluteFile, QSize Size,
                                 const GameProfile_t *pProfile, const QString &strGameRelativePath )
    {
        if ( Size.width() > 1024 || Size.height() > 1024 )
            Size.scale( 1024, 1024, Qt::KeepAspectRatio );

        if ( Size.isEmpty() )
            return {};

        if ( KindValue == AssetKind::Model )
            return RenderModelThumbnail( { ThumbnailModel( strAbsoluteFile, pProfile, strGameRelativePath ), {} }, Size, {}, 0 );

        if ( KindValue == AssetKind::Sprite )
            return SpriteThumbnail( strAbsoluteFile, Size );

        return {};
    }
}
