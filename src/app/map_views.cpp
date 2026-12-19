#include "keyboard_shortcuts.h"
#include "map_views.h"
#include "camera_material.h"
#include "entity_editing.h"
#include "object_properties.h"
#include "terrain_interaction.h"

#include "../render/brush_viewport.h"
#if defined( Q_OS_LINUX )
#include "../platform/wayland_pointer_lock.h"
#elif defined( Q_OS_WIN )
#include "../platform/windows_face_cursor.h"
#endif

#include <QActionGroup>
#include <QApplication>
#include <QContextMenuEvent>
#include <QCursor>
#include <QDataStream>
#include <QScopedValueRollback>
#include <QDialog>
#include <QEnterEvent>
#include <QGridLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSplitter>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <map>
#include <numbers>
#include <utility>

namespace pble
{
    class CViewSplitter final : public QSplitter
    {
    public:
        using QSplitter::QSplitter;

        void DragDividerTo( QPoint GlobalCorner )
        {
            const auto Delta = handle( 1 )->mapFromGlobal( GlobalCorner );
            const bool bHorizontal = orientation() == Qt::Horizontal;
            const int iChange = bHorizontal ? ( isRightToLeft() ? -Delta.x() : Delta.x() ) : Delta.y();

            if ( iChange != 0 )
            {
                const int iStart = bHorizontal ? contentsRect().left() : contentsRect().top();
                moveSplitter( iStart + sizes().front() + iChange, 1 );
            }
        }
    };

    namespace
    {
        constexpr double ANNOTATION_PICK_RADIUS = 8;

        class CSplitterIntersection final : public QWidget
        {
        public:
            CSplitterIntersection( CViewSplitter &Rows, CViewSplitter &Columns )
                : QWidget( Rows.handle( 1 ) ), m_Rows( Rows ), m_Columns( Columns )
            {
                setCursor( Qt::SizeAllCursor );
                parentWidget()->installEventFilter( this );
                m_Columns.handle( 1 )->installEventFilter( this );
                AlignWithDividers();
            }

        protected:
            bool eventFilter( QObject *, QEvent *pEvent ) override
            {
                if ( pEvent->type() == QEvent::Move || pEvent->type() == QEvent::Resize || pEvent->type() == QEvent::Show )
                    AlignWithDividers();

                if ( pEvent->type() == QEvent::Hide )
                    m_PressOffset.reset();

                return false;
            }

            void mousePressEvent( QMouseEvent *pEvent ) override
            {
                if ( pEvent->button() == Qt::LeftButton )
                    m_PressOffset = pEvent->position().toPoint();
            }

            void mouseMoveEvent( QMouseEvent *pEvent ) override
            {
                if ( pEvent->buttons().testFlag( Qt::LeftButton ) )
                    DragTo( pEvent->globalPosition().toPoint() );
            }

            void mouseReleaseEvent( QMouseEvent *pEvent ) override
            {
                if ( pEvent->button() == Qt::LeftButton )
                {
                    DragTo( pEvent->globalPosition().toPoint() );
                    m_PressOffset.reset();
                }
            }

        private:
            void AlignWithDividers()
            {
                auto pColumnHandle = m_Columns.handle( 1 );
                const int iX = pColumnHandle->mapTo( &m_Rows, QPoint{} ).x() - parentWidget()->x();
                setGeometry( iX, 0, pColumnHandle->width(), parentWidget()->height() );
            }

            void DragTo( QPoint Global )
            {
                if ( m_PressOffset )
                {
                    const auto Corner = Global - *m_PressOffset;
                    m_Columns.DragDividerTo( Corner );
                    m_Rows.DragDividerTo( Corner );
                }
            }

            CViewSplitter &m_Rows;
            CViewSplitter &m_Columns;
            std::optional<QPoint> m_PressOffset;
        };

        class CCameraCrosshair final : public QWidget
        {
        public:
            explicit CCameraCrosshair( QWidget *pParent )
                : QWidget( pParent )
            {
                setAttribute( Qt::WA_TransparentForMouseEvents );
                setFixedSize( 13, 13 );
                hide();
            }

        protected:
            void paintEvent( QPaintEvent * ) override
            {
                QPainter Painter( this );
                const qreal dblScale = Painter.device()->devicePixelRatioF();
                Painter.scale( 1 / dblScale, 1 / dblScale );
                const int iCenter = qFloor( width() * dblScale / 2 );
                const int iArm = qRound( 5 * dblScale );
                Painter.fillRect( iCenter - iArm - 1, iCenter - 1, 2 * iArm + 3, 3, Qt::black );
                Painter.fillRect( iCenter - 1, iCenter - iArm - 1, 3, 2 * iArm + 3, Qt::black );
                Painter.fillRect( iCenter - iArm, iCenter, 2 * iArm + 1, 1, Qt::white );
                Painter.fillRect( iCenter, iCenter - iArm, 1, 2 * iArm + 1, Qt::white );
            }
        };

        void DrawFaceBucket( QPainter &Painter )
        {
            Painter.setRenderHint( QPainter::Antialiasing, false );
            Painter.translate( 3, 3.25 );
            Painter.scale( 0.8, 0.8 );

            QPainterPath Bail;
            Bail.moveTo( 16.5, 16 );
            Bail.lineTo( 17, 10 );
            Bail.quadTo( 17.25, 6.25, 20, 6.25 );
            Bail.quadTo( 23, 6.25, 23, 10 );
            Bail.lineTo( 23, 13 );

            Painter.setBrush( Qt::NoBrush );
            Painter.setPen( QPen( Qt::white, 2.7 ) );
            Painter.drawPath( Bail );
            Painter.setPen( QPen( Qt::black, 1.1 ) );
            Painter.drawPath( Bail );

            QPainterPath Pail;
            Pail.moveTo( 13.5, 17 );
            Pail.lineTo( 22, 10.5 );
            Pail.lineTo( 28.1, 17 );
            Pail.quadTo( 29.3, 18.3, 25.3, 21.4 );
            Pail.quadTo( 21.3, 24.9, 20.25, 23.5 );
            Pail.closeSubpath();

            Painter.setBrush( Qt::white );
            Painter.setPen( QPen( Qt::white, 2.35, Qt::SolidLine, Qt::SquareCap, Qt::RoundJoin ) );
            Painter.drawPath( Pail );
            Painter.setPen( QPen( Qt::black, 1.2, Qt::SolidLine, Qt::SquareCap, Qt::RoundJoin ) );
            Painter.drawPath( Pail );
            Painter.setPen( Qt::NoPen );
            Painter.setBrush( QColor( 156, 156, 156 ) );
            Painter.drawPolygon( QPolygonF{ { 20.75, 22.7 }, { 27.25, 17 }, { 27.25, 18.5 }, { 21.5, 23.1 } } );

            QPainterPath Rim;
            Rim.moveTo( 12, 18.75 );
            Rim.quadTo( 12, 15.5, 16.25, 13 );
            Rim.lineTo( 20.5, 10 );
            Rim.quadTo( 23.5, 9, 22.25, 12.25 );
            Rim.lineTo( 16.75, 16.75 );
            Rim.lineTo( 14.25, 17.5 );
            Rim.closeSubpath();

            Painter.setPen( QPen( Qt::white, 1.5, Qt::SolidLine, Qt::SquareCap, Qt::RoundJoin ) );
            Painter.setBrush( Qt::black );
            Painter.drawPath( Rim );
            Painter.setPen( Qt::NoPen );
            Painter.drawPath( Rim );
            Painter.setBrush( QColor( 205, 205, 205 ) );
            Painter.drawPolygon( QPolygonF{ { 14, 16.5 }, { 16.5, 13.8 }, { 21.75, 10.75 }, { 20.25, 12.55 }, { 16.75, 15.5 } } );
        }

        QCursor MakeSurfaceCursor( ViewTool Tool, int iPixels )
        {
            QPixmap Image( iPixels, iPixels );
            Image.setDevicePixelRatio( iPixels / 32.0 );
            Image.fill( Qt::transparent );

            QPainter Painter( &Image );
            Painter.setRenderHint( QPainter::Antialiasing );
            const QColor Ink( 30, 32, 34 );
            const auto fnOutlined = [&]( const QPainterPath &Path, const QColor &Fill )
            {
                Painter.setBrush( Fill );
                Painter.setPen( QPen( Qt::white, 2.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin ) );
                Painter.drawPath( Path );
                Painter.setPen( QPen( Ink, 1.15, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin ) );
                Painter.drawPath( Path );
            };

            QPoint HotSpot;

            if ( Tool == ViewTool::Face )
            {
                HotSpot = { 1, 1 };
                Painter.setRenderHint( QPainter::Antialiasing, false );
                Painter.setPen( Qt::NoPen );
                Painter.setBrush( Qt::black );
                Painter.drawPolygon( QPolygonF{ { 1, 1 }, { 2, 1 }, { 13.5, 13 }, { 8, 13 }, { 11.6, 20.6 }, { 9.5, 22.9 }, { 8, 21.25 }, { 4.1, 13.8 }, { 1, 18.5 } } );
                Painter.setBrush( Qt::white );
                Painter.drawPolygon( QPolygonF{ { 2, 2.75 }, { 10.5, 12 }, { 6.15, 12 }, { 10.15, 20 }, { 9.25, 21 }, { 8.15, 20 }, { 4.15, 12 }, { 2, 16.25 } } );

                DrawFaceBucket( Painter );
            }
            else
            {
                HotSpot = { 7, 7 };

                QPainterPath Target;
                Target.moveTo( 7, 1 );
                Target.lineTo( 7, 5 );
                Target.moveTo( 7, 9 );
                Target.lineTo( 7, 13 );
                Target.moveTo( 1, 7 );
                Target.lineTo( 5, 7 );
                Target.moveTo( 9, 7 );
                Target.lineTo( 13, 7 );
                fnOutlined( Target, Qt::transparent );

                QPainterPath Decal;
                Decal.addPolygon( { { 14, 13 }, { 29, 14 }, { 28, 23 }, { 22, 29 }, { 13, 28 }, { 14, 13 } } );
                fnOutlined( Decal, QColor( 255, 219, 118 ) );

                QPainterPath Fold;
                Fold.addPolygon( { { 22, 29 }, { 22, 23 }, { 28, 23 }, { 22, 29 } } );
                fnOutlined( Fold, Qt::white );
                Painter.setPen( QPen( Ink, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin ) );
                Painter.drawPolyline( QPolygonF{ { 16, 22 }, { 19, 17 }, { 22, 21 }, { 25, 18 } } );
            }

            Painter.end();

            return QCursor( Image, HotSpot.x(), HotSpot.y() );
        }

        QString ProjectionName( Projection ProjectionValue )
        {
            switch ( ProjectionValue )
            {
            case Projection::Top:
                return QStringLiteral( "Top (X/Y)" );
            case Projection::Front:
                return QStringLiteral( "Front (Y/Z)" );
            case Projection::Side:
                return QStringLiteral( "Side (X/Z)" );
            default:
                return QStringLiteral( "Camera" );
            }
        }

        QString ModeName( DisplayMode Mode )
        {
            switch ( Mode )
            {
            case DisplayMode::OrthoTexturedShaded:
                return QStringLiteral( "Ortho Textured Shaded" );
            case DisplayMode::Flat:
                return QStringLiteral( "Flat" );
            case DisplayMode::Wireframe:
                return QStringLiteral( "Wireframe" );
            case DisplayMode::ShadedTextured:
                return QStringLiteral( "Shaded Textured Polygons" );
            case DisplayMode::LightingPreview:
                return QStringLiteral( "Lighting Preview" );
            default:
                return QStringLiteral( "Textured" );
            }
        }

        QPointF Middle( QSize Size )
        {
            return { Size.width() * 0.5, Size.height() * 0.5 };
        }

        Vec3 PointAt( const ViewState_t &View, QPointF Pixel, QSize Size, bool bSnap )
        {
            auto vecPoint = View.WorldAt( Pixel, Size );

            if ( bSnap )
                vecPoint = View.Snap( vecPoint );

            return { vecPoint.x(), vecPoint.y(), vecPoint.z() };
        }

        void UpdateScrollPageSteps( QScrollBar *pHorizontal, QScrollBar *pVertical, QSize Size, double dblZoom )
        {
            pHorizontal->setPageStep( std::max( 1, qRound( Size.width() / dblZoom ) ) );
            pVertical->setPageStep( std::max( 1, qRound( Size.height() / dblZoom ) ) );
        }

        float GridCenterOnAxis( const ViewState_t &State, QVector3D vecAxis )
        {
            const auto vecAnchor = State.GridPosition( {} );
            const QVector3D vecOffset( float( vecAnchor.dblX ), float( vecAnchor.dblY ), float( vecAnchor.dblZ ) );

            return QVector3D::dotProduct( State.vecCenter - vecOffset, vecAxis );
        }

        int SplitFraction( const QSplitter *pSplitter )
        {
            const auto Sizes = pSplitter->sizes();

            if ( Sizes.size() != 2 || Sizes.first() + Sizes.last() == 0 )
                return 5000;

            return std::clamp( qRound( 10000.0 * Sizes.first() / ( Sizes.first() + Sizes.last() ) ), 1, 9999 );
        }

        bool ValidGrid( int nSize )
        {
            return nSize >= 1 && nSize <= 512 && ( nSize & ( nSize - 1 ) ) == 0;
        }

        bool ValidSplitters( const QByteArray &LayoutBytes )
        {
            QDataStream Stream( LayoutBytes );
            quint32 iHorizontal{};
            quint32 iVertical{};
            Stream >> iHorizontal >> iVertical;

            return Stream.status() == QDataStream::Ok && Stream.atEnd() && iHorizontal >= 1 && iHorizontal <= 9999 && iVertical >= 1 && iVertical <= 9999;
        }
    }

    QCursor SurfaceToolCursor( ViewTool Tool, qreal dblDevicePixelRatio )
    {
        if ( Tool == ViewTool::Decal )
        {
            static const QCursor Decal = MakeSurfaceCursor( Tool, 64 );

            return Decal;
        }
#if defined( Q_OS_WIN )
        return WindowsFaceCursors::Instance().Cursor( dblDevicePixelRatio, DrawFaceBucket );
#else
        const int iPixels = std::max( 1, qRound( 32 * dblDevicePixelRatio ) );
        static std::map<int, QCursor> Buckets;
        const auto Found = Buckets.find( iPixels );

        if ( Found != Buckets.end() )
            return Found->second;

        return Buckets.emplace( iPixels, MakeSurfaceCursor( ViewTool::Face, iPixels ) ).first->second;
#endif
    }

    MapViews::MapViews( BrushEditing &Editing, QWidget *pParent )
        : QWidget( pParent ), m_Editing( Editing ), m_Document( Editing.Document() )
    {
        m_Panes[1].State.ProjectionValue = Projection::Top;
        m_Panes[2].State.ProjectionValue = Projection::Front;
        m_Panes[3].State.ProjectionValue = Projection::Side;
        Initialize();
    }

    MapViews::MapViews( BrushEditing &Editing, Projection SingleProjection, QWidget *pParent )
        : QWidget( pParent ), m_Editing( Editing ), m_Document( Editing.Document() ), m_nCount( 1 )
    {
        m_Panes[0].State.ProjectionValue = SingleProjection;
        Initialize();
    }

    MapViews::~MapViews()
    {
        disconnect( qApp, nullptr, this, nullptr );
        CancelPointer();
        EndNavigation();

        for ( int iLoopIndex = 0; iLoopIndex < m_nCount; ++iLoopIndex )
        {
            m_Editing.ForgetView( m_Panes[iLoopIndex].State );
            m_Panes[iLoopIndex].pViewport->removeEventFilter( this );
            disconnect( m_Panes[iLoopIndex].pViewport, nullptr, this, nullptr );
        }

        delete m_pRows;
    }

    void MapViews::Initialize()
    {
#if defined( Q_OS_WIN )
        connect( &WindowsFaceCursors::Instance(), &WindowsFaceCursors::changed, this, [this]
                 {
                     if ( m_Tool == ViewTool::Face )
                         for ( int iLoopIndex = 0; iLoopIndex < m_nCount; ++iLoopIndex )
                             UpdateCursor( iLoopIndex );
                 },
                 Qt::QueuedConnection );
#endif
        auto pLayout = new QVBoxLayout( this );
        pLayout->setContentsMargins( 0, 0, 0, 0 );
        m_pRows = new CViewSplitter( Qt::Vertical, this );
        m_pRows->setObjectName( "viewRows" );
        m_pRows->setChildrenCollapsible( false );
        pLayout->addWidget( m_pRows );
        const int nRowCount = m_nCount == 4 ? 2 : 1;

        for ( int iRow = 0; iRow < nRowCount; ++iRow )
        {
            m_Columns[iRow] = new CViewSplitter( Qt::Horizontal, m_pRows );
            m_Columns[iRow]->setObjectName( iRow == 0 ? "upperViewColumns" : "lowerViewColumns" );
            m_Columns[iRow]->setChildrenCollapsible( false );
            CreatePane( 2 * iRow, m_Columns[iRow] );

            if ( m_nCount == 4 )
                CreatePane( 2 * iRow + 1, m_Columns[iRow] );
        }

        if ( m_nCount == 4 )
        {
            m_pDividerIntersection = new CSplitterIntersection( *m_pRows, *m_Columns[0] );

            for ( int iRow = 0; iRow < 2; ++iRow )
            {
                connect( m_Columns[iRow], &QSplitter::splitterMoved, this, [this, iRow]
                         {
                             m_Columns[1 - iRow]->setSizes( m_Columns[iRow]->sizes() );
                             m_NormalSplitters = SplitterState();
                         } );
            }

            connect( m_pRows, &QSplitter::splitterMoved, this, [this]
                     {
                         m_NormalSplitters = SplitterState();
                     } );

            Equalize();
        }

        setFocusProxy( m_Panes[0].pViewport );
        m_MovementTimer.setInterval( 16 );
        m_MovementTimer.setTimerType( Qt::PreciseTimer );
        connect( &m_MovementTimer, &QTimer::timeout, this, &MapViews::AdvanceCamera );
        connect( qApp, &QApplication::focusChanged, this, [this]
                 {
                     if ( !m_bMouseLook && m_iMovementPane >= 0 )
                         StopCameraMovement();

                     for ( int iLoopIndex = 0; iLoopIndex < m_nCount; ++iLoopIndex )
                         UpdateCrosshair( iLoopIndex );
                 } );
        connect( &m_Editing, &BrushEditing::changed, this, &MapViews::SyncEditing );
        m_HitTimer.setInterval( 500 );
        m_HitTimer.setTimerType( Qt::PreciseTimer );
        connect( &m_HitTimer, &QTimer::timeout, this, [this]
                 {
                     if ( m_HitCycle )
                         StepHit( 1 );
                     else if ( m_iGesturePane >= 0 && m_Editing.CyclingHits() )
                         m_Editing.CycleHit( m_Panes[m_iGesturePane].State, 1 );
                     else
                         m_HitTimer.stop();
                 } );
        connect( qApp, &QGuiApplication::applicationStateChanged, this, [this]( Qt::ApplicationState State )
                 {
                     if ( State != Qt::ApplicationActive )
                     {
                         CancelPointer();
                         m_Editing.InvalidateHitCycle( m_Panes[m_iActive].State );
                         EndNavigation();
                     }
                 } );

        SyncEditing();
    }

