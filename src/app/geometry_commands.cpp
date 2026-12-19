#include "control_sizes.h"
#include "keyboard_shortcuts.h"
#include "main_window.h"

#include "map_views.h"
#include "map_window.h"

#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QScreen>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStatusBar>
#include <QVBoxLayout>

#include <algorithm>

namespace pble
{
    namespace
    {
        constexpr double DISTANCE_LIMIT = 65536;

        QDoubleSpinBox *GetDecimalField( QFormLayout &Form, const QString &strLabel, const char *pszName, double dblValue,
                                         double dblMinimum, double dblMaximum, int iDecimals = 3 )
        {
            auto pField = new DecimalField;
            pField->setObjectName( pszName );
            pField->setDecimals( iDecimals );
            pField->setRange( dblMinimum, dblMaximum );
            pField->setValue( dblValue );
            Form.addRow( strLabel, pField );

            return pField;
        }

        QDialogButtonBox *AddDialogButtons( QDialog &Dialog, QVBoxLayout &Layout )
        {
            auto pButtons = new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &Dialog );
            Layout.addWidget( pButtons );
            QObject::connect( pButtons, &QDialogButtonBox::accepted, &Dialog, &QDialog::accept );
            QObject::connect( pButtons, &QDialogButtonBox::rejected, &Dialog, &QDialog::reject );

            return pButtons;
        }

        class CScaleFactorField final : public DecimalField
        {
        protected:
            QString textFromValue( double dblValue ) const override
            {
                QString strText = DecimalField::textFromValue( dblValue );
                const auto strZero = locale().zeroDigit();
                const auto strTenths = locale().decimalPoint() + strZero;

                while ( strText.endsWith( strZero ) && !strText.endsWith( strTenths ) )
                    strText.chop( strZero.size() );

                return strText;
            }
        };

        class CPrimitiveToolbox final : public QDialog
        {
        public:
            CPrimitiveToolbox( CMapWindow &Window, QWidget *pParent )
                : QDialog( pParent, Qt::Tool ), m_pWindow( &Window ), m_Shape( Window.Map()->Editing.GetBlockShape() )
            {
                setAttribute( Qt::WA_ShowWithoutActivating );
                const bool bArch = m_Shape == BlockShape::Arch;
                const bool bStair = m_Shape >= BlockShape::Stairs && m_Shape <= BlockShape::CurvedRamp;
                setWindowTitle( bStair ? tr( "Stairs and ramps" ) : bArch ? tr( "Arch" )
                                                                          : tr( "Torus" ) );
                setObjectName( bStair ? "StairToolbox" : bArch ? "ArchToolbox"
                                                               : "TorusToolbox" );

                auto pLayout = new QVBoxLayout( this );
                pLayout->setSizeConstraint( QLayout::SetFixedSize );

                auto pForm = new QFormLayout;
                pForm->setRowWrapPolicy( QFormLayout::DontWrapRows );
                pLayout->addLayout( pForm );
                auto &Editing = Window.Map()->Editing;

                if ( bStair )
                    AddStairFields( *pForm, Editing );
                else if ( bArch )
                    AddArchFields( *pForm, Editing );
                else
                    AddTorusFields( *pForm, Editing );

                m_pFeedback = new QLabel;
                m_pFeedback->setWordWrap( true );
                m_pFeedback->setMaximumWidth( 245 );
                pLayout->addWidget( m_pFeedback );

                auto pButtons = new QDialogButtonBox( QDialogButtonBox::Close );
                m_pCreate = pButtons->addButton( tr( "Create" ), QDialogButtonBox::AcceptRole );
                m_pCreate->setObjectName( "CreatePrimitive" );
                m_pCreate->setDefault( true );
                pLayout->addWidget( pButtons );
                connect( pButtons, &QDialogButtonBox::rejected, this, &QDialog::hide );
                connect( m_pCreate, &QPushButton::clicked, this, [this]
                         {
                             if ( m_pWindow && !m_pWindow->Map()->Editing.AcceptDraft( m_pWindow->Views()->ActiveState(), false ) )
                             {
                                 m_pFeedback->setText( tr( "Increase the draft size or adjust the shape settings." ) );
                                 m_pFeedback->show();
                             }
                         } );

                const auto fnRefresh = [this, &Editing]
                {
                    m_pCreate->setEnabled( Editing.HasDraft() && !Editing.PointerDown() );
                    m_pFeedback->hide();
                };

                connect( &Editing, &BrushEditing::changed, this, fnRefresh );
                connect( &Window, &QObject::destroyed, this, &QDialog::hide );
                fnRefresh();
            }

