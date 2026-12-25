#include "path_editing.h"
#include "entity_helpers.h"
#include "entity_motion.h"
#include "main_window.h"
#include "map_window.h"
#include "map_views.h"
#include "editor_options.h"
#include "keyboard_shortcuts.h"
#include "../render/brush_viewport.h"
#include "core/entity_editing.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QSlider>
#include <QStatusBar>
#include <QVBoxLayout>

namespace claw
{

namespace
{

bool IsTrain( const MapEntity_t &Entity )
{
    return Entity.strClassName == "func_train" || Entity.strClassName == "func_tracktrain";
}

bool UsesNode( const MapEntity_t &Train, const MapEntity_t &Node, const EntityTargets_t &Targets )
{
    const bool bTrack = Train.strClassName == "func_tracktrain";

    if ( Node.strClassName != ( bTrack ? "path_track" : "path_corner" ) )
        return false;

    const bool bReverse = bTrack && EntityNumber( Train, "startspeed", EntityNumber( Train, "speed", 100 ) ) < 0;
    const auto *pNode = Targets.First( EntityProperty( Train, "target" ), Node.strClassName );
    std::set<const MapEntity_t *> Visited;

    while ( pNode && Visited.insert( pNode ).second )
    {
        if ( pNode == &Node )
            return true;

        pNode = bReverse ? Targets.PreviousTrack( EntityProperty( *pNode, "targetname" ) ) : Targets.First( EntityProperty( *pNode, "target" ), Node.strClassName );
    }

    return false;
}

class CTrainPlayback final : public QDialog
{
public:
    CTrainPlayback( CMapWindow &Window, std::vector<MapEntity_t> Path, int iCameraPane )
        : QDialog( &Window, Qt::Tool ), m_Map( *Window.Map() ), m_Views( *Window.Views() ), m_Version( m_Map.Document.Version() ),
          m_Path( std::move( Path ) ), m_Targets( m_Map.Document, [&Map = m_Map]( const MapEntity_t &Entity, std::string_view Key )
                                                  {
                                                      return Map.FGDLinkRole( Entity, Key );
                                                  },
                                                  m_Map.pClassCatalog, m_Path ),
          m_iCameraPane( iCameraPane )
    {
        setAttribute( Qt::WA_DeleteOnClose );
        setObjectName( "TrainPlayback" );
        setWindowTitle( m_iCameraPane >= 0 ? tr( "Camera Preview" ) : tr( "Train Playback" ) );
        ApplyDialogStyle( *this );
        auto pLayout = new QVBoxLayout( this );
        m_pTrains = new QComboBox( this );
        m_pTrains->setMinimumWidth( 310 );
        pLayout->addWidget( m_pTrains );

        if ( m_iCameraPane >= 0 && m_Map.PointSelection.size() == 1 )
        {
            m_pTrackStart = m_Map.Document.FindEntity( *m_Map.PointSelection.begin() );

            if ( m_pTrackStart )
            {
                auto pStart = new QLabel( tr( "Start at path_track %1" ).arg( QString::fromUtf8( EntityProperty( *m_pTrackStart, "targetname" ) ) ), this );
                pStart->setTextFormat( Qt::PlainText );
                pLayout->addWidget( pStart );
            }
        }

        auto pOptions = new QHBoxLayout;
        m_pShow = new QCheckBox( tr( "Show train" ), this );
        m_pShow->setChecked( true );
        m_pSpeed = new QDoubleSpinBox( this );
        m_pSpeed->setRange( -99999, 99999 );
        m_pSpeed->setSuffix( tr( " units/s" ) );
        m_pSpeed->setKeyboardTracking( false );
        pOptions->addWidget( new QLabel( tr( "Test speed" ), this ) );
        pOptions->addWidget( m_pSpeed );
        pOptions->addWidget( m_pShow );
        pLayout->addLayout( pOptions );
        m_pTime = new QLabel( this );
        pLayout->addWidget( m_pTime );
        m_pTimeline = new QSlider( Qt::Horizontal, this );
        m_pTimeline->setRange( 0, 10000 );
        pLayout->addWidget( m_pTimeline );
        auto pButtons = new QHBoxLayout;
        m_pPlay = new QPushButton( tr( "Play" ), this );
        auto pRestart = new QPushButton( tr( "Restart" ), this );
        auto pClose = new QPushButton( tr( "Close" ), this );
        pButtons->addWidget( m_pPlay );
        pButtons->addWidget( pRestart );
        pButtons->addWidget( pClose );
        pLayout->addLayout( pButtons );

        if ( m_iCameraPane >= 0 )
        {
            m_pShow->hide();
            m_pTrains->hide();
            m_pSpeed->setValue( 100 );
        }
        else
            FindTrains();

        connect( m_pTrains, &QComboBox::currentIndexChanged, this, &CTrainPlayback::ChooseTrain );
        connect( m_pSpeed, &QDoubleSpinBox::valueChanged, this, &CTrainPlayback::Build );
        connect( m_pShow, &QCheckBox::toggled, this, &CTrainPlayback::Display );
        connect( pClose, &QPushButton::clicked, this, &QDialog::reject );
        connect( m_pPlay, &QPushButton::clicked, this, [this]
                 {
                     if ( m_Timer.isActive() )
                         Pause();
                     else
                     {
                         if ( m_dblElapsed >= m_dblDuration )
                             m_dblElapsed = 0;

                         m_dblStart = EntityMotionSeconds() - m_dblElapsed;
                         m_Timer.start( 16 );
                         m_pPlay->setText( tr( "Pause" ) );
                     }
                 } );
        connect( pRestart, &QPushButton::clicked, this, [this]
                 {
                     m_dblStart = EntityMotionSeconds();
                     m_dblElapsed = 0;
                     Display();
                 } );
        connect( m_pTimeline, &QSlider::valueChanged, this, [this]( int iValue )
                 {
                     Pause();
                     m_dblElapsed = m_dblDuration * iValue / m_pTimeline->maximum();
                     Display();
                 } );
        connect( &m_Timer, &QTimer::timeout, this, [this]
                 {
                     m_dblElapsed = EntityMotionSeconds() - m_dblStart;

                     if ( m_dblElapsed >= m_dblDuration )
                     {
                         if ( const auto Loop = m_Motion.TrainLoop() )
                         {
                             m_dblElapsed = *Loop + std::fmod( m_dblElapsed - *Loop, m_dblDuration - *Loop );
                             m_dblStart = EntityMotionSeconds() - m_dblElapsed;
                         }
                         else
                         {
                             m_dblElapsed = m_dblDuration;
                             Pause();
                         }
                     }

                     Display();
                 } );
        connect( &m_Map.Editing, &BrushEditing::changed, this, [this]
                 {
                     if ( m_Map.Document.Version() != m_Version )
                         reject();
                 } );

        for ( int i = 0; i < m_Views.PaneCount(); ++i )
            m_Views.Viewport( i )->installEventFilter( this );

        connect( this, &QDialog::finished, this, [this]
                 {
                     m_Timer.stop();

                     for ( int i = 0; i < m_Views.PaneCount(); ++i )
                         m_Views.Viewport( i )->removeEventFilter( this );

                     RestoreView();
                 } );
        ChooseTrain();
    }

private:
    void FindTrains()
    {
        const auto &Doc = m_Map.Document;
        const MapEntity_t *pNode = m_Path.empty() ? nullptr : &m_Path.front();
        std::optional<EntityId> Selected;

        if ( !pNode && m_Map.PointSelection.size() == 1 )
            pNode = Doc.FindEntity( *m_Map.PointSelection.begin() );

        if ( !pNode && !m_Map.Editing.GetSelection().empty() )
            Selected = Doc.OwnerOf( *m_Map.Editing.GetSelection().begin() );

        for ( const auto &[ID, pEntity] : Doc.Entities() )
        {
            if ( !IsTrain( *pEntity ) || !m_Targets.BrushFrames.contains( ID ) )
                continue;

            if ( Selected && *Selected != ID )
                continue;

            if ( pNode && !UsesNode( *pEntity, *pNode, m_Targets ) )
                continue;

            m_Trains.push_back( pEntity );
            m_pTrains->addItem( QStringLiteral( "%1 %2 #%3" ).arg( QString::fromStdString( pEntity->strClassName ), QString::fromUtf8( EntityProperty( *pEntity, "targetname" ) ) ).arg( ID.nNumber ) );
        }

        if ( pNode && ( pNode->strClassName == "path_track" || pNode->strClassName == "path_corner" ) )
        {
            std::set<const MapEntity_t *> Seen;

            while ( m_Path.empty() && Seen.insert( pNode ).second )
            {
                const auto Name = FoldedEntityName( EntityProperty( *pNode, "targetname" ) );
                const MapEntity_t *pPrevious = nullptr;

                for ( const auto &Link : m_Targets.Links )
                {
                    if ( Link.KindValue != EntityTargets_t::LinkKind::Path || Link.strDestination != Name || Link.pSource->strClassName != pNode->strClassName )
                        continue;

                    if ( pPrevious )
                    {
                        pPrevious = nullptr;
                        break;
                    }

                    pPrevious = Link.pSource;
                }

                if ( !pPrevious )
                    break;

                pNode = pPrevious;
            }

            m_Proxy.strClassName = pNode->strClassName == "path_track" ? "func_tracktrain" : "func_train";
            AssignEntityProperty( m_Proxy, "target", std::string( EntityProperty( *pNode, "targetname" ) ) );
            m_Trains.push_back( &m_Proxy );
            m_pTrains->addItem( tr( "Temporary proxy - %1" ).arg( QString::fromStdString( m_Proxy.strClassName ) ) );
        }
    }

