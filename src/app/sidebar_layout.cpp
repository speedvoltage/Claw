#include "sidebar_layout.h"

#include <QAction>
#include <QDockWidget>
#include <QMainWindow>
#include <QMouseEvent>
#include <QStyle>
#include <QTimer>

#include <algorithm>
#include <numeric>
#include <utility>

namespace pble
{
    namespace
    {
        class CBlankWidget final : public QWidget
        {
        public:
            using QWidget::QWidget;

            QSize sizeHint() const override
            {
                return minimumSize();
            }

            QSize minimumSizeHint() const override
            {
                return minimumSize();
            }
        };
    }

    CSidebarLayout::CSidebarLayout( QMainWindow &Window, QList<QDockWidget *> Panels )
        : QObject( &Window ), m_Window( Window ), m_Panels( std::move( Panels ) ), m_pSpace( new QDockWidget( &Window ) )
    {
        m_pSpace->setObjectName( "SidebarSpace" );
        m_pSpace->setFeatures( QDockWidget::NoDockWidgetFeatures );
        m_pSpace->setAllowedAreas( Qt::RightDockWidgetArea );

        auto *pTitle = new CBlankWidget( m_pSpace );
        pTitle->setFixedSize( 0, 0 );
        m_pSpace->setTitleBarWidget( pTitle );

        auto *pEmpty = new CBlankWidget( m_pSpace );
        pEmpty->setMinimumSize( 1, 1 );
        pEmpty->setSizePolicy( QSizePolicy::Ignored, QSizePolicy::Expanding );
        m_pSpace->setWidget( pEmpty );
        m_pSpace->toggleViewAction()->setVisible( false );
        m_Window.addDockWidget( Qt::RightDockWidgetArea, m_pSpace, Qt::Vertical );

        for ( auto *pPanel : m_Panels )
        {
            pPanel->installEventFilter( this );
            connect( pPanel, &QDockWidget::dockLocationChanged, this, [this]
                     {
                         ScheduleLayout();
                     } );
            connect( pPanel, &QDockWidget::topLevelChanged, this, [this]
                     {
                         ScheduleLayout();
                     } );
        }

        m_pSpace->installEventFilter( this );
        m_Window.installEventFilter( this );
    }

    void CSidebarLayout::Restore( const QVariantMap &Heights )
    {
        m_Window.removeDockWidget( m_pSpace );
        m_Window.addDockWidget( Qt::RightDockWidgetArea, m_pSpace, Qt::Vertical );
        m_pSpace->show();
        m_Heights.clear();

        for ( auto *pPanel : m_Panels )
        {
            const auto strKey = pPanel->objectName();
            const int nHeight = Heights.value( strKey ).toInt();

            if ( nHeight > 0 && nHeight <= QWIDGETSIZE_MAX )
                m_Heights.insert( strKey, nHeight );
        }

        ScheduleLayout();
    }

    bool CSidebarLayout::InSidebar( QDockWidget *pPanel ) const
    {
        return !pPanel->isHidden() && !pPanel->isFloating() && m_Window.dockWidgetArea( pPanel ) == Qt::RightDockWidgetArea;
    }

    void CSidebarLayout::ScheduleLayout()
    {
        if ( m_bScheduled )
            return;

        m_bScheduled = true;
        QTimer::singleShot( 0, this, [this]
                            {
                                m_bScheduled = false;
                                Arrange();
                            } );
    }

