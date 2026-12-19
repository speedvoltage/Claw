#include "asset_preview.h"
#include "keyboard_shortcuts.h"

#include "point_entity_view.h"
#include "render/brush_viewport.h"
#include "stock_entity_visuals.h"
#include "view_state.h"

#include <QComboBox>
#include <QFormLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QStackedWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

namespace pble
{
    namespace
    {
        QVector3D Vector( Vec3 vecV )
        {
            return { float( vecV.dblX ), float( vecV.dblY ), float( vecV.dblZ ) };
        }

        class CSpriteCanvas final : public QWidget
        {
        public:
            using QWidget::QWidget;
            std::shared_ptr<const SpritePreview_t> m_pSprite;
            QRect m_Extent;
            QPointF m_Offset;
            int m_iFrame{};

            void Load( std::shared_ptr<const SpritePreview_t> pSource )
            {
                m_pSprite = std::move( pSource );
                m_Extent = {};
                m_Offset = {};
                m_iFrame = 0;

                for ( const auto &Entry : m_pSprite->FramesValue )
                    m_Extent |= QRect( { Entry.Origin.x(), -Entry.Origin.y() }, Entry.Image.size() );

                update();
            }

        protected:
            void paintEvent( QPaintEvent * ) override
            {
                QPainter P( this );
                P.fillRect( rect(), QColor( "#313624" ) );

                for ( int iY = 0; iY < height(); iY += 12 )
                    for ( int iX = ( iY / 12 % 2 ) * 12; iX < width(); iX += 24 )
                        P.fillRect( iX, iY, 12, 12, QColor( "#3b402c" ) );

                if ( !m_pSprite || m_Extent.isEmpty() )
                    return;

                const auto &Entry = m_pSprite->FramesValue[m_iFrame];
                const double dblFactor = std::min( width() * 0.84 / m_Extent.width(), height() * 0.84 / m_Extent.height() );
                P.translate( QRectF( rect() ).center() + m_Offset );
                P.scale( dblFactor, dblFactor );
                P.translate( -QRectF( m_Extent ).center() );

                if ( m_pSprite->Format == SpriteTextureFormat::Additive )
                    P.setCompositionMode( QPainter::CompositionMode_Plus );

                P.drawImage( QPoint( Entry.Origin.x(), -Entry.Origin.y() ), Entry.Image );
            }
        };
    }