    void ChooseTrain()
    {
        if ( m_Map.Document.Version() != m_Version )
        {
            reject();

            return;
        }

        if ( m_pTrackStart )
        {
            Build();

            return;
        }

        if ( m_Trains.empty() )
        {
            m_pTime->setText( tr( "Select a train or a named path node." ) );
            m_pPlay->setEnabled( false );
            m_pTimeline->setEnabled( false );
            m_pSpeed->setEnabled( false );
            return;
        }

        const auto &Train = *m_Trains[m_pTrains->currentIndex()];
        const double dblSpeed = EntityNumber( Train, "speed", 100 );
        const QSignalBlocker Blocked( m_pSpeed );
        m_pSpeed->setValue( Train.strClassName == "func_tracktrain" ? EntityNumber( Train, "startspeed", dblSpeed ) : dblSpeed );
        Build();
    }

    void Build()
    {
        if ( m_Map.Document.Version() != m_Version )
        {
            reject();
            return;
        }

        Pause();
        m_Motion = {};

        if ( m_pTrackStart )
            m_Motion.AddTrackCamera( *m_pTrackStart, m_Targets, m_pSpeed->value() );
        else
            BuildTrain();

        m_dblDuration = m_Motion.TrainDuration();
        m_dblElapsed = 0;
        m_pPlay->setEnabled( m_dblDuration > 0 );
        m_pTimeline->setEnabled( m_dblDuration > 0 );
        Display();
    }