    void CSidebarLayout::Arrange()
    {
        if ( !m_Window.isVisible() )
            return;

        QList<QDockWidget *> Visible;

        for ( auto *pPanel : m_Panels )
            if ( InSidebar( pPanel ) )
                Visible.append( pPanel );

        if ( m_pSpace->isHidden() != Visible.isEmpty() )
        {
            m_pSpace->setVisible( !Visible.isEmpty() );
            ScheduleLayout();

            return;
        }

        if ( Visible.isEmpty() )
            return;

        std::ranges::sort( Visible, {}, []( QDockWidget *pPanel )
                           {
                               return pPanel->y();
                           } );

        if ( !m_Window.rect().intersects( m_pSpace->geometry() ) || Visible.back()->y() > m_pSpace->y() )
        {
            m_Window.removeDockWidget( m_pSpace );
            m_Window.splitDockWidget( Visible.back(), m_pSpace, Qt::Vertical );
            m_pSpace->show();
            ScheduleLayout();

            return;
        }

        Visible.removeIf( [this]( QDockWidget *pPanel )
                          {
                              return pPanel->x() != m_pSpace->x() || pPanel->width() != m_pSpace->width();
                          } );

        if ( Visible.isEmpty() )
            return;

        int iAvailable = m_pSpace->height();
        QList<int> Sizes;

        for ( auto *pPanel : Visible )
        {
            iAvailable += pPanel->height();
            const int iPreferred = m_Heights.value( pPanel->objectName(), pPanel->sizeHint().height() ).toInt();
            Sizes.append( std::max( iPreferred, pPanel->minimumSizeHint().height() ) );
        }

        int iSpare = iAvailable - std::accumulate( Sizes.begin(), Sizes.end(), 0 );
        const int iPreferredSpare = m_Heights.isEmpty() ? std::max( 1, iAvailable / 12 ) : 1;

        for ( auto iLoopIndex = Sizes.size(); iSpare < iPreferredSpare && iLoopIndex > 0; --iLoopIndex )
        {
            const int iReducible = Sizes[iLoopIndex - 1] - Visible[iLoopIndex - 1]->minimumSizeHint().height();
            const int iReduction = std::min( iReducible, iPreferredSpare - iSpare );
            Sizes[iLoopIndex - 1] -= iReduction;
            iSpare += iReduction;
        }

        Sizes.append( std::max( 1, iSpare ) );
        Visible.append( m_pSpace );

        for ( qsizetype iLoopIndex = 0; iLoopIndex < Sizes.size(); ++iLoopIndex )
        {
            if ( Visible[iLoopIndex]->height() != Sizes[iLoopIndex] )
            {
                m_Window.resizeDocks( Visible, Sizes, Qt::Vertical );

                return;
            }
        }
    }

    QDockWidget *CSidebarLayout::PanelAbove( QPoint Position ) const
    {
        if ( m_pSpace->isHidden() )
            return nullptr;

        const int iSeparator = m_Window.style()->pixelMetric( QStyle::PM_DockWidgetSeparatorExtent, nullptr, &m_Window );

        for ( auto *pPanel : m_Panels )
        {
            const QRect Rect = pPanel->geometry();

            if ( InSidebar( pPanel ) && Rect.x() == m_pSpace->x() && Rect.width() == m_pSpace->width() &&
                 Position.x() >= Rect.left() && Position.x() <= Rect.right() &&
                 Position.y() > Rect.bottom() && Position.y() <= Rect.bottom() + std::max( 2, iSeparator ) )
                return pPanel;
        }

        return nullptr;
    }

    bool CSidebarLayout::eventFilter( QObject *pObject, QEvent *pEvent )
    {
        switch ( pEvent->type() )
        {
        case QEvent::Move:
        case QEvent::Resize:
        case QEvent::Show:
        case QEvent::Hide:
        case QEvent::LayoutRequest:
            ScheduleLayout();

            break;
        case QEvent::MouseButtonPress:
            if ( pObject == &m_Window )
            {
                auto *pMouse = static_cast<QMouseEvent *>( pEvent );

                if ( pMouse->button() == Qt::LeftButton && ( m_pDragging = PanelAbove( pMouse->position().toPoint() ) ) )
                {
                    for ( auto *pPanel : m_Panels )
                        if ( InSidebar( pPanel ) && !m_Heights.contains( pPanel->objectName() ) )
                            m_Heights.insert( pPanel->objectName(), pPanel->height() );

                    m_iStartY = pMouse->globalPosition().toPoint().y();
                    m_nStartHeight = m_pDragging->height();
                    m_nMaximumDragHeight = m_nStartHeight + std::max( 0, m_pSpace->height() - 1 );
                    m_Window.grabMouse( Qt::SplitVCursor );

                    return true;
                }
            }

            break;
        case QEvent::MouseMove:
        case QEvent::MouseButtonRelease:
            if ( pObject == &m_Window && m_pDragging )
            {
                auto *pMouse = static_cast<QMouseEvent *>( pEvent );
                const int nHeight = m_nStartHeight + pMouse->globalPosition().toPoint().y() - m_iStartY;
                const int iMinimum = m_pDragging->minimumSizeHint().height();
                m_Heights.insert( m_pDragging->objectName(), std::clamp( nHeight, iMinimum, std::max( iMinimum, m_nMaximumDragHeight ) ) );
                Arrange();

                if ( pEvent->type() == QEvent::MouseButtonRelease )
                {
                    m_pDragging = nullptr;
                    m_Window.releaseMouse();
                }

                return true;
            }

            break;
        case QEvent::UngrabMouse:
            m_pDragging = nullptr;

            break;
        default:
            break;
        }

        return false;
    }
}