            bool Matches( CMapWindow *pWindow, BlockShape Shape ) const
            {
                return m_pWindow == pWindow && m_Shape == Shape;
            }

        protected:
            void keyPressEvent( QKeyEvent *pEvent ) override
            {
                if ( ShortcutMatches( "viewport.cancel", *pEvent ) && m_pWindow && m_pWindow->Map()->Editing.HasDraft() )
                {
                    m_pWindow->Map()->Editing.Cancel();
                    pEvent->accept();

                    return;
                }

                QDialog::keyPressEvent( pEvent );
            }

        private:
            static QSpinBox *GetIntegerField( QFormLayout &Form, const QString &strLabel, const char *pszName, int iMin, int iMax, int iValue )
            {
                auto pSpin = new IntegerField;
                pSpin->setObjectName( pszName );
                pSpin->setRange( iMin, iMax );
                pSpin->setValue( iValue );
                Form.addRow( strLabel, pSpin );

                return pSpin;
            }

            void AddStairFields( QFormLayout &Form, BrushEditing &Editing )
            {
                const auto &S = Editing.StairParameters();
                const bool bCurved = m_Shape == BlockShape::CurvedStairs || m_Shape == BlockShape::CurvedRamp;
                auto pCount = GetIntegerField( Form, tr( "Steps / segments" ), "StairCount", 1, 128, S.nSteps );
                auto pWidth = GetDecimalField( Form, tr( "Path width" ), "StairWidth", S.dblWidth, 0.01, DISTANCE_LIMIT );
                auto pStart = GetDecimalField( Form, tr( "Start angle" ), "StairStart", S.dblStart, -360, 360 );
                auto pTurn = GetDecimalField( Form, tr( "Turn angle" ), "StairTurn", S.dblTurn, -1440, 1440 );
                auto pOpen = new QCheckBox( tr( "Open underneath" ) );
                auto pReverse = new QCheckBox( tr( "Reverse climb" ) );
                pOpen->setChecked( S.bOpen );
                pReverse->setChecked( S.bReverse );
                Form.addRow( pOpen );
                auto pThickness = GetDecimalField( Form, tr( "Thickness" ), "StairThickness", S.dblThickness, 0.01, DISTANCE_LIMIT );
                Form.addRow( pReverse );
                pThickness->setEnabled( S.bOpen );
                Form.setRowVisible( pCount, m_Shape != BlockShape::Ramp );

                for ( auto pField : { pWidth, pStart, pTurn } )
                    Form.setRowVisible( pField, bCurved );

                const auto fnUpdate = [=, &Editing]
                {
                    pThickness->setEnabled( pOpen->isChecked() );
                    Editing.SetStairParameters( { pCount->value(), pWidth->value(), pStart->value(), pTurn->value(), pThickness->value(), pOpen->isChecked(), pReverse->isChecked() } );
                };

                connect( pCount, &QSpinBox::valueChanged, this, fnUpdate );
                connect( pOpen, &QCheckBox::toggled, this, fnUpdate );
                connect( pReverse, &QCheckBox::toggled, this, fnUpdate );

                for ( auto pField : { pWidth, pStart, pTurn, pThickness } )
                    connect( pField, &QDoubleSpinBox::valueChanged, this, fnUpdate );
            }

