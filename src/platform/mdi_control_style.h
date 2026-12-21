#pragma once

#include <QPainter>
#include <QProxyStyle>
#include <QStyleFactory>
#include <QStyleOptionComplex>

namespace claw
{
    class CMapControlStyle final : public QProxyStyle
    {
    public:
        CMapControlStyle()
            : QProxyStyle( QStyleFactory::create( "Fusion" ) )
        {
        }

        void drawComplexControl( ComplexControl Control, const QStyleOptionComplex *pOption, QPainter *pPainter,
                                 const QWidget *pWidget ) const override
        {
            if ( Control != CC_MdiControls )
            {
                QProxyStyle::drawComplexControl( Control, pOption, pPainter, pWidget );

                return;
            }

            for ( const auto Button : { SC_MdiMinButton, SC_MdiNormalButton, SC_MdiCloseButton } )
            {
                if ( !pOption->subControls.testFlag( Button ) )
                    continue;

                const QRect Bounds = subControlRect( Control, pOption, Button, pWidget );
                const bool bActive = pOption->activeSubControls.testFlag( Button );
                pPainter->save();

                if ( bActive )
                    pPainter->fillRect( Bounds, pOption->palette.highlight() );

                pPainter->setPen( bActive ? pOption->palette.highlightedText().color() : pOption->palette.windowText().color() );
                pPainter->translate( Bounds.center() );

                if ( Button == SC_MdiMinButton )
                {
                    pPainter->drawLine( -4, 3, 4, 3 );
                }
                else if ( Button == SC_MdiNormalButton )
                {
                    pPainter->drawRect( -2, -4, 6, 6 );
                    pPainter->setBrush( bActive ? pOption->palette.highlight() : pOption->palette.window() );
                    pPainter->drawRect( -4, -2, 6, 6 );
                }
                else
                {
                    pPainter->drawLine( -4, -4, 4, 4 );
                    pPainter->drawLine( 4, -4, -4, 4 );
                }

                pPainter->restore();
            }
        }
    };
}
