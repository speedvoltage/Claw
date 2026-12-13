#pragma once

#include <QFontMetricsF>
#include <QLayout>
#include <QWidget>

namespace pble
{
    struct DialogUnits_t
    {
        explicit DialogUnits_t( QSize Base )
            : dblHorizontal( Base.width() / 4.0 ), dblVertical( Base.height() / 8.0 )
        {
        }

        explicit DialogUnits_t( const QWidget &Widget )
        {
            const QFontMetricsF Metrics( Widget.font() );
            dblHorizontal = Metrics.horizontalAdvance( QStringLiteral( "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz" ) ) / ( 52 * 4 );
            dblVertical = Metrics.height() / 8;
        }

        int X( int iUnits ) const
        {
            return qRound( iUnits * dblHorizontal );
        }

        int Y( int iUnits ) const
        {
            return qRound( iUnits * dblVertical );
        }

        qreal dblHorizontal;
        qreal dblVertical;
    };

    struct StretchEdges_t
    {
        qreal dblLeft{};
        qreal dblRight{};
        qreal dblTop{};
        qreal dblBottom{};
    };

    class CDialogUnitLayout final : public QLayout
    {
    public:
        CDialogUnitLayout( QWidget &Parent, QSize Units, QSize Base = {} )
            : QLayout( &Parent ), m_Units( Units ), m_Base( Base )
        {
            setContentsMargins( 0, 0, 0, 0 );
        }

        ~CDialogUnitLayout() override
        {
            while ( auto *pItem = takeAt( 0 ) )
                delete pItem;
        }

        void Place( QWidget *pWidget, QRect Bounds, StretchEdges_t Stretch = {} )
        {
            addChildWidget( pWidget );
            m_Items.append( { new QWidgetItem( pWidget ), Bounds, Stretch } );
        }

        void addItem( QLayoutItem *pItem ) override
        {
            m_Items.append( { pItem, { QPoint{}, m_Units }, { 0, 1, 0, 1 } } );
        }

        int count() const override
        {
            return static_cast<int>( m_Items.size() );
        }

        QLayoutItem *itemAt( int iLoopIndex ) const override
        {
            return iLoopIndex >= 0 && iLoopIndex < count() ? m_Items[iLoopIndex].pItem : nullptr;
        }

        QLayoutItem *takeAt( int iLoopIndex ) override
        {
            return iLoopIndex >= 0 && iLoopIndex < count() ? m_Items.takeAt( iLoopIndex ).pItem : nullptr;
        }

        QSize minimumSize() const override
        {
            return sizeHint();
        }

        QSize sizeHint() const override
        {
            const auto U = Metrics();

            return { U.X( m_Units.width() ), U.Y( m_Units.height() ) };
        }

        void setGeometry( const QRect &Rect ) override
        {
            QLayout::setGeometry( Rect );
            const auto U = Metrics();
            const auto Extra = parentWidget()->size() - sizeHint();

            for ( const auto &Item : m_Items )
            {
                const auto &R = Item.Bounds;
                const auto &S = Item.Stretch;
                const int iX = U.X( R.x() ) + qRound( Extra.width() * S.dblLeft );
                const int iY = U.Y( R.y() ) + qRound( Extra.height() * S.dblTop );
                const int iRight = ( m_Base.isValid() ? U.X( R.x() ) + U.X( R.width() ) : U.X( R.x() + R.width() ) ) +
                                   qRound( Extra.width() * S.dblRight );
                const int iBottom = ( m_Base.isValid() ? U.Y( R.y() ) + U.Y( R.height() ) : U.Y( R.y() + R.height() ) ) +
                                    qRound( Extra.height() * S.dblBottom );
                const QRect Bounds( iX, iY, iRight - iX, iBottom - iY );

                if ( auto *pWidget = Item.pItem->widget() )
                    pWidget->setGeometry( Bounds );
                else
                    Item.pItem->setGeometry( Bounds );
            }
        }

    private:
        DialogUnits_t Metrics() const
        {
            return m_Base.isValid() ? DialogUnits_t( m_Base ) : DialogUnits_t( *parentWidget() );
        }

        struct Item_t
        {
            QLayoutItem *pItem;
            QRect Bounds;
            StretchEdges_t Stretch;
        };

        QSize m_Units;
        QSize m_Base;
        QList<Item_t> m_Items;
    };
}