    void BuildTrain()
    {
        auto Train = *m_Trains[m_pTrains->currentIndex()];
        const auto strSpeed = QString::number( m_pSpeed->value() ).toStdString();
        AssignEntityProperty( Train, "speed", strSpeed );
        AssignEntityProperty( Train, "startspeed", strSpeed );
        m_pPreview = std::make_shared<TrainPreview_t>();
        BrushEntityFrame_t Frame;

        if ( Train.Solids.empty() )
            m_pPreview->Proxy = CBrush::FromBox( { -20, -10, -8 }, { 20, 10, 8 } );
        else
        {
            Frame = m_Targets.BrushFrames.at( Train.ID );

            for ( const auto &Solid : Train.Solids )
                if ( const auto pID = std::get_if<ObjectID_t>( &Solid.Geometry ) )
                    m_pPreview->Brushes.push_back( *pID );
        }

        m_Motion.Add( Train, Frame, m_Targets, true );
        m_pPreview->Route = m_Motion.TrainPath();

        if ( !Train.Solids.empty() && !m_Targets.BeamSources.empty() )
        {
            std::map<const MapEntity_t *, Vec3> Positions;

            for ( const auto &[ID, pEntity] : m_Map.Document.Entities() )
                if ( auto Origin = m_Targets.Position( *pEntity ) )
                    Positions.emplace( pEntity, *Origin );

            for ( const auto &Beam : EntityBeams( m_Targets, Positions, &m_Motion ) )
            {
                if ( Beam.StartMover )
                    m_pPreview->BeamStarts.insert( Beam.SourceValue );

                if ( Beam.EndMover )
                    m_pPreview->BeamEnds.insert( Beam.SourceValue );
            }
        }
    }

