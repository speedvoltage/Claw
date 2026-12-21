#include "map_window.h"
#include "keyboard_shortcuts.h"

#include "main_window.h"
#include "map_views.h"

#include <QCloseEvent>
#include <QMenu>
#include <QMoveEvent>
#include <QResizeEvent>
#include <QStyle>

namespace claw
{
    namespace
    {
        void IncludeBounds( std::optional<Bounds_t> &Bounds, const Bounds_t &Member )
        {
            if ( Bounds )
                Bounds->Include( Member );
            else
                Bounds = Member;
        }
    }

    std::optional<Bounds_t> TransformSelectionBounds( const OpenMap_t &Map )
    {
        std::optional<Bounds_t> Bounds;

        for ( const auto ID : Map.Editing.GetSelection() )
            if ( const auto *pBrush = Map.Document.FindBrush( ID ) )
                IncludeBounds( Bounds, pBrush->Bounds() );

        for ( const auto ID : Map.PointSelection )
            if ( const auto *pEntity = Map.Document.FindEntity( ID ) )
                IncludeBounds( Bounds, Map.PointEntityBounds( *pEntity ) );

        return Bounds;
    }

    Bounds_t MapRenderBounds( const OpenMap_t &Map )
    {
        std::optional<Bounds_t> Bounds;

        for ( const auto &[ID, Brush] : Map.Document.Brushes() )
            IncludeBounds( Bounds, Brush.Bounds() );

        for ( const auto &[ID, pEntity] : Map.Document.Entities() )
        {
            if ( pEntity->IsPoint() )
                IncludeBounds( Bounds, Map.PointEntityBounds( *pEntity ) );
        }

        return Bounds.value_or( Bounds_t{} );
    }

    const DecalView_t *SelectedDecal( const OpenMap_t &Map )
    {
        if ( !Map.pPointDisplay || Map.PointSelection.size() != 1 || !Map.Editing.GetSelection().empty() )
            return nullptr;

        const auto Found = std::ranges::find( Map.pPointDisplay->Points, *Map.PointSelection.begin(), &PointEntityView_t::ID );

        return Found == Map.pPointDisplay->Points.end() ? nullptr : Found->pDecal.get();
    }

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

        if ( auto pMenu = systemMenu() )
        {
            for ( auto pAction : pMenu->actions() )
            {
                if ( pAction->shortcuts().contains( QKeySequence( "Ctrl+W" ) ) )
                    BindShortcut( "window.closePane", *pAction );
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