            void AddArchFields( QFormLayout &Form, BrushEditing &Editing )
            {
                const auto S = Editing.ArchParameters();
                auto pSegments = GetIntegerField( Form, tr( "Segments" ), "ArchSegments", 1, int( CBrush::MAX_FACES ), int( S.nSegments ) );
                auto pWall = GetDecimalField( Form, tr( "Wall thickness (HU)" ), "ArchWallThickness", S.dblWallThickness, -DISTANCE_LIMIT, DISTANCE_LIMIT );
                pWall->setToolTip( tr( "Positive thickness extends inward. Negative thickness extends outward." ) );
                auto pStart = GetDecimalField( Form, tr( "Start angle (°)" ), "ArchStartDegrees", S.dblStartDegrees, -360, 360 );
                auto pSweep = GetDecimalField( Form, tr( "Sweep (°)" ), "ArchSweepDegrees", S.dblSweepDegrees, -360, 360 );
                auto pRise = GetDecimalField( Form, tr( "Rise per segment (HU)" ), "ArchRisePerSegment", S.dblRisePerSegment, -DISTANCE_LIMIT, DISTANCE_LIMIT );
                auto pStretch = new QCheckBox( tr( "Stretch footprint to draft bounds" ) );
                pStretch->setObjectName( "ArchStretchToBounds" );
                pStretch->setChecked( S.bStretchToBounds );
                Form.addRow( pStretch );
                const auto fnChanged = [=, &Editing]
                {
                    Editing.SetArchParameters( { std::size_t( pSegments->value() ), pWall->value(), pStart->value(), pSweep->value(),
                                                 pRise->value(), pStretch->isChecked() } );
                };

                connect( pSegments, &QSpinBox::valueChanged, &Editing, fnChanged );

                for ( auto pField : { pWall, pStart, pSweep, pRise } )
                    connect( pField, &QDoubleSpinBox::valueChanged, &Editing, fnChanged );

                connect( pStretch, &QCheckBox::toggled, &Editing, fnChanged );
                connect( &Editing, &BrushEditing::changed, pStretch, [pStretch, &Editing]
                         {
                             const QSignalBlocker Quiet( pStretch );
                             pStretch->setChecked( Editing.ArchParameters().bStretchToBounds );
                         } );
            }

            void AddTorusFields( QFormLayout &Form, BrushEditing &Editing )
            {
                const auto S = Editing.TorusParameters();
                auto pSegments = GetIntegerField( Form, tr( "Ring segments" ), "TorusSegments", 1, 32, int( S.nSegments ) );
                auto pSweep = GetDecimalField( Form, tr( "Sweep (°)" ), "TorusSweepDegrees", S.dblSweepDegrees, -360, 360 );
                pSweep->setToolTip( tr( "A full turn closes the ring. Smaller angles leave the tube ends exposed." ) );
                auto pSides = GetIntegerField( Form, tr( "Tube sides" ), "TorusSides", 3, 16, int( S.nSides ) );
                auto pWidth = GetDecimalField( Form, tr( "Tube width (%)" ), "TorusTubePercent", S.dblTubePercent, 1, 99, 1 );
                pWidth->setToolTip( tr( "Tube diameter as a percentage of the ring's outer radius." ) );

                auto pHollow = new QCheckBox( tr( "Hollow tube" ) );
                pHollow->setObjectName( "TorusHollow" );
                pHollow->setChecked( S.bHollow );
                Form.addRow( pHollow );

                auto pWall = GetDecimalField( Form, tr( "Wall thickness (HU)" ), "TorusWallThickness", S.dblWallThickness, 1, DISTANCE_LIMIT );
                pWall->setEnabled( S.bHollow );

                auto pTriangulate = new QCheckBox( tr( "Triangulate faces" ) );
                pTriangulate->setObjectName( "TorusTriangulate" );
                pTriangulate->setChecked( S.bTriangulate );
                pTriangulate->setToolTip( tr( "Add editable diagonals to each brush face. The brush count stays the same." ) );
                Form.addRow( pTriangulate );
                const auto fnChanged = [=, &Editing]
                {
                    pWall->setEnabled( pHollow->isChecked() );
                    Editing.SetTorusParameters( { std::size_t( pSegments->value() ), std::size_t( pSides->value() ),
                                                  pWidth->value(), pHollow->isChecked(), pWall->value(), pSweep->value(),
                                                  pTriangulate->isChecked() } );
                };

                connect( pSegments, &QSpinBox::valueChanged, &Editing, fnChanged );
                connect( pSweep, &QDoubleSpinBox::valueChanged, &Editing, fnChanged );
                connect( pSides, &QSpinBox::valueChanged, &Editing, fnChanged );
                connect( pWidth, &QDoubleSpinBox::valueChanged, &Editing, fnChanged );
                connect( pHollow, &QCheckBox::toggled, &Editing, fnChanged );
                connect( pWall, &QDoubleSpinBox::valueChanged, &Editing, fnChanged );
                connect( pTriangulate, &QCheckBox::toggled, &Editing, fnChanged );
            }

            QPointer<CMapWindow> m_pWindow;
            BlockShape m_Shape;
            QLabel *m_pFeedback{};
            QPushButton *m_pCreate{};
        };

