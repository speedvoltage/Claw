#include "view_state.h"
#include "camera_material.h"

#include <QRectF>
#include <QVector4D>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>

namespace pble
{
    namespace
    {
        constexpr double RADIANS = std::numbers::pi / 180.0;
        constexpr float CAMERA_NEAR_CLIP = 1.0f;
        constexpr float ORTHOGRAPHIC_DEPTH = 65536.0f;

        float PerspectiveHalfWidthAtUnitDepth( const ViewPreferences_t &Preferences )
        {
            return float( std::tan( Preferences.dblHorizontalFov * ( RADIANS * 0.5 ) ) );
        }

        Vec3 ToWorld( QVector3D vecPoint )
        {
            return { vecPoint.x(), vecPoint.y(), vecPoint.z() };
        }

        QVector3D ToVector( Vec3 vecPoint )
        {
            return { float( vecPoint.dblX ), float( vecPoint.dblY ), float( vecPoint.dblZ ) };
        }

        QPointF ProjectHandle( const ViewState_t &View, Vec3 vecOffset, double dblDepth, QSize Size )
        {
            const auto dblHalfWidth = View.OrthoCamera() ? View.dblOrthoHalfWidth : dblDepth * PerspectiveHalfWidthAtUnitDepth( View.Preferences );
            const auto dblScale = Size.width() * 0.5 / dblHalfWidth;

            return QPointF{ Size.width() * 0.5 + Dot( vecOffset, ToWorld( View.RightAxis() ) ) * dblScale,
                            Size.height() * 0.5 - Dot( vecOffset, ToWorld( View.UpAxis() ) ) * dblScale };
        }

        struct PickRay_t
        {
            Vec3 vecOrigin;
            Vec3 vecDirection;
            double dblNearClip;
            double dblFarClip;
        };

        std::optional<BrushTransform_t> PickPose( const ViewState_t &View, ObjectID_t ID, double dblSeconds )
        {
            if ( View.ProjectionValue != Projection::Camera || !View.pPointEntities || ( View.pTrainPreview && View.pTrainPreview->Contains( ID ) ) ||
                 ( View.Tool == ViewTool::Vertex && View.SelectionValue.contains( ID ) ) )
                return {};

            return View.pPointEntities->BrushPose( ID, dblSeconds );
        }

        PickRay_t BrushLocalRay( PickRay_t Ray, const std::optional<BrushTransform_t> &Pose )
        {
            if ( Pose )
            {
                const auto fnInverseRotation = [&]( Vec3 vecVector )
                {
                    return Vec3{ Dot( vecVector, Pose->vecXAxis ), Dot( vecVector, Pose->vecYAxis ), Dot( vecVector, Pose->vecZAxis ) };
                };

                Ray.vecOrigin = fnInverseRotation( Ray.vecOrigin - Pose->vecOffset );
                Ray.vecDirection = fnInverseRotation( Ray.vecDirection );
            }

            return Ray;
        }

        struct RaySurface_t
        {
            double dblDepth;
            std::size_t iFace{};
        };

        struct BrushIntersection_t
        {
            RaySurface_t Enter{ -std::numeric_limits<double>::infinity() };
            RaySurface_t Leave{ std::numeric_limits<double>::infinity() };
        };

        PickRay_t PickRay( const ViewState_t &View, QPointF Pixel, QSize Size )
        {
            if ( View.ProjectionValue != Projection::Camera )
                return { ToWorld( View.WorldAt( Pixel, Size ) ), ToWorld( QVector3D::crossProduct( View.UpAxis(), View.RightAxis() ) ),
                         -ORTHOGRAPHIC_DEPTH, ORTHOGRAPHIC_DEPTH };

            if ( View.OrthoCamera() )
            {
                const double dblScale = 2.0 * View.dblOrthoHalfWidth / std::max( 1, Size.width() );
                const auto vecOrigin = View.vecCameraPosition + View.RightAxis() * float( ( Pixel.x() - 0.5 * Size.width() ) * dblScale ) + View.UpAxis() * float( ( 0.5 * Size.height() - Pixel.y() ) * dblScale );

                return { ToWorld( vecOrigin ), ToWorld( View.CameraForward() ), View.dblOrthoHalfWidth - ORTHOGRAPHIC_DEPTH,
                         View.dblOrthoHalfWidth + ORTHOGRAPHIC_DEPTH };
            }

            const double dblScale = PerspectiveHalfWidthAtUnitDepth( View.Preferences ) / double( Size.width() );
            const double dblDx = ( 2 * Pixel.x() - Size.width() ) * dblScale;
            const double dblDy = ( Size.height() - 2 * Pixel.y() ) * dblScale;

            return { ToWorld( View.vecCameraPosition ), ToWorld( View.CameraForward() + View.RightAxis() * float( dblDx ) + View.UpAxis() * float( dblDy ) ),
                     CAMERA_NEAR_CLIP, View.Preferences.dblFarClip };
        }

        std::optional<BrushIntersection_t> ClipBrush( const CBrush &Brush, const PickRay_t &Ray )
        {
            BrushIntersection_t Intersection;

            for ( std::size_t iLoopIndex = 0; iLoopIndex < Brush.Faces().size(); ++iLoopIndex )
            {
                const auto &Plane = Brush.Faces()[iLoopIndex].Plane;
                const double dblDistance = Plane.dblDistance - Dot( Plane.vecNormal, Ray.vecOrigin );
                const double dblSlope = Dot( Plane.vecNormal, Ray.vecDirection );

                if ( std::abs( dblSlope ) < 1e-12 )
                {
                    if ( dblDistance < 0 )
                        return {};

                    continue;
                }

                const double dblDepth = dblDistance / dblSlope;

                if ( dblSlope < 0 && dblDepth > Intersection.Enter.dblDepth )
                    Intersection.Enter = { dblDepth, iLoopIndex };

                if ( dblSlope > 0 && dblDepth < Intersection.Leave.dblDepth )
                    Intersection.Leave = { dblDepth, iLoopIndex };

                if ( Intersection.Leave.dblDepth < Intersection.Enter.dblDepth )
                    return {};
            }

            return Intersection;
        }

        std::optional<RaySurface_t> FirstBrushSurface( const CBrush &Brush, const PickRay_t &Ray, bool bExteriorOnly )
        {
            const auto Intersection = ClipBrush( Brush, Ray );

            if ( !Intersection )
                return {};

            auto Surface = bExteriorOnly || Intersection->Enter.dblDepth >= Ray.dblNearClip
                               ? Intersection->Enter
                               : Intersection->Leave;

            if ( Surface.dblDepth < Ray.dblNearClip || Surface.dblDepth > Ray.dblFarClip )
                return {};

            if ( !Brush.HasSubdividedFaces() )
                return Surface;

            const auto &Plane = Brush.Faces()[Surface.iFace].Plane;
            const auto vecPoint = Ray.vecOrigin + Ray.vecDirection * Surface.dblDepth;
            const auto fnContains = [&]( const BrushFace_t &Face )
            {
                for ( std::size_t iLoopIndex = 0; iLoopIndex < Face.Winding.size(); ++iLoopIndex )
                {
                    const auto vecA = Brush.Vertices()[Face.Winding[iLoopIndex]];
                    const auto vecB = Brush.Vertices()[Face.Winding[( iLoopIndex + 1 ) % Face.Winding.size()]];

                    if ( Dot( Cross( vecB - vecA, vecPoint - vecA ), Plane.vecNormal ) < -1e-7 * std::max( 1.0, std::sqrt( Dot( vecB - vecA, vecB - vecA ) ) ) )
                        return false;
                }

                return true;
            };

            if ( !fnContains( Brush.Faces()[Surface.iFace] ) )
                for ( std::size_t iLoopIndex = 0; iLoopIndex < Brush.Faces().size(); ++iLoopIndex )
                    if ( Brush.Faces()[iLoopIndex].Plane == Plane && fnContains( Brush.Faces()[iLoopIndex] ) )
                    {
                        Surface.iFace = iLoopIndex;

                        break;
                    }

            return Surface;
        }

        std::optional<double> BoundsDepth( const Bounds_t &Bounds, const PickRay_t &Ray, bool bExteriorOnly = false )
        {
            double dblEnter = -std::numeric_limits<double>::infinity();
            double dblLeave = std::numeric_limits<double>::infinity();

            for ( auto pComponent : { &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ } )
            {
                const double dblOrigin = Ray.vecOrigin.*pComponent;
                const double dblDirection = Ray.vecDirection.*pComponent;
                const double dblMin = Bounds.vecMins.*pComponent;
                const double dblMax = Bounds.vecMaxs.*pComponent;

                if ( std::abs( dblDirection ) < 1e-12 )
                {
                    if ( dblOrigin < dblMin || dblOrigin > dblMax )
                        return {};

                    continue;
                }

                const auto [dblLow, dblHigh] = std::minmax( { ( dblMin - dblOrigin ) / dblDirection, ( dblMax - dblOrigin ) / dblDirection } );
                dblEnter = std::max( dblEnter, dblLow );
                dblLeave = std::min( dblLeave, dblHigh );

                if ( dblEnter > dblLeave )
                    return {};
            }

            const double dblDepth = bExteriorOnly || dblEnter >= Ray.dblNearClip ? dblEnter : dblLeave;

            return dblDepth >= Ray.dblNearClip && dblDepth <= Ray.dblFarClip ? std::optional{ dblDepth } : std::nullopt;
        }