    struct CAssetPreview::Contents_t
    {
        Contents_t( CAssetPreview &Owner, Qt::Orientation Orientation )
            : Host( Owner )
        {
            const bool bCompact = Orientation == Qt::Horizontal;
            auto pLayout = new QBoxLayout( bCompact ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom, &Host );
            pLayout->setContentsMargins( 0, 0, 0, 0 );

            pStage = new QStackedWidget;
            pStage->setMinimumSize( bCompact ? QSize( 150, 100 ) : QSize( 180, 130 ) );
            pLayout->addWidget( pStage, 1 );

            pMessage = new QLabel( QObject::tr( "Choose an asset to preview." ) );
            pMessage->setAlignment( Qt::AlignCenter );
            pMessage->setTextFormat( Qt::PlainText );
            pMessage->setWordWrap( true );
            pStage->addWidget( pMessage );
            State.DisplayModeValue = DisplayMode::Textured;
            State.CameraBackground = QColor( "#353b2a" );
            State.Preferences.dblFarClip = 64000;
            pSpriteCanvas = new CSpriteCanvas;
            pSpriteCanvas->setObjectName( "AssetSpriteViewport" );
            pSpriteCanvas->setToolTip( QObject::tr( "Drag to pan." ) );
            pStage->addWidget( pSpriteCanvas );

            auto pSettings = new QVBoxLayout;
            pLayout->addLayout( pSettings, bCompact ? 1 : 0 );

            if ( bCompact )
                pSettings->addStretch();

            pForm = new QWidget;

            auto pFields = new QFormLayout( pForm );
            pFields->setContentsMargins( 0, 0, 0, 0 );

            pSequence = new QComboBox;
            pSequence->setObjectName( "AssetSequence" );
            pFields->addRow( QObject::tr( "Sequence" ), pSequence );

            pSkin = new QComboBox;
            pSkin->setObjectName( "AssetSkin" );
            pFields->addRow( QObject::tr( "Skin" ), pSkin );
            pSettings->addWidget( pForm );

            pControls = new QWidget;

            auto pRow = new QHBoxLayout( pControls );
            pRow->setContentsMargins( 0, 0, 0, 0 );

            pPlay = new QPushButton( QObject::tr( "Pause" ) );
            pPlay->setObjectName( "AssetPlay" );
            pPlay->setAutoDefault( false );
            pRow->addWidget( pPlay );

            pFrame = new QSlider( Qt::Horizontal );
            pFrame->setObjectName( "AssetFrame" );
            pFrame->setAccessibleName( QObject::tr( "Animation frame" ) );
            pRow->addWidget( pFrame, 1 );

            pReset = new QPushButton( QObject::tr( "Reset view" ) );
            pReset->setObjectName( "AssetResetView" );
            pReset->setAutoDefault( false );
            pRow->addWidget( pReset );
            pSettings->addWidget( pControls );

            pDetail = new QLabel;
            pDetail->setTextFormat( Qt::PlainText );
            pDetail->setObjectName( "AssetFrameInfo" );
            pSettings->addWidget( pDetail );

            if ( bCompact )
                pSettings->addStretch();

            Timer.setInterval( 33 );
            QObject::connect( &Timer, &QTimer::timeout, &Host, [this]
                              {
                                  Tick();
                              } );

            QObject::connect( pPlay, &QPushButton::clicked, &Host, [this]
                              {
                                  bPlaying = !bPlaying;

                                  if ( bPlaying && dblIndex >= pFrame->maximum() )
                                      dblIndex = 0;

                                  UpdateTimer();
                              } );

            QObject::connect( pFrame, &QSlider::valueChanged, &Host, [this]( int iValue )
                              {
                                  bPlaying = false;
                                  dblIndex = iValue;
                                  UpdateTimer();
                                  Draw();
                              } );

            QObject::connect( pSequence, &QComboBox::currentIndexChanged, &Host, [this]( int )
                              {
                                  Model.iSequence = pSequence->currentData().toInt();
                                  Configure( 0 );
                              } );

            QObject::connect( pSkin, &QComboBox::currentIndexChanged, &Host, [this]( int iIndex )
                              {
                                  Model.iSkin = std::max( iIndex, 0 );
                                  Draw( true );
                              } );

            QObject::connect( pReset, &QPushButton::clicked, &Host, [this]
                              {
                                  Fit();
                                  Draw();
                              } );

            Empty( {} );
        }

        ~Contents_t()
        {
            pSpriteCanvas->removeEventFilter( &Host );

            if ( pViewport )
                pViewport->removeEventFilter( &Host );

            delete pViewport;
        }

        void Empty( const QString &strWhy )
        {
            strFile.clear();
            Model = {};
            pSpriteCanvas->m_pSprite.reset();
            State.pPointEntities.reset();
            bPlaying = false;
            State.pPreviewClock->SetPlaying( false );
            Timer.stop();
            pMessage->setText( strWhy.isEmpty() ? QObject::tr( "Choose an asset to preview." ) : strWhy );
            pStage->setCurrentWidget( pMessage );
            pForm->hide();
            pControls->hide();
            pDetail->hide();
        }

        void Configure( double dblInitial )
        {
            int nCount = 1;

            if ( Model.pPreview && std::size_t( Model.iSequence ) < Model.pPreview->Sequences.size() )
            {
                const auto &Selected = Model.pPreview->Sequences[Model.iSequence];
                nCount = std::max( 1, Selected.nFrames );
                dblFPS = std::max( 0.0, Selected.dblFPS );

                if ( !Selected.bAvailable )
                    dblFPS = 0;
            }
            else if ( pSpriteCanvas->m_pSprite )
            {
                nCount = int( pSpriteCanvas->m_pSprite->FramesValue.size() );
                dblFPS = 10;
            }
            else
            {
                dblFPS = 0;
            }

            const QSignalBlocker Quiet( pFrame );
            pFrame->setRange( 0, nCount - 1 );
            dblIndex = std::clamp( dblInitial, 0.0, double( nCount - 1 ) );
            bPlaying = nCount > 1 && dblFPS > 0;
            pPlay->setEnabled( nCount > 1 && dblFPS > 0 );
            pFrame->setEnabled( nCount > 1 );
            pControls->show();
            pDetail->show();
            UpdateTimer();
            Draw( true );
        }

