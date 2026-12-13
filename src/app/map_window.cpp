#include "map_window.h"

#include "main_window.h"
#include "map_views.h"

#include <QCloseEvent>
#include <QMenu>
#include <QMoveEvent>
#include <QResizeEvent>
#include <QStyle>

namespace pble
{
    CMapWindow::CMapWindow( CMainWindow &Editor, std::shared_ptr<OpenMap_t> pMap,
                            std::optional<Projection> Independent )
        : m_Editor( Editor ), m_pMap( std::move( pMap ) ),
          m_pViews( Independent ? new MapViews( m_pMap->Editing, *Independent, this )
                                : new MapViews( m_pMap->Editing, this ) ),
          m_bIndependent( Independent.has_value() )
    {
        setAttribute( Qt::WA_DeleteOnClose );
        setWindowIcon( style()->standardIcon( QStyle::SP_FileIcon ) );
        setWidget( m_pViews );

        if ( auto *pMenu = systemMenu() )
        {
            for ( auto *pAction : pMenu->actions() )
            {
                auto Shortcuts = pAction->shortcuts();

                if ( Shortcuts.removeAll( QKeySequence( "Ctrl+W" ) ) )
                    pAction->setShortcuts( Shortcuts );
            }
        }

        setWindowTitle( m_pMap->strTitle + "[*]" );
        setWindowModified( m_pMap->Document.IsModified() );
    }

    CMapWindow::~CMapWindow()
    {
        delete m_pViews;
    }

    void CMapWindow::closeEvent( QCloseEvent *pEvent )
    {
        if ( !m_Editor.CanClose( *this ) )
        {
            pEvent->ignore();

            return;
        }

        m_bClosing = true;
        QMdiSubWindow::closeEvent( pEvent );
        m_bClosing = pEvent->isAccepted();

        if ( m_bClosing )
            m_Editor.UpdateMapTabs();
    }

    void CMapWindow::resizeEvent( QResizeEvent *pEvent )
    {
        QMdiSubWindow::resizeEvent( pEvent );

        if ( !isMinimized() && !isMaximized() )
            m_NormalBounds = geometry();
    }

    void CMapWindow::moveEvent( QMoveEvent *pEvent )
    {
        QMdiSubWindow::moveEvent( pEvent );

        if ( !isMinimized() && !isMaximized() )
            m_NormalBounds = geometry();
    }

    QRect CMapWindow::LayoutGeometry() const
    {
        return m_NormalBounds.isValid() ? m_NormalBounds : geometry();
    }
}