    void MapViews::CreatePane( int iIndex, QSplitter *pRow )
    {
        auto &Pane = m_Panes[iIndex];
        Pane.pPanel = new QWidget( pRow );
        Pane.pPanel->setMinimumSize( 76, 64 );

        auto pLayout = new QGridLayout( Pane.pPanel );
        pLayout->setContentsMargins( 0, 0, 0, 0 );
        pLayout->setSpacing( 0 );
        Pane.State.bShowWorldAxes = true;
        Pane.pViewport = new CBrushViewport( m_Document, Pane.State, Pane.pPanel );
        Pane.pViewport->setObjectName( QStringLiteral( "viewport%1" ).arg( iIndex ) );
        Pane.pViewport->setFocusPolicy( Qt::StrongFocus );
        Pane.pViewport->setMouseTracking( true );
        pLayout->addWidget( Pane.pViewport, 0, 0 );

        auto pOverlays = new QGridLayout( Pane.pViewport );
        pOverlays->setContentsMargins( 0, 0, 0, 0 );
        pOverlays->setSizeConstraint( QLayout::SetNoConstraint );

        auto pOverlay = new QVBoxLayout;
        pOverlays->addLayout( pOverlay, 0, 0 );
        pOverlay->setContentsMargins( 0, 0, 0, 0 );
        pOverlay->setSpacing( 1 );
        pOverlay->setSizeConstraint( QLayout::SetNoConstraint );

        Pane.pLabel = new QToolButton( Pane.pViewport );
        Pane.pLabel->setStyleSheet( QStringLiteral(
            "QToolButton { background: #101010; color: #d6d6d6; border: 0; padding: 1px 3px; font-size: 11px; }"
            "QToolButton:hover, QToolButton:focus { background: #303030; color: white; }"
            "QToolButton::menu-indicator { image: none; width: 0; height: 0; }" ) );
        Pane.pLabel->setPopupMode( QToolButton::InstantPopup );
        Pane.pLabel->setObjectName( QStringLiteral( "paneLabel%1" ).arg( iIndex ) );

        auto pMenu = new QMenu( Pane.pLabel );

        for ( Projection ProjectionValue : { Projection::Top, Projection::Front, Projection::Side } )
        {
            pMenu->addAction( ProjectionName( ProjectionValue ), this, [this, iIndex, ProjectionValue]
                              {
                                  Activate( iIndex, true );
                                  SetProjection( ProjectionValue );
                              } );
        }

        pMenu->addSeparator();

        for ( DisplayMode Mode : { DisplayMode::Wireframe, DisplayMode::Flat, DisplayMode::Textured, DisplayMode::ShadedTextured, DisplayMode::OrthoTexturedShaded, DisplayMode::LightingPreview } )
        {
            pMenu->addAction( tr( "3D %1" ).arg( ModeName( Mode ) ), this, [this, iIndex, Mode]
                              {
                                  Activate( iIndex, true );
                                  SetDisplayMode( Mode );
                              } );
        }

        auto pLightingMenu = pMenu->addMenu( tr( "Lighting Quality" ) );
        auto pQualities = new QActionGroup( pLightingMenu );

        for ( bool bBake : { false, true } )
        {
            auto pOption = pLightingMenu->addAction( bBake ? tr( "Compiler Bake" ) : tr( "Classic Interactive Preview" ) );
            pOption->setObjectName( bBake ? "CompilerBake" : "ClassicInteractivePreview" );
            pOption->setCheckable( true );
            pQualities->addAction( pOption );
            connect( pLightingMenu, &QMenu::aboutToShow, this, [this, iIndex, pOption, bBake]
                     {
                         pOption->setChecked( m_Panes[iIndex].State.bFastLightingBake == bBake );
                     } );
            connect( pOption, &QAction::triggered, this, [this, iIndex, bBake]
                     {
                         Activate( iIndex, true );
                         SetLightingBake( bBake );
                     } );
        }

        Pane.pLabel->setMenu( pMenu );
        Pane.pSmallGridAction = pMenu->addAction( tr( "Hide grid smaller than 4 pixels" ) );
        Pane.pSmallGridAction->setObjectName( "HideSmallGrid" );
        Pane.pSmallGridAction->setCheckable( true );
        connect( Pane.pSmallGridAction, &QAction::triggered, this, &MapViews::hideSmallGridChanged );
        connect( pMenu, &QMenu::aboutToShow, this, [this, iIndex, pMenu]
                 {
                     Activate( iIndex, false );
                     const auto &State = m_Panes[iIndex].State;
                     const QString strSelected = State.ProjectionValue == Projection::Camera
                                                     ? tr( "3D %1" ).arg( ModeName( State.DisplayModeValue ) )
                                                     : ProjectionName( State.ProjectionValue );

                     for ( auto pAction : pMenu->actions() )
                     {
                         auto Font = pAction->font();
                         Font.setBold( pAction->text() == strSelected );
                         pAction->setFont( Font );
                     }
                 } );

        Pane.pDiagnostics = new QLabel( Pane.pViewport );
        Pane.pDiagnostics->setAttribute( Qt::WA_TransparentForMouseEvents );
        Pane.pDiagnostics->setStyleSheet( QStringLiteral( "background: #101010; color: #eeeeee; padding: 1px 3px;" ) );
        Pane.pDiagnostics->setVisible( false );
        pOverlay->addWidget( Pane.pLabel, 0, Qt::AlignLeft );
        pOverlay->addWidget( Pane.pDiagnostics, 0, Qt::AlignLeft );
        pOverlay->addStretch();
        Pane.pCrosshair = new CCameraCrosshair( Pane.pViewport );
        Pane.pCrosshair->setObjectName( QStringLiteral( "cameraCrosshair%1" ).arg( iIndex ) );
        pOverlays->addWidget( Pane.pCrosshair, 0, 0, Qt::AlignCenter );
        connect( Pane.pViewport, &CBrushViewport::frameSubmitted, this, [this, iIndex]
                 {
                     auto &Current = m_Panes[iIndex];

                     if ( Current.FrameClock.isValid() )
                     {
                         const auto nNanoseconds = Current.FrameClock.nsecsElapsed();
                         Current.dblFramesPerSecond = nNanoseconds > 0 ? 1e9 / double( nNanoseconds ) : 0.0;
                     }

                     Current.FrameClock.start();

                     if ( !Current.pDiagnostics->isHidden() )
                         UpdateDiagnostics( iIndex );
                 } );

        Pane.pHorizontal = new QScrollBar( Qt::Horizontal, Pane.pPanel );

        Pane.pVertical = new QScrollBar( Qt::Vertical, Pane.pPanel );
        pLayout->addWidget( Pane.pVertical, 0, 1 );
        pLayout->addWidget( Pane.pHorizontal, 1, 0 );
        pLayout->setColumnStretch( 0, 1 );
        pLayout->setRowStretch( 0, 1 );

        for ( auto pBar : { Pane.pHorizontal, Pane.pVertical } )
        {
            pBar->setRange( -65536, 65536 );
            connect( pBar, &QScrollBar::valueChanged, this, [this, iIndex, pBar]( int iValue )
                     {
                         auto &Current = m_Panes[iIndex];
                         const bool bHorizontal = pBar == Current.pHorizontal;
                         const QVector3D vecAxis = bHorizontal ? Current.State.RightAxis() : Current.State.UpAxis();
                         const float flDesired = float( bHorizontal ? iValue : -iValue );
                         const float flDelta = flDesired - GridCenterOnAxis( Current.State, vecAxis );

                         if ( flDelta != 0 )
                         {
                             if ( m_iGesturePane == iIndex || m_iAnnotationPane == iIndex || m_iEntityPlacementPane == iIndex )
                                 CancelPointer();

                             m_Editing.InvalidateHitCycle( Current.State );
                         }

                         Current.State.vecCenter += vecAxis * flDelta;
                         Activate( iIndex, false );
                         Refresh( iIndex );

                         emit statusChanged();
                     } );
        }

        Pane.pViewport->installEventFilter( this );
        Refresh( iIndex );
    }

    const ViewState_t &MapViews::ActiveState() const
    {
        return m_Panes[m_iActive].State;
    }

    void MapViews::SetActiveState( const ViewState_t &State )
    {
        CancelPointer();
        EndNavigation();
        const auto &Previous = m_Panes[m_iActive].State;

        if ( Previous.ProjectionValue != State.ProjectionValue )
            m_Editing.ForgetView( Previous );
        else
            m_Editing.InvalidateHitCycle( Previous );

        if ( Previous.HiddenBrushes != State.HiddenBrushes )
            m_Editing.ReconcileVisibility( State.HiddenBrushes );

        auto Updated = State;
        Updated.bShowWorldAxes = Previous.bShowWorldAxes;
        Updated.pTerrainOverlay.reset();
        Updated.pTerrainGrid = Previous.pTerrainGrid;
        Updated.bTerrainMaskHidden = Previous.bTerrainMaskHidden;
        Updated.pMaterialImages = Previous.pMaterialImages;
        Updated.pSkybox = Previous.pSkybox;
        Updated.pTextureLights = Previous.pTextureLights;
        Updated.pDecalPreview = Previous.pDecalPreview;
        Updated.pFaceMask = Previous.pFaceMask;
        Updated.bFaceMaskVisible = Previous.bFaceMaskVisible;
        Updated.pPointEntities = Previous.pPointEntities;
        Updated.EntityPlacement = Previous.EntityPlacement;
        Updated.pPreviewClock = Previous.pPreviewClock;
        Updated.pMapAnnotations = Previous.pMapAnnotations;
        Updated.pCordonOverlay = Previous.pCordonOverlay;
        Updated.pVISGroupColors = Previous.pVISGroupColors;
        Updated.pBrushEntityColors = Previous.pBrushEntityColors;
        m_Panes[m_iActive].State = std::move( Updated );

        if ( ActiveState().ProjectionValue == Projection::Camera )
            emit cameraViewChanged( ActiveState().GetCameraView() );

        if ( m_iHovered == m_iActive )
            m_Editing.HoverView( m_Panes[m_iActive].State );

        SyncEditing();
        Refresh( m_iActive );

        emit statusChanged();
    }

    void MapViews::Activate( int iIndex, bool bFocus )
    {
        if ( iIndex != m_iActive )
        {
            CancelPointer();
            m_Editing.InvalidateHitCycle( m_Panes[m_iActive].State );
            EndNavigation();
            const int iPrevious = m_iActive;
            m_iActive = iIndex;
            UpdateCrosshair( iPrevious );
            UpdateCrosshair( iIndex );
            setFocusProxy( m_Panes[m_iActive].pViewport );

            emit statusChanged();
        }

        if ( bFocus )
            m_Panes[iIndex].pViewport->setFocus( Qt::MouseFocusReason );
    }

    void MapViews::UpdateLabel( int iIndex )
    {
        auto &Pane = m_Panes[iIndex];
        QString strLabel = ProjectionName( Pane.State.ProjectionValue );

        if ( Pane.State.ProjectionValue != Projection::Camera && Pane.State.OrthoWorkplane )
            strLabel += tr( " [workplane]" );

        if ( Pane.State.ProjectionValue == Projection::Camera && Pane.State.DisplayModeValue == DisplayMode::LightingPreview )
            Pane.pLabel->setText( tr( "Camers - Lighting Preview" ) );
        else
            Pane.pLabel->setText( Pane.State.OrthoCamera() ? tr( "3D ortho textured shaded" ) : strLabel.toLower() );

        if ( Pane.State.ProjectionValue == Projection::Camera )
            strLabel += QStringLiteral( " (%1)" ).arg( ModeName( Pane.State.DisplayModeValue ) );

        Pane.pLabel->setAccessibleName( tr( "%1 view menu" ).arg( strLabel ) );
        Pane.pLabel->setToolTip( Pane.State.OrthoCamera()
                                     ? tr( "%1. Middle-drag or hold Space and drag to pan." ).arg( strLabel )
                                     : tr( "%1 - choose a view or display mode" ).arg( strLabel ) );
    }

    void MapViews::Refresh( int iIndex )
    {
        auto &Pane = m_Panes[iIndex];
        UpdateLabel( iIndex );
        const bool bOrthographic = Pane.State.ProjectionValue != Projection::Camera;
        Pane.pSmallGridAction->setVisible( bOrthographic );
        Pane.pSmallGridAction->setChecked( Pane.State.Preferences.bHideSmallGrid );
        UpdateCrosshair( iIndex );
        const bool bScrollbars = bOrthographic && Pane.State.Preferences.bScrollbars;
        Pane.pHorizontal->setVisible( bScrollbars );
        Pane.pVertical->setVisible( bScrollbars );

        if ( bScrollbars )
        {
            const QSignalBlocker Horizontal( Pane.pHorizontal );
            const QSignalBlocker Vertical( Pane.pVertical );
            const auto fnSetPosition = []( QScrollBar *pBar, float flPosition )
            {
                pBar->setValue( qRound( std::clamp( flPosition, float( pBar->minimum() ), float( pBar->maximum() ) ) ) );
            };

            fnSetPosition( Pane.pHorizontal, GridCenterOnAxis( Pane.State, Pane.State.RightAxis() ) );
            fnSetPosition( Pane.pVertical, -GridCenterOnAxis( Pane.State, Pane.State.UpAxis() ) );
            UpdateScrollPageSteps( Pane.pHorizontal, Pane.pVertical, Pane.pViewport->size(), Pane.State.dblZoom );
        }

        if ( bOrthographic )
            Pane.bShowCameraDiagnostics = false;

        Pane.pDiagnostics->setVisible( Pane.bShowCameraDiagnostics && Pane.State.DisplayModeValue != DisplayMode::LightingPreview );

        if ( !Pane.pDiagnostics->isHidden() )
            UpdateDiagnostics( iIndex );

        UpdateCursor( iIndex );
        Pane.pViewport->RequestFrame();
    }

    void MapViews::UpdateDiagnostics( int iIndex )
    {
        auto &Pane = m_Panes[iIndex];
        Pane.pDiagnostics->setText( tr( "%1 fps  Yaw %2°  Pitch %3°" ).arg( Pane.dblFramesPerSecond, 0, 'f', 1 ).arg( Pane.State.dblYaw, 0, 'f', 1 ).arg( Pane.State.dblPitch, 0, 'f', 1 ) );
    }

    void MapViews::UpdateCameraHover( int iIndex, std::optional<QPointF> Pixel )
    {
        auto &Pane = m_Panes[iIndex];
        auto &Overlay = Pane.State.Overlay;
        const bool bCanHover = Pixel && InsideViewport( *Pixel, Pane.pViewport->size() ) && !m_Editing.PointerDown() && !m_bMouseLook && !m_bSpace && !m_bEntityPicking && m_iMovementPane != iIndex && m_iPaintPane < 0;

        if ( m_Tool == ViewTool::Clip && Pane.State.ProjectionValue == Projection::Camera )
        {
            Pane.State.ClipMarker = bCanHover ? m_Editing.CameraClipMarker( Pane.State, Pane.pViewport->size(), *Pixel, m_CursorModifiers ) : std::nullopt;
            Pane.pViewport->RequestFrame();

            return;
        }

        if ( m_Tool == ViewTool::Block && Pane.State.ProjectionValue == Projection::Camera )
        {
            m_Editing.HoverCameraBlock( Pane.State, Pane.pViewport->size(), bCanHover ? Pixel : std::nullopt, m_CursorModifiers );

            return;
        }

        if ( m_Tool == ViewTool::Extrude && Pane.State.ProjectionValue == Projection::Camera )
        {
            const bool bPick = bCanHover && !m_Editing.PickingWorkplane();
            m_Editing.HoverExtrude( bPick ? Pane.State.PickFace( m_Document, *Pixel, Pane.pViewport->size() ) : std::nullopt );

            return;
        }

        if ( !Overlay.GizmoPivot || m_Editing.ActiveGizmo() != GizmoHandle::None )
            return;

        auto Next = GizmoHandle::None;

        const auto Grip = bCanHover ? Pane.State.EditHandleAt( *Pixel, Pane.pViewport->size() ) : std::nullopt;

        if ( bCanHover && !Grip )
        {
            if ( const auto Handle = Pane.State.GizmoHandleAt( m_Document, *Pixel, Pane.pViewport->size() ) )
                Next = Handle->Kind;
        }

        if ( Overlay.Highlight != Next || Overlay.Grip != Grip )
        {
            Overlay.Grip = Grip;
            Overlay.Highlight = Next;
            Pane.pViewport->RequestFrame();
        }
    }

    void MapViews::UpdateCursor( int iIndex )
    {
        UpdateCrosshair( iIndex );
        auto &Pane = m_Panes[iIndex];
        QCursor Cursor( Qt::ArrowCursor );

        if ( m_iActive == iIndex && m_OrthoPanButton != Qt::NoButton )
        {
            Cursor = Qt::ClosedHandCursor;
        }
        else if ( m_iActive == iIndex && m_bMouseLook )
        {
            Cursor = Qt::BlankCursor;
        }
        else if ( m_iActive == iIndex && m_bSpace )
        {
            Cursor = Qt::OpenHandCursor;
        }
        else if ( ( m_Editing.PickingWorkplane() || m_Tool == ViewTool::Extrude ) && Pane.State.ProjectionValue == Projection::Camera )
        {
            Cursor = Qt::CrossCursor;
        }
        else if ( m_Tool == ViewTool::Terrain && Pane.State.ProjectionValue == Projection::Camera )
        {
            Cursor = m_iTerrainDragPane == iIndex ? Qt::ClosedHandCursor : Qt::CrossCursor;
        }
        else if ( m_Tool == ViewTool::Decal || ( m_Tool == ViewTool::Face && Pane.State.ProjectionValue == Projection::Camera ) )
        {
            Cursor = SurfaceToolCursor( m_Tool, Pane.pViewport->devicePixelRatioF() );
        }
        else if ( m_Tool == ViewTool::Selection && m_iAnnotationPane == iIndex )
        {
            if ( m_bPlainPointMove )
                Cursor = SelectionMoveCursor( Pane.pViewport->devicePixelRatioF() );
        }
        else if ( Pane.State.ProjectionValue != Projection::Camera )
        {
            const auto Size = Pane.pViewport->size();

            if ( const auto Edit = m_Editing.EditCursor( Pane.State, Size, Pane.Cursor, m_CursorModifiers, Pane.pViewport->devicePixelRatioF() ) )
                Cursor = *Edit;
            else if ( Pane.Cursor && Pane.State.Preferences.bCrosshair && Pane.State.Pick( m_Document, *Pane.Cursor, Size ) )
                Cursor = Qt::CrossCursor;
        }

        if ( Pane.pViewport->cursor() != Cursor )
            Pane.pViewport->setCursor( Cursor );
    }

    void MapViews::UpdateCrosshair( int iIndex )
    {
        auto &Pane = m_Panes[iIndex];
        Pane.pCrosshair->setVisible( Pane.State.ProjectionValue == Projection::Camera && iIndex == m_iActive && m_bMouseLook );
    }

    void MapViews::SetProjection( Projection ProjectionValue )
    {
        SetPaneMode( m_iActive, ProjectionValue, ActiveState().DisplayModeValue );

        emit paneModeChosen( m_iActive, ProjectionValue, ActiveState().DisplayModeValue );
    }

    void MapViews::SetPaneMode( int iIndex, Projection ProjectionValue, DisplayMode Mode )
    {
        CancelPointer();
        EndNavigation();
        auto &State = m_Panes[iIndex].State;
        const bool bChangedProjection = State.ProjectionValue != ProjectionValue;

        if ( bChangedProjection )
            m_Editing.ForgetView( State );
        else if ( State.DisplayModeValue != Mode )
            m_Editing.InvalidateHitCycle( State );

        if ( ProjectionValue == Projection::Camera )
        {
            State.ChangeCameraMode( Mode, m_Document, m_Panes[iIndex].pViewport->size() );

            emit cameraViewChanged( State.GetCameraView() );
        }
        else
        {
            if ( State.OrthoCamera() )
                State.SetCameraPose( State.PerspectivePose );

            State.ProjectionValue = ProjectionValue;
            State.DisplayModeValue = Mode;
        }

        if ( m_iHovered == iIndex )
            m_Editing.HoverView( State );

        if ( ( bChangedProjection && m_Editing.Workplane() ) || ( m_Tool == ViewTool::Vertex && m_Editing.HasDraft() ) )
            SyncEditing();

        Refresh( iIndex );

        emit statusChanged();
    }

    void MapViews::SetDisplayMode( DisplayMode Mode )
    {
        SetPaneMode( m_iActive, Projection::Camera, Mode );

        emit paneModeChosen( m_iActive, Projection::Camera, Mode );
    }

    void MapViews::SetLightingBake( bool bEnabled )
    {
        m_Panes[m_iActive].State.bFastLightingBake = bEnabled;
        SetDisplayMode( DisplayMode::LightingPreview );

        if ( bEnabled )
            m_Panes[m_iActive].pViewport->RetryFailedLightingBake();
        else
            m_Panes[m_iActive].pViewport->RequestFrame();
    }

    void MapViews::StartWorkplanePick( PlanePick Pick )
    {
        CancelPointer();
        EndNavigation();
        m_Editing.SetPickingWorkplane( true, Pick );
    }

