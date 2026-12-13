#pragma once

#include <QObject>
#include <QVariantMap>

class QDockWidget;
class QMainWindow;

namespace pble
{
    class CSidebarLayout final : public QObject
    {
    public:
        CSidebarLayout( QMainWindow &Window, QList<QDockWidget *> Panels );
        void Restore( const QVariantMap &Heights );

        QVariantMap Heights() const
        {
            return m_Heights;
        }

    protected:
        bool eventFilter( QObject *pObject, QEvent *pEvent ) override;

    private:
        void ScheduleLayout();
        void Arrange();
        bool InSidebar( QDockWidget *pPanel ) const;
        QDockWidget *PanelAbove( QPoint Position ) const;

        QMainWindow &m_Window;
        const QList<QDockWidget *> m_Panels;
        QDockWidget *m_pSpace;
        QVariantMap m_Heights;
        QDockWidget *m_pDragging{};
        int m_iStartY{};
        int m_nStartHeight{};
        int m_nMaximumDragHeight{};
        bool m_bScheduled{};
    };
}