        std::pair<Vec3, Vec3> SpriteAxes( const ViewState_t &View, Vec3 vecOrigin, SpriteOrientation Orientation, Vec3 angAngles )
        {
            const auto vecRight = ToWorld( View.RightAxis() );
            const auto vecUp = ToWorld( View.UpAxis() );

            switch ( Orientation )
            {
            case SpriteOrientation::ViewParallelUpright:
                return { vecRight, { 0, 0, 1 } };
            case SpriteOrientation::FacingUpright:
            {
                const auto vecForward = View.OrthoCamera() ? ToWorld( View.CameraForward() ) : vecOrigin - ToWorld( View.vecCameraPosition );
                const double dblLength = std::hypot( vecForward.dblX, vecForward.dblY );

                return { dblLength == 0 ? vecRight : Vec3{ vecForward.dblY / dblLength, -vecForward.dblX / dblLength, 0 }, { 0, 0, 1 } };
            }
            case SpriteOrientation::Oriented:
            {
                const auto Rotation = BrushTransform_t::Rotation( { angAngles.dblZ, angAngles.dblX, angAngles.dblY } );

                return { Rotation.Apply( { 0, -1, 0 } ), Rotation.Apply( { 0, 0, 1 } ) };
            }
            case SpriteOrientation::ViewParallelOriented:
            {
                const auto dblCosine = std::cos( angAngles.dblZ * RADIANS );
                const auto dblSine = std::sin( angAngles.dblZ * RADIANS );

                return { vecRight * dblCosine + vecUp * dblSine, vecUp * dblCosine - vecRight * dblSine };
            }
            case SpriteOrientation::ViewParallel:
                return { vecRight, vecUp };
            }

            return { vecRight, vecUp };
        }

        struct SpriteFrameChoice_t
        {
            const SpritePreviewFrame_t *pFrame;
            double dblDelay;
        };

        SpriteFrameChoice_t ChooseSpriteFrame( const PointSpriteView_t &Sprite, EntityId ID, double dblNow )
        {
            const auto &FramesValue = Sprite.pPreview->FramesValue;
            const auto iInitial = std::min( Sprite.iInitialFrame, FramesValue.size() - 1 );
            const double dblIdle = std::numeric_limits<double>::infinity();

            if ( FramesValue.size() == 1 || !std::isfinite( Sprite.dblFrameRate ) || Sprite.dblFrameRate <= 0 )
                return { &FramesValue[iInitial], dblIdle };

            const auto fnEndTime = [&]( const SpritePreviewFrame_t &Frame )
            {
                return Frame.dblGroupSeconds + double( Frame.nStandaloneFrames ) / Sprite.dblFrameRate;
            };

            const double dblPeriod = fnEndTime( FramesValue.back() );

            if ( !( dblPeriod > 0 ) || !std::isfinite( dblPeriod ) )
                return { &FramesValue[iInitial], dblIdle };

            double dblPhase = iInitial ? fnEndTime( FramesValue[iInitial - 1] ) : 0;

            if ( Sprite.pPreview->bRandomSync )
            {
                const double dblOffset = double( ( ID.nNumber * 2654435761ULL ) % 65536 ) / 65536;
                dblPhase = std::fmod( dblPhase + dblPeriod * dblOffset, dblPeriod );
            }

            const double dblRemainder = std::fmod( dblNow + dblPhase, dblPeriod );
            const double dblElapsed = dblRemainder < 0 ? dblRemainder + dblPeriod : dblRemainder;
            const auto Frame = std::upper_bound( FramesValue.begin(), FramesValue.end(), dblElapsed,
                                                 [&]( double dblTime, const SpritePreviewFrame_t &Candidate )
                                                 {
                                                     return dblTime < fnEndTime( Candidate );
                                                 } );

            if ( Frame == FramesValue.end() )
                return { &FramesValue.front(), fnEndTime( FramesValue.front() ) };

            return { &*Frame, fnEndTime( *Frame ) - dblElapsed };
        }

        double ImageAlpha( const QImage &Image, double dblU, double dblV, bool bFilter, const Vec3 *pAdditiveTint = nullptr )
        {
            const double dblX = dblU * Image.width() - ( bFilter ? 0.5 : 0.0 );
            const double dblY = dblV * Image.height() - ( bFilter ? 0.5 : 0.0 );
            const int iLeft = int( std::floor( dblX ) );
            const int iTop = int( std::floor( dblY ) );
            const auto fnAlpha = [&]( int iPx, int iPy )
            {
                const auto iColor = Image.pixel( std::clamp( iPx, 0, Image.width() - 1 ), std::clamp( iPy, 0, Image.height() - 1 ) );

                if ( pAdditiveTint && qRed( iColor ) * pAdditiveTint->dblX + qGreen( iColor ) * pAdditiveTint->dblY + qBlue( iColor ) * pAdditiveTint->dblZ == 0 )
                    return 0.0;

                return double( qAlpha( iColor ) );
            };

            const double dblCoverage = fnAlpha( iLeft, iTop );

            if ( !bFilter )
                return dblCoverage;

            return std::lerp( std::lerp( dblCoverage, fnAlpha( iLeft + 1, iTop ), dblX - iLeft ),
                              std::lerp( fnAlpha( iLeft, iTop + 1 ), fnAlpha( iLeft + 1, iTop + 1 ), dblX - iLeft ), dblY - iTop );
        }

        std::optional<double> StudioDepth( const PointEntityView_t &Point, const PickRay_t &Ray, bool bTextured, bool bFilter, double dblSeconds, bool bExteriorOnly )
        {
            const auto &Studio = *Point.Studio;
            const auto Pose = Studio.Pose( dblSeconds );

            if ( !BoundsDepth( Studio.PosedBounds( Pose, Point.vecOrigin ), Ray ) )
                return {};

            std::optional<double> Nearest;
            Studio.VisitMeshes( [&]( const StudioMesh_t &Mesh, const StudioTexture_t *pTexture )
                                {
                                    for ( std::size_t iLoopIndex = 0; iLoopIndex < Mesh.Triangles.size(); iLoopIndex += 3 )
                                    {
                                        const auto *pTriangle = Mesh.Triangles.data() + iLoopIndex;
                                        const auto fnVertex = [&]( int iInnerIndex )
                                        {
                                            return Pose[pTriangle[iInnerIndex].iBone].Apply( ToWorld( pTriangle[iInnerIndex].vecPosition ) ) + Point.vecOrigin;
                                        };

                                        const auto vecA = fnVertex( 0 );
                                        const auto vecAb = fnVertex( 1 ) - vecA;
                                        const auto vecAc = fnVertex( 2 ) - vecA;
                                        const auto vecP = Cross( Ray.vecDirection, vecAc );
                                        const auto dblDeterminant = Dot( vecAb, vecP );

                                        if ( ( bExteriorOnly ? dblDeterminant : std::abs( dblDeterminant ) ) < 1e-10 )
                                            continue;

                                        const auto vecFromA = Ray.vecOrigin - vecA;
                                        const auto vecQ = Cross( vecFromA, vecAb );
                                        const auto dblU = Dot( vecFromA, vecP ) / dblDeterminant;
                                        const auto dblV = Dot( Ray.vecDirection, vecQ ) / dblDeterminant;
                                        const auto dblDistance = Dot( vecAc, vecQ ) / dblDeterminant;

                                        if ( dblU < 0 || dblV < 0 || dblU + dblV > 1 || dblDistance < Ray.dblNearClip || dblDistance > Ray.dblFarClip ||
                                             ( Nearest && dblDistance >= *Nearest ) )
                                            continue;

                                        if ( bTextured && pTexture && pTexture->bMasked )
                                        {
                                            const auto UV = QPointF( pTriangle[0].Texel ) * ( 1 - dblU - dblV ) +
                                                            QPointF( pTriangle[1].Texel ) * dblU + QPointF( pTriangle[2].Texel ) * dblV;

                                            if ( ImageAlpha( pTexture->Image, UV.x() / pTexture->Image.width(), UV.y() / pTexture->Image.height(), bFilter ) < 127.5 )
                                                continue;
                                        }

                                        Nearest = dblDistance;
                                    }
                                } );

            return Nearest;
        }