        void UpdateTimer()
        {
            pPlay->setText( bPlaying ? QObject::tr( "Pause" ) : QObject::tr( "Play" ) );
            Timer.stop();
            const int iLoopIndex = int( dblIndex );
            const double dblSeconds = pSpriteCanvas->m_pSprite ? SpriteEnd( iLoopIndex - 1 ) + ( dblIndex - iLoopIndex ) * ( SpriteEnd( iLoopIndex ) - SpriteEnd( iLoopIndex - 1 ) ) : dblFPS > 0 ? dblIndex / dblFPS
                                                                                                                                                                                                  : 0;
            State.pPreviewClock->SetSeconds( dblSeconds );
            State.pPreviewClock->SetPlaying( bPlaying && Host.isVisible() );

            if ( bPlaying && Host.isVisible() )
                Timer.start();
        }

        double SpriteEnd( int iLoopIndex ) const
        {
            if ( iLoopIndex < 0 )
                return 0;

            const auto &Entry = pSpriteCanvas->m_pSprite->FramesValue[iLoopIndex];

            return Entry.dblGroupSeconds + Entry.nStandaloneFrames / dblFPS;
        }

        void Tick()
        {
            const int nCount = pFrame->maximum() + 1;
            const double dblElapsed = State.pPreviewClock->Seconds();

            if ( pSpriteCanvas->m_pSprite )
            {
                const double dblTime = std::fmod( dblElapsed, SpriteEnd( nCount - 1 ) );
                const auto &FramesValue = pSpriteCanvas->m_pSprite->FramesValue;
                const auto Next = std::upper_bound( FramesValue.begin(), FramesValue.end(), dblTime,
                                                    [this]( double dblT, const auto &Entry )
                                                    {
                                                        return dblT < Entry.dblGroupSeconds + Entry.nStandaloneFrames / dblFPS;
                                                    } );
                const int iInnerIndex = std::min( int( Next - FramesValue.begin() ), nCount - 1 );
                dblIndex = iInnerIndex + ( dblTime - SpriteEnd( iInnerIndex - 1 ) ) / ( SpriteEnd( iInnerIndex ) - SpriteEnd( iInnerIndex - 1 ) );
            }
            else
            {
                dblIndex = std::fmod( dblElapsed * dblFPS, std::max( 1, nCount - 1 ) );

                if ( dblElapsed * dblFPS >= nCount - 1 )
                    State.pPreviewClock->SetSeconds( dblIndex / dblFPS );
            }

            Draw();
        }

        void Camera( bool bFitBounds = false )
        {
            if ( !pViewport )
                return;

            if ( bFitBounds )
            {
                dblDistance = 10;
                const double dblAspect = pViewport->width() / double( std::max( 1, pViewport->height() ) );
                const auto vecHalf = Vector( ( Bounds.vecMaxs - Bounds.vecMins ) * 0.5 );

                for ( float flX : { -vecHalf.x(), vecHalf.x() } )
                    for ( float flY : { -vecHalf.y(), vecHalf.y() } )
                        for ( float flZ : { -vecHalf.z(), vecHalf.z() } )
                        {
                            const QVector3D vecCorner{ flX, flY, flZ };
                            const auto flHorizontal = std::abs( QVector3D::dotProduct( vecCorner, State.RightAxis() ) );
                            const auto dblVertical = std::abs( QVector3D::dotProduct( vecCorner, State.UpAxis() ) ) * dblAspect;
                            const auto flDepth = QVector3D::dotProduct( vecCorner, State.CameraForward() );
                            dblDistance = std::max( dblDistance, std::max( double( flHorizontal ), dblVertical ) / 0.82 - flDepth );
                        }
            }

            State.vecCameraPosition = Vector( vecCenter ) - State.CameraForward() * float( std::max( 8.0, dblDistance * dblZoom ) );
        }

        void Fit()
        {
            pSpriteCanvas->m_Offset = {};

            if ( !Model.pPreview )
                return;

            Bounds = Model.PosedBounds( Model.Pose( 0 ), {} );
            vecCenter = ( Bounds.vecMins + Bounds.vecMaxs ) * 0.5;
            dblZoom = 1;
            State.dblYaw = 155;
            State.dblPitch = -12;
            Camera( true );
        }