        class CVertexScaleDialog final : public QDialog
        {
        public:
            CVertexScaleDialog( BrushEditing &Editing, QWidget *pParent )
                : QDialog( pParent, Qt::Tool ), m_pEditing( &Editing )
            {
                setAttribute( Qt::WA_DeleteOnClose );
                setObjectName( "VertexScaleDialog" );
                setWindowTitle( tr( "Scale" ) );

                auto pLayout = new QFormLayout( this );
                pLayout->setSizeConstraint( QLayout::SetFixedSize );
                m_pFactor = new CScaleFactorField;
                m_pFactor->setObjectName( "VertexScaleFactor" );
                m_pFactor->setDecimals( 4 );
                m_pFactor->setRange( -1024, 1024 );
                m_pFactor->setSingleStep( 0.1 );
                m_pFactor->setValue( 1 );
                BindGestureTip( *m_pFactor, "dialog.scale", tr( "Changes apply immediately. %1 or Escape closes Scale." ) );

                auto pCaption = new QLabel( tr( "&Scale:" ) );
                pCaption->setBuddy( m_pFactor );
                pLayout->addRow( pCaption );
                pLayout->addRow( m_pFactor );

                auto pAxes = new QHBoxLayout;
                const std::array Labels{ QStringLiteral( "X" ), QStringLiteral( "Y" ), QStringLiteral( "Z" ) };

                for ( int iLoopIndex : { 2, 1, 0 } )
                {
                    m_Locks[iLoopIndex] = new QCheckBox( Labels[iLoopIndex] );
                    m_Locks[iLoopIndex]->setObjectName( "VertexScaleLock" + Labels[iLoopIndex] );
                    m_Locks[iLoopIndex]->setAccessibleName( tr( "Lock %1 axis" ).arg( Labels[iLoopIndex] ) );
                    m_Locks[iLoopIndex]->setToolTip( tr( "Keep the original %1 coordinate" ).arg( Labels[iLoopIndex] ) );
                    pAxes->addWidget( m_Locks[iLoopIndex] );
                    connect( m_Locks[iLoopIndex], &QCheckBox::toggled, this, &CVertexScaleDialog::ApplyScale );
                }

                pLayout->addRow( tr( "Lock:" ), pAxes );
                connect( m_pFactor, &QDoubleSpinBox::valueChanged, this, &CVertexScaleDialog::ApplyScale );
                connect( &Editing, &BrushEditing::vertexScaleTargetChanged, this, [this]
                         {
                             const QSignalBlocker Quiet( m_pFactor );
                             m_pFactor->setValue( 1 );
                             m_pFactor->setEnabled( m_pEditing->HasVertexSelection() );
                         } );
                auto pApply = new QShortcut( this );
                BindShortcut( "dialog.scale", *pApply );
                pApply->setContext( Qt::WidgetWithChildrenShortcut );
                connect( pApply, &QShortcut::activated, this, &QDialog::accept );

                connect( &Editing, &BrushEditing::changed, this, [this]
                         {
                             if ( !m_bFinishing && !m_pEditing->VertexScaleActive() )
                                 QDialog::done( Rejected );
                         } );
                connect( &Editing, &QObject::destroyed, this, [this]
                         {
                             QDialog::done( Rejected );
                         } );

                m_pFactor->setFocus();
                m_pFactor->selectAll();
            }

            void done( int iResult ) override
            {
                if ( m_bFinishing )
                    return;

                const QScopedValueRollback Guard( m_bFinishing, true );

                if ( m_pEditing && m_pEditing->VertexScaleActive() )
                {
                    if ( iResult == Accepted )
                        m_pFactor->interpretText();

                    m_pEditing->EndVertexScale();
                }

                QDialog::done( iResult );
            }

        private:
            void ApplyScale()
            {
                if ( m_pEditing )
                    m_pEditing->SetVertexScale( m_pFactor->value(), { m_Locks[0]->isChecked(), m_Locks[1]->isChecked(),
                                                                      m_Locks[2]->isChecked() } );
            }