        std::optional<double> SpriteDepth( const SpriteViewportFrame_t &Frame, const PointSpriteView_t &Sprite,
                                           const PickRay_t &Ray, bool bFilter )
        {
            const auto vecRight = Frame.Corners[1] - Frame.Corners[0];
            const auto vecDown = Frame.Corners[3] - Frame.Corners[0];
            const auto vecNormal = Cross( vecRight, vecDown );
            const double dblSlope = Dot( vecNormal, Ray.vecDirection );

            if ( std::abs( dblSlope ) < 1e-12 )
                return {};

            const double dblDepth = Dot( vecNormal, Frame.Corners[0] - Ray.vecOrigin ) / dblSlope;

            if ( dblDepth < Ray.dblNearClip || dblDepth > Ray.dblFarClip )
                return {};

            const auto vecRelative = Ray.vecOrigin + Ray.vecDirection * dblDepth - Frame.Corners[0];
            const double dblU = Dot( vecRelative, vecRight ) / Dot( vecRight, vecRight );
            const double dblV = Dot( vecRelative, vecDown ) / Dot( vecDown, vecDown );

            if ( !( dblU >= 0 && dblU <= 1 && dblV >= 0 && dblV <= 1 ) )
                return {};

            if ( Sprite.pPreview->Format == SpriteTextureFormat::AlphaTest && ImageAlpha( *Frame.pImage, dblU, dblV, bFilter ) < 127.5 )
                return {};

            const auto pTint = Sprite.DrawBlend() == SpriteBlend::Additive ? &Sprite.vecColor : nullptr;

            return ImageAlpha( *Frame.pImage, dblU, dblV, bFilter, pTint ) > 0 ? std::optional{ dblDepth } : std::nullopt;
        }

        std::optional<double> DecalDepth( const DecalView_t &Decal, const PickRay_t &Ray, bool bFilter )
        {
            const auto dblSlope = Dot( Decal.vecNormal, Ray.vecDirection );

            if ( dblSlope >= -1e-12 || Decal.PolygonValue.size() < 3 || Decal.Image.isNull() )
                return {};

            const auto dblDepth = Dot( Decal.vecNormal, Decal.PolygonValue.front().vecPosition - Ray.vecOrigin ) / dblSlope;

            if ( dblDepth < Ray.dblNearClip || dblDepth > Ray.dblFarClip )
                return {};

            const auto vecPosition = Ray.vecOrigin + Ray.vecDirection * dblDepth;

            for ( std::size_t iLoopIndex = 0; iLoopIndex < Decal.PolygonValue.size(); ++iLoopIndex )
            {
                const auto vecFirst = Decal.PolygonValue[iLoopIndex].vecPosition;
                const auto vecNext = Decal.PolygonValue[( iLoopIndex + 1 ) % Decal.PolygonValue.size()].vecPosition;

                if ( Dot( Cross( vecNext - vecFirst, vecPosition - vecFirst ), Decal.vecNormal ) < -1e-8 )
                    return {};
            }

            const auto vecRelative = vecPosition - Decal.vecOrigin;
            const double dblU = 0.5 + Dot( vecRelative, Decal.vecRight ) / Decal.Image.width();
            const double dblV = 0.5 + Dot( vecRelative, Decal.vecDown ) / Decal.Image.height();

            return ImageAlpha( Decal.Image, std::clamp( dblU, 0.0, 1.0 ), std::clamp( dblV, 0.0, 1.0 ), bFilter ) > 0
                       ? std::optional{ dblDepth }
                       : std::nullopt;
        }

        std::optional<RaySurface_t> VisibleBrushSurface( const ViewState_t &View, const CBrush &Brush, const PickRay_t &Ray )
        {
            const auto Surface = FirstBrushSurface( Brush, Ray, View.FilledCamera() );

            if ( Surface && VisibleMaterialFace( Brush.Faces()[Surface->iFace], View.Preferences ) )
                return Surface;

            return {};
        }

        std::optional<double> EdgeDepth( const CBrush &Brush, const ViewState_t &View, QPointF Pixel, QSize Size, const PickRay_t &Ray )
        {
            std::optional<double> Nearest;

            for ( const auto &Face : Brush.Faces() )
            {
                for ( std::size_t iLoopIndex = 0; iLoopIndex < Face.Winding.size(); ++iLoopIndex )
                {
                    const auto iFirst = Face.Winding[iLoopIndex];
                    const auto iSecond = Face.Winding[( iLoopIndex + 1 ) % Face.Winding.size()];

                    if ( iFirst >= iSecond )
                        continue;

                    const auto vecA = Brush.Vertices()[iFirst];
                    const auto vecB = Brush.Vertices()[iSecond];
                    const auto Start = View.ScreenAt( ToVector( vecA ), Size );
                    const auto Line = View.ScreenAt( ToVector( vecB ), Size ) - Start;
                    const double dblLengthSquared = QPointF::dotProduct( Line, Line );
                    const double dblT = dblLengthSquared ? std::clamp( QPointF::dotProduct( Pixel - Start, Line ) / dblLengthSquared, 0.0, 1.0 ) : 0;
                    const auto Offset = Pixel - ( Start + Line * dblT );
                    const double dblDepth = Dot( vecA + ( vecB - vecA ) * dblT - Ray.vecOrigin, Ray.vecDirection );

                    if ( QPointF::dotProduct( Offset, Offset ) <= 16 && dblDepth >= Ray.dblNearClip && dblDepth <= Ray.dblFarClip && ( !Nearest || dblDepth < *Nearest ) )
                        Nearest = dblDepth;
                }
            }

            return Nearest;
        }
    }

    std::shared_ptr<const SpritePreview_t> MakeSpritePreview( const GoldSrcSprite_t &Sprite, bool bGrayscale )
    {
        auto pPreview = std::make_shared<SpritePreview_t>();
        pPreview->Orientation = Sprite.Orientation;
        pPreview->Format = Sprite.Format;
        pPreview->bRandomSync = Sprite.bRandomSync;
        double dblGroupSeconds = 0;
        std::size_t nStandaloneFrames = 0;
        std::size_t nDecodedBytes = 0;
        const auto fnAppend = [&]( const SpriteFrame_t &Frame, double dblSeconds )
        {
            if ( !Frame.nWidth || Frame.nWidth > MAX_SPRITE_DIMENSION || !Frame.nHeight || Frame.nHeight > MAX_SPRITE_DIMENSION ||
                 Frame.RGBAValue.size() != std::size_t( Frame.nWidth ) * Frame.nHeight * 4 ||
                 Frame.RGBAValue.size() > MAX_SPRITE_DECODED_BYTES - nDecodedBytes || pPreview->FramesValue.size() >= MAX_SPRITE_FRAMES )
                return false;

            auto Image = QImage( Frame.RGBAValue.data(), int( Frame.nWidth ), int( Frame.nHeight ), QImage::Format_RGBA8888 ).copy();

            if ( Image.isNull() )
                return false;

            if ( bGrayscale )
            {
                for ( int iY = 0; iY < Image.height(); ++iY )
                {
                    auto pPixel = Image.scanLine( iY );

                    for ( int iX = 0; iX < Image.width(); ++iX, pPixel += 4 )
                    {
                        const auto iShade = std::max( { pPixel[0], pPixel[1], pPixel[2] } );
                        pPixel[0] = pPixel[1] = pPixel[2] = iShade;
                    }
                }
            }

            nDecodedBytes += Frame.RGBAValue.size();
            pPreview->FramesValue.push_back( { { Frame.iOriginX, Frame.iOriginY }, std::move( Image ), dblSeconds, nStandaloneFrames } );

            return true;
        };

        for ( const auto &Entry : Sprite.FramesValue )
        {
            if ( const auto *pFrame = std::get_if<SpriteFrame_t>( &Entry ) )
            {
                ++nStandaloneFrames;

                if ( !fnAppend( *pFrame, dblGroupSeconds ) )
                    return {};
            }
            else
            {
                const auto &Group = std::get<SpriteGroup_t>( Entry );

                if ( Group.FramesValue.empty() || Group.FramesValue.size() != Group.CumulativeEndSeconds.size() )
                    return {};

                double dblPrevious = 0;

                for ( std::size_t iLoopIndex = 0; iLoopIndex < Group.FramesValue.size(); ++iLoopIndex )
                {
                    const double dblEnd = Group.CumulativeEndSeconds[iLoopIndex];

                    if ( !std::isfinite( dblEnd ) || dblEnd <= dblPrevious || !fnAppend( Group.FramesValue[iLoopIndex], dblGroupSeconds + dblEnd ) )
                        return {};

                    dblPrevious = dblEnd;
                }

                dblGroupSeconds += dblPrevious;
            }
        }

        return pPreview->FramesValue.empty() ? std::shared_ptr<const SpritePreview_t>{} : pPreview;
    }

    QVector3D ViewState_t::CameraForward() const
    {
        const double dblHorizontal = std::cos( dblPitch * RADIANS );

        return { float( dblHorizontal * std::cos( dblYaw * RADIANS ) ), float( dblHorizontal * std::sin( dblYaw * RADIANS ) ),
                 float( std::sin( dblPitch * RADIANS ) ) };
    }

    QVector3D ViewState_t::RightAxis() const
    {
        if ( ProjectionValue != Projection::Camera && OrthoWorkplane )
            return ToVector( ProjectionValue == Projection::Front ? OrthoWorkplane->vecYAxis : OrthoWorkplane->vecXAxis );

        switch ( ProjectionValue )
        {
        case Projection::Camera:
            return { float( std::sin( dblYaw * RADIANS ) ), float( -std::cos( dblYaw * RADIANS ) ), 0 };
        case Projection::Front:
            return { 0, 1, 0 };
        default:
            return { 1, 0, 0 };
        }
    }

