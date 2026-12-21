#include "map_views.h"
#include "editor_options.h"
#include "keyboard_shortcuts.h"
#include "../render/brush_viewport.h"

#include <QApplication>
#include <QDialog>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMouseEvent>
#include <QPushButton>
#include <QScreen>
#include <QVBoxLayout>
#include <QVariantAnimation>

namespace claw
{
    namespace
    {
        class CObjectList final : public QListWidget
        {
        public:
            using QListWidget::QListWidget;

            void Expand( QPoint Center )
            {
                doItemsLayout();
                auto pMotion = new QVariantAnimation( this );
                pMotion->setDuration( 120 );
                pMotion->setStartValue( 0.0 );
                pMotion->setEndValue( 1.0 );
                QVector<QPoint> Positions;

                for ( int i = 0; i < count(); ++i )
                    Positions.push_back( visualItemRect( item( i ) ).topLeft() );

                const auto Start = viewport()->mapFromGlobal( Center ) - QPoint( gridSize().width(), gridSize().height() ) / 2;
                connect( pMotion, &QVariantAnimation::valueChanged, this, [this, Start, Positions]( const QVariant &Progress )
                         {
                             if ( viewMode() != IconMode )
                                 return;

                             for ( int i = 0; i < count(); ++i )
                                 setPositionForIndex( Start + ( Positions[i] - Start ) * Progress.toDouble(), model()->index( i, 0 ) );
                         } );
                pMotion->start( QAbstractAnimation::DeleteWhenStopped );
            }

            bool eventFilter( QObject *pObject, QEvent *pEvent ) override
            {
                if ( pEvent->type() == QEvent::KeyPress && qobject_cast<QLineEdit *>( pObject ) )
                {
                    auto pKey = static_cast<QKeyEvent *>( pEvent );

                    if ( pKey->key() == Qt::Key_Up || pKey->key() == Qt::Key_Down )
                    {
                        keyPressEvent( pKey );

                        return true;
                    }
                }

                return QListWidget::eventFilter( pObject, pEvent );
            }
        };
    }

    void MapViews::PrepareObjectsAction( int iPane, QPoint Position )
    {
        m_fnChooseObjects = {};
        const auto &Pane = m_Panes[iPane];

        if ( Pane.State.ProjectionValue != Projection::Camera )
            return;

        auto Hits = ObjectsAt( iPane, Pane.pViewport->mapFromGlobal( Position ) );

        if ( Hits.empty() )
            return;

        // Peter: The normal context menu may acquire a surface before a command runs.
        m_fnChooseObjects = [this, iPane, Position, Hits = std::move( Hits ), Version = m_Document.Version(),
                             Brushes = m_Editing.GetSelection(), Points = m_Editing.SelectedPoints(), Pivot = m_Editing.CustomPivot()]() mutable
        {
            if ( Version != m_Document.Version() || m_Tool != ViewTool::Selection || iPane != m_iActive )
                return;

            m_Editing.SetSelection( std::move( Brushes ), false, std::move( Points ) );

            if ( Pivot )
                m_Editing.SetPivot( Pivot );

            ShowObjectChooser( iPane, Position, std::move( Hits ) );
        };
    }

    void MapViews::AddObjectsAction( QMenu &Menu )
    {
        if ( !m_fnChooseObjects )
            return;

        Menu.addAction( tr( "Objects Under Cursor..." ), this, std::exchange( m_fnChooseObjects, {} ) );
        Menu.addSeparator();
    }

