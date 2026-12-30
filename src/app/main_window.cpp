#include "application_identity.h"
#include "brush_repair.h"
#include "claw_build.h"
#include "keyboard_shortcuts.h"
#include "control_sizes.h"
#include "main_window.h"
#include "diagnostics.h"
#include "object_properties.h"
#include "sidebar_layout.h"
#include "platform/mdi_control_style.h"
#include "platform/diagnostics.h"

#include "brush_clipboard.h"
#include "map_views.h"
#include "terrain_edit.h"
#include "script_preview.h"
#include "core/entity_editing.h"
#include "core/map_organization.h"
#include "texture_library.h"
#include "skybox_preview.h"
#include "map_window.h"
#include "io/map_document.h"
#include "io/cordon.h"
#include "../render/vulkan_setup.h"

#include <QActionGroup>
#include <QApplication>
#include <QClipboard>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDir>
#include <QDialog>
#include <QDialogButtonBox>
#include <QGroupBox>
#include <QSpinBox>
#include <QDockWidget>
#include <QEnterEvent>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QFontInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QIconEngine>
#include <QKeyEvent>
#include <QLabel>
#include <QListWidget>
#include <QMdiArea>
#include <QMenuBar>
#include <QMouseEvent>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QLineEdit>
#include <QHeaderView>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRhiWidget>
#include <QScopedValueRollback>
#include <QScreen>
#include <QStyle>
#include <QSet>
#include <QSignalBlocker>
#include <QSlider>
#include <QStatusBar>
#include <QTabBar>
#include <QTabWidget>
#include <QTreeWidget>
#include <QDesktopServices>
#include <QUrl>
#include <QTextBlock>
#include <QTextCursor>
#include <QScrollBar>
#include <QToolBar>
#include <QToolButton>
#include <QToolTip>
#include <QVBoxLayout>
#include <QWindow>

#include <algorithm>
#include <set>

static void RegisterWindowResources()
{
    static const bool bLoaded = []
    {
        Q_INIT_RESOURCE( toolbar_icons );
        Q_INIT_RESOURCE( about_claw );

        return true;
    }();
    Q_UNUSED( bLoaded );
}

namespace claw
{

namespace
{

constexpr int CLASSIC_SIDEBAR_WIDTH = 152;
constexpr int DOCK_STATE_VERSION = 2;

class CEditorNavigationKeys final : public QObject
{
public:
    explicit CEditorNavigationKeys( CMainWindow &Editor )
        : QObject( &Editor ), m_Editor( Editor )
    {
        qApp->installEventFilter( this );
    }

protected:
    bool eventFilter( QObject *pReceiver, QEvent *pEvent ) override
    {
        if ( pEvent->type() == QEvent::Enter )
        {
            auto pWidget = qobject_cast<QWidget *>( pReceiver );

            if ( IsPropertyWindow( pWidget, &m_Editor ) && QApplication::applicationState() == Qt::ApplicationActive &&
                 !QApplication::activeModalWidget() && !QApplication::activePopupWidget() && QApplication::mouseButtons() == Qt::NoButton )
            {
                const auto pActive = QApplication::activeWindow();

                if ( pActive == &m_Editor || ( pActive != pWidget && IsPropertyWindow( pActive, &m_Editor ) ) )
                    pWidget->activateWindow();
            }

            return false;
        }

        if ( pEvent->type() != QEvent::ShortcutOverride && pEvent->type() != QEvent::KeyPress && pEvent->type() != QEvent::KeyRelease )
            return false;

        auto pKey = static_cast<QKeyEvent *>( pEvent );

        const bool bPrevious = ShortcutMatches( "window.previous", *pKey );
        const bool bNext = ShortcutMatches( "window.next", *pKey );

        if ( pEvent->type() != QEvent::KeyRelease && ( pKey->key() == Qt::Key_Tab || pKey->key() == Qt::Key_Backtab ) &&
             ( bPrevious || bNext ) &&
             !QApplication::activePopupWidget() && !QApplication::activeModalWidget() )
        {
            const auto pWidget = qobject_cast<QWidget *>( pReceiver );

            if ( pWidget && pWidget->window() == &m_Editor )
            {
                if ( pEvent->type() == QEvent::KeyPress )
                    m_Editor.CycleMap( bPrevious ? -1 : 1 );

                pEvent->accept();

                return true;
            }
        }

        if ( pEvent->type() != QEvent::KeyRelease && !ShortcutMatches( "camera.turnLeft", *pKey ) && !ShortcutMatches( "camera.turnRight", *pKey ) &&
             !ShortcutMatches( "camera.up", *pKey ) && !ShortcutMatches( "camera.down", *pKey ) )
            return false;

        auto pFocus = QApplication::focusWidget();

        if ( !pFocus || pFocus != pReceiver || QApplication::activeModalWidget() ||
             QApplication::activePopupWidget() || QApplication::applicationState() != Qt::ApplicationActive )
            return false;

        if ( pFocus->window() != &m_Editor )
        {
            const auto *pDock = qobject_cast<QDockWidget *>( pFocus->window() );

            if ( !pDock || pDock->parentWidget() != &m_Editor )
                return false;
        }

        if ( pFocus->testAttribute( Qt::WA_InputMethodEnabled ) || qobject_cast<QComboBox *>( pFocus ) )
            return false;

        auto pViews = m_Editor.ActiveViews();

        return pViews && pViews->HandleCameraMovement( pKey );
    }

private:
    CMainWindow &m_Editor;
};

class CVISGroupTabs final : public QTabWidget
{
public:
    QSize sizeHint() const override
    {
        auto Size = QTabWidget::sizeHint();
        const int nRows = 6 * fontMetrics().lineSpacing() + 2 * style()->pixelMetric( QStyle::PM_DefaultFrameWidth );
        Size.setHeight( std::min( Size.height(), tabBar()->sizeHint().height() + nRows ) );

        return Size;
    }
};

class CToolbarIconEngine final : public QIconEngine
{
public:
    explicit CToolbarIconEngine( const QPixmap &Pixels )
        : m_Source( Pixels ), m_SourceSize( Pixels.size() )
    {
    }

    QIconEngine *clone() const override
    {
        return new CToolbarIconEngine( *this );
    }

    QPixmap scaledPixmap( const QSize &Size, QIcon::Mode Mode, QIcon::State State, qreal dblScale ) override
    {
        const auto PixelSize = Size * dblScale;

        // Peter: Let Qt filter larger artwork when shrinking it. Keep pixel art sharp when enlarging it.
        if ( PixelSize.width() < m_SourceSize.width() || PixelSize.height() < m_SourceSize.height() )
            return m_Source.pixmap( Size, dblScale, Mode, State );

        auto Pixmap = m_Source.pixmap( m_SourceSize, 1.0, Mode, State );
        Pixmap = Pixmap.scaled( PixelSize, Qt::KeepAspectRatio, Qt::FastTransformation );
        Pixmap.setDevicePixelRatio( dblScale );

        return Pixmap;
    }