        void Draw( bool bModelChanged = false )
        {
            const QSignalBlocker Quiet( pFrame );
            pFrame->setValue( int( dblIndex ) );

            if ( pSpriteCanvas->m_pSprite )
            {
                pSpriteCanvas->m_iFrame = int( dblIndex );
                pSpriteCanvas->update();
                const auto &Entry = pSpriteCanvas->m_pSprite->FramesValue[int( dblIndex )];
                const auto Canvas = pSpriteCanvas->m_Extent.translated( -Entry.Origin.x(), Entry.Origin.y() );
                emit Host.spriteFrameChanged( strFile, Entry.Image, Canvas, pSpriteCanvas->m_pSprite->Format == SpriteTextureFormat::Additive );
                const auto Size = pSpriteCanvas->m_pSprite->FramesValue[int( dblIndex )].Image.size();
                pDetail->setText( QObject::tr( "%1 × %2 pixels    Frame %3 of %4" )
                                      .arg( Size.width() )
                                      .arg( Size.height() )
                                      .arg( 1 + int( dblIndex ) )
                                      .arg( pFrame->maximum() + 1 ) );
            }
            else if ( Model.pPreview && pViewport )
            {
                if ( bModelChanged )
                {
                    Model.dblFrameRate = 1;
                    Model.dblInitialFrame = 0;
                    auto pPoints = std::make_shared<PointEntityDisplay_t>();
                    PointEntityView_t Point{};
                    Point.Bounds = Model.pPreview->Bounds;
                    Point.Studio = Model;
                    pPoints->Points.push_back( std::move( Point ) );
                    State.pPointEntities = std::move( pPoints );
                }

                pViewport->RequestFrame();
                emit Host.modelFrameChanged( strFile, Model, dblFPS > 0 ? dblIndex / dblFPS : 0 );
                const auto &Seqs = Model.pPreview->Sequences;

                if ( std::size_t( Model.iSequence ) < Seqs.size() )
                {
                    const auto &Seq = Seqs[Model.iSequence];
                    pDetail->setText( Seq.bAvailable ? QObject::tr( "Frame %1 of %2    %3 fps    Activity %4" )
                                                           .arg( 1 + int( dblIndex ) )
                                                           .arg( Seq.nFrames )
                                                           .arg( Seq.dblFPS )
                                                           .arg( Seq.iActivity )
                                                     : QObject::tr( "The sequence group for this animation is unavailable." ) );
                }
                else
                {
                    pDetail->setText( QObject::tr( "Static model" ) );
                }
            }
        }

        CAssetPreview &Host;
        CDocument Document;
        ViewState_t State;
        PointStudioView_t Model;
        QString strFile;
        int iInputSequence{ -1 };
        int iInputSkin{ -1 };
        int iInputBody{ -1 };
        double dblInputFrame{};
        QStackedWidget *pStage{};
        QLabel *pMessage{};
        CBrushViewport *pViewport{};
        CSpriteCanvas *pSpriteCanvas{};
        QWidget *pForm{};
        QWidget *pControls{};
        QComboBox *pSequence{};
        QComboBox *pSkin{};
        QSlider *pFrame{};
        QPushButton *pPlay{};
        QPushButton *pReset{};
        QLabel *pDetail{};
        QTimer Timer;
        bool bPlaying{};
        double dblIndex{};
        double dblFPS{};
        double dblDistance{ 10 };
        double dblZoom{ 1 };
        Vec3 vecCenter;
        Bounds_t Bounds{};
        QPointF LastPoint;
        Qt::MouseButton DragButton{ Qt::NoButton };
        bool bPanning{};
    };

    CAssetPreview::CAssetPreview( QWidget *pParent, Qt::Orientation Orientation )
        : QWidget( pParent ), m_pView( std::make_unique<Contents_t>( *this, Orientation ) )
    {
        m_pView->pSpriteCanvas->installEventFilter( this );
    }

    CAssetPreview::~CAssetPreview() = default;

    void CAssetPreview::Clear( const QString &strMessage )
    {
        m_pView->Empty( strMessage );
    }

