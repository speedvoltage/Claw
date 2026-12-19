#include "path_editing.h"
#include "main_window.h"
#include "map_window.h"
#include "map_views.h"
#include "editor_options.h"
#include "keyboard_shortcuts.h"
#include "../render/brush_viewport.h"

#include <QCheckBox>
#include <QComboBox>
#include <QLineEdit>
#include <QMdiArea>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QPushButton>
#include <QStatusBar>
#include <QWheelEvent>

namespace pble
{
    namespace
    {
        void DrawLinks( GeometryOverlay_t &Overlay, const std::vector<Vec3> &Points, Vec3 vecColor, bool bArrows )
        {
            for ( std::size_t i = 1; i < Points.size(); ++i )
            {
                const auto A = Points[i - 1];
                const auto B = Points[i];
                Overlay.Lines.push_back( { A, B, vecColor } );

                if ( !bArrows || A == B )
                    continue;

                const auto Delta = B - A;
                const auto Mid = ( A + B ) * 0.5;
                const auto Head = Delta * std::min( 0.2, 8 / std::sqrt( Dot( Delta, Delta ) ) );
                const auto Side = Cross( Head, std::abs( Head.dblZ ) > std::abs( Head.dblX ) ? Vec3{ 1, 0, 0 } : Vec3{ 0, 0, 1 } ) * 0.55;

                for ( double dblSign : { -1.0, 1.0 } )
                    Overlay.Lines.push_back( { Mid - Head + Side * dblSign, Mid, vecColor } );
            }
        }

        class CPathDialog final : public QDialog
        {
        public:
            CPathDialog( CMainWindow &Editor, CMapWindow &Window, PathCorner_t Corner )
                : QDialog( &Window, Qt::Tool ), m_Editor( Editor ), m_Window( Window ), m_Map( *Window.Map() ),
                  m_Views( *Window.Views() ), m_Version( m_Map.Document.Version() ), m_Corner( std::move( Corner ) )
            {
                setObjectName( "PathDraft" );
                setWindowTitle( tr( "Bevel Path Corner" ) );
                setAttribute( Qt::WA_DeleteOnClose );
                ApplyDialogStyle( *this );
                auto pForm = new QFormLayout( this );
                m_pRadius = new QDoubleSpinBox( this );
                m_pRadius->setObjectName( "PathRadius" );
                m_pRadius->setDecimals( 3 );
                m_pRadius->setRange( 0.001, 1000000 );
                m_pRadius->setValue( 128 );
                m_pSegments = new QSpinBox( this );
                m_pSegments->setObjectName( "PathSegments" );
                m_pSegments->setRange( 2, 128 );
                m_pSegments->setValue( 3 );
                m_pAdaptive = new QCheckBox( tr( "Adaptive spacing" ), this );
                m_pTolerance = new QDoubleSpinBox( this );
                m_pTolerance->setObjectName( "PathDeviation" );
                m_pTolerance->setDecimals( 4 );
                m_pTolerance->setRange( 0.0001, 65536 );
                m_pTolerance->setValue( 2 );
                m_pTolerance->setSingleStep( 0.25 );
                m_pSummary = new QLabel( this );
                m_pSummary->setWordWrap( true );
                m_pSummary->setMinimumWidth( 268 );
                auto pButtons = new QDialogButtonBox( QDialogButtonBox::Apply | QDialogButtonBox::Cancel, this );
                m_pApply = pButtons->button( QDialogButtonBox::Apply );
                m_pApply->setDefault( true );
                pForm->addRow( tr( "Radius" ), m_pRadius );
                pForm->addRow( tr( "Arc segments" ), m_pSegments );

                pForm->addRow( m_pAdaptive );
                pForm->addRow( tr( "Maximum deviation" ), m_pTolerance );
                pForm->addRow( m_pSummary );
                m_pPlayback = new QPushButton( tr( "Train Playback..." ), this );
                m_pPlayback->setAutoDefault( false );
                pForm->addRow( m_pPlayback );
                connect( m_pPlayback, &QPushButton::clicked, this, [this]
                         {
                             if ( m_Version != m_Map.Document.Version() )
                                 return;

                             auto Nodes = PathEntities( m_Map, m_Draft, &m_Corner, m_Corner.strClass, m_Corner.strBase );

                             if ( Nodes.empty() )
                                 m_pSummary->setText( tr( "Cannot generate path names. Try a shorter base targetname." ) );
                             else
                                 ShowTrainPlayback( m_Window, std::move( Nodes ) );
                         } );
                pForm->addRow( pButtons );
                connect( m_pApply, &QPushButton::clicked, this, &CPathDialog::Apply );
                connect( pButtons, &QDialogButtonBox::rejected, this, &QDialog::reject );
                connect( m_pRadius, &QDoubleSpinBox::valueChanged, this, &CPathDialog::UpdateDraft );
                connect( m_pTolerance, &QDoubleSpinBox::valueChanged, this, &CPathDialog::UpdateDraft );
                connect( m_pSegments, &QSpinBox::valueChanged, this, &CPathDialog::UpdateDraft );
                connect( m_pAdaptive, &QCheckBox::toggled, this, &CPathDialog::UpdateDraft );
                connect( &m_Map.Editing, &BrushEditing::changed, this, [this]
                         {
                             if ( isVisible() && ( m_Map.Document.Version() != m_Version || m_Map.PointSelection != std::set<EntityId>{ m_Corner.Middle } ||
                                                                                                             !m_Map.Editing.GetSelection().empty() ) )
                                 reject();
                         } );

                for ( int i = 0; i < m_Views.PaneCount(); ++i )
                    m_Views.Viewport( i )->installEventFilter( this );

                connect( this, &QDialog::finished, this, [this]
                         {
                             for ( int i = 0; i < m_Views.PaneCount(); ++i )
                                 m_Views.Viewport( i )->removeEventFilter( this );

                             m_Views.SetPathPreview( {} );
                         } );
                UpdateDraft();
            }

