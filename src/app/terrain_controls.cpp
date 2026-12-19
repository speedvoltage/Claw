#include "main_window.h"
#include "keyboard_shortcuts.h"
#include "map_views.h"
#include "map_window.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QFormLayout>
#include <QLabel>
#include <QPushButton>
#include <QSlider>
#include <QSpinBox>
#include <QStatusBar>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace pble
{
    void CMainWindow::FocusTerrainViewport( QWidget *pEntered )
    {
        const auto *pActive = QApplication::activeWindow();

        if ( !m_pTerrainPanel->isVisible() || ( pActive != this && pActive != m_pTerrainPanel ) ||
             QApplication::applicationState() != Qt::ApplicationActive ||
             QApplication::activeModalWidget() || QApplication::activePopupWidget() )
            return;

        if ( auto pViews = ActiveViews() )
        {
            if ( pActive == m_pTerrainPanel )
                activateWindow();

            auto pTarget = pEntered && pViews->isAncestorOf( pEntered ) ? pEntered : pViews->focusProxy();

            if ( pTarget )
                pTarget->setFocus( Qt::OtherFocusReason );
        }
    }

    void CMainWindow::InitializeTerrainBrushControls( QVBoxLayout *pPanel )
    {
        auto pForm = new QFormLayout;
        pPanel->addLayout( pForm );

        auto pMode = new QComboBox( m_pTerrainPanel );
        pMode->setObjectName( "TerrainMode" );

        for ( const auto &[strLabel, Value] : { std::pair{ tr( "Sculpt" ), TerrainBrushMode::Sculpt },
                                                std::pair{ tr( "Smooth" ), TerrainBrushMode::Smooth },
                                                std::pair{ tr( "Flatten" ), TerrainBrushMode::Flatten } } )
            pMode->addItem( strLabel, static_cast<int>( Value ) );

        pMode->setCurrentIndex( std::max( 0, pMode->findData( m_Settings.value( "Terrain/mode", 0 ) ) ) );
        pForm->addRow( tr( "&Mode" ), pMode );

        auto pRadiusRow = new QHBoxLayout;
        auto pRadius = new QSpinBox( m_pTerrainPanel );
        pRadius->setObjectName( "TerrainRadius" );
        pRadius->setRange( 0, 1024 );
        pRadius->setSpecialValueText( tr( "Vertex" ) );
        pRadius->setValue( m_Settings.value( "Terrain/radius", 0 ).toInt() );
        pRadius->setKeyboardTracking( false );
        pRadius->setAccessibleName( tr( "Terrain brush radius in map units" ) );
        pRadius->setToolTip( tr( "Radius in map units. Zero affects one vertex." ) );

        auto pRadiusSlider = new QSlider( Qt::Horizontal, m_pTerrainPanel );
        pRadiusSlider->setObjectName( "TerrainRadiusSlider" );
        pRadiusSlider->setRange( pRadius->minimum(), pRadius->maximum() );
        pRadiusSlider->setValue( pRadius->value() );
        pRadiusSlider->setPageStep( 32 );
        pRadiusSlider->setAccessibleName( pRadius->accessibleName() );
        connect( pRadiusSlider, &QSlider::valueChanged, pRadius, &QSpinBox::setValue );
        connect( pRadius, &QSpinBox::valueChanged, pRadiusSlider, &QSlider::setValue );
        pRadiusRow->addWidget( pRadiusSlider, 1 );
        pRadiusRow->addWidget( pRadius );

        auto pRadiusLabel = new QLabel( tr( "&Radius" ), m_pTerrainPanel );
        pRadiusLabel->setBuddy( pRadius );
        pForm->addRow( pRadiusLabel, pRadiusRow );

        auto pStrength = new QSpinBox( m_pTerrainPanel );
        pStrength->setObjectName( "TerrainStrength" );
        pStrength->setRange( 1, 100 );
        pStrength->setSuffix( tr( "%" ) );
        pStrength->setValue( m_Settings.value( "Terrain/strength", 100 ).toInt() );
        pStrength->setKeyboardTracking( false );
        pForm->addRow( tr( "S&trength" ), pStrength );

        auto pSnap = new QCheckBox( tr( "Snap to grid" ), m_pTerrainPanel );
        pSnap->setObjectName( "TerrainSnap" );
        pSnap->setChecked( m_Settings.value( "Terrain/snap", true ).toBool() );
        BindGestureTip( *pSnap, "drag.fine", tr( "Snap edited coordinates to the current grid spacing. %1 uses one-unit steps." ) );

        auto pSew = new QCheckBox( tr( "Auto-sew selected brushes" ), m_pTerrainPanel );
        pSew->setObjectName( "TerrainSew" );
        pSew->setChecked( m_Settings.value( "Terrain/sew", true ).toBool() );
        pSew->setToolTip( tr( "Keep matching edges and faces of adjoining selected brushes together." ) );

        pPanel->addWidget( pSnap );
        pPanel->addWidget( pSew );

        auto pGrid = new QCheckBox( tr( "Always show terrain grid" ), m_pTerrainPanel );
        pGrid->setObjectName( "TerrainAlwaysGrid" );
        pGrid->setChecked( m_Settings.value( "Terrain/alwaysGrid", true ).toBool() );
        pGrid->setToolTip( tr( "Keep the grid visible while the Terrain panel is open." ) );
        pPanel->addWidget( pGrid );

        m_pHideTerrainMask = new QPushButton( tr( "Hide mask" ), m_pTerrainPanel );
        m_pHideTerrainMask->setObjectName( "TerrainHideMask" );
        m_pHideTerrainMask->setToolTip( tr( "Hide the red selection tint while sculpting." ) );
        m_pHideTerrainMask->setCheckable( true );
        m_pHideTerrainMask->setChecked( m_Settings.value( "Terrain/hideMask", false ).toBool() );
        m_pHideTerrainMask->setAutoDefault( false );
        pPanel->addWidget( m_pHideTerrainMask );
        connect( m_pHideTerrainMask, &QPushButton::toggled, this, [this]( bool bHidden )
                 {
                     m_Settings.setValue( "Terrain/hideMask", bHidden );

                     for ( auto pWindow : Windows() )
                         pWindow->Views()->SetTerrainMaskHidden( bHidden );
                 } );

        auto pManual = new QPushButton( tr( "Sew" ), m_pTerrainPanel );
        pManual->setObjectName( "TerrainManualSew" );
        pManual->setToolTip( tr( "Join nearby facing boundaries of selected terrain brushes" ) );
        pManual->setAutoDefault( false );
        pPanel->addWidget( pManual );
        connect( pManual, &QPushButton::clicked, this, [this]
                 {
                     if ( auto pWindow = CurrentMapWindow() )
                         statusBar()->showMessage( pWindow->Views()->SewTerrain(), 6000 );
                 } );

        const auto fnRead = [=]
        {
            return TerrainBrushSettings_t{ static_cast<TerrainBrushMode>( pMode->currentData().toInt() ),
                                           pRadius->value(), pStrength->value(), pSnap->isChecked(), pSew->isChecked(), pGrid->isChecked() };
        };

        m_TerrainBrush = fnRead();
        const auto fnUpdate = [this, fnRead]
        {
            m_TerrainBrush = fnRead();
            m_Settings.setValue( "Terrain/mode", static_cast<int>( m_TerrainBrush.Mode ) );
            m_Settings.setValue( "Terrain/radius", m_TerrainBrush.iRadius );
            m_Settings.setValue( "Terrain/strength", m_TerrainBrush.iStrength );
            m_Settings.setValue( "Terrain/snap", m_TerrainBrush.bSnap );
            m_Settings.setValue( "Terrain/sew", m_TerrainBrush.bSew );
            m_Settings.setValue( "Terrain/alwaysGrid", m_TerrainBrush.bAlwaysGrid );

            for ( auto pWindow : Windows() )
                pWindow->Views()->SetTerrainBrush( m_TerrainBrush );
        };

        connect( pMode, &QComboBox::currentIndexChanged, this, fnUpdate );
        connect( pRadius, &QSpinBox::valueChanged, this, fnUpdate );
        connect( pStrength, &QSpinBox::valueChanged, this, fnUpdate );
        connect( pSnap, &QCheckBox::toggled, this, fnUpdate );
        connect( pSew, &QCheckBox::toggled, this, fnUpdate );
        connect( pGrid, &QCheckBox::toggled, this, fnUpdate );
        const auto fnResume = [this]
        {
            FocusTerrainViewport();
        };

        for ( auto pButton : m_pTerrainPanel->findChildren<QAbstractButton *>( Qt::FindDirectChildrenOnly ) )
            connect( pButton, &QAbstractButton::clicked, this, fnResume, Qt::QueuedConnection );

        connect( pMode, &QComboBox::activated, this, fnResume, Qt::QueuedConnection );
        pRadiusSlider->installEventFilter( this );

        for ( auto pField : { pRadius, pStrength } )
            connect( pField, &QSpinBox::returnPressed, this, fnResume, Qt::QueuedConnection );
    }
}