    void paint( QPainter *pPainter, const QRect &Rect, QIcon::Mode Mode, QIcon::State State ) override
    {
        pPainter->drawPixmap( Rect.topLeft(), scaledPixmap( Rect.size(), Mode, State, pPainter->device()->devicePixelRatioF() ) );
    }

private:
    QIcon m_Source;
    QSize m_SourceSize;
};

QIcon VisibilityIcon( int iIndex, bool bDark )
{
    QPixmap Icon( 16, 16 );
    Icon.fill( Qt::transparent );
    QPainter Painter( &Icon );
    const QColor EdgeValue = iIndex == 0 || iIndex == 2 ? QColor( 208, 45, 10 )
                             : iIndex == 1 && bDark     ? QColor( 212, 223, 231 )
                                                        : QColor( 30, 40, 48 );
    Painter.setPen( QPen( EdgeValue, 1, Qt::SolidLine ) );
    Painter.drawPolyline( QPolygon{ QPoint( 1, 5 ), QPoint( 5, 2 ), QPoint( 14, 2 ), QPoint( 14, 10 ), QPoint( 10, 13 ) } );
    Painter.drawLine( 10, 5, 14, 2 );

    QPen Dashed( EdgeValue, 1, Qt::CustomDashLine, Qt::FlatCap );
    Dashed.setDashPattern( { 3, 1 } );
    Painter.setPen( Dashed );
    Painter.drawRect( 1, 5, 9, 8 );

    if ( iIndex == 2 || iIndex == 3 )
    {
        Painter.setPen( QColor( 0, 97, 90 ) );
        Painter.setBrush( QColor( 114, 215, 191 ) );
        Painter.drawRect( 4, 7, 4, 4 );
    }
    else if ( iIndex == 4 )
    {
        Painter.setPen( QColor( 27, 119, 41 ) );
        Painter.setBrush( QColor( 143, 226, 116 ) );
        Painter.drawEllipse( 1, 8, 10, 6 );
        Painter.setBrush( Qt::black );
        Painter.drawEllipse( 5, 9, 2, 3 );
    }

    return QIcon( Icon );
}

void SetArchStretch( BrushEditing &Editing, bool bEnabled )
{
    auto Parameters = Editing.ArchParameters();

    if ( Parameters.bStretchToBounds != bEnabled )
    {
        Parameters.bStretchToBounds = bEnabled;
        Editing.SetArchParameters( Parameters );
    }
}

void ShowAboutDialog( QWidget &Parent )
{
    QDialog Dialog( &Parent );
    Dialog.setWindowTitle( QObject::tr( "About Claw" ) );
    ApplyDialogStyle( Dialog );

    QVBoxLayout Layout( &Dialog );
    Layout.setContentsMargins( 0, 0, 0, 0 );
    Layout.setSpacing( 0 );
    Layout.setSizeConstraint( QLayout::SetFixedSize );

    const QPixmap Artwork( ":/claw/about.png" );
    const int nWidth = std::min( 544, Parent.screen()->availableGeometry().width() - 40 );
    QLabel Banner;
    Banner.setObjectName( "AboutArtwork" );
    Banner.setPixmap( Artwork );
    Banner.setScaledContents( true );
    Banner.setFixedSize( Artwork.size().scaled( nWidth, nWidth, Qt::KeepAspectRatio ) );
    Layout.addWidget( &Banner );

    auto pDetails = new QVBoxLayout;
    pDetails->setContentsMargins( 20, 0, 20, 16 );
    pDetails->setSpacing( 6 );
    Layout.addLayout( pDetails );

    QLabel Version( QObject::tr( "Version %1 (Build %2, Revision %3)" ).arg( CLAW_VERSION, CLAW_BUILD_NUMBER, CLAW_REVISION ) + QStringLiteral( CLAW_BUILD_SUFFIX ) );
    QLabel Credit( QObject::tr( "Claw is developed by Peter Brev for the GoldSrc and Xash3D mapping community." ) );
    QLabel Copyright( QObject::tr( "Copyright © 2026 Peter Brev." ) );
    QLabel License( QObject::tr( "Licensed under the MIT License." ) );

    for ( auto *pLabel : { &Version, &Credit, &Copyright, &License } )
    {
        pLabel->setWordWrap( true );
        pLabel->setTextInteractionFlags( Qt::TextSelectableByMouse );
        pDetails->addWidget( pLabel );
    }

    QDialogButtonBox Buttons( QDialogButtonBox::Close );
    auto *pLicense = Buttons.addButton( QObject::tr( "View License..." ), QDialogButtonBox::ActionRole );

    pLicense->setAutoDefault( false );
    QObject::connect( pLicense, &QPushButton::clicked, &Dialog, [&Dialog]
                      {
                          QFile File( ":/claw/LICENSE" );

                          if ( !File.open( QIODevice::ReadOnly ) )
                          {
                              QMessageBox::warning( &Dialog, "Claw", QObject::tr( "Unable to read the license." ) );

                              return;
                          }

                          QDialog Details( &Dialog );
                          Details.setWindowTitle( QObject::tr( "MIT License" ) );
                          ApplyDialogStyle( Details );
                          QVBoxLayout Layout( &Details );
                          QPlainTextEdit Text( QString::fromUtf8( File.readAll() ) );
                          Text.setReadOnly( true );
                          Layout.addWidget( &Text );
                          QDialogButtonBox Close( QDialogButtonBox::Close );
                          QObject::connect( &Close, &QDialogButtonBox::rejected, &Details, &QDialog::reject );
                          Layout.addWidget( &Close );
                          Details.resize( 610, 460 );
                          Details.exec();
                      } );

    Buttons.button( QDialogButtonBox::Close )->setDefault( true );
    Buttons.button( QDialogButtonBox::Close )->setFocus();
    QObject::connect( &Buttons, &QDialogButtonBox::rejected, &Dialog, &QDialog::reject );
    pDetails->addSpacing( 6 );
    pDetails->addWidget( &Buttons );
    Dialog.exec();
}

}

void CMainWindow::SetToolbarIcon( QAction *pAction, const char *pszName )
{
    const QPixmap Pixels( QStringLiteral( ":/toolbar/" ) + QLatin1String( pszName ) + QStringLiteral( ".png" ) );
    pAction->setIcon( Pixels.isNull() ? QIcon{} : QIcon( new CToolbarIconEngine( Pixels ) ) );
    pAction->setIconVisibleInMenu( false );
    const auto strLabel = pAction->text().remove( '&' );
    const auto strShortcut = pAction->shortcut().toString( QKeySequence::NativeText );
    pAction->setToolTip( strShortcut.isEmpty() ? strLabel : QStringLiteral( "%1 (%2)" ).arg( strLabel, strShortcut ) );
}

CMainWindow::CMainWindow()
    : m_Settings( EditorSettings() )
{
    installEventFilter( this );
    setWindowTitle( "Claw" );
    resize( 1180, 760 );
    setDockOptions( AnimatedDocks | AllowNestedDocks );
    m_Options.Load( m_Settings );
    m_Options.ApplyAppearance();
    m_GameProfiles = LoadGameProfiles( m_Settings );

    DiagnosticEvent( "Initialize workspace graphics" );
    m_pArea = new QMdiArea( this );
    QString strGraphicsError;

    if ( QApplication::platformName() == QLatin1String( "windows" ) && PrepareViewportVulkan( strGraphicsError ) )
    {
        auto pCompositor = new QRhiWidget( m_pArea );
        pCompositor->setApi( QRhiWidget::Api::Vulkan );
        pCompositor->hide();
    }

    m_pArea->setObjectName( "MapWorkspace" );
    m_pArea->setOption( QMdiArea::DontMaximizeSubWindowOnActivation );

    auto pWorkspace = new QWidget;
    auto pWorkspaceLayout = new QVBoxLayout( pWorkspace );
    pWorkspaceLayout->setContentsMargins( 0, 0, 0, 0 );
    pWorkspaceLayout->setSpacing( 0 );

    m_pMapTabs = new QTabBar;
    m_pMapTabs->setObjectName( "MapTabs" );
    m_pMapTabs->setAccessibleName( tr( "Open maps" ) );
    m_pMapTabs->setExpanding( false );
    m_pMapTabs->setDocumentMode( true );
    m_pMapTabs->setTabsClosable( true );
    m_pMapTabs->hide();
    pWorkspaceLayout->addWidget( m_pMapTabs );
    pWorkspaceLayout->addWidget( m_pArea, 1 );
    setCentralWidget( pWorkspace );
    const auto fnTabWindows = [this]( int iIndex )
    {
        return Windows( reinterpret_cast<OpenMap_t *>( m_pMapTabs->tabData( iIndex ).value<quintptr>() ) );
    };

    connect( m_pMapTabs, &QTabBar::currentChanged, this, [this, fnTabWindows]( int iIndex )
             {
                 if ( iIndex < 0 )
                     return;

                 const auto Group = fnTabWindows( iIndex );
                 const auto History = m_pArea->subWindowList( QMdiArea::ActivationHistoryOrder );

                 for ( auto It = History.crbegin(); It != History.crend(); ++It )
                 {
                     auto pTarget = static_cast<CMapWindow *>( *It );

                     if ( Group.contains( pTarget ) )
                     {
                         if ( pTarget->isMinimized() )
                             pTarget->showNormal();

                         m_pArea->setActiveSubWindow( pTarget );
                         pTarget->Views()->setFocus();

                         break;
                     }
                 }
             } );
    connect( m_pMapTabs, &QTabBar::tabCloseRequested, this, [this, fnTabWindows]( int iIndex )
             {
                 const auto Group = fnTabWindows( iIndex );

                 if ( Group.isEmpty() || !ConfirmMapClose( Group.front()->Map() ) )
                     return;

                 const QScopedValueRollback Closing( m_pClosingTab, Group.front()->Map().get() );

                 for ( auto pWindow : Group )
                     pWindow->close();
             } );

    for ( const int iStep : { -1, 1 } )
    {
        auto pCycle = addAction( iStep < 0 ? tr( "Previous Map" ) : tr( "Next Map" ) );
        pCycle->setShortcut( iStep < 0 ? QKeySequence( "Ctrl+PgUp" ) : QKeySequence( "Ctrl+PgDown" ) );
        connect( pCycle, &QAction::triggered, this, [this, iStep]
                 {
                     CycleMap( iStep );
                 } );
    }

#ifdef Q_OS_LINUX
    menuBar()->setNativeMenuBar( false );
#endif
    InitializeMenus();
    InitializeBars();

    // Peter: I make the current popup mode explicit for plain buttons. Otherwise Qt 6.10
    // reconnects the same menu check on every action update, slowing down selection.
    // https://github.com/qt/qtbase/blob/v6.10.2/src/widgets/widgets/qtoolbutton.cpp#L896-L907
    for ( auto *pButton : findChildren<QToolButton *>() )
    {
        const auto *pAction = pButton->defaultAction();

        if ( pAction && !pAction->menu() && !pButton->menu() )
            pButton->setPopupMode( pButton->popupMode() );
    }

    RegisterEditorShortcuts( *this, m_Options.Shortcuts );
    // Peter: Draw the three document controls with the current palette. The Windows
    // theme font may show empty squares for the minimize, restore and close glyphs.
    m_pMapControlStyle = new CMapControlStyle;
    m_pMapControlStyle->setParent( this );

    menuBar()->installEventFilter( this );
    new CEditorNavigationKeys( *this );
    connect( m_pArea, &QMdiArea::subWindowActivated, this, [this]( QMdiSubWindow *pActivated )
             {
                 if ( auto pNextWindow = static_cast<CMapWindow *>( pActivated ); pNextWindow && !pNextWindow->Closing() )
                     m_pLastMapWindow = pNextWindow;

                 const auto *pCurrent = CurrentMapWindow();
                 const auto pNext = pCurrent ? pCurrent->Map() : std::shared_ptr<OpenMap_t>{};
                 const auto pPrevious = m_pPreviousMap.lock();

                 if ( m_pScriptDialog && m_pScriptMap.lock() != pNext )
                     m_pScriptDialog->close();

                 if ( pPrevious && pPrevious != pNext )
                     pPrevious->Editing.Deactivate();

                 if ( pPrevious && pPrevious != pNext && pPrevious->EntityDraft )
                     CancelEntityDraft( *pPrevious );

                 m_pPreviousMap = pNext;
                 UpdateMapTabs();
                 UpdatePanels();
                 UpdateActions();
                 UpdateStatus();

                 if ( pPrevious != pNext )
                 {
                     UpdateFaceSheetVisibility( pNext.get() );
                     UpdateFaceInspector( pNext.get() );
                     FollowObjectSelection();
                 }
             } );
    connect( QApplication::clipboard(), &QClipboard::dataChanged, this, &CMainWindow::UpdateActions );
    const auto ClassicBars = saveState( DOCK_STATE_VERSION );
    m_pElements->addSeparator();
    m_pElements->addAction( "Restore Classic Tool Layout", this, [this, ClassicBars]
                            {
                                restoreState( ClassicBars, DOCK_STATE_VERSION );
                                m_pBuildingBar->setVisible( m_Options.Views.bWorldBuilding );
                                m_pSidebar->Restore( {} );
                                resizeDocks( { m_pTextureDock }, { CLASSIC_SIDEBAR_WIDTH }, Qt::Horizontal );
                                m_Settings.Remove( "Layout/faceProperties" );

                                if ( m_pFaceSheet->isVisible() )
                                    PlaceFaceSheet();

                                m_TextureBarWasVisible.reset();
                                const auto *pWindow = CurrentMapWindow();
                                UpdateFaceSheetVisibility( pWindow ? pWindow->Map().get() : nullptr );
                            } );

    DiagnosticEvent( "Restore main window layout" );
    const auto SavedBars = m_Settings.Value( "Layout/bars" ).toByteArray();

    if ( !SavedBars.isEmpty() && !restoreState( SavedBars, DOCK_STATE_VERSION ) )
    {
        m_bCheckLegacySidebarWidth = restoreState( SavedBars, 1 );

        if ( !m_bCheckLegacySidebarWidth )
            restoreState( ClassicBars, DOCK_STATE_VERSION );
    }

    UpdateFaceSheetVisibility( nullptr );
    SeparateDockTools();
    m_pSidebar->Restore( m_Settings.Value( "Layout/sidebarHeights" ).toMap() );
    m_pStatusVisible->setChecked( m_Settings.Value( "Layout/status", true ).toBool() );
    statusBar()->setVisible( m_pStatusVisible->isChecked() );

    // Peter: I restore maximization last because Qt can defer a hidden maximized
    // window's dock layout until show(), keeping pointers to items we just replaced.
    RestoreWindowGeometry( *this, m_Settings.Value( "Layout/geometry" ) );
    UpdatePanels();
    UpdateActions();
    UpdateStatus();
    UpdateFaceInspector( nullptr );
}

CMainWindow::~CMainWindow()
{
    if ( m_pScriptDialog )
        m_pScriptDialog->close();

    disconnect( m_pArea, nullptr, this, nullptr );

    for ( auto pWindow : Windows() )
    {
        disconnect( pWindow->Views(), nullptr, this, nullptr );
        disconnect( &pWindow->Map()->Editing, nullptr, this, nullptr );
    }

    delete takeCentralWidget();
}

CMapWindow *CMainWindow::CurrentMapWindow() const
{
    auto pWindow = static_cast<CMapWindow *>( m_pArea->currentSubWindow() );

    if ( pWindow && !pWindow->Closing() )
        return pWindow;

    auto pPrevious = m_pLastMapWindow.data();

    return pPrevious && !pPrevious->Closing() && pPrevious->mdiArea() == m_pArea ? pPrevious : nullptr;
}

CDocument *CMainWindow::ActiveDocument() const
{
    auto pWindow = CurrentMapWindow();

    return pWindow ? &pWindow->Map()->Document : nullptr;
}

MapViews *CMainWindow::ActiveViews() const
{
    auto pWindow = CurrentMapWindow();

    return pWindow ? pWindow->Views() : nullptr;
}

QList<CMapWindow *> CMainWindow::Windows( const OpenMap_t *pMap ) const
{
    QList<CMapWindow *> ResultValue;

    for ( auto pSub : m_pArea->subWindowList() )
    {
        auto pWindow = static_cast<CMapWindow *>( pSub );

        if ( !pWindow->Closing() && ( !pMap || pWindow->Map().get() == pMap ) )
            ResultValue.push_back( pWindow );
    }

    return ResultValue;
}

void CMainWindow::UpdateWindowCaption()
{
    auto pHandle = windowHandle();

    if ( !pHandle )
        return;

    QString strTitle = QStringLiteral( "Claw" );

    if ( const auto *pWindow = CurrentMapWindow() )
    {
        const auto &Map = *pWindow->Map();
        strTitle += QStringLiteral( " - " ) + Map.strTitle;

        if ( Map.Document.IsModified() )
            strTitle += QLatin1Char( '*' );
    }

    // Peter: Qt maintains a separate bracketed QWidget title for maximized MDI children.
    if ( pHandle->title() != strTitle )
        pHandle->setTitle( strTitle );
}

void CMainWindow::UpdateMapTabs()
{
    const QSignalBlocker Blocked( m_pMapTabs );
    QSet<quintptr> Seen;
    const auto *pActive = CurrentMapWindow();

    for ( const auto *pWindow : Windows() )
    {
        const auto &Map = *pWindow->Map();
        const auto iID = reinterpret_cast<quintptr>( &Map );

        if ( Seen.contains( iID ) )
            continue;

        Seen.insert( iID );
        int iIndex = 0;

        while ( iIndex < m_pMapTabs->count() && m_pMapTabs->tabData( iIndex ).value<quintptr>() != iID )
            ++iIndex;

        const auto strLabel = Map.strTitle + ( Map.Document.IsModified() ? QStringLiteral( "*" ) : QString{} );

        if ( iIndex == m_pMapTabs->count() )
        {
            iIndex = m_pMapTabs->addTab( strLabel );
            m_pMapTabs->setTabData( iIndex, iID );
        }
        else if ( m_pMapTabs->tabText( iIndex ) != strLabel )
        {
            m_pMapTabs->setTabText( iIndex, strLabel );
        }

        m_pMapTabs->setTabToolTip( iIndex, Map.strFilePath.isEmpty() ? Map.strTitle : Map.strFilePath );

        if ( pActive && pActive->Map().get() == &Map )
            m_pMapTabs->setCurrentIndex( iIndex );
    }

    for ( int iLoopIndex = m_pMapTabs->count() - 1; iLoopIndex >= 0; --iLoopIndex )
        if ( !Seen.contains( m_pMapTabs->tabData( iLoopIndex ).value<quintptr>() ) )
            m_pMapTabs->removeTab( iLoopIndex );

    m_pMapTabs->setVisible( !Seen.isEmpty() );
    UpdateWindowCaption();
}

CMapWindow *CMainWindow::AddMapWindow( const std::shared_ptr<OpenMap_t> &pMap,
                                       std::optional<Projection> Independent )
{
    auto pWindow = new CMapWindow( *this, pMap, Independent );

    if ( Independent )
        m_bUsedIndependentWindows = true;

    auto pViews = pWindow->Views();
    pViews->SetTerrainBrush( m_TerrainBrush );
    pViews->SetTerrainMaskHidden( m_pHideTerrainMask->isChecked() );

    if ( const auto *pActive = CurrentMapWindow(); pActive && pActive->Map() == pMap )
        pViews->SetTerrainPanelOpen( !m_pTerrainPanel->isHidden() && pMap->Tool == ViewTool::Terrain );

    connect( pViews, &MapViews::terrainAxisChanged, this, [this, pWindow, pViews]( BuildAxis AxisValue )
             {
                 if ( pWindow == CurrentMapWindow() )
                     ( pViews->TerrainNormalAxis() ? m_pTerrainFaceAxis : m_TerrainAxes.at( static_cast<std::size_t>( AxisValue ) ) )->setChecked( true );
             } );
    connect( pViews, &MapViews::terrainCommitted, this, [this, pOwner = pMap.get()]( const EditResult &ResultValue )
             {
                 const auto Selected = TerrainSelectionAfterEdit( pOwner->Document, ResultValue, pOwner->Editing.GetSelection(), {} );
                 RefreshDocument( pOwner->Document, ResultValue );

                 if ( Selected != pOwner->Editing.GetSelection() )
                     SetMapSelection( *pOwner, Selected, pOwner->PointSelection );
             } );

    const auto Siblings = Windows( pMap.get() );
    const auto fnPaneModeKey = [Independent]( int iIndex )
    {
        return Independent ? QStringLiteral( "Layout/independentMode" )
                           : QStringLiteral( "Layout/paneModes/%1" ).arg( iIndex );
    };

    for ( int iLoopIndex = 0; Siblings.isEmpty() && iLoopIndex < pViews->PaneCount(); ++iLoopIndex )
    {
        const auto Saved = m_Settings.Value( fnPaneModeKey( iLoopIndex ) ).toList();

        if ( Saved.size() != 2 )
            continue;

        bool bProjectionOk{};
        bool bModeOk{};
        const int iProjection = Saved[0].toInt( &bProjectionOk );
        const int iMode = Saved[1].toInt( &bModeOk );

        if ( bProjectionOk && bModeOk && iProjection >= int( Projection::Camera ) && iProjection <= int( Projection::Side ) && iMode >= int( DisplayMode::Wireframe ) && iMode <= int( DisplayMode::OrthoTexturedShaded ) )
            pViews->SetPaneMode( iLoopIndex, Projection( iProjection ), DisplayMode( iMode ) );
    }

    connect( pViews, &MapViews::cameraViewChanged, this, [this, pOwner = pMap.get()]( CameraView Camera )
             {
                 pOwner->LastCameraView = Camera;

                 for ( auto pPeer : Windows( pOwner ) )
                     pPeer->Views()->ShowCameraMarker( Camera.Pose );
             } );
    connect( pViews, &MapViews::paneModeChosen, this, [this, fnPaneModeKey]( int iIndex, Projection ProjectionValue, DisplayMode Mode )
             {
                 m_Settings.SetValue( fnPaneModeKey( iIndex ), QVariantList{ int( ProjectionValue ), int( Mode ) } );
             } );

    if ( Siblings.isEmpty() )
    {
        SetArchStretch( pMap->Editing, m_Options.bStretchArches );
        pMap->Editing.SetReturnToBlock( m_Settings.Value( "Options/returnToBlock", false ).toBool() );
        connect( &pMap->Editing, &BrushEditing::primitiveReset, this, [this, pOwner = pMap.get()]
                 {
                     if ( const auto *pActive = CurrentMapWindow(); pActive && pActive->Map().get() == pOwner )
                         UpdateObjectTypes( pOwner );
                 } );

        pMap->Document.SetHistoryLimit( m_Options.nHistoryLength );
        pMap->Editing.SetTextureLock( m_Options.Views.bTextureLock );
        pMap->Editing.SetVertexUVLock( m_Options.Views.bVertexUVLock );
        pMap->Editing.SetScaleTextureLock( m_Options.Views.bScaleTextureLock );
        pMap->Editing.SetFaceAlignmentForNewTextures( m_Options.bFaceAlignedNewTextures );
        connect( &pMap->Editing, &BrushEditing::committed, this, [this, pOwner = pMap.get()]( const EditResult &ResultValue )
                 {
                     RefreshDocument( pOwner->Document, ResultValue );
                 } );
        connect( &pMap->Editing, &BrushEditing::prefabDraftRequested, this, [this, pOwner = pMap.get()]
                 {
                     if ( auto pActive = CurrentMapWindow(); pActive && pActive->Map().get() == pOwner && !pOwner->strSelectedPrefab.isEmpty() )
                         PlacePrefab( *pActive, true, pOwner->strSelectedPrefab );
                 } );
        connect( &pMap->Editing, &BrushEditing::polygonNotice, this, [this]( const QString &strMessage )
                 {
                     LogMessage( strMessage, QtWarningMsg );
                     QToolTip::showText( QCursor::pos(), strMessage, this );
                 } );
        connect( &pMap->Editing, &BrushEditing::confirmVertexMerge, this, [this]( bool &bAccepted )
                 {
                     bAccepted = QMessageBox::question( this, tr( "Merge Vertices" ),
                                                        tr( "Merge overlapping vertices within each affected solid?" ),
                                                        QMessageBox::Yes | QMessageBox::No, QMessageBox::No ) == QMessageBox::Yes;
                 } );
        connect( &pMap->Editing, &BrushEditing::selectedPointCopies, this, [this, pOwner = pMap.get()]( const std::vector<EntityId> &IDs )
                 {
                     std::set<EntityId> Points;

                     for ( const auto ID : IDs )
                         if ( const auto *pEntity = pOwner->Document.FindEntity( ID ); pEntity && pEntity->IsPoint() )
                             Points.insert( ID );

                     SetMapSelection( *pOwner, pOwner->Editing.GetSelection(), std::move( Points ) );
                 } );
        connect( &pMap->Editing, &BrushEditing::objectSelectionChanged, this, [this, pOwner = pMap.get()]
                 {
                     SetMapSelection( *pOwner, pOwner->Editing.GetSelection(), pOwner->Editing.SelectedPoints() );
                 } );
        connect( &pMap->Editing, &BrushEditing::changed, this, [this, pOwner = pMap.get()]
                 {
                     SyncOrdinarySelection( *pOwner );

                     if ( pOwner->pPointDisplay && ( pOwner->pPointDisplay->bDuplicate != pOwner->Editing.Overlay().bDuplicate ||
                                                     pOwner->pPointDisplay->RotationPreview != pOwner->Editing.PointRotationPreview() ||
                                                     pOwner->pPointDisplay->ScalePreview != pOwner->Editing.PointScalePreview() ) )
                         UpdatePointEntities( *pOwner );

                     if ( const auto *pCurrent = CurrentMapWindow(); pCurrent && pCurrent->Map().get() == pOwner )
                     {
                         if ( m_bFollowPropertiesOnRelease && !pOwner->Editing.PointerDown() )
                             FollowObjectSelection();

                         UpdateActions();
                         UpdateStatus();
                     }
                 } );

        pViews->SetGridSettings( m_Options.nNewMapGridSize, true, true );
    }
    else
    {
        const auto &State = Siblings.first()->Views()->ActiveState();
        pViews->SetGridSettings( State.nGridSize, State.bGridVisible, State.bSnapEnabled );
    }

    pViews->SetPreviewClock( pMap->pPreviewClock );
    pViews->SetPreferences( m_Options.Views );
    pViews->SetTool( pMap->Tool, false );
    pViews->SetMaterialImages( pMap->TextureCatalog.GetImages() );

    if ( const auto pProfile = m_GameProfiles.Find( pMap->strProfileID ) )
        pViews->SetTextureTransparency( pProfile->TextureTransparency, pProfile->nNullTransparency );

    UpdateSkybox( *pMap );
    pViews->SetSkybox( pMap->pSkybox );
    pViews->SetTextureLights( pMap->pTextureLights );
    pViews->SetFaceMask( pMap->FaceSelection.Faces(), pMap->bFaceHighlight && pMap->Tool == ViewTool::Face );
    pViews->SetPointEntities( pMap->pPointDisplay );
    pViews->SetEntityPlacement( pMap->EntityDraft );
    pViews->SetHiddenBrushes( pMap->Hidden );
    pViews->SetVISGroupMembers( pMap->FilterMembers );
    pViews->SetVISGroupColors( pMap->pFilterColors );
    pViews->SetBrushEntityColors( pMap->pBrushEntityColors );

    m_pArea->addSubWindow( pWindow );
    connect( pViews, &MapViews::backgroundMenuRequested, this, [this]( QMenu *pMenu )
             {
                 AddBackgroundMenu( pMenu, nullptr );
             } );
    connect( pViews, &MapViews::hideSmallGridChanged, this, [this]( bool bHide )
             {
                 m_Options.Views.bHideSmallGrid = bHide;
                 m_Options.Save( m_Settings );
                 SetPreferences();
             } );
    connect( pViews, &MapViews::statusChanged, this, [this, pWindow]
             {
                 if ( pWindow == CurrentMapWindow() )
                     UpdateStatus();
             } );
    connect( pViews, &MapViews::retainedBrushPicked, this, [this, pWindow]( std::uint64_t nIdentity, bool bInspect )
             {
                 auto pOwner = pWindow->Map();
                 auto &Map = *pOwner;

                 if ( !nIdentity )
                 {
                     if ( Map.Annotations.SelectedSource )
                     {
                         Map.Annotations.SelectedSource.reset();
                         UpdateAnnotationViews( Map );
                     }

                     return;
                 }

                 const auto Items = RetainedMapRecords( Map.Document.Metadata(), Map.RevealedVISGroups );

                 for ( const auto &Item : Items )
                 {
                     if ( Item.Location.nIdentity != nIdentity || Item.bHidden )
                         continue;

                     SetMapSelection( Map, {}, {}, false );
                     Map.Annotations.SelectedSource = nIdentity;
                     UpdateAnnotationViews( Map );
                     statusBar()->showMessage( tr( "Unresolved brush. Double-click a highlighted edge to inspect and repair. Solid tools require valid geometry." ), 10000 );

                     if ( bInspect )
                     {
                         if ( auto Change = ShowBrushRepair( *this, Map.Document, Item ) )
                             RefreshDocument( Map.Document, *Change );
                     }

                     break;
                 }
             } );
    connect( pViews, &MapViews::objectPropertiesRequested, this, [this, pWindow]
             {
                 EditObjectProperties( *pWindow );
             } );
    connect( pViews, &MapViews::selectionContextRequested, this, [this, pWindow]( QPoint Position )
             {
                 ShowSelectionContext( *pWindow, Position );
             } );
    connect( pViews, &MapViews::faceClicked, this, [this, pWindow]( FaceHit HitValue, QVector3D vecRight, QVector3D vecUp, Qt::MouseButton Button, Qt::KeyboardModifiers Modifiers )
             {
                 HandleFaceClick( *pWindow, HitValue, vecRight, vecUp, Button, Modifiers );
             } );
    connect( pViews, &MapViews::faceClickMissed, this, [this, pWindow]( Qt::KeyboardModifiers Modifiers )
             {
                 auto &Map = *pWindow->Map();
                 const auto Mode = Map.FaceClickModeValue;

                 if ( !GestureActive( "drag.faceToggle", Modifiers ) && !GestureActive( "drag.whole", Modifiers ) &&
                      ( Mode == FaceClickMode::Select || Mode == FaceClickMode::LiftAndSelect ) )
                     ClearFaceSelection( Map );
             } );
    connect( pViews, &MapViews::pointEntityClicked, this, [this, pWindow]( EntityId ID, Qt::KeyboardModifiers Modifiers )
             {
                 SelectPointInMap( *pWindow->Map(), ID, GestureActive( "drag.toggle", Modifiers ) );
             } );
    connect( pViews, &MapViews::brushOriginMoved, this, [this, pWindow]( EntityId ID, Vec3 vecOrigin )
             {
                 auto &Document = pWindow->Map()->Document;

                 if ( const auto Edit = MoveBrushEntityOrigin( Document, ID, vecOrigin ) )
                     RefreshDocument( Document, *Edit );
             } );
    connect( pViews, &MapViews::pointMoveStarted, this, [this, pWindow]( EntityId ID, Projection ProjectionValue, Vec3 vecPoint, bool bClone, bool bRadius )
             {
                 auto &Map = *pWindow->Map();
                 BeginPointMove( Map, ID, ProjectionValue, vecPoint );

                 if ( Map.Annotations.DragValue )
                 {
                     Map.Annotations.DragValue->bClone = bClone;

                     if ( bRadius )
                         Map.Annotations.DragValue->KindValue = MapAnnotationDrag_t::Kind::PointRadius;
                 }
             } );
    connect( pViews, &MapViews::pointEntityClickMissed, this, [this, pWindow]( Qt::KeyboardModifiers Modifiers )
             {
                 auto &M = *pWindow->Map();

                 if ( !GestureActive( "drag.toggle", Modifiers ) )
                     SyncOrdinarySelection( M, true );
             } );
    connect( pViews, &MapViews::pointPlacementMoved, this, [this, pWindow]( Vec3 vecPoint, Projection ProjectionValue )
             {
                 MoveEntityDraft( *pWindow->Map(), vecPoint, ProjectionValue );
             } );
    connect( pViews, &MapViews::pointPlacementOnFace, this, [this, pWindow]( FaceHit HitValue )
             {
                 PlacePointOnFace( *pWindow, HitValue );
             } );
    connect( pViews, &MapViews::pointPlacementConfirmed, this, [this, pWindow]
             {
                 ConfirmEntityDraft( *pWindow->Map() );
             } );
    connect( pViews, &MapViews::pointPlacementCancelled, this, [this, pWindow]
             {
                 CancelEntityDraft( *pWindow->Map() );
             } );
    connect( pViews, &MapViews::decalPlacementOnFace, this, [this, pWindow]( FaceHit HitValue )
             {
                 PlaceDecal( *pWindow, HitValue );
             } );
    connect( pViews, &MapViews::decalHoverChanged, this, [this, pWindow]( std::optional<FaceHit> HitValue )
             {
                 PreviewDecal( *pWindow, HitValue );
             } );
    connect( pViews, &MapViews::annotationPressed, this, [this, pWindow]( Projection ProjectionValue, Vec3 vecPoint, Vec3 vecSnapped, double dblRadius, Qt::KeyboardModifiers Modifiers )
             {
                 BeginAnnotationDrag( *pWindow, ProjectionValue, vecPoint, vecSnapped, dblRadius, Modifiers );
             } );
    connect( pViews, &MapViews::annotationMoved, this, [this, pWindow]( Vec3 vecPoint, bool bSnap )
             {
                 MoveAnnotationDrag( *pWindow, vecPoint, bSnap );
             } );
    connect( pViews, &MapViews::annotationReleased, this, [this, pWindow]( Vec3 vecPoint, bool bMoved, bool bSnap )
             {
                 EndAnnotationDrag( *pWindow, vecPoint, bMoved, bSnap );
             } );
    connect( pViews, &MapViews::annotationCancelled, this, [this, pWindow]
             {
                 CancelAnnotationDrag( *pWindow->Map() );
             } );
    connect( pViews, &MapViews::annotationKeyRequested, this, [this, pWindow]( int iKey )
             {
                 AnnotationKey( *pWindow, iKey );
             } );
    connect( pViews, &MapViews::pathContextRequested, this, [this, pWindow]( Projection ProjectionValue, Vec3 vecPoint, double dblRadius, QPoint Position )
             {
                 ShowPathContext( *pWindow, ProjectionValue, vecPoint, dblRadius, Position );
             } );
    connect( pViews, &MapViews::synchronizedZoomRequested, this, [this, pWindow]( double dblZoom )
             {
                 for ( auto pSibling : Windows( pWindow->Map().get() ) )
                 {
                     if ( pSibling != pWindow )
                         pSibling->Views()->SetOrthographicZoom( dblZoom );
                 }
             } );
    connect( pViews, &MapViews::cameraCenterRequested, this, [this, pWindow]( QVector3D vecPoint )
             {
                 for ( auto pSibling : Windows( pWindow->Map().get() ) )
                 {
                     if ( pSibling != pWindow )
                         pSibling->Views()->CenterOrthographic( vecPoint );
                 }
             } );

    pViews->ShowCameraMarker( pMap->LastCameraView ? pMap->LastCameraView->Pose : pViews->PaneState( 0 ).CameraPose() );
    UpdateAnnotationViews( *pMap );

    return pWindow;
}

bool CMainWindow::ShowMap( const std::shared_ptr<OpenMap_t> &pMap )
{
    RestoreAutoExpansion( *pMap );
    QString strError;

    if ( !PrepareViewportVulkan( strError ) )
    {
        statusBar()->showMessage( strError );
        QMessageBox::critical( this, "Cannot open a map viewport", strError );

        return false;
    }

    if ( m_Options.bIndependentWindows && m_Options.bLoadWindowPositions && LoadMapLayout( pMap ) )
        return true;

    if ( m_Options.bIndependentWindows || m_bUsedIndependentWindows )
    {
        auto pWindow = AddMapWindow( pMap, NextIndependentProjection() );
        pWindow->resize( m_pArea->viewport()->size() * 0.62 );
        pWindow->showNormal();
        m_pArea->setActiveSubWindow( pWindow );
    }
    else
    {
        auto pWindow = AddMapWindow( pMap, std::nullopt );
        pWindow->resize( m_pArea->viewport()->size() );
        pWindow->showMaximized();
        pWindow->Views()->RestoreSplitterState( m_Settings.Value( "Layout/splitters" ).toByteArray() );
        m_pArea->setActiveSubWindow( pWindow );
    }

    return true;
}

static bool BuildRoom( CDocument &Document, int nWidth, int nLength, int nHeight, const QString &strWall,
                       const QString &strCeiling, const QString &strFloor, bool bNull )
{
    const double dblX = nWidth * 0.5;
    const double dblY = nLength * 0.5;
    const double dblZMax = nHeight;
    const Vec3 vecCenter{ 0, 0, dblZMax * 0.5 };
    constexpr double THICKNESS = 16;

    // Peter: Each panel spans the interior. Neighbours meet along the room edges without mitres.
    const Bounds_t Panels[] = {
        { { -dblX - THICKNESS, -dblY, 0 }, { -dblX, dblY, dblZMax } },
        { { dblX, -dblY, 0 }, { dblX + THICKNESS, dblY, dblZMax } },
        { { -dblX, -dblY - THICKNESS, 0 }, { dblX, -dblY, dblZMax } },
        { { -dblX, dblY, 0 }, { dblX, dblY + THICKNESS, dblZMax } },
        { { -dblX, -dblY, -THICKNESS }, { dblX, dblY, 0 } },
        { { -dblX, -dblY, dblZMax }, { dblX, dblY, dblZMax + THICKNESS } } };

    auto Edit = Document.BeginEdit();
    auto Metadata = Document.Metadata();
    MapEntity_t Light;
    Light.strClassName = "light";
    Light.Properties.emplace_back( "_light", MissingLightBrightness( Light ) );

    MapEntity_t Start;
    Start.strClassName = "info_player_start";
    Start.Properties.emplace_back( "angle", "135" );

    if ( !SetEntityOrigin( Light, { 0, 0, double( nHeight - 32 ) } ) ||
         !SetEntityOrigin( Start, { std::min( dblX * 0.5, dblX - 17 ), -std::min( dblY * 0.5, dblY - 17 ), 37 } ) )
        return false;

    Metadata.Objects.push_back( { std::move( Light ) } );
    Metadata.Objects.push_back( { std::move( Start ) } );
    Edit.SetMetadata( std::move( Metadata ) );

    for ( const auto &Panel : Panels )
    {
        const auto Solid = CBrush::FromBox( Panel.vecMins, Panel.vecMaxs );

        if ( !Solid )
            return false;

        std::vector<FaceTextureChange_t> Textures;
        const auto &Faces = Solid->Faces();

        for ( std::size_t i = 0; i < Faces.size(); ++i )
        {
            const auto &Face = Faces[i];
            auto Texture = Face.Texture;
            const double dblZ = Face.Plane.vecNormal.dblZ;

            if ( Dot( Face.Plane.vecNormal, vecCenter ) > Face.Plane.dblDistance )
            {
                Texture = TextureProjection_t::ForNormal( Face.Plane.vecNormal );
                Texture.strName = ( dblZ > 0 ? strFloor : dblZ < 0 ? strCeiling
                                                                   : strWall )
                                      .toStdString();

                // Peter: Start each wall at its left edge and put the bottom of the texture against the floor.
                if ( dblZ == 0 )
                    Texture.vecUAxis = Cross( { 0, 0, 1 }, Face.Plane.vecNormal );

                const double dblLeft = Texture.vecUAxis.dblX < 0 ? dblX : -dblX;
                const double dblBack = Texture.vecUAxis.dblY > 0 ? -dblY : dblY;
                const auto Anchor = Texture.Texels( { dblLeft, dblBack, 0 } );
                Texture.vecOffset = { -Anchor.dblX, -Anchor.dblY };
            }
            else
            {
                Texture.strName = bNull ? "NULL" : strWall.toStdString();
            }

            Textures.push_back( { i, std::move( Texture ) } );
        }

        auto Brush = Solid->WithFaceTextures( Textures );

        if ( !Brush )
            return false;

        Edit.Add( std::move( *Brush ) );
    }

    return Document.Commit( Edit ).has_value();
}

bool CMainWindow::PrepareNewRoom( CDocument &Document, MapCamera_t &Camera )
{
    if ( !m_Options.bShowRoomDialog && !m_Settings.Value( "Room/create", false ).toBool() )
        return true;

    QDialog Dialog( this );
    Dialog.setWindowTitle( tr( "Default Room Properties" ) );
    auto pLayout = new QVBoxLayout( &Dialog );
    auto pGroups = new QHBoxLayout;
    pLayout->addLayout( pGroups );
    auto pSize = new QGroupBox( tr( "Room Size" ) );
    auto pTextures = new QGroupBox( tr( "Textures" ) );
    pGroups->addWidget( pSize );
    pGroups->addWidget( pTextures, 1 );
    auto pAxes = new QFormLayout( pSize );
    auto pMaterials = new QFormLayout( pTextures );

    const auto fnSize = [&]( const QString &strAxis, int nDefault )
    {
        auto pValue = new QSpinBox;
        pValue->setObjectName( "Room" + strAxis );
        pValue->setRange( strAxis == "Z" ? 74 : 34, 8160 );
        pValue->setValue( m_Settings.Value( "Room/" + strAxis, nDefault ).toInt() );
        pValue->setToolTip( tr( "Inside dimension in map units. The minimum leaves room for a standing player. Walls are 16 units thick." ) );
        pAxes->addRow( strAxis + ":", pValue );

        return pValue;
    };

    const auto fnTexture = [&]( const QString &strName, const QString &strDefault )
    {
        auto pName = new QLineEdit( m_Settings.Value( "Room/" + strName, strDefault ).toString() );
        pName->setObjectName( "Room" + strName );
        pName->setMinimumWidth( 165 );
        pMaterials->addRow( strName + ":", pName );

        return pName;
    };

    auto pX = fnSize( "X", 512 );
    auto pY = fnSize( "Y", 512 );
    auto pZ = fnSize( "Z", 160 );
    auto pWall = fnTexture( "Wall", "C1A0_WX" );
    auto pCeiling = fnTexture( "Ceiling", "C2A4E_W1" );
    auto pFloor = fnTexture( "Floor", "C1A0_LABFLRC" );
    auto pNull = new QCheckBox( tr( "Apply NULL to backfaces" ) );
    pNull->setChecked( m_Settings.Value( "Room/null", true ).toBool() );
    pMaterials->addRow( pNull );
    auto pSkip = new QCheckBox( tr( "Don't show this dialog again" ) );
    pSkip->setToolTip( tr( "Repeat this choice on new maps. Restore the prompt in Options > General." ) );
    pSkip->setChecked( !m_Options.bShowRoomDialog );
    pLayout->addWidget( pSkip );
    auto pButtons = new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel );
    auto pEmpty = pButtons->addButton( tr( "Empty map" ), QDialogButtonBox::ActionRole );
    pLayout->addWidget( pButtons );
    connect( pButtons, &QDialogButtonBox::rejected, &Dialog, &QDialog::reject );
    connect( pEmpty, &QPushButton::clicked, &Dialog, [&Dialog]
             {
                 Dialog.done( 2 );
             } );
    const auto fnBuild = [&]
    {
        for ( auto pField : { pWall, pCeiling, pFloor } )
        {
            const auto strName = pField->text().trimmed();

            if ( strName.isEmpty() || strName.toUtf8().size() > 15 || strName.contains( '"' ) || strName.contains( ' ' ) )
            {
                QMessageBox::warning( &Dialog, tr( "Room texture" ), tr( "Enter a texture name of up to 15 bytes without spaces or quotes." ) );
                pField->setFocus();
                pField->selectAll();

                return;
            }
        }

        if ( !BuildRoom( Document, pX->value(), pY->value(), pZ->value(), pWall->text().trimmed(), pCeiling->text().trimmed(), pFloor->text().trimmed(), pNull->isChecked() ) )
        {
            QMessageBox::warning( &Dialog, tr( "Room size" ), tr( "The room could not be built. Check its dimensions and textures." ) );

            return;
        }

        Dialog.accept();
    };