            QPointer<BrushEditing> m_pEditing;
            QDoubleSpinBox *m_pFactor;
            std::array<QCheckBox *, 3> m_Locks{};
            bool m_bFinishing{};
        };
    }

    void CMainWindow::InitializeGeometryCommands( QMenu *pMenu, QMenu *pAdditional )
    {
        auto pGeometry = pAdditional->addMenu( "Geometry" );
        m_pCycleClip = MapAction( pGeometry, "Cycle Clip Sides", {}, []( CMapWindow &Window )
                                  {
                                      Window.Map()->Editing.CycleGeometryMode();
                                  } );

        m_pThreePointClip = MapAction( pGeometry, "Three-point clipping", {}, []( CMapWindow &Window )
                                       {
                                           Window.Map()->Editing.ToggleCameraClipPoints();
                                       } );
        m_pThreePointClip->setCheckable( true );

        m_pCycleVertex = MapAction( pGeometry, "Cycle Vertex Handles", {}, []( CMapWindow &Window )
                                    {
                                        Window.Map()->Editing.CycleGeometryMode();
                                    } );

        m_pCarve = MapAction( pMenu, "Carve", QKeySequence( "Ctrl+Shift+C" ), [this]( CMapWindow &Window )
                              {
                                  auto &Map = *Window.Map();

                                  if ( !Map.Editing.CarveSelection( Map.Hidden ) )
                                      statusBar()->showMessage( "The selection could not carve any visible brushes.", 5000 );
                              } );

        m_pHollow = MapAction( pMenu, "Make Hollow", QKeySequence( "Ctrl+Shift+H" ), [this]( CMapWindow &Window )
                               {
                                   HollowSelectedBrushes( Window );
                               } );

        m_pMerge = MapAction( pMenu, "Merge Brushes", QKeySequence( "Ctrl+Shift+M" ), [this]( CMapWindow &Window )
                              {
                                  if ( !Window.Map()->Editing.MergeSelection() )
                                      statusBar()->showMessage( tr( "Select two or more solids whose convex hull fits the map format." ), 5000 );
                              } );

        m_SelectionActions.append( { m_pCarve, m_pHollow, m_pMerge } );

        for ( const bool bAlign : { false, true } )
        {
            auto pDrop = MapAction( pMenu, bAlign ? tr( "Move Object and Align To Normal" ) : tr( "Move Object" ), {},
                                    [this, bAlign]( CMapWindow &Window )
                                    {
                                        if ( !Window.Map()->Editing.DropSelection( Window.Views()->ActiveState(), bAlign ) )
                                            statusBar()->showMessage( tr( "No selected object could move onto a visible surface below it." ), 5000 );
                                    } );
            pDrop->setObjectName( bAlign ? "MoveObjectAlignNormal" : "MoveObject" );
        }

        auto pPivot = MapAction( pGeometry, tr( "Edit Pivot" ), QKeySequence( "P" ), [this]( CMapWindow &Window )
                                 {
                                     auto &Editing = Window.Map()->Editing;
                                     const bool bEnable = !Editing.PivotEditing();

                                     if ( bEnable )
                                         SetMapTool( Window, ViewTool::Selection );

                                     Editing.SetPivotEditing( bEnable );
                                 } );

        pPivot->setObjectName( "EditPivot" );
        pPivot->setCheckable( true );
        pPivot->setAutoRepeat( false );
        MapAction( pGeometry, tr( "Set Pivot Coordinates..." ), {}, [this]( CMapWindow &Window )
                   {
                       auto &Editing = Window.Map()->Editing;
                       const auto Start = Editing.Pivot();

                       if ( !Start )
                           return;

                       QDialog Dialog( this );
                       Dialog.setWindowTitle( tr( "Selection Pivot" ) );
                       QVBoxLayout Layout( &Dialog );
                       auto pForm = new QFormLayout;
                       Layout.addLayout( pForm );
                       auto pX = GetDecimalField( *pForm, "X", "PivotX", Start->dblX, -1e9, 1e9, 6 );
                       auto pY = GetDecimalField( *pForm, "Y", "PivotY", Start->dblY, -1e9, 1e9, 6 );
                       auto pZ = GetDecimalField( *pForm, "Z", "PivotZ", Start->dblZ, -1e9, 1e9, 6 );
                       AddDialogButtons( Dialog, Layout );

                       if ( Dialog.exec() == QDialog::Accepted )
                       {
                           Editing.SetPivotEditing( true );
                           Editing.SetPivot( Vec3{ pX->value(), pY->value(), pZ->value() } );
                       }
                   } );

        auto pResetPivot = MapAction( pGeometry, tr( "Reset Pivot" ), {}, []( CMapWindow &Window )
                                      {
                                          Window.Map()->Editing.SetPivot( {} );
                                      } );

        pResetPivot->setObjectName( "ResetSelectionPivot" );
        m_pWeldVertices = MapAction( pGeometry, tr( "Weld Vertices" ), QKeySequence( "Ctrl+Alt+W" ), [this]( CMapWindow &Window )
                                     {
                                         if ( !Window.Map()->Editing.WeldSelectedVertices() )
                                             statusBar()->showMessage( tr( "These vertices cannot meet without collapsing a solid." ), 5000 );
                                     } );

        m_pSplitEdges = MapAction( pGeometry, tr( "Split Face" ), QKeySequence( "Ctrl+F" ), [this]( CMapWindow &Window )
                                   {
                                       if ( !Window.Map()->Editing.SplitSelectedFace() )
                                           statusBar()->showMessage( tr( "Select two nonadjacent corners or two opposing edges of one face." ), 5000 );
                                   } );

        m_pScaleVertices = MapAction( pGeometry, "Scale Vertices...", QKeySequence( "Alt+E" ), [this]( CMapWindow &Window )
                                      {
                                          ScaleSelectedVertices( Window );
                                      } );

        m_pTriangulateFace = MapAction( pGeometry, tr( "Triangulate" ), QKeySequence( "Ctrl+Alt+T" ), [this]( CMapWindow &Window )
                                        {
                                            if ( !Window.Map()->Editing.TriangulateFace() )
                                                statusBar()->showMessage( tr( "Select a polygonal brush or corners of the face to triangulate." ), 5000 );
                                        } );

        m_pTriangulateFace->setToolTip( tr( "Draw diagonals within the selected brush faces to create editable triangles." ) );
        m_pSnapVertex = MapAction( pGeometry, tr( "Snap by Vertex" ), QKeySequence( "Ctrl+B" ), []( CMapWindow &Window )
                                   {
                                       Window.Map()->Editing.SnapByVertex( Window.Views()->ActiveState().nGridSize );
                                   } );

        m_pSnapVertex->setToolTip( tr( "Move the selected handles together to snap their active vertex to the grid." ) );

        for ( auto pAction : { m_pWeldVertices, m_pSplitEdges, m_pTriangulateFace, m_pScaleVertices, m_pSnapVertex } )
            pAction->setShortcutVisibleInContextMenu( true );

        for ( auto pAction : { m_pCarve, m_pHollow, m_pSplitEdges, m_pScaleVertices, m_pTriangulateFace, m_pWeldVertices, m_pSnapVertex } )
            pAction->setAutoRepeat( false );
    }

    void CMainWindow::InitializePrimitiveControls( QFormLayout *pForm )
    {
        m_pObjectForm = pForm;

        m_pSphereCountMode = new QComboBox;
        m_pSphereCountMode->setObjectName( "SphereCountMode" );
        m_pSphereCountMode->setAccessibleName( tr( "Sphere detail" ) );
        m_pSphereCountMode->addItem( tr( "Sides" ), int( SphereDetail::Sides ) );
        m_pSphereCountMode->addItem( tr( "Subdivisions" ), int( SphereDetail::Subdivisions ) );
        m_pSphereCountMode->addItem( tr( "Face count" ), int( SphereDetail::FaceCount ) );
        pForm->addRow( m_pSphereCountMode );
        m_pPrimitiveSides = new IntegerField;
        m_pPrimitiveSides->setObjectName( "PrimitiveSides" );
        m_pPrimitiveSides->setRange( 3, 64 );
        pForm->addRow( "Sides", m_pPrimitiveSides );

        m_pReturnToBlock = new QCheckBox( tr( "Return to Block" ) );
        m_pReturnToBlock->setObjectName( "ReturnToBlock" );
        m_pReturnToBlock->setToolTip( tr( "Return to Block after creating a primitive." ) );
        m_pReturnToBlock->setChecked( m_Settings.value( "Options/returnToBlock", false ).toBool() );
        pForm->addRow( m_pReturnToBlock );
        connect( m_pReturnToBlock, &QCheckBox::toggled, this, [this]( bool bChecked )
                 {
                     m_Settings.setValue( "Options/returnToBlock", bChecked );

                     for ( auto pWindow : Windows() )
                         pWindow->Map()->Editing.SetReturnToBlock( bChecked );
                 } );

        connect( m_pObjectCategories, &QComboBox::activated, this, [this]( int iIndex )
                 {
                     if ( auto pActive = CurrentMapWindow(); pActive && pActive->Map()->Tool == ViewTool::Block )
                     {
                         auto &Map = *pActive->Map();
                         Map.Editing.SetBlockShape( iIndex == 1 ? BlockShape::Prefab : BlockShape::Block );
                         UpdateObjectTypes( &Map );
                     }
                 } );
        connect( m_pObjectTypes, &QComboBox::currentIndexChanged, this, [this]( int iIndex )
                 {
                     const auto *pActive = CurrentMapWindow();
                     const auto Shape = m_pObjectTypes->itemData( iIndex );

                     if ( pActive && pActive->Map()->Tool == ViewTool::Block && Shape.isValid() )
                     {
                         auto &Map = *pActive->Map();

                         if ( Map.Editing.GetBlockShape() == BlockShape::Prefab )
                             Map.strSelectedPrefab = m_pObjectTypes->itemText( iIndex );
                         else
                             Map.Editing.SetBlockShape( static_cast<BlockShape>( Shape.toInt() ) );

                         UpdatePrimitiveControls( &Map );
                     }
                 } );
        connect( m_pSphereCountMode, &QComboBox::currentIndexChanged, this, [this]( int iChoice )
                 {
                     if ( auto pActive = CurrentMapWindow(); pActive && pActive->Map()->Tool == ViewTool::Block &&
                                                             pActive->Map()->Editing.GetBlockShape() == BlockShape::Sphere )
                     {
                         pActive->Map()->Editing.SetSphereDetail( static_cast<SphereDetail>( m_pSphereCountMode->itemData( iChoice ).toInt() ) );
                         UpdatePrimitiveControls( pActive->Map().get() );
                     }
                 } );
        connect( m_pPrimitiveSides, &QSpinBox::valueChanged, this, [this]( int nSides )
                 {
                     if ( auto pActive = CurrentMapWindow(); pActive && pActive->Map()->Tool == ViewTool::Block )
                     {
                         auto &Editing = pActive->Map()->Editing;

                         if ( Editing.GetBlockShape() == BlockShape::Sphere && Editing.GetSphereDetail() == SphereDetail::FaceCount )
                             Editing.SetSphereFaceCount( std::size_t( nSides ) );
                         else if ( Editing.GetBlockShape() == BlockShape::Sphere && Editing.GetSphereDetail() == SphereDetail::Sides )
                             Editing.SetSphereSides( std::size_t( nSides ) );
                         else if ( Editing.GetBlockShape() == BlockShape::Sphere )
                             Editing.SetSphereSubdivisions( std::size_t( nSides ) );
                         else
                             Editing.SetPrimitiveSides( std::size_t( nSides ) );
                     }
                 } );
        connect( m_pObjectTypes, &QComboBox::activated, this, [this]
                 {
                     if ( m_pPrimitiveToolbox )
                         m_pPrimitiveToolbox->show();
                 } );
    }

    void CMainWindow::UpdatePrimitiveControls( const OpenMap_t *pMap )
    {
        const bool bBuilding = pMap && pMap->Tool == ViewTool::Block;
        const auto Shape = bBuilding ? pMap->Editing.GetBlockShape() : BlockShape::Block;
        const bool bSphere = Shape == BlockShape::Sphere;
        const auto Detail = bSphere ? pMap->Editing.GetSphereDetail() : SphereDetail::Sides;
        const bool bShowSides = Shape == BlockShape::Cylinder || Shape == BlockShape::Spike || Shape == BlockShape::Rock || bSphere;
        m_pObjectForm->setRowVisible( m_pSphereCountMode, bSphere );

        if ( bSphere )
        {
            const QSignalBlocker Quiet( m_pSphereCountMode );
            m_pSphereCountMode->setCurrentIndex( m_pSphereCountMode->findData( int( Detail ) ) );
        }

        if ( bShowSides )
        {
            const QSignalBlocker Quiet( m_pPrimitiveSides );

            if ( bSphere && Detail == SphereDetail::Sides )
            {
                m_pPrimitiveSides->setRange( 3, 16 );
                m_pPrimitiveSides->setValue( int( pMap->Editing.SphereSides() ) );
            }
            else if ( bSphere && Detail == SphereDetail::FaceCount )
            {
                m_pPrimitiveSides->setRange( 4, int( MAX_EXACT_SPHERE_FACES ) );
                m_pPrimitiveSides->setValue( int( pMap->Editing.SphereFaceCount() ) );
            }
            else
            {
                const int nMinimum = Shape == BlockShape::Rock ? 4 : 3;
                m_pPrimitiveSides->setRange( bSphere ? 1 : nMinimum, bSphere ? 4 : 64 );
                m_pPrimitiveSides->setValue( int( bSphere ? pMap->Editing.SphereSubdivisions() : pMap->Editing.PrimitiveSides() ) );
            }

            const auto strLabel = Shape == BlockShape::Rock ? tr( "Faces" ) : tr( "Sides" );
            static_cast<QLabel *>( m_pObjectForm->labelForField( m_pPrimitiveSides ) )->setText( strLabel );
            m_pPrimitiveSides->setAccessibleName( bSphere ? m_pSphereCountMode->currentText() : strLabel );
        }

        m_pObjectForm->setRowVisible( m_pPrimitiveSides, bShowSides );
        m_pObjectForm->labelForField( m_pPrimitiveSides )->setVisible( bShowSides && !bSphere );
        m_pObjectForm->setRowVisible( m_pReturnToBlock, bBuilding && Shape != BlockShape::Block && Shape != BlockShape::Prefab );
        auto pActive = CurrentMapWindow();
        auto pToolbox = static_cast<CPrimitiveToolbox *>( m_pPrimitiveToolbox.data() );

        if ( pToolbox && pToolbox->Matches( pActive, Shape ) )
            return;

        const auto Position = pToolbox ? std::optional( pToolbox->pos() ) : std::nullopt;

        if ( pToolbox )
        {
            pToolbox->hide();
            pToolbox->deleteLater();
            m_pPrimitiveToolbox.clear();
        }

        if ( pActive && pActive->Map().get() == pMap && ( Shape == BlockShape::Arch || Shape == BlockShape::Torus || ( Shape >= BlockShape::Stairs && Shape <= BlockShape::CurvedRamp ) ) )
        {
            pToolbox = new CPrimitiveToolbox( *pActive, this );
            m_pPrimitiveToolbox = pToolbox;
            pToolbox->adjustSize();
            const QRect Screen = m_pObjectTypes->screen()->availableGeometry();
            auto Initial = Position.value_or( m_pObjectTypes->mapToGlobal( QPoint( -pToolbox->width() - 12, 0 ) ) );
            Initial.setX( std::clamp( Initial.x(), Screen.left(), std::max( Screen.left(), Screen.right() - pToolbox->width() + 1 ) ) );
            Initial.setY( std::clamp( Initial.y(), Screen.top(), std::max( Screen.top(), Screen.bottom() - pToolbox->height() - 28 ) ) );
            pToolbox->move( Initial );
            pToolbox->show();
        }
    }

    void CMainWindow::HollowSelectedBrushes( CMapWindow &Window )
    {
        const auto pMap = Window.Map();
        QInputDialog Input( this );
        Input.setObjectName( "HollowThickness" );
        Input.setWindowTitle( "Hollow" );
        Input.setLabelText( "How thick do you want the walls? Use a negative number to hollow outward." );
        Input.setInputMode( QInputDialog::DoubleInput );
        Input.setDoubleDecimals( 3 );
        Input.setDoubleRange( -DISTANCE_LIMIT, DISTANCE_LIMIT );
        Input.setDoubleValue( 32 );

        if ( auto pSpin = Input.findChild<QDoubleSpinBox *>() )
        {
            if ( auto pEdit = pSpin->findChild<QLineEdit *>() )
            {
                PadEditorValue( *pEdit );
                pSpin->setMinimumSize( pSpin->sizeHint().width() + pEdit->textMargins().left() + pEdit->textMargins().right(),
                                       EditorButtonHeight( *pSpin ) );
            }
        }

        if ( Input.exec() != QDialog::Accepted || Windows( pMap.get() ).isEmpty() )
            return;

        if ( !pMap->Editing.HollowSelection( Input.doubleValue() ) )
            statusBar()->showMessage( "The selected brushes could not be hollowed at that thickness.", 5000 );
    }

    void CMainWindow::ScaleSelectedVertices( CMapWindow &Window )
    {
        if ( m_pVertexScaleDialog && m_pVertexScaleDialog->isVisible() )
        {
            m_pVertexScaleDialog->raise();
            m_pVertexScaleDialog->activateWindow();

            return;
        }

        auto &Editing = Window.Map()->Editing;

        if ( !Editing.BeginVertexScale() )
            return;

        auto pDialog = new CVertexScaleDialog( Editing, this );
        m_pVertexScaleDialog = pDialog;
        pDialog->adjustSize();
        pDialog->show();
        auto pPane = Window.Views()->focusProxy();
        const QRect PaneRect( pPane->mapToGlobal( QPoint{} ), pPane->size() );
        const QRect Screen = pPane->screen()->availableGeometry();
        const QSize Size = pDialog->frameGeometry().size();
        const auto Area = PaneRect.intersected( Screen ).adjusted( 8, 8, -8, -8 );
        pDialog->move( std::max( Screen.left(), Area.right() - Size.width() + 1 ),
                       std::max( Screen.top(), Area.bottom() - Size.height() + 1 ) );
        pDialog->activateWindow();
    }
}