    void Pause()
    {
        m_Timer.stop();
        m_pPlay->setText( tr( "Play" ) );
    }

    void RestoreView()
    {
        if ( m_OriginalCamera )
        {
            m_Views.SetPreviewCamera( m_iCameraPane, *m_OriginalCamera );
            m_OriginalCamera.reset();
        }
        else if ( m_iCameraPane < 0 )
            m_Views.SetTrainPreview( {} );
    }

    void Display()
    {
        if ( m_Map.Document.Version() != m_Version )
        {
            reject();
            return;
        }

        if ( m_dblDuration <= 0 )
        {
            RestoreView();
            m_pTime->setText( tr( "No moving route. Check links and test speed." ) );
            return;
        }

        const QSignalBlocker Blocked( m_pTimeline );
        m_pTimeline->setValue( qRound( m_pTimeline->maximum() * m_dblElapsed / m_dblDuration ) );
        m_pTime->setText( tr( "%1 / %2 s" ).arg( m_dblElapsed, 0, 'f', 2 ).arg( m_dblDuration, 0, 'f', 2 ) );

        if ( m_pTrackStart )
        {
            ShowTrackCamera();

            return;
        }

        const auto ID = m_pPreview->Brushes.empty() ? ObjectID_t{} : m_pPreview->Brushes.front();

        if ( const auto Pose = m_Motion.Pose( ID, m_dblElapsed ); Pose && m_pShow->isChecked() )
        {
            m_pPreview->Pose = *Pose;
            m_Views.SetTrainPreview( m_pPreview );
        }
        else
            m_Views.SetTrainPreview( {} );
    }

