#include "windows_face_cursor.h"

#include <QApplicationStatic>
#include <QCoreApplication>
#include <QImage>
#include <QPainter>
#include <QRegion>
#include <QScopeGuard>
#include <QtCore/qt_windows.h>

#include <algorithm>

namespace pble
{
    namespace
    {
        struct Arrow_t
        {
            QImage Pixels;
            QPoint Hotspot;
            QRegion Inverted;
        };

        Arrow_t ReadArrow( const QSize Size )
        {
            const HCURSOR pShared = LoadCursorW( nullptr, IDC_ARROW );

            if ( !pShared )
                return {};

            const HCURSOR pSized = static_cast<HCURSOR>( CopyImage( pShared, IMAGE_CURSOR,
                                                                    Size.width(), Size.height(), LR_COPYFROMRESOURCE | LR_COPYRETURNORG ) );

            if ( !pSized )
                return {};

            const auto ReleaseCursor = qScopeGuard( [&]
                                                    {
                                                        if ( pSized != pShared )
                                                            DestroyCursor( pSized );
                                                    } );

            ICONINFO Info{};

            if ( !GetIconInfo( pSized, &Info ) )
                return {};

            const auto ReleaseBitmaps = qScopeGuard( [&]
                                                     {
                                                         DeleteObject( Info.hbmMask );

                                                         if ( Info.hbmColor )
                                                             DeleteObject( Info.hbmColor );
                                                     } );

            const QPoint Hotspot( int( Info.xHotspot ), int( Info.yHotspot ) );

            if ( !Info.hbmColor )
            {
                const QImage Mask = QImage::fromHBITMAP( Info.hbmMask );
                QImage Pixels( Mask.width(), Mask.height() / 2, QImage::Format_ARGB32_Premultiplied );
                QRegion Inverted;

                for ( int iY = 0; iY < Pixels.height(); ++iY )
                {
                    auto *pRow = reinterpret_cast<QRgb *>( Pixels.scanLine( iY ) );

                    for ( int iX = 0; iX < Pixels.width(); ++iX )
                    {
                        const bool bKeepBackground = qRed( Mask.pixel( iX, iY ) ) != 0;
                        const bool bXorWhite = qRed( Mask.pixel( iX, iY + Pixels.height() ) ) != 0;

                        if ( bKeepBackground && bXorWhite )
                            Inverted |= QRect( iX, iY, 1, 1 );

                        pRow[iX] = bXorWhite ? qRgb( 255, 255, 255 ) : ( bKeepBackground ? 0 : qRgb( 0, 0, 0 ) );
                    }
                }

                return { std::move( Pixels ), Hotspot, std::move( Inverted ) };
            }

            Info.fIcon = TRUE;
            const HICON pIcon = CreateIconIndirect( &Info );

            if ( !pIcon )
                return {};

            const QImage Pixels = QImage::fromHICON( pIcon );
            DestroyIcon( pIcon );

            return { Pixels, Hotspot, {} };
        }

        QCursor InvertedCursor( const QImage &Image, const QRegion &Inverted, QPoint Hotspot, qreal dblDpr )
        {
            QImage Bits( Image.size(), QImage::Format_Mono );
            Bits.setColorTable( { qRgb( 255, 255, 255 ), qRgb( 0, 0, 0 ) } );
            Bits.fill( 0 );
            QImage Mask = Bits.copy();

            for ( int iY = 0; iY < Image.height(); ++iY )
                for ( int iX = 0; iX < Image.width(); ++iX )
                {
                    const auto iInk = Image.pixel( iX, iY );

                    if ( Inverted.contains( QPoint( iX, iY ) ) )
                    {
                        Bits.setPixel( iX, iY, 1 );
                    }
                    else if ( qAlpha( iInk ) )
                    {
                        Mask.setPixel( iX, iY, 1 );
                        Bits.setPixel( iX, iY, qGray( iInk ) < 128 ? 1 : 0 );
                    }
                }

            QBitmap Bitmap = QBitmap::fromImage( Bits );
            QBitmap BitmapMask = QBitmap::fromImage( Mask );
            Bitmap.setDevicePixelRatio( dblDpr );
            BitmapMask.setDevicePixelRatio( dblDpr );

            return QCursor( Bitmap, BitmapMask, Hotspot.x(), Hotspot.y() );
        }