    void MapViews::ShowObjectChooser( int iPane, QPoint Position, std::vector<ObjectHit_t> Hits )
    {
        if ( Hits.size() == 1 )
        {
            SelectHits( Hits, { 0 }, false, false );

            return;
        }

        auto pPopup = new QDialog( this, Qt::Popup );
        pPopup->setObjectName( "ObjectsUnderCursor" );
        pPopup->setAttribute( Qt::WA_DeleteOnClose );
        pPopup->setAttribute( Qt::WA_NoMouseReplay );
        ApplyDialogStyle( *pPopup );

        auto pLayout = new QVBoxLayout( pPopup );
        pLayout->setContentsMargins( 5, 5, 5, 5 );
        auto pRow = new QHBoxLayout;
        auto pAll = new QPushButton( pPopup );
        auto pSwitch = new QPushButton( tr( "List" ), pPopup );
        auto pSearch = new QLineEdit( pPopup );
        auto pList = new CObjectList( pPopup );
        pAll->setAutoDefault( false );
        pSwitch->setAutoDefault( false );
        pSearch->setPlaceholderText( tr( "Filter by class, targetname or ID" ) );
        pSearch->installEventFilter( pList );
        pList->setMouseTracking( true );
        pList->setSelectionMode( QAbstractItemView::SingleSelection );
        pList->setEditTriggers( QAbstractItemView::NoEditTriggers );
        pRow->addWidget( pAll, 1 );
        pRow->addWidget( pSwitch );
        pLayout->addLayout( pRow );
        pLayout->addWidget( pSearch );
        pLayout->addWidget( pList );

        const auto Screen = QGuiApplication::screenAt( Position );
        const auto Area = ( Screen ? Screen : screen() )->availableGeometry().adjusted( 4, 4, -4, -4 );
        const int nCount = int( Hits.size() );
        const int nColumns = nCount == 4 ? 2 : std::min( 3, nCount );
        const auto Font = pList->fontMetrics();
        int nWidth = 120;

        for ( const auto &Hit : Hits )
            nWidth = std::max( nWidth, Font.horizontalAdvance( Hit.strLabel ) + 44 );

        const QSize Cell( nWidth, Font.height() + 38 );
        const QSize Grid( nColumns * Cell.width() + 20, ( ( nCount + nColumns - 1 ) / nColumns ) * Cell.height() + 54 );
        const bool bGrid = nCount <= 9 && nWidth <= 285 && Area.size().expandedTo( Grid ) == Area.size();
        auto pHits = std::make_shared<const std::vector<ObjectHit_t>>( std::move( Hits ) );
        const auto fnLayout = [=]( bool bTiles )
        {
            pSearch->setVisible( !bTiles );
            pSwitch->setVisible( bTiles );
            pList->setViewMode( bTiles ? QListView::IconMode : QListView::ListMode );
            pList->setMovement( QListView::Static );
            pList->setHorizontalScrollBarPolicy( Qt::ScrollBarAlwaysOff );
            pList->setVerticalScrollBarPolicy( bTiles ? Qt::ScrollBarAlwaysOff : Qt::ScrollBarAsNeeded );
            pList->setGridSize( bTiles ? Cell : QSize{} );
            pList->setWrapping( bTiles );
            pList->setResizeMode( QListView::Adjust );
            pList->setIconSize( QSize( 20, 20 ) );

            for ( int i = 0; i < nCount; ++i )
            {
                const auto &Hit = pHits->at( i );
                auto pItem = pList->item( i );

                if ( !pItem )
                    pItem = new QListWidgetItem( QIcon( Hit.bEntity ? ":/toolbar/entity.png" : ":/toolbar/block.png" ), {}, pList );

                auto strText = QStringLiteral( "%1. %2" ).arg( i + 1 ).arg( Hit.strLabel );

                if ( !bTiles )
                    strText += QStringLiteral( "   (%1, %2, %3)" ).arg( Hit.vecCenter.dblX ).arg( Hit.vecCenter.dblY ).arg( Hit.vecCenter.dblZ );

                pItem->setText( strText );
                pItem->setToolTip( strText );
            }

            const auto Size = bTiles ? Grid : QSize( std::clamp( nWidth + 175, 380, 600 ), 350 ).boundedTo( Area.size() );
            pPopup->setFixedSize( Size );
            pPopup->move( std::clamp( Position.x() - Size.width() / 2, Area.left(), Area.right() + 1 - Size.width() ),
                          std::clamp( Position.y() - Size.height() / 2, Area.top(), Area.bottom() + 1 - Size.height() ) );
            ( bTiles ? static_cast<QWidget *>( pList ) : pSearch )->setFocus();
        };

        const auto fnFilter = [=]( const QString &strText )
        {
            int nFound = 0;
            int iFirst = -1;

            for ( int i = 0; i < nCount; ++i )
            {
                const bool bMatch = pHits->at( i ).strLabel.contains( strText, Qt::CaseInsensitive );
                pList->item( i )->setHidden( !bMatch );

                if ( bMatch && nFound++ == 0 )
                    iFirst = i;
            }

            pAll->setEnabled( nFound > 0 );
            pAll->setText( ( strText.isEmpty() ? tr( "Select all here (%1)" ) : tr( "Select matches (%1)" ) ).arg( nFound ) );
            pList->setCurrentRow( iFirst );
        };

        const auto fnSelect = [this, pList, pPopup, pHits, Version = m_Document.Version()]( bool bAll )
        {
            std::vector<int> Indices;

            for ( int i = 0; i < pList->count(); ++i )
                if ( !pList->item( i )->isHidden() && ( bAll || i == pList->currentRow() ) )
                    Indices.push_back( i );

            if ( Indices.empty() )
                return;

            const bool bAdd = GestureActive( "drag.toggle", QApplication::keyboardModifiers() );
            pPopup->accept();

            if ( m_Document.Version() == Version && m_Tool == ViewTool::Selection )
                SelectHits( *pHits, Indices, bAdd, bAdd && !bAll );
        };

        connect( pSwitch, &QPushButton::clicked, pPopup, [fnLayout]
                 {
                     fnLayout( false );
                 } );
        connect( pSearch, &QLineEdit::textChanged, pPopup, fnFilter );
        connect( pSearch, &QLineEdit::returnPressed, pPopup, [fnSelect]
                 {
                     fnSelect( false );
                 } );
        connect( pAll, &QPushButton::clicked, pPopup, [fnSelect]
                 {
                     fnSelect( true );
                 } );
        connect( pList, &QListWidget::itemEntered, pPopup, [pList]( auto pItem )
                 {
                     pList->setCurrentItem( pItem );
                 } );
        connect( pList, &QListWidget::itemClicked, pPopup, [fnSelect]
                 {
                     fnSelect( false );
                 } );
        connect( pList, &QListWidget::itemActivated, pPopup, [fnSelect]
                 {
                     fnSelect( false );
                 } );
        connect( pList, &QListWidget::currentRowChanged, pPopup, [this, iPane, pHits]( int iRow )
                 {
                     auto &Pane = m_Panes[iPane];

                     if ( iRow < 0 )
                         Pane.State.CandidateOutline.clear();
                     else
                         Pane.State.OutlineMembers( m_Document, pHits->at( iRow ).Members, Pane.pViewport->size() );

                     Pane.pViewport->RequestFrame();
                 } );
        connect( pPopup, &QDialog::finished, this, [this, iPane]
                 {
                     m_Panes[iPane].State.CandidateOutline.clear();
                     m_Panes[iPane].pViewport->RequestFrame();
                 } );
        connect( &m_Editing, &BrushEditing::changed, pPopup, &QDialog::reject );
        fnLayout( bGrid );
        fnFilter( {} );
        pPopup->show();

        if ( bGrid && QApplication::isEffectEnabled( Qt::UI_AnimateMenu ) )
            pList->Expand( Position );
    }
}
