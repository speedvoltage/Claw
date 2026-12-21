#include "map_views.h"
#include "keyboard_shortcuts.h"
#include "../render/brush_viewport.h"
#include "core/number_token.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTabWidget>
#include <QVBoxLayout>

namespace pble
{
    namespace
    {
        using Fields = std::array<QLineEdit *, 3>;

        void SetVector( Fields Row, Vec3 vecValue )
        {
            Row[0]->setText( QString::number( vecValue.dblX, 'g', 16 ) );
            Row[1]->setText( QString::number( vecValue.dblY, 'g', 16 ) );
            Row[2]->setText( QString::number( vecValue.dblZ, 'g', 16 ) );
        }

        Fields AddVector( QFormLayout &Form, const QString &strLabel, Vec3 vecValue )
        {
            Fields Row;
            auto pLayout = new QHBoxLayout;

            for ( auto &pField : Row )
            {
                pField = new QLineEdit;
                pField->setMinimumWidth( 54 );
                pLayout->addWidget( pField );
            }

            SetVector( Row, vecValue );
            Form.addRow( strLabel, pLayout );

            return Row;
        }

        std::optional<Vec3> ReadVector( Fields Row )
        {
            Vec3 vecResult;
            int i = 0;

            for ( auto pAxis : { &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ } )
            {
                const auto Value = ParseFiniteNumber<double>( Row[i++]->text().trimmed().toStdString() );

                if ( !Value )
                    return {};

                vecResult.*pAxis = *Value;
            }

            return vecResult;
        }

        void Dimensions( QDialog &Dialog, BrushEditing &Editing )
        {
            const auto &Draft = Editing.Overlay();
            auto Bounds = *Draft.GridBounds;
            const double dblDepth = Bounds.vecMins.dblZ + Bounds.vecMaxs.dblZ;
            Bounds.vecMins.dblZ = 0;
            auto vecSize = Bounds.vecMaxs - Bounds.vecMins;
            vecSize.dblZ = dblDepth;

            auto pForm = new QFormLayout( &Dialog );
            const auto Origin = AddVector( *pForm, "Base X / Y / Z", Draft.DraftFrame->Apply( Bounds.vecMins ) );
            const auto Dimensions = AddVector( *pForm, "Width / length / depth", vecSize );
            auto pMessage = new QLabel;
            pMessage->setWordWrap( true );
            pForm->addRow( pMessage );
            auto pResume = new QPushButton( "Resume mouse" );
            auto pCreate = new QPushButton( "Create" );
            pResume->setAutoDefault( false );
            pCreate->setDefault( true );
            pForm->addRow( pResume, pCreate );

            const auto fnUpdate = [=, &Editing]
            {
                auto Base = ReadVector( Origin );
                auto Size = ReadVector( Dimensions );

                const bool bValid = Base && Size && Editing.SetDimensions( *Base, *Size );
                pCreate->setEnabled( bValid );
                pResume->setEnabled( bValid );
                pMessage->setText( bValid ? "Signed depth follows the plane normal." : "Enter a valid base, positive spans and nonzero depth." );
            };

            for ( auto Row : { Origin, Dimensions } )
                for ( auto pField : Row )
                    QObject::connect( pField, &QLineEdit::textEdited, &Dialog, fnUpdate );

            QObject::connect( pCreate, &QPushButton::clicked, &Dialog, [&Editing]
                              {
                                  Editing.ConfirmDimensions();
                              } );
            QObject::connect( pResume, &QPushButton::clicked, &Dialog, &QDialog::accept );
            QObject::connect( &Dialog, &QDialog::rejected, &Editing, &BrushEditing::Cancel );
            QObject::connect( &Editing, &BrushEditing::changed, &Dialog, [&Dialog, &Editing]
                              {
                                  if ( !Editing.DrawingCameraBlock() )
                                      Dialog.accept();
                              } );

            pCreate->setEnabled( dblDepth != 0 );
            Dimensions[0]->setFocus();
            Dimensions[0]->selectAll();
        }