    void MapViews::SetTool( ViewTool Tool, bool bActivateCamera )
    {
        if ( Tool == ViewTool::Extrude && !ActiveState().Preferences.bWorldBuilding )
            return;

        if ( m_Tool == ViewTool::Decal && Tool != m_Tool )
            emit decalHoverChanged( {} );

        if ( Tool != m_Tool )
            CancelPointer();

        EndNavigation();
        m_Editing.SetTool( Tool );
        const bool bUsesCamera = Tool == ViewTool::Camera || Tool == ViewTool::Face || Tool == ViewTool::Extrude || Tool == ViewTool::Decal || Tool == ViewTool::Terrain;

        if ( bActivateCamera && bUsesCamera && ActiveState().ProjectionValue != Projection::Camera )
        {
            for ( int iLoopIndex = 0; iLoopIndex < m_nCount; ++iLoopIndex )
            {
                if ( m_Panes[iLoopIndex].State.ProjectionValue == Projection::Camera && !m_Panes[iLoopIndex].pPanel->isHidden() )
                {
                    Activate( iLoopIndex, true );

                    return;
                }
            }

            SetPaneMode( m_iActive, Projection::Camera, ActiveState().DisplayModeValue );
        }
    }

    void MapViews::AdjustGrid( int iDirection )
    {
        const auto &State = ActiveState();
        const int nSize = std::clamp( iDirection > 0 ? State.nGridSize * 2 : State.nGridSize / 2, 1, 512 );
        SetGridSettings( nSize, State.bGridVisible, State.bSnapEnabled );
    }

    void MapViews::ToggleGrid()
    {
        const auto &State = ActiveState();
        SetGridSettings( State.nGridSize, !State.bGridVisible, State.bSnapEnabled );
    }

    void MapViews::ToggleSnap()
    {
        const auto &State = ActiveState();
        SetGridSettings( State.nGridSize, State.bGridVisible, !State.bSnapEnabled );
    }

    void MapViews::ToggleCameraGrid()
    {
        auto &State = m_Panes[m_iActive].State;

        if ( State.ProjectionValue == Projection::Camera )
        {
            State.bCameraGridVisible = !State.bCameraGridVisible;
            Refresh( m_iActive );

            emit statusChanged();
        }
    }

    void MapViews::ToggleWorkplaneGrid()
    {
        auto &State = m_Panes[m_iActive].State;

        if ( State.ProjectionValue != Projection::Camera || !State.Preferences.bWorldBuilding )
            return;

        State.bWorkplaneGridVisible = !State.bWorkplaneGridVisible;
        m_Panes[m_iActive].pViewport->RequestFrame();

        emit statusChanged();
    }

    void MapViews::SetGridSettings( int nSize, bool bVisible, bool bSnap )
    {
        if ( !ValidGrid( nSize ) )
            return;

        bool bChanged = false;

        for ( int iLoopIndex = 0; iLoopIndex < m_nCount; ++iLoopIndex )
        {
            auto &State = m_Panes[iLoopIndex].State;

            if ( State.nGridSize == nSize && State.bGridVisible == bVisible && State.bSnapEnabled == bSnap )
                continue;

            if ( m_iAnnotationPane == iLoopIndex && ( State.nGridSize != nSize || State.bSnapEnabled != bSnap ) )
                CancelPointer();

            State.nGridSize = nSize;
            State.bGridVisible = bVisible;
            State.bSnapEnabled = bSnap;
            Refresh( iLoopIndex );
            bChanged = true;
        }

        if ( bChanged )
            emit statusChanged();
    }

    void MapViews::CenterOrthographic( QVector3D vecPoint )
    {
        for ( int iLoopIndex = 0; iLoopIndex < m_nCount; ++iLoopIndex )
        {
            if ( m_Panes[iLoopIndex].State.ProjectionValue != Projection::Camera && m_Panes[iLoopIndex].State.vecCenter != vecPoint )
            {
                if ( m_iGesturePane == iLoopIndex || m_iAnnotationPane == iLoopIndex )
                    CancelPointer();

                m_Editing.InvalidateHitCycle( m_Panes[iLoopIndex].State );
                m_Panes[iLoopIndex].State.vecCenter = vecPoint;
                Refresh( iLoopIndex );
            }
        }

        emit statusChanged();
    }

    void MapViews::ApplyEdit( const EditResult &Edit )
    {
        if ( m_pTerrain && m_pTerrain->Layers.front().Target.Version != m_Document.Version() )
            ClearTerrain();

        if ( m_iAnnotationPane >= 0 )
            CancelPointer();

        m_Editing.Reconcile( Edit );
        UpdateTerrainGrid();

        for ( int iLoopIndex = 0; iLoopIndex < m_nCount; ++iLoopIndex )
            m_Panes[iLoopIndex].pViewport->ApplyEdit( Edit );

        UpdateCursor( m_iActive );

        emit statusChanged();
    }

    void MapViews::SetSelection( std::set<ObjectID_t> SelectionValue )
    {
        m_Editing.SetSelection( std::move( SelectionValue ) );
    }

    void MapViews::SetTerrainBrush( const TerrainBrushSettings_t &Settings )
    {
        if ( m_TerrainBrush == Settings )
            return;

        m_TerrainBrush = Settings;
        ClearTerrain();
        UpdateTerrainGrid();

        if ( m_Tool == ViewTool::Terrain && m_iHovered >= 0 && !m_bMouseLook && !m_bSpace )
        {
            const auto &Pane = m_Panes[m_iHovered];

            if ( Pane.State.ProjectionValue == Projection::Camera && Pane.Cursor )
                HoverTerrain( m_iHovered, *Pane.Cursor );
        }
    }

    void MapViews::SetTerrainMaskHidden( bool bHidden )
    {
        for ( int iLoopIndex = 0; iLoopIndex < m_nCount; ++iLoopIndex )
        {
            auto &Pane = m_Panes[iLoopIndex];

            if ( Pane.State.bTerrainMaskHidden == bHidden )
                continue;

            Pane.State.bTerrainMaskHidden = bHidden;

            if ( m_Tool == ViewTool::Terrain && Pane.State.FilledCamera() )
                Pane.pViewport->RequestFrame();
        }
    }

    void MapViews::SetTerrainPanelOpen( bool bOpen )
    {
        if ( m_bTerrainPanelOpen == bOpen )
            return;

        m_bTerrainPanelOpen = bOpen;

        if ( !bOpen )
            ClearTerrain();

        UpdateTerrainGrid();
    }

    void MapViews::SetMaterialImages( std::shared_ptr<const MaterialImages> pImages )
    {
        for ( int iLoopIndex = 0; iLoopIndex < m_nCount; ++iLoopIndex )
        {
            auto &Pane = m_Panes[iLoopIndex];

            if ( Pane.State.pMaterialImages != pImages )
            {
                Pane.State.pMaterialImages = pImages;

                if ( Pane.State.TexturedCamera() )
                    Pane.pViewport->RequestFrame();
            }
        }
    }

    void MapViews::SetBrushEntityColors( std::shared_ptr<const BrushEntityColors> pColors )
    {
        for ( int iLoopIndex = 0; iLoopIndex < m_nCount; ++iLoopIndex )
        {
            auto &Pane = m_Panes[iLoopIndex];

            if ( Pane.State.pBrushEntityColors != pColors )
            {
                Pane.State.pBrushEntityColors = pColors;

                if ( Pane.State.ProjectionValue != Projection::Camera )
                    Pane.pViewport->RequestFrame();
            }
        }
    }

    void MapViews::SetFaceMask( const std::set<FaceID_t> &Faces, bool bVisible )
    {
        auto pMask = m_Panes[0].State.pFaceMask;

        if ( Faces.empty() )
            pMask.reset();
        else if ( !pMask || *pMask != Faces )
            pMask = std::make_shared<const std::set<FaceID_t>>( Faces );

        for ( int iLoopIndex = 0; iLoopIndex < m_nCount; ++iLoopIndex )
        {
            auto &Pane = m_Panes[iLoopIndex];
            auto &State = Pane.State;

            if ( State.pFaceMask != pMask || State.bFaceMaskVisible != bVisible )
            {
                const bool bRedraw = State.Preferences.bShowUV || ( State.bFaceMaskVisible && State.pFaceMask ) || ( bVisible && pMask );
                State.pFaceMask = pMask;
                State.bFaceMaskVisible = bVisible;

                if ( bRedraw )
                    Pane.pViewport->RequestFrame();
            }
        }
    }

    void MapViews::SetEntityPlacement( std::optional<Vec3> Position )
    {
        for ( int iLoopIndex = 0; iLoopIndex < m_nCount; ++iLoopIndex )
        {
            auto &State = m_Panes[iLoopIndex].State;

            if ( State.EntityPlacement != Position )
            {
                State.EntityPlacement = Position;

                if ( State.ProjectionValue != Projection::Camera )
                    Refresh( iLoopIndex );
            }
        }
    }

    void MapViews::SetTextureLights( std::shared_ptr<const TextureLights_t> pLights )
    {
        for ( auto &Pane : m_Panes )
        {
            Pane.State.pTextureLights = pLights;

            if ( Pane.pViewport && Pane.State.FilledCamera() && Pane.State.DisplayModeValue == DisplayMode::LightingPreview )
                Pane.pViewport->RequestFrame();
        }
    }

    void MapViews::SetSkybox( std::shared_ptr<const SkyboxPreview_t> pSkybox )
    {
        for ( int iLoopIndex = 0; iLoopIndex < m_nCount; ++iLoopIndex )
        {
            auto &Pane = m_Panes[iLoopIndex];

            if ( Pane.State.pSkybox != pSkybox )
            {
                Pane.State.pSkybox = pSkybox;

                if ( Pane.State.FilledCamera() )
                    Pane.pViewport->RequestFrame();
            }
        }
    }

    void MapViews::SetDecalPreview( std::shared_ptr<const DecalView_t> pDecal )
    {
        for ( int iLoopIndex = 0; iLoopIndex < m_nCount; ++iLoopIndex )
        {
            auto &Pane = m_Panes[iLoopIndex];

            if ( Pane.State.pDecalPreview != pDecal )
            {
                Pane.State.pDecalPreview = pDecal;

                if ( Pane.State.FilledCamera() )
                    Pane.pViewport->RequestFrame();
            }
        }
    }

    void MapViews::SetTrainPreview( std::shared_ptr<const TrainPreview_t> pPreview )
    {
        for ( int i = 0; i < m_nCount; ++i )
        {
            m_Panes[i].State.pTrainPreview = pPreview;
            m_Panes[i].pViewport->RequestFrame();
        }
    }

    void MapViews::SetPathPreview( std::shared_ptr<const GeometryOverlay_t> pPreview )
    {
        for ( int i = 0; i < m_nCount; ++i )
        {
            m_Panes[i].State.pPathPreview = pPreview;
            m_Panes[i].pViewport->RequestFrame();
        }
    }

    void MapViews::SetPointEntities( std::shared_ptr<const PointEntityDisplay_t> pDisplay )
    {
        if ( m_OriginDrag && ( m_OriginDrag->Version != m_Document.Version() || !pDisplay || !pDisplay->BrushOrigin ||
                               pDisplay->BrushOrigin->ID != m_OriginDrag->ID ) )
        {
            m_OriginDrag.reset();
            ShowBrushOriginPreview( {} );
        }

        for ( int iLoopIndex = 0; iLoopIndex < m_nCount; ++iLoopIndex )
        {
            auto &Pane = m_Panes[iLoopIndex];

            if ( Pane.State.pPointEntities != pDisplay )
            {
                Pane.State.pPointEntities = pDisplay;
                Pane.pViewport->RequestFrame();
            }
        }

        SyncEditing();
    }

    void MapViews::SetAnnotations( std::shared_ptr<const GeometryOverlay_t> pOrthographic,
                                   std::shared_ptr<const GeometryOverlay_t> pCordon, bool bHasLeakPoints )
    {
        m_bHasLeakPoints = bHasLeakPoints;

        for ( int iLoopIndex = 0; iLoopIndex < m_nCount; ++iLoopIndex )
        {
            auto &Pane = m_Panes[iLoopIndex];

            if ( Pane.State.pMapAnnotations != pOrthographic || Pane.State.pCordonOverlay != pCordon )
            {
                Pane.State.pMapAnnotations = pOrthographic;
                Pane.State.pCordonOverlay = pCordon;
                Pane.pViewport->RequestFrame();
            }
        }
    }

    void MapViews::ShowSavedCamera( const MapCamera_t &Camera )
    {
        const auto vecAim = Camera.vecTarget - Camera.vecEye;

        if ( !IsFinite( Camera.vecEye ) || !IsFinite( vecAim ) || vecAim == Vec3{} )
            return;

        CancelCameraGesture();

        constexpr double DEGREES = 180.0 / std::numbers::pi;
        const CameraPose_t Pose{ { float( Camera.vecEye.dblX ), float( Camera.vecEye.dblY ), float( Camera.vecEye.dblZ ) },
                                 std::atan2( vecAim.dblY, vecAim.dblX ) * DEGREES,
                                 std::atan2( vecAim.dblZ, std::hypot( vecAim.dblX, vecAim.dblY ) ) * DEGREES };

        for ( int iLoopIndex = 0; iLoopIndex < m_nCount; ++iLoopIndex )
        {
            auto &Pane = m_Panes[iLoopIndex];
            m_Editing.InvalidateHitCycle( Pane.State );
            Pane.State.SetCameraPose( Pose );
            Pane.State.PerspectivePose = Pose;

            if ( Pane.State.OrthoCamera() )
            {
                Pane.State.DisplayModeValue = DisplayMode::ShadedTextured;
                Pane.State.ChangeCameraMode( DisplayMode::OrthoTexturedShaded, m_Document, Pane.pViewport->size() );
            }

            if ( Pane.State.ProjectionValue == Projection::Camera )
            {
                Refresh( iLoopIndex );

                emit cameraViewChanged( Pane.State.GetCameraView() );
            }
        }

        emit statusChanged();
    }

    void MapViews::RestoreCameraView( const CameraView &Camera )
    {
        CancelCameraGesture();

        for ( int iLoopIndex = 0; iLoopIndex < m_nCount; ++iLoopIndex )
        {
            auto &State = m_Panes[iLoopIndex].State;
            m_Editing.InvalidateHitCycle( State );
            State.SetCameraPose( Camera.Pose );
            State.PerspectivePose = Camera.Perspective;
            State.dblOrthoHalfWidth = Camera.dblHalfWidth;

            if ( State.ProjectionValue == Projection::Camera )
            {
                State.DisplayModeValue = Camera.Mode;
                Refresh( iLoopIndex );
            }
        }

        emit statusChanged();
    }

    void MapViews::SyncEditing()
    {
        if ( m_HitCycle && !m_Editing.PointerDown() )
        {
            m_HitCycle->bBrushPick = false;
            EndHitCycle( false );
        }

        m_Tool = m_Editing.Tool();
        UpdateTerrainGrid();

        if ( m_Tool == ViewTool::Extrude || m_Tool == ViewTool::Block )
        {
            const auto Face = m_Tool == ViewTool::Block ? m_Editing.BlockFace() : m_Editing.ExtrusionFace();
            SetFaceMask( Face ? std::set<FaceID_t>{ *Face } : std::set<FaceID_t>{}, true );
        }

        if ( m_pTerrain && ( m_Tool != ViewTool::Terrain || m_pTerrain->Layers.front().Target.Version != m_Document.Version() ||
                             m_pTerrain->SelectionValue != m_Editing.GetSelection() ) )
            ClearTerrain();

        const int iPreviousGesturePane = m_iGesturePane;
        const auto Pivot = m_Tool == ViewTool::Selection && !m_Editing.Model() && !m_Editing.PickingWorkplane() ? m_Editing.Pivot() : std::nullopt;
        const auto GridBasis = m_Editing.Workplane() ? m_Editing.Workplane()->Basis : BrushTransform_t{};

        if ( !m_Editing.PointerDown() && !m_Editing.DrawingCameraBlock() )
        {
            m_HitTimer.stop();
            m_iGesturePane = -1;
        }

        for ( int iLoopIndex = 0; iLoopIndex < m_nCount; ++iLoopIndex )
        {
            auto &Pane = m_Panes[iLoopIndex];
            Pane.State.ClipMarker.reset();
            auto Overlay = m_Editing.Overlay();
            Overlay.bCameraBlock = m_Editing.DrawingCameraBlock();

            if ( Pane.State.ProjectionValue != Projection::Camera && m_Editing.GetBlockShape() == BlockShape::Polygon )
                Overlay.bCameraBlock = false;

            // Peter: The generated outlines describe the actual solid. A filled bounding box would hide the steps or curves.
            if ( Pane.State.ProjectionValue == Projection::Camera && Overlay.bCameraBlock && m_Editing.GetBlockShape() != BlockShape::Block && Overlay.GridBounds &&
                 Overlay.GridBounds->vecMins.dblZ != Overlay.GridBounds->vecMaxs.dblZ && m_Editing.GeometryOverlay() )
                Overlay.KindValue = OverlayKind::None;

            if ( iLoopIndex != m_iHovered )
                Overlay.BlockGuide.reset();

            const bool bPolygon = Overlay.KindValue == OverlayKind::Block && m_Editing.GetBlockShape() == BlockShape::Polygon;
            std::optional<BrushTransform_t> NextFrame;

            if ( Pane.State.ProjectionValue != Projection::Camera )
            {
                if ( bPolygon )
                    NextFrame = Overlay.DraftFrame;
                else if ( m_Editing.Workplane() && ( !Pane.State.Preferences.bWorldBuilding || m_Editing.ConstructionSettings().bUseIn2D ) )
                    NextFrame = m_Editing.Workplane()->Basis;
            }

            const auto &Settings = m_Editing.ConstructionSettings();
            const auto GridStep = Settings.bSurfaceGrid ? Settings.dblSurfaceStep : 0.0;
            const bool bChangedGrid = Pane.State.ProjectionValue == Projection::Camera &&
                                      ( Pane.State.WorkplaneGridBasis != GridBasis || Pane.State.dblWorkplaneStep != GridStep );
            Pane.State.dblWorkplaneStep = GridStep;
            Pane.State.WorkplaneGridBasis = GridBasis;
            const bool bChangedFrame = Pane.State.OrthoWorkplane != NextFrame;

            if ( bChangedFrame )
            {
                if ( NextFrame )
                {
                    if ( !Pane.WorldGridCenter )
                        Pane.WorldGridCenter = Pane.State.vecCenter;

                    const auto vecMiddle = m_Editing.Workplane() ? m_Editing.Workplane()->vecCenter : NextFrame->vecOffset;
                    Pane.State.vecCenter = { float( vecMiddle.dblX ), float( vecMiddle.dblY ), float( vecMiddle.dblZ ) };
                }
                else if ( Pane.WorldGridCenter )
                {
                    Pane.State.vecCenter = *Pane.WorldGridCenter;
                    Pane.WorldGridCenter.reset();
                }

                Pane.State.OrthoWorkplane = NextFrame;
            }

            if ( m_Tool == ViewTool::Vertex && Overlay.KindValue == OverlayKind::Marquee &&
                 Pane.State.ProjectionValue != m_Editing.MarqueeProjection() )
                Overlay = {};

            if ( Overlay.KindValue == OverlayKind::Selection && m_Tool != ViewTool::Selection )
                Overlay = {};

            if ( Overlay.KindValue == OverlayKind::Selection && Pane.State.pPointEntities &&
                 std::ranges::all_of( m_Editing.GetSelection(), [&]( ObjectID_t ID )
                                      {
                                          return Pane.State.HiddenBrushes.contains( ID );
                                      } ) )
                Overlay.Bounds.reset();

            if ( m_Tool == ViewTool::Selection &&
                 ( Overlay.KindValue == OverlayKind::None || Overlay.KindValue == OverlayKind::Selection ) && Pane.State.pPointEntities )
            {
                for ( const auto &Point : Pane.State.pPointEntities->Points )
                {
                    if ( !Point.bSelected || !IsFinite( Point.Bounds.vecMins ) || !IsFinite( Point.Bounds.vecMaxs ) )
                        continue;

                    const auto Box = Overlay.bDragging && Overlay.Transform ? Point.BoundsAt( Overlay.Transform->Apply( Point.vecOrigin ) )
                                                                            : Point.Bounds;

                    if ( !Overlay.Bounds )
                        Overlay.Bounds = Box;
                    else
                    {
                        for ( auto pAxis : { &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ } )
                        {
                            Overlay.Bounds->vecMins.*pAxis = std::min( Overlay.Bounds->vecMins.*pAxis, Box.vecMins.*pAxis );
                            Overlay.Bounds->vecMaxs.*pAxis = std::max( Overlay.Bounds->vecMaxs.*pAxis, Box.vecMaxs.*pAxis );
                        }
                    }

                    Overlay.KindValue = OverlayKind::Selection;
                }

                if ( !Overlay.Bounds )
                    Overlay = {};
            }

            if ( Pivot && Overlay.KindValue == OverlayKind::Selection && Overlay.Bounds )
            {
                Overlay.GizmoModeValue = m_Editing.GetGizmoMode();
                Overlay.Highlight = m_Editing.ActiveGizmo();

                if ( Pane.State.ProjectionValue == Projection::Camera )
                {
                    if ( Pane.State.Preferences.bShowHandles )
                        Overlay.Handles = m_Editing.CameraHandles();

                    if ( Pane.State.Preferences.bLocalAxes && Overlay.GizmoModeValue != GizmoMode::Pivot )
                        Overlay.GizmoBasis = m_Editing.GizmoBasis();

                    if ( Pane.State.Preferences.bShowHandles && Overlay.Handles == HandleMode::Resize && Overlay.GizmoBasis != BrushTransform_t{} && !Overlay.bDragging )
                        Overlay.GridBounds = m_Editing.LocalSelectionBounds( Overlay.GizmoBasis );

                    if ( Overlay.GizmoModeValue == GizmoMode::Scale )
                        Overlay.ScaleHandles = m_Editing.ScaleHandles( *Pivot, Overlay.GizmoBasis );
                    const bool bFreeDrag = Overlay.Highlight == GizmoHandle::None && Overlay.bDragging && Overlay.Transform;
                    if ( Pane.State.Preferences.bWorldBuilding && ( Pane.State.Preferences.bShowGizmo || Pane.State.Preferences.bShowHandles ) )
                        Overlay.GizmoPivot = bFreeDrag ? Overlay.Transform->Apply( *Pivot ) : *Pivot;
                }
            }

            const auto &Old = Pane.State.Overlay;

            if ( NextFrame && Overlay.KindValue == OverlayKind::Selection )
                Overlay.GridBounds = m_Editing.SelectionGridBounds( Pane.State );

            if ( Pane.State.ProjectionValue == Projection::Camera && iLoopIndex == ( m_iGesturePane >= 0 ? m_iGesturePane : m_iHovered ) )
                Overlay.BlockSnap = m_Editing.Overlay().BlockSnap;
            else
                Overlay.BlockSnap.reset();

            if ( iLoopIndex == m_iGesturePane )
                Overlay.CameraBox = m_Editing.Overlay().CameraBox;
            else
                Overlay.CameraBox.reset();

            if ( !bChangedFrame && !bChangedGrid && Pane.State.Tool == m_Tool && Pane.State.SelectionValue == m_Editing.GetSelection() && Old.KindValue == Overlay.KindValue &&
                 Old.Handles == Overlay.Handles && Old.GridBounds == Overlay.GridBounds && Old.Bounds == Overlay.Bounds && Old.Transform == Overlay.Transform && Old.bDragging == Overlay.bDragging && Old.DraftFrame == Overlay.DraftFrame &&
                 Old.CameraBox == Overlay.CameraBox && Old.bEnclose == Overlay.bEnclose && Old.Grip == Overlay.Grip && Old.DragFace == Overlay.DragFace && Old.bDuplicate == Overlay.bDuplicate && Old.bCameraBlock == Overlay.bCameraBlock && Old.BlockSnap == Overlay.BlockSnap && Old.BlockGuide == Overlay.BlockGuide && Old.GizmoModeValue == Overlay.GizmoModeValue && Old.GizmoPivot == Overlay.GizmoPivot && Old.Highlight == Overlay.Highlight &&
                 Old.GizmoBasis == Overlay.GizmoBasis && Old.ScaleHandles == Overlay.ScaleHandles && Old.bScaleTextureLock == Overlay.bScaleTextureLock &&
                 Pane.State.pGeometryOverlay == m_Editing.GeometryOverlay() )
            {
                if ( iPreviousGesturePane == iLoopIndex || m_iHovered == iLoopIndex )
                    UpdateCursor( iLoopIndex );

                continue;
            }

            Pane.State.Tool = m_Tool;
            Pane.State.SelectionValue = m_Editing.GetSelection();
            Pane.State.Overlay = std::move( Overlay );
            Pane.State.pGeometryOverlay = m_Editing.GeometryOverlay();

            if ( bChangedFrame )
            {
                Refresh( iLoopIndex );
            }
            else
            {
                UpdateCursor( iLoopIndex );
                Pane.pViewport->RequestFrame();
            }
        }

        emit statusChanged();
    }