    void CAssetPreview::StopPlayback()
    {
        m_pView->bPlaying = false;
        m_pView->dblIndex = 0;
        m_pView->UpdateTimer();
        m_pView->Draw();
    }

    void CAssetPreview::ShowModel( const QString &strPath, const MapEntity_t *pEntity, const PointEntityAsset_t *pAsset,
                                   const GameProfile_t *pProfile )
    {
        auto &V = *m_pView;
        const bool bChanged = strPath != V.strFile || !V.Model.pPreview;
        auto pModel = !bChanged ? V.Model.pPreview : pProfile && pAsset ? ReadEntityStudioPreview( *pProfile, *pAsset )
                                                                        : ReadStudioPreviewFile( strPath );

        if ( !pModel )
        {
            Clear( tr( "This file is unavailable or is not a renderable GoldSrc Studio model." ) );

            return;
        }

        PointStudioView_t Settings{};
        Settings.pPreview = std::move( pModel );

        if ( pEntity && pAsset )
            Settings = MakePointStudioView( Settings.pPreview, *pEntity, *pAsset );

        if ( !bChanged && Settings.iSequence == V.iInputSequence && Settings.iBody == V.iInputBody &&
             Settings.iSkin == V.iInputSkin && Settings.dblInitialFrame == V.dblInputFrame &&
             Settings.Rotation == V.Model.Rotation && Settings.dblScale == V.Model.dblScale && Settings.vecTint == V.Model.vecTint &&
             Settings.dblOpacity == V.Model.dblOpacity && Settings.iRenderMode == V.Model.iRenderMode )
            return;

        V.pSpriteCanvas->m_pSprite.reset();
        V.Model = std::move( Settings );
        V.iInputSequence = V.Model.iSequence;
        V.iInputSkin = V.Model.iSkin;
        V.iInputBody = V.Model.iBody;
        V.dblInputFrame = V.Model.dblInitialFrame;
        V.strFile = strPath;

        if ( !V.pViewport )
        {
            V.pViewport = new CBrushViewport( V.Document, V.State );
            V.pViewport->setAttribute( Qt::WA_DontCreateNativeAncestors );
            V.pViewport->setAttribute( Qt::WA_NativeWindow );
            V.pViewport->setObjectName( "AssetModelViewport" );
            BindGestureTip( *V.pViewport, "drag.pan", tr( "Drag to orbit. Middle-drag or %1-drag to pan. Scroll to zoom." ) );
            V.pViewport->installEventFilter( this );
            V.pStage->addWidget( V.pViewport );
        }

        V.pStage->setCurrentWidget( V.pViewport );
        V.pForm->show();
        const QSignalBlocker QuietSeq( V.pSequence );
        const QSignalBlocker QuietSkin( V.pSkin );
        V.pSequence->clear();
        const auto &Seqs = V.Model.pPreview->Sequences;

        for ( int iLoopIndex = 0; iLoopIndex < int( Seqs.size() ); ++iLoopIndex )
            V.pSequence->addItem( Seqs[iLoopIndex].strLabel.isEmpty() ? tr( "Sequence %1" ).arg( iLoopIndex ) : Seqs[iLoopIndex].strLabel, iLoopIndex );

        V.pSequence->setCurrentIndex( V.Model.iSequence );
        V.pSequence->setEnabled( !Seqs.empty() );
        V.pSkin->clear();

        for ( int iLoopIndex = 0; iLoopIndex < int( V.Model.pPreview->Skins.size() ); ++iLoopIndex )
            V.pSkin->addItem( tr( "Skin %1" ).arg( iLoopIndex ) );

        V.pSkin->setCurrentIndex( V.Model.iSkin );
        V.pSkin->setEnabled( V.pSkin->count() > 1 );

        if ( bChanged )
            V.Fit();

        const int nCount = std::size_t( V.Model.iSequence ) < Seqs.size() ? Seqs[V.Model.iSequence].nFrames : 1;
        V.Configure( V.dblInputFrame * std::max( 0, nCount - 1 ) / 256.0 );
    }