    QVector3D ViewState_t::UpAxis() const
    {
        if ( ProjectionValue != Projection::Camera && OrthoWorkplane )
            return ToVector( ProjectionValue == Projection::Top ? OrthoWorkplane->vecYAxis : OrthoWorkplane->vecZAxis );

        switch ( ProjectionValue )
        {
        case Projection::Camera:
            return QVector3D::crossProduct( RightAxis(), CameraForward() );
        case Projection::Top:
            return { 0, 1, 0 };
        default:
            return { 0, 0, 1 };
        }
    }

    QVector3D ViewState_t::WorldAt( QPointF Pixel, QSize Size ) const
    {
        return vecCenter + RightAxis() * float( ( Pixel.x() - Size.width() * 0.5 ) / dblZoom ) + UpAxis() * float( ( Size.height() * 0.5 - Pixel.y() ) / dblZoom );
    }

    BrushTransform_t ViewState_t::WorldToGrid() const
    {
        if ( ProjectionValue == Projection::Camera || !OrthoWorkplane )
            return {};

        return WorldToGrid( *OrthoWorkplane );
    }

    BrushTransform_t ViewState_t::WorldToGrid( const BrushTransform_t &Frame )
    {
        return { { Frame.vecXAxis.dblX, Frame.vecYAxis.dblX, Frame.vecZAxis.dblX }, { Frame.vecXAxis.dblY, Frame.vecYAxis.dblY, Frame.vecZAxis.dblY }, { Frame.vecXAxis.dblZ, Frame.vecYAxis.dblZ, Frame.vecZAxis.dblZ }, { -Dot( Frame.vecOffset, Frame.vecXAxis ), -Dot( Frame.vecOffset, Frame.vecYAxis ), -Dot( Frame.vecOffset, Frame.vecZAxis ) } };
    }

    Vec3 ViewState_t::GridCoordinates( Vec3 vecPosition ) const
    {
        return ProjectionValue != Projection::Camera && OrthoWorkplane ? WorldToGrid().Apply( vecPosition ) : vecPosition;
    }

    Vec3 ViewState_t::GridPosition( Vec3 vecCoordinates ) const
    {
        return ProjectionValue != Projection::Camera && OrthoWorkplane ? OrthoWorkplane->Apply( vecCoordinates ) : vecCoordinates;
    }

    Bounds_t ViewState_t::TransformBounds( Bounds_t Bounds, const BrushTransform_t &Transform )
    {
        const auto vecStart = Transform.Apply( Bounds.vecMins );
        Bounds_t ResultValue{ vecStart, vecStart };

        for ( const double dblX : { Bounds.vecMins.dblX, Bounds.vecMaxs.dblX } )
            for ( const double dblY : { Bounds.vecMins.dblY, Bounds.vecMaxs.dblY } )
                for ( const double dblZ : { Bounds.vecMins.dblZ, Bounds.vecMaxs.dblZ } )
                {
                    const auto vecP = Transform.Apply( { dblX, dblY, dblZ } );

                    for ( auto pAxis : { &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ } )
                    {
                        ResultValue.vecMins.*pAxis = std::min( ResultValue.vecMins.*pAxis, vecP.*pAxis );
                        ResultValue.vecMaxs.*pAxis = std::max( ResultValue.vecMaxs.*pAxis, vecP.*pAxis );
                    }
                }

        return ResultValue;
    }

    Bounds_t ViewState_t::GridBounds( Bounds_t World ) const
    {
        return OrthoWorkplane ? TransformBounds( World, WorldToGrid() ) : World;
    }

    Bounds_t ViewState_t::WorldBounds( Bounds_t Local ) const
    {
        return OrthoWorkplane ? TransformBounds( Local, *OrthoWorkplane ) : Local;
    }

    QRectF ViewState_t::GridRect( Bounds_t Local, QSize Size ) const
    {
        return QRectF( ScreenAt( ToVector( GridPosition( Local.vecMins ) ), Size ), ScreenAt( ToVector( GridPosition( Local.vecMaxs ) ), Size ) ).normalized();
    }

    QPointF ViewState_t::ScreenAt( QVector3D vecWorld, QSize Size ) const
    {
        const QVector3D vecDelta = vecWorld - vecCenter;

        return { Size.width() * 0.5 + dblZoom * QVector3D::dotProduct( vecDelta, RightAxis() ),
                 Size.height() * 0.5 - dblZoom * QVector3D::dotProduct( vecDelta, UpAxis() ) };
    }

    Vec3 ViewState_t::PointOnHandlePlane( QPointF Pixel, QSize Size, Vec3 vecAnchor ) const
    {
        if ( ProjectionValue != Projection::Camera )
            return ToWorld( WorldAt( Pixel, Size ) );

        const auto Ray = PickRay( *this, Pixel, Size );
        const auto dblDepth = Dot( vecAnchor - Ray.vecOrigin, ToWorld( CameraForward() ) );

        return Ray.vecOrigin + Ray.vecDirection * dblDepth;
    }

    std::optional<Vec3> ViewState_t::IntersectPlane( QPointF Pixel, QSize Size, Plane_t Plane ) const
    {
        if ( Size.isEmpty() )
            return {};

        const auto Ray = PickRay( *this, Pixel, Size );
        const double dblSlope = Dot( Plane.vecNormal, Ray.vecDirection );

        if ( std::abs( dblSlope ) < 1e-7 )
            return {};

        const double dblDistance = ( Plane.dblDistance - Dot( Plane.vecNormal, Ray.vecOrigin ) ) / dblSlope;

        if ( ProjectionValue == Projection::Camera && ( dblDistance < Ray.dblNearClip || dblDistance > Ray.dblFarClip ) )
            return {};

        return Ray.vecOrigin + Ray.vecDirection * dblDistance;
    }

    std::optional<Vec3> ViewState_t::BlockPlaneHit( QPointF Pixel, QSize Size, const BrushTransform_t &Frame ) const
    {
        const auto &vecNormal = Frame.vecZAxis;
        const auto Hit = IntersectPlane( Pixel, Size, { vecNormal, Dot( vecNormal, Frame.vecOffset ) } );

        if ( !Hit || !IsFinite( *Hit ) )
            return {};

        const auto vecForward = ToWorld( CameraForward() );
        const auto vecOffset = *Hit - ToWorld( vecCameraPosition );
        const auto vecRay = OrthoCamera() ? vecForward : vecOffset;

        // Peter: At grazing angles a single pixel can otherwise span most of the view distance.
        if ( Dot( vecOffset, vecForward ) <= 0 || std::abs( Dot( vecRay, vecNormal ) ) <= 0.01 * std::sqrt( Dot( vecRay, vecRay ) ) )
            return {};

        return Hit;
    }

    std::optional<Vec3> ViewState_t::NearestEdgePoint( Vec3 vecStart, Vec3 vecEnd, QPointF Pixel, QSize Size ) const
    {
        if ( Size.isEmpty() || ProjectionValue != Projection::Camera )
            return {};

        double dblFirst = 0;
        double dblLast = 1;

        const auto fnClip = [&]( double dblA, double dblB, double dblMin, double dblMax )
        {
            if ( dblA == dblB )
                return dblA >= dblMin && dblA <= dblMax;

            const double dblLeft = ( dblMin - dblA ) / ( dblB - dblA );
            const double dblRight = ( dblMax - dblA ) / ( dblB - dblA );
            dblFirst = std::max( dblFirst, std::min( dblLeft, dblRight ) );
            dblLast = std::min( dblLast, std::max( dblLeft, dblRight ) );

            return dblFirst <= dblLast;
        };

        // Peter: Clip depth before projection. An endpoint can be behind the eye while the edge is visible.
        const auto vecForward = ToWorld( CameraForward() );
        const auto vecEye = ToWorld( vecCameraPosition );
        const double dblStart = Dot( vecStart - vecEye, vecForward );
        const double dblEnd = Dot( vecEnd - vecEye, vecForward );
        const auto Ray = PickRay( *this, Pixel, Size );

        if ( !fnClip( dblStart, dblEnd, Ray.dblNearClip, Ray.dblFarClip ) )
            return {};

        const auto vecSpan = vecEnd - vecStart;
        const auto vecA = vecStart + vecSpan * dblFirst;
        const auto vecB = vecStart + vecSpan * dblLast;
        const double dblDepthA = std::clamp( Dot( vecA - vecEye, vecForward ), Ray.dblNearClip, Ray.dblFarClip );
        const double dblDepthB = std::clamp( Dot( vecB - vecEye, vecForward ), Ray.dblNearClip, Ray.dblFarClip );
        const auto Start = ProjectHandle( *this, vecA - vecEye, dblDepthA, Size );
        const auto End = ProjectHandle( *this, vecB - vecEye, dblDepthB, Size );
        dblFirst = 0;
        dblLast = 1;

        if ( !fnClip( Start.x(), End.x(), 0, Size.width() ) || !fnClip( Start.y(), End.y(), 0, Size.height() ) )
            return {};

        const auto Span = End - Start;
        const double dblLengthSquared = QPointF::dotProduct( Span, Span );

        if ( dblLengthSquared == 0 )
            return dblDepthA <= dblDepthB ? vecA : vecB;

        double dblFraction = std::clamp( QPointF::dotProduct( Pixel - Start, Span ) / dblLengthSquared, dblFirst, dblLast );

        // Peter: A screen-space fraction interpolates reciprocal depth in perspective.
        if ( !OrthoCamera() )
            dblFraction = dblFraction * dblDepthA / ( ( 1 - dblFraction ) * dblDepthB + dblFraction * dblDepthA );

        return vecA + ( vecB - vecA ) * dblFraction;
    }