    void MapViews::CancelCameraGesture()
    {
        if ( ( m_Tool == ViewTool::Clip && m_iGesturePane >= 0 && m_Panes[m_iGesturePane].State.ProjectionValue == Projection::Camera ) ||
             m_Editing.DrawingCameraBox() || m_Tool == ViewTool::Extrude || m_Editing.Overlay().BlockSnap || m_Editing.DrawingCameraBlock() || m_Editing.ActiveGizmo() != GizmoHandle::None )
            CancelPointer();
    }

    void MapViews::CancelPointer()
    {
        EndHitCycle( false );
        ClearTerrain();

        if ( m_iHovered >= 0 )
            UpdateCameraHover( m_iHovered, {} );

        if ( m_OriginDrag )
        {
            m_OriginDrag.reset();
            ShowBrushOriginPreview( {} );
        }

        m_iPivotPane = -1;
        m_bCyclePointHandles = false;
        m_iPaintPane = -1;
        m_iEntityPlacementPane = -1;

        if ( m_iAnnotationPane >= 0 )
        {
            const int iIndex = std::exchange( m_iAnnotationPane, -1 );

            emit annotationCancelled();
            UpdateCursor( iIndex );
        }

        if ( m_iGesturePane < 0 )
            return;

        m_HitTimer.stop();
        const int iIndex = std::exchange( m_iGesturePane, -1 );
        m_Editing.CancelPointerGesture();
        UpdateCursor( iIndex );
    }

    void MapViews::ShowBrushOriginPreview( std::optional<Vec3> Origin )
    {
        for ( int iLoopIndex = 0; iLoopIndex < m_nCount; ++iLoopIndex )
        {
            auto &Pane = m_Panes[iLoopIndex];

            if ( Pane.State.BrushOriginPreview != Origin )
            {
                Pane.State.BrushOriginPreview = Origin;
                Pane.pViewport->RequestFrame();
            }
        }
    }

    bool MapViews::PressBrushOrigin( int iIndex, const QMouseEvent &Mouse )
    {
        const auto &Pane = m_Panes[iIndex];

        if ( m_Tool != ViewTool::Selection || m_bSpace || Pane.State.ProjectionValue == Projection::Camera ||
             GestureActive( "drag.copy", Mouse.modifiers() ) || GestureActive( "drag.toggle", Mouse.modifiers() ) ||
             !Pane.State.pPointEntities || !Pane.State.pPointEntities->BrushOrigin )
            return false;

        const auto Handle = *Pane.State.pPointEntities->BrushOrigin;
        const auto Pixel = Pane.State.HandleScreenPosition( Handle.vecOrigin, Pane.pViewport->size() );

        if ( !Pixel || QLineF( *Pixel, Mouse.position() ).length() > 5 )
            return false;

        const auto *pOwner = m_Document.FindEntity( Handle.ID );

        if ( !pOwner || std::ranges::none_of( pOwner->Solids, [&]( const MapSolid_t &Member )
                                              {
                                                  const auto *pID = std::get_if<ObjectID_t>( &Member.Geometry );
                                                  const auto *pBrush = pID ? m_Document.FindBrush( *pID ) : nullptr;

                                                  return pBrush && VisibleViewportBrush( Pane.State, *pID, *pBrush );
                                              } ) )
            return false;

        if ( Mouse.button() == Qt::LeftButton )
        {
            m_OriginDrag = OriginDrag_t{ iIndex, Handle.ID, m_Document.Version(), Mouse.position(), Handle.vecOrigin };

            return true;
        }

        if ( Mouse.button() != Qt::RightButton )
            return false;

        auto pMenu = new QMenu( this );
        pMenu->setAttribute( Qt::WA_DeleteOnClose );
        pMenu->addAction( tr( "Center on Entity" ), this, [this, Handle, Version = m_Document.Version()]
                          {
                              if ( Version == m_Document.Version() )
                                  emit brushOriginMoved( Handle.ID, Handle.vecCenter );
                          } );

        pMenu->popup( Mouse.globalPosition().toPoint() );

        return true;
    }

    bool MapViews::DragBrushOrigin( int iIndex, QEvent &Event )
    {
        if ( !m_OriginDrag || m_OriginDrag->iPane != iIndex )
            return false;

        const auto Type = Event.type();

        if ( Type == QEvent::FocusOut || Type == QEvent::Hide || Type == QEvent::Resize || Type == QEvent::UngrabMouse ||
             ( Type == QEvent::KeyPress && ShortcutMatches( "viewport.cancel", static_cast<QKeyEvent &>( Event ) ) ) )
        {
            CancelPointer();

            return Type == QEvent::KeyPress;
        }

        if ( Type != QEvent::MouseMove && Type != QEvent::MouseButtonRelease )
            return false;

        const auto &Mouse = static_cast<QMouseEvent &>( Event );

        if ( Type == QEvent::MouseButtonRelease && Mouse.button() != Qt::LeftButton )
            return false;

        const auto DragValue = *m_OriginDrag;
        const auto &Pane = m_Panes[iIndex];
        const auto Size = Pane.pViewport->size();
        const bool bMoved = ( Mouse.position() - DragValue.Cursor ).manhattanLength() >= 3;
        const auto vecDelta = PointAt( Pane.State, Mouse.position(), Size, false ) - PointAt( Pane.State, DragValue.Cursor, Size, false );
        const auto vecDestination = DragValue.vecOrigin + Pane.State.PlanarTranslation( vecDelta, DragValue.vecOrigin, !GestureActive( "drag.snap", Mouse.modifiers() ) );

        if ( Type == QEvent::MouseButtonRelease )
        {
            m_OriginDrag.reset();
            ShowBrushOriginPreview( {} );

            if ( bMoved && DragValue.Version == m_Document.Version() )
                emit brushOriginMoved( DragValue.ID, vecDestination );
        }
        else
        {
            ShowBrushOriginPreview( bMoved ? std::optional<Vec3>( vecDestination ) : std::nullopt );
        }

        return true;
    }

    void MapViews::ShowCreateContext( int iIndex, QPoint Position )
    {
        const auto &Pane = m_Panes[iIndex];

        if ( m_Tool == ViewTool::Entity )
        {
            if ( Pane.State.ProjectionValue == Projection::Camera || !Pane.State.EntityPlacement )
                return;

            const auto vecOrigin = *Pane.State.EntityPlacement;
            const auto Center = Pane.State.ScreenAt( { float( vecOrigin.dblX ), float( vecOrigin.dblY ), float( vecOrigin.dblZ ) }, Pane.pViewport->size() );
            const auto Offset = QPointF( Pane.pViewport->mapFromGlobal( Position ) ) - Center;

            if ( std::abs( Offset.x() ) > 8 || std::abs( Offset.y() ) > 8 )
                return;

            auto pMenu = new QMenu( Pane.pViewport );
            pMenu->setObjectName( "EntityPlacementContextMenu" );
            connect( pMenu, &QMenu::aboutToHide, pMenu, &QObject::deleteLater );
            pMenu->addAction( tr( "Create Object" ), this, [this, iIndex, vecOrigin]
                              {
                                  if ( m_Tool == ViewTool::Entity && m_Panes[iIndex].State.EntityPlacement == vecOrigin )
                                      emit pointPlacementConfirmed();
                              } );

            pMenu->popup( Position );

            return;
        }

        const auto &Overlay = m_Editing.Overlay();

        if ( m_Tool != ViewTool::Block || Overlay.KindValue != OverlayKind::Block || !Overlay.Bounds || m_Editing.PointerDown() )
            return;

        auto pMenu = new QMenu( m_Panes[iIndex].pViewport );
        pMenu->setObjectName( "BlockContextMenu" );
        connect( pMenu, &QMenu::aboutToHide, pMenu, &QObject::deleteLater );
        auto pCreate = pMenu->addAction( tr( "Create Object" ), this, [this, iIndex, Bounds = *Overlay.Bounds]
                                         {
                                             if ( m_Tool == ViewTool::Block && m_Editing.Overlay().KindValue == OverlayKind::Block && m_Editing.Overlay().Bounds == Bounds )
                                                 m_Editing.AcceptDraft( m_Panes[iIndex].State, false );
                                         } );

        const auto &Bounds = Overlay.GridBounds ? *Overlay.GridBounds : *Overlay.Bounds;
        const auto vecSize = Bounds.vecMaxs - Bounds.vecMins;
        pCreate->setEnabled( vecSize.dblX > 0 && vecSize.dblY > 0 && vecSize.dblZ > 0 );
        pMenu->popup( Position );
    }

    void MapViews::SetHiddenBrushes( const std::set<ObjectID_t> &Hidden )
    {
        if ( m_pTerrain && ActiveState().HiddenBrushes != Hidden )
            ClearTerrain();

        m_Editing.ReconcileVisibility( Hidden );

        for ( int iLoopIndex = 0; iLoopIndex < m_nCount; ++iLoopIndex )
        {
            if ( m_Panes[iLoopIndex].State.HiddenBrushes != Hidden )
            {
                m_Panes[iLoopIndex].State.HiddenBrushes = Hidden;
                Refresh( iLoopIndex );
            }
        }

        SyncEditing();
    }

    void MapViews::SetVISGroupMembers( const std::set<ObjectID_t> &Members )
    {
        for ( int iLoopIndex = 0; iLoopIndex < m_nCount; ++iLoopIndex )
        {
            if ( m_Panes[iLoopIndex].State.VISGroupMembers != Members )
            {
                m_Panes[iLoopIndex].State.VISGroupMembers = Members;

                if ( m_Panes[iLoopIndex].State.ProjectionValue != Projection::Camera && m_Panes[iLoopIndex].State.Preferences.bVISGroupColors )
                    m_Panes[iLoopIndex].pViewport->RequestFrame();
            }
        }
    }

    void MapViews::SetVISGroupColors( std::shared_ptr<const std::map<ObjectID_t, Vec3>> pColors )
    {
        for ( int iLoopIndex = 0; iLoopIndex < m_nCount; ++iLoopIndex )
        {
            auto &Pane = m_Panes[iLoopIndex];

            if ( Pane.State.pVISGroupColors != pColors )
            {
                Pane.State.pVISGroupColors = pColors;

                if ( Pane.State.ProjectionValue != Projection::Camera && Pane.State.Preferences.bVISGroupColors )
                    Pane.pViewport->RequestFrame();
            }
        }
    }

    void MapViews::SetPreviewClock( const std::shared_ptr<CEntityPreviewClock> &pClock )
    {
        for ( int iLoopIndex = 0; iLoopIndex < m_nCount; ++iLoopIndex )
            m_Panes[iLoopIndex].State.pPreviewClock = pClock;
    }

    void MapViews::SetPreferences( const ViewPreferences_t &Preferences )
    {
        const auto &Prior = ActiveState().Preferences;
        const bool bControlsChanged = Prior.bWorldBuilding != Preferences.bWorldBuilding || Prior.bShowGizmo != Preferences.bShowGizmo ||
                                      Prior.bShowHandles != Preferences.bShowHandles || Prior.bLocalAxes != Preferences.bLocalAxes ||
                                      Prior.AllowedAxes() != Preferences.AllowedAxes();

        if ( bControlsChanged )
        {
            if ( m_iGesturePane >= 0 && m_Panes[m_iGesturePane].State.ProjectionValue == Projection::Camera )
                CancelPointer();
            else
                CancelCameraGesture();

            if ( !Preferences.bWorldBuilding && m_Tool == ViewTool::Extrude )
                SetTool( ViewTool::Selection );
        }

        if ( !Preferences.bWorldBuilding )
        {
            if ( auto pSettings = findChild<QDialog *>( "ConstructionSettings" ) )
                pSettings->close();
        }

        m_Editing.SetWorldBuilding( Preferences.bWorldBuilding );
        const bool bSnapChanged = Prior.bSnapToVertex != Preferences.bSnapToVertex || Prior.bSnapToEdge != Preferences.bSnapToEdge;

        if ( m_pTerrain && ( Prior.bShowHintSkip != Preferences.bShowHintSkip || Prior.bShowTriggers != Preferences.bShowTriggers ||
                             Prior.bShowClip != Preferences.bShowClip || Prior.bShowNullFaces != Preferences.bShowNullFaces ) )
            ClearTerrain();

        m_Editing.SetTextureLock( Preferences.bTextureLock );
        m_Editing.SetScaleTextureLock( Preferences.bScaleTextureLock );
        m_Editing.SetPrimitiveReorientation( Preferences.bReorientPrimitives );

        if ( !Preferences.bMouseLook )
            EndNavigation();

        for ( int iLoopIndex = 0; iLoopIndex < m_nCount; ++iLoopIndex )
        {
            auto &State = m_Panes[iLoopIndex].State;

            if ( State.Preferences.bSelectByHandles != Preferences.bSelectByHandles ||
                 State.Preferences.bReverseSelection != Preferences.bReverseSelection ||
                 ( State.ProjectionValue == Projection::Camera && ( State.Preferences.dblFarClip != Preferences.dblFarClip || State.Preferences.dblModelDistance != Preferences.dblModelDistance ||
                                                                    State.Preferences.dblHorizontalFov != Preferences.dblHorizontalFov ) ) )
                m_Editing.InvalidateHitCycle( State );

            State.Preferences = Preferences;
            State.CameraBackground = Preferences.CameraColor;
            State.pPreviewClock->SetModelsPlaying( Preferences.bAnimateModels );
            State.pPreviewClock->SetPlaying( Preferences.bLiveEntityPreview );
            Refresh( iLoopIndex );
        }

        if ( bControlsChanged )
            SyncEditing();

        if ( ( bSnapChanged || bControlsChanged ) && m_Tool == ViewTool::Block && m_iHovered >= 0 )
            UpdateCameraHover( m_iHovered, m_Panes[m_iHovered].Cursor );

        emit statusChanged();
    }

    QString MapViews::CoordinateText() const
    {
        if ( m_iHovered < 0 )
            return {};

        const auto &Pane = m_Panes[m_iHovered];

        if ( !Pane.Cursor || Pane.State.ProjectionValue == Projection::Camera )
            return {};

        const auto vecWorld = Pane.State.WorldAt( *Pane.Cursor, Pane.pViewport->size() );
        const auto vecPosition = Pane.State.GridCoordinates( { vecWorld.x(), vecWorld.y(), vecWorld.z() } );

        switch ( Pane.State.ProjectionValue )
        {
        case Projection::Top:
            return tr( "X %1  Y %2" ).arg( qRound( vecPosition.dblX ) ).arg( qRound( vecPosition.dblY ) );
        case Projection::Front:
            return tr( "Y %1  Z %2" ).arg( qRound( vecPosition.dblY ) ).arg( qRound( vecPosition.dblZ ) );
        default:
            return tr( "X %1  Z %2" ).arg( qRound( vecPosition.dblX ) ).arg( qRound( vecPosition.dblZ ) );
        }
    }

    QString MapViews::ZoomText() const
    {
        return ActiveState().ProjectionValue == Projection::Camera ? QString()
                                                                   : tr( "Zoom %1×" ).arg( ActiveState().dblZoom, 0, 'g', 4 );
    }

    void MapViews::ZoomPane( int iIndex, double dblZoom, QPointF Anchor, bool bSynchronized )
    {
        if ( !std::isfinite( dblZoom ) )
            return;

        const double dblTarget = std::clamp( dblZoom, ViewState_t::MIN_ZOOM, ViewState_t::MAX_ZOOM );

        for ( int iLoopIndex = 0; iLoopIndex < m_nCount; ++iLoopIndex )
        {
            auto &Pane = m_Panes[iLoopIndex];

            if ( ( iLoopIndex != iIndex && !bSynchronized ) || Pane.State.ProjectionValue == Projection::Camera || Pane.State.dblZoom == dblTarget )
                continue;

            if ( m_iAnnotationPane == iLoopIndex && m_Tool != ViewTool::Selection )
                CancelPointer();

            m_Editing.InvalidateHitCycle( Pane.State );
            auto Point = iLoopIndex == iIndex ? Anchor : Middle( Pane.pViewport->size() );

            if ( iLoopIndex != iIndex && ( m_iGesturePane == iLoopIndex || m_iAnnotationPane == iLoopIndex ) && Pane.Cursor )
                Point = *Pane.Cursor;

            Pane.State.ZoomAt( dblTarget, Point, Pane.pViewport->size() );
            Refresh( iLoopIndex );
        }

        emit statusChanged();

        if ( bSynchronized && iIndex >= 0 )
            emit synchronizedZoomRequested( dblZoom );
    }

