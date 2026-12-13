#include "windows_button_style.h"

#include <QImage>
#include <QPainter>
#include <QProxyStyle>
#include <QPushButton>
#include <QStyleOptionButton>
#include <QStyleOptionToolButton>
#include <QToolButton>
#include <QVariantAnimation>
#include <QtCore/qt_windows.h>

namespace pble
{
    namespace
    {
        qreal HoverAmount( QAbstractButton &Button, QStyle::State State )
        {
            const bool bHot = State.testFlag( QStyle::State_MouseOver );
            const auto Direction = bHot ? QAbstractAnimation::Forward : QAbstractAnimation::Backward;
            constexpr auto NAME = "ProjectWButtonHover";
            auto *pFade = Button.findChild<QVariantAnimation *>( NAME, Qt::FindDirectChildrenOnly );

            if ( !pFade )
            {
                pFade = new QVariantAnimation( &Button );
                pFade->setObjectName( NAME );
                pFade->setStartValue( 0.0 );
                pFade->setEndValue( 1.0 );
                pFade->setDuration( 250 );
                pFade->setDirection( Direction );
                QObject::connect( pFade, &QVariantAnimation::valueChanged, &Button, [&Button]
                                  {
                                      Button.update();
                                  } );
            }

            if ( !State.testFlag( QStyle::State_Enabled ) || State.testFlag( QStyle::State_Sunken ) )
            {
                pFade->stop();
                pFade->setDirection( Direction );
            }
            else if ( pFade->direction() != Direction )
            {
                pFade->setDirection( Direction );
                BOOL iAnimate = FALSE;

                if ( SystemParametersInfoW( SPI_GETCLIENTAREAANIMATION, 0, &iAnimate, 0 ) && iAnimate )
                {
                    if ( pFade->state() != QAbstractAnimation::Running )
                        pFade->start();
                }
                else
                {
                    pFade->stop();
                }
            }

            return pFade->state() == QAbstractAnimation::Running ? pFade->currentValue().toReal() : qreal( bHot );
        }

        template <typename Option, typename Draw>
        void DrawHover( Option OptionValue, QAbstractButton &Button, QPainter &Painter, Draw fnDraw )
        {
            const qreal dblAmount = HoverAmount( Button, OptionValue.state );

            if ( !OptionValue.state.testFlag( QStyle::State_Enabled ) || OptionValue.state.testFlag( QStyle::State_Sunken ) )
            {
                fnDraw( OptionValue, Painter );

                return;
            }

            OptionValue.styleObject = nullptr;

            if ( dblAmount <= 0 || dblAmount >= 1 )
            {
                OptionValue.state.setFlag( QStyle::State_MouseOver, dblAmount >= 1 );
                fnDraw( OptionValue, Painter );

                return;
            }

            const qreal dblScale = Painter.device()->devicePixelRatioF();
            const auto fnImageFor = [&]( bool bHot )
            {
                QImage Image( ( QSizeF( OptionValue.rect.size() ) * dblScale ).toSize(), QImage::Format_ARGB32_Premultiplied );
                Image.setDevicePixelRatio( dblScale );
                Image.fill( Qt::transparent );

                QPainter Target( &Image );
                Target.setFont( Painter.font() );
                Target.translate( -OptionValue.rect.topLeft() );
                OptionValue.state.setFlag( QStyle::State_MouseOver, bHot );
                fnDraw( OptionValue, Target );

                return Image;
            };

            auto Blended = fnImageFor( false );
            const auto Hovered = fnImageFor( true );
            const int iWeight = qRound( 256 * dblAmount );
            auto *pIdleBytes = Blended.bits();
            const auto *pHotBytes = Hovered.constBits();

            for ( qsizetype iLoopIndex = 0; iLoopIndex < Blended.sizeInBytes(); ++iLoopIndex )
                pIdleBytes[iLoopIndex] = static_cast<uchar>( ( pIdleBytes[iLoopIndex] * ( 256 - iWeight ) + pHotBytes[iLoopIndex] * iWeight + 128 ) / 256 );

            Painter.drawImage( OptionValue.rect.topLeft(), Blended );
        }

        class CWindowsButtonStyle final : public QProxyStyle
        {
        public:
            using QProxyStyle::QProxyStyle;

            void drawControl( ControlElement Element, const QStyleOption *pOption, QPainter *pPainter,
                              const QWidget *pWidget ) const override
            {
                if ( Element == CE_PushButton )
                {
                    const auto *pOpt = qstyleoption_cast<const QStyleOptionButton *>( pOption );
                    auto *pPush = qobject_cast<QPushButton *>( pOption->styleObject );

                    if ( pOpt && pPush )
                    {
                        DrawHover( *pOpt, *pPush, *pPainter, [&]( const auto &State, QPainter &Target )
                                   {
                                       QProxyStyle::drawControl( Element, &State, &Target, pWidget );
                                   } );

                        return;
                    }
                }

                QProxyStyle::drawControl( Element, pOption, pPainter, pWidget );
            }

            void drawComplexControl( ComplexControl Control, const QStyleOptionComplex *pOption, QPainter *pPainter,
                                     const QWidget *pWidget ) const override
            {
                if ( Control == CC_ComboBox )
                {
                    const auto *pCombo = qstyleoption_cast<const QStyleOptionComboBox *>( pOption );

                    if ( pCombo && !pCombo->editable && pCombo->frame && ( pCombo->state & State_Enabled ) )
                    {
                        auto Field = *pCombo;
                        Field.editable = true;
                        QProxyStyle::drawComplexControl( Control, &Field, pPainter, pWidget );

                        return;
                    }
                }

                if ( Control == CC_ToolButton )
                {
                    const auto *pOpt = qstyleoption_cast<const QStyleOptionToolButton *>( pOption );
                    auto *pTool = qobject_cast<QToolButton *>( pOption->styleObject );

                    if ( pOpt && pTool )
                    {
                        DrawHover( *pOpt, *pTool, *pPainter, [&]( const auto &State, QPainter &Target )
                                   {
                                       QProxyStyle::drawComplexControl( Control, &State, &Target, pWidget );
                                   } );

                        return;
                    }
                }

                QProxyStyle::drawComplexControl( Control, pOption, pPainter, pWidget );
            }
        };
    }

    QStyle *WindowsButtonStyle( QStyle *pTheme )
    {
        return pTheme ? new CWindowsButtonStyle( pTheme ) : nullptr;
    }
}