    QPointF ViewState_t::BlockHeightPerPixel( QPointF Pixel, QSize Size, Vec3 vecBase, Vec3 vecNormal, bool bProjectVertical ) const
    {
        const auto Ray = PickRay( *this, Pixel, Size );
        const auto vecForward = ToWorld( CameraForward() );
        const double dblDepth = Dot( vecBase - Ray.vecOrigin, vecForward );
        const double dblHalfWidth = OrthoCamera() ? dblOrthoHalfWidth : dblDepth * PerspectiveHalfWidthAtUnitDepth( Preferences );
        const double dblUnitsPerPixel = 2.0 * dblHalfWidth / Size.width();

        // Peter: Remove perspective motion along the release ray before projecting the normal onto the screen.
        if ( bProjectVertical || std::abs( vecNormal.dblZ ) < 0.999999 )
        {
            if ( !OrthoCamera() )
                vecNormal = vecNormal - Ray.vecDirection * Dot( vecNormal, vecForward );

            const QPointF Direction( Dot( vecNormal, ToWorld( RightAxis() ) ), -Dot( vecNormal, ToWorld( UpAxis() ) ) );
            const double dblLength = std::hypot( Direction.x(), Direction.y() );

            if ( dblLength >= 0.15 )
                return Direction * ( dblUnitsPerPixel / dblLength );
        }

        return { 0, -dblUnitsPerPixel };
    }

    std::optional<QPointF> ViewState_t::HandleScreenPosition( Vec3 vecPosition, QSize Size ) const
    {
        if ( ProjectionValue != Projection::Camera )
            return ScreenAt( ToVector( vecPosition ), Size );

        const auto vecOffset = vecPosition - ToWorld( vecCameraPosition );
        const auto dblDepth = Dot( vecOffset, ToWorld( CameraForward() ) );
        const double dblNearClip = OrthoCamera() ? dblOrthoHalfWidth - ORTHOGRAPHIC_DEPTH : CAMERA_NEAR_CLIP;
        const double dblFarClip = OrthoCamera() ? dblOrthoHalfWidth + ORTHOGRAPHIC_DEPTH : Preferences.dblFarClip;

        if ( Size.isEmpty() || dblDepth < dblNearClip || dblDepth > dblFarClip )
            return {};

        return ProjectHandle( *this, vecOffset, dblDepth, Size );
    }

    std::vector<GizmoHandle_t> ViewState_t::GizmoHandles( const CDocument &, QSize Size ) const
    {
        if ( ProjectionValue != Projection::Camera || Tool != ViewTool::Selection || !Overlay.GizmoPivot || !Preferences.bWorldBuilding || !Preferences.bShowGizmo )
            return {};

        const auto vecPivot = *Overlay.GizmoPivot;
        const auto Center = HandleScreenPosition( vecPivot, Size );
        const double dblLengthPixels = std::clamp( 0.40 * std::min( Size.width(), Size.height() ), 96.0, 300.0 );
        constexpr double dblMargin = 112;
        const auto vecAllowed = Overlay.GizmoModeValue == GizmoMode::Pivot ? Vec3{ 1, 1, 1 } : Preferences.AllowedAxes();
        const auto vecForward = ToWorld( CameraForward() );
        const auto vecOffset = vecPivot - ToWorld( vecCameraPosition );
        const double dblDepth = Dot( vecOffset, vecForward );

        if ( !Center || !IsFinite( vecPivot ) || !( dblDepth > 0 ) ||
             !QRectF( QPointF(), Size ).adjusted( -dblMargin, -dblMargin, dblMargin, dblMargin ).contains( *Center ) )
            return {};

        const auto vecSight = OrthoCamera() ? vecForward : vecOffset * ( 1.0 / std::sqrt( Dot( vecOffset, vecOffset ) ) );
        const double dblHalfWidth = OrthoCamera() ? dblOrthoHalfWidth : dblDepth * PerspectiveHalfWidthAtUnitDepth( Preferences );
        const double dblUnit = 2.0 * dblHalfWidth / Size.width();

        if ( !std::isfinite( dblUnit ) || dblUnit <= 0 )
            return {};

        constexpr Vec3 Mask[] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
        const auto &Basis = Overlay.GizmoBasis;
        const Vec3 Axes[] = { Basis.vecXAxis, Basis.vecYAxis, Basis.vecZAxis };
        constexpr GizmoHandle AxisHandles[] = { GizmoHandle::X, GizmoHandle::Y, GizmoHandle::Z };
        constexpr GizmoHandle Planes[] = { GizmoHandle::YZ, GizmoHandle::XZ, GizmoHandle::XY };
        std::vector<GizmoHandle_t> Handles;
        Handles.reserve( 6 );

        if ( Overlay.GizmoModeValue == GizmoMode::Rotate )
        {
            constexpr int SEGMENTS = 128;
            const double dblRadius = OrthoCamera() ? 0.82 * dblLengthPixels * dblUnit : std::min( 0.82 * dblLengthPixels * dblUnit, 0.38 * dblDepth );

            for ( int i = 0; i < 3; ++i )
            {
                const auto vecNormal = Axes[i];

                if ( !Dot( vecAllowed, Mask[i] ) )
                    continue;

                const auto vecU = Axes[( i + 1 ) % 3] * dblRadius;
                const auto vecV = Axes[( i + 2 ) % 3] * dblRadius;
                GizmoHandle_t Ring{ AxisHandles[i], { vecNormal, Dot( vecPivot, vecNormal ) }, Mask[i], {}, {} };
                Ring.Polygon.reserve( SEGMENTS );

                for ( int j = 0; j < SEGMENTS; ++j )
                {
                    const double dblAngle = j * 2.0 * std::numbers::pi / SEGMENTS;
                    const auto Pixel = HandleScreenPosition( vecPivot + vecU * std::cos( dblAngle ) + vecV * std::sin( dblAngle ), Size );

                    if ( !Pixel )
                        break;

                    Ring.Polygon.append( *Pixel - *Center );
                }

                // Peter: At grazing angles a ray can miss the ring plane. Drag along its near-side tangent instead.
                if ( std::abs( Dot( vecSight, vecNormal ) ) < 0.20 )
                {
                    const auto vecTangent = Cross( vecSight, vecNormal );
                    const QPointF Direction( Dot( vecTangent, ToWorld( RightAxis() ) ), -Dot( vecTangent, ToWorld( UpAxis() ) ) );
                    Ring.RotationPerPixel = Direction * ( 180.0 * dblUnit / ( std::numbers::pi * dblRadius ) );
                }

                if ( Ring.Polygon.size() == SEGMENTS )
                    Handles.push_back( std::move( Ring ) );
            }

            return Handles;
        }

        const bool bScaling = Overlay.GizmoModeValue == GizmoMode::Scale;
        const auto fnSquare = []( QPointF At )
        {
            return QPolygonF{ At + QPointF( -7, -7 ), At + QPointF( 7, -7 ), At + QPointF( 7, 7 ), At + QPointF( -7, 7 ) };
        };

        if ( bScaling && Overlay.ScaleHandles[3] && vecAllowed == Vec3{ 1, 1, 1 } )
            Handles.push_back( { GizmoHandle::Uniform, { vecSight, Dot( vecPivot, vecSight ) }, { 1, 1, 1 }, {}, fnSquare( {} ) } );

        // Peter: The square is on the world plane. Keep its actual projected corners for picking.
        for ( int i = 0; !bScaling && i < 3; ++i )
        {
            const auto vecNormal = Axes[i];

            if ( !Dot( vecAllowed, Mask[( i + 1 ) % 3] ) || !Dot( vecAllowed, Mask[( i + 2 ) % 3] ) )
                continue;

            const bool bDragging = Overlay.bDragging && Overlay.Highlight == Planes[i];

            if ( std::abs( Dot( vecSight, vecNormal ) ) < ( bDragging ? 0.08 : 0.20 ) )
                continue;

            const auto vecU = Axes[( i + 1 ) % 3];
            const auto vecV = Axes[( i + 2 ) % 3];
            const Plane_t Plane{ vecNormal, Dot( vecPivot, vecNormal ) };
            GizmoHandle_t Handle{ Planes[i], Plane, Mask[( i + 1 ) % 3] + Mask[( i + 2 ) % 3], {}, {} };

            for ( const auto Corner : { QPointF( 19, 19 ), QPointF( 43, 19 ), QPointF( 43, 43 ), QPointF( 19, 43 ) } )
            {
                const auto Point = HandleScreenPosition( vecPivot + ( vecU * Corner.x() + vecV * Corner.y() ) * ( dblUnit * dblLengthPixels / 100.0 ), Size );

                if ( !Point || QLineF( *Center, *Point ).length() > dblLengthPixels )
                    break;

                Handle.Polygon.append( *Point - *Center );
            }

            if ( Handle.Polygon.size() != 4 )
                continue;

            const auto U = Handle.Polygon[1] - Handle.Polygon[0];
            const auto V = Handle.Polygon[3] - Handle.Polygon[0];

            if ( std::abs( U.x() * V.y() - U.y() * V.x() ) >= ( bDragging ? 40 : 120 ) )
                Handles.push_back( std::move( Handle ) );
        }

        for ( int i = 0; i < 3; ++i )
        {
            if ( !Dot( vecAllowed, Mask[i] ) || ( bScaling && !Overlay.ScaleHandles[i] ) )
                continue;

            const auto vecAxis = Axes[i];
            auto vecNormal = vecSight - vecAxis * Dot( vecSight, vecAxis );
            const double dblLength = std::sqrt( Dot( vecNormal, vecNormal ) );

            const double dblMinimum = Overlay.bDragging && Overlay.Highlight == AxisHandles[i] ? 0.08 : 0.30;

            if ( dblLength < dblMinimum )
                continue;

            vecNormal = vecNormal * ( 1.0 / dblLength );

            // Peter: Project the direction at the pivot, so foreshortening never enlarges a nearby arrow.
            auto vecDirection = vecAxis;

            if ( !OrthoCamera() )
                vecDirection = vecDirection - vecOffset * ( Dot( vecAxis, vecForward ) / dblDepth );

            const QPointF Direction( Dot( vecDirection, ToWorld( RightAxis() ) ), -Dot( vecDirection, ToWorld( UpAxis() ) ) );
            const double dblPixels = std::hypot( Direction.x(), Direction.y() );

            if ( dblPixels < dblMinimum )
                continue;

            const auto Along = Direction / dblPixels;
            const QPointF Across( -Along.y(), Along.x() );
            const auto Tip = Along * ( dblLengthPixels * std::clamp( dblPixels, 0.48, 1.0 ) );
            const Plane_t Plane{ vecNormal, Dot( vecPivot, vecNormal ) };

            if ( bScaling )
            {
                Handles.push_back( { AxisHandles[i], Plane, Mask[i], QLineF( Along * 15, Tip ), fnSquare( Tip ) } );
                continue;
            }

            const auto Base = Tip - Along * 23;
            Handles.push_back( { AxisHandles[i], Plane, Mask[i], QLineF( Along * 15, Base ), { Base + Across * 9, Tip, Base - Across * 9 } } );
        }

        return Handles;
    }