    void MapViews::SetOrthographicZoom( double dblZoom )
    {
        ZoomPane( -1, dblZoom, {}, true );
    }

    QByteArray MapViews::SplitterState() const
    {
        if ( m_nCount == 1 )
            return {};

        if ( m_bMaximized || ( !isVisible() && !m_NormalSplitters.isEmpty() ) )
            return m_NormalSplitters;

        QByteArray LayoutBytes;
        QDataStream Stream( &LayoutBytes, QIODevice::WriteOnly );
        Stream << quint32( SplitFraction( m_Columns[0] ) ) << quint32( SplitFraction( m_pRows ) );

        return LayoutBytes;
    }

    bool MapViews::RestoreSplitterState( const QByteArray &LayoutBytes )
    {
        if ( m_nCount == 1 )
            return LayoutBytes.isEmpty();

        if ( !ValidSplitters( LayoutBytes ) )
            return false;

        m_NormalSplitters = LayoutBytes;

        if ( m_bMaximized )
            return true;

        QDataStream Stream( LayoutBytes );
        quint32 iHorizontal{};
        quint32 iVertical{};
        Stream >> iHorizontal >> iVertical;

        for ( auto pRow : m_Columns )
            pRow->setSizes( { int( iHorizontal ), 10000 - int( iHorizontal ) } );

        m_pRows->setSizes( { int( iVertical ), 10000 - int( iVertical ) } );

        return true;
    }

    void MapViews::ToggleMaximized()
    {
        if ( m_nCount == 1 )
            return;

        EndNavigation();

        if ( !m_bMaximized )
            m_NormalSplitters = SplitterState();

        m_bMaximized = !m_bMaximized;
        m_pDividerIntersection->setVisible( !m_bMaximized );

        for ( int iLoopIndex = 0; iLoopIndex < m_nCount; ++iLoopIndex )
            m_Panes[iLoopIndex].pPanel->setVisible( !m_bMaximized || iLoopIndex == m_iActive );

        for ( int iLoopIndex = 0; iLoopIndex < 2; ++iLoopIndex )
            m_Columns[iLoopIndex]->setVisible( !m_bMaximized || iLoopIndex == m_iActive / 2 );

        if ( !m_bMaximized )
            RestoreSplitterState( m_NormalSplitters );

        m_Panes[m_iActive].pViewport->setFocus();

        emit statusChanged();
    }

    void MapViews::Equalize()
    {
        if ( m_nCount == 1 )
            return;

        if ( m_bMaximized )
            ToggleMaximized();

        QByteArray EqualRatios;
        QDataStream Stream( &EqualRatios, QIODevice::WriteOnly );
        Stream << quint32( 5000 ) << quint32( 5000 );
        RestoreSplitterState( EqualRatios );

        emit statusChanged();
    }

    void MapViews::CameraChanged( int iIndex, bool bMoved )
    {
        EndHitCycle( false );
        auto &Pane = m_Panes[iIndex];

        if ( m_Tool == ViewTool::Terrain && iIndex == m_iHovered )
        {
            if ( m_iTerrainDragPane >= 0 || m_bMouseLook || m_bSpace || !Pane.Cursor )
                ClearTerrain();
            else
                HoverTerrain( iIndex, *Pane.Cursor );
        }

        UpdateCameraHover( iIndex, m_Tool == ViewTool::Extrude && iIndex == m_iHovered ? Pane.Cursor : std::nullopt );

        if ( m_iGesturePane == iIndex && Pane.Cursor && m_Editing.ActiveGizmo() != GizmoHandle::None )
            m_Editing.ReanchorGizmo( Pane.State, Pane.pViewport->size(), *Pane.Cursor );

        emit cameraViewChanged( Pane.State.GetCameraView() );
        m_Editing.InvalidateHitCycle( Pane.State );

        if ( m_Tool == ViewTool::Decal && iIndex == m_iHovered )
            emit decalHoverChanged( !m_bMouseLook && Pane.Cursor ? Pane.State.PickFace( m_Document, *Pane.Cursor, Pane.pViewport->size() ) : std::nullopt );

        Refresh( iIndex );

        if ( bMoved && m_Panes[iIndex].State.Preferences.bCenterOnCamera )
        {
            const auto vecPosition = m_Panes[iIndex].State.vecCameraPosition;
            CenterOrthographic( vecPosition );

            emit cameraCenterRequested( vecPosition );
        }
        else
        {
            emit statusChanged();
        }
    }

    void MapViews::StopCameraMovement()
    {
        const int iPrevious = m_iMovementPane;
        m_MovementTimer.stop();
        m_MovementKeys.clear();
        m_HeldCameraKeys.clear();
        m_iMovementPane = -1;
        m_dblStrafeTime = m_dblForwardTime = 0;

        if ( iPrevious >= 0 )
            UpdateCrosshair( iPrevious );
    }

    void MapViews::EndNavigation()
    {
        StopCameraMovement();
        auto &Pane = m_Panes[m_iActive];

        if ( m_bMouseLook )
        {
            m_bMouseLook = false;
#if defined( Q_OS_LINUX )
            m_pWaylandLock.reset();
#endif

            if ( !QGuiApplication::platformName().startsWith( "wayland" ) )
            {
                QScopedValueRollback<bool> Releasing( m_bReleasingMouse, true );
                Pane.pViewport->releaseMouse();
                QCursor::setPos( m_PreviousGlobalCursor );
            }
        }

        m_bSpace = false;
        m_OrthoPanButton = Qt::NoButton;

        if ( Pane.pViewport )
            UpdateCursor( m_iActive );
    }

    void MapViews::ToggleMouseLook( int iIndex )
    {
        if ( m_bMouseLook )
        {
            EndNavigation();

            return;
        }

        auto &Pane = m_Panes[iIndex];

        if ( !Pane.State.Preferences.bMouseLook )
            return;

        Activate( iIndex, true );

        if ( m_iGesturePane == iIndex && m_Editing.DrawingCameraBlock() )
            m_Editing.PauseCameraDraft();
        else
            CancelCameraGesture();

        m_bMouseLook = true;
        ClearTerrain();

        if ( QGuiApplication::platformName().startsWith( "wayland" ) )
        {
            m_LastMouse = Pane.Cursor.value_or( Middle( Pane.pViewport->size() ) );
#if defined( Q_OS_LINUX )
            m_pWaylandLock = WaylandPointerLock::Request( *Pane.pViewport );

            if ( m_pWaylandLock )
            {
                connect( m_pWaylandLock.get(), &WaylandPointerLock::motion, this, [this, iIndex]( QPointF Delta )
                         {
                             m_Panes[iIndex].State.RotateBy( Delta );
                             CameraChanged( iIndex, false );
                         } );
                connect( m_pWaylandLock.get(), &WaylandPointerLock::released, this, &MapViews::EndNavigation );
            }
#endif
        }
        else
        {
            m_PreviousGlobalCursor = QCursor::pos();
            Pane.pViewport->grabMouse( Qt::BlankCursor );
            const auto Center = Pane.pViewport->rect().center();
            m_LastMouse = Center;
            QCursor::setPos( Pane.pViewport->mapToGlobal( Center ) );
        }

        UpdateCursor( iIndex );
    }

    void MapViews::AdvanceCamera()
    {
        if ( m_MovementKeys.empty() )
            return;

        const double dblInterval = std::clamp( double( m_MovementClock.nsecsElapsed() ) / 1e9, 0.0, 0.1 );
        m_MovementClock.start();
        auto &State = m_Panes[m_iMovementPane].State;
        const int iForward = int( m_MovementKeys.contains( Qt::Key_W ) ) - int( m_MovementKeys.contains( Qt::Key_S ) );
        const int iRight = int( m_MovementKeys.contains( Qt::Key_D ) ) - int( m_MovementKeys.contains( Qt::Key_A ) );
        const int iYaw = int( m_MovementKeys.contains( Qt::Key_Left ) ) - int( m_MovementKeys.contains( Qt::Key_Right ) );
        const int iPitch = int( m_MovementKeys.contains( Qt::Key_Up ) ) - int( m_MovementKeys.contains( Qt::Key_Down ) );
        constexpr double KEY_TURN_DEGREES_PER_SECOND = 90.0;

        if ( iYaw || iPitch )
            State.TurnBy( iYaw * KEY_TURN_DEGREES_PER_SECOND * dblInterval, iPitch * KEY_TURN_DEGREES_PER_SECOND * dblInterval );

        const double dblLength = std::hypot( double( iForward ), double( iRight ) );

        if ( dblLength == 0 )
        {
            if ( iYaw || iPitch )
                CameraChanged( m_iMovementPane, false );

            return;
        }

        const auto fnDistance = [&]( int iDirection, double &dblElapsed )
        {
            if ( !iDirection )
                return 0.0;

            const double dblStep = State.TravelDistance( dblElapsed + dblInterval ) - State.TravelDistance( dblElapsed );
            dblElapsed = std::min( dblElapsed + dblInterval, State.Preferences.dblTimeToTopSpeed );

            return iDirection * dblStep / dblLength;
        };

        const double dblStrafe = fnDistance( iRight, m_dblStrafeTime );
        const double dblAdvance = fnDistance( iForward, m_dblForwardTime );

        if ( dblStrafe || dblAdvance )
        {
            State.MoveBy( dblStrafe, 0, dblAdvance );
            CameraChanged( m_iMovementPane, true );
        }
    }

    MapViews *MapViews::HoveredSibling() const
    {
        for ( auto pSibling : window()->findChildren<MapViews *>() )
        {
            if ( pSibling == this || pSibling->m_iHovered < 0 )
                continue;

            const auto &Pane = pSibling->m_Panes[pSibling->m_iHovered];

            if ( Pane.Cursor && Pane.pViewport->isVisible() && Pane.pViewport->underMouse() )
                return pSibling;
        }

        return nullptr;
    }

    bool MapViews::HandleCameraMovement( QKeyEvent *pEvent )
    {
        const int iPhysical = pEvent->key();

        if ( pEvent->type() == QEvent::KeyRelease )
        {
            auto pTarget = this;

            if ( !m_HeldCameraKeys.contains( iPhysical ) )
            {
                const auto Siblings = window()->findChildren<MapViews *>();
                const auto Owner = std::ranges::find_if( Siblings, [this, iPhysical]( const MapViews *pSibling )
                                                         {
                                                             return &pSibling->m_Document == &m_Document && pSibling->m_HeldCameraKeys.contains( iPhysical );
                                                         } );

                if ( Owner == Siblings.end() )
                    return false;

                pTarget = *Owner;
            }

            if ( !pEvent->isAutoRepeat() )
            {
                pTarget->AdvanceCamera();
                const int iKey = pTarget->m_HeldCameraKeys.at( iPhysical );
                pTarget->m_HeldCameraKeys.erase( iPhysical );

                if ( std::ranges::none_of( pTarget->m_HeldCameraKeys, [iKey]( const auto &Held )
                                           {
                                               return Held.second == iKey;
                                           } ) )
                    pTarget->m_MovementKeys.erase( iKey );

                if ( iKey == Qt::Key_A || iKey == Qt::Key_D || iKey == Qt::Key_W || iKey == Qt::Key_S )
                    ( iKey == Qt::Key_A || iKey == Qt::Key_D ? pTarget->m_dblStrafeTime : pTarget->m_dblForwardTime ) = 0;

                if ( pTarget->m_MovementKeys.empty() )
                    pTarget->StopCameraMovement();
            }

            pEvent->accept();

            return true;
        }

        if ( m_bSpace && !m_bMouseLook )
            return false;

        // Peter: Keep the physical key for release even if the user lets go of a chord's modifier first.
        static const std::pair<const char *, int> Controls[] = {
            { "camera.forward", Qt::Key_W }, { "camera.back", Qt::Key_S }, { "camera.left", Qt::Key_A }, { "camera.right", Qt::Key_D }, { "camera.turnLeft", Qt::Key_Left }, { "camera.turnRight", Qt::Key_Right }, { "camera.up", Qt::Key_Up }, { "camera.down", Qt::Key_Down } };
        const auto Found = std::ranges::find_if( Controls, [&]( const auto &Control )
                                                 {
                                                     return ShortcutMatches( Control.first, *pEvent );
                                                 } );

        if ( Found == std::end( Controls ) )
            return false;

        const int iKey = Found->second;
        const bool bTurn = iKey == Qt::Key_Left || iKey == Qt::Key_Right || iKey == Qt::Key_Up || iKey == Qt::Key_Down;

        auto pTarget = !m_bMouseLook && m_iHovered < 0 ? HoveredSibling() : this;

        if ( !pTarget || &pTarget->m_Document != &m_Document )
            return false;

        const int iIndex = m_bMouseLook ? m_iActive : pTarget->m_iHovered;

        if ( iIndex < 0 || pTarget->m_Panes[iIndex].State.ProjectionValue != Projection::Camera )
            return false;

        pEvent->accept();

        if ( pEvent->type() == QEvent::ShortcutOverride || pEvent->isAutoRepeat() )
            return true;

        if ( pTarget->m_iGesturePane == iIndex && pTarget->m_Editing.DrawingCameraBlock() )
            pTarget->m_Editing.PauseCameraDraft();
        else if ( pTarget->m_Editing.ActiveGizmo() == GizmoHandle::None )
            pTarget->CancelCameraGesture();

        if ( pTarget->m_iMovementPane == iIndex )
        {
            pTarget->AdvanceCamera();
        }
        else
        {
            pTarget->StopCameraMovement();
            pTarget->m_iMovementPane = iIndex;
            pTarget->UpdateCrosshair( iIndex );
            pTarget->m_MovementClock.start();
            pTarget->m_MovementTimer.start();
        }

        pTarget->m_HeldCameraKeys[iPhysical] = iKey;

        if ( pTarget->m_MovementKeys.insert( iKey ).second && !bTurn )
            ( iKey == Qt::Key_A || iKey == Qt::Key_D ? pTarget->m_dblStrafeTime : pTarget->m_dblForwardTime ) = 0;

        return true;
    }

    const ViewState_t &MapViews::NudgeView( const ViewState_t &Focused ) const
    {
        if ( Focused.Preferences.bNudgeInHoveredView )
        {
            if ( const auto *pHovered = m_Editing.LastHoveredOrtho() )
                return *pHovered;

            if ( Focused.ProjectionValue == Projection::Camera )
            {
                for ( int iLoopIndex = 0; iLoopIndex < m_nCount; ++iLoopIndex )
                    if ( !m_Panes[iLoopIndex].pPanel->isHidden() && m_Panes[iLoopIndex].State.ProjectionValue != Projection::Camera )
                        return m_Panes[iLoopIndex].State;
            }
        }

        return Focused;
    }

    bool MapViews::HandleArrowKey( int iIndex, QKeyEvent *pEvent )
    {
        const auto fnDirection = [&]( const QString &strPrefix )
        {
            return QPoint( int( ShortcutMatches( strPrefix + "Right", *pEvent ) ) - int( ShortcutMatches( strPrefix + "Left", *pEvent ) ),
                           int( ShortcutMatches( strPrefix + "Up", *pEvent ) ) - int( ShortcutMatches( strPrefix + "Down", *pEvent ) ) );
        };

        auto Direction = fnDirection( "ortho.nudge" );
        const bool bCopy = Direction.isNull();

        if ( bCopy )
            Direction = fnDirection( "ortho.copy" );

        if ( Direction.isNull() )
            return false;

        const int iHorizontal = Direction.x();
        const int iVertical = Direction.y();
        auto &Focused = m_Panes[iIndex].State;
        const auto &View = NudgeView( Focused );
        const bool bNudgeObjects = Focused.Preferences.bArrowNudge && m_Tool == ViewTool::Selection &&
                                   View.ProjectionValue != Projection::Camera && m_Editing.HasObjectSelection() &&
                                   !m_Editing.HasDraft() && !m_Editing.PointerDown() && m_iAnnotationPane < 0;
        const bool bNudgeHandles = !bCopy && m_Tool == ViewTool::Vertex && m_Editing.HasVertexSelection() && !m_Editing.VertexScaleActive() &&
                                   View.ProjectionValue != Projection::Camera;

        if ( !bNudgeObjects && !bNudgeHandles && ( bCopy || Focused.ProjectionValue == Projection::Camera ) )
            return false;

        pEvent->accept();

        if ( pEvent->type() == QEvent::ShortcutOverride || m_iAnnotationPane >= 0 )
            return true;

        if ( bNudgeObjects )
        {
            const auto vecDelta = ( View.RightAxis() * iHorizontal + View.UpAxis() * iVertical ) * float( View.SnapStep() );
            m_Editing.TransformSelection( BrushTransform_t::Translation( { vecDelta.x(), vecDelta.y(), vecDelta.z() } ),
                                          bCopy, View.Preferences.bKeepGroupWhenCloning );
        }
        else if ( bNudgeHandles )
        {
            m_Editing.NudgeVertices( View, iHorizontal, iVertical );
        }
        else if ( !m_Editing.PointerDown() )
        {
            m_Editing.InvalidateHitCycle( Focused );
            Focused.PanBy( QPointF( -iHorizontal * 16, iVertical * 16 ) );
            Refresh( iIndex );

            emit statusChanged();
        }

        return true;
    }

