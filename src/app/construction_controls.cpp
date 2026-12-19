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

    void MapViews::OpenModeling( ModelMode Mode )
    {
        if ( !ActiveState().Preferences.bWorldBuilding )
            return;

        if ( auto pExisting = findChild<QDialog *>( "Modeling" ); pExisting && pExisting->isVisible() )
        {
            if ( m_Editing.Model() && m_Editing.Model()->Parameters.Mode == Mode )
            {
                pExisting->raise();
                pExisting->activateWindow();

                return;
            }

            pExisting->reject();
        }

        if ( m_Editing.Model() )
            m_Editing.CancelModel();

        const bool bFace = Mode == ModelMode::Face;
        const auto &View = ActiveState();
        auto &Editing = m_Editing;
        Editing.BeginModel( Mode, bFace && m_Tool == ViewTool::Face && View.pFaceMask ? *View.pFaceMask : std::set<FaceID_t>{} );

        if ( !Editing.Model() )
            return;

        const auto Params = Editing.Model()->Parameters;
        auto pDialog = new QDialog( this, Qt::Tool );
        pDialog->setObjectName( "Modeling" );
        pDialog->setAttribute( Qt::WA_DeleteOnClose );
        const QStringList Names{ "Face construction", "Move", "Rotate", "Scale", "Resize", "Bevel / chamfer", "Fill edges", "Convex hull", "Linear array", "Grid array", "Radial array" };
        pDialog->setWindowTitle( Names.at( int( Mode ) ) );
        const bool bVector = Mode == ModelMode::Move || Mode == ModelMode::Scale || Mode == ModelMode::Resize || Mode == ModelMode::Grid || Mode == ModelMode::Linear;
        const bool bArray = Mode == ModelMode::Linear || Mode == ModelMode::Grid || Mode == ModelMode::Radial;
        const bool bPivot = bFace || Mode == ModelMode::Rotate || Mode == ModelMode::Scale || Mode == ModelMode::Resize || Mode == ModelMode::Radial;
        auto pForm = new QFormLayout( pDialog );
        auto pFace = new QComboBox;
        pFace->addItems( { "Add brushes", "Extend and merge", "Resize source", "Inset / outset", "Raised / recessed panel", "Rotational extrusion" } );
        pForm->addRow( "Operation", pFace );
        pForm->setRowVisible( pFace, bFace );

        auto pSpace = new QComboBox;
        pSpace->addItems( { "World", "Selection", "Workplane" } );
        pForm->addRow( "Coordinates", pSpace );
        auto pAxis = new QComboBox;
        const bool bDefaultAxis = bFace || Mode == ModelMode::Move || Mode == ModelMode::Scale;

        if ( bDefaultAxis )
            pAxis->addItem( bFace ? "Face normal" : "Free" );

        pAxis->addItems( { "X", "Y", "Z" } );
        pAxis->setCurrentIndex( bDefaultAxis ? Params.iAxis : Params.iAxis - 1 );
        pForm->addRow( "Axis", pAxis );
        pForm->setRowVisible( pAxis, bFace || Mode == ModelMode::Move || Mode == ModelMode::Scale || Mode == ModelMode::Rotate || Mode == ModelMode::Radial || Mode == ModelMode::Fill );
        pForm->setRowVisible( pSpace, Mode != ModelMode::Hull && Mode != ModelMode::Chamfer );

        const auto Amount = AddVector( *pForm, Mode == ModelMode::Scale ? "Factors" : Mode == ModelMode::Resize ? "Dimensions"
                                                                                                                : "Offset X / Y / Z",
                                       Params.vecAmount );
        pForm->setRowVisible( pForm->rowCount() - 1, bVector );
        const auto Counts = AddVector( *pForm, "Counts incl. original", { 4, 2, 1 } );
        pForm->setRowVisible( pForm->rowCount() - 1, bArray );
        Counts[1]->setVisible( Mode == ModelMode::Grid );
        Counts[2]->setVisible( Mode == ModelMode::Grid );
        auto pRotate = new QCheckBox( "Rotate copies" );
        pRotate->setChecked( true );
        pForm->addRow( pRotate );
        pForm->setRowVisible( pRotate, Mode == ModelMode::Radial );
        auto pDistance = new QLineEdit( QString::number( Params.Face.dblDistance ) );
        auto pBorder = new QLineEdit( QString::number( Params.Face.dblBorder ) );
        auto pAngle = new QLineEdit( QString::number( Params.Face.dblAngle ) );
        pForm->addRow( Mode == ModelMode::Radial ? "Rise per step" : "Distance", pDistance );
        pForm->addRow( "Rim width", pBorder );
        pForm->addRow( "Degrees", pAngle );
        const auto Pivot = AddVector( *pForm, "World pivot", Params.Face.vecPivot );
        pForm->setRowVisible( pForm->rowCount() - 1, bPivot );
        auto pPick = new QPushButton( "Pick pivot" );
        pPick->setAutoDefault( false );
        pForm->addRow( pPick );
        pForm->setRowVisible( pPick, bPivot );
        auto pMessage = new QLabel;
        pMessage->setWordWrap( true );
        pForm->addRow( pMessage );
        auto pCancel = new QPushButton( "Cancel" );
        auto pApply = new QPushButton( "Apply" );
        pApply->setDefault( true );
        pCancel->setAutoDefault( false );
        pForm->addRow( pCancel, pApply );

        const auto fnUpdate = [=, &Editing]
        {
            if ( !Editing.Model() )
                return;

            auto Next = Editing.Model()->Parameters;
            Next.Face.Operation = static_cast<FaceOperation>( pFace->currentIndex() );
            Next.Space = static_cast<TransformSpace>( pSpace->currentIndex() );
            Next.iAxis = pAxis->currentIndex() + ( bDefaultAxis ? 0 : 1 );

            if ( bFace )
                pAxis->setItemText( 0, Next.Face.Operation == FaceOperation::Rotate ? "Face tangent" : "Face normal" );

            const auto Position = ReadVector( Pivot );
            Next.bValid = Position.has_value();

            if ( Position )
                Next.Face.vecPivot = *Position;

            if ( bVector )
            {
                const auto Values = ReadVector( Amount );

                if ( Values )
                    Next.vecAmount = *Values;
                else
                    Next.bValid = false;
            }

            if ( bArray )
            {
                Next.bRotateCopies = pRotate->isChecked();

                for ( int i = 0; i < ( Mode == ModelMode::Grid ? 3 : 1 ); ++i )
                {
                    bool bOK;
                    Next.Counts[i] = Counts[i]->text().toInt( &bOK );
                    Next.bValid = Next.bValid && bOK;
                }
            }

            const auto fnRead = [&]( QLineEdit *pField, double &dblValue, bool bUsed )
            {
                pForm->setRowVisible( pField, bUsed );

                if ( !bUsed )
                    return;

                const auto Value = ParseFiniteNumber<double>( pField->text().trimmed().toStdString() );

                if ( Value )
                    dblValue = *Value;
                else
                    Next.bValid = false;
            };

            fnRead( pDistance, Next.Face.dblDistance, ( bFace && Next.Face.Operation != FaceOperation::Rotate ) || Mode == ModelMode::Radial || Mode == ModelMode::Chamfer || Mode == ModelMode::Fill );
            fnRead( pBorder, Next.Face.dblBorder, Next.Face.Operation == FaceOperation::Panel );
            fnRead( pAngle, Next.Face.dblAngle, Next.Face.Operation == FaceOperation::Rotate || Mode == ModelMode::Rotate || Mode == ModelMode::Radial );
            Editing.PreviewModel( Next );
        };

        connect( &Editing, &BrushEditing::changed, pDialog, [=, &Editing]
                 {
                     if ( !Editing.Model() )
                     {
                         pDialog->accept();

                         return;
                     }

                     const auto &Draft = *Editing.Model();
                     const auto &Values = Draft.Parameters;
                     pApply->setEnabled( Draft.HasPreview() && !Draft.bPickPivot );
                     pMessage->setText( Draft.strIssue.isEmpty() ? tr( "Drag in the camera to adjust. %1 applies the preview." ).arg( ShortcutLabel( "viewport.confirm" ) ) : Draft.strIssue );

                     if ( Values.bValid && !pDialog->isActiveWindow() )
                     {
                         SetVector( Pivot, Values.Face.vecPivot );
                         SetVector( Amount, Values.vecAmount );
                         pDistance->setText( QString::number( Values.Face.dblDistance, 'g', 16 ) );
                         pAngle->setText( QString::number( Values.Face.dblAngle, 'g', 16 ) );
                     }
                 } );

        connect( pRotate, &QCheckBox::toggled, pDialog, fnUpdate );

        for ( auto pBox : { pFace, pSpace, pAxis } )
            connect( pBox, &QComboBox::currentIndexChanged, pDialog, fnUpdate );

        for ( auto pField : pDialog->findChildren<QLineEdit *>() )
            connect( pField, &QLineEdit::textEdited, pDialog, fnUpdate );

        connect( pPick, &QPushButton::clicked, &Editing, &BrushEditing::PickModelPivot );
        connect( pCancel, &QPushButton::clicked, pDialog, &QDialog::reject );
        connect( pApply, &QPushButton::clicked, &Editing, &BrushEditing::ConfirmModel );
        connect( pDialog, &QDialog::rejected, &Editing, &BrushEditing::CancelModel );
        pDialog->resize( 348, 1 );
        pDialog->show();
        fnUpdate();
    }
}