    std::optional<Vec3> ViewState_t::GizmoHit( QPointF Pixel, QSize Size, Plane_t Plane ) const
    {
        if ( Size.isEmpty() || !std::isfinite( Pixel.x() ) || !std::isfinite( Pixel.y() ) )
            return {};

        const auto Ray = PickRay( *this, Pixel, Size );

        if ( std::abs( Dot( Ray.vecDirection, Plane.vecNormal ) ) < 0.08 * std::sqrt( Dot( Ray.vecDirection, Ray.vecDirection ) ) )
            return {};

        const auto Hit = IntersectPlane( Pixel, Size, Plane );

        if ( !Hit || !IsFinite( *Hit ) || Dot( *Hit - Ray.vecOrigin, Ray.vecDirection ) <= 0 )
            return {};

        return Hit;
    }

    QMatrix4x4 ViewState_t::ViewProjection( QSize Size ) const
    {
        QMatrix4x4 Matrix;
        const float flWidth = float( std::max( Size.width(), 1 ) );
        const float flHeight = float( std::max( Size.height(), 1 ) );

        if ( ProjectionValue == Projection::Camera )
        {
            if ( OrthoCamera() )
            {
                const float flHalfWidth = float( dblOrthoHalfWidth );
                const float flHalfHeight = flHalfWidth * flHeight / flWidth;
                Matrix.ortho( -flHalfWidth, flHalfWidth, -flHalfHeight, flHalfHeight,
                              flHalfWidth - ORTHOGRAPHIC_DEPTH, flHalfWidth + ORTHOGRAPHIC_DEPTH );
            }
            else
            {
                const float flHalfWidth = CAMERA_NEAR_CLIP * PerspectiveHalfWidthAtUnitDepth( Preferences );
                const float flHalfHeight = flHalfWidth * flHeight / flWidth;
                Matrix.frustum( -flHalfWidth, flHalfWidth, -flHalfHeight, flHalfHeight,
                                CAMERA_NEAR_CLIP, float( Preferences.dblFarClip ) );
            }

            Matrix.lookAt( vecCameraPosition, vecCameraPosition + CameraForward(), UpAxis() );
        }
        else
        {
            const float flHalfWidth = flWidth / float( 2.0 * dblZoom );
            const float flHalfHeight = flHeight / float( 2.0 * dblZoom );
            Matrix.ortho( -flHalfWidth, flHalfWidth, -flHalfHeight, flHalfHeight, -ORTHOGRAPHIC_DEPTH, ORTHOGRAPHIC_DEPTH );
            Matrix.lookAt( {}, -QVector3D::crossProduct( RightAxis(), UpAxis() ), UpAxis() );
            Matrix.translate( -vecCenter );
        }

        return Matrix;
    }

    void ViewState_t::ZoomAt( double dblScale, QPointF Pixel, QSize Size )
    {
        if ( ProjectionValue == Projection::Camera || !std::isfinite( dblScale ) )
            return;

        const QVector3D vecAnchor = WorldAt( Pixel, Size );
        dblZoom = std::clamp( dblScale, MIN_ZOOM, MAX_ZOOM );
        vecCenter += vecAnchor - WorldAt( Pixel, Size );
    }

    void ViewState_t::PanBy( QPointF PixelDelta )
    {
        vecCenter -= RightAxis() * float( PixelDelta.x() / dblZoom );
        vecCenter += UpAxis() * float( PixelDelta.y() / dblZoom );
    }

    void ViewState_t::SetCameraPose( const CameraPose_t &Pose )
    {
        vecCameraPosition = Pose.vecPosition;
        dblYaw = Pose.dblYaw;
        dblPitch = Pose.dblPitch;
    }

    Vec3 ViewState_t::TowardEye( Vec3 vecPosition ) const
    {
        const auto vecOffset = ToWorld( vecCameraPosition ) - vecPosition;

        if ( !OrthoCamera() )
            return vecOffset;

        const auto vecForward = ToWorld( CameraForward() );

        return vecForward * ( Dot( vecOffset, vecForward ) + dblOrthoHalfWidth - ORTHOGRAPHIC_DEPTH );
    }

    void ViewState_t::ZoomOrthoCamera( double dblHalfWidth )
    {
        const double dblNext = std::clamp( dblHalfWidth, double( CAMERA_NEAR_CLIP ), double( ORTHOGRAPHIC_DEPTH ) );
        vecCameraPosition += CameraForward() * float( dblOrthoHalfWidth - dblNext );
        dblOrthoHalfWidth = dblNext;
    }

    void ViewState_t::ChangeCameraMode( DisplayMode Mode, const CDocument &Document, QSize Size )
    {
        const bool bWasOrtho = OrthoCamera();

        if ( bWasOrtho && Mode != DisplayMode::OrthoTexturedShaded )
            SetCameraPose( PerspectivePose );

        ProjectionValue = Projection::Camera;
        DisplayModeValue = Mode;

        if ( bWasOrtho || !OrthoCamera() )
            return;

        PerspectivePose = CameraPose();

        auto Perspective = *this;
        Perspective.DisplayModeValue = DisplayMode::ShadedTextured;
        const QPointF Pixel( Size.width() * 0.5, Size.height() * 0.5 );
        double dblFocusDepth = 256.0;

        if ( !Perspective.PickPointEntity( Document, Pixel, Size, pPreviewClock->Seconds(), false, &dblFocusDepth ) )
            if ( const auto Face = Perspective.PickFace( Document, Pixel, Size ) )
                dblFocusDepth = Dot( Face->vecPoint - ToWorld( vecCameraPosition ), ToWorld( CameraForward() ) );

        dblOrthoHalfWidth = std::clamp( dblFocusDepth * PerspectiveHalfWidthAtUnitDepth( Preferences ),
                                        double( CAMERA_NEAR_CLIP ), double( ORTHOGRAPHIC_DEPTH ) );
        vecCameraPosition += CameraForward() * float( dblFocusDepth - dblOrthoHalfWidth );
    }

    void ViewState_t::RotateBy( QPointF PixelDelta )
    {
        const double dblDegreesPerPixel = 0.25 * Preferences.dblMouseSensitivity;
        const double dblVertical = Preferences.bReverseMouseY ? PixelDelta.y() : -PixelDelta.y();
        TurnBy( -PixelDelta.x() * dblDegreesPerPixel, dblVertical * dblDegreesPerPixel );
    }

    void ViewState_t::TurnBy( double dblYawDelta, double dblPitchDelta )
    {
        const auto vecPreviousForward = CameraForward();
        dblYaw = std::remainder( dblYaw + dblYawDelta, 360.0 );
        dblPitch = std::clamp( dblPitch + dblPitchDelta, -89.0, 89.0 );

        if ( OrthoCamera() )
            vecCameraPosition += ( vecPreviousForward - CameraForward() ) * float( dblOrthoHalfWidth );
    }