        private:
            void UpdateDraft()
            {
                const bool bAdaptive = m_pAdaptive->isChecked();
                m_pSegments->setEnabled( !bAdaptive );
                m_pTolerance->setEnabled( bAdaptive );
                const double dblTolerance = bAdaptive ? m_pTolerance->value() : 0;
                m_Draft = BevelPath( m_Corner.Controls, m_pRadius->value(), m_pSegments->value(), dblTolerance );
                auto strIssue = ValidatePath( m_Map, m_Draft, 3, m_Views.ActiveState().Preferences.nGridExtent );

                if ( !IsLiteralEntityName( m_Corner.strBase ) )
                    strIssue = tr( "Enter a literal base targetname." );

                if ( bAdaptive && m_Draft.dblDeviation > dblTolerance + 1e-10 )
                    strIssue = tr( "The requested accuracy cannot be achieved." );

                m_pApply->setEnabled( strIssue.isEmpty() );
                m_pPlayback->setEnabled( strIssue.isEmpty() );
                const auto nCount = int( m_Draft.Nodes.size() );
                const auto strSummary = tr( "Effective radius %1   |   %2 segments\n%3 nodes (+%4)   |   Deviation %5" )
                                            .arg( m_Draft.dblRadius )
                                            .arg( m_Draft.nSegments )
                                            .arg( nCount )
                                            .arg( nCount - 3 )
                                            .arg( m_Draft.dblDeviation );
                m_pSummary->setText( strIssue.isEmpty() ? strSummary : strIssue );

                auto pOverlay = std::make_shared<GeometryOverlay_t>();
                DrawLinks( *pOverlay, m_Corner.Controls, { 0.6, 0.6, 0.6 }, false );

                if ( !strIssue.isEmpty() )
                    m_Draft.Nodes.clear();

                DrawLinks( *pOverlay, m_Draft.Guide, { 0.35, 0.76, 1 }, false );
                DrawLinks( *pOverlay, m_Draft.Nodes, { 0.4, 1, 0.45 }, true );

                for ( auto P : m_Draft.Nodes )
                    pOverlay->Handles.push_back( { P, { 1, 1, 1 } } );

                for ( auto P : m_Corner.Controls )
                    pOverlay->Handles.push_back( { P, { 0.25, 0.8, 1 } } );

                if ( !m_Draft.Nodes.empty() )
                    pOverlay->Handles.push_back( { m_Draft.vecHandle, { 1, 0.8, 0 }, true } );

                m_Views.SetPathPreview( pOverlay );
            }