        QCursor MakeFaceCursor( qreal dblDpr, void ( *fnDrawBucket )( QPainter & ) )
        {
            const UINT iDpi = UINT( std::max( 1, qRound( dblDpr * 96 ) ) );
            const QSize Size( GetSystemMetricsForDpi( SM_CXCURSOR, iDpi ), GetSystemMetricsForDpi( SM_CYCURSOR, iDpi ) );
            const auto Arrow = ReadArrow( Size );

            if ( Arrow.Pixels.isNull() )
                return Qt::ArrowCursor;

            QRect Ink;

            for ( int iY = 0; iY < Arrow.Pixels.height(); ++iY )
                for ( int iX = 0; iX < Arrow.Pixels.width(); ++iX )
                    if ( qAlpha( Arrow.Pixels.pixel( iX, iY ) ) )
                        Ink |= QRect( iX, iY, 1, 1 );

            if ( Ink.isEmpty() )
                return Qt::ArrowCursor;

            const qreal dblBadgeScale = Size.height() / 32.0;
            const int iPadding = std::max( 1, qRound( dblBadgeScale ) );
            const QRect Bounds = Ink.united( QRect( Arrow.Hotspot, QSize( 1, 1 ) ) );
            const QPoint Hotspot( qCeil( ( Arrow.Hotspot.x() - Bounds.left() + iPadding ) / dblDpr ),
                                  qCeil( ( Arrow.Hotspot.y() - Bounds.top() + iPadding ) / dblDpr ) );
            const QPoint Offset = Hotspot * dblDpr - Arrow.Hotspot;
            const QRect Placed = Ink.translated( Offset );
            const qreal dblBucketLeft = Placed.right() + 1;
            const int iEdge = std::max( { Size.width(), Size.height(), qRound( 32 * dblDpr ),
                                          qCeil( dblBucketLeft + 16 * dblBadgeScale ), Placed.bottom() + 1,
                                          qCeil( Placed.top() + 24 * dblBadgeScale ) } );
            QImage Image( iEdge, iEdge, QImage::Format_ARGB32_Premultiplied );
            Image.fill( Qt::transparent );

            QPainter Painter( &Image );
            Painter.drawImage( Offset, Arrow.Pixels );
            Painter.translate( dblBucketLeft - 12 * dblBadgeScale, Placed.top() - dblBadgeScale );
            Painter.scale( dblBadgeScale, dblBadgeScale );
            fnDrawBucket( Painter );
            Painter.end();

            if ( !Arrow.Inverted.isEmpty() )
                return InvertedCursor( Image, Arrow.Inverted.translated( Offset ), Hotspot * dblDpr, dblDpr );

            Image.setDevicePixelRatio( dblDpr );

            return QCursor( QPixmap::fromImage( Image ), Hotspot.x(), Hotspot.y() );
        }

        Q_APPLICATION_STATIC( WindowsFaceCursors, g_FaceCursors )
    }

    WindowsFaceCursors::WindowsFaceCursors()
    {
        QCoreApplication::instance()->installNativeEventFilter( this );
    }

    WindowsFaceCursors &WindowsFaceCursors::Instance()
    {
        return *g_FaceCursors;
    }

    QCursor WindowsFaceCursors::Cursor( qreal dblDpr, void ( *fnDrawBucket )( QPainter & ) )
    {
        const auto Found = m_Cursors.find( dblDpr );

        if ( Found != m_Cursors.end() )
            return Found->second;

        return m_Cursors.emplace( dblDpr, MakeFaceCursor( dblDpr, fnDrawBucket ) ).first->second;
    }

    bool WindowsFaceCursors::nativeEventFilter( const QByteArray &, void *pMessage, qintptr * )
    {
        const auto iID = static_cast<MSG *>( pMessage )->message;

        if ( ( iID == WM_SETTINGCHANGE || iID == WM_THEMECHANGED ) && !m_Cursors.empty() )
        {
            m_Cursors.clear();

            emit changed();
        }

        return false;
    }
}