    connect( pButtons, &QDialogButtonBox::accepted, &Dialog, fnBuild );
    pX->selectAll();

    if ( !m_Options.bShowRoomDialog )
        fnBuild();

    if ( Dialog.result() != QDialog::Accepted && Dialog.exec() == QDialog::Rejected )
        return false;

    const bool bCreate = Dialog.result() == QDialog::Accepted;
    m_Settings.SetValue( "Room/create", bCreate );
    m_Options.bShowRoomDialog = !pSkip->isChecked();
    m_Settings.SetValue( "Options/showRoomDialog", m_Options.bShowRoomDialog );

    if ( bCreate )
    {
        for ( auto pAxis : { pX, pY, pZ } )
            m_Settings.SetValue( "Room/" + pAxis->objectName().mid( 4 ), pAxis->value() );

        for ( auto pField : { pWall, pCeiling, pFloor } )
            m_Settings.SetValue( "Room/" + pField->objectName().mid( 4 ), pField->text().trimmed() );

        m_Settings.SetValue( "Room/null", pNull->isChecked() );

        const double dblEye = std::min( 64.0, pZ->value() * 0.5 );
        Camera = { { -pX->value() * 0.4, -pY->value() * 0.4, dblEye }, { 0, 0, dblEye } };
    }

    return true;
}

void CMainWindow::NewMap()
{
    auto pMap = std::make_shared<OpenMap_t>();

    MapCamera_t Camera{};

    if ( !PrepareNewRoom( pMap->Document, Camera ) )
        return;

    pMap->strTitle = QString( "Map%1" ).arg( m_iNextMap );

    if ( const auto *pProfile = ProfileForMap( {} ) )
        ActivateMapProfile( *pMap, *pProfile );

    if ( !ShowMap( pMap ) )
        return;

    ++m_iNextMap;

    for ( auto pWindow : Windows( pMap.get() ) )
    {
        auto pViews = pWindow->Views();

        if ( !pMap->Document.Brushes().empty() )
            pViews->ShowSavedCamera( Camera );

        for ( int iLoopIndex = 0; iLoopIndex < pViews->PaneCount(); ++iLoopIndex )
        {
            const auto &Pane = pViews->PaneState( iLoopIndex );

            if ( Pane.DisplayModeValue == DisplayMode::LightingPreview )
                pViews->SetPaneMode( iLoopIndex, Pane.ProjectionValue, DisplayMode::Textured );
        }
    }
}

Projection CMainWindow::NextIndependentProjection()
{
    constexpr std::array PROJECTIONS{ Projection::Top, Projection::Front, Projection::Side };
    const auto ProjectionValue = PROJECTIONS[m_iNextIndependentIndex];
    m_iNextIndependentIndex = ( m_iNextIndependentIndex + 1 ) % PROJECTIONS.size();

    return ProjectionValue;
}

void CMainWindow::NewView()
{
    auto pSource = CurrentMapWindow();

    if ( !pSource )
        return;

    const auto ProjectionValue = m_Options.bIndependentWindows || m_bUsedIndependentWindows
                                     ? std::optional( NextIndependentProjection() )
                                     : std::nullopt;
    auto pWindow = AddMapWindow( pSource->Map(), ProjectionValue );
    pWindow->resize( m_pArea->viewport()->size() * 0.62 );
    pWindow->showNormal();
    m_pArea->setActiveSubWindow( pWindow );
}

QAction *CMainWindow::MapAction( QMenu *pMenu, const QString &strText, const QKeySequence &Shortcut,
                                 std::function<void( CMapWindow & )> fnCommand )
{
    auto pAction = pMenu ? pMenu->addAction( strText ) : new QAction( strText, this );

    if ( !pMenu )
        addAction( pAction );

    pAction->setShortcut( Shortcut );
    m_MapActions.push_back( pAction );
    connect( pAction, &QAction::triggered, this, [this, fnCommand = std::move( fnCommand )]
             {
                 if ( auto pWindow = CurrentMapWindow() )
                 {
                     fnCommand( *pWindow );
                     UpdateActions();
                 }
             } );

    return pAction;
}

void CMainWindow::ShowSelectionContext( CMapWindow &Window, QPoint Position )
{
    m_pArea->setActiveSubWindow( &Window );
    UpdateActions();

    auto pMenu = new QMenu( &Window );
    pMenu->setObjectName( "SelectionContextMenu" );
    connect( pMenu, &QMenu::aboutToHide, pMenu, &QObject::deleteLater );

    if ( Window.Map()->Tool == ViewTool::Vertex )
    {
        pMenu->setObjectName( "VertexContextMenu" );
        pMenu->addActions( { m_pWeldVertices, m_pScaleVertices } );
        pMenu->addSeparator();
        pMenu->addActions( { m_pSplitEdges, m_pTriangulateFace } );
        pMenu->addSeparator();
        pMenu->addActions( { m_pSnapVertex, m_pClearSelection } );
        connect( pMenu, &QObject::destroyed, &Window.Map()->Editing, [&Editing = Window.Map()->Editing]
                 {
                     Editing.ClearVertexContext();
                 } );

        pMenu->popup( Position );

        return;
    }

    const auto &Map = *Window.Map();
    const bool bEmpty = Window.Views()->ActiveState().ProjectionValue != Projection::Camera && !Map.Editing.HasObjectSelection();
    const auto fnItem = [pMenu, bEmpty]( const QString &strLabel, QAction *pCommand )
    {
        auto *pAction = pMenu->addAction( strLabel, pCommand, &QAction::trigger );
        pAction->setEnabled( pCommand->isEnabled() );

        if ( bEmpty )
        {
            pAction->setIcon( pCommand->icon() );

            if ( !pCommand->shortcut().isEmpty() )
                pAction->setText( strLabel + '\t' + pCommand->shortcut().toString( QKeySequence::NativeText ) );
        }
    };

    if ( bEmpty )
    {
        pMenu->setObjectName( "EmptyViewContextMenu" );
        pMenu->addActions( { m_pPaste, m_pPasteSpecial } );
        pMenu->addSeparator();
        fnItem( tr( "Export Map Again" ), m_pRepeatMapExport );
        pMenu->addSeparator();

        for ( bool bRedo : { false, true } )
        {
            auto *pAction = bRedo ? m_pRedo : m_pUndo;
            auto strLabel = bRedo ? tr( "Redo" ) : tr( "Undo" );

            if ( !pAction->isEnabled() )
                strLabel = bRedo ? tr( "Can't redo" ) : tr( "Can't undo" );
            else if ( Map.Editing.CanRestoreBoxSelection( bRedo ) )
                strLabel += tr( " Selection" );
            else if ( const auto Name = Map.Document.HistoryLabel( bRedo ); !Name.empty() )
                strLabel += " " + QString::fromUtf8( Name.data(), Name.size() );

            fnItem( strLabel, pAction );
        }

        pMenu->popup( Position );

        return;
    }

    Window.Views()->AddObjectsAction( *pMenu );

    if ( m_pViewModel->isEnabled() )
        pMenu->addActions( { m_pViewModel, m_pReloadModel } );

    if ( m_pBevelPath->isEnabled() )
        pMenu->addAction( m_pBevelPath );

    for ( auto pAction : m_PathActions )
        if ( pAction->isEnabled() )
            pMenu->addAction( pAction );

    if ( m_pTrackCamera->isEnabled() )
        pMenu->addAction( m_pTrackCamera );

    fnItem( tr( "Cut" ), m_pCut );
    fnItem( tr( "Copy" ), m_pCopy );
    fnItem( tr( "Delete" ), m_pRemove );
    fnItem( tr( "Paste Special" ), m_pPasteSpecial );
    fnItem( tr( "Export Again\t%1" ).arg( m_pRepeatMapExport->shortcut().toString( QKeySequence::NativeText ) ), m_pRepeatMapExport );
    pMenu->addSeparator();
    fnItem( tr( "Undo" ), m_pUndo );
    fnItem( tr( "Redo" ), m_pRedo );
    pMenu->addSeparator();
    fnItem( tr( "Carve" ), m_pCarve );
    fnItem( tr( "Hollow" ), m_pHollow );
    pMenu->addSeparator();
    fnItem( tr( "Group" ), m_pGroupObjects );
    fnItem( tr( "Ungroup" ), m_pUngroupObjects );
    fnItem( tr( "Tie to Entity" ), m_pTieEntity );
    fnItem( tr( "Move to World" ), m_pReturnToWorld );
    pMenu->addSeparator();

    auto pAlign = pMenu->addMenu( tr( "Align" ) );
    pAlign->addActions( m_AlignmentActions );
    pAlign->setEnabled( std::ranges::any_of( m_AlignmentActions, &QAction::isEnabled ) );
    fnItem( tr( "Properties" ), m_pObjectProperties );

    if ( m_pPreviewScript->isEnabled() )
        pMenu->addAction( m_pPreviewScript );

    if ( Window.Map()->Editing.PivotEditing() )
        pMenu->addAction( findChild<QAction *>( "ResetSelectionPivot" ) );

    if ( m_pFlipDecal->isEnabled() )
        pMenu->addAction( m_pFlipDecal );

    pMenu->popup( Position );
}

void CMainWindow::FindAction( QAction *pFind )
{
    UpdateActions();
    const QPointer<CMapWindow> pWindow = CurrentMapWindow();
    const auto pMap = pWindow ? pWindow->Map() : nullptr;
    const auto pView = pWindow ? &pWindow->Views()->ActiveState() : nullptr;

    QDialog Dialog( this );
    Dialog.setWindowTitle( tr( "Find Action" ) );
    Dialog.resize( 620, 420 );
    QVBoxLayout Layout( &Dialog );
    QLineEdit Search;
    Search.setPlaceholderText( tr( "Search actions, menus and shortcuts" ) );
    Layout.addWidget( &Search );
    QTreeWidget Results;
    Results.setRootIsDecorated( false );
    Results.setHeaderLabels( { tr( "Action" ), tr( "Menu" ), tr( "Shortcut" ) } );
    Results.header()->setStretchLastSection( false );
    Results.header()->setSectionResizeMode( 0, QHeaderView::Stretch );
    Results.header()->setSectionResizeMode( 1, QHeaderView::ResizeToContents );
    Results.header()->setSectionResizeMode( 2, QHeaderView::ResizeToContents );
    Layout.addWidget( &Results );
    QDialogButtonBox Buttons( QDialogButtonBox::Ok | QDialogButtonBox::Cancel );
    auto pRun = Buttons.button( QDialogButtonBox::Ok );
    pRun->setText( tr( "Run" ) );
    pRun->setDefault( true );
    Layout.addWidget( &Buttons );

    QSet<QAction *> Seen;
    QHash<QTreeWidgetItem *, QPointer<QAction>> Commands;
    const auto fnEnabled = []( QTreeWidgetItem *pItem )
    {
        return pItem && !pItem->isDisabled() && !pItem->isHidden();
    };

    std::function<void( const QList<QAction *> &, QString )> fnCollect;
    fnCollect = [&]( const QList<QAction *> &Actions, QString strPath )
    {
        for ( auto pAction : Actions )
        {
            if ( pAction == pFind || pAction->isSeparator() || Seen.contains( pAction ) || !pAction->isVisible() ||
                 pAction->property( "sharedMapAction" ).toBool() )
                continue;

            Seen.insert( pAction );
            const auto strLabel = pAction->text().remove( '&' ).trimmed();

            if ( strLabel.isEmpty() )
                continue;

            if ( auto pMenu = pAction->menu() )
            {
                fnCollect( pMenu->actions(), strPath.isEmpty() ? strLabel : strPath + " > " + strLabel );
                continue;
            }

            const auto strKeys = QKeySequence::listToString( pAction->shortcuts(), QKeySequence::NativeText );
            auto pRow = new QTreeWidgetItem( &Results, { strLabel, strPath, strKeys } );
            Commands.insert( pRow, pAction );
            pRow->setDisabled( !pAction->isEnabled() );

            if ( pAction->isCheckable() )
            {
                pRow->setCheckState( 0, pAction->isChecked() ? Qt::Checked : Qt::Unchecked );
                pRow->setFlags( pRow->flags() & ~Qt::ItemIsUserCheckable );
            }
        }
    };

    fnCollect( menuBar()->actions(), {} );
    fnCollect( actions(), {} );

    for ( auto pBar : findChildren<QToolBar *>() )
        fnCollect( pBar->actions(), pBar->windowTitle() );

    const auto fnFilter = [&]
    {
        const auto Words = Search.text().simplified().split( ' ', Qt::SkipEmptyParts );
        QTreeWidgetItem *pFirst = nullptr;

        for ( int iRow = 0; iRow < Results.topLevelItemCount(); ++iRow )
        {
            auto pItem = Results.topLevelItem( iRow );
            const auto strText = pItem->text( 0 ) + ' ' + pItem->text( 1 ) + ' ' + pItem->text( 2 );
            const bool bMatch = std::all_of( Words.begin(), Words.end(), [&]( const QString &strWord )
                                             {
                                                 return strText.contains( strWord, Qt::CaseInsensitive );
                                             } );
            pItem->setHidden( !bMatch );

            if ( !pFirst && fnEnabled( pItem ) )
                pFirst = pItem;
        }

        Results.setCurrentItem( pFirst );
        pRun->setEnabled( pFirst != nullptr );
    };

    connect( &Search, &QLineEdit::textChanged, &Dialog, fnFilter );
    connect( &Results, &QTreeWidget::itemActivated, &Dialog, &QDialog::accept );
    connect( &Buttons, &QDialogButtonBox::accepted, &Dialog, &QDialog::accept );
    connect( &Buttons, &QDialogButtonBox::rejected, &Dialog, &QDialog::reject );
    fnFilter();
    Search.setFocus();

    if ( Dialog.exec() != QDialog::Accepted || !fnEnabled( Results.currentItem() ) )
        return;

    UpdateActions();
    const auto pCommand = Commands.value( Results.currentItem() );

    if ( CurrentMapWindow() != pWindow || ( pMap && ( !pWindow || pWindow->Map() != pMap || &pWindow->Views()->ActiveState() != pView ) ) )
        return;

    if ( pCommand && pCommand->isEnabled() && pCommand->isVisible() )
        pCommand->trigger();
}