    void ViewState_t::MoveBy( double dblRight, double dblUp, double dblForward )
    {
        vecCameraPosition += RightAxis() * float( dblRight ) + UpAxis() * float( dblUp );

        if ( OrthoCamera() )
            ZoomOrthoCamera( dblOrthoHalfWidth - dblForward );
        else
            vecCameraPosition += CameraForward() * float( dblForward );
    }

    void ViewState_t::DragCamera( QPointF Delta, bool bLeft, bool bRight, bool bShift )
    {
        if ( bRight && ( bLeft || bShift ) )
            MoveBy( Delta.x(), 0, -Delta.y() );
        else if ( bRight )
            MoveBy( Delta.x(), -Delta.y(), 0 );
        else if ( bLeft )
            RotateBy( Delta );
    }

    double ViewState_t::TravelDistance( double dblElapsed ) const
    {
        const double dblAcceleration = Preferences.dblTimeToTopSpeed;

        if ( dblAcceleration <= 0.0 )
            return dblElapsed * Preferences.dblForwardSpeed;

        const double dblRamp = std::min( dblElapsed, dblAcceleration );

        return Preferences.dblForwardSpeed * ( dblRamp * dblRamp / ( 2 * dblAcceleration ) + dblElapsed - dblRamp );
    }

    double ViewState_t::SnapCoordinate( double dblValue ) const
    {
        const int iStep = SnapStep();

        return std::round( dblValue / iStep ) * iStep;
    }

    QVector3D ViewState_t::Snap( QVector3D vecPoint ) const
    {
        const auto vecP = GridCoordinates( ToWorld( vecPoint ) );

        return ToVector( GridPosition( { SnapCoordinate( vecP.dblX ), SnapCoordinate( vecP.dblY ), SnapCoordinate( vecP.dblZ ) } ) );
    }

    Vec3 ViewState_t::PlanarTranslation( Vec3 vecDelta, Vec3 vecAnchor, bool bSnapToGrid ) const
    {
        const auto fnAlong = [&]( Vec3 vecAxis )
        {
            double dblOffset = Dot( vecDelta, vecAxis );

            if ( dblOffset != 0 && bSnapToGrid )
            {
                const auto vecOrigin = ProjectionValue != Projection::Camera && OrthoWorkplane ? OrthoWorkplane->vecOffset : Vec3{};
                const double dblStart = Dot( vecAnchor - vecOrigin, vecAxis );
                dblOffset = SnapCoordinate( dblStart + dblOffset ) - dblStart;
            }

            return vecAxis * dblOffset;
        };

        if ( ProjectionValue != Projection::Camera && OrthoWorkplane )
            return fnAlong( ProjectionValue == Projection::Front ? OrthoWorkplane->vecYAxis : OrthoWorkplane->vecXAxis ) + fnAlong( ProjectionValue == Projection::Top ? OrthoWorkplane->vecYAxis : OrthoWorkplane->vecZAxis );

        return fnAlong( ToWorld( RightAxis() ) ) + fnAlong( ToWorld( UpAxis() ) );
    }

    BrushTransform_t ViewState_t::SelectionRotation( Vec3 angDegrees, Vec3 vecPivot, Bounds_t Bounds, bool bSnapToGrid ) const
    {
        auto Rotation = BrushTransform_t::Rotation( angDegrees, vecPivot );

        if ( !bSnapToGrid )
            return Rotation;

        constexpr std::array AXES{ &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ };
        const int iStep = SnapStep();
        const auto fnOnGrid = [iStep, Bounds]( double Vec3::*pAxis )
        {
            return std::remainder( Bounds.vecMins.*pAxis, iStep ) == 0 && std::remainder( Bounds.vecMaxs.*pAxis, iStep ) == 0;
        };

        for ( std::size_t iLoopIndex = 0; iLoopIndex < AXES.size(); ++iLoopIndex )
        {
            const auto pFirst = AXES[( iLoopIndex + 1 ) % AXES.size()];
            const auto pSecond = AXES[( iLoopIndex + 2 ) % AXES.size()];

            if ( std::abs( std::remainder( angDegrees.*AXES[iLoopIndex], 180.0 ) ) == 90 && angDegrees.*pFirst == 0 && angDegrees.*pSecond == 0 &&
                 fnOnGrid( pFirst ) && fnOnGrid( pSecond ) )
            {
                for ( auto pAxis : { pFirst, pSecond } )
                    Rotation.vecOffset.*pAxis -= std::remainder( Rotation.vecOffset.*pAxis, iStep );

                break;
            }
        }

        return Rotation;
    }

    double ViewState_t::PresetZoom( int iDigit )
    {
        return std::ldexp( 1.0, iDigit == 0 ? 4 : std::clamp( iDigit, 1, 9 ) - 6 );
    }

    bool ViewState_t::InOrthoPickBounds( const Bounds_t &Bounds, QPointF Pixel, QSize Size ) const
    {
        return GridRect( GridBounds( Bounds ), Size ).adjusted( -4, -4, 4, 4 ).contains( Pixel );
    }

    void ViewState_t::OutlineMembers( const CDocument &Document, const std::vector<MapMemberID> &Members, QSize Size )
    {
        CandidateOutline.clear();
        const double dblTime = RenderedMotionSeconds.value_or( EntityMotionSeconds() );

        for ( auto Member : Members )
        {
            const CBrush *pBrush = nullptr;
            std::optional<CBrush> Box;
            std::optional<BrushTransform_t> Pose;

            if ( auto pID = std::get_if<ObjectID_t>( &Member ) )
            {
                pBrush = Document.FindBrush( *pID );
                Pose = PickPose( *this, *pID, dblTime );
            }
            else if ( pPointEntities )
            {
                const auto &Points = pPointEntities->Points;
                const auto Point = std::ranges::find( Points, std::get<EntityId>( Member ), &PointEntityView_t::ID );

                if ( Point != Points.end() )
                {
                    Box = CBrush::FromBox( Point->Bounds.vecMins, Point->Bounds.vecMaxs );

                    if ( Box )
                        pBrush = &*Box;
                }
            }

            if ( !pBrush )
                continue;

            for ( const auto &Face : pBrush->Faces() )
            {
                std::optional<QPointF> Last;

                for ( std::size_t i = 0; i <= Face.Winding.size(); ++i )
                {
                    const auto vecPoint = pBrush->Vertices()[Face.Winding[i % Face.Winding.size()]];
                    const auto Pixel = HandleScreenPosition( Pose ? Pose->Apply( vecPoint ) : vecPoint, Size );

                    if ( Last && Pixel && *Pixel != *Last )
                        CandidateOutline.emplace_back( *Last, *Pixel );

                    Last = Pixel;
                }
            }
        }
    }

    std::vector<ObjectID_t> ViewState_t::Hits( const CDocument &Document, QPointF Pixel, QSize Size, bool bIncludeInteriors, ObjectDepths *pDepths ) const
    {
        if ( Size.isEmpty() )
            return {};

        const bool bPerspective = ProjectionValue == Projection::Camera;
        const auto Ray = PickRay( *this, Pixel, Size );
        const bool bCentersOnly = !bIncludeInteriors && Preferences.bSelectByHandles && ( !bPerspective || DisplayModeValue == DisplayMode::Wireframe );
        const auto ProjectionMatrix = bCentersOnly && bPerspective ? ViewProjection( Size ) : QMatrix4x4{};
        const double dblMotionTime = RenderedMotionSeconds.value_or( EntityMotionSeconds() );
        std::vector<std::pair<double, ObjectID_t>> Ordered;

        for ( const auto &[ID, Brush] : Document.Brushes() )
        {
            if ( !VisibleViewportBrush( *this, ID, Brush ) ||
                 ( !bPerspective && !InOrthoPickBounds( Brush.Bounds(), Pixel, Size ) ) )
                continue;

            const auto Pose = PickPose( *this, ID, dblMotionTime );

            if ( !bCentersOnly && ( bPerspective || bIncludeInteriors || SelectionValue.contains( ID ) ) )
            {
                if ( auto Surface = VisibleBrushSurface( *this, Brush, BrushLocalRay( Ray, Pose ) ) )
                {
                    Ordered.emplace_back( Surface->dblDepth, ID );

                    continue;
                }

                if ( bPerspective )
                    continue;
            }

            auto vecCenterPoint = ( Brush.Bounds().vecMins + Brush.Bounds().vecMaxs ) * 0.5;

            if ( Pose )
                vecCenterPoint = Pose->Apply( vecCenterPoint );

            const auto vecWorld = ToVector( vecCenterPoint );
            const double dblDepth = bPerspective ? QVector3D::dotProduct( vecWorld - vecCameraPosition, CameraForward() )
                                                 : Dot( vecCenterPoint - Ray.vecOrigin, Ray.vecDirection );

            if ( dblDepth >= Ray.dblNearClip && dblDepth <= Ray.dblFarClip )
            {
                QPointF Handle;

                if ( bPerspective )
                {
                    const auto vecClip = ProjectionMatrix * QVector4D( vecWorld, 1 );
                    Handle = { Size.width() * ( 1.0 + vecClip.x() / vecClip.w() ) * 0.5,
                               Size.height() * ( 1.0 - vecClip.y() / vecClip.w() ) * 0.5 };
                }
                else
                {
                    Handle = ScreenAt( vecWorld, Size );
                }

                if ( std::abs( Handle.x() - Pixel.x() ) <= 4 && std::abs( Handle.y() - Pixel.y() ) <= 4 )
                {
                    Ordered.emplace_back( dblDepth, ID );

                    continue;
                }
            }

            if ( !bCentersOnly )
                if ( auto EdgeValue = EdgeDepth( Brush, *this, Pixel, Size, Ray ) )
                    Ordered.emplace_back( *EdgeValue, ID );
        }

        if ( pDepths )
        {
            pDepths->insert( pDepths->end(), Ordered.begin(), Ordered.end() );

            return {};
        }

        std::sort( Ordered.begin(), Ordered.end() );

        std::vector<ObjectID_t> ResultValue;
        ResultValue.reserve( Ordered.size() );

        for ( const auto &Entry : Ordered )
            ResultValue.push_back( Entry.second );

        return ResultValue;
    }

