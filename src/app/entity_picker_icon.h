#pragma once

#include <QPainter>
#include <QPixmap>

namespace claw
{
    inline QPixmap EntityPickerPixmap( qreal dblScale )
    {
        const int iPixels = qRound( 18 * dblScale );
        QPixmap Tip( iPixels, iPixels );
        Tip.setDevicePixelRatio( dblScale );
        Tip.fill( Qt::transparent );
        QPainter Painter( &Tip );
        Painter.setRenderHint( QPainter::Antialiasing );
        Painter.setPen( QPen( QColor( 28, 32, 36 ), 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin ) );
        Painter.setBrush( Qt::white );
        Painter.drawPolygon( QPolygonF{ { 3, 15 }, { 4, 11 }, { 11, 4 }, { 14, 7 }, { 7, 14 } } );
        Painter.setBrush( QColor( 108, 168, 214 ) );
        Painter.drawPolygon( QPolygonF{ { 9, 4 }, { 11, 2 }, { 12, 3 }, { 14, 1 }, { 17, 4 }, { 15, 6 }, { 16, 7 }, { 14, 9 } } );

        return Tip;
    }
}