void CMainWindow::InitializeMenus()
{
    RegisterWindowResources();
    auto pFile = menuBar()->addMenu( "&File" );
    auto pNewAction = pFile->addAction( "&New" );
    pNewAction->setShortcut( QKeySequence( "Ctrl+N" ) );
    connect( pNewAction, &QAction::triggered, this, &CMainWindow::NewMap );
    InitializeFileCommands( pFile );
    InitializeCompileCommands( pFile );
    InitializeRecoveryCommands( pFile );
    MapAction( pFile, "&Close", QKeySequence( "Shift+Esc" ), []( CMapWindow &Window )
               {
                   Window.close();
               } );

    pFile->addSeparator();
    connect( pFile->addAction( "E&xit" ), &QAction::triggered, this, &QWidget::close );

    auto pEdit = menuBar()->addMenu( "&Edit" );
    const auto fnHistory = [this]( CMapWindow &Window, auto Move )
    {
        auto &Map = *Window.Map();
        Map.Editing.Cancel();

        if ( Map.Editing.RestoreBoxSelection( Move == &CDocument::Redo ) )
        {
            UpdateActions();

            return;
        }

        const bool bTerrain = Map.Tool == ViewTool::Terrain;
        const auto Partial = bTerrain ? PartialTerrainGroups( Map.Document, Map.Editing.GetSelection() ) : std::set<ObjectID_t>{};

        if ( const auto ResultValue = ( Map.Document.*Move )() )
        {
            std::optional<std::set<ObjectID_t>> Selected;

            if ( bTerrain && ResultValue->bMetadataChanged )
                Selected = TerrainSelectionAfterEdit( Map.Document, *ResultValue, Map.Editing.GetSelection(), Partial );

            RefreshDocument( Map.Document, *ResultValue );

            if ( Selected && *Selected != Map.Editing.GetSelection() )
                SetMapSelection( Map, *Selected, Map.PointSelection );
        }
    };

    m_pUndo = MapAction( pEdit, "&Undo", QKeySequence( "Ctrl+Z" ), [fnHistory]( CMapWindow &Window )
                         {
                             fnHistory( Window, &CDocument::Undo );
                         } );

    m_pRedo = MapAction( pEdit, "&Redo", QKeySequence( "Ctrl+Y" ), [fnHistory]( CMapWindow &Window )
                         {
                             fnHistory( Window, &CDocument::Redo );
                         } );

    InitializeEditCommands( pEdit );
    m_pFlipDecal = MapAction( pEdit, tr( "Flip Decal on Host Face" ), {}, [this]( CMapWindow &Window )
                              {
                                  FlipSelectedDecal( *Window.Map() );
                              } );

    m_pFlipDecal->setToolTip( tr( "Mirror the host face texture and its decals horizontally around the selected decal" ) );
    m_pClearSelection = MapAction( pEdit, "Clear Selection", QKeySequence( "Shift+Q" ), [this]( CMapWindow &Window )
                                   {
                                       auto &Map = *Window.Map();

                                       if ( Map.Tool == ViewTool::Face )
                                       {
                                           ClearFaceSelection( Map );
                                       }
                                       else if ( Map.Tool == ViewTool::Vertex && Map.Editing.VertexScaleActive() )
                                       {
                                           Map.Editing.EndVertexScale();
                                       }
                                       else if ( Map.Tool == ViewTool::Vertex && Map.Editing.HasVertexSelection() )
                                       {
                                           Map.Editing.ClearVertexSelection();
                                       }
                                       else
                                       {
                                           Map.Editing.Cancel();
                                           SetMapSelection( Map, {}, {} );
                                       }
                                   } );

    m_pClearSelection->setShortcuts( { QKeySequence( Qt::Key_Escape ), QKeySequence( "Shift+Q" ) } );

    auto pMap = menuBar()->addMenu( "&Map" );
    auto pMapOptions = new QMenu( tr( "More Map Options" ), pMap );
    auto fnGridCommand = [this]( auto fnChange )
    {
        return [this, fnChange]( CMapWindow &Window )
        {
            fnChange( *Window.Views() );
            const auto &State = Window.Views()->ActiveState();

            for ( auto pSibling : Windows( Window.Map().get() ) )
                if ( pSibling != &Window )
                    pSibling->Views()->SetGridSettings( State.nGridSize, State.bGridVisible, State.bSnapEnabled );
        };
    };

    m_pSnap = MapAction( pMap, "Snap to Grid", QKeySequence( "Shift+W" ),
                         fnGridCommand( []( MapViews &Views )
                                        {
                                            Views.ToggleSnap();
                                        } ) );
    m_pGrid = MapAction( pMap, "Show Grid", QKeySequence( "Shift+R" ),
                         fnGridCommand( []( MapViews &Views )
                                        {
                                            Views.ToggleGrid();
                                        } ) );
    m_pGrid->setCheckable( true );
    m_pSnap->setCheckable( true );

    auto fnViewToggle = [this]( QMenu *pMenu, const QString &strLabel, const char *pszName, bool ViewPreferences_t::*pMember )
    {
        auto pAction = pMenu->addAction( strLabel );
        pAction->setObjectName( pszName );
        pAction->setCheckable( true );
        pAction->setChecked( m_Options.Views.*pMember );
        connect( pAction, &QAction::toggled, this, [this, pMember]( bool bChecked )
                 {
                     m_Options.Views.*pMember = bChecked;
                     m_Options.Save( m_Settings );
                     SetPreferences();
                 } );

        return pAction;
    };

    auto pSnapToVertex = fnViewToggle( pMap, tr( "Snap to Vertex" ), "SnapToVertex", &ViewPreferences_t::bSnapToVertex );
    SetToolbarIcon( pSnapToVertex, "snap-to-vertex" );
    BindGestureTip( *pSnapToVertex, "drag.snap", tr( "Snap new geometry and moving handles to nearby brush vertices. Hold %1 to bypass snapping." ) );

    auto pSnapToEdge = fnViewToggle( pMap, tr( "Snap to Edge" ), "SnapToEdge", &ViewPreferences_t::bSnapToEdge );
    SetToolbarIcon( pSnapToEdge, "snap-to-edge" );
    pSnapToEdge->setToolTip( tr( "Snap to Edge" ) );

    auto pGridMenu = pMap->addMenu( "Grid Settings" );
    auto pSmaller = MapAction( pGridMenu, "Smaller Grid", QKeySequence( "[" ),
                               fnGridCommand( []( MapViews &Views )
                                              {
                                                  Views.AdjustGrid( -1 );
                                              } ) );
    auto pLarger = MapAction( pGridMenu, "Larger Grid", QKeySequence( "]" ),
                              fnGridCommand( []( MapViews &Views )
                                             {
                                                 Views.AdjustGrid( 1 );
                                             } ) );
    auto fnSelectionSwitch = [this, pMapOptions]( const char *pszLabel, bool ViewPreferences_t::*pMember )
    {
        auto pAction = MapAction( pMapOptions, pszLabel, {}, [this, pMember]( CMapWindow & )
                                  {
                                      m_Options.Views.*pMember = !( m_Options.Views.*pMember );
                                      m_Options.Save( m_Settings );
                                      SetPreferences();
                                  } );

        pAction->setCheckable( true );

        return pAction;
    };

    m_pSelectByHandles = fnSelectionSwitch( "Select by Handles", &ViewPreferences_t::bSelectByHandles );
    m_pAutomaticSelection = fnSelectionSwitch( "Auto-selection", &ViewPreferences_t::bAutomaticSelection );
    pMap->addSeparator();
    InitializeDiagnosticCommands( pMap );
    pMap->addSeparator();
    MapAction( pMap, "Map Properties...", {}, [this]( CMapWindow &Window )
               {
                   EditMapProperties( Window );
               } );

    pMap->addSeparator();

    auto pView = menuBar()->addMenu( "&View" );
    auto pPlaneMenu = pView->addMenu( tr( "Workplane" ) );
    pPlaneMenu->setObjectName( "ViewWorkplaneMenu" );
    MapAction( pPlaneMenu, tr( "Pick Workplane for 2D Views" ), QKeySequence( "Ctrl+P" ), []( CMapWindow &Window )
               {
                   Window.Views()->StartWorkplanePick();
               } );

    MapAction( pPlaneMenu, tr( "Reset to World Axes" ), {}, []( CMapWindow &Window )
               {
                   auto &Editing = Window.Map()->Editing;
                   auto Settings = Editing.ConstructionSettings();

                   // Peter: Older maps may have locked the plane in the retired construction dialog.
                   if ( Settings.bLocked )
                   {
                       Settings.bLocked = false;
                       Editing.ConfigureConstruction( Settings );
                   }

                   Editing.ClearWorkplane();
               } );

    m_pWorkplaneGrid = MapAction( pPlaneMenu, tr( "Show Workplane Grid" ), {}, []( CMapWindow &Window )
                                  {
                                      Window.Views()->ToggleWorkplaneGrid();
                                  } );
    m_pWorkplaneGrid->setCheckable( true );

    auto pGizmoMenu = pView->addMenu( tr( "3D Gizmo" ) );
    m_pGizmoMenu = pGizmoMenu->menuAction();
    m_pShowGizmo = fnViewToggle( pGizmoMenu, tr( "Gizmo" ), "ShowGizmo", &ViewPreferences_t::bShowGizmo );
    auto pHandles = fnViewToggle( pGizmoMenu, tr( "Handles" ), "ShowHandles", &ViewPreferences_t::bShowHandles );
    auto pThrough = fnViewToggle( pMap, tr( "Select Through" ), "SelectThrough", &ViewPreferences_t::bSelectThrough );
    SetToolbarIcon( m_pShowGizmo, "gizmo" );
    SetToolbarIcon( pHandles, "show-handles" );
    SetToolbarIcon( pThrough, "select-through" );
    m_pShowGizmo->setToolTip( tr( "Show Gizmo" ) );
    pHandles->setToolTip( tr( "Show Box Handles" ) );
    pThrough->setToolTip( tr( "Include occluded objects in selection" ) );
    pGizmoMenu->addSeparator();
    auto pGizmoGroup = new QActionGroup( pGizmoMenu );
    const auto fnGizmoAction = [&]( const QString &strLabel, GizmoMode Mode )
    {
        auto pAction = MapAction( pGizmoMenu, strLabel, {}, [this, Mode]( CMapWindow &Window )
                                  {
                                      if ( !m_Options.Views.bWorldBuilding )
                                          return;

                                      m_pShowGizmo->setChecked( true );

                                      if ( Mode == GizmoMode::Pivot )
                                          SetMapTool( Window, ViewTool::Selection );

                                      Window.Map()->Editing.SetGizmoMode( Mode );
                                  } );
        pAction->setCheckable( true );
        pGizmoGroup->addAction( pAction );

        return pAction;
    };

    m_pGizmoMove = fnGizmoAction( tr( "Move" ), GizmoMode::Move );
    m_pGizmoRotate = fnGizmoAction( tr( "Rotate" ), GizmoMode::Rotate );
    m_pGizmoScale = fnGizmoAction( tr( "Scale" ), GizmoMode::Scale );
    m_pGizmoPivot = fnGizmoAction( tr( "Pivot" ), GizmoMode::Pivot );
    m_BuildingActions = { m_pGizmoMenu, m_pGizmoMove, m_pGizmoRotate, m_pGizmoScale, m_pGizmoPivot, m_pShowGizmo, pHandles,
                          m_pWorkplaneGrid, pSnapToEdge, pThrough };

    m_pGizmoMove->setChecked( true );

    auto pViewOptions = new QMenu( tr( "More View Options" ), pView );
    m_pElements = pView->addMenu( "Screen Elements" );
    pView->addSeparator();
    auto pViewportMode = pView->addMenu( tr( "Viewport Mode" ) );
    MapAction( pViewportMode, "2D X/Y", {}, []( CMapWindow &W )
               {
                   W.Views()->SetProjection( Projection::Top );
               } );

    MapAction( pViewportMode, "2D Y/Z", {}, []( CMapWindow &W )
               {
                   W.Views()->SetProjection( Projection::Front );
               } );

    MapAction( pViewportMode, "2D X/Z", {}, []( CMapWindow &W )
               {
                   W.Views()->SetProjection( Projection::Side );
               } );

    pViewportMode->addSeparator();
    MapAction( pViewportMode, "3D Wireframe", {}, []( CMapWindow &W )
               {
                   W.Views()->SetDisplayMode( DisplayMode::Wireframe );
               } );

    MapAction( pViewportMode, "3D Filled Polygons", {}, []( CMapWindow &W )
               {
                   W.Views()->SetDisplayMode( DisplayMode::Flat );
               } );

    MapAction( pViewportMode, "3D Textured Polygons", {}, []( CMapWindow &W )
               {
                   W.Views()->SetDisplayMode( DisplayMode::Textured );
               } );

    MapAction( pViewportMode, "3D Shaded Textured Polygons", {}, []( CMapWindow &W )
               {
                   W.Views()->SetDisplayMode( DisplayMode::ShadedTextured );
               } );

    MapAction( pViewportMode, "3D Ortho Textured Shaded", {}, []( CMapWindow &W )
               {
                   W.Views()->SetDisplayMode( DisplayMode::OrthoTexturedShaded );
               } );

    MapAction( pViewportMode, "3D Lighting Preview", {}, []( CMapWindow &W )
               {
                   W.Views()->SetDisplayMode( DisplayMode::LightingPreview );
               } );

    m_pFilterTextures = fnViewToggle( pView, tr( "Texture Filtering" ), "FilterTextures", &ViewPreferences_t::bFilterTextures );
    m_pFilterTextures->setShortcut( QKeySequence( "F" ) );
    m_pFilterTextures->setAutoRepeat( false );
    m_pFilterTextures->setStatusTip( tr( "Use bilinear filtering when checked, or nearest-neighbour sampling for sharp pixels." ) );

    auto pEntities = pView->addMenu( tr( "Entity Preview" ) );
    auto pEntityPreview = fnViewToggle( pEntities, tr( "Entity Preview" ), "LiveEntityPreview", &ViewPreferences_t::bLiveEntityPreview );
    SetToolbarIcon( pEntityPreview, "entity-preview" );
    pEntityPreview->setToolTip( tr( "Entity Preview" ) );
    fnViewToggle( pEntities, tr( "Animate Models" ), "AnimateModels", &ViewPreferences_t::bAnimateModels );

    auto pShowSprites = fnViewToggle( pEntities, tr( "Show Sprites" ), "ShowEntitySprites", &ViewPreferences_t::bShowEntitySprites );
    SetToolbarIcon( pShowSprites, "show-sprites" );
    pShowSprites->setToolTip( tr( "Render Sprites in 3D View." ) );
    auto pShowBeams = fnViewToggle( pEntities, tr( "Show Beams and Lasers" ), "ShowBeams", &ViewPreferences_t::bShowBeams );
    SetToolbarIcon( pShowBeams, "show-beams" );
    auto pModels2D = fnViewToggle( pEntities, tr( "2D Models" ), "ShowModels2D", &ViewPreferences_t::bShowModels2D );
    SetToolbarIcon( pModels2D, "models-2d" );
    pModels2D->setToolTip( tr( "Display models in 2D views." ) );
    m_pPreviewMotion = MapAction( pEntities, tr( "Preview Entity Motion" ), {}, [this]( CMapWindow &Window )
                                  {
                                      auto &Map = *Window.Map();
                                      Map.Annotations.bPreviewMotion = !Map.Annotations.bPreviewMotion;

                                      if ( Map.Annotations.bPreviewMotion )
                                          Map.Annotations.dblMotionStartSeconds = EntityMotionSeconds();

                                      UpdatePointEntities( Map );
                                  } );

    m_pPreviewMotion->setCheckable( true );
    SetToolbarIcon( m_pPreviewMotion, "entity-motion" );
    m_pPreviewScript = MapAction( pEntities, tr( "Preview Scripted Sentence..." ), {}, [this]( CMapWindow &Window )
                                  {
                                      const auto pMap = Window.Map();
                                      const auto *pScript = pMap->SelectedEntity ? pMap->Document.FindEntity( *pMap->SelectedEntity ) : nullptr;

                                      if ( !pScript || !IsScriptedSentence( *pScript ) )
                                          return;

                                      if ( m_pScriptDialog )
                                          m_pScriptDialog->close();

                                      m_pScriptMap = pMap;
                                      m_pScriptDialog = ShowSentencePreview( *this, *pMap, *pScript, m_GameProfiles.Find( pMap->strProfileID ) );
                                  } );

    m_pPreviewScript->setObjectName( "PreviewScriptedSentence" );

    pView->addAction( tr( "Viewport Colours..." ), this, [this]
                      {
                          if ( !m_Options.EditViewColors( this, m_Settings ) )
                              return;

                          m_Options.Save( m_Settings );
                          SetPreferences();
                          std::set<OpenMap_t *> Updated;

                          for ( auto pWindow : Windows() )
                          {
                              auto &Map = *pWindow->Map();

                              if ( !Map.Annotations.LeakPoints.empty() && Updated.insert( &Map ).second )
                                  UpdateAnnotationViews( Map );
                          }
                      } );

    auto pBrushVisibility = pView->addMenu( tr( "Brush Visibility" ) );
    auto pMaterials = pView->addMenu( tr( "Materials" ) );
    auto pMaterialBar = addToolBar( tr( "Camera Materials" ) );
    pMaterialBar->setObjectName( "Camera Materials" );
    const auto fnCameraSwitch = [&]( QMenu *pMenu, const char *pszTitle, const char *pszName, const char *pszIcon, bool ViewPreferences_t::*pMember )
    {
        auto pAction = fnViewToggle( pMenu, tr( pszTitle ), pszName, pMember );
        SetToolbarIcon( pAction, pszIcon );
        pMaterialBar->addAction( pAction );

        return pAction;
    };

    auto pTransparent = fnCameraSwitch( pBrushVisibility, "Transparent Tool Textures", "TransparentToolTextures", "transparent-tools", &ViewPreferences_t::bTransparentToolTextures );
    pTransparent->setToolTip( tr( "Preview texture transparency" ) );
    fnCameraSwitch( pBrushVisibility, "Brush Entity Opacity", "BrushEntityOpacity", "brush-entity-opacity", &ViewPreferences_t::bBrushEntityOpacity );
    fnCameraSwitch( pBrushVisibility, "Show HINT and SKIP Brushes", "ShowHintSkip", "hint-skip", &ViewPreferences_t::bShowHintSkip );
    fnCameraSwitch( pBrushVisibility, "Show Trigger Brushes", "ShowTriggers", "trigger-brushes", &ViewPreferences_t::bShowTriggers );
    fnCameraSwitch( pBrushVisibility, "Show Clip Brushes", "ShowClip", "clip-brushes", &ViewPreferences_t::bShowClip );
    m_pNullFaces = fnCameraSwitch( pBrushVisibility, "Show NULL Faces", "ShowNullFaces", "null-faces", &ViewPreferences_t::bShowNullFaces );
    m_pTransparentNullFaces = fnCameraSwitch( pBrushVisibility, "Transparent NULL Faces", "TransparentNullFaces", "null-faces", &ViewPreferences_t::bTransparentNullFaces );
    auto pSkyPreview = fnCameraSwitch( pMaterials, "Sky Preview", "SkyPreview", "sky-preview", &ViewPreferences_t::bPreviewSky );
    pSkyPreview->setToolTip( tr( "Render Skybox" ) );
    fnCameraSwitch( pMaterials, "Animate Materials", "AnimateMaterials", "animate-textures", &ViewPreferences_t::bAnimateMaterials );
    fnCameraSwitch( pBrushVisibility, "Show Selection Outline Through Walls", "SelectionOutline", "selection-outline", &ViewPreferences_t::bSelectionOutline );
    m_pElements->addAction( pMaterialBar->toggleViewAction() );

    pMaterials->addSeparator();
    auto pScaleLock = fnViewToggle( pMaterials, tr( "Scaling Texture Lock" ), "ScaleTextureLock", &ViewPreferences_t::bScaleTextureLock );
    pScaleLock->setIconText( "<tl>" );
    pScaleLock->setToolTip( tr( "Scaling Texture Lock" ) );
    pView->addSeparator();
    m_pCameraGrid = MapAction( pViewOptions, "Show 3D Grid", {}, []( CMapWindow &W )
                               {
                                   W.Views()->ToggleCameraGrid();
                               } );

    m_pCameraGrid->setCheckable( true );
    m_pAutosize = MapAction( pView, "Autosize 4 Views", QKeySequence( "Ctrl+A" ), []( CMapWindow &W )
                             {
                                 W.Views()->Equalize();
                             } );

    m_pMaximize = MapAction( pViewOptions, "Maximize/Restore View", QKeySequence( "Shift+Z" ), []( CMapWindow &W )
                             {
                                 W.Views()->ToggleMaximized();
                             } );

    m_pCenter = MapAction( pView, "Center Views on Selection", QKeySequence( "Ctrl+E" ), [this]( CMapWindow &W )
                           {
                               CenterMapSelection( W );
                           } );

    m_pCenterCamera = MapAction( pView, tr( "Center 3D Camera on Selection" ), QKeySequence( "Ctrl+Shift+E" ), [this]( CMapWindow &Window )
                                 {
                                     CenterCameraSelection( *Window.Map() );
                                 } );

    pView->addSeparator();
    InitializeAnnotationCommands( pMap, pView, pMapOptions );
    pView->addSeparator();
    InitializeOrganizationCommands( pEdit, pView, pViewOptions );
    pMap->addSeparator();
    pMap->addMenu( pMapOptions );
    pView->addSeparator();
    pView->addMenu( pViewOptions );

    auto pToolsMenu = menuBar()->addMenu( "&Tools" );
    auto pMoreTools = new QMenu( tr( "More Tools" ), pToolsMenu );
    InitializeGeometryCommands( pToolsMenu, pMoreTools );
    m_BuildingActions.append( m_pThreePointClip );
    pToolsMenu->addSeparator();
    pToolsMenu->addActions( { m_pGroupObjects, m_pUngroupObjects } );
    pToolsMenu->addSeparator();
    InitializeEntityCommands( pEdit, pToolsMenu );
    pToolsMenu->addSeparator();

    auto pGroup = new QActionGroup( this );
    auto fnTool = [&]( const char *pszText, const char *pszShortcut, ViewTool Type )
    {
        const bool bGeometry = Type == ViewTool::Clip || Type == ViewTool::Vertex;
        const bool bToggle = Type == ViewTool::Face || Type == ViewTool::Extrude;
        auto pAction = MapAction( bToggle ? pToolsMenu : nullptr, pszText, QKeySequence( pszShortcut ), [this, Type, bGeometry, bToggle]( CMapWindow &W )
                                  {
                                      if ( bGeometry && W.Map()->Tool == Type )
                                          W.Map()->Editing.CycleGeometryMode();
                                      else if ( bToggle && W.Map()->Tool == Type )
                                          SetMapTool( W, ViewTool::Selection );
                                      else
                                          SetMapTool( W, Type );
                                  } );

        pAction->setCheckable( true );

        if ( bGeometry || bToggle )
            pAction->setAutoRepeat( false );

        pGroup->addAction( pAction );
        m_Tools.at( static_cast<std::size_t>( Type ) ) = pAction;
    };

    fnTool( "Selection", "Shift+S", ViewTool::Selection );
    fnTool( "Magnify", "Shift+G", ViewTool::Magnify );
    fnTool( "Camera", "Shift+C", ViewTool::Camera );
    MapAction( pToolsMenu, tr( "Polygon" ), {}, [this]( CMapWindow &Window )
               {
                   Window.Map()->Editing.SetBlockShape( BlockShape::Polygon );
                   SetMapTool( Window, ViewTool::Block );
               } );

    fnTool( "Block", "Shift+B", ViewTool::Block );
    fnTool( "Texture Application", "Shift+A", ViewTool::Face );
    fnTool( "Extrude Face", "", ViewTool::Extrude );
    m_BuildingActions.append( m_Tools.at( static_cast<std::size_t>( ViewTool::Extrude ) ) );
    fnTool( "Entity", "Shift+E", ViewTool::Entity );
    fnTool( "Clip", "Shift+X", ViewTool::Clip );
    fnTool( "Vertex", "Shift+V", ViewTool::Vertex );
    fnTool( "Terrain", "", ViewTool::Terrain );
    fnTool( "Decal", "Shift+D", ViewTool::Decal );
    fnTool( "Cordon Bounds", "", ViewTool::Cordon );
    m_pApplyTexture = MapAction( nullptr, "Apply Current Texture", QKeySequence( "Shift+T" ),
                                 [this]( CMapWindow &W )
                                 {
                                     ApplyCurrentTexture( W );
                                 } );
    InitializeTextureCommands( pToolsMenu, pMoreTools );
    InitializeTransformCommands( pToolsMenu );

    m_pDefaultTextureAlignment = new QAction( "Face Alignment for New Textures", this );
    m_pDefaultTextureAlignment->setObjectName( "DefaultTextureAlignment" );
    m_pDefaultTextureAlignment->setCheckable( true );
    m_pDefaultTextureAlignment->setChecked( m_Options.bFaceAlignedNewTextures );
    const auto fnDescribeAlignment = [this]( bool bFaceAligned )
    {
        m_pDefaultTextureAlignment->setIconText( bFaceAligned ? "Face align" : "World align" );
        m_pDefaultTextureAlignment->setText( bFaceAligned ? "New Textures · Face" : "New Textures · World" );
        SetToolbarIcon( m_pDefaultTextureAlignment, bFaceAligned ? "face-align" : "world-align" );
    };

    fnDescribeAlignment( m_Options.bFaceAlignedNewTextures );
    connect( m_pDefaultTextureAlignment, &QAction::toggled, this, [this, fnDescribeAlignment]( bool bFaceAligned )
             {
                 m_Options.bFaceAlignedNewTextures = bFaceAligned;
                 fnDescribeAlignment( bFaceAligned );
                 m_Options.Save( m_Settings );

                 for ( auto pWindow : Windows() )
                     pWindow->Map()->Editing.SetFaceAlignmentForNewTextures( bFaceAligned );
             } );

    pToolsMenu->addSeparator();
    InitializePrefabCommands( pToolsMenu, pMoreTools );
    InitializeGameCommands( pMoreTools );
    pToolsMenu->addSeparator();
    pToolsMenu->addMenu( pMoreTools );
    pToolsMenu->addSeparator();
    connect( pToolsMenu->addAction( "&Options..." ), &QAction::triggered, this, &CMainWindow::ShowOptions );

    m_pWindowMenu = menuBar()->addMenu( "&Window" );
    MapAction( m_pWindowMenu, "New Window", {}, [this]( CMapWindow & )
               {
                   NewView();
               } );

    MapAction( m_pWindowMenu, "Cascade", {}, [this]( CMapWindow & )
               {
                   m_pArea->cascadeSubWindows();
               } );

    MapAction( m_pWindowMenu, "Tile", {}, [this]( CMapWindow & )
               {
                   m_pArea->tileSubWindows();
               } );

    MapAction( m_pWindowMenu, "Arrange Icons", {}, [this]( CMapWindow & )
               {
                   ArrangeIcons();
               } );

    m_pWindowMenu->addSeparator();
    auto pSave = MapAction( m_pWindowMenu, "Save Window State", {}, [this]( CMapWindow & )
                            {
                                SaveMapLayout();
                            } );

    m_pLoadLayout = MapAction( m_pWindowMenu, "Load Window State", {}, [this]( CMapWindow &W )
                               {
                                   auto pM = W.Map();

                                   if ( !LoadMapLayout( pM ) )
                                       QMessageBox::warning( this, "Window State", "The saved window configuration could not be loaded." );
                               } );

    m_pWindowMenu->addSeparator();
    connect( m_pWindowMenu, &QMenu::aboutToShow, this, &CMainWindow::UpdateWindowList );

    auto pHelp = menuBar()->addMenu( "&Help" );
    m_DocumentMenus = { pEdit->menuAction(), pMap->menuAction(), pView->menuAction(), m_pWindowMenu->menuAction() };

    auto pFind = pHelp->addAction( tr( "Find Action..." ) );
    connect( pFind, &QAction::triggered, this, [this, pFind]
             {
                 FindAction( pFind );
             } );

    auto pTopics = pHelp->addAction( "Help Topics" );
    pTopics->setShortcut( QKeySequence( "F1" ) );
    connect( pTopics, &QAction::triggered, this, &CMainWindow::ShowHelp );
    connect( pHelp->addAction( tr( "Open Crash Reports Folder" ) ), &QAction::triggered, this, [this]
             {
                 const auto strPath = ReportDirectory();

                 if ( strPath.isEmpty() || !QDir().mkpath( strPath ) || !QDesktopServices::openUrl( QUrl::fromLocalFile( strPath ) ) )
                     QMessageBox::warning( this, "Claw", tr( "Cannot open the crash reports folder." ) );
             } );
    connect( pHelp->addAction( tr( "About Claw" ) ), &QAction::triggered, this, [this]
             {
                 ShowAboutDialog( *this );
             } );

    m_pGrid->setIconText( "Grid" );
    m_pCameraGrid->setIconText( "3D grid" );
    pSmaller->setIconText( "Grid -" );
    pLarger->setIconText( "Grid +" );
    pSave->setIconText( "Save views" );
    m_pLoadLayout->setIconText( "Load views" );
    m_pMapViewBar = addToolBar( "Map View" );
    const auto fnAddIcon = []( QToolBar *pBar, QAction *pAction, const char *pszName )
    {
        SetToolbarIcon( pAction, pszName );
        pBar->addAction( pAction );
    };

    fnAddIcon( m_pMapViewBar, m_pGrid, "grid" );
    fnAddIcon( m_pMapViewBar, m_pCameraGrid, "3d-grid" );
    fnAddIcon( m_pMapViewBar, pSmaller, "grid-smaller" );
    fnAddIcon( m_pMapViewBar, pLarger, "grid-larger" );
    m_pMapViewBar->addSeparator();
    auto pCordonBounds = m_Tools.at( static_cast<std::size_t>( ViewTool::Cordon ) );
    fnAddIcon( m_pMapViewBar, m_pCordonEnabled, "cordon-toggle" );
    fnAddIcon( m_pMapViewBar, pCordonBounds, "cordon-bounds" );
    m_pCordonEnabled->setToolTip( tr( "Toggle Cordon State" ) );
    pCordonBounds->setToolTip( tr( "Draw Cordon Bounds" ) );
    m_pMapViewBar->addSeparator();
    fnAddIcon( m_pMapViewBar, pSave, "save-views" );
    fnAddIcon( m_pMapViewBar, m_pLoadLayout, "load-views" );

    auto pPreviewBar = addToolBar( tr( "Entity Preview" ) );
    pPreviewBar->setObjectName( "Entity Preview" );
    pPreviewBar->addAction( pEntityPreview );
    pPreviewBar->addAction( pShowSprites );
    pPreviewBar->addAction( pShowBeams );
    pPreviewBar->addAction( pModels2D );
    pPreviewBar->addAction( m_pPreviewMotion );
    SetToolbarIcon( m_pShowConnections, "connections" );
    pPreviewBar->addAction( m_pShowConnections );
    SetToolbarIcon( m_pManagerConnections, "multi-manager" );
    pPreviewBar->addAction( m_pManagerConnections );

    for ( auto pBar : { pPreviewBar, pMaterialBar } )
    {
        pBar->setIconSize( QSize( 16, 16 ) );
        pBar->setToolButtonStyle( Qt::ToolButtonIconOnly );

        for ( auto pAction : pBar->actions() )
            pBar->widgetForAction( pAction )->setAccessibleName( pAction->text().remove( '&' ) );
    }

    m_pElements->addAction( pPreviewBar->toggleViewAction() );

    m_pHideSelected->setIconText( "Hide" );
    m_pIgnoreGroups->setIconText( "ig" );
    m_pIgnoreGroups->setToolTip( tr( "Ignore Groups" ) );
    m_pSelectByHandles->setIconText( "Handles" );
    m_pAutomaticSelection->setIconText( "Auto-select" );
    m_pOperations = addToolBar( "Map Operations" );
    fnAddIcon( m_pOperations, m_pCut, "cut" );
    fnAddIcon( m_pOperations, m_pCopy, "copy" );
    fnAddIcon( m_pOperations, m_pPaste, "paste" );
    fnAddIcon( m_pOperations, m_pUndo, "undo" );
    fnAddIcon( m_pOperations, m_pRedo, "redo" );
    m_pOperations->addSeparator();
    m_pOperations->addAction( m_pIgnoreGroups );
    fnAddIcon( m_pOperations, m_pHideSelected, "hide" );
    fnAddIcon( m_pOperations, m_pSelectByHandles, "handles" );
    fnAddIcon( m_pOperations, m_pAutomaticSelection, "auto-select" );
    m_pTextureLock->setIconText( tr( "tl" ) );
    m_pOperations->addAction( m_pTextureLock );
    m_pOperations->addAction( pScaleLock );
    auto pUVLock = fnViewToggle( pMaterials, tr( "Lock UV coordinates during vertex manipulation" ), "VertexUVLock", &ViewPreferences_t::bVertexUVLock );
    pUVLock->setShortcut( QKeySequence( "Ctrl+Alt+L" ) );
    fnAddIcon( m_pOperations, pUVLock, "uv-lock" );
    m_pOperations->addAction( pSnapToVertex );
    m_pOperations->addAction( m_pDefaultTextureAlignment );

    if ( auto pPivot = findChild<QAction *>( "EditPivot" ) )
    {
        fnAddIcon( m_pOperations, pPivot, "edit-pivot" );

        auto pButton = m_pOperations->widgetForAction( pPivot );
        pButton->setContextMenuPolicy( Qt::CustomContextMenu );
        connect( pButton, &QWidget::customContextMenuRequested, this, [this]
                 {
                     if ( auto pWindow = CurrentMapWindow() )
                         pWindow->Map()->Editing.SetPivot( {} );
                 } );

        pPivot->setToolTip( tr( "Enable Pivot" ) );
    }

    fnAddIcon( m_pOperations, m_pRunMapAction, "run-map" );

    auto pVisibility = addToolBar( tr( "Object Visibility" ) );
    pVisibility->setObjectName( "Object Visibility" );
    pVisibility->setIconSize( QSize( 16, 16 ) );
    int iVisibilityIndex = 0;

    for ( auto pAction : { m_pMoveToGroup, m_pHideUnselected, m_pQuickHide, m_pQuickHideUnselected, m_pRestoreHidden } )
    {
        pAction->setIcon( VisibilityIcon( iVisibilityIndex++, m_Options.Theme == EditorTheme::Dark ) );
        pAction->setToolTip( pAction->text() + ( pAction->shortcut().isEmpty() ? QString{} : QStringLiteral( " (%1)" ).arg( pAction->shortcut().toString() ) ) );
        pVisibility->addAction( pAction );
    }

    m_pElements->addAction( pVisibility->toggleViewAction() );
    addToolBarBreak( Qt::TopToolBarArea );
    addToolBar( Qt::TopToolBarArea, pMaterialBar );
    addToolBar( Qt::TopToolBarArea, pPreviewBar );

    auto pTransforms = addToolBar( tr( "Transform Objects" ) );

    fnAddIcon( pTransforms, m_pTransform, "transform" );
    pTransforms->addSeparator();

    for ( auto pAction : m_AlignmentActions )
    {
        pAction->setToolTip( tr( "Align selected objects - %1" ).arg( pAction->text() ) );
        pTransforms->addAction( pAction );
    }

    pTransforms->addSeparator();
    pTransforms->addActions( m_PlanarActions );
    pTransforms->addSeparator();
    fnAddIcon( pTransforms, m_pMerge, "merge" );

    m_pBuildingBar = addToolBar( tr( "3D World Building" ) );
    m_pBuildingBar->addAction( m_pShowGizmo );
    m_pBuildingBar->addAction( pHandles );

    auto pAxes = fnViewToggle( pGizmoMenu, tr( "Local" ), "LocalAxes", &ViewPreferences_t::bLocalAxes );
    SetToolbarIcon( pAxes, "local-axes" );
    pAxes->setToolTip( tr( "Switch between local and world axes" ) );
    m_pBuildingBar->addAction( pAxes );
    m_BuildingActions.append( pAxes );

    pGizmoMenu->addSeparator();
    const auto fnAxis = [&]( const char *pszAxis, const char *pszName, bool ViewPreferences_t::*pMember )
    {
        auto pAxis = fnViewToggle( pGizmoMenu, tr( pszAxis ), pszName, pMember );
        pAxis->setToolTip( tr( "Lock to %1 coordinates" ).arg( pszAxis ) );
        m_pBuildingBar->addAction( pAxis );
        m_BuildingActions.append( pAxis );
    };

    fnAxis( "X", "AxisX", &ViewPreferences_t::bAxisX );
    fnAxis( "Y", "AxisY", &ViewPreferences_t::bAxisY );
    fnAxis( "Z", "AxisZ", &ViewPreferences_t::bAxisZ );

    // Peter: The Map action and its original grid icon stay available when the camera toolbar is hidden.
    auto pGridButton = m_pBuildingBar->addAction( m_pSnap->text() );
    pGridButton->setProperty( "sharedMapAction", true );
    SetToolbarIcon( pGridButton, "snap-to-grid" );
    pGridButton->setToolTip( m_pSnap->toolTip() );
    connect( m_pSnap, &QAction::changed, pGridButton, [this, pGridButton]
             {
                 pGridButton->setToolTip( m_pSnap->toolTip() );
             } );
    pGridButton->setCheckable( true );
    pGridButton->setChecked( m_pSnap->isChecked() );
    connect( pGridButton, &QAction::triggered, m_pSnap, &QAction::trigger );
    connect( m_pSnap, &QAction::toggled, pGridButton, &QAction::setChecked );
    m_BuildingActions.append( pGridButton );

    m_pBuildingBar->addAction( pSnapToEdge );
    m_pBuildingBar->addAction( pThrough );

    m_pToolPalette = new QToolBar( "Map Tools", this );
    addToolBar( Qt::LeftToolBarArea, m_pToolPalette );
    m_Tools.at( static_cast<std::size_t>( ViewTool::Selection ) )->setIconText( "Select" );
    m_Tools.at( static_cast<std::size_t>( ViewTool::Magnify ) )->setIconText( "Zoom" );
    m_pApplyTexture->setIconText( "Apply" );
    const auto fnAddTool = [&]( ViewTool Type, const char *pszName )
    {
        fnAddIcon( m_pToolPalette, m_Tools.at( static_cast<std::size_t>( Type ) ), pszName );
    };

    fnAddTool( ViewTool::Selection, "selection" );
    fnAddTool( ViewTool::Magnify, "magnify" );
    fnAddTool( ViewTool::Camera, "camera" );
    m_pToolPalette->addSeparator();
    fnAddTool( ViewTool::Entity, "entity" );
    fnAddTool( ViewTool::Block, "block" );
    fnAddTool( ViewTool::Face, "face" );
    fnAddIcon( m_pToolPalette, m_pApplyTexture, "apply-texture" );
    m_pToolPalette->addSeparator();
    fnAddTool( ViewTool::Decal, "decal" );
    fnAddTool( ViewTool::Clip, "clip" );
    fnAddTool( ViewTool::Vertex, "vertex" );
    m_pToolPalette->addSeparator();
    fnAddTool( ViewTool::Terrain, "terrain" );
    m_Tools.at( static_cast<std::size_t>( ViewTool::Terrain ) )->setToolTip( tr( "Sculpt selected terrain patches or brushes with exactly six faces" ) );

    m_pTerrainPanel = new QDialog( this, Qt::Tool );
    m_pTerrainPanel->setObjectName( "TerrainPanel" );
    m_pTerrainPanel->setWindowTitle( tr( "Terrain" ) );
    m_pTerrainPanel->setAttribute( Qt::WA_ShowWithoutActivating );

    auto pPanelLayout = new QVBoxLayout( m_pTerrainPanel );
    pPanelLayout->setSizeConstraint( QLayout::SetFixedSize );

    auto pAxisRow = new QHBoxLayout;
    pPanelLayout->addLayout( pAxisRow );
    pAxisRow->addWidget( new QLabel( tr( "Drag axis" ), m_pTerrainPanel ) );
    const auto fnPanelButton = [&]( QAction *pAction, const QString &strName, const QString &strCaption )
    {
        auto pButton = new QToolButton( m_pTerrainPanel );
        pButton->setObjectName( "TerrainAxis" + strName );
        pButton->setDefaultAction( pAction );
        pButton->setText( strCaption );
        pButton->setAccessibleName( pAction->text() );
        pButton->setFocusPolicy( Qt::NoFocus );
        pAxisRow->addWidget( pButton );
    };

    auto pAxisGroup = new QActionGroup( m_pTerrainPanel );
    m_pTerrainFaceAxis = pAxisGroup->addAction( tr( "Face axis" ) );
    m_pTerrainFaceAxis->setCheckable( true );
    m_pTerrainFaceAxis->setChecked( true );
    m_pTerrainFaceAxis->setToolTip( tr( "Push or pull perpendicular to the original brush face" ) );
    fnPanelButton( m_pTerrainFaceAxis, "Face", tr( "Face" ) );
    connect( m_pTerrainFaceAxis, &QAction::triggered, this, [this]
             {
                 if ( auto pWindow = CurrentMapWindow() )
                 {
                     if ( pWindow->Map()->Tool != ViewTool::Terrain )
                         SetMapTool( *pWindow, ViewTool::Terrain );

                     pWindow->Views()->SetTerrainNormalAxis( true );
                 }
             } );

    for ( const auto &[AxisValue, strLabel] : { std::pair{ BuildAxis::X, tr( "X axis" ) }, std::pair{ BuildAxis::Y, tr( "Y axis" ) },
                                                std::pair{ BuildAxis::Z, tr( "Z axis" ) } } )
    {
        auto pAction = pAxisGroup->addAction( strLabel );
        pAction->setCheckable( true );
        const QString strLetter = QStringLiteral( "XYZ" ).at( static_cast<int>( AxisValue ) );
        pAction->setIconText( strLetter );
        fnPanelButton( pAction, strLetter, strLetter );
        m_TerrainAxes.at( static_cast<std::size_t>( AxisValue ) ) = pAction;
        connect( pAction, &QAction::triggered, this, [this, AxisValue]
                 {
                     if ( auto pWindow = CurrentMapWindow() )
                     {
                         if ( pWindow->Map()->Tool != ViewTool::Terrain )
                             SetMapTool( *pWindow, ViewTool::Terrain );

                         pWindow->Views()->SetTerrainAxis( AxisValue );
                     }
                 } );
    }

    m_pTerrainFaceAxis->setIconText( tr( "Face" ) );
    InitializeTerrainBrushControls( pPanelLayout );
    connect( m_pTerrainPanel, &QDialog::rejected, this, [this]
             {
                 m_Settings.SetValue( "Layout/terrainPanel", WindowGeometry( *m_pTerrainPanel ) );

                 if ( auto pWindow = CurrentMapWindow(); pWindow && pWindow->Map()->Tool == ViewTool::Terrain )
                     SetMapTool( *pWindow, ViewTool::Selection );
             } );

    for ( auto pBar : { m_pOperations, m_pMapViewBar, m_pToolPalette, pTransforms, m_pBuildingBar } )
    {
        const bool bLeftPalette = pBar == m_pToolPalette;
        const int iEdge = bLeftPalette ? 32 : 16;
        pBar->setObjectName( pBar->windowTitle() );
        pBar->setIconSize( QSize( iEdge, iEdge ) );
        pBar->setToolButtonStyle( Qt::ToolButtonIconOnly );

        for ( auto pAction : pBar->actions() )
        {
            if ( auto pButton = qobject_cast<QToolButton *>( pBar->widgetForAction( pAction ) ) )
            {
                if ( pAction->icon().isNull() )
                    pButton->setToolButtonStyle( Qt::ToolButtonTextOnly );

                if ( bLeftPalette )
                    pButton->setMinimumWidth( 48 );

                pButton->setFixedHeight( std::max( EditorButtonHeight( *pButton ), bLeftPalette ? 38 : 24 ) );

                if ( pAction == m_pIgnoreGroups )
                {
                    QFont Lettering = pButton->font();
                    const int nTextSize = std::max( 12, QFontInfo( Lettering ).pixelSize() );
                    Lettering.setFamilies( { QStringLiteral( "Tahoma" ), Lettering.family() } );
                    Lettering.setPixelSize( nTextSize );
                    Lettering.setHintingPreference( QFont::PreferFullHinting );
                    Lettering.setStyleStrategy( QFont::NoAntialias );
                    pButton->setFont( Lettering );
                }

                const auto fnNameButton = [pButton, pAction]
                {
                    const auto strName = pAction->text().remove( '&' );

                    if ( pButton->accessibleName() != strName )
                        pButton->setAccessibleName( strName );
                };

                fnNameButton();
                connect( pAction, &QAction::changed, pButton, fnNameButton );
            }
        }

        pBar->installEventFilter( this );
        m_pElements->addAction( pBar->toggleViewAction() );
    }
}

