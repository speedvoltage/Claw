#include "control_sizes.h"
#include "main_window.h"

#include "brush_clipboard.h"
#include "assets/fgd.h"
#include "core/entity_editing.h"
#include "io/recovery_payload.h"
#include "map_views.h"
#include "map_window.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPointer>
#include <QStandardItemModel>
#include <QMimeData>
#include <QPushButton>
#include <QSpinBox>
#include <QStatusBar>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace pble
{
    namespace
    {
        constexpr auto CLIPBOARD_POINT_SIZES = "application/x-projectw-point-bounds+json";

        constexpr auto PARTIAL_NAMES = "/partialTargets";

        ViewState_t TransformView( CMapWindow &Window )
        {
            const auto &Active = Window.Views()->ActiveState();

            ViewState_t View;
            View.ProjectionValue = Active.ProjectionValue;
            View.OrthoWorkplane = Active.OrthoWorkplane;

            if ( Active.ProjectionValue == Projection::Camera )
            {
                // Peter: Keep discrete transforms on the last planar axes, even in a maximized camera.
                const auto pLast = Window.Map()->Editing.LastHoveredOrtho();
                View.ProjectionValue = pLast && pLast->ProjectionValue != Projection::Camera ? pLast->ProjectionValue : Projection::Top;
                View.OrthoWorkplane.reset();
            }

            View.nGridSize = Active.nGridSize;
            View.bSnapEnabled = Active.bSnapEnabled;

            return View;
        }

        QByteArray CopySelectionInfo( OpenMap_t &Map )
        {
            QJsonObject Sizes;

            for ( const auto ID : Map.PointSelection )
            {
                const auto *pEntity = Map.Document.FindEntity( ID );

                if ( !pEntity )
                    continue;

                const auto strName = QString::fromStdString( pEntity->strClassName );
                const auto Origin = EntityOrigin( *pEntity );

                if ( Sizes.contains( strName ) || !Origin )
                    continue;

                const auto Bounds = Map.PointEntityBounds( *pEntity );
                const Vec3 vecMins = Bounds.vecMins - *Origin;
                const Vec3 vecMaxs = Bounds.vecMaxs - *Origin;
                Sizes.insert( strName, QJsonArray{ vecMins.dblX, vecMins.dblY, vecMins.dblZ, vecMaxs.dblX, vecMaxs.dblY, vecMaxs.dblZ } );
            }

            // Peter: Preserve knowledge of partial broadcasts even after switching maps.
            auto Selected = Map.PointSelection;

            for ( auto ID : Map.Editing.GetSelection() )
                if ( const auto Owner = Map.Document.OwnerOf( ID ) )
                    Selected.insert( *Owner );

            QJsonArray Partial;

            for ( const auto &[strName, Recipients] : Map.CurrentEntityTargets().Named )
            {
                if ( Recipients.size() < 2 || !IsLiteralEntityName( strName ) )
                    continue;

                std::size_t nIncluded = 0;

                for ( auto pEntity : Recipients )
                    if ( Selected.contains( pEntity->ID ) )
                        ++nIncluded;

                if ( nIncluded && nIncluded < Recipients.size() )
                    Partial.append( QString::fromStdString( strName ) );
            }

            Sizes.insert( PARTIAL_NAMES, Partial );

            return QJsonDocument( Sizes ).toJson( QJsonDocument::Compact );
        }

        PrefabPointBounds PastePointBounds( const QByteArray &Data, const OpenMap_t &Map, QString &strWarning )
        {
            const auto Sizes = std::size_t( Data.size() ) <= MAX_MAP_FILE_BYTES ? QJsonDocument::fromJson( Data ).object() : QJsonObject{};

            if ( !Sizes.value( PARTIAL_NAMES ).isArray() )
                strWarning = "This clipboard has no record of shared names outside the selection.";
            else if ( const auto Partial = Sizes.value( PARTIAL_NAMES ).toArray(); !Partial.isEmpty() )
                strWarning = QString( "Only some recipients of '%1'%2 were copied." ).arg( Partial.first().toString(), Partial.size() > 1 ? " and other shared names" : "" );

            return [Sizes, &Map]( const MapEntity_t &Entity )
            {
                const auto Values = Sizes.value( QString::fromStdString( Entity.strClassName ) ).toArray();

                if ( Values.size() == 6 && std::ranges::all_of( Values, []( const QJsonValue &Value )
                                                                {
                                                                    return Value.isDouble();
                                                                } ) )
                {
                    const Vec3 vecMins{ Values[0].toDouble(), Values[1].toDouble(), Values[2].toDouble() };
                    const Vec3 vecMaxs{ Values[3].toDouble(), Values[4].toDouble(), Values[5].toDouble() };

                    if ( const auto Origin = EntityOrigin( Entity ); Origin && vecMins.dblX <= vecMaxs.dblX && vecMins.dblY <= vecMaxs.dblY && vecMins.dblZ <= vecMaxs.dblZ )
                        return Bounds_t{ *Origin + vecMins, *Origin + vecMaxs };
                }

                return Map.PointEntityBounds( Entity );
            };
        }

        Vec3 Point( QVector3D vecVector )
        {
            return { vecVector.x(), vecVector.y(), vecVector.z() };
        }

        BrushTransform_t SelectionQuarterTurn( const ViewState_t &View, int iSign, Vec3 vecPivot, Bounds_t Bounds, bool bSnap )
        {
            // Peter: Use the double-precision workplane axes for oblique views.
            auto vecAxis = Cross( Point( View.RightAxis() ), Point( View.UpAxis() ) );

            if ( View.OrthoWorkplane )
            {
                const auto &Frame = *View.OrthoWorkplane;
                vecAxis = Frame.vecZAxis;

                if ( View.ProjectionValue == Projection::Front )
                    vecAxis = Frame.vecXAxis;
                else if ( View.ProjectionValue == Projection::Side )
                    vecAxis = Frame.vecYAxis * -1;
            }

            const auto Axis = Plane_t{ vecAxis, 0 }.Unit();

            if ( !Axis )
                return {};

            const auto vecNormal = Axis->vecNormal;
            const bool bAxial = ( vecNormal.dblX == 0 && vecNormal.dblY == 0 ) ||
                                ( vecNormal.dblY == 0 && vecNormal.dblZ == 0 ) ||
                                ( vecNormal.dblZ == 0 && vecNormal.dblX == 0 );

            if ( bAxial )
                return View.SelectionRotation( vecNormal * ( iSign * 90.0 ), vecPivot, Bounds, bSnap );

            // Peter: Preserve depth along the workplane normal and turn only the in-plane component.
            const auto fnTurn = [vecNormal, iSign]( Vec3 vecDirection )
            {
                return vecNormal * Dot( vecNormal, vecDirection ) + Cross( vecNormal, vecDirection ) * iSign;
            };

            return BrushTransform_t{ fnTurn( { 1, 0, 0 } ), fnTurn( { 0, 1, 0 } ), fnTurn( { 0, 0, 1 } ), {} }.Around( vecPivot );
        }

        QVector3D PasteCenter( const MapViews &Views )
        {
            const auto &Active = Views.ActiveState();

            if ( Active.ProjectionValue != Projection::Camera )
                return Active.vecCenter;

            for ( int iLoopIndex = 0; iLoopIndex < Views.PaneCount(); ++iLoopIndex )
                if ( Views.PaneState( iLoopIndex ).ProjectionValue != Projection::Camera )
                    return Views.PaneState( iLoopIndex ).vecCenter;

            return Active.vecCenter;
        }

        Vec3 VisiblePasteCenter( const MapViews &Views )
        {
            auto vecCenter = Point( PasteCenter( Views ) );
            Vec3 vecCovered;
            const auto fnSample = [&]( const ViewState_t &View )
            {
                if ( View.ProjectionValue == Projection::Camera )
                    return;

                const auto fnAxisCenter = [&]( Vec3 vecAxis, double dblSign )
                {
                    if ( Dot( vecCovered, vecAxis ) != 0 )
                        return;

                    const double dblPixels = Dot( Point( View.vecCenter ), vecAxis ) * View.dblZoom * dblSign;
                    const double dblCoordinate = std::floor( dblPixels + 0.5 ) * dblSign / View.dblZoom;
                    vecCenter = vecCenter + vecAxis * ( dblCoordinate - Dot( vecCenter, vecAxis ) );
                    vecCovered = vecCovered + vecAxis;
                };

                fnAxisCenter( Point( View.RightAxis() ), 1 );
                fnAxisCenter( Point( View.UpAxis() ), -1 );
            };

            fnSample( Views.ActiveState() );

            for ( int iLoopIndex = 0; iLoopIndex < Views.PaneCount(); ++iLoopIndex )
                fnSample( Views.PaneState( iLoopIndex ) );

            return vecCenter;
        }

        void AddButtons( QDialog &Dialog, QVBoxLayout &Layout )
        {
            auto pButtons = new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &Dialog );
            QObject::connect( pButtons, &QDialogButtonBox::accepted, &Dialog, &QDialog::accept );
            QObject::connect( pButtons, &QDialogButtonBox::rejected, &Dialog, &QDialog::reject );
            Layout.addWidget( pButtons );
        }

        QDoubleSpinBox *AxisValue( const QString &strName )
        {
            auto pValue = new DecimalField;
            pValue->setObjectName( strName );
            pValue->setDecimals( 6 );
            pValue->setRange( -1000000000, 1000000000 );

            return pValue;
        }

        void BindClipboardShortcuts( QAction &ActionValue, QKeySequence::StandardKey NativeKey, const char *pszAlternate )
        {
            auto Bindings = QKeySequence::keyBindings( NativeKey );
            const auto Key = QKeySequence( pszAlternate );

            if ( !Bindings.contains( Key ) )
                Bindings.append( Key );

            ActionValue.setShortcuts( Bindings );
        }

        bool PasteOptions( QWidget *pParent, Bounds_t Bounds, Vec3 vecCenter, PasteSettings_t &Settings, const QString &strWarning )
        {
            QDialog Dialog( pParent );
            Dialog.setWindowTitle( "Paste Special" );
            QVBoxLayout Layout( &Dialog );
            auto pForm = new QFormLayout;
            Layout.addLayout( pForm );

            auto pCopies = new IntegerField;
            pCopies->setObjectName( "PasteCopies" );
            pCopies->setRange( 1, 16384 );
            pForm->addRow( "Number of copies", pCopies );

            auto pPlacement = new QComboBox;
            pPlacement->setObjectName( "PastePlacement" );
            pPlacement->addItems( { "Original centre", "Viewport", "World origin", "Selection centre" } );

            if ( !Settings.SelectionCenter )
                static_cast<QStandardItemModel *>( pPlacement->model() )->item( int( PastePlacement::SelectionCenter ) )->setEnabled( false );

            pForm->addRow( "Place at", pPlacement );

            auto pGroup = new QComboBox;
            pGroup->setObjectName( "PasteGrouping" );
            pGroup->addItems( { "No new group", "Group each copy", "Group all copies" } );
            pForm->addRow( "Grouping", pGroup );

            auto pKeep = new QCheckBox( "Keep internal connections" );
            pKeep->setToolTip( "Give each copy its own names. Keep external targets unchanged." );
            pForm->addRow( pKeep );

            auto pWarning = new QLabel( strWarning + " Copied links to shared names will reach only the copied recipients." );
            pWarning->setTextFormat( Qt::PlainText );
            pWarning->setWordWrap( true );
            pWarning->hide();
            Layout.addWidget( pWarning );
            auto pConfirm = new QCheckBox( "Limit shared links to copied recipients" );
            pConfirm->hide();
            Layout.addWidget( pConfirm );

            auto pAxes = new QGridLayout;
            Layout.addLayout( pAxes );
            pAxes->addWidget( new QLabel( "Offset per copy" ), 0, 1 );
            pAxes->addWidget( new QLabel( "Rotation per copy (°)" ), 0, 3 );
            std::array<QDoubleSpinBox *, 3> Offsets{};
            std::array<QDoubleSpinBox *, 3> Angles{};
            const Vec3 vecSize = Bounds.vecMaxs - Bounds.vecMins;
            const std::array Extents{ vecSize.dblX, vecSize.dblY, vecSize.dblZ };

            for ( int iLoopIndex = 0; iLoopIndex < 3; ++iLoopIndex )
            {
                const auto strAxis = QString( QChar( "XYZ"[iLoopIndex] ) );
                pAxes->addWidget( new QLabel( strAxis ), iLoopIndex + 1, 0 );
                Offsets[iLoopIndex] = AxisValue( "PasteOffset" + strAxis );
                Angles[iLoopIndex] = AxisValue( "PasteRotation" + strAxis );

                auto pExtent = new QPushButton( "Use " + strAxis + " extent" );
                pExtent->setAutoDefault( false );
                QObject::connect( pExtent, &QPushButton::clicked, &Dialog, [pValue = Offsets[iLoopIndex], dblDistance = Extents[iLoopIndex]]
                                  {
                                      pValue->setValue( dblDistance );
                                  } );

                pAxes->addWidget( Offsets[iLoopIndex], iLoopIndex + 1, 1 );
                pAxes->addWidget( pExtent, iLoopIndex + 1, 2 );
                pAxes->addWidget( Angles[iLoopIndex], iLoopIndex + 1, 3 );
            }

            auto pDestination = new QLabel;
            pDestination->setObjectName( "FirstDestination" );
            Layout.addWidget( pDestination );
            AddButtons( Dialog, Layout );
            auto pOk = Dialog.findChild<QDialogButtonBox *>()->button( QDialogButtonBox::Ok );

            const auto fnUpdate = [&]
            {
                Settings.iCopies = pCopies->value();
                Settings.Grouping = PasteGrouping( pGroup->currentIndex() );
                Settings.Placement = PastePlacement( pPlacement->currentIndex() );
                Settings.bKeepInternalConnections = pKeep->isChecked();
                Settings.vecOffset = { Offsets[0]->value(), Offsets[1]->value(), Offsets[2]->value() };
                Settings.angRotation = { Angles[0]->value(), Angles[1]->value(), Angles[2]->value() };

                const bool bWarn = Settings.bKeepInternalConnections && !strWarning.isEmpty();
                pWarning->setVisible( bWarn );
                pConfirm->setVisible( bWarn );

                const auto Center = FirstPasteCenter( Bounds, Settings, vecCenter );
                bool bValid = Center && IsFinite( *Center ) && pCopies->hasAcceptableInput();

                for ( int iAxis = 0; iAxis < 3; ++iAxis )
                    bValid = bValid && Offsets[iAxis]->hasAcceptableInput() && Angles[iAxis]->hasAcceptableInput();

                pDestination->setText( bValid ? QString( "First centre   %1, %2, %3" ).arg( Center->dblX, 0, 'g', 14 ).arg( Center->dblY, 0, 'g', 14 ).arg( Center->dblZ, 0, 'g', 14 ) : "Enter valid placement values." );
                pOk->setEnabled( bValid && ( !bWarn || pConfirm->isChecked() ) );
            };

            for ( auto pField : Dialog.findChildren<QAbstractSpinBox *>() )
                QObject::connect( pField->findChild<QLineEdit *>(), &QLineEdit::textChanged, &Dialog, fnUpdate );

            QObject::connect( pGroup, &QComboBox::currentIndexChanged, &Dialog, fnUpdate );
            QObject::connect( pPlacement, &QComboBox::currentIndexChanged, &Dialog, fnUpdate );
            QObject::connect( pKeep, &QCheckBox::toggled, &Dialog, fnUpdate );
            QObject::connect( pConfirm, &QCheckBox::toggled, &Dialog, fnUpdate );
            fnUpdate();

            if ( Dialog.exec() != QDialog::Accepted )
                return false;

            fnUpdate();

            return pOk->isEnabled();
        }
    }

    void CMainWindow::InitializeEditCommands( QMenu *pMenu )
    {
        m_pDisableHistory = MapAction( pMenu, "Disable Undo/Redo", {}, [this]( CMapWindow &W )
                                       {
                                           auto &M = *W.Map();
                                           M.bHistoryDisabled = !M.bHistoryDisabled;
                                           M.Document.SetHistoryLimit( M.bHistoryDisabled ? 0 : m_Options.nHistoryLength );
                                       } );

        pMenu->addSeparator();
        m_pCut = MapAction( pMenu, "Cu&t", {}, [this]( CMapWindow &W )
                            {
                                if ( CopySelection( W ) )
                                    DeleteSelection( W );
                            } );

        m_pCopy = MapAction( pMenu, "&Copy", {}, [this]( CMapWindow &W )
                             {
                                 CopySelection( W );
                             } );

        m_pPaste = MapAction( pMenu, "&Paste", {}, [this]( CMapWindow &W )
                              {
                                  PasteSelection( W, false );
                              } );

        BindClipboardShortcuts( *m_pCut, QKeySequence::Cut, "Shift+Delete" );
        BindClipboardShortcuts( *m_pCopy, QKeySequence::Copy, "Ctrl+Insert" );
        BindClipboardShortcuts( *m_pPaste, QKeySequence::Paste, "Shift+Insert" );
        m_pPasteSpecial = MapAction( pMenu, "Paste Special...", {}, [this]( CMapWindow &W )
                                     {
                                         PasteSelection( W, true );
                                     } );

        m_pRemove = MapAction( pMenu, "&Delete", QKeySequence( Qt::Key_Delete ), [this]( CMapWindow &W )
                               {
                                   DeleteSelection( W );
                               } );

        m_SelectionActions.append( { m_pCut, m_pCopy, m_pRemove } );
        pMenu->addSeparator();
        const auto fnSelectVisible = [this]( CMapWindow &Window, bool bInvert )
        {
            auto &Map = *Window.Map();
            std::set<ObjectID_t> Brushes;
            std::set<EntityId> Points;

            for ( const auto &[ID, Brush] : Map.Document.Brushes() )
                if ( !Map.Hidden.contains( ID ) && ( !bInvert || !Map.Editing.GetSelection().contains( ID ) ) )
                    Brushes.insert( ID );

            for ( const auto &[ID, pEntity] : Map.Document.Entities() )
            {
                if ( !pEntity->IsPoint() || Map.HiddenPoints.contains( ID ) || !Map.Annotations.ShowsPoint( *pEntity ) )
                    continue;

                if ( !bInvert || !Map.PointSelection.contains( ID ) )
                    Points.insert( ID );
            }

            SetMapSelection( Map, std::move( Brushes ), std::move( Points ) );
        };

        MapAction( pMenu, "Select All", {}, [fnSelectVisible]( CMapWindow &Window )
                   {
                       fnSelectVisible( Window, false );
                   } );
        m_pInvertVisible = MapAction( pMenu, tr( "Invert Visible Selection" ), {}, [fnSelectVisible]( CMapWindow &Window )
                                      {
                                          fnSelectVisible( Window, true );
                                      } );
    }

    void CMainWindow::InitializeTransformCommands( QMenu *pMenu )
    {
        m_pTextureLock = MapAction( pMenu, "Texture Lock", QKeySequence( "Shift+L" ), [this]( CMapWindow & )
                                    {
                                        m_Options.Views.bTextureLock = m_pTextureLock->isChecked();
                                        m_Options.Save( m_Settings );
                                        SetPreferences();
                                    } );

        m_pTextureLock->setCheckable( true );
        pMenu->addSeparator();
        m_pSnapToGrid = MapAction( pMenu, "Snap Selected to Grid", QKeySequence( "Ctrl+B" ), [this]( CMapWindow &W )
                                   {
                                       auto &Map = *W.Map();
                                       const auto Bounds = TransformSelectionBounds( Map );

                                       if ( !Bounds )
                                           return;

                                       const auto iGrid = W.Views()->ActiveState().nGridSize;
                                       const auto fnSnap = [iGrid]( double dblV )
                                       {
                                           return std::round( dblV / iGrid ) * iGrid;
                                       };

                                       const auto vecMins = Bounds->vecMins;
                                       Map.Editing.TransformSelection( BrushTransform_t::Translation( Vec3{ fnSnap( vecMins.dblX ), fnSnap( vecMins.dblY ), fnSnap( vecMins.dblZ ) } - vecMins ) );
                                   } );

        m_pSnapIndividually = MapAction( pMenu, tr( "Snap Individually" ), {}, [this]( CMapWindow &Window )
                                         {
                                             SnapIndividually( Window );
                                         } );

        m_pTransform = MapAction( pMenu, "Transform...", QKeySequence( "Ctrl+M" ), [this]( CMapWindow &W )
                                  {
                                      NumericTransform( W );
                                  } );

        auto pAlign = pMenu->addMenu( "Align Objects" );
        auto fnAddAlign = [this, pAlign]( const char *pszName, const char *pszIcon, bool bHorizontal, bool bMaximum )
        {
            auto pAction = MapAction( pAlign, pszName, {}, [this, bHorizontal, bMaximum]( CMapWindow &W )
                                      {
                                          AlignSelection( W, bHorizontal, bMaximum );
                                      } );
            SetToolbarIcon( pAction, pszIcon );
            m_AlignmentActions.append( pAction );
        };

        fnAddAlign( "Left", "align-left", true, false );
        fnAddAlign( "Right", "align-right", true, true );
        fnAddAlign( "Top", "align-top", false, true );
        fnAddAlign( "Bottom", "align-bottom", false, false );

        auto pFlips = pMenu->addMenu( "Flip Objects" );
        auto fnFlip = [this]( CMapWindow &W, bool bHorizontal )
        {
            auto &Editing = W.Map()->Editing;
            const auto View = TransformView( W );
            const auto Bounds = TransformSelectionBounds( *W.Map() );

            if ( !Bounds )
                return;

            const auto vecAxis = Point( bHorizontal ? View.RightAxis() : View.UpAxis() );
            const Vec3 vecFactors = Vec3{ 1, 1, 1 } - vecAxis * 2;
            Editing.TransformSelection( BrushTransform_t::Scaling( vecFactors, Editing.CustomPivot().value_or( ( Bounds->vecMins + Bounds->vecMaxs ) * 0.5 ) ) );
        };

        auto pHorizontal = MapAction( pFlips, "Flip Horizontally", QKeySequence( "Ctrl+L" ),
                                      [fnFlip]( CMapWindow &W )
                                      {
                                          fnFlip( W, true );
                                      } );
        auto pVertical = MapAction( pFlips, "Flip Vertically", QKeySequence( "Ctrl+I" ),
                                    [fnFlip]( CMapWindow &W )
                                    {
                                        fnFlip( W, false );
                                    } );
        SetToolbarIcon( pHorizontal, "flip-h" );
        SetToolbarIcon( pVertical, "flip-v" );
        m_PlanarActions.append( { pHorizontal, pVertical } );

        for ( int iSign : { 1, -1 } )
        {
            auto pRotate = MapAction( pMenu, iSign > 0 ? "Rotate 90 degrees counterclockwise" : "Rotate 90 degrees clockwise", iSign > 0 ? QKeySequence{} : QKeySequence( "Ctrl+Shift+R" ), [this, iSign]( CMapWindow &Window )
                                      {
                                          auto &Editing = Window.Map()->Editing;
                                          const auto View = TransformView( Window );
                                          const auto Bounds = TransformSelectionBounds( *Window.Map() );

                                          if ( !Bounds )
                                              return;

                                          const auto vecPivot = Editing.CustomPivot().value_or( ( Bounds->vecMins + Bounds->vecMaxs ) * 0.5 );
                                          Editing.TransformSelection( SelectionQuarterTurn( View, iSign, vecPivot, *Bounds, !Editing.CustomPivot() ), false, true, HandleMode::Rotate );
                                      } );
            SetToolbarIcon( pRotate, iSign > 0 ? "rotate-ccw" : "rotate-cw" );
            m_PlanarActions.append( pRotate );
        }
    }

    bool CMainWindow::CopySelection( CMapWindow &Window )
    {
        auto &M = *Window.Map();
        const auto &Brushes = M.Editing.GetSelection();
        const bool bWorldBrushesOnly = M.PointSelection.empty() &&
                                       std::ranges::none_of( Brushes, [&]( ObjectID_t ID )
                                                             {
                                                                 return M.Document.OwnerOf( ID ).has_value();
                                                             } );
        const auto BrushBytes = bWorldBrushesOnly ? EncodeBrushes( M.Document, Brushes ) : std::nullopt;
        auto SelectionValue = CapturePrefab( M.Document, Brushes, M.PointSelection );

        if ( !PrefabBounds( SelectionValue ) )
            return false;

        const auto Encoded = WriteRecoveryPayload( SelectionValue );

        if ( const auto *pError = std::get_if<MapFileError_t>( &Encoded ) )
        {
            statusBar()->showMessage( QString::fromStdString( pError->strMessage ), 5000 );

            return false;
        }

        const auto ObjectBytes = QByteArray::fromStdString( std::get<std::string>( Encoded ) );
        const auto SelectionInfo = bWorldBrushesOnly ? QByteArray{} : CopySelectionInfo( M );
        QByteArray PrefabBytes;

        if ( !bWorldBrushesOnly || std::ranges::any_of( Brushes, [&]( ObjectID_t ID )
                                                        {
                                                            return M.Document.GroupOf( ID ).has_value();
                                                        } ) )
        {
            auto Prefab = WritePrefabLibrary( { { { "Selection", {}, std::move( SelectionValue ) } } } );

            if ( const auto *pBytes = std::get_if<std::string>( &Prefab ) )
                PrefabBytes = QByteArray::fromStdString( *pBytes );
        }

        auto pMime = new QMimeData;

        if ( BrushBytes )
            pMime->setData( BRUSH_CLIPBOARD_FORMAT, *BrushBytes );

        pMime->setData( MAP_SELECTION_CLIPBOARD_FORMAT, ObjectBytes );

        if ( !PrefabBytes.isEmpty() )
            pMime->setData( OBJECT_CLIPBOARD_FORMAT, PrefabBytes );

        if ( !SelectionInfo.isEmpty() )
            pMime->setData( CLIPBOARD_POINT_SIZES, SelectionInfo );

        QApplication::clipboard()->setMimeData( pMime );
        const auto *pInstalled = QApplication::clipboard()->mimeData();

        return pInstalled && ( !BrushBytes || pInstalled->data( BRUSH_CLIPBOARD_FORMAT ) == *BrushBytes ) &&
               ( PrefabBytes.isEmpty() || pInstalled->data( OBJECT_CLIPBOARD_FORMAT ) == PrefabBytes ) &&
               pInstalled->data( MAP_SELECTION_CLIPBOARD_FORMAT ) == ObjectBytes;
    }

    void CMainWindow::DeleteSelection( CMapWindow &Window )
    {
        auto &M = *Window.Map();
        const auto &SelectedBrushes = M.Editing.GetSelection();
        const std::vector<ObjectID_t> Brushes( SelectedBrushes.begin(), SelectedBrushes.end() );
        const std::vector<EntityId> Points( M.PointSelection.begin(), M.PointSelection.end() );

        if ( auto ResultValue = RemoveMapObjects( M.Document, Brushes, Points ) )
            RefreshDocument( M.Document, *ResultValue );
    }

    void CMainWindow::PasteSelection( CMapWindow &Window, bool bSpecial )
    {
        const auto pMap = Window.Map();
        auto &M = *pMap;
        const auto *pMime = QApplication::clipboard()->mimeData();

        if ( !pMime )
            return;

        const bool bNative = pMime->hasFormat( MAP_SELECTION_CLIPBOARD_FORMAT );
        const bool bObjects = bNative || ( pMime->hasFormat( OBJECT_CLIPBOARD_FORMAT ) && ( bSpecial || !pMime->hasFormat( BRUSH_CLIPBOARD_FORMAT ) ) );
        const auto pszFormat = bNative ? MAP_SELECTION_CLIPBOARD_FORMAT : bObjects ? OBJECT_CLIPBOARD_FORMAT
                                                                                   : BRUSH_CLIPBOARD_FORMAT;

        if ( !pMime->hasFormat( pszFormat ) )
            return;

        const auto BytesValue = pMime->data( pszFormat );
        const auto SelectionInfo = bSpecial && bObjects ? pMime->data( CLIPBOARD_POINT_SIZES ) : QByteArray{};
        const auto vecCenter = bSpecial ? VisiblePasteCenter( *Window.Views() ) : Point( PasteCenter( *Window.Views() ) );
        PasteSettings_t Settings;
        QString strWarning;
        const auto fnOptions = [&]( const Bounds_t &Bounds )
        {
            const auto Revision = M.Document.Version();
            const auto Brushes = M.Editing.GetSelection();
            const auto Points = M.PointSelection;
            const auto pCatalog = M.pClassCatalog;
            QPointer<CMapWindow> pGuard( &Window );

            if ( const auto Selection = TransformSelectionBounds( M ) )
                Settings.SelectionCenter = ( Selection->vecMins + Selection->vecMaxs ) * 0.5;

            if ( !PasteOptions( this, Bounds, vecCenter, Settings, strWarning ) )
                return false;

            const auto pCurrent = QApplication::clipboard()->mimeData();
            const bool bClipboardChanged = !pCurrent || pCurrent->data( pszFormat ) != BytesValue ||
                                           ( bObjects && pCurrent->data( CLIPBOARD_POINT_SIZES ) != SelectionInfo );

            if ( bClipboardChanged || !pGuard || ActiveViews() != pGuard->Views() || pGuard->Map() != pMap || Revision != M.Document.Version() ||
                 Brushes != M.Editing.GetSelection() || Points != M.PointSelection || pCatalog != M.pClassCatalog )
            {
                statusBar()->showMessage( "The map, selection or clipboard changed. Open Paste Special again.", 5000 );
                return false;
            }

            Settings.fnSchema = [&M]( const MapEntity_t &Entity, std::string_view strKey )
            {
                return M.FGDLinkRole( Entity, strKey );
            };
            Settings.fnManagerKey = [pDefinition = pCatalog ? pCatalog->Find( "multi_manager" ) : nullptr]( const MapEntity_t &Entity, std::string_view strKey )
            {
                return ManagerTargetName( Entity, strKey, pDefinition );
            };

            return true;
        };

        if ( bObjects )
        {
            const std::string_view strInput( BytesValue.constData(), std::size_t( BytesValue.size() ) );
            MapFile_t SourceValue;

            if ( bNative )
            {
                auto Decoded = ReadRecoveryPayload( strInput );

                if ( const auto *pError = std::get_if<MapFileError_t>( &Decoded ) )
                {
                    statusBar()->showMessage( QString::fromStdString( pError->strMessage ), 5000 );

                    return;
                }

                SourceValue = std::get<MapFile_t>( std::move( Decoded ) );
            }
            else
            {
                auto Decoded = ReadPrefabLibrary( strInput );
                auto pObjects = std::get_if<PrefabLibrary_t>( &Decoded );

                if ( !pObjects || pObjects->Entries.size() != 1 )
                {
                    statusBar()->showMessage( "The clipboard contains invalid map objects.", 5000 );

                    return;
                }

                SourceValue = std::move( pObjects->Entries.front().Map );
            }

            PrefabPointBounds fnPointBounds;

            if ( bSpecial )
            {
                fnPointBounds = PastePointBounds( SelectionInfo, M, strWarning );

                if ( !strWarning.isEmpty() && VisitMapEntities( SourceValue.Objects, []( const MapEntity_t & )
                                                                {
                                                                    return false;
                                                                } ) )
                    strWarning.clear();
            }

            const auto Bounds = PrefabBounds( SourceValue, fnPointBounds );

            if ( !Bounds )
                return;

            if ( bSpecial && !fnOptions( *Bounds ) )
                return;

            if ( std::size_t( BytesValue.size() ) > MAX_MAP_FILE_BYTES / std::size_t( Settings.iCopies ) )
            {
                statusBar()->showMessage( "The requested clipboard copies exceed the map size limit.", 5000 );

                return;
            }

            const auto ResultValue = bSpecial
                                         ? PastePrefabCopies( M.Document, std::move( SourceValue ), Settings, vecCenter, fnPointBounds )
                                         : InsertPrefab( M.Document, std::move( SourceValue ), BrushTransform_t::Translation( vecCenter - ( Bounds->vecMins + Bounds->vecMaxs ) * 0.5 ),
                                                         m_Options.Views.bTextureLock, false );

            if ( !ResultValue )
            {
                statusBar()->showMessage( Settings.bKeepInternalConnections
                                              ? "Paste failed. Check map limits, name lengths and multi_manager keys or delays."
                                              : "The clipboard objects could not be attached to this map.",
                                          8000 );

                return;
            }

            RefreshDocument( M.Document, *ResultValue );
            std::set<ObjectID_t> Solids;
            std::set<EntityId> Points;

            for ( const auto &Change : ResultValue->Changes )
                if ( !Change.BeforeBounds && Change.AfterBounds )
                    Solids.insert( Change.ID );

            for ( const auto ID : ResultValue->AddedEntities )
                if ( M.Document.FindEntity( ID )->IsPoint() )
                    Points.insert( ID );

            SetMapSelection( M, std::move( Solids ), std::move( Points ) );

            return;
        }

        const auto SourceValue = DecodeBrushes( BytesValue );

        if ( !SourceValue )
        {
            statusBar()->showMessage( "The clipboard contains invalid brush data.", 5000 );

            return;
        }

        if ( bSpecial && !fnOptions( SourceValue->Bounds ) )
            return;

        const auto ResultValue = bSpecial ? PasteSpecialBrushes( M.Document, *SourceValue, Settings, vecCenter )
                                          : PasteBrushesAtCenter( M.Document, *SourceValue, vecCenter, m_Options.Views.bTextureLock );

        if ( !ResultValue )
        {
            statusBar()->showMessage( "Could not paste this brush selection with the requested transforms or copy count.", 5000 );

            return;
        }

        RefreshDocument( M.Document, *ResultValue );
        std::set<ObjectID_t> Added;

        for ( const auto &Change : ResultValue->Changes )
            Added.insert( Change.ID );

        SetMapSelection( M, std::move( Added ), {} );
    }

    void CMainWindow::NumericTransform( CMapWindow &Window )
    {
        const auto pMap = Window.Map();
        auto &Editing = pMap->Editing;
        const auto Bounds = TransformSelectionBounds( *pMap );

        if ( !Bounds )
            return;

        const auto Brushes = Editing.GetSelection();
        const auto Points = pMap->PointSelection;
        const auto Revision = pMap->Document.Version();
        const auto vecPivot = Editing.Pivot().value_or( TransformSelectionPivot( *pMap, *Bounds ) );
        QDialog Dialog( this );
        Dialog.setWindowTitle( "Transform" );
        QVBoxLayout Layout( &Dialog );
        auto pForm = new QFormLayout;
        Layout.addLayout( pForm );

        auto pMode = new QComboBox;
        pMode->setObjectName( "TransformMode" );
        pMode->addItems( { "Move", "Rotate", "Scale" } );
        pForm->addRow( "Transformation", pMode );
        std::array<QDoubleSpinBox *, 3> Values{};

        for ( int iLoopIndex = 0; iLoopIndex < 3; ++iLoopIndex )
        {
            const auto strAxis = QString( QChar( "XYZ"[iLoopIndex] ) );
            Values[iLoopIndex] = AxisValue( "Transform" + strAxis );
            pForm->addRow( strAxis, Values[iLoopIndex] );
        }

        connect( pMode, &QComboBox::currentIndexChanged, &Dialog, [Values]( int iIndex )
                 {
                     for ( auto pValue : Values )
                         pValue->setValue( iIndex == 2 ? 1 : 0 );
                 } );

        AddButtons( Dialog, Layout );

        if ( Dialog.exec() != QDialog::Accepted || Windows( pMap.get() ).isEmpty() ||
             Brushes != Editing.GetSelection() || Points != pMap->PointSelection || Revision != pMap->Document.Version() )
            return;

        const auto iOperation = pMode->currentIndex();
        Vec3 vecV{ Values[0]->value(), Values[1]->value(), Values[2]->value() };

        if ( iOperation == 2 )
        {
            vecV.dblX = vecV.dblX == 0 ? 1 : vecV.dblX;
            vecV.dblY = vecV.dblY == 0 ? 1 : vecV.dblY;
            vecV.dblZ = vecV.dblZ == 0 ? 1 : vecV.dblZ;
        }

        const auto Transform = iOperation == 0   ? BrushTransform_t::Translation( vecV )
                               : iOperation == 1 ? Window.Views()->ActiveState().SelectionRotation( vecV, vecPivot, *Bounds, !Brushes.empty() && !Editing.CustomPivot() )
                                                 : BrushTransform_t::Scaling( vecV, vecPivot );

        if ( Transform == BrushTransform_t{} )
            return;

        if ( Brushes.empty() && std::ranges::all_of( Points, [&]( EntityId ID )
                                                     {
                                                         const auto *pEntity = pMap->Document.FindEntity( ID );
                                                         const auto Origin = pEntity ? EntityOrigin( *pEntity ) : std::nullopt;

                                                         return Origin && ( ( iOperation != 0 && *Origin == vecPivot ) || Transform.Apply( *Origin ) == *Origin );
                                                     } ) )
            return;

        if ( !Editing.TransformSelection( Transform ) )
            statusBar()->showMessage( "The requested transform could not be applied.", 5000 );
    }

    void CMainWindow::AlignSelection( CMapWindow &Window, bool bHorizontal, bool bMaximum )
    {
        auto &M = *Window.Map();
        const auto View = TransformView( Window );
        const auto Bounds = TransformSelectionBounds( *Window.Map() );

        if ( !Bounds )
            return;

        const auto vecAxis = Point( bHorizontal ? View.RightAxis() : View.UpAxis() );
        const double dblTarget = Dot( bMaximum ? Bounds->vecMaxs : Bounds->vecMins, vecAxis );
        auto Edit = M.Document.BeginEdit();
        std::map<ObjectID_t, BrushTransform_t> BrushTransforms;

        for ( auto ID : M.Editing.GetSelection() )
        {
            const auto &Brush = *M.Document.FindBrush( ID );
            const auto &B = Brush.Bounds();
            const double dblDelta = dblTarget - Dot( bMaximum ? B.vecMaxs : B.vecMins, vecAxis );

            if ( !dblDelta )
                continue;

            const auto Transform = BrushTransform_t::Translation( vecAxis * dblDelta );
            auto Moved = Brush.Transformed( Transform, m_Options.Views.bTextureLock );

            if ( !Moved )
                return;

            Edit.Replace( ID, std::move( *Moved ) );

            if ( M.Document.OwnerOf( ID ) )
                BrushTransforms.emplace( ID, Transform );
        }

        std::map<EntityId, MapEntity_t> Entities;

        for ( auto ID : M.PointSelection )
        {
            const auto pEntity = M.Document.FindEntity( ID );
            const auto Origin = pEntity ? EntityOrigin( *pEntity ) : std::nullopt;

            if ( !Origin || !pEntity->IsPoint() )
                return;

            const auto Box = M.PointEntityBounds( *pEntity );
            const double dblDelta = dblTarget - Dot( bMaximum ? Box.vecMaxs : Box.vecMins, vecAxis );

            if ( dblDelta && !SetEntityOrigin( Entities.emplace( ID, *pEntity ).first->second, *Origin + vecAxis * dblDelta ) )
                return;
        }

        if ( !StageEntityTransforms( M.Document, Edit, BrushTransforms, std::move( Entities ) ) )
            return;

        if ( const auto ResultValue = M.Document.Commit( Edit ) )
            RefreshDocument( M.Document, *ResultValue );
    }

    void CMainWindow::ApplyCurrentTexture( CMapWindow &Window )
    {
        auto &M = *Window.Map();
        const auto strName = M.strCurrentTexture.toStdString();

        if ( strName.empty() )
            return;

        auto Edit = M.Document.BeginEdit();

        for ( auto ID : M.Editing.GetSelection() )
        {
            const auto &Original = *M.Document.FindBrush( ID );
            const auto &Faces = Original.Faces();

            if ( std::ranges::all_of( Faces, [&]( const BrushFace_t &Face )
                                      {
                                          return Face.Texture.strName == strName;
                                      } ) )
                continue;

            auto Brush = Original.WithTextureName( strName );

            if ( !Brush )
            {
                statusBar()->showMessage( "The current texture name could not be applied.", 5000 );

                return;
            }

            Edit.Replace( ID, std::move( *Brush ) );
        }

        if ( const auto ResultValue = M.Document.Commit( Edit ) )
            RefreshDocument( M.Document, *ResultValue );
    }
}