    void CAssetPreview::ShowSprite( const QString &strPath )
    {
        auto &V = *m_pView;

        if ( V.strFile == strPath && V.pSpriteCanvas->m_pSprite )
            return;

        auto pSprite = ReadSpritePreviewFile( strPath );

        if ( !pSprite || pSprite->FramesValue.empty() )
        {
            Clear( tr( "This file is unavailable or is not a valid GoldSrc sprite." ) );

            return;
        }

        V.Model = {};
        V.State.pPointEntities.reset();
        V.strFile = strPath;
        V.pSpriteCanvas->Load( std::move( pSprite ) );
        V.pStage->setCurrentWidget( V.pSpriteCanvas );
        V.pForm->hide();
        V.Configure( 0 );
    }

    bool CAssetPreview::eventFilter( QObject *pObject, QEvent *pEvent )
    {
        auto &V = *m_pView;

        if ( pObject != V.pViewport && pObject != V.pSpriteCanvas )
            return QWidget::eventFilter( pObject, pEvent );

        auto pCanvas = static_cast<QWidget *>( pObject );
        const bool bSprite = pCanvas == V.pSpriteCanvas;

        if ( pEvent->type() == QEvent::MouseButtonPress )
        {
            auto pMouse = static_cast<QMouseEvent *>( pEvent );

            if ( V.DragButton == Qt::NoButton && ( pMouse->button() == Qt::LeftButton || pMouse->button() == Qt::MiddleButton ) )
            {
                V.DragButton = pMouse->button();
                V.bPanning = bSprite || V.DragButton == Qt::MiddleButton || GestureActive( "drag.pan", pMouse->modifiers() );
                V.LastPoint = pMouse->position();

                if ( V.bPanning )
                    pCanvas->setCursor( Qt::ClosedHandCursor );

                return true;
            }
        }
        else if ( pEvent->type() == QEvent::MouseMove )
        {
            auto pMouse = static_cast<QMouseEvent *>( pEvent );

            if ( V.DragButton != Qt::NoButton && pMouse->buttons().testFlag( V.DragButton ) )
            {
                const auto Delta = pMouse->position() - V.LastPoint;

                if ( bSprite )
                {
                    V.pSpriteCanvas->m_Offset += Delta;
                    pCanvas->update();
                }
                else
                {
                    if ( V.bPanning )
                    {
                        const auto vecFrom = V.State.PointOnHandlePlane( V.LastPoint, pCanvas->size(), V.vecCenter );
                        const auto vecTo = V.State.PointOnHandlePlane( pMouse->position(), pCanvas->size(), V.vecCenter );
                        V.vecCenter = V.vecCenter + ( vecFrom - vecTo );
                    }
                    else
                    {
                        V.State.dblYaw += Delta.x() * 0.5;
                        V.State.dblPitch = std::clamp( V.State.dblPitch - Delta.y() * 0.5, -89.0, 89.0 );
                    }

                    V.Camera();
                    V.pViewport->RequestFrame();
                }

                V.LastPoint = pMouse->position();

                return true;
            }
        }
        else if ( ( pEvent->type() == QEvent::MouseButtonRelease && static_cast<QMouseEvent *>( pEvent )->button() == V.DragButton ) ||
                  pEvent->type() == QEvent::UngrabMouse || pEvent->type() == QEvent::Hide )
        {
            V.DragButton = Qt::NoButton;
            pCanvas->unsetCursor();

            if ( pEvent->type() == QEvent::MouseButtonRelease )
                return true;
        }
        else if ( !bSprite && pEvent->type() == QEvent::Wheel )
        {
            const auto dblSteps = static_cast<QWheelEvent *>( pEvent )->angleDelta().y() / 120.0;
            V.dblZoom = std::clamp( V.dblZoom * std::pow( 0.85, dblSteps ), 0.15, 6.0 );
            V.Camera();
            V.pViewport->RequestFrame();

            return true;
        }
        else if ( !bSprite && pEvent->type() == QEvent::Resize )
        {
            V.Camera( true );
        }

        return QWidget::eventFilter( pObject, pEvent );
    }

    void CAssetPreview::showEvent( QShowEvent *pEvent )
    {
        QWidget::showEvent( pEvent );
        m_pView->UpdateTimer();
    }

    void CAssetPreview::hideEvent( QHideEvent *pEvent )
    {
        m_pView->Timer.stop();
        m_pView->State.pPreviewClock->SetPlaying( false );
        QWidget::hideEvent( pEvent );
    }
}
