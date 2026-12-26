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
#include <QMessageBox>
#include <QInputDialog>
#include "core/entity_editing.h"
#include "core/entity_links.h"
#include <QLabel>
#include <QPushButton>
#include <QStatusBar>
#include <QWheelEvent>

namespace claw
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
        m_bCurve = !m_Corner.Middle.nNumber;
        setWindowTitle( m_bCurve ? tr( "Draw Curve" ) : tr( "Bevel Path Corner" ) );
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
        m_pSegments->setRange( m_bCurve ? 1 : 2, 128 );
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
        if ( m_bCurve )
        {
            m_pRadius->hide();
            auto pClass = new QComboBox( this );
            pClass->addItems( { "path_track", "path_corner" } );
            auto pName = new QLineEdit( "path00", this );
            pName->setMaxLength( 254 );
            m_Corner.strClass = "path_track";
            m_Corner.strBase = "path00";
            pForm->addRow( tr( "Class" ), pClass );
            pForm->addRow( tr( "Base targetname" ), pName );
            pForm->addRow( tr( "Segments per span" ), m_pSegments );
            connect( pClass, &QComboBox::currentTextChanged, this, [this]( const QString &Name )
                     {
                         m_Corner.strClass = Name.toStdString();
                         UpdateDraft();
                     } );
            connect( pName, &QLineEdit::textChanged, this, [this]( const QString &Name )
                     {
                         m_Corner.strBase = Name.trimmed().toStdString();
                         UpdateDraft();
                     } );
        }
        else
        {
            pForm->addRow( tr( "Radius" ), m_pRadius );
            pForm->addRow( tr( "Arc segments" ), m_pSegments );
        }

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

                     auto Nodes = PathEntities( m_Map, m_Draft, m_bCurve ? nullptr : &m_Corner, m_Corner.strClass, m_Corner.strBase );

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
                     if ( isVisible() && ( m_Map.Document.Version() != m_Version || ( !m_bCurve && ( m_Map.PointSelection != std::set<EntityId>{ m_Corner.Middle } ||
                                                                                                     !m_Map.Editing.GetSelection().empty() ) ) ) )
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
        if ( m_bCurve )
            m_Draft = DrawPathCurve( m_Corner.Controls, m_pSegments->value(), dblTolerance );
        else
            m_Draft = BevelPath( m_Corner.Controls, m_pRadius->value(), m_pSegments->value(), dblTolerance );
        auto strIssue = ValidatePath( m_Map, m_Draft, m_bCurve ? 0 : 3, m_Views.ActiveState().Preferences.nGridExtent );

        if ( const auto *pszError = EntityNameError( m_Corner.strBase ) )
            strIssue = QString::fromUtf8( pszError );
        else if ( !IsLiteralEntityName( m_Corner.strBase ) )
            strIssue = tr( "Enter a literal base targetname." );

        if ( bAdaptive && m_Draft.dblDeviation > dblTolerance + 1e-10 )
            strIssue = tr( "The requested accuracy cannot be achieved." );

        m_pApply->setEnabled( strIssue.isEmpty() );
        m_pPlayback->setEnabled( strIssue.isEmpty() );
        const auto nCount = int( m_Draft.Nodes.size() );
        const auto strSummary = m_bCurve ? tr( "%1 nodes   |   Deviation bound %2\n%3-click to extend. %4 removes the last point." )
                                               .arg( nCount )
                                               .arg( m_Draft.dblDeviation )
                                               .arg( ShortcutLabel( "curve.extend" ), ShortcutLabel( "curve.remove" ) )
                                         : tr( "Effective radius %1   |   %2 segments\n%3 nodes (+%4)   |   Deviation %5" )
                                               .arg( m_Draft.dblRadius )
                                               .arg( m_Draft.nSegments )
                                               .arg( nCount )
                                               .arg( nCount - 3 )
                                               .arg( m_Draft.dblDeviation );
        m_pSummary->setText( strIssue.isEmpty() ? strSummary : strIssue );

        auto pOverlay = std::make_shared<GeometryOverlay_t>();
        if ( !m_bCurve )
            DrawLinks( *pOverlay, m_Corner.Controls, { 0.6, 0.6, 0.6 }, false );

        if ( !strIssue.isEmpty() )
            m_Draft.Nodes.clear();

        DrawLinks( *pOverlay, m_Draft.Guide, { 0.35, 0.76, 1 }, false );
        DrawLinks( *pOverlay, m_Draft.Nodes, { 0.4, 1, 0.45 }, true );

        for ( auto P : m_Draft.Nodes )
            pOverlay->Handles.push_back( { P, { 1, 1, 1 } } );

        for ( auto P : m_Corner.Controls )
            pOverlay->Handles.push_back( { P, { 0.25, 0.8, 1 } } );

        if ( !m_bCurve && !m_Draft.Nodes.empty() )
            pOverlay->Handles.push_back( { m_Draft.vecHandle, { 1, 0.8, 0 }, true } );

        m_Views.SetPathPreview( pOverlay );
    }

    void Apply()
    {
        PathCorner_t Current;
        auto strIssue = m_bCurve ? QString{} : ResolvePathCorner( m_Map, Current );

        if ( m_Version != m_Map.Document.Version() || ( !m_bCurve && Current != m_Corner ) || !strIssue.isEmpty() )
        {
            m_pSummary->setText( strIssue.isEmpty() ? tr( "Path changed. Reopen the preview." ) : strIssue );
            return;
        }

        UpdateDraft();

        if ( !m_pApply->isEnabled() )
            return;

        const auto pCorner = m_bCurve ? nullptr : &m_Corner;
        auto Nodes = PathEntities( m_Map, m_Draft, pCorner, m_Corner.strClass, m_Corner.strBase );
        const auto Result = CommitPath( m_Map.Document, pCorner, std::move( Nodes ) );

        if ( !Result )
        {
            m_pSummary->setText( tr( "Unable to apply the path. Check names and map limits." ) );
            return;
        }

        accept();
        m_Editor.RefreshDocument( m_Map.Document, *Result );
        if ( m_bCurve )
            m_Map.Editing.SetSelection( {}, false, std::set<EntityId>( Result->AddedEntities.begin(), Result->AddedEntities.end() ) );
        else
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

            const bool bRemove = m_bCurve && ShortcutMatches( "curve.remove", Key );

            if ( !bExit && !bRemove && !ShortcutMatches( "viewport.confirm", Key ) )
                return false;

            pEvent->accept();

            if ( Type == QEvent::KeyPress && !Key.isAutoRepeat() )
            {
                if ( bExit )
                    reject();
                else if ( bRemove )
                {
                    if ( !m_Corner.Controls.empty() && m_iDragPane < 0 )
                    {
                        m_Corner.Controls.pop_back();
                        UpdateDraft();
                    }
                }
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

        if ( m_bCurve )
        {
            EditControls( iPane, View, Size, Mouse );

            return true;
        }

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

    void EditControls( int iPane, const ViewState_t &View, QSize Size, const QMouseEvent &Mouse )
    {
        auto &Points = m_Corner.Controls;
        const auto Pixel = Mouse.position();
        const auto Modifiers = Mouse.modifiers();

        if ( Mouse.type() == QEvent::MouseButtonPress )
        {
            m_Frame.reset();
            double dblBest = 9;
            m_iControl = Points.size();

            for ( std::size_t i = 0; i < Points.size(); ++i )
            {
                const auto At = View.HandleScreenPosition( Points[i], Size );

                if ( At && QLineF( Pixel, *At ).length() < dblBest )
                {
                    dblBest = QLineF( Pixel, *At ).length();
                    m_iControl = i;
                }
            }

            if ( m_iControl < Points.size() )
            {
                m_iDragPane = iPane;
                m_Press = Pixel;
                m_vecAnchor = Points[m_iControl];
                m_Map.Editing.PathControlPoint( View, Size, Pixel, Modifiers, m_vecAnchor, m_Frame, true );
                return;
            }

            if ( Points.size() >= 2 && !GestureActive( "curve.extend", Modifiers ) )
                return;

            const auto vecAnchor = Points.empty() ? m_Map.Editing.Pivot().value_or( View.GridPosition( {} ) ) : Points.back();
            const auto Point = m_Map.Editing.PathControlPoint( View, Size, Pixel, Modifiers, vecAnchor, m_Frame, false );

            if ( Point && ( Points.empty() || *Point != Points.back() ) && Points.size() < 1024 )
            {
                Points.push_back( *Point );
                UpdateDraft();
            }
        }
        else if ( iPane == m_iDragPane )
        {
            if ( Mouse.type() == QEvent::MouseButtonRelease )
                m_iDragPane = -1;

            if ( QLineF( Pixel, m_Press ).length() < 3 )
            {
                if ( Points[m_iControl] != m_vecAnchor )
                {
                    Points[m_iControl] = m_vecAnchor;
                    UpdateDraft();
                }

                return;
            }

            const auto Point = m_Map.Editing.PathControlPoint( View, Size, Pixel, Modifiers, m_vecAnchor, m_Frame, true );

            if ( Point )
            {
                Points[m_iControl] = *Point;
                UpdateDraft();
            }
        }
    }

    double m_dblRadiusPerUnit{};
    bool m_bCurve{};
    std::size_t m_iControl{};
    QPointF m_Press;
    Vec3 m_vecAnchor;
    std::optional<BrushTransform_t> m_Frame;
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

void EditPathChain( CMainWindow &Editor, CMapWindow &Window, PathCommand Command )
{
    auto &Map = *Window.Map();
    auto &Doc = Map.Document;
    const auto Version = Doc.Version();
    PathChange_t Change;
    const auto strIssue = PlanPathChange( Map, Command, Change );

    if ( !strIssue.isEmpty() )
    {
        Editor.LogMessage( strIssue, QtWarningMsg );
        QMessageBox::information( &Editor, "Cannot edit path", strIssue );

        return;
    }

    if ( Command == PathCommand::Select )
    {
        Map.Editing.SelectPointsWithHistory( std::move( Change.Nodes ) );

        return;
    }

    if ( Command == PathCommand::Split &&
         QMessageBox::question( &Editor, "Split Path", "Remove this link and keep both nodes?\n" + Change.strLink, QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel ) != QMessageBox::Yes )
        return;

    if ( Command == PathCommand::Merge )
    {
        QStringList Choices{ Change.strLink };

        if ( !Change.strOtherDirection.isEmpty() )
            Choices.append( Change.strOtherDirection );

        const auto strLink = QInputDialog::getItem( &Editor, "Merge Paths", "Connect the endpoints and keep both nodes", Choices, 0, false );

        if ( strLink.isEmpty() || Version != Doc.Version() )
            return;

        Change.strLink = strLink;

        if ( strLink == Change.strOtherDirection )
            Change.Targets = { { *Change.Nodes.rbegin(), std::string( EntityProperty( *Doc.FindEntity( *Change.Nodes.begin() ), "targetname" ) ) } };
    }

    if ( Version != Doc.Version() )
        return;

    auto Metadata = Doc.Metadata();
    VisitMapEntities( Metadata.Objects, [&]( MapEntity_t &Entity )
                      {
                          if ( const auto It = Change.Targets.find( Entity.ID ); It != Change.Targets.end() )
                          {
                              if ( It->second.empty() )
                                  std::erase_if( Entity.Properties, []( const auto &Field )
                                                 {
                                                     return FoldedEntityName( Field.first ) == "target";
                                                 } );
                              else
                                  AssignEntityProperty( Entity, "target", It->second );
                          }

                          return true;
                      } );

    auto Edit = Doc.BeginEdit();
    Edit.SetMetadata( std::move( Metadata ) );

    const auto Result = Doc.Commit( Edit );

    if ( !Result )
    {
        QMessageBox::information( &Editor, "Edit Path", "No path connections could be changed." );

        return;
    }

    Editor.RefreshDocument( Doc, *Result );
    QString strMessage;

    if ( Command == PathCommand::Reverse )
        strMessage = QString( "Reversed the path through %1 nodes. New direction %2" ).arg( Change.Nodes.size() ).arg( Change.strLink );
    else if ( Command == PathCommand::Merge )
        strMessage = "Connected " + Change.strLink;
    else
        strMessage = "Removed the link " + Change.strLink;

    Editor.LogMessage( strMessage );
    Editor.statusBar()->showMessage( strMessage, 10000 );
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

void CMainWindow::EditPathCorner( CMapWindow &Window, bool bCurve )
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
    const auto strIssue = bCurve ? QString{} : ResolvePathCorner( *Window.Map(), Corner );

    if ( !strIssue.isEmpty() )
    {
        statusBar()->showMessage( strIssue, 6000 );
        return;
    }

    auto pDialog = new CPathDialog( *this, Window, std::move( Corner ) );
    ShowPathDialog( Window, pDialog );
}

}