    std::optional<ObjectID_t> ViewState_t::Pick( const CDocument &Document, QPointF Pixel, QSize Size ) const
    {
        if ( Size.isEmpty() )
            return {};

        const auto Ray = PickRay( *this, Pixel, Size );
        std::optional<ObjectID_t> Nearest;
        double dblBest = std::numeric_limits<double>::infinity();
        const double dblMotionTime = RenderedMotionSeconds.value_or( EntityMotionSeconds() );

        for ( const auto &[ID, Brush] : Document.Brushes() )
            if ( VisibleViewportBrush( *this, ID, Brush ) )
                if ( auto Surface = VisibleBrushSurface( *this, Brush, BrushLocalRay( Ray, PickPose( *this, ID, dblMotionTime ) ) );
                     Surface && Surface->dblDepth < dblBest )
                {
                    Nearest = ID;
                    dblBest = Surface->dblDepth;
                }

        return Nearest;
    }

    std::optional<FaceHit> ViewState_t::PickFace( const CDocument &Document, QPointF Pixel, QSize Size, bool bSkipSelected ) const
    {
        if ( Size.isEmpty() || !QRectF( QPointF{}, QSizeF( Size ) ).contains( Pixel ) )
            return {};

        const auto Ray = PickRay( *this, Pixel, Size );
        std::optional<FaceHit> Nearest;
        double dblBest = std::numeric_limits<double>::infinity();
        const double dblMotionTime = RenderedMotionSeconds.value_or( EntityMotionSeconds() );

        for ( const auto &[ID, Brush] : Document.Brushes() )
        {
            if ( !VisibleViewportBrush( *this, ID, Brush ) || ( bSkipSelected && SelectionValue.contains( ID ) ) )
                continue;

            const auto Pose = PickPose( *this, ID, dblMotionTime );
            const auto Surface = VisibleBrushSurface( *this, Brush, BrushLocalRay( Ray, Pose ) );

            if ( !Surface || Surface->dblDepth > dblBest )
                continue;

            const auto vecPoint = Ray.vecOrigin + Ray.vecDirection * Surface->dblDepth;
            Nearest = FaceHit{ { ID, Surface->iFace }, vecPoint, Pose };
            dblBest = Surface->dblDepth;
        }

        return Nearest;
    }

    std::optional<SpriteViewportFrame_t> SpriteViewportFrame( const PointEntityView_t &Point, const ViewState_t &View, double dblSeconds )
    {
        const auto *pSprite = Point.Sprite ? &*Point.Sprite : nullptr;

        if ( !View.Preferences.bShowEntitySprites || !pSprite || !pSprite->pPreview || pSprite->pPreview->FramesValue.empty() || !IsFinite( Point.vecOrigin ) ||
             !std::isfinite( pSprite->dblScale ) || pSprite->dblScale <= 0 || !std::isfinite( pSprite->dblOpacity ) || pSprite->dblOpacity <= 0 ||
             !IsFinite( pSprite->vecColor ) || !IsFinite( pSprite->angAngles ) || !std::isfinite( dblSeconds ) )
            return {};

        const auto [pFrame, dblDelay] = ChooseSpriteFrame( *pSprite, Point.ID, dblSeconds );

        if ( pFrame->Image.isNull() )
            return {};

        const auto [vecRight, vecUp] = SpriteAxes( View, Point.vecOrigin, pSprite->pPreview->Orientation, pSprite->angAngles );
        const auto vecTopLeft = Point.vecOrigin + ( vecRight * pFrame->Origin.x() + vecUp * pFrame->Origin.y() ) * pSprite->dblScale;
        const auto vecTopRight = vecTopLeft + vecRight * ( pFrame->Image.width() * pSprite->dblScale );
        const auto vecDrop = vecUp * ( -pFrame->Image.height() * pSprite->dblScale );

        return SpriteViewportFrame_t{ &pFrame->Image, { vecTopLeft, vecTopRight, vecTopRight + vecDrop, vecTopLeft + vecDrop }, dblDelay };
    }

    bool ViewState_t::ModelInRange( Vec3 vecOrigin ) const
    {
        if ( ProjectionValue != Projection::Camera || Preferences.dblModelDistance <= 0 )
            return true;

        const auto vecDelta = vecOrigin - Vec3{ vecCameraPosition.x(), vecCameraPosition.y(), vecCameraPosition.z() };
        const double dblRange = std::min( Preferences.dblModelDistance, Preferences.dblFarClip );

        return Dot( vecDelta, vecDelta ) <= dblRange * dblRange;
    }

    std::optional<EntityId> ViewState_t::PickPointEntity( const CDocument &Document, QPointF Pixel, QSize Size,
                                                          double dblSpriteSeconds, bool bPreferSelected, double *pHitDepth, ObjectDepths *pDepths ) const
    {
        if ( !pPointEntities || Size.isEmpty() || !QRectF( QPointF{}, QSizeF( Size ) ).contains( Pixel ) )
            return {};

        const bool bCamera = ProjectionValue == Projection::Camera;
        const auto Ray = PickRay( *this, Pixel, Size );
        std::optional<EntityId> Nearest;
        std::optional<FaceID_t> DecalHost;
        bool bSelectedHit = false;
        double dblDepth = std::numeric_limits<double>::infinity();

        for ( const auto &Point : pPointEntities->Points )
        {
            if ( Point.ID.iDocumentID != Document.Version().iDocumentID )
                continue;

            std::optional<double> Candidate;

            if ( bCamera )
            {
                if ( Point.pDecal )
                    Candidate = DecalDepth( *Point.pDecal, Ray, Preferences.bFilterTextures );
                else if ( Point.Sprite && Preferences.bShowEntitySprites )
                {
                    if ( const auto Frame = SpriteViewportFrame( Point, *this, dblSpriteSeconds ) )
                        Candidate = SpriteDepth( *Frame, *Point.Sprite, Ray, Preferences.bFilterTextures );
                }
                else if ( Point.Studio && FilledCamera() && ModelInRange( Point.vecOrigin ) )
                    Candidate = StudioDepth( Point, Ray, TexturedCamera(), Preferences.bFilterTextures, pPreviewClock->ModelSeconds( dblSpriteSeconds ), true );
                else
                    Candidate = BoundsDepth( Point.Bounds, Ray, FilledCamera() );
            }
            else
            {
                const auto dblDistance = Dot( Point.vecOrigin - Ray.vecOrigin, Ray.vecDirection );

                if ( dblDistance >= Ray.dblNearClip && dblDistance <= Ray.dblFarClip )
                {
                    if ( InOrthoPickBounds( Point.Bounds, Pixel, Size ) )
                    {
                        Candidate = dblDistance;
                    }
                    else if ( Preferences.bShowModels2D && Point.Studio )
                    {
                        const auto Bounds = Point.Studio->AnimationBounds( Point.vecOrigin );

                        if ( ( !Bounds || InOrthoPickBounds( *Bounds, Pixel, Size ) ) &&
                             StudioDepth( Point, Ray, false, false, pPreviewClock->ModelSeconds( dblSpriteSeconds ), false ) )
                            Candidate = dblDistance;
                    }
                }
            }

            if ( pDepths && Candidate )
            {
                pDepths->emplace_back( *Candidate, Point.ID );

                continue;
            }

            const bool bPreferred = !bCamera && bPreferSelected && Point.bSelected;

            if ( Candidate && ( bPreferred != bSelectedHit ? bPreferred : *Candidate <= dblDepth ) )
            {
                bSelectedHit = bPreferred;
                Nearest = Point.ID;
                DecalHost = Point.pDecal ? std::optional<FaceID_t>{ { Point.pDecal->Brush, Point.pDecal->iFace } } : std::nullopt;
                dblDepth = *Candidate;
            }
        }

        if ( Nearest && bCamera && DisplayModeValue != DisplayMode::Wireframe )
        {
            if ( const auto Face = PickFace( Document, Pixel, Size ) )
            {
                const double dblWallDepth = Dot( Face->vecPoint - Ray.vecOrigin, Ray.vecDirection ) / Dot( Ray.vecDirection, Ray.vecDirection );

                if ( Face->ID != DecalHost && dblWallDepth < dblDepth )
                    return {};
            }
        }

        if ( Nearest && pHitDepth )
            *pHitDepth = dblDepth;

        return Nearest;
    }
}