    void ShowTrackCamera()
    {
        const auto Pose = m_Motion.Pose( {}, m_dblElapsed );

        if ( !Pose )
            return;

        if ( !m_OriginalCamera )
            m_OriginalCamera = m_Views.PaneState( m_iCameraPane ).GetCameraView();

        // Peter: Look slightly ahead through corners. At the end, look along the last stretch.
        auto Camera = m_Views.PaneState( m_iCameraPane ).GetCameraView();
        Vec3 vecAim{};

        if ( const auto Ahead = m_Motion.Pose( {}, std::min( m_dblElapsed + 0.1, m_dblDuration ) ) )
            vecAim = Ahead->vecOffset - Pose->vecOffset;

        if ( Dot( vecAim, vecAim ) < 1e-8 )
        {
            if ( const auto Behind = m_Motion.Pose( {}, m_dblElapsed - 0.1 ) )
                vecAim = Pose->vecOffset - Behind->vecOffset;
        }

        if ( Dot( vecAim, vecAim ) > 1e-8 )
            Camera.Pose = MapViews::CameraPose( Pose->vecOffset, vecAim );
        else
            Camera.Pose.vecPosition = { float( Pose->vecOffset.dblX ), float( Pose->vecOffset.dblY ), float( Pose->vecOffset.dblZ ) };

        Camera.Perspective = Camera.Pose;

        if ( Camera.Mode == DisplayMode::OrthoTexturedShaded )
            Camera.Mode = DisplayMode::ShadedTextured;

        m_Views.SetPreviewCamera( m_iCameraPane, Camera );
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

    bool eventFilter( QObject *, QEvent *pEvent ) override
    {
        const auto Type = pEvent->type();

        if ( Type == QEvent::KeyPress || Type == QEvent::ShortcutOverride )
        {
            if ( !ShortcutMatches( "viewport.cancel", *static_cast<QKeyEvent *>( pEvent ) ) )
                return false;

            pEvent->accept();

            if ( Type == QEvent::KeyPress )
                reject();

            return true;
        }

        if ( Type == QEvent::MouseButtonPress || Type == QEvent::MouseButtonDblClick )
            return static_cast<QMouseEvent *>( pEvent )->button() == Qt::LeftButton;

        return false;
    }

    OpenMap_t &m_Map;
    MapViews &m_Views;
    DocumentVersion_t m_Version;
    std::vector<MapEntity_t> m_Path;
    EntityTargets_t m_Targets;
    std::vector<const MapEntity_t *> m_Trains;
    MapEntity_t m_Proxy;
    CEntityMotionSet m_Motion;
    QComboBox *m_pTrains{};
    QLabel *m_pTime{};
    QDoubleSpinBox *m_pSpeed{};
    QSlider *m_pTimeline{};
    QPushButton *m_pPlay{};
    QCheckBox *m_pShow{};
    QTimer m_Timer;
    int m_iCameraPane{ -1 };
    const MapEntity_t *m_pTrackStart{};
    std::optional<CameraView> m_OriginalCamera;
    double m_dblStart{};
    double m_dblElapsed{};
    double m_dblDuration{};
    std::shared_ptr<TrainPreview_t> m_pPreview;
};

}

void ShowTrainPlayback( CMapWindow &Window, std::vector<MapEntity_t> Path, int iCameraPane )
{
    if ( auto pExisting = Window.findChild<QDialog *>( "TrainPlayback" ) )
    {
        if ( iCameraPane < 0 )
        {
            pExisting->raise();
            return;
        }

        pExisting->reject();
    }

    auto pDialog = new CTrainPlayback( Window, std::move( Path ), iCameraPane );

    if ( auto pDraft = Window.findChild<QDialog *>( "PathDraft" ) )
    {
        pDraft->setEnabled( false );
        QObject::connect( pDialog, &QDialog::finished, pDraft, [pDraft]
                          {
                              pDraft->setEnabled( true );
                          } );
        QObject::connect( pDraft, &QDialog::finished, pDialog, &QDialog::reject );
    }

    ShowPathDialog( Window, pDialog );
}

void CMainWindow::PreviewTrain( CMapWindow &Window, bool bCamera )
{
    int iCameraPane = -1;

    if ( bCamera )
    {
        const auto pViews = Window.Views();

        for ( int i = 0; i < pViews->PaneCount(); ++i )
        {
            const auto &State = pViews->PaneState( i );

            if ( State.ProjectionValue != Projection::Camera || !pViews->Viewport( i )->isVisible() )
                continue;

            iCameraPane = i;

            if ( &State == &pViews->ActiveState() )
                break;
        }

        if ( iCameraPane < 0 )
        {
            statusBar()->showMessage( tr( "Open a 3D view to preview the path." ), 5000 );

            return;
        }
    }

    ShowTrainPlayback( Window, {}, iCameraPane );
}

}