            void Apply()
            {
                PathCorner_t Current;
                auto strIssue = ResolvePathCorner( m_Map, Current );

                if ( m_Version != m_Map.Document.Version() || ( Current != m_Corner ) || !strIssue.isEmpty() )
                {
                    m_pSummary->setText( strIssue.isEmpty() ? tr( "Path changed. Reopen the preview." ) : strIssue );
                    return;
                }

                UpdateDraft();

                if ( !m_pApply->isEnabled() )
                    return;

                const auto pCorner = &m_Corner;
                auto Nodes = PathEntities( m_Map, m_Draft, pCorner, m_Corner.strClass, m_Corner.strBase );
                const auto Result = CommitPath( m_Map.Document, pCorner, std::move( Nodes ) );

                if ( !Result )
                {
                    m_pSummary->setText( tr( "Unable to apply the path. Check names and map limits." ) );
                    return;
                }

                accept();
                m_Editor.RefreshDocument( m_Map.Document, *Result );
                m_Map.Editing.SetSelection( {}, false, std::set<EntityId>{ m_Corner.Middle } );
            }

            bool event( QEvent *pEvent ) override
            {
                if ( ( pEvent->type() == QEvent::ShortcutOverride || pEvent->type() == QEvent::KeyPress ) &&
                     ShortcutMatches( "viewport.cancel", *static_cast<QKeyEvent *>( pEvent ) ) )
                {
                    pEvent->accept();

                    if ( pEvent->type() == QEvent::KeyPress )
                        reject();

                    return true;
                }

                return QDialog::event( pEvent );
            }

            void wheelEvent( QWheelEvent *pEvent ) override
            {
                const auto nDelta = pEvent->angleDelta().y();
                m_iWheel += nDelta;

                while ( std::abs( m_iWheel ) >= 120 )
                {
                    const int iStep = m_iWheel > 0 ? 1 : -1;
                    m_iWheel -= 120 * iStep;

                    if ( m_pAdaptive->isChecked() )
                        m_pTolerance->setValue( m_pTolerance->value() * ( iStep > 0 ? 0.5 : 2 ) );
                    else
                        m_pSegments->stepBy( iStep );
                }

                pEvent->accept();
            }