    bool MapViews::HandleKey( int iIndex, QKeyEvent *pEvent )
    {
        const auto fnKey = [&]( const QString &strID )
        {
            return ShortcutMatches( strID, *pEvent );
        };
        const auto Type = pEvent->type();

        if ( HandleCameraMovement( pEvent ) )
            return true;

        if ( Type == QEvent::KeyRelease )
        {
            if ( pEvent->key() == m_iNavigationKey && m_bSpace )
            {
                if ( !pEvent->isAutoRepeat() )
                    m_bSpace = false;

                UpdateCursor( m_iActive );

                return true;
            }

            return false;
        }

        const bool bCancelKey = fnKey( "viewport.cancel" );
        const bool bShift = fnKey( "viewport.enclose" );
        const bool bConfirmKey = bShift || fnKey( "viewport.confirm" );
        const bool bExactKey = fnKey( "viewport.dimensions" );

        if ( ( m_bMouseLook || m_bSpace || m_iMovementPane == iIndex ) && ( m_Editing.Model() || m_Editing.DrawingCameraBlock() ) &&
             ( bConfirmKey || bExactKey ) )
        {
            pEvent->accept();

            return true;
        }

        if ( m_Editing.Model() && ( bCancelKey || bConfirmKey || bExactKey ) )
        {
            pEvent->accept();

            if ( Type == QEvent::KeyPress && !pEvent->isAutoRepeat() )
            {
                if ( bCancelKey )
                    m_Editing.CancelModel();
                else if ( bExactKey )
                    OpenModeling( m_Editing.Model()->Parameters.Mode );
                else
                    m_Editing.ConfirmModel();
            }

            return true;
        }

        if ( bExactKey && m_Editing.DrawingCameraBlock() && !m_Editing.PointerDown() )
        {
            pEvent->accept();

            if ( Type == QEvent::KeyPress && !pEvent->isAutoRepeat() )
                OpenConstructionControls( true );

            return true;
        }

        if ( bCancelKey && m_Editing.ActiveGizmo() != GizmoHandle::None )
        {
            pEvent->accept();

            if ( Type == QEvent::KeyPress )
                CancelPointer();

            return true;
        }

        const auto &Camera = m_Panes[iIndex].State;

        const bool bCameraToolKey = Camera.ProjectionValue == Projection::Camera && Camera.Preferences.bWorldBuilding &&
                                    m_Panes[iIndex].pViewport->hasFocus() && !m_bMouseLook && !m_bSpace &&
                                    !m_bEntityPicking && !m_Editing.PickingWorkplane() && !m_Editing.PointerDown() &&
                                    m_iMovementPane < 0 && m_iPaintPane < 0 && !QApplication::activeModalWidget() && !QApplication::activePopupWidget();

        if ( m_Tool == ViewTool::Clip && Camera.ProjectionValue == Projection::Camera && Camera.Preferences.bWorldBuilding &&
             fnKey( "clip.remove" ) && !m_bMouseLook && !m_bSpace && !QApplication::activeModalWidget() && !QApplication::activePopupWidget() )
        {
            pEvent->accept();

            if ( bCameraToolKey && Type == QEvent::KeyPress && !pEvent->isAutoRepeat() )
                m_Editing.RemoveClipPoint();

            return true;
        }

        if ( bCameraToolKey && m_Editing.CanToggleClipPoints() && fnKey( "clip.points" ) )
        {
            pEvent->accept();

            if ( Type == QEvent::KeyPress && !pEvent->isAutoRepeat() )
                m_Editing.ToggleCameraClipPoints();

            return true;
        }

        if ( bCameraToolKey && m_Tool == ViewTool::Selection && Camera.Preferences.bShowGizmo && fnKey( "selection.gizmo" ) )
        {
            pEvent->accept();

            if ( Type == QEvent::KeyPress && !pEvent->isAutoRepeat() )
            {
                const auto Mode = m_Editing.GetGizmoMode();
                m_Editing.SetGizmoMode( Mode == GizmoMode::Move ? GizmoMode::Rotate : Mode == GizmoMode::Rotate ? GizmoMode::Scale
                                                                                                                : GizmoMode::Move );
            }

            return true;
        }

        const bool bPrevious = fnKey( "selection.previous" );
        const bool bNext = fnKey( "selection.next" );

        if ( ( bPrevious || bNext ) && m_Tool == ViewTool::Selection &&
             Camera.ShowBounds() && !m_Editing.PointerDown() && Camera.Overlay.Grip && m_Panes[iIndex].Cursor )
        {
            pEvent->accept();

            if ( Type == QEvent::KeyPress )
            {
                auto &Pane = m_Panes[iIndex];
                Pane.State.Overlay.Grip = Camera.EditHandleAt( *Pane.Cursor, Pane.pViewport->size(), bPrevious ? 1 : -1 );
                Pane.pViewport->RequestFrame();
            }

            return true;
        }

        if ( m_HitCycle && ( bPrevious || bNext || bCancelKey ) )
        {
            pEvent->accept();

            if ( Type == QEvent::KeyPress )
            {
                m_HitTimer.stop();

                if ( bCancelKey )
                    EndHitCycle( false );
                else
                    StepHit( bPrevious ? -1 : 1 );
            }

            return true;
        }

        const bool bTerrainX = fnKey( "terrain.x" );
        const bool bTerrainY = fnKey( "terrain.y" );
        const bool bTerrainAxisKey = bTerrainX || bTerrainY || fnKey( "terrain.z" );

        if ( m_Tool == ViewTool::Terrain && !m_bMouseLook && !m_bSpace && !m_bEntityPicking && bTerrainAxisKey )
        {
            pEvent->accept();

            if ( Type == QEvent::KeyPress && !pEvent->isAutoRepeat() )
                SetTerrainAxis( bTerrainX ? BuildAxis::X : bTerrainY ? BuildAxis::Y
                                                                     : BuildAxis::Z );

            return true;
        }

        if ( m_bHasLeakPoints && ( fnKey( "viewport.leakPrevious" ) || fnKey( "viewport.leakNext" ) ) )
        {
            if ( Type == QEvent::ShortcutOverride )
                pEvent->accept();
            else
                emit annotationKeyRequested( fnKey( "viewport.leakPrevious" ) ? Qt::Key_Home : Qt::Key_End );

            return true;
        }

        if ( !m_bSpace && !m_bMouseLook && m_OrthoPanButton == Qt::NoButton )
        {
            if ( HandleArrowKey( iIndex, pEvent ) )
                return true;

            const auto &State = m_Panes[iIndex].State;

            if ( bCancelKey && ( m_Editing.PivotEditing() || m_iPaintPane >= 0 || m_iTerrainDragPane >= 0 || m_Editing.PickingWorkplane() ) )
            {
                if ( Type == QEvent::ShortcutOverride )
                {
                    pEvent->accept();
                }
                else if ( !pEvent->isAutoRepeat() )
                {
                    CancelPointer();

                    if ( m_Editing.PivotEditing() )
                        m_Editing.SetPivotEditing( false );

                    m_Editing.SetPickingWorkplane( false );
                }

                return true;
            }

            const bool bAnnotationDelete = fnKey( "annotation.delete" );
            const bool bAnnotationPrevious = fnKey( "annotation.previous" );
            const bool bAnnotationKey = ( m_Tool == ViewTool::Camera || m_Tool == ViewTool::Path ) &&
                                        ( bAnnotationDelete || ( m_Tool == ViewTool::Camera && ( bAnnotationPrevious || fnKey( "annotation.next" ) ) ) );
            const bool bCancelAnnotation = bCancelKey && m_iAnnotationPane >= 0;

            if ( bAnnotationKey || bCancelAnnotation )
            {
                if ( Type == QEvent::ShortcutOverride )
                {
                    pEvent->accept();
                }
                else if ( !pEvent->isAutoRepeat() )
                {
                    CancelPointer();

                    if ( !bCancelAnnotation )
                        emit annotationKeyRequested( bAnnotationDelete ? Qt::Key_Delete : bAnnotationPrevious ? Qt::Key_PageUp
                                                                                                              : Qt::Key_PageDown );
                }

                return true;
            }

            const bool bPointDraft = m_Tool == ViewTool::Entity && State.EntityPlacement.has_value();
            const bool bConfirmPoint = bPointDraft && bConfirmKey;
            const bool bCancelPoint = bPointDraft && bCancelKey;

            if ( bConfirmPoint || bCancelPoint )
            {
                if ( Type == QEvent::ShortcutOverride )
                    pEvent->accept();
                else if ( !pEvent->isAutoRepeat() )
                {
                    if ( bConfirmPoint )
                        emit pointPlacementConfirmed();
                    else
                        emit pointPlacementCancelled();
                }

                return true;
            }

            if ( fnKey( "block.undoCorner" ) && m_Tool == ViewTool::Block && m_Editing.GetBlockShape() == BlockShape::Polygon && m_Editing.HasDraft() )
            {
                if ( Type == QEvent::ShortcutOverride )
                    pEvent->accept();
                else
                    m_Editing.RemovePolygonNode();

                return true;
            }

            const bool bActiveClip = m_Tool == ViewTool::Clip && m_Editing.HasGeometryDraft();
            const bool bEscape = bCancelKey &&
                                 ( m_Editing.HasDraft() || m_Editing.HasGeometryDraft() || m_Editing.VertexScaleActive() || m_Editing.PointerDown() );
            const bool bEnter = bConfirmKey &&
                                ( m_Editing.HasDraft() || bActiveClip || m_Editing.VertexScaleActive() );
            const bool bDimensions = fnKey( "ortho.clip" ) && bActiveClip && State.ProjectionValue != Projection::Camera;
            const bool bCycle = m_Tool == ViewTool::Selection && ( bPrevious || bNext );

            if ( bEscape || bEnter || bCycle || bDimensions )
            {
                if ( Type == QEvent::ShortcutOverride )
                {
                    pEvent->accept();

                    return true;
                }

                if ( ( bEscape || bEnter ) && m_Editing.VertexScaleActive() )
                {
                    if ( pEvent->isAutoRepeat() )
                        return true;

                    if ( m_Editing.HasDraft() || m_Editing.PointerDown() )
                    {
                        if ( bEscape )
                            m_Editing.CancelPointerGesture();
                        else
                            m_Editing.AcceptDraft( State, bShift );
                    }
                    else
                    {
                        m_Editing.EndVertexScale();
                    }
                }
                else if ( bEscape )
                {
                    if ( !m_Editing.CancelClipDrag() )
                        m_Editing.Cancel();
                }
                else if ( bEnter )
                {
                    if ( bActiveClip )
                        m_Editing.ConfirmClip();
                    else
                        m_Editing.AcceptDraft( State, bShift );
                }
                else if ( bDimensions )
                {
                    m_Editing.ToggleClipDimensions();
                }
                else
                {
                    m_Editing.CycleHit( State, bPrevious ? -1 : 1 );
                }

                return true;
            }
        }

        int iPreset = 0;

        while ( iPreset < 10 && !fnKey( QStringLiteral( "ortho.zoom%1" ).arg( iPreset ) ) )
            ++iPreset;

        const bool bDigitKey = iPreset < 10;
        const bool bOrthoCycle = fnKey( "ortho.cycle" );

        if ( bDigitKey && !m_bSpace && !m_bMouseLook )
        {
            if ( auto pSibling = HoveredSibling() )
            {
                const auto &Pane = pSibling->m_Panes[pSibling->m_iHovered];

                if ( &pSibling->m_Document == &m_Document && Pane.State.ProjectionValue != Projection::Camera )
                {
                    if ( Type == QEvent::ShortcutOverride )
                        pEvent->accept();
                    else
                        pSibling->ZoomPane( pSibling->m_iHovered, ViewState_t::PresetZoom( iPreset ), *Pane.Cursor, false );
                }

                return true;
            }
        }

        if ( !m_bSpace && !m_bMouseLook && m_OrthoPanButton == Qt::NoButton && !bOrthoCycle )
        {
            for ( int iLoopIndex = 0; iLoopIndex < m_nCount; ++iLoopIndex )
                if ( m_Panes[iLoopIndex].pViewport->underMouse() && m_Panes[iLoopIndex].pViewport->isVisible() )
                {
                    iIndex = iLoopIndex;

                    break;
                }
        }

        auto &Pane = m_Panes[iIndex];
        const bool bCamera = Pane.State.ProjectionValue == Projection::Camera;
        const bool bAll = fnKey( "ortho.allIn" ) || fnKey( "ortho.allOut" );
        const bool bZoomOut = fnKey( "ortho.out" ) || fnKey( "ortho.allOut" );
        const bool bZoomKey = !bCamera && ( bZoomOut || bAll || fnKey( "ortho.in" ) || bDigitKey );
        const bool bCameraGridKey = bCamera && fnKey( "camera.grid" );
        const bool bCameraKey = bCameraGridKey || ( bCamera && ( fnKey( "camera.look" ) || fnKey( "camera.stats" ) ) );
        const bool bOrthoTab = !bCamera && bOrthoCycle;
        const bool bCancel = bCancelKey && ( m_bMouseLook || m_bSpace || m_OrthoPanButton != Qt::NoButton );
        const bool bSpaceKey = fnKey( "viewport.navigate" );

        if ( !bZoomKey && !bSpaceKey && !bCancel && !bCameraKey && !bOrthoTab )
            return false;

        if ( Type == QEvent::ShortcutOverride )
        {
            pEvent->accept();

            return true;
        }

        Activate( iIndex, true );

        if ( bSpaceKey )
        {
            if ( !pEvent->isAutoRepeat() )
            {
                if ( m_iGesturePane == iIndex && m_Editing.DrawingCameraBlock() )
                    m_Editing.PauseCameraDraft();
                else
                    CancelPointer();

                m_iNavigationKey = pEvent->key();
                m_bSpace = true;
            }

            UpdateCursor( iIndex );
        }
        else if ( bZoomKey )
        {
            const double dblZoom = bDigitKey ? ViewState_t::PresetZoom( iPreset )
                                             : Pane.State.dblZoom * ( bZoomOut ? 0.5 : 2 );
            ZoomPane( iIndex, dblZoom, Pane.Cursor.value_or( Middle( Pane.pViewport->size() ) ), bAll );
        }
        else if ( !pEvent->isAutoRepeat() )
        {
            if ( bOrthoTab )
            {
                const auto Next = Pane.State.ProjectionValue == Projection::Top    ? Projection::Side
                                  : Pane.State.ProjectionValue == Projection::Side ? Projection::Front
                                                                                   : Projection::Top;
                SetProjection( Next );
            }
            else if ( fnKey( "camera.look" ) )
            {
                ToggleMouseLook( iIndex );
            }
            else if ( bCameraGridKey )
            {
                ToggleCameraGrid();
            }
            else if ( fnKey( "camera.stats" ) )
            {
                if ( Pane.State.DisplayModeValue != DisplayMode::LightingPreview )
                    Pane.bShowCameraDiagnostics = !Pane.bShowCameraDiagnostics;

                Refresh( iIndex );
            }
            else if ( bCancel )
            {
                EndNavigation();
            }
        }

        return true;
    }

    bool MapViews::TryPickEntity( QObject *pReceiver, const QMouseEvent &Mouse, std::optional<EntityId> &Target )
    {
        for ( int iIndex = 0; iIndex < m_nCount; ++iIndex )
        {
            auto &Pane = m_Panes[iIndex];

            if ( Pane.pViewport != pReceiver )
                continue;

            if ( Mouse.button() != Qt::LeftButton )
                return true;

            Activate( iIndex, true );
            Pane.Cursor = Mouse.position();
            m_LastMouse = *Pane.Cursor;
            const auto Size = Pane.pViewport->size();
            Target = Pane.State.PickPointEntity( m_Document, *Pane.Cursor, Size, Pane.pViewport->SpriteSeconds() );

            if ( !Target )
            {
                const auto Solids = Pane.State.Hits( m_Document, *Pane.Cursor, Size, true );

                if ( !Solids.empty() )
                    Target = m_Document.OwnerOf( Solids.front() );
            }

            return true;
        }

        return false;
    }

    std::vector<MapViews::ObjectHit_t> MapViews::ObjectsAt( int iPane, QPointF Pixel ) const
    {
        const auto &Pane = m_Panes[iPane];
        const auto &View = Pane.State;
        const auto Size = Pane.pViewport->size();
        ObjectDepths Depths;
        View.Hits( m_Document, Pixel, Size, false, &Depths );
        View.PickPointEntity( m_Document, Pixel, Size, Pane.pViewport->SpriteSeconds(), false, nullptr, &Depths );
        std::sort( Depths.begin(), Depths.end() );

        if ( View.Preferences.bReverseSelection )
            std::reverse( Depths.begin(), Depths.end() );

        std::vector<MapMemberID> Members;

        for ( const auto &Entry : Depths )
            Members.push_back( Entry.second );

        const auto Level = m_Editing.GetSelectionLevel();
        std::map<MapMemberID, MapMemberID> Roots;
        std::map<MapMemberID, std::vector<MapMemberID>> Units;

        if ( Level != SelectionLevel::Solids && !Members.empty() )
        {
            Units = SelectionUnits( m_Document, Members, Level == SelectionLevel::Groups ? GroupFocus::WholeGroup : GroupFocus::Individual );

            for ( auto &[Key, Unit] : Units )
            {
                std::erase_if( Unit, [&]( MapMemberID Member )
                               {
                                   if ( auto pID = std::get_if<ObjectID_t>( &Member ) )
                                   {
                                       const auto pBrush = m_Document.FindBrush( *pID );

                                       return !pBrush || !VisibleViewportBrush( View, *pID, *pBrush );
                                   }

                                   return !View.pPointEntities || std::ranges::find( View.pPointEntities->Points, std::get<EntityId>( Member ), &PointEntityView_t::ID ) == View.pPointEntities->Points.end();
                               } );

                for ( auto Member : Unit )
                    Roots[Member] = Key;
            }
        }

        std::vector<ObjectHit_t> Result;
        std::set<MapMemberID> Seen;

        for ( const auto Member : Members )
        {
            const auto Key = Roots.contains( Member ) ? Roots.at( Member ) : Member;

            if ( !Seen.insert( Key ).second )
                continue;

            ObjectHit_t Hit;
            Hit.Members = Units.contains( Key ) ? std::move( Units.at( Key ) ) : std::vector<MapMemberID>{ Member };
            const auto pSolid = std::get_if<ObjectID_t>( &Member );
            auto Owner = pSolid ? m_Document.OwnerOf( *pSolid ) : std::optional{ std::get<EntityId>( Member ) };
            const auto pEntity = Owner ? m_Document.FindEntity( *Owner ) : nullptr;
            Hit.bEntity = pEntity != nullptr;

            if ( pSolid )
            {
                const auto Bounds = m_Document.FindBrush( *pSolid )->Bounds();
                Hit.vecCenter = ( Bounds.vecMins + Bounds.vecMaxs ) * 0.5;
            }
            else if ( pEntity )
                Hit.vecCenter = EntityOrigin( *pEntity ).value_or( Vec3{} );

            Hit.strLabel = pEntity ? QString::fromStdString( pEntity->strClassName ) : tr( "Brush" );

            if ( pEntity )
            {
                const auto strName = QString::fromUtf8( EntityProperty( *pEntity, "targetname" ) );

                if ( !strName.isEmpty() )
                    Hit.strLabel += " - " + strName;
            }

            if ( Key != Member && std::holds_alternative<ObjectID_t>( Key ) )
                Hit.strLabel.prepend( tr( "Group - " ) );

            Hit.strLabel += QStringLiteral( " #%1" ).arg( std::visit( []( auto ID )
                                                                      {
                                                                          return ID.nNumber;
                                                                      },
                                                                      Key ) );
            Result.push_back( std::move( Hit ) );
        }

        return Result;
    }

    void MapViews::SelectHits( const std::vector<ObjectHit_t> &Hits, const std::vector<int> &Indices, bool bAdd, bool bToggle )
    {
        auto Brushes = bAdd ? m_Editing.GetSelection() : std::set<ObjectID_t>{};
        auto Points = bAdd ? m_Editing.SelectedPoints() : std::set<EntityId>{};

        for ( int i : Indices )
        {
            const auto &Members = Hits[i].Members;
            const bool bRemove = bToggle && std::ranges::all_of( Members, [&]( auto Member )
                                                                 {
                                                                     if ( auto pID = std::get_if<ObjectID_t>( &Member ) )
                                                                         return Brushes.contains( *pID );

                                                                     return Points.contains( std::get<EntityId>( Member ) );
                                                                 } );

            for ( auto Member : Members )
            {
                if ( auto pID = std::get_if<ObjectID_t>( &Member ) )
                {
                    if ( bRemove )
                        Brushes.erase( *pID );
                    else
                        Brushes.insert( *pID );
                }
                else if ( bRemove )
                    Points.erase( std::get<EntityId>( Member ) );
                else
                    Points.insert( std::get<EntityId>( Member ) );
            }
        }

        m_Editing.SetSelection( std::move( Brushes ), bAdd, std::move( Points ) );
    }

    QString MapViews::HitStatus() const
    {
        if ( !m_HitCycle || !m_HitCycle->bStarted )
            return {};

        const auto &Cycle = *m_HitCycle;

        return tr( "%1 / %2 - %3" ).arg( Cycle.iIndex + 1 ).arg( Cycle.Hits.size() ).arg( Cycle.Hits[Cycle.iIndex].strLabel );
    }

    void MapViews::StepHit( int iStep )
    {
        if ( m_HitCycle->Version != m_Document.Version() )
        {
            EndHitCycle( false );

            return;
        }

        if ( m_HitCycle->bBrushPick )
        {
            auto Pending = std::exchange( m_HitCycle, std::nullopt );

            for ( int i = 0; i < std::abs( iStep ); ++i )
                m_Editing.CycleHit( m_Panes[Pending->iPane].State, iStep );

            m_HitCycle = std::move( Pending );
        }

        auto &Cycle = *m_HitCycle;
        const int nCount = int( Cycle.Hits.size() );
        Cycle.iIndex = ( Cycle.iIndex + iStep % nCount + nCount ) % nCount;
        Cycle.bStarted = true;
        auto &Pane = m_Panes[Cycle.iPane];
        Pane.State.OutlineMembers( m_Document, Cycle.Hits[Cycle.iIndex].Members, Pane.pViewport->size() );
        Pane.pViewport->RequestFrame();
        emit statusChanged();
    }

    void MapViews::EndHitCycle( bool bConfirm )
    {
        if ( !m_HitCycle )
            return;

        auto Cycle = std::move( *m_HitCycle );
        m_HitCycle.reset();
        m_HitTimer.stop();
        auto &Pane = m_Panes[Cycle.iPane];
        Pane.State.CandidateOutline.clear();
        Pane.pViewport->RequestFrame();

        if ( Cycle.bBrushPick )
        {
            if ( bConfirm )
                m_Editing.Release( Pane.State, Pane.pViewport->size(), Cycle.Press->position(), Cycle.Press->modifiers() );
            else
                m_Editing.CancelPointerGesture();
        }
        else if ( bConfirm && Cycle.Version == m_Document.Version() )
            SelectHits( Cycle.Hits, { Cycle.iIndex }, Cycle.bToggle, Cycle.bToggle );

        emit statusChanged();
    }

    bool MapViews::eventFilter( QObject *pObject, QEvent *pEvent )
    {
        return RouteViewportEvent( pObject, pEvent, false );
    }