void CMainWindow::SeparateDockTools()
{
    for ( auto pDock : findChildren<QDockWidget *>( Qt::FindDirectChildrenOnly ) )
    {
        const auto Area = dockWidgetArea( pDock );
        const auto Tabs = tabifiedDockWidgets( pDock );

        for ( auto pTab : Tabs )
        {
            const auto bVisible = !pTab->isHidden();
            removeDockWidget( pTab );
            addDockWidget( Area, pTab, Qt::Vertical );
            pTab->setVisible( bVisible );
        }
    }
}

void CMainWindow::showEvent( QShowEvent *pEvent )
{
    QMainWindow::showEvent( pEvent );

    if ( auto pHandle = windowHandle() )
        connect( pHandle, &QWindow::windowTitleChanged, this, &CMainWindow::UpdateWindowCaption, Qt::UniqueConnection );

    UpdateWindowCaption();

    if ( !m_bCheckLegacySidebarWidth )
        return;

    m_bCheckLegacySidebarWidth = false;
    const int nOldWidth = fontMetrics().horizontalAdvance( 'M' ) * 18;

    for ( const char *pszName : { "Textures", "Filter Control", "New Objects" } )
    {
        auto pDock = findChild<QDockWidget *>( pszName, Qt::FindDirectChildrenOnly );

        if ( !pDock || pDock->isHidden() || pDock->isFloating() || dockWidgetArea( pDock ) != Qt::RightDockWidgetArea ||
             pDock->x() != m_pTextureDock->x() || pDock->width() != nOldWidth )
            return;
    }

    resizeDocks( { m_pTextureDock }, { CLASSIC_SIDEBAR_WIDTH }, Qt::Horizontal );
}