        void GridSettings( QDialog &Dialog, BrushEditing &Editing )
        {
            auto pLayout = new QVBoxLayout( &Dialog );
            auto pTabs = new QTabWidget;
            pLayout->addWidget( pTabs );
            auto pPlane = new QWidget;
            auto pSnap = new QWidget;
            pTabs->addTab( pPlane, "Workplane" );
            pTabs->addTab( pSnap, "Snapping" );
            auto pForm = new QFormLayout( pPlane );
            auto pGrid = new QFormLayout( pSnap );
            auto pMode = new QComboBox;
            pMode->addItems( { "Custom", "XY", "XZ", "YZ" } );
            pForm->addRow( "Orientation", pMode );
            auto Frame = Editing.Workplane().value_or( SurfaceWorkplane_t{} ).Basis;
            const auto Origin = AddVector( *pForm, "Origin", Frame.vecOffset );
            const auto Normal = AddVector( *pForm, "Normal", Frame.vecZAxis );
            const auto Heading = AddVector( *pForm, "X direction", Frame.vecXAxis );

            QObject::connect( pMode, &QComboBox::currentIndexChanged, &Dialog, [=]( int iMode )
                              {
                                  if ( !iMode )
                                      return;

                                  SetVector( Normal, iMode == 1 ? Vec3{ 0, 0, 1 } : iMode == 2 ? Vec3{ 0, -1, 0 }
                                                                                               : Vec3{ 1, 0, 0 } );
                                  SetVector( Heading, iMode == 3 ? Vec3{ 0, 1, 0 } : Vec3{ 1, 0, 0 } );
                              } );

            auto pApply = new QPushButton( "Set workplane" );
            auto pMessage = new QLabel;
            pForm->addRow( pApply );
            pForm->addRow( pMessage );
            const auto fnToggle = [&]( QFormLayout *pTarget, const QString &strLabel, bool ConstructionSettings_t::*pMember )
            {
                auto pFlag = new QCheckBox( strLabel );
                pFlag->setChecked( Editing.ConstructionSettings().*pMember );
                pTarget->addRow( pFlag );
                QObject::connect( pFlag, &QCheckBox::toggled, &Dialog, [pMember, &Editing]( bool bChecked )
                                  {
                                      auto Settings = Editing.ConstructionSettings();
                                      Settings.*pMember = bChecked;
                                      Editing.ConfigureConstruction( Settings );
                                  } );

                return pFlag;
            };

            fnToggle( pForm, "Lock construction plane", &ConstructionSettings_t::bLocked );
            fnToggle( pForm, "Use workplane in 2D views", &ConstructionSettings_t::bUseIn2D );
            auto pAuto = fnToggle( pForm, "AutoGrid on hovered face", &ConstructionSettings_t::bAutoGrid );
            auto pSurface = fnToggle( pForm, "Surface grid with independent spacing", &ConstructionSettings_t::bSurfaceGrid );
            auto pStep = new QDoubleSpinBox;
            pStep->setDecimals( 5 );
            pStep->setRange( 0.01, 4096 );
            pStep->setValue( Editing.ConstructionSettings().dblSurfaceStep );
            pForm->addRow( "Surface spacing", pStep );
            QObject::connect( pStep, &QDoubleSpinBox::valueChanged, &Dialog, [&Editing]( double dblStep )
                              {
                                  auto Settings = Editing.ConstructionSettings();
                                  Settings.dblSurfaceStep = dblStep;
                                  Editing.ConfigureConstruction( Settings );
                              } );
            fnToggle( pForm, "Stay inside starting face", &ConstructionSettings_t::bLimitFace );
            QObject::connect( pApply, &QPushButton::clicked, &Dialog, [=, &Editing]
                              {
                                  auto O = ReadVector( Origin );
                                  auto N = ReadVector( Normal );
                                  auto X = ReadVector( Heading );
                                  auto Plane = O && N && X ? SurfaceWorkplane_t::Define( *O, *N, *X ) : std::nullopt;

                                  if ( !Plane || !Editing.SetWorkplane( *Plane ) )
                                  {
                                      pMessage->setText( "Invalid axes, locked plane or active draft." );

                                      return;
                                  }

                                  pAuto->setChecked( false );
                                  pSurface->setChecked( false );
                                  pMessage->setText( "Workplane set." );
                              } );

            fnToggle( pGrid, "Edge midpoints", &ConstructionSettings_t::bMidpoints );
            fnToggle( pGrid, "Faces and centers", &ConstructionSettings_t::bFaces );
            auto pSpace = new QComboBox;
            pSpace->addItems( { "In plane", "Projected", "Spatial" } );
            pSpace->setCurrentIndex( int( Editing.ConstructionSettings().Space ) );
            pGrid->addRow( "Targets", pSpace );
            QObject::connect( pSpace, &QComboBox::currentIndexChanged, &Dialog, [&Editing]( int i )
                              {
                                  auto Settings = Editing.ConstructionSettings();
                                  Settings.Space = static_cast<SnapSpace>( i );
                                  Editing.ConfigureConstruction( Settings );
                              } );
            pGrid->addRow( new QLabel( QObject::tr( "Hold %1 to bypass snapping." ).arg( ShortcutLabel( "drag.snap" ) ) ) );
        }
    }

    void MapViews::OpenConstructionControls( bool bDimensions )
    {
        if ( !ActiveState().Preferences.bWorldBuilding || ( bDimensions && ( !m_Editing.DrawingCameraBlock() || m_Editing.PointerDown() || !m_Editing.Overlay().GridBounds ) ) )
            return;

        const auto strName = bDimensions ? "ConstructionDimensions" : "ConstructionSettings";

        if ( auto pExisting = findChild<QDialog *>( strName ); pExisting && pExisting->isVisible() )
        {
            pExisting->raise();
            pExisting->activateWindow();

            return;
        }

        auto pDialog = new QDialog( this, Qt::Tool );
        pDialog->setObjectName( strName );
        pDialog->setWindowTitle( bDimensions ? tr( "Brush dimensions" ) : tr( "Construction" ) );
        pDialog->setAttribute( Qt::WA_DeleteOnClose );

        if ( bDimensions )
        {
            m_bEditingDimensions = true;
            Dimensions( *pDialog, m_Editing );
            connect( pDialog, &QDialog::finished, this, [this]
                     {
                         m_bEditingDimensions = false;

                         if ( m_iGesturePane >= 0 )
                         {
                             auto &Pane = m_Panes[m_iGesturePane];
                             Pane.pViewport->setFocus();

                             if ( Pane.Cursor )
                                 m_Editing.ReanchorBlockHeight( Pane.State, Pane.pViewport->size(), *Pane.Cursor );
                         }
                     } );
        }
        else
            GridSettings( *pDialog, m_Editing );

        pDialog->resize( 348, 1 );
        pDialog->show();
    }
}