    bool MapViews::RouteViewportEvent( QObject *pObject, QEvent *pEvent, bool bDeferred )
    {
        int iIndex = 0;

        while ( iIndex < m_nCount && pObject != m_Panes[iIndex].pViewport )
            ++iIndex;

        if ( iIndex == m_nCount )
            return QWidget::eventFilter( pObject, pEvent );

        auto &Pane = m_Panes[iIndex];
        Pane.State.dblPixelRatio = Pane.pViewport->devicePixelRatioF();
        const auto Type = pEvent->type();

        if ( m_HitCycle && m_HitCycle->iPane == iIndex )
        {
            if ( Type == QEvent::Leave || Type == QEvent::FocusOut || Type == QEvent::UngrabMouse || Type == QEvent::Hide ||
                 Type == QEvent::Resize || m_HitCycle->Version != m_Document.Version() )
                EndHitCycle( false );
            else if ( Type == QEvent::Wheel )
            {
                const auto pWheel = static_cast<QWheelEvent *>( pEvent );
                m_HitTimer.stop();
                auto &Cycle = *m_HitCycle;
                Cycle.iWheel -= pWheel->angleDelta().y() ? pWheel->angleDelta().y() : pWheel->pixelDelta().y();
                const int iStep = Cycle.iWheel / 120;
                Cycle.iWheel %= 120;

                if ( iStep )
                    StepHit( iStep );

                return true;
            }
            else if ( Type == QEvent::MouseButtonDblClick || Type == QEvent::MouseButtonPress )
                return true;
            else if ( Type == QEvent::MouseMove || Type == QEvent::MouseButtonRelease )
            {
                const auto pMouse = static_cast<QMouseEvent *>( pEvent );
                const bool bRelease = Type == QEvent::MouseButtonRelease && pMouse->button() == Qt::LeftButton;

                if ( !InsideViewport( pMouse->position(), Pane.pViewport->size() ) )
                {
                    EndHitCycle( false );

                    return true;
                }

                if ( m_HitCycle->bStarted )
                {
                    if ( bRelease )
                        EndHitCycle( true );

                    return true;
                }

                const auto Press = m_HitCycle->Press;
                const int nThreshold = m_HitCycle->bToggle ? QApplication::startDragDistance() : 3;

                if ( !bRelease && ( pMouse->position() - Press->position() ).manhattanLength() < nThreshold )
                    return true;

                // Peter: Defer the ordinary press until we know this is a click or drag.
                // Cycling leaves the original selection, pivot and paint gesture untouched.
                const bool bBrushPick = m_HitCycle->bBrushPick;
                m_HitCycle.reset();
                m_HitTimer.stop();

                if ( !bBrushPick )
                    RouteViewportEvent( pObject, Press.get(), true );
            }
        }

        if ( DragBrushOrigin( iIndex, *pEvent ) )
            return true;

        if ( Type == QEvent::Enter || Type == QEvent::MouseMove || Type == QEvent::MouseButtonPress ||
             Type == QEvent::MouseButtonDblClick || Type == QEvent::MouseButtonRelease || Type == QEvent::Wheel )
        {
            m_CursorModifiers = static_cast<QInputEvent *>( pEvent )->modifiers();

            if ( Type == QEvent::MouseMove && !Pane.pViewport->hasFocus() &&
                 !QApplication::activeModalWidget() && !QApplication::activePopupWidget() &&
                 !m_bMouseLook && !m_bSpace && !m_Editing.PointerDown() && !m_Editing.DrawingCameraBlock() &&
                 static_cast<QMouseEvent *>( pEvent )->buttons() == Qt::NoButton && m_iAnnotationPane < 0 &&
                 m_iTerrainDragPane < 0 && m_iPivotPane < 0 && m_iPaintPane < 0 && m_iEntityPlacementPane < 0 )
            {
                if ( IsPropertyWindow( QApplication::activeWindow(), window() ) && QApplication::applicationState() == Qt::ApplicationActive )
                {
                    window()->activateWindow();
                    Activate( iIndex, true );
                }
                else if ( window()->isActiveWindow() && dynamic_cast<CBrushViewport *>( QApplication::focusWidget() ) )
                {
                    Activate( iIndex, true );
                }
            }

            if ( Type != QEvent::MouseButtonRelease )
            {
                m_iHovered = iIndex;
                m_Editing.HoverView( Pane.State );
            }
        }

        if ( iIndex == m_iActive && m_OrthoPanButton != Qt::NoButton &&
             ( Type == QEvent::MouseMove || Type == QEvent::MouseButtonRelease ) )
        {
            const auto *pMouse = static_cast<QMouseEvent *>( pEvent );
            const bool bReleased = Type == QEvent::MouseButtonRelease && pMouse->button() == m_OrthoPanButton;
            Pane.Cursor = pMouse->position();
            const auto Delta = *Pane.Cursor - m_LastMouse;
            m_LastMouse = *Pane.Cursor;

            if ( ( bReleased || pMouse->buttons().testFlag( m_OrthoPanButton ) ) && !Delta.isNull() )
            {
                const double dblUnitsPerPixel = 2 * Pane.State.dblOrthoHalfWidth / std::max( 1, Pane.pViewport->width() );
                Pane.State.MoveBy( -Delta.x() * dblUnitsPerPixel, Delta.y() * dblUnitsPerPixel, 0 );
                CameraChanged( iIndex, true );
            }

            if ( bReleased )
            {
                m_OrthoPanButton = Qt::NoButton;
                UpdateCursor( iIndex );
            }

            return true;
        }

        if ( Type == QEvent::DevicePixelRatioChange || Type == QEvent::ScreenChangeInternal )
        {
            UpdateCursor( iIndex );
        }
        else if ( Type == QEvent::Resize )
        {
            if ( m_iGesturePane == iIndex || m_iAnnotationPane == iIndex || m_iEntityPlacementPane == iIndex || m_iPivotPane == iIndex ||
                 m_iTerrainDragPane == iIndex )
                CancelPointer();

            m_Editing.InvalidateHitCycle( Pane.State );

            if ( !Pane.pHorizontal->isHidden() )
                UpdateScrollPageSteps( Pane.pHorizontal, Pane.pVertical, Pane.pViewport->size(), Pane.State.dblZoom );

            UpdateCursor( iIndex );
        }
        else if ( Type == QEvent::FocusIn )
        {
            Activate( iIndex, false );
        }
        else if ( Type == QEvent::UngrabMouse && m_bReleasingMouse )
        {
            return false;
        }
        else if ( Type == QEvent::FocusOut || Type == QEvent::Hide || Type == QEvent::UngrabMouse )
        {
            UpdateCameraHover( iIndex, {} );

            if ( iIndex == m_iActive && m_Editing.Model() && m_Editing.Model()->bDragging )
                m_Editing.CancelModel();

            if ( Type == QEvent::Hide && m_iMovementPane == iIndex )
                StopCameraMovement();

            if ( Type == QEvent::Hide && m_iHovered == iIndex )
                m_iHovered = -1;

            if ( ( m_iGesturePane == iIndex && !m_bEditingDimensions ) || m_iAnnotationPane == iIndex || m_iEntityPlacementPane == iIndex || m_iTerrainDragPane == iIndex || m_iPaintPane == iIndex )
                CancelPointer();

            if ( Type == QEvent::FocusOut || Type == QEvent::Hide )
                m_Editing.InvalidateHitCycle( Pane.State );

            if ( iIndex == m_iActive && ( Type != QEvent::UngrabMouse || m_bMouseLook || m_OrthoPanButton != Qt::NoButton ) )
                EndNavigation();
        }
        else if ( Type == QEvent::KeyPress || Type == QEvent::KeyRelease || Type == QEvent::ShortcutOverride )
        {
            auto pKey = static_cast<QKeyEvent *>( pEvent );

            Qt::KeyboardModifier Modifier = Qt::NoModifier;

            switch ( pKey->key() )
            {
            case Qt::Key_Alt:
                Modifier = Qt::AltModifier;
                break;
            case Qt::Key_Shift:
                Modifier = Qt::ShiftModifier;
                break;
            case Qt::Key_Control:
                Modifier = Qt::ControlModifier;
                break;
            case Qt::Key_Meta:
                Modifier = Qt::MetaModifier;
                break;
            }

            const bool bBlockModifier = Pane.State.Preferences.bWorldBuilding && Modifier != Qt::NoModifier && m_Tool == ViewTool::Block && m_Editing.UsesCameraFootprint() &&
                                        Pane.State.ProjectionValue == Projection::Camera && Pane.Cursor && ( m_iHovered == iIndex || m_iGesturePane == iIndex ) &&
                                        ( Pane.State.Preferences.bSnapToVertex || Pane.State.Preferences.bSnapToEdge );

            if ( bBlockModifier )
            {
                // Peter: Keep a standalone Alt release from transferring focus to the menu during a footprint drag.
                pKey->accept();

                if ( Type == QEvent::ShortcutOverride )
                    return true;

                m_CursorModifiers = pKey->modifiers();
                m_CursorModifiers.setFlag( Modifier, Type == QEvent::KeyPress );

                if ( m_iGesturePane == iIndex && m_Editing.DrawingCameraBlock() && m_Editing.PointerDown() )
                    m_Editing.Move( Pane.State, Pane.pViewport->size(), *Pane.Cursor, m_CursorModifiers );
                else if ( m_iHovered == iIndex )
                    UpdateCameraHover( iIndex, Pane.Cursor );

                UpdateCursor( iIndex );

                emit statusChanged();

                return true;
            }

            if ( Type != QEvent::ShortcutOverride && m_CursorModifiers != pKey->modifiers() )
            {
                m_CursorModifiers = pKey->modifiers();

                if ( m_iHovered >= 0 )
                {
                    UpdateCursor( m_iHovered );

                    emit statusChanged();
                }
            }

            return HandleKey( iIndex, pKey );
        }
        else if ( Type == QEvent::Enter )
        {
            Pane.Cursor = static_cast<QEnterEvent *>( pEvent )->position();

            if ( m_iGesturePane == iIndex )
                m_Editing.ReanchorBlockHeight( Pane.State, Pane.pViewport->size(), *Pane.Cursor );

            if ( m_Tool == ViewTool::Extrude || m_Tool == ViewTool::Block )
                UpdateCameraHover( iIndex, Pane.Cursor );

            if ( Pane.State.ProjectionValue == Projection::Camera && m_Tool == ViewTool::Terrain && m_iTerrainDragPane < 0 &&
                 !m_bMouseLook && !m_bSpace && !m_Editing.PickingWorkplane() && !m_bEntityPicking )
                HoverTerrain( iIndex, *Pane.Cursor );

            UpdateCursor( iIndex );

            emit statusChanged();
        }
        else if ( Type == QEvent::Leave )
        {
            UpdateCameraHover( iIndex, {} );

            if ( m_Tool == ViewTool::Terrain && m_iTerrainDragPane < 0 && Pane.State.ProjectionValue == Projection::Camera )
                ClearTerrain();

            if ( m_Tool == ViewTool::Decal && Pane.State.ProjectionValue == Projection::Camera )
                emit decalHoverChanged( {} );

            if ( iIndex == m_iMovementPane && !m_bMouseLook )
                StopCameraMovement();

            if ( iIndex == m_iActive && m_bMouseLook && QGuiApplication::platformName().startsWith( "wayland" ) )
                EndNavigation();

            if ( !m_bMouseLook )
            {
                Pane.Cursor.reset();
                UpdateCursor( iIndex );

                if ( m_iHovered == iIndex )
                {
                    m_iHovered = -1;

                    emit statusChanged();
                }
            }
        }
        else if ( Type == QEvent::ContextMenu && ( m_Tool == ViewTool::Selection || m_Tool == ViewTool::Block || m_Tool == ViewTool::Entity || m_Tool == ViewTool::Vertex ) && !m_bSpace && !m_bMouseLook )
        {
            const auto *pContext = static_cast<QContextMenuEvent *>( pEvent );

            if ( pContext->reason() == QContextMenuEvent::Keyboard )
            {
                Activate( iIndex, true );
                const auto Position = Pane.pViewport->mapToGlobal( Pane.Cursor.value_or( Middle( Pane.pViewport->size() ) ).toPoint() );

                if ( m_Tool == ViewTool::Vertex )
                {
                    m_Editing.SetVertexContext( Pane.State, Pane.pViewport->size(), Pane.pViewport->mapFromGlobal( Position ) );

                    emit selectionContextRequested( Position );
                }
                else if ( m_Tool != ViewTool::Selection )
                {
                    ShowCreateContext( iIndex, Position );
                }
                else if ( m_Editing.HasObjectSelection() || Pane.State.ProjectionValue == Projection::Camera )
                {
                    PrepareObjectsAction( iIndex, Position );
                    emit selectionContextRequested( Position );
                }
            }

            pEvent->accept();

            return true;
        }
        else if ( Type == QEvent::ContextMenu && m_Tool == ViewTool::Path && Pane.State.ProjectionValue != Projection::Camera &&
                  !m_bSpace && !m_bMouseLook && m_iAnnotationPane < 0 )
        {
            const auto *pContext = static_cast<QContextMenuEvent *>( pEvent );

            if ( pContext->reason() != QContextMenuEvent::Mouse )
                return false;

            Activate( iIndex, true );

            emit pathContextRequested( Pane.State.ProjectionValue, PointAt( Pane.State, pContext->pos(), Pane.pViewport->size(), false ),
                                       ANNOTATION_PICK_RADIUS / Pane.State.dblZoom, pContext->globalPos() );
            pEvent->accept();

            return true;
        }
        else if ( Type == QEvent::Wheel )
        {
            const auto *pWheel = static_cast<QWheelEvent *>( pEvent );
            const double dblSteps = pWheel->angleDelta().y() != 0 ? pWheel->angleDelta().y() / 120.0
                                                                  : pWheel->pixelDelta().y() / 120.0;

            if ( dblSteps == 0 )
                return false;

            Pane.Cursor = pWheel->position();
            const double dblNotches = std::clamp( dblSteps, -8.0, 8.0 );

            if ( Pane.State.ProjectionValue == Projection::Camera )
            {
                if ( pWheel->modifiers() != Qt::NoModifier )
                    return false;

                if ( !m_Editing.DrawingCameraBlock() )
                    CancelCameraGesture();

                if ( Pane.State.OrthoCamera() )
                    Pane.State.ZoomOrthoCamera( Pane.State.dblOrthoHalfWidth / std::pow( 1.2, dblNotches ) );
                else
                    Pane.State.MoveBy( 0, 0, dblNotches * Pane.State.Preferences.dblForwardSpeed * 0.1 );

                if ( m_iGesturePane == iIndex )
                {
                    if ( m_Editing.DrawingCameraBlock() )
                        m_Editing.ReanchorBlockHeight( Pane.State, Pane.pViewport->size(), *Pane.Cursor );
                    else
                        m_Editing.ReanchorVertexDrag( Pane.State, Pane.pViewport->size(), *Pane.Cursor );
                }

                CameraChanged( iIndex, true );
            }
            else
            {
                Activate( iIndex, true );
                ZoomPane( iIndex, Pane.State.dblZoom * std::pow( 1.2, dblNotches ), *Pane.Cursor,
                          GestureActive( "drag.zoom", pWheel->modifiers() ) );
            }

            pEvent->accept();

            return true;
        }
        else if ( Type == QEvent::MouseButtonPress || Type == QEvent::MouseButtonDblClick )
        {
            const auto *pMouse = static_cast<QMouseEvent *>( pEvent );
            Activate( iIndex, true );

            if ( m_OrthoPanButton != Qt::NoButton )
                return true;

            Pane.Cursor = pMouse->position();
            m_LastMouse = *Pane.Cursor;

            if ( Pane.State.OrthoCamera() && !m_bMouseLook && pMouse->buttons() == pMouse->button() &&
                 ( pMouse->button() == Qt::MiddleButton || ( m_bSpace && pMouse->button() == Qt::LeftButton ) ) )
            {
                CancelCameraGesture();

                m_OrthoPanButton = pMouse->button();
                UpdateCursor( iIndex );

                return true;
            }

            const bool bCamera = Pane.State.ProjectionValue == Projection::Camera;

            if ( !m_bMouseLook && !m_bSpace && pMouse->button() == Qt::LeftButton &&
                 m_Editing.PickWorkplane( Pane.State, Pane.pViewport->size(), *Pane.Cursor ) )
                return true;

            if ( m_bMouseLook || m_bSpace || ( bCamera && m_Tool == ViewTool::Camera ) )
                return true;

            if ( m_Editing.DrawingCameraBlock() && m_iMovementPane == iIndex )
                return true;

            if ( m_Editing.Model() )
            {
                if ( bCamera && pMouse->button() == Qt::LeftButton && m_iMovementPane != iIndex )
                    m_Editing.ModelPress( Pane.State, Pane.pViewport->size(), *Pane.Cursor, pMouse->modifiers() );

                return true;
            }

            if ( bCamera && m_Tool == ViewTool::Extrude && ( m_iMovementPane == iIndex || m_bEntityPicking ) )
                return true;

            if ( m_bEditingDimensions )
                return true;

            if ( bCamera && m_Tool == ViewTool::Block && m_Editing.UsesCameraFootprint() )
            {
                if ( m_iMovementPane == iIndex )
                    return true;

                if ( m_Editing.DrawingCameraBlock() && pMouse->button() == Qt::RightButton )
                {
                    CancelPointer();

                    return true;
                }
            }

            if ( bCamera && m_Tool == ViewTool::Clip && Type == QEvent::MouseButtonDblClick )
                return true;

            if ( bCamera && m_Tool == ViewTool::Terrain && pMouse->button() == Qt::LeftButton )
            {
                BeginTerrainStroke( iIndex, *Pane.Cursor, pMouse->modifiers() );
                UpdateCursor( iIndex );

                return true;
            }

            const bool bResetCameraPivot = bCamera && pMouse->button() == Qt::RightButton && Pane.State.Overlay.GizmoModeValue == GizmoMode::Pivot &&
                                           !m_Editing.PointerDown() && !m_bEntityPicking;

            if ( m_Tool == ViewTool::Selection && m_Editing.PivotEditing() &&
                 ( bResetCameraPivot || ( !bCamera && ( pMouse->button() == Qt::LeftButton || pMouse->button() == Qt::RightButton ) ) ) )
            {
                const auto Pivot = m_Editing.Pivot();
                const auto Center = Pivot ? Pane.State.HandleScreenPosition( *Pivot, Pane.pViewport->size() ) : std::nullopt;

                if ( Center && QLineF( *Center, *Pane.Cursor ).length() <= ( bCamera ? 10 : 6 ) &&
                     ( !bCamera || !Pane.State.GizmoHandles( m_Document, Pane.pViewport->size() ).empty() ) )
                {
                    if ( pMouse->button() == Qt::RightButton )
                    {
                        m_Editing.SetPivot( {} );

                        return true;
                    }

                    m_iPivotPane = iIndex;
                    m_PivotOrigin = *Pane.Cursor;
                    m_PivotOffset = *Center - *Pane.Cursor;

                    return true;
                }
            }

            if ( PressBrushOrigin( iIndex, *pMouse ) )
                return true;

            if ( bCamera && m_Tool == ViewTool::Selection && pMouse->button() == Qt::LeftButton && m_iMovementPane != iIndex &&
                 !m_bEntityPicking && m_Editing.BeginGizmo( Pane.State, Pane.pViewport->size(), *Pane.Cursor, pMouse->modifiers() ) )
            {
                m_iGesturePane = iIndex;
                UpdateCursor( iIndex );

                return true;
            }

            if ( !bDeferred && bCamera && m_Tool == ViewTool::Selection && Type == QEvent::MouseButtonPress &&
                 pMouse->buttons() == Qt::LeftButton && !m_bEntityPicking && m_iMovementPane < 0 && !m_Editing.PointerDown() &&
                 !Pane.State.EditHandleAt( *Pane.Cursor, Pane.pViewport->size() ) )
            {
                auto Hits = ObjectsAt( iIndex, *Pane.Cursor );

                if ( Hits.size() > 1 )
                {
                    const bool bBrushPick = pMouse->modifiers() == Qt::NoModifier && m_Editing.SelectedPoints().empty() &&
                                            !m_Editing.CustomPivot() && m_Editing.GetSelection().size() <= 1 &&
                                            std::ranges::all_of( Hits, []( const auto &Hit )
                                                                 {
                                                                     return Hit.Members.size() == 1 && std::holds_alternative<ObjectID_t>( Hit.Members.front() );
                                                                 } );

                    if ( bBrushPick )
                    {
                        m_Editing.Press( m_Tool, Pane.State, Pane.pViewport->size(), *Pane.Cursor, pMouse->modifiers() );
                        m_iGesturePane = iIndex;
                        UpdateCursor( iIndex );
                    }

                    auto &Cycle = m_HitCycle.emplace();
                    Cycle.bBrushPick = bBrushPick;
                    Cycle.iPane = iIndex;
                    Cycle.Press.reset( pMouse->clone() );
                    Cycle.Version = m_Document.Version();
                    Cycle.Hits = std::move( Hits );
                    Cycle.bToggle = GestureActive( "drag.toggle", pMouse->modifiers() );
                    m_HitTimer.start();

                    return true;
                }
            }

            if ( m_Tool == ViewTool::Selection && pMouse->button() == Qt::LeftButton && GestureActive( "drag.toggle", pMouse->modifiers() ) && !GestureActive( "drag.inside", pMouse->modifiers() ) )
            {
                const auto Size = Pane.pViewport->size();
                const bool bStartsOnObject = ( bCamera && !Pane.State.Preferences.bWorldBuilding ) || !Pane.State.Hits( m_Document, *Pane.Cursor, Size, true ).empty() ||
                                             Pane.State.PickPointEntity( m_Document, *Pane.Cursor, Size, Pane.pViewport->SpriteSeconds() ).has_value();

                if ( bStartsOnObject )
                {
                    m_iPaintPane = iIndex;
                    m_PaintModifiers = pMouse->modifiers();
                    m_PaintOrigin = m_PaintLast = *Pane.Cursor;
                    m_bPaintMoved = false;

                    return true;
                }
            }

            if ( bCamera && Type == QEvent::MouseButtonDblClick && m_Tool == ViewTool::Selection &&
                 pMouse->button() == Qt::LeftButton && pMouse->modifiers() == Qt::NoModifier )
            {
                CancelPointer();
                const auto Size = Pane.pViewport->size();
                const auto Point = Pane.State.PickPointEntity( m_Document, *Pane.Cursor, Size, Pane.pViewport->SpriteSeconds(), true );

                if ( Point )
                {
                    if ( !m_Editing.SelectedPoints().contains( *Point ) )
                        emit pointEntityClicked( *Point, Qt::NoModifier );

                    emit objectPropertiesRequested();
                }
                else if ( m_Editing.PickBrushForProperties( Pane.State, Size, *Pane.Cursor ) )
                {
                    emit objectPropertiesRequested();
                }

                return true;
            }

            if ( !bCamera && pMouse->button() == Qt::LeftButton &&
                 ( m_Tool == ViewTool::Camera || m_Tool == ViewTool::Path || m_Tool == ViewTool::Cordon ) )
            {
                const auto Size = Pane.pViewport->size();
                m_iAnnotationPane = iIndex;
                m_AnnotationOrigin = *Pane.Cursor;
                const bool bSnap = !GestureActive( "drag.snap", pMouse->modifiers() );

                emit annotationPressed( Pane.State.ProjectionValue, PointAt( Pane.State, *Pane.Cursor, Size, false ),
                                        PointAt( Pane.State, *Pane.Cursor, Size, bSnap ), ANNOTATION_PICK_RADIUS / Pane.State.dblZoom,
                                        pMouse->modifiers() );

                return true;
            }

            if ( bCamera && m_Tool == ViewTool::Decal && pMouse->button() == Qt::LeftButton )
            {
                if ( Type == QEvent::MouseButtonPress )
                    if ( const auto HitValue = Pane.State.PickFace( m_Document, *Pane.Cursor, Pane.pViewport->size() ) )
                        emit decalPlacementOnFace( *HitValue );

                return true;
            }

            if ( pMouse->button() == Qt::LeftButton && m_Tool == ViewTool::Entity )
            {
                if ( bCamera )
                {
                    if ( Type == QEvent::MouseButtonPress )
                    {
                        if ( const auto HitValue = Pane.State.PickFace( m_Document, *Pane.Cursor, Pane.pViewport->size() ) )
                            emit pointPlacementOnFace( *HitValue, pMouse->modifiers() );
                    }
                }
                else
                {
                    m_iEntityPlacementPane = iIndex;

                    emit pointPlacementMoved( PointAt( Pane.State, *Pane.Cursor, Pane.pViewport->size(),
                                                       !GestureActive( "drag.snap", pMouse->modifiers() ) ),
                                              Pane.State.ProjectionValue );
                }

                emit statusChanged();

                return true;
            }

            if ( Type == QEvent::MouseButtonDblClick && pMouse->button() == Qt::LeftButton && m_Tool == ViewTool::Block &&
                 m_Editing.GetBlockShape() == BlockShape::Polygon )
            {
                if ( m_Editing.ClosePolygon( Pane.State, Pane.pViewport->size(), *Pane.Cursor ) && m_Editing.DrawingCameraBlock() )
                    m_iGesturePane = iIndex;

                return true;
            }

            bool bMissedPoint = false;
            const bool bToggle = GestureActive( "drag.toggle", pMouse->modifiers() );

            if ( pMouse->button() == Qt::LeftButton && m_Tool == ViewTool::Selection && Pane.State.pPointEntities &&
                 ( bToggle || !Pane.State.EditHandleAt( *Pane.Cursor, Pane.pViewport->size() ) ) )
            {
                const auto Size = Pane.pViewport->size();
                const auto Point = Pane.State.PickPointEntity( m_Document, *Pane.Cursor, Size, Pane.pViewport->SpriteSeconds(), !bToggle );
                const bool bSelected = Point && m_Editing.SelectedPoints().contains( *Point );

                if ( Point && ( bSelected || bToggle || !m_Editing.SelectionHasPriorityAt( Pane.State, Size, *Pane.Cursor ) ) )
                {
                    if ( !bSelected || bToggle )
                        emit pointEntityClicked( *Point, pMouse->modifiers() );

                    const bool bMultiple = m_Editing.GetSelection().size() + m_Editing.SelectedPoints().size() > 1;
                    m_bCyclePointHandles = !bCamera && !bMultiple && bSelected && pMouse->modifiers() == Qt::NoModifier;

                    if ( ( bCamera || ( bSelected && bMultiple ) ) && !bToggle )
                    {
                        m_Editing.BeginPointDrag( *Point, Pane.State, Size, *Pane.Cursor, pMouse->modifiers(), bSelected );

                        if ( m_Editing.PointerDown() )
                            m_iGesturePane = iIndex;
                    }
                    else if ( !bCamera && !GestureActive( "drag.toggle", pMouse->modifiers() ) )
                    {
                        m_iAnnotationPane = iIndex;
                        m_AnnotationOrigin = *Pane.Cursor;
                        m_bPlainPointMove = pMouse->modifiers() == Qt::NoModifier;

                        emit pointMoveStarted( *Point, Pane.State.ProjectionValue, PointAt( Pane.State, *Pane.Cursor, Pane.pViewport->size(), false ), GestureActive( "drag.copy", pMouse->modifiers() ) );
                        UpdateCursor( iIndex );
                    }

                    return true;
                }

                bMissedPoint = !m_Editing.SelectedPoints().empty();
            }

            if ( bCamera && m_Tool == ViewTool::Face &&
                 ( pMouse->button() == Qt::LeftButton || pMouse->button() == Qt::RightButton ) )
            {
                if ( const auto HitValue = Pane.State.PickFace( m_Document, *Pane.Cursor, Pane.pViewport->size() ) )
                    emit faceClicked( *HitValue, Pane.State.RightAxis(), Pane.State.UpAxis(), pMouse->button(), pMouse->modifiers() );
                else if ( pMouse->button() == Qt::LeftButton )
                    emit faceClickMissed( pMouse->modifiers() );

                return true;
            }

            if ( !bCamera && m_Tool == ViewTool::Magnify && ( pMouse->button() == Qt::LeftButton || pMouse->button() == Qt::RightButton ) )
            {
                ZoomPane( iIndex, Pane.State.dblZoom * ( pMouse->button() == Qt::LeftButton ? 2 : 0.5 ), *Pane.Cursor, false );
            }
            else if ( pMouse->button() == Qt::LeftButton &&
                      m_Editing.Press( m_Tool, Pane.State, Pane.pViewport->size(), *Pane.Cursor, pMouse->modifiers() ) )
            {
                if ( m_Editing.PointerDown() || m_Editing.DrawingCameraBlock() )
                    m_iGesturePane = iIndex;

                UpdateCursor( iIndex );

                if ( !bDeferred && m_Editing.CyclingHits() )
                    m_HitTimer.start();
            }
            else if ( pMouse->button() == Qt::RightButton && Type == QEvent::MouseButtonPress && m_Tool == ViewTool::Vertex )
            {
                m_Editing.SetVertexContext( Pane.State, Pane.pViewport->size(), *Pane.Cursor );

                emit selectionContextRequested( pMouse->globalPosition().toPoint() );
            }
            else if ( pMouse->button() == Qt::RightButton && Type == QEvent::MouseButtonPress &&
                      m_iGesturePane < 0 && m_iAnnotationPane < 0 && m_Tool == ViewTool::Selection )
            {
                const auto Size = Pane.pViewport->size();

                PrepareObjectsAction( iIndex, pMouse->globalPosition().toPoint() );

                if ( bCamera && GestureActive( "selection.chooser", pMouse->modifiers() ) )
                {
                    if ( m_fnChooseObjects )
                        std::exchange( m_fnChooseObjects, {} )();

                    return true;
                }

                if ( !m_Editing.HasObjectSelection() )
                {
                    if ( const auto Point = Pane.State.PickPointEntity( m_Document, *Pane.Cursor, Size, Pane.pViewport->SpriteSeconds() ) )
                        emit pointEntityClicked( *Point, Qt::NoModifier );
                }

                if ( m_Editing.ContextPick( Pane.State, Size, *Pane.Cursor ) || m_fnChooseObjects )
                    emit selectionContextRequested( pMouse->globalPosition().toPoint() );
            }
            else if ( ( m_Tool == ViewTool::Block || m_Tool == ViewTool::Entity ) && pMouse->button() == Qt::RightButton && Type == QEvent::MouseButtonPress )
            {
                ShowCreateContext( iIndex, pMouse->globalPosition().toPoint() );
            }

            if ( bMissedPoint && !m_Editing.SelectedPoints().empty() && !m_Editing.PreservingSelection() )
                emit pointEntityClickMissed( pMouse->modifiers() );

            emit statusChanged();

            return true;
        }
        else if ( Type == QEvent::MouseButtonRelease && m_iTerrainDragPane == iIndex &&
                  static_cast<QMouseEvent *>( pEvent )->button() == Qt::LeftButton )
        {
            const auto *pMouse = static_cast<QMouseEvent *>( pEvent );
            Pane.Cursor = pMouse->position();
            FinishTerrainStroke( iIndex, *Pane.Cursor, pMouse->modifiers() );
            UpdateCursor( iIndex );

            return true;
        }
        else if ( Type == QEvent::MouseButtonRelease && m_iPivotPane == iIndex )
        {
            const auto *pMouse = static_cast<QMouseEvent *>( pEvent );

            if ( ( pMouse->position() - m_PivotOrigin ).manhattanLength() >= 3 )
                m_Editing.PlacePivot( Pane.State, Pane.pViewport->size(), pMouse->position() + m_PivotOffset,
                                      !GestureActive( "drag.snap", pMouse->modifiers() ) );

            m_iPivotPane = -1;

            return true;
        }
        else if ( Type == QEvent::MouseButtonRelease && m_iPaintPane == iIndex &&
                  static_cast<QMouseEvent *>( pEvent )->button() == Qt::LeftButton )
        {
            const auto End = static_cast<QMouseEvent *>( pEvent )->position();
            const auto Size = Pane.pViewport->size();

            if ( m_bPaintMoved || ( Pane.State.ProjectionValue == Projection::Camera && !InsideViewport( End, Size ) ) || ( End - m_PaintOrigin ).manhattanLength() >= QApplication::startDragDistance() )
            {
                m_Editing.PaintSelectionStroke( Pane.State, Size, m_PaintLast, End, Pane.pViewport->SpriteSeconds() );
            }
            else if ( const auto Point = Pane.State.PickPointEntity( m_Document, End, Size, Pane.pViewport->SpriteSeconds() ) )
            {
                emit pointEntityClicked( *Point, m_PaintModifiers );
            }
            else
            {
                m_Editing.Press( m_Tool, Pane.State, Size, End, m_PaintModifiers );
                m_Editing.Release( Pane.State, Size, End, m_PaintModifiers );
            }

            m_iPaintPane = -1;

            return true;
        }
        else if ( Type == QEvent::MouseButtonRelease && m_iEntityPlacementPane == iIndex &&
                  static_cast<QMouseEvent *>( pEvent )->button() == Qt::LeftButton )
        {
            m_iEntityPlacementPane = -1;

            return true;
        }
        else if ( Type == QEvent::MouseButtonRelease && m_iAnnotationPane == iIndex )
        {
            const auto *pMouse = static_cast<QMouseEvent *>( pEvent );

            if ( pMouse->button() == Qt::LeftButton )
            {
                m_iAnnotationPane = -1;
                Pane.Cursor = pMouse->position();
                const bool bMoved = ( pMouse->position() - m_AnnotationOrigin ).manhattanLength() >= 3;

                emit annotationReleased( PointAt( Pane.State, pMouse->position(), Pane.pViewport->size(), false ),
                                         bMoved, !GestureActive( "drag.snap", pMouse->modifiers() ) );

                if ( std::exchange( m_bCyclePointHandles, false ) && !bMoved )
                    m_Editing.CycleSelectionHandles();

                UpdateCursor( iIndex );

                return true;
            }
        }
        else if ( Type == QEvent::MouseButtonRelease && m_Editing.Model() && static_cast<QMouseEvent *>( pEvent )->button() == Qt::LeftButton )
        {
            m_Editing.EndModelDrag();

            return true;
        }
        else if ( Type == QEvent::MouseButtonRelease && m_iGesturePane == iIndex )
        {
            const auto *pMouse = static_cast<QMouseEvent *>( pEvent );

            if ( pMouse->button() == Qt::LeftButton )
            {
                m_HitTimer.stop();

                if ( m_Editing.DrawingCameraBlock() && ( m_bMouseLook || m_bSpace || m_iMovementPane == iIndex ) )
                {
                    m_Editing.PauseCameraDraft();

                    return true;
                }

                // Peter: The originating camera still owns the button-free height adjustment.
                if ( !m_Editing.DrawingCameraBlock() )
                    m_iGesturePane = -1;

                Pane.Cursor = pMouse->position();
                m_Editing.Release( Pane.State, Pane.pViewport->size(), *Pane.Cursor, pMouse->modifiers() );

                if ( m_Tool == ViewTool::Extrude )
                    UpdateCameraHover( iIndex, Pane.Cursor );

                UpdateCursor( iIndex );

                return true;
            }
        }
        else if ( Type == QEvent::MouseMove )
        {
#if defined( Q_OS_LINUX )
            if ( iIndex == m_iActive && m_pWaylandLock && m_pWaylandLock->Locked() )
                return true;
#endif
            const auto *pMouse = static_cast<QMouseEvent *>( pEvent );
            Pane.Cursor = pMouse->position();

            if ( m_Tool == ViewTool::Terrain && Pane.State.ProjectionValue == Projection::Camera && !m_bMouseLook && !m_bSpace &&
                 !m_bEntityPicking && !m_Editing.PickingWorkplane() )
            {
                if ( m_iTerrainDragPane == iIndex )
                {
                    if ( pMouse->buttons().testFlag( Qt::LeftButton ) )
                        MoveTerrainStroke( iIndex, *Pane.Cursor, pMouse->modifiers() );
                    else
                        ClearTerrain();
                }
                else if ( m_iTerrainDragPane < 0 )
                    HoverTerrain( iIndex, *Pane.Cursor );

                return true;
            }

            if ( m_Tool == ViewTool::Decal && Pane.State.ProjectionValue == Projection::Camera )
                emit decalHoverChanged( Pane.State.PickFace( m_Document, *Pane.Cursor, Pane.pViewport->size() ) );

            if ( m_iPivotPane == iIndex && pMouse->buttons().testFlag( Qt::LeftButton ) )
            {
                if ( ( *Pane.Cursor - m_PivotOrigin ).manhattanLength() >= 3 )
                    m_Editing.PlacePivot( Pane.State, Pane.pViewport->size(), *Pane.Cursor + m_PivotOffset, !GestureActive( "drag.snap", pMouse->modifiers() ) );

                return true;
            }

            if ( m_iPaintPane == iIndex && pMouse->buttons().testFlag( Qt::LeftButton ) )
            {
                if ( !m_bPaintMoved && ( *Pane.Cursor - m_PaintOrigin ).manhattanLength() < QApplication::startDragDistance() )
                    return true;

                m_bPaintMoved = true;
                m_Editing.PaintSelectionStroke( Pane.State, Pane.pViewport->size(), m_PaintLast, *Pane.Cursor, Pane.pViewport->SpriteSeconds() );
                m_PaintLast = *Pane.Cursor;

                return true;
            }

            if ( iIndex != m_iActive )
            {
                UpdateCursor( iIndex );

                emit statusChanged();

                return false;
            }

            const QPointF Delta = *Pane.Cursor - m_LastMouse;
            m_LastMouse = *Pane.Cursor;
            const bool bLeft = pMouse->buttons().testFlag( Qt::LeftButton );
            const bool bRight = pMouse->buttons().testFlag( Qt::RightButton );

            if ( !bLeft && !bRight )
                UpdateCameraHover( iIndex, Pane.Cursor );

            const bool bAdjustHeight = !m_bEditingDimensions && m_Editing.DrawingCameraBlock() && !m_Editing.PointerDown() && pMouse->buttons() == Qt::NoButton;

            if ( m_bMouseLook && !Delta.isNull() )
            {
                Pane.State.RotateBy( Delta );

                if ( !QGuiApplication::platformName().startsWith( "wayland" ) )
                {
                    const auto Center = Pane.pViewport->rect().center();
                    m_LastMouse = Center;
                    QCursor::setPos( Pane.pViewport->mapToGlobal( Center ) );
                }

                CameraChanged( iIndex, false );
            }
            else if ( Pane.State.ProjectionValue == Projection::Camera && ( m_bSpace || m_Tool == ViewTool::Camera ) && ( bLeft || bRight ) && !Delta.isNull() )
            {
                Pane.State.DragCamera( Delta, bLeft, bRight, GestureActive( "drag.camera", pMouse->modifiers() ) );
                CameraChanged( iIndex, bRight );
            }
            else if ( Pane.State.ProjectionValue != Projection::Camera && m_bSpace && bLeft && !Delta.isNull() )
            {
                m_Editing.InvalidateHitCycle( Pane.State );
                Pane.State.PanBy( Delta );
                Refresh( iIndex );

                emit statusChanged();
            }
            else if ( m_iEntityPlacementPane == iIndex && bLeft )
            {
                emit pointPlacementMoved( PointAt( Pane.State, *Pane.Cursor, Pane.pViewport->size(),
                                                   !GestureActive( "drag.snap", pMouse->modifiers() ) ),
                                          Pane.State.ProjectionValue );
            }
            else if ( m_iAnnotationPane == iIndex && bLeft )
            {
                emit annotationMoved( PointAt( Pane.State, *Pane.Cursor, Pane.pViewport->size(), false ),
                                      !GestureActive( "drag.snap", pMouse->modifiers() ) );
            }
            else if ( ( m_Editing.Model() || m_Editing.DrawingCameraBlock() ) && ( m_bMouseLook || m_bSpace || m_iMovementPane == iIndex ) )
            {
                m_Editing.PauseCameraDraft();
            }
            else if ( m_Editing.Model() )
            {
                if ( bLeft && iIndex == m_iActive && Pane.State.ProjectionValue == Projection::Camera )
                    m_Editing.ModelMove( Pane.State, Pane.pViewport->size(), *Pane.Cursor, pMouse->modifiers() );
            }
            else if ( ( m_iGesturePane == iIndex && ( bLeft || bAdjustHeight ) ) || m_Editing.DrawingPolygon() )
            {
                m_Editing.Move( Pane.State, Pane.pViewport->size(), *Pane.Cursor, pMouse->modifiers() );
            }
            else
            {
                UpdateCursor( iIndex );

                emit statusChanged();
            }

            return true;
        }

        return QWidget::eventFilter( pObject, pEvent );
    }
}