void CMainWindow::InitializeBars()
{
    auto fnDock = [this]( const char *pszTitle )
    {
        auto pBar = new QDockWidget( pszTitle, this );
        pBar->setObjectName( pszTitle );
        pBar->installEventFilter( this );

        auto pContent = new QWidget( pBar );
        pBar->setWidget( pContent );
        addDockWidget( Qt::RightDockWidgetArea, pBar );
        m_pElements->addAction( pBar->toggleViewAction() );

        return pBar;
    };

    const auto fnCompact = []( QLayout *pLayout )
    {
        pLayout->setContentsMargins( 4, 2, 4, 3 );
        pLayout->setSpacing( 3 );
    };

    const auto fnDivider = []
    {
        auto pLine = new QFrame;
        pLine->setFrameStyle( QFrame::HLine | QFrame::Sunken );
        pLine->setFixedHeight( 2 );

        return pLine;
    };

    const auto fnCommandButton = []( QAction *pAction, const QString &strCaption )
    {
        pAction->setIconText( strCaption );

        auto pButton = new QToolButton;
        pButton->setDefaultAction( pAction );
        pButton->setToolButtonStyle( Qt::ToolButtonTextOnly );
        pButton->setSizePolicy( QSizePolicy::Expanding, QSizePolicy::Fixed );

        return pButton;
    };

    auto pSelectDock = fnDock( "Selection" );
    auto pSelectButtons = new QVBoxLayout( pSelectDock->widget() );
    fnCompact( pSelectButtons );
    pSelectButtons->setSpacing( 1 );
    pSelectButtons->setAlignment( Qt::AlignTop );
    const std::array ModeLabels{ tr( "Groups" ), tr( "Objects" ), tr( "Solids" ) };

    for ( int iLoopIndex = 0; iLoopIndex < int( ModeLabels.size() ); ++iLoopIndex )
    {
        auto pButton = new QPushButton( ModeLabels[iLoopIndex] );
        pButton->setObjectName( QStringLiteral( "Select" ) + ModeLabels[iLoopIndex] );
        m_SelectionLevels[iLoopIndex] = pButton;
        pButton->setCheckable( true );
        pButton->setAutoExclusive( true );
        pSelectButtons->addWidget( pButton );
        connect( pButton, &QPushButton::clicked, this, [this, iLoopIndex]
                 {
                     if ( auto pWindow = CurrentMapWindow() )
                         SetSelectionLevel( *pWindow->Map(), iLoopIndex );
                 } );
    }

    m_pTextureDock = fnDock( "Textures" );

    auto pTextureForm = new QVBoxLayout( m_pTextureDock->widget() );
    fnCompact( pTextureForm );
    pTextureForm->addWidget( fnDivider() );

    m_pTextureGroups = new QComboBox;
    m_pTextureGroups->setObjectName( "TextureBarGroup" );
    m_pTextureGroups->setSizeAdjustPolicy( QComboBox::AdjustToMinimumContentsLengthWithIcon );

    auto pTextureGroup = new QLabel( tr( "Texture group:" ) );
    pTextureGroup->setBuddy( m_pTextureGroups );
    pTextureForm->addWidget( pTextureGroup );
    pTextureForm->addWidget( m_pTextureGroups );
    connect( m_pTextureGroups, &QComboBox::currentIndexChanged, this, [this]
             {
                 if ( auto pActive = CurrentMapWindow() )
                 {
                     pActive->Map()->strTextureGroup = m_pTextureGroups->currentData().toString();
                     UpdatePanels();
                 }
             } );

    m_pTextures = new QComboBox;
    m_pTextures->setObjectName( "CurrentTexture" );
    m_pTextures->setEditable( true );
    m_pTextures->setInsertPolicy( QComboBox::NoInsert );
    m_pTextures->setSizeAdjustPolicy( QComboBox::AdjustToMinimumContentsLengthWithIcon );
    m_pTextures->setMinimumContentsLength( 10 );

    auto pCurrentTexture = new QLabel( tr( "Current texture:" ) );
    pCurrentTexture->setBuddy( m_pTextures );
    pTextureForm->addWidget( pCurrentTexture );
    pTextureForm->addWidget( m_pTextures );

    m_pTexturePreview = new QLabel;
    m_pTexturePreview->setObjectName( "CurrentTexturePreview" );
    m_pTexturePreview->setAlignment( Qt::AlignCenter );
    m_pTexturePreview->setFrameStyle( QFrame::StyledPanel | QFrame::Sunken );
    m_pTexturePreview->setFixedSize( 138, 132 );

    pTextureForm->addWidget( m_pTexturePreview, 0, Qt::AlignCenter );

    auto pTextureButtons = new QHBoxLayout;
    m_pTextureDimensions = new QLabel;
    m_pTextureDimensions->setObjectName( "TextureBarDimensions" );
    pTextureForm->addWidget( m_pTextureDimensions, 0, Qt::AlignCenter );

    auto pBrowseTextures = new QAction( tr( "Texture Library..." ), m_pTextureDock );
    m_MapActions.push_back( pBrowseTextures );
    connect( pBrowseTextures, &QAction::triggered, this, [this]
             {
                 if ( auto pWindow = CurrentMapWindow() )
                     BrowseMapTextures( *pWindow, TextureBrowseTarget::Solids );
             } );

    auto pBrowseButton = fnCommandButton( pBrowseTextures, "Browse..." );
    pBrowseButton->setObjectName( "TextureBarBrowse" );
    pTextureButtons->addWidget( pBrowseButton );
    pTextureButtons->addWidget( fnCommandButton( m_pReplaceTexturesAction, "Replace..." ) );
    pTextureForm->addLayout( pTextureButtons );
    pTextureForm->addStretch();
    connect( m_pTextures, &QComboBox::currentTextChanged, this, [this]( const QString &strName )
             {
                 if ( auto pW = CurrentMapWindow() )
                     SetCurrentTexture( *pW->Map(), strName, true );
             } );

    const auto fnRememberTexture = [this]
    {
        if ( auto pWindow = CurrentMapWindow() )
        {
            auto &Map = *pWindow->Map();
            const auto strName = m_pTextures->currentText();

            RememberTexture( Map, strName );
        }
    };
    connect( m_pTextures, &QComboBox::activated, this, fnRememberTexture );
    connect( m_pTextures->lineEdit(), &QLineEdit::returnPressed, this, fnRememberTexture );

    auto pFilterDock = fnDock( "Filter Control" );
    pFilterDock->setWindowTitle( "VisGroups" );

    auto pFilterLayout = new QVBoxLayout( pFilterDock->widget() );
    fnCompact( pFilterLayout );
    pFilterLayout->addWidget( fnDivider() );

    m_pFilters = new QListWidget;
    m_pFilters->setObjectName( "VisibilityFilters" );
    m_pFilters->setSizePolicy( QSizePolicy::Ignored, QSizePolicy::Expanding );
    m_pFilters->setMinimumHeight( m_pFilters->fontMetrics().height() + 4 );
    m_pFilters->setToolTip( tr( "Check a VisGroup to show its members. Uncheck it to hide them." ) );

    auto pFilterTabs = new CVISGroupTabs;
    pFilterTabs->setObjectName( "VisGroupCategories" );

    m_pAutoFilters = new QTreeWidget;
    m_pAutoFilters->setObjectName( "AutoVisGroups" );
    m_pAutoFilters->setHeaderHidden( true );
    m_pAutoFilters->setIndentation( 10 );
    m_pAutoFilters->setSizePolicy( QSizePolicy::Ignored, QSizePolicy::Ignored );
    m_pAutoFilters->setMinimumHeight( m_pFilters->minimumHeight() );
    InitializeAutoFilters();
    pFilterTabs->addTab( m_pFilters, tr( "User" ) );
    pFilterTabs->addTab( m_pAutoFilters, tr( "Auto" ) );
    pFilterTabs->setSizePolicy( QSizePolicy::Ignored, QSizePolicy::Expanding );
    pFilterTabs->setMinimumHeight( pFilterTabs->tabBar()->sizeHint().height() + m_pFilters->minimumHeight() + 4 );
    pFilterLayout->addWidget( pFilterTabs, 1 );

    auto pFilterButtons = new QHBoxLayout;
    pFilterLayout->addLayout( pFilterButtons );

    m_pApplyFilter = new QPushButton( "Apply" );
    m_pApplyFilter->setObjectName( "ApplyVisGroups" );

    auto pEditFilter = new QPushButton( tr( "Edit" ) );
    pEditFilter->setEnabled( m_pManageVISGroups->isEnabled() );
    connect( pEditFilter, &QPushButton::clicked, m_pManageVISGroups, &QAction::trigger );
    connect( m_pManageVISGroups, &QAction::enabledChanged, pEditFilter, &QWidget::setEnabled );
    connect( m_pApplyFilter, &QPushButton::clicked, this, [this]
             {
                 if ( auto pWindow = CurrentMapWindow() )
                     SetVisibility( *pWindow->Map() );
             } );

    m_pMarkFilter = new QPushButton( "Mark" );

    m_pPurgeFilter = new QPushButton( tr( "Purge" ) );
    m_pPurgeFilter->setObjectName( "PurgeUnusedVisGroups" );
    connect( m_pPurgeFilter, &QPushButton::clicked, this, [this]
             {
                 if ( auto pWindow = CurrentMapWindow() )
                 {
                     auto &Doc = pWindow->Map()->Document;

                     if ( const auto Edit = PurgeEmptyVISGroups( Doc, Doc.Version() ) )
                         RefreshDocument( Doc, *Edit );
                     else
                         statusBar()->showMessage( tr( "There are no unused VisGroups." ), 4000 );
                 }
             } );

    pFilterButtons->setSpacing( 2 );

    for ( auto pButton : { m_pApplyFilter, pEditFilter, m_pMarkFilter, m_pPurgeFilter } )
    {
        pFilterButtons->addWidget( pButton, 1 );
        pButton->setSizePolicy( QSizePolicy::Ignored, QSizePolicy::Fixed );
        pButton->setMinimumWidth( pButton->fontMetrics().horizontalAdvance( pButton->text() ) + 2 );
    }

    connect( m_pMarkFilter, &QPushButton::clicked, this, [this]
             {
                 if ( auto pWindow = CurrentMapWindow() )
                     MarkVisibilityGroup( *pWindow );
             } );
    connect( m_pFilters, &QListWidget::currentItemChanged, this, [this]( QListWidgetItem *pItem )
             {
                 if ( auto pWindow = CurrentMapWindow() )
                     pWindow->Map()->iSelectedVISGroup = pItem ? pItem->data( Qt::UserRole ).toInt() : 0;

                 m_pMarkFilter->setEnabled( pItem != nullptr );
             } );
    connect( m_pFilters, &QListWidget::itemChanged, this, [this]( QListWidgetItem *pItem )
             {
                 if ( auto pWindow = CurrentMapWindow() )
                 {
                     auto &Doc = pWindow->Map()->Document;
                     const VISGroupVisibility_t Change{ pItem->data( Qt::UserRole ).toInt(), pItem->checkState() == Qt::Checked };
                     const bool bRevealed = pWindow->Map()->RevealedVISGroups.erase( Change.iID ) != 0;

                     if ( const auto Edit = ApplyVISGroupVisibility( Doc, Doc.Version(), { &Change, 1 } ) )
                     {
                         RefreshDocument( Doc, *Edit );
                     }
                     else if ( bRevealed )
                     {
                         SetVisibility( *pWindow->Map() );
                         UpdatePointEntities( *pWindow->Map() );
                     }
                     else
                     {
                         UpdatePanels();
                     }
                 }
             } );

    auto pObjectDock = fnDock( "New Objects" );
    auto pObjectForm = new QFormLayout( pObjectDock->widget() );
    fnCompact( pObjectForm );
    pObjectForm->addRow( fnDivider() );
    pObjectForm->setFormAlignment( Qt::AlignTop );
    pObjectForm->setRowWrapPolicy( QFormLayout::WrapAllRows );
    pObjectForm->setFieldGrowthPolicy( QFormLayout::AllNonFixedFieldsGrow );

    auto pOwnership = new QHBoxLayout;
    pOwnership->addWidget( fnCommandButton( m_pReturnToWorld, "To world" ) );
    pOwnership->addWidget( fnCommandButton( m_pTieEntity, "To entity..." ) );
    pObjectForm->addRow( pOwnership );
    pObjectForm->addRow( fnDivider() );

    m_pObjectCategories = new QComboBox;
    m_pObjectCategories->setObjectName( "ObjectCategory" );
    m_pObjectCategories->addItem( "Primitives" );
    pObjectForm->addRow( "Categories", m_pObjectCategories );

    m_pObjectTypes = new QComboBox;
    m_pObjectTypes->setObjectName( "ObjectType" );
    m_pObjectTypes->setSizeAdjustPolicy( QComboBox::AdjustToMinimumContentsLengthWithIcon );
    m_pObjectTypes->setMinimumContentsLength( 10 );
    m_pObjectTypes->addItem( "block" );
    pObjectForm->addRow( "Objects", m_pObjectTypes );

    m_pRandomYaw = new QCheckBox( tr( "Random Yaw" ) );
    m_pRandomYaw->setObjectName( "RandomYaw" );
    m_pRandomYaw->setChecked( m_Settings.Value( "Options/randomPointYaw", false ).toBool() );
    pObjectForm->addRow( m_pRandomYaw );
    connect( m_pRandomYaw, &QCheckBox::toggled, this, [this]( bool bEnabled )
             {
                 m_Settings.SetValue( "Options/randomPointYaw", bEnabled );
             } );

    InitializePrimitiveControls( pObjectForm );

    m_pCreatePrefab = new QPushButton( tr( "Create Prefab" ) );
    m_pCreatePrefab->setObjectName( "CreatePrefab" );
    pObjectForm->addRow( m_pCreatePrefab );
    connect( m_pCreatePrefab, &QPushButton::clicked, m_pCreatePrefabAction, &QAction::trigger );
    connect( m_pObjectTypes, &QComboBox::currentTextChanged, this, [this]( const QString &strName )
             {
                 if ( auto pActive = CurrentMapWindow(); pActive && pActive->Map()->Tool == ViewTool::Entity )
                 {
                     pActive->Map()->strPointClass = strName;
                     pActive->Map()->bPointClassEntered = m_pObjectTypes->findText( strName, Qt::MatchFixedString ) < 0;

                     if ( pActive->Map()->EntityDraft )
                         UpdatePointEntities( *pActive->Map() );
                 }
             } );

    for ( auto pBar : { pSelectDock, m_pTextureDock, pFilterDock, pObjectDock } )
    {
        for ( auto pButton : pBar->widget()->findChildren<QAbstractButton *>() )
        {
            if ( std::ranges::find( m_SelectionLevels, pButton ) != m_SelectionLevels.end() )
                pButton->setFixedHeight( pButton->fontMetrics().height() + 4 );
            else if ( qobject_cast<QPushButton *>( pButton ) || qobject_cast<QToolButton *>( pButton ) )
                pButton->setFixedHeight( EditorButtonHeight( *pButton ) );
        }
    }

    m_pSidebar = new CSidebarLayout( *this, { pSelectDock, m_pTextureDock, pFilterDock, pObjectDock } );
    resizeDocks( { m_pTextureDock }, { CLASSIC_SIDEBAR_WIDTH }, Qt::Horizontal );

    m_pElements->addSeparator();
    m_pStatusVisible = m_pElements->addAction( "Status Bar" );
    m_pStatusVisible->setCheckable( true );
    connect( m_pStatusVisible, &QAction::toggled, statusBar(), &QWidget::setVisible );

    m_pCoordinates = new QLabel;

    m_pZoom = new QLabel;

    m_pGridStatus = new QLabel;

    for ( auto pField : { m_pCoordinates, m_pZoom, m_pGridStatus } )
    {
        pField->setFrameStyle( QFrame::Panel | QFrame::Sunken );
        pField->setMargin( 1 );
        statusBar()->addPermanentWidget( pField );
    }

    m_pCoordinates->setMinimumWidth( fontMetrics().horizontalAdvance( "X -4096.000  Y -4096.000" ) + 12 );
    m_pZoom->setMinimumWidth( fontMetrics().horizontalAdvance( "Zoom 0.0625×" ) + 12 );
    m_pGridStatus->setMinimumWidth( fontMetrics().horizontalAdvance( "Grid 512   Snap Off (1 unit)" ) + 12 );
    m_pGridStatus->setObjectName( "GridStatus" );
    InitializeFaceInspector();

    const auto fnCatalog = [this]() -> const CTextureCatalog *
    {
        auto pWindow = CurrentMapWindow();

        return pWindow ? &pWindow->Map()->TextureCatalog : nullptr;
    };

    InstallTextureListThumbnails( *m_pTextures, fnCatalog );
    InstallTextureListThumbnails( *m_pFaceInspector->findChild<QComboBox *>( "FaceCurrentTexture" ), fnCatalog );

    m_pMessagesDock = new QDockWidget( "Messages", this );
    m_pMessagesDock->installEventFilter( this );
    m_pMessagesDock->setObjectName( "Messages" );

    m_pMessages = new QPlainTextEdit( m_pMessagesDock );
    m_pMessages->setObjectName( "ProfileDiagnosticMessages" );
    m_pMessages->setReadOnly( true );
    m_pMessages->setMaximumBlockCount( 2500 );
    m_pMessages->setMinimumHeight( 60 );
    m_pMessages->setLineWrapMode( QPlainTextEdit::NoWrap );
    m_pMessages->viewport()->installEventFilter( this );
    m_pMessages->setContextMenuPolicy( Qt::CustomContextMenu );
    connect( m_pMessages, &QPlainTextEdit::customContextMenuRequested, this, [this]( QPoint Position )
             {
                 auto *pMenu = m_pMessages->createStandardContextMenu();
                 pMenu->setObjectName( "MessagesContextMenu" );
                 connect( pMenu, &QMenu::aboutToHide, pMenu, &QObject::deleteLater );
                 pMenu->addSeparator();
                 const auto ID = MessageBrush( Position );

                 if ( ID.nNumber )
                     pMenu->addAction( tr( "Go to Brush" ), this, [this, ID]
                                       {
                                           GoToBrush( ID );
                                       } );

                 auto *pClear = pMenu->addAction( tr( "Clear All Messages" ), m_pMessages, &QPlainTextEdit::clear );
                 pClear->setEnabled( !m_pMessages->document()->isEmpty() );
                 pMenu->popup( m_pMessages->viewport()->mapToGlobal( Position ) );
             } );
    m_pMessagesDock->setWidget( m_pMessages );
    addDockWidget( Qt::BottomDockWidgetArea, m_pMessagesDock );
    resizeDocks( { m_pMessagesDock }, { 96 }, Qt::Vertical );
    setCorner( Qt::BottomRightCorner, Qt::RightDockWidgetArea );
    m_pWindowMenu->addAction( m_pMessagesDock->toggleViewAction() );
    m_pWindowMenu->addSeparator();
    connect( m_pMessagesDock, &QDockWidget::visibilityChanged, this, [this]( bool bVisible )
             {
                 if ( bVisible )
                     UpdateMessages();
             } );
}