            bool eventFilter( QObject *pObject, QEvent *pEvent ) override
            {
                int iPane = 0;

                while ( iPane < m_Views.PaneCount() && m_Views.Viewport( iPane ) != pObject )
                    ++iPane;

                if ( !isVisible() || !isEnabled() || iPane == m_Views.PaneCount() )
                    return false;

                const auto &View = m_Views.PaneState( iPane );
                const bool bCamera = View.ProjectionValue == Projection::Camera;

                if ( bCamera && !View.Preferences.bWorldBuilding )
                {
                    m_iDragPane = -1;

                    return false;
                }

                auto Type = pEvent->type();

                if ( Type == QEvent::KeyPress || Type == QEvent::ShortcutOverride )
                {
                    const auto &Key = *static_cast<QKeyEvent *>( pEvent );
                    const bool bExit = ShortcutMatches( "viewport.cancel", Key );

                    if ( !bExit && !ShortcutMatches( "viewport.confirm", Key ) )
                        return false;

                    pEvent->accept();

                    if ( Type == QEvent::KeyPress && !Key.isAutoRepeat() )
                    {
                        if ( bExit )
                            reject();
                        else
                            Apply();
                    }

                    return true;
                }

                if ( Type == QEvent::Wheel )
                {
                    wheelEvent( static_cast<QWheelEvent *>( pEvent ) );

                    return true;
                }

                if ( Type == QEvent::FocusOut || Type == QEvent::UngrabMouse || Type == QEvent::Hide )
                    m_iDragPane = -1;

                if ( Type != QEvent::MouseMove && Type != QEvent::MouseButtonPress &&
                     Type != QEvent::MouseButtonRelease && Type != QEvent::MouseButtonDblClick )
                    return false;

                const auto &Mouse = *static_cast<QMouseEvent *>( pEvent );

                if ( Mouse.button() != Qt::LeftButton && !Mouse.buttons().testFlag( Qt::LeftButton ) )
                    return false;

                const auto Size = m_Views.Viewport( iPane )->size();
                const auto Pixel = Mouse.position();

                if ( Type == QEvent::MouseButtonPress )
                {
                    const auto Handle = View.HandleScreenPosition( m_Draft.vecHandle, Size );

                    if ( Handle && QLineF( *Handle, Pixel ).length() <= 9 && m_Draft.dblRadius > 0 )
                    {
                        const auto Delta = m_Draft.vecHandle - m_Corner.Controls[1];
                        const double dblDistance = std::sqrt( Dot( Delta, Delta ) );

                        if ( dblDistance > 1e-6 )
                        {
                            m_iDragPane = iPane;
                            m_Press = Pixel - *Handle;
                            m_dblRadiusPerUnit = m_Draft.dblRadius / dblDistance;
                        }
                    }
                }
                else if ( m_iDragPane == iPane && InsideViewport( Pixel, Size ) )
                {
                    // Peter: Measure along the original incoming link. The tangent handle itself moves on every update.
                    const auto A = m_Corner.Controls[0];
                    const auto B = m_Corner.Controls[1];
                    const auto Position = Pixel - m_Press;
                    std::optional<Vec3> Point;

                    if ( bCamera )
                        Point = View.NearestEdgePoint( B, A, Position, Size );
                    else
                    {
                        const auto Start = View.HandleScreenPosition( B, Size );
                        const auto End = View.HandleScreenPosition( A, Size );

                        if ( Start && End && QLineF( *Start, *End ).length() > 1 )
                        {
                            const auto Axis = *End - *Start;
                            const double t = QPointF::dotProduct( Position - *Start, Axis ) / QPointF::dotProduct( Axis, Axis );
                            Point = B + ( A - B ) * std::clamp( t, 0.0, 1.0 );
                        }
                    }

                    if ( Point )
                        m_pRadius->setValue( m_dblRadiusPerUnit * std::sqrt( Dot( *Point - B, *Point - B ) ) );
                }

                if ( Type == QEvent::MouseButtonRelease )
                    m_iDragPane = -1;

                return true;
            }

            double m_dblRadiusPerUnit{};
            QPointF m_Press;
            CMainWindow &m_Editor;
            CMapWindow &m_Window;
            OpenMap_t &m_Map;
            MapViews &m_Views;
            DocumentVersion_t m_Version;
            PathCorner_t m_Corner;
            PathDraft_t m_Draft;
            QDoubleSpinBox *m_pRadius;
            QDoubleSpinBox *m_pTolerance;
            QSpinBox *m_pSegments;
            QCheckBox *m_pAdaptive;
            QLabel *m_pSummary;
            QPushButton *m_pApply;
            QPushButton *m_pPlayback;
            int m_iWheel{};
            int m_iDragPane = -1;
        };
    }

    void ShowPathDialog( CMapWindow &Window, QDialog *pDialog )
    {
        if ( auto pArea = Window.mdiArea() )
        {
            QObject::connect( pArea, &QMdiArea::subWindowActivated, pDialog, [&Window, pDialog]( QMdiSubWindow *pActive )
                              {
                                  if ( pActive && pActive != &Window )
                                      pDialog->reject();
                              } );
        }

        pDialog->show();
    }

    void CMainWindow::EditPathCorner( CMapWindow &Window )
    {
        if ( auto pPlayback = Window.findChild<QDialog *>( "TrainPlayback" ) )
        {
            pPlayback->raise();

            return;
        }

        if ( auto pExisting = Window.findChild<QDialog *>( "PathDraft" ) )
        {
            pExisting->raise();
            return;
        }

        PathCorner_t Corner;
        const auto strIssue = ResolvePathCorner( *Window.Map(), Corner );

        if ( !strIssue.isEmpty() )
        {
            statusBar()->showMessage( strIssue, 6000 );
            return;
        }

        auto pDialog = new CPathDialog( *this, Window, std::move( Corner ) );
        ShowPathDialog( Window, pDialog );
    }
}