void CMainWindow::UpdateFaceSheetVisibility( const OpenMap_t *pMap )
{
    const bool bTerrain = pMap && pMap->Tool == ViewTool::Terrain;

    if ( bTerrain && m_pTerrainPanel->isHidden() )
    {
        if ( !RestoreWindowGeometry( *m_pTerrainPanel, m_Settings.Value( "Layout/terrainPanel" ) ) )
        {
            m_pTerrainPanel->adjustSize();
            const QRect Workspace( m_pArea->mapToGlobal( QPoint{} ), m_pArea->size() );
            m_pTerrainPanel->move( QStyle::alignedRect( layoutDirection(), Qt::AlignTop | Qt::AlignRight,
                                                        m_pTerrainPanel->size(), Workspace.adjusted( 8, 24, -12, -8 ).intersected( screen()->availableGeometry() ) )
                                       .topLeft() );
        }

        m_pTerrainPanel->show();
        FocusTerrainViewport();
    }
    else if ( !bTerrain && !m_pTerrainPanel->isHidden() )
    {
        m_Settings.SetValue( "Layout/terrainPanel", WindowGeometry( *m_pTerrainPanel ) );
        m_pTerrainPanel->hide();
    }

    for ( auto pWindow : Windows() )
        pWindow->Views()->SetTerrainPanelOpen( bTerrain && pWindow->Map().get() == pMap );

    const bool bEditingFaces = pMap && pMap->Tool == ViewTool::Face;

    if ( bEditingFaces && !m_TextureBarWasVisible )
    {
        m_TextureBarWasVisible = !m_pTextureDock->isHidden();
        m_pTextureDock->hide();
    }
    else if ( !bEditingFaces && m_TextureBarWasVisible )
    {
        m_pTextureDock->setVisible( *m_TextureBarWasVisible );
        m_TextureBarWasVisible.reset();
    }

    m_pTextureDock->toggleViewAction()->setEnabled( !bEditingFaces );
    m_pShowFaceSheet->setEnabled( pMap != nullptr );
    m_pShowFaceSheet->setChecked( bEditingFaces );

    if ( bEditingFaces && m_pFaceSheet->isHidden() )
    {
        PlaceFaceSheet();
        m_pFaceSheet->show();
    }
    else if ( !bEditingFaces && !m_pFaceSheet->isHidden() )
    {
        m_Settings.SetValue( "Layout/faceProperties", WindowGeometry( *m_pFaceSheet ) );
        m_pFaceSheet->hide();
    }
}

void CMainWindow::CycleMap( int iStep )
{
    const int nCount = m_pMapTabs->count();

    if ( nCount )
        m_pMapTabs->setCurrentIndex( ( m_pMapTabs->currentIndex() + nCount + iStep ) % nCount );
}

ObjectID_t CMainWindow::MessageBrush( QPoint Position ) const
{
    const auto Cursor = m_pMessages->cursorForPosition( Position );

    const auto Bounds = m_pMessages->cursorRect( Cursor );

    if ( Position.y() < Bounds.top() || Position.y() > Bounds.bottom() )
        return {};

    return Cursor.blockFormat().property( QTextFormat::UserProperty ).value<ObjectID_t>();
}

void CMainWindow::LogMessage( const QString &strText, QtMsgType Severity, ObjectID_t Brush )
{
    DiagnosticWarning( strText, Severity );

    if ( !m_pMessages || strText.isEmpty() )
        return;

    auto pScroll = m_pMessages->verticalScrollBar();
    const bool bFollow = pScroll->value() == pScroll->maximum();
    QTextCursor Cursor( m_pMessages->document() );
    Cursor.movePosition( QTextCursor::End );

    QTextBlockFormat Block;
    QTextCharFormat Format;

    if ( Brush.nNumber )
    {
        Block.setProperty( QTextFormat::UserProperty, QVariant::fromValue( Brush ) );
        Format.setToolTip( tr( "Double-click to select and centre this brush" ) );
        Format.setFontUnderline( true );
    }

    if ( m_pMessages->document()->isEmpty() )
        Cursor.setBlockFormat( Block );
    else
        Cursor.insertBlock( Block );

    if ( Severity == QtWarningMsg )
        Format.setForeground( QColor( "#e68018" ) );
    else if ( Severity == QtCriticalMsg )
        Format.setForeground( QColor( "#ef3838" ) );

    Cursor.insertText( strText, Format );

    if ( bFollow )
        pScroll->setValue( pScroll->maximum() );
}

void CMainWindow::UpdateMessages()
{
    const auto pActive = CurrentMapWindow();

    if ( !pActive || !m_pMessages )
        return;

    const auto &Map = *pActive->Map();
    const auto iDocument = Map.Document.Version().iDocumentID;
    const auto &Entries = Map.ProfileDiagnostics;
    const bool bNew = iDocument != m_iLastMessageDocument;

    if ( !bNew && m_LastDiagnostics == Entries )
        return;

    if ( bNew )
        LogMessage( tr( "Active map - %1" ).arg( Map.strTitle ) );

    for ( const auto &strEntry : Entries )
        if ( bNew || !m_LastDiagnostics.contains( strEntry ) )
            LogMessage( strEntry, strEntry.startsWith( "FGD error" ) ? QtCriticalMsg : QtWarningMsg );

    m_iLastMessageDocument = iDocument;
    m_LastDiagnostics = Entries;
}

bool CMainWindow::eventFilter( QObject *pObject, QEvent *pEvent )
{
    if ( pEvent->type() == QEvent::MouseButtonDblClick && m_pMessages && pObject == m_pMessages->viewport() )
    {
        const auto *pMouse = static_cast<QMouseEvent *>( pEvent );
        const auto ID = MessageBrush( pMouse->pos() );

        if ( pMouse->button() == Qt::LeftButton && ID.nNumber )
        {
            GoToBrush( ID );

            return true;
        }
    }

    if ( pObject == this && pEvent->type() == QEvent::StyleChange && m_pHideUnselected )
        m_pHideUnselected->setIcon( VisibilityIcon( 1, DarkEditorStyleActive() ) );

    if ( auto pMenu = qobject_cast<QMenuBar *>( pObject ); pMenu && pEvent->type() == QEvent::LayoutRequest )
    {
        if ( auto pMenuIcon = pMenu->cornerWidget( Qt::TopLeftCorner ) )
            pMenuIcon->hide();

        if ( auto pButtons = pMenu->cornerWidget( Qt::TopRightCorner ); pButtons && m_pMapControlStyle &&
                                                                        pButtons->style() != m_pMapControlStyle )
            pButtons->setStyle( m_pMapControlStyle );
    }

    if ( ( pEvent->type() == QEvent::KeyPress || pEvent->type() == QEvent::KeyRelease ) &&
         QApplication::applicationState() == Qt::ApplicationActive &&
         !QApplication::activeModalWidget() && !QApplication::activePopupWidget() )
    {
        auto pFocus = QApplication::focusWidget();
        auto pReceiver = qobject_cast<QWidget *>( pObject );

        if ( pFocus && pReceiver && pFocus->window() == pReceiver->window() &&
             !pFocus->testAttribute( Qt::WA_InputMethodEnabled ) && !qobject_cast<QComboBox *>( pFocus ) )
            if ( auto pViews = ActiveViews(); pViews && pViews->HandleCameraMovement( static_cast<QKeyEvent *>( pEvent ) ) )
                return true;
    }

    if ( pEvent->type() == QEvent::MouseButtonRelease && pObject->parent() == m_pTerrainPanel && qobject_cast<QSlider *>( pObject ) )
        QTimer::singleShot( 0, this, [this]
                            {
                                FocusTerrainViewport();
                            } );

    if ( pEvent->type() == QEvent::Enter )
    {
        if ( pObject == this && m_pTerrainPanel && QApplication::activeWindow() == m_pTerrainPanel &&
             QApplication::mouseButtons() == Qt::NoButton )
        {
            const auto Position = static_cast<QEnterEvent *>( pEvent )->position().toPoint();
            FocusTerrainViewport( qobject_cast<QRhiWidget *>( childAt( Position ) ) );
        }

        if ( auto pBar = qobject_cast<QDockWidget *>( pObject ); pBar && pBar->isFloating() )
            pBar->raise();

        if ( auto pBar = qobject_cast<QToolBar *>( pObject ); pBar && pBar->isFloating() )
            pBar->raise();
    }

    return QMainWindow::eventFilter( pObject, pEvent );
}

void CMainWindow::UpdateActions()
{
    UpdateEntityReport();
    auto pW = CurrentMapWindow();

    for ( auto pMenu : m_DocumentMenus )
        pMenu->setVisible( pW != nullptr );

    for ( auto pAction : m_MapActions )
        pAction->setEnabled( pW != nullptr );

    const bool bBuilding = m_Options.Views.bWorldBuilding;
    auto pToggle = m_pBuildingBar->toggleViewAction();

    if ( bBuilding && !pToggle->isVisible() )
        m_pBuildingBar->setVisible( m_Settings.Value( "Layout/buildingBarVisible", true ).toBool() );
    else if ( !bBuilding )
        m_pBuildingBar->hide();

    pToggle->setVisible( bBuilding );
    pToggle->setEnabled( bBuilding );

    for ( auto pAction : m_BuildingActions )
    {
        pAction->setVisible( bBuilding );
        pAction->setEnabled( bBuilding && pW );
    }

    m_pCreatePrefabAction->setEnabled( pW && pW->Map()->Editing.HasObjectSelection() );
    m_pCreatePrefab->setEnabled( m_pCreatePrefabAction->isEnabled() );

    if ( !pW )
    {
        m_pIgnoreGroups->setChecked( false );
        m_DocumentMenus.front()->setText( "&Edit" );

        return;
    }

    const auto &M = *pW->Map();
    ( pW->Views()->TerrainNormalAxis() ? m_pTerrainFaceAxis : m_TerrainAxes.at( static_cast<std::size_t>( pW->Views()->TerrainAxis() ) ) )->setChecked( true );
    m_pPreviewMotion->setChecked( M.Annotations.bPreviewMotion );

    if ( auto pPivot = findChild<QAction *>( "EditPivot" ) )
    {
        const QSignalBlocker Blocked( pPivot );
        pPivot->setChecked( M.Editing.PivotEditing() );
        pPivot->setEnabled( M.Editing.HasObjectSelection() );
    }

    m_pUndo->setEnabled( M.Document.CanUndo() || M.Editing.CanRestoreBoxSelection( false ) );
    m_pFlipDecal->setEnabled( SelectedDecal( M ) );
    m_pRedo->setEnabled( M.Document.CanRedo() || M.Editing.CanRestoreBoxSelection( true ) );
    m_pRepeatMapExport->setEnabled( !M.strMapExportPath.isEmpty() );
    const bool bSelected = !M.Editing.GetSelection().empty();

    for ( auto pAction : m_SelectionActions )
        pAction->setEnabled( bSelected );

    UpdateOrganizationActions( M );
    UpdateAnnotationActions( M );
    UpdateModelActions( M );
    const auto pPathPoint = M.PointSelection.size() == 1 ? M.Document.FindEntity( *M.PointSelection.begin() ) : nullptr;
    m_pBevelPath->setEnabled( pPathPoint && M.Editing.GetSelection().empty() &&
                              ( pPathPoint->strClassName == "path_track" || pPathPoint->strClassName == "path_corner" ) );

    const bool bPathNodes = M.Editing.GetSelection().empty() && !M.PointSelection.empty() &&
                            std::ranges::all_of( M.PointSelection, [&]( EntityId ID )
                                                 {
                                                     const auto pNode = M.Document.FindEntity( ID );

                                                     return pNode && ( pNode->strClassName == "path_track" || pNode->strClassName == "path_corner" );
                                                 } );

    for ( auto pAction : m_PathActions )
        pAction->setEnabled( bPathNodes && pAction->data().toInt() == int( M.PointSelection.size() ) );

    m_pTrackCamera->setEnabled( pPathPoint && M.Editing.GetSelection().empty() && pPathPoint->strClassName == "path_track" );

    m_pCycleClip->setEnabled( M.Tool == ViewTool::Clip );
    m_pThreePointClip->setEnabled( M.Editing.CanToggleClipPoints() );
    m_pThreePointClip->setChecked( M.Editing.ThreePointClip() );

    const bool bVertexTool = M.Tool == ViewTool::Vertex;
    const bool bVertexCommands = bVertexTool && bSelected;
    m_pCycleVertex->setEnabled( bVertexTool );
    m_pSplitEdges->setEnabled( bVertexCommands && M.Editing.SelectedVertexHandleCount() == 2 );
    m_pWeldVertices->setEnabled( bVertexCommands && M.Editing.SelectedVertexHandleCount() >= 2 );
    m_pTriangulateFace->setEnabled( bVertexCommands && !M.Editing.VertexScaleActive() );
    m_pSnapVertex->setEnabled( bVertexCommands && M.Editing.HasVertexSelection() );
    m_pScaleVertices->setEnabled( bVertexTool && ( M.Editing.HasVertexSelection() || M.Editing.VertexScaleActive() ) );
    m_DocumentMenus.front()->setText( bVertexCommands ? "E&dit" : "&Edit" );

    const auto *pPoint = M.SelectedEntity ? M.Document.FindEntity( *M.SelectedEntity ) : nullptr;
    m_pPreviewScript->setEnabled( pPoint && M.PointSelection.size() == 1 && !bSelected && IsScriptedSentence( *pPoint ) );
    const bool bPointSelected = pPoint && pPoint->IsPoint();

    m_pCopy->setEnabled( bSelected || bPointSelected );
    m_pCut->setEnabled( bSelected || bPointSelected );
    m_pRemove->setEnabled( bSelected || bPointSelected );
    m_pSnapToGrid->setEnabled( !bVertexTool && ( bSelected || !M.PointSelection.empty() ) );
    const bool bSelect = M.Tool == ViewTool::Selection && !M.Editing.PointerDown() && !M.Editing.HasDraft();
    m_pInvertVisible->setEnabled( bSelect );
    m_pSnapIndividually->setEnabled( bSelect && M.Editing.HasObjectSelection() );
    m_pTransform->setEnabled( bSelected || !M.PointSelection.empty() );
    m_pCenter->setEnabled( bSelected || bPointSelected );
    m_pCenterCamera->setEnabled( bSelected || bPointSelected );
    m_pClearSelection->setEnabled( M.Tool == ViewTool::Face ? !M.FaceSelection.Faces().empty() : bSelected || M.SelectedEntity.has_value() );

    m_pObjectProperties->setEnabled( !M.PointSelection.empty() || bSelected );
    m_pTieEntity->setEnabled( bSelected );
    m_pReturnToWorld->setEnabled( std::ranges::any_of( M.Editing.GetSelection(), [&]( ObjectID_t ID )
                                                       {
                                                           return M.Document.OwnerOf( ID ).has_value();
                                                       } ) );
    m_pApplyTexture->setEnabled( M.Tool != ViewTool::Face && bSelected && !M.strCurrentTexture.isEmpty() );

    const auto *pMime = QApplication::clipboard()->mimeData();
    const bool bHasObjects = pMime && ( pMime->hasFormat( MAP_SELECTION_CLIPBOARD_FORMAT ) ||
                                        pMime->hasFormat( BRUSH_CLIPBOARD_FORMAT ) || pMime->hasFormat( OBJECT_CLIPBOARD_FORMAT ) );
    m_pPaste->setEnabled( bHasObjects );
    m_pPasteSpecial->setEnabled( bHasObjects );

    m_pDisableHistory->setText( M.bHistoryDisabled ? "Enable Undo/Redo" : "Disable Undo/Redo" );
    m_pTextureLock->setChecked( m_Options.Views.bTextureLock );
    m_pSelectByHandles->setChecked( m_Options.Views.bSelectByHandles );
    m_pAutomaticSelection->setChecked( m_Options.Views.bAutomaticSelection );

    const bool bPlanar = pW->Views()->ActiveState().ProjectionValue != Projection::Camera;
    m_pCameraGrid->setEnabled( !bPlanar );
    m_pWorkplaneGrid->setEnabled( bBuilding && !bPlanar );

    for ( auto pAction : m_PlanarActions )
        pAction->setEnabled( M.Editing.HasObjectSelection() );

    for ( auto pAction : m_AlignmentActions )
        pAction->setEnabled( M.Editing.GetSelection().size() + M.PointSelection.size() > 1 );

    m_pAutosize->setEnabled( !pW->Independent() );
    m_pMaximize->setEnabled( !pW->Independent() );
    m_pLoadLayout->setEnabled( m_Settings.Contains( "Layout/windows" ) );

    if ( auto pTool = m_Tools.at( static_cast<std::size_t>( M.Tool ) ) )
        pTool->setChecked( true );
}

void CMainWindow::UpdateStatus()
{
    auto pW = CurrentMapWindow();

    if ( !pW )
    {
        m_pWorkplaneGrid->setChecked( false );
        m_pCoordinates->clear();
        m_pZoom->clear();
        m_pGridStatus->clear();
        statusBar()->showMessage( "No map open" );

        return;
    }

    const auto &M = *pW->Map();
    const auto &State = pW->Views()->ActiveState();
    m_pGrid->setChecked( State.bGridVisible );
    m_pSnap->setChecked( State.bSnapEnabled );
    const bool bPerspective = State.ProjectionValue == Projection::Camera;

    for ( auto pAction : m_PlanarActions )
        pAction->setEnabled( M.Editing.HasObjectSelection() );

    for ( auto pAction : m_AlignmentActions )
        pAction->setEnabled( M.Editing.GetSelection().size() + M.PointSelection.size() > 1 );

    m_pCameraGrid->setEnabled( bPerspective );
    m_pCameraGrid->setChecked( bPerspective && State.bCameraGridVisible );
    m_pWorkplaneGrid->setEnabled( m_Options.Views.bWorldBuilding && bPerspective );
    m_pWorkplaneGrid->setChecked( bPerspective && State.bWorkplaneGridVisible );
    m_pGizmoMove->setChecked( M.Editing.GetGizmoMode() == GizmoMode::Move );
    m_pGizmoRotate->setChecked( M.Editing.GetGizmoMode() == GizmoMode::Rotate );
    m_pGizmoScale->setChecked( M.Editing.GetGizmoMode() == GizmoMode::Scale );
    m_pGizmoPivot->setChecked( M.Editing.GetGizmoMode() == GizmoMode::Pivot );
    m_pGizmoPivot->setEnabled( m_Options.Views.bWorldBuilding && M.Editing.HasObjectSelection() );
    m_pCoordinates->setText( pW->Views()->CoordinateText() );
    m_pZoom->setText( pW->Views()->ZoomText() );
    m_pGridStatus->setText( tr( "Grid %1   Snap %2" ).arg( State.nGridSize ).arg( State.bSnapEnabled ? tr( "On" ) : tr( "Off (1 unit)" ) ) );
    auto strGeometryStatus = pW->Views()->HitStatus();

    if ( strGeometryStatus.isEmpty() )
        strGeometryStatus = M.Tool == ViewTool::Terrain ? pW->Views()->TerrainStatus() : M.Editing.GeometryStatus();

    if ( !strGeometryStatus.isEmpty() )
    {
        statusBar()->showMessage( strGeometryStatus );

        return;
    }

    if ( M.SelectedEntity )
    {
        if ( const auto *pEntity = M.Document.FindEntity( *M.SelectedEntity ) )
        {
            const auto Target = std::find_if( pEntity->Properties.rbegin(), pEntity->Properties.rend(), []( const auto &Pair )
                                              {
                                                  return Pair.first == "targetname";
                                              } );

            const auto strLabel = QString::fromStdString( pEntity->strClassName );
            statusBar()->showMessage( Target == pEntity->Properties.rend() ? strLabel
                                                                           : QString( "%1 · %2" ).arg( strLabel, QString::fromStdString( Target->second ) ) );

            return;
        }
    }

    const auto Bounds = M.Editing.SelectionBounds();

    if ( Bounds )
    {
        const auto vecSize = Bounds->vecMaxs - Bounds->vecMins;
        const auto &SelectionValue = M.Editing.GetSelection();
        const auto strDescription = SelectionValue.size() == 1 ? QString( "Solid %1" ).arg( SelectionValue.begin()->nNumber )
                                                               : QString( "%1 solids" ).arg( SelectionValue.size() );
        statusBar()->showMessage( QString( "%1   %2 × %3 × %4" ).arg( strDescription ).arg( vecSize.dblX ).arg( vecSize.dblY ).arg( vecSize.dblZ ) );
    }
    else
    {
        statusBar()->showMessage( M.strTitle + "   No selection" );
    }
}

void CMainWindow::UpdateNullIcon( const OpenMap_t *pMap )
{
    const auto *pTexture = pMap ? pMap->TextureCatalog.Find( "NULL" ) : nullptr;

    // Peter: I use the bundled icon until a map is open. Looking up one toolbar
    // tile can otherwise decode the entire compiler WAD on every startup.
    if ( pMap && !pTexture )
    {
        QStringList Directories;
        const auto fnAddCompiler = [&]( const GameProfile_t &Profile )
        {
            if ( !Profile.strCSG.isEmpty() )
                Directories.append( QFileInfo( Profile.ResourcePath( Profile.strCSG ) ).absolutePath() );
        };

        if ( const auto *pActive = m_GameProfiles.Find( pMap->strProfileID ) )
            fnAddCompiler( *pActive );

        for ( const auto &Profile : m_GameProfiles.Profiles )
            fnAddCompiler( Profile );

        Directories.removeDuplicates();

        if ( Directories != m_NullToolDirectories )
        {
            m_NullToolDirectories = Directories;
            m_ToolNullImage = {};

            for ( const auto &strDirectory : Directories )
            {
                for ( const auto *pszFile : { "sdhlt.wad", "zhlt.wad" } )
                {
                    m_ToolNullImage = ReadWADThumbnail( QDir( strDirectory ).filePath( pszFile ), "NULL", { 16, 16 } );

                    if ( !m_ToolNullImage.isNull() )
                        break;
                }

                if ( !m_ToolNullImage.isNull() )
                    break;
            }
        }
    }

    QImage Image;

    if ( pMap )
        Image = pTexture ? pTexture->Image : m_ToolNullImage;

    const auto iKey = Image.cacheKey();

    if ( iKey == m_iNullTextureKey )
        return;

    m_iNullTextureKey = iKey;

    const auto Tile = Image.isNull() ? QImage( ":/toolbar/null-faces.png" ) : Image.scaled( 16, 16, Qt::IgnoreAspectRatio, Qt::FastTransformation );
    m_pNullFaces->setIcon( QIcon( new CToolbarIconEngine( QPixmap::fromImage( Tile ) ) ) );

    auto Faded = Tile.convertToFormat( QImage::Format_ARGB32 );
    const int nSpan = Faded.width() - 1;

    for ( int y = 0; y < Faded.height(); ++y )
    {
        for ( int x = nSpan - y + 1; x <= nSpan; ++x )
        {
            auto Color = Faded.pixelColor( x, y );
            Color.setAlpha( qRound( Color.alpha() * double( 2 * nSpan - x - y ) / nSpan ) );
            Faded.setPixelColor( x, y, Color );
        }
    }

    m_pTransparentNullFaces->setIcon( QIcon( new CToolbarIconEngine( QPixmap::fromImage( Faded ) ) ) );
}

void CMainWindow::UpdatePanels()
{
    UpdateMessages();
    const QSignalBlocker QuietTextures( m_pTextures );
    const QSignalBlocker QuietFilters( m_pFilters );
    auto pW = CurrentMapWindow();
    UpdateNullIcon( pW ? pW->Map().get() : nullptr );
    m_pTextures->clear();
    UpdateAutoFilterChecks( pW ? pW->Map().get() : nullptr );

    for ( auto pButton : m_SelectionLevels )
        pButton->setEnabled( pW != nullptr );

    const auto Paths = pW ? pW->Map()->TextureCatalog.ArchivePaths() : QStringList{};
    PopulateTextureGroups( *m_pTextureGroups, Paths, pW ? pW->Map()->strTextureGroup : QString{}, tr( "All Textures" ) );
    m_pTextureGroups->setEnabled( pW != nullptr );
    m_pFilters->setEnabled( pW != nullptr );
    m_pTextures->setEnabled( pW != nullptr );

    if ( !pW )
    {
        m_pFilters->clear();
        m_pApplyFilter->setEnabled( false );
        m_pMarkFilter->setEnabled( false );
        m_pPurgeFilter->setEnabled( false );
        UpdateTexturePreview( nullptr );
        UpdateObjectTypes( nullptr );

        return;
    }

    auto &M = *pW->Map();
    int nGroupRows = 0;
    int iSelectedRow = 0;

    if ( const auto &RMF = M.Document.Metadata().RMF )
    {
        for ( const auto &Group : RMF->VISGroupsValue )
        {
            if ( Group.iID == 0 )
                continue;

            auto pItem = m_pFilters->item( nGroupRows );

            if ( !pItem )
                pItem = new QListWidgetItem( m_pFilters );

            pItem->setText( QString::fromStdString( Group.strName ) );
            pItem->setData( Qt::UserRole, Group.iID );
            pItem->setCheckState( Group.bVisible || M.RevealedVISGroups.contains( Group.iID ) ? Qt::Checked : Qt::Unchecked );

            if ( Group.iID == M.iSelectedVISGroup )
                iSelectedRow = nGroupRows;

            ++nGroupRows;
        }
    }

    while ( m_pFilters->count() > nGroupRows )
        delete m_pFilters->takeItem( m_pFilters->count() - 1 );

    m_pFilters->setCurrentRow( nGroupRows ? iSelectedRow : -1 );
    M.iSelectedVISGroup = m_pFilters->currentItem() ? m_pFilters->currentItem()->data( Qt::UserRole ).toInt() : 0;
    std::set<QString> Materials;
    M.strTextureGroup = m_pTextureGroups->currentData().toString();

    if ( M.strTextureGroup.isEmpty() )
    {
        for ( const auto &[ID, Brush] : M.Document.Brushes() )
        {
            for ( const auto &Face : Brush.Faces() )
                if ( !Face.Texture.strName.empty() )
                    Materials.insert( QString::fromStdString( Face.Texture.strName ) );
        }
    }

    for ( const auto &Texture : M.TextureCatalog.Textures() )
        if ( M.strTextureGroup.isEmpty() || Texture.strArchivePath == M.strTextureGroup )
            Materials.insert( Texture.strName );

    QStringList Names;
    Names.reserve( M.RecentTextures.size() + Materials.size() );

    for ( const auto &strRecent : M.RecentTextures )
        if ( Materials.erase( strRecent ) || M.strTextureGroup.isEmpty() )
            Names.append( strRecent );

    for ( const QString &strMaterial : Materials )
        Names.append( strMaterial );

    m_pTextures->addItems( Names );

    m_pTextures->setEditText( M.strCurrentTexture );
    UpdateTexturePreview( &M );
    UpdateObjectTypes( &M );
    m_pApplyFilter->setEnabled( m_pFilters->count() != 0 );
    m_pPurgeFilter->setEnabled( m_pFilters->count() != 0 );
    m_pMarkFilter->setEnabled( m_pFilters->currentItem() != nullptr );
}

void CMainWindow::SetVisibility( OpenMap_t &Map )
{
    auto Defaults = MapBrushVisibility( Map.Document.Metadata(), Map.Document, Map.RevealedVISGroups );
    Map.FilterMembers = std::move( Defaults.Members );
    Map.Hidden = std::move( Defaults.Hidden );
    Map.HiddenPoints = HiddenPointEntities( Map.Document, Map.RevealedVISGroups );
    std::erase_if( Map.QuickHidden, [&]( ObjectID_t ID )
                   {
                       return !Map.Document.FindBrush( ID );
                   } );

    std::erase_if( Map.QuickHiddenPoints, [&]( EntityId ID )
                   {
                       return !Map.Document.FindEntity( ID );
                   } );

    AddSessionHidden( Map, Map.Hidden, Map.HiddenPoints );

    if ( const auto Region = Map.Annotations.ActiveCordon() )
    {
        for ( const auto &[ID, Brush] : Map.Document.Brushes() )
            if ( !TouchesCordon( Brush, *Region ) )
                Map.Hidden.insert( ID );

        for ( const auto &[ID, pEntity] : Map.Document.Entities() )
            if ( pEntity->IsPoint() && !TouchesCordon( Map.PointEntityBounds( *pEntity ), *Region ) )
                Map.HiddenPoints.insert( ID );
    }

    Map.pFilterColors = std::make_shared<const std::map<ObjectID_t, Vec3>>( std::move( Defaults.Colors ) );
    Map.PruneFaceSelection( true );
    {
        const QScopedValueRollback Reconciling( Map.bUpdatingSelection, true );

        for ( auto pWindow : Windows( &Map ) )
        {
            pWindow->Views()->SetVISGroupMembers( Map.FilterMembers );
            pWindow->Views()->SetVISGroupColors( Map.pFilterColors );
            pWindow->Views()->SetHiddenBrushes( Map.Hidden );
        }
    }
    SetMapSelection( Map, Map.Editing.GetSelection(), Map.PointSelection );
    UpdatePanels();
    UpdateFaceViews( Map );

    if ( auto pWindow = CurrentMapWindow(); pWindow && pWindow->Map().get() == &Map )
        UpdateEntityReport( true );
}

void CMainWindow::UpdateSkybox( OpenMap_t &Map )
{
    const auto *pProfile = m_GameProfiles.Find( Map.strProfileID );
    const auto Roots = pProfile ? pProfile->ResourceRoots() : QStringList{};
    QString strName = QStringLiteral( "desert" );

    for ( const auto &[strKey, strValue] : Map.Document.Metadata().WorldProperties )
        if ( strKey == "skyname" && !strValue.empty() )
            strName = QString::fromStdString( strValue );

    if ( Map.SkyRoots == Roots && Map.strSkyName == strName )
        return;

    Map.SkyRoots = Roots;
    Map.strSkyName = strName;
    Map.pSkybox = LoadSkyboxPreview( Roots, strName );

    for ( auto pWindow : Windows( &Map ) )
        pWindow->Views()->SetSkybox( Map.pSkybox );
}

void CMainWindow::RefreshDocument( CDocument &Document, const EditResult &Edit )
{
    if ( const auto pOwner = m_pScriptMap.lock(); m_pScriptDialog && pOwner && &pOwner->Document == &Document )
        m_pScriptDialog->close();

    if ( Document.Version() != Edit.Version )
        return;

    bool bReconciled = false;
    OpenMap_t *pChangedMap = nullptr;

    for ( auto pWindow : Windows() )
    {
        auto &M = *pWindow->Map();

        if ( &M.Document != &Document )
            continue;

        if ( !bReconciled )
        {
            pChangedMap = &M;
            const auto bNeedsFaceSeed = M.bNeedsFaceSeed;
            M.Editing.Reconcile( Edit );

            if ( std::ranges::any_of( Edit.Changes, []( const BrushChange_t &Change )
                                      {
                                          return Change.FaceRemap.From != Change.FaceRemap.To;
                                      } ) )
            {
                SyncOrdinarySelection( M );
                M.bNeedsFaceSeed = bNeedsFaceSeed;
            }

            M.ReconcileFaceSelection( Edit );
            bReconciled = true;
        }

        pWindow->setWindowModified( Document.IsModified() );
        pWindow->Views()->ApplyEdit( Edit );
        pWindow->Views()->SetFaceMask( M.FaceSelection.Faces(), M.bFaceHighlight && M.Tool == ViewTool::Face );
    }

    if ( pChangedMap )
        UpdateObjectInspectors( *this, Document );

    if ( pChangedMap && Edit.bMetadataChanged )
        UpdateSkybox( *pChangedMap );

    UpdateMapTabs();

    if ( pChangedMap && ( Edit.bMetadataChanged || pChangedMap->Annotations.ActiveCordon() || !pChangedMap->Annotations.bUnknownVisible || !pChangedMap->HiddenAutoGroups.empty() ||
                          !pChangedMap->QuickHidden.empty() || !pChangedMap->QuickHiddenPoints.empty() ) )
    {
        SetVisibility( *pChangedMap );
        UpdatePointEntities( *pChangedMap );

        if ( Edit.bMetadataChanged )
        {
            UpdateBrushEntityColors( *pChangedMap );
            ShowActiveMapCamera( *pChangedMap, false );
        }
    }
    else if ( pChangedMap && std::ranges::any_of( Edit.Changes, [&]( const BrushChange_t &Change )
                                                  {
                                                      return Document.OwnerOf( Change.ID ).has_value();
                                                  } ) )
    {
        UpdatePointEntities( *pChangedMap );
    }
    else if ( pChangedMap && !pChangedMap->DecalOrigins.empty() )
    {
        const auto fnTouchesDecal = [&]( const std::optional<Bounds_t> &Bounds )
        {
            return Bounds && std::ranges::any_of( pChangedMap->DecalOrigins, [&]( Vec3 vecOrigin )
                                                  {
                                                      constexpr double TOLERANCE = 0.125;

                                                      return vecOrigin.dblX >= Bounds->vecMins.dblX - TOLERANCE && vecOrigin.dblX <= Bounds->vecMaxs.dblX + TOLERANCE &&
                                                             vecOrigin.dblY >= Bounds->vecMins.dblY - TOLERANCE && vecOrigin.dblY <= Bounds->vecMaxs.dblY + TOLERANCE &&
                                                             vecOrigin.dblZ >= Bounds->vecMins.dblZ - TOLERANCE && vecOrigin.dblZ <= Bounds->vecMaxs.dblZ + TOLERANCE;
                                                  } );
        };

        if ( std::ranges::any_of( Edit.Changes, [&]( const BrushChange_t &Change )
                                  {
                                      return fnTouchesDecal( Change.BeforeBounds ) || fnTouchesDecal( Change.AfterBounds );
                                  } ) )
            UpdatePointEntities( *pChangedMap );
    }

    if ( pChangedMap && ( Edit.bMetadataChanged || pChangedMap->Annotations.bConnectionsVisible || pChangedMap->Annotations.bManagerConnectionsVisible ) )
        UpdateAnnotationViews( *pChangedMap );

    if ( pChangedMap && !Document.IsModified() && !pChangedMap->RecoveryID.isNull() )
        FinishRecovery( *pChangedMap );

    if ( &Document == ActiveDocument() )
    {
        // Peter: Adding a block with a listed texture cannot remove any names.
        // Rebuilding thousands of combo box rows here stalls the first frame after Enter.
        if ( pChangedMap && !Edit.bMetadataChanged && Edit.bMaterialNamesChanged )
        {
            const auto fnNeedsRefresh = [&]( const BrushChange_t &Change )
            {
                if ( Change.BeforeBounds )
                    return true;

                const auto *pBrush = Document.FindBrush( Change.ID );

                if ( !pBrush )
                    return true;

                std::string_view strPrevious;

                for ( const auto &Face : pBrush->Faces() )
                {
                    if ( Face.Texture.strName.empty() || Face.Texture.strName == strPrevious )
                        continue;

                    strPrevious = Face.Texture.strName;

                    if ( m_pTextures->findText( QString::fromStdString( Face.Texture.strName ) ) < 0 )
                        return true;
                }

                return false;
            };

            if ( pChangedMap->strTextureGroup.isEmpty() && std::ranges::any_of( Edit.Changes, fnNeedsRefresh ) )
                UpdatePanels();
            else
                UpdateAutoFilterChecks( pChangedMap, &Edit );
        }

        UpdateActions();
        UpdateStatus();
        UpdateFaceInspector( CurrentMapWindow()->Map().get(), false );
    }
}

bool CMainWindow::CanClose( CMapWindow &Window )
{
    if ( m_bQuitting )
        return true;

    if ( Windows( Window.Map().get() ).size() == 1 )
    {
        if ( m_pClosingTab != Window.Map().get() && !ConfirmMapClose( Window.Map() ) )
            return false;

        UpdateObjectInspectors( *this, Window.Map()->Document, true );
        RememberCamera( *Window.Map() );
        FinishRecovery( *Window.Map() );
    }

    if ( !Window.Independent() )
        m_Settings.SetValue( "Layout/splitters", Window.Views()->SplitterState() );

    return true;
}

void CMainWindow::closeEvent( QCloseEvent *pEvent )
{
    if ( !ConfirmPrefabClose( *this ) )
    {
        pEvent->ignore();

        return;
    }

    std::set<OpenMap_t *> Checked;
    const auto Remaining = Windows();

    for ( auto pWindow : Remaining )
    {
        const auto &pMap = pWindow->Map();

        if ( Checked.insert( pMap.get() ).second && !ConfirmMapClose( pMap ) )
        {
            pEvent->ignore();

            return;
        }
    }

    m_AutosaveTimer.stop();

    for ( auto pMap : Checked )
    {
        UpdateObjectInspectors( *this, pMap->Document, true );
        RememberCamera( *pMap );
        FinishRecovery( *pMap );
    }

    for ( auto pWindow : Remaining )
    {
        if ( !pWindow->Independent() )
        {
            m_Settings.SetValue( "Layout/splitters", pWindow->Views()->SplitterState() );

            if ( pWindow == CurrentMapWindow() )
                break;
        }
    }

    m_Settings.SetValue( "Layout/geometry", WindowGeometry( *this ) );
    UpdateFaceSheetVisibility( nullptr );
    m_Settings.SetValue( "Layout/bars", saveState( DOCK_STATE_VERSION ) );
    m_Settings.SetValue( "Layout/sidebarHeights", m_pSidebar->Heights() );
    m_Settings.SetValue( "Layout/status", m_pStatusVisible->isChecked() );
    m_bQuitting = true;
    m_pArea->closeAllSubWindows();
    m_bQuitting = false;
    m_Settings.Sync();
    QMainWindow::closeEvent( pEvent );
}

void CMainWindow::ShowOptions()
{
    const auto *pActive = CurrentMapWindow();
    bool bStretch = m_Options.bStretchArches;
    bool bMultiple = m_Options.bMultipleObjectProperties;
    bool bBuilding = m_Options.Views.bWorldBuilding;
    EditOptions( *this, m_Options, m_GameProfiles, pActive ? pActive->Map()->strProfileID : QString{}, [&]( bool bChangedProfiles, const QString &strSelectedID )
                 {
                     ApplyProfiles( strSelectedID, bChangedProfiles );

                     if ( bBuilding != m_Options.Views.bWorldBuilding )
                     {
                         bBuilding = m_Options.Views.bWorldBuilding;

                         if ( !bBuilding )
                             m_Settings.SetValue( "Layout/buildingBarVisible", !m_pBuildingBar->isHidden() );
                     }

                     if ( bMultiple != m_Options.bMultipleObjectProperties )
                     {
                         bMultiple = m_Options.bMultipleObjectProperties;
                         ChangeInspectorMode( *this, bMultiple );
                         FollowObjectSelection();
                     }

                     if ( bStretch != m_Options.bStretchArches )
                     {
                         bStretch = m_Options.bStretchArches;

                         for ( auto pWindow : Windows() )
                             SetArchStretch( pWindow->Map()->Editing, bStretch );
                     }

                     ApplyShortcuts( m_Options.Shortcuts );
                     if ( m_fnReloadTerrain )
                         m_fnReloadTerrain();

                     const QSignalBlocker Hulls( m_pLoadHulls );
                     const QSignalBlocker Portals( m_pLoadPortals );
                     m_pLoadHulls->setChecked( m_Settings.Value( "Overlays/LoadHulls", false ).toBool() );
                     m_pLoadPortals->setChecked( m_Settings.Value( "Overlays/LoadPortals", false ).toBool() );
                     m_pRandomYaw->setChecked( m_Settings.Value( "Options/randomPointYaw", false ).toBool() );
                     m_pReturnToBlock->setChecked( m_Settings.Value( "Options/returnToBlock", false ).toBool() );
                     SetPreferences();
                 },
                 [this]( QColor Color )
                 {
                     auto Views = m_Options.Views;
                     Views.CameraColor = Color;

                     for ( auto pWindow : Windows() )
                         pWindow->Views()->SetPreferences( Views );
                 },
                 m_Settings, pActive ? pActive->Map()->strFilePath : QString{} );
}

void CMainWindow::SetPreferences()
{
    {
        const QSignalBlocker Quiet( m_pFilterTextures );
        m_pFilterTextures->setChecked( m_Options.Views.bFilterTextures );
    }

    ConfigureAutosave();
    std::set<OpenMap_t *> BeamChanges;

    for ( auto pWindow : Windows() )
    {
        auto &M = *pWindow->Map();

        if ( !m_Options.Views.bWorldBuilding && M.Tool == ViewTool::Extrude )
            SetMapTool( *pWindow, ViewTool::Selection );

        if ( pWindow->Views()->ActiveState().Preferences.bShowBeams != m_Options.Views.bShowBeams )
            BeamChanges.insert( &M );

        M.Editing.SetTextureLock( m_Options.Views.bTextureLock );
        M.Editing.SetVertexUVLock( m_Options.Views.bVertexUVLock );
        M.Editing.SetScaleTextureLock( m_Options.Views.bScaleTextureLock );
        M.Document.SetHistoryLimit( M.bHistoryDisabled ? 0 : m_Options.nHistoryLength );
        pWindow->Views()->SetPreferences( m_Options.Views );
    }

    for ( auto pMap : BeamChanges )
        if ( !pMap->CurrentEntityTargets().BeamSources.empty() )
            UpdatePointEntities( *pMap );

    UpdateActions();
    UpdateStatus();
}

void CMainWindow::ShowHelp()
{
    if ( !QDesktopServices::openUrl( QUrl( "https://twhl.info/wiki/index" ) ) )
        statusBar()->showMessage( tr( "Could not open https://twhl.info/wiki/index" ), 5000 );
}

}
