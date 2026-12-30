#include "application_identity.h"
#include "control_sizes.h"
#include "editor_options.h"
#include "recovery_store.h"
#include "steam_olive_palette.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QDialogButtonBox>
#include <QListWidget>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QColorDialog>
#include <limits>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QStyle>
#include <QPainter>
#include <QProxyStyle>
#include <QStyleFactory>
#include <QStyleOption>
#include <QStyleHints>
#include <QTabWidget>
#include <QVBoxLayout>

#ifdef Q_OS_WIN
#include "platform/windows_button_style.h"
#include <QDialog>
#include <QEvent>
#include <QPointer>
#include <QSet>
#include <QToolBar>
#include <QToolButton>
#endif

#include <algorithm>
#include <array>
#include <cmath>

namespace claw
{

namespace
{

constexpr std::array NEW_MAP_GRID_SIZES{ 1, 2, 4, 8, 16, 32, 64, 128, 256 };

class CDarkEditorStyle final : public QProxyStyle
{
public:
    CDarkEditorStyle()
        : QProxyStyle( QStyleFactory::create( "Fusion" ) )
    {
        setObjectName( "fusion" );
    }

    void drawPrimitive( PrimitiveElement Element, const QStyleOption *pOption, QPainter *pPainter,
                        const QWidget *pWidget ) const override
    {
        if ( Element != PE_IndicatorCheckBox && Element != PE_IndicatorItemViewItemCheck )
        {
            QProxyStyle::drawPrimitive( Element, pOption, pPainter, pWidget );

            return;
        }

        const bool bEnabled = pOption->state.testFlag( State_Enabled );
        const int iSide = std::min( pOption->rect.width(), pOption->rect.height() );
        QRect Box( 0, 0, iSide - 1, iSide - 1 );
        Box.moveCenter( pOption->rect.center() );
        pPainter->save();
        pPainter->translate( Box.topLeft() );
        pPainter->scale( Box.width() / 13.0, Box.height() / 13.0 );
        pPainter->setPen( bEnabled ? QColor( 177, 182, 186 ) : QColor( 100, 103, 106 ) );
        pPainter->setBrush( pOption->state.testFlag( State_Sunken ) ? QColor( 68, 71, 74 ) : QColor( 42, 44, 46 ) );
        pPainter->drawRect( QRectF( 0.5, 0.5, 12, 12 ) );

        pPainter->setRenderHint( QPainter::Antialiasing );
        pPainter->setPen( QPen( bEnabled ? Qt::white : Qt::gray, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin ) );

        if ( pOption->state.testFlag( State_NoChange ) )
            pPainter->drawLine( QPointF( 3, 6.5 ), QPointF( 10, 6.5 ) );
        else if ( pOption->state.testFlag( State_On ) )
            pPainter->drawPolyline( QPolygonF{ { 2.8, 6.4 }, { 5.4, 9.2 }, { 10.4, 3.6 } } );

        pPainter->restore();
    }
};

struct ThemeChoice_t
{
    EditorTheme Theme;
    const char *pszKey;
    const char *pszLabel;
};

constexpr ThemeChoice_t THEMES[] = {
    { EditorTheme::Light, "light", "Light" },
    { EditorTheme::Dark, "dark", "Dark" },
    { EditorTheme::SteamOlive, "steam-olive", "Steam Olive" } };

enum class Section
{
    Editing,
    Grid,
    Performance,
    Navigation,
    General
};

struct Switch_t
{
    const char *pszKey;
    const char *pszLabel;
    bool ViewPreferences_t::*pMember;
    Section SectionValue = Section::Editing;
};

constexpr Switch_t OPTIONS_2_D[] = {
    { "centerHandlesOnly", "Selection box selects by center handles only", &ViewPreferences_t::bCenterHandlesOnly },
    { "automaticSelection", "Automatic infinite selection in 2D windows", &ViewPreferences_t::bAutomaticSelection },
    { "arrowNudge", "Arrow keys nudge selected objects", &ViewPreferences_t::bArrowNudge },
    { "nudgeInHoveredView", "Use hovered 2D view for nudging", &ViewPreferences_t::bNudgeInHoveredView },
    { "keepGroupWhenCloning", "Keep group when clone-dragging", &ViewPreferences_t::bKeepGroupWhenCloning },
    { "reorientPrimitives", "Reorient primitives to drawing view", &ViewPreferences_t::bReorientPrimitives },
    { "crosshair", "Crosshair cursor", &ViewPreferences_t::bCrosshair },
    { "scrollbars", "Show scrollbars", &ViewPreferences_t::bScrollbars },
    { "drawVertices", "Draw vertices", &ViewPreferences_t::bDrawVertices },
    { "drawBrushDimensions", "Show dimensions when drawing brushes", &ViewPreferences_t::bDrawBrushDimensions },
    { "whiteOnBlack", "White on black", &ViewPreferences_t::bWhiteOnBlack },
    { "visGroupColors", "Use VisGroup colors", &ViewPreferences_t::bVISGroupColors },
    { "centerOnCamera", "Center 2D views on camera", &ViewPreferences_t::bCenterOnCamera },
    { "snapRotation", "Snap rotations by default", &ViewPreferences_t::bSnapRotation },
    { "hideSmallGrid", "Hide grid smaller than 4 pixels", &ViewPreferences_t::bHideSmallGrid, Section::Grid },
    { "highlight64", "Highlight every 64 units", &ViewPreferences_t::bHighlight64, Section::Grid },
    { "highlightGridLines", "Highlight grid intervals", &ViewPreferences_t::bHighlightGridLines, Section::Grid },
    { "highlight1024", "Highlight every 1024 units", &ViewPreferences_t::bHighlight1024, Section::Grid },
    { "dottedGrid", "Dotted grid", &ViewPreferences_t::bDottedGrid, Section::Grid } };

constexpr Switch_t OPTIONS_3_D[] = {
    { "worldBuilding", "Enable 3D World Building", &ViewPreferences_t::bWorldBuilding, Section::General },
    { "reverseSelection", "Reverse selection order", &ViewPreferences_t::bReverseSelection, Section::General },
    { "filterTextures", "Filter textures", &ViewPreferences_t::bFilterTextures, Section::Performance },
    { "mouseLook", "Enable mouselook", &ViewPreferences_t::bMouseLook, Section::Navigation },
    { "reverseMouseY", "Reverse mouse Y axis", &ViewPreferences_t::bReverseMouseY, Section::Navigation } };

struct IntegerOption_t
{
    const char *pszKey;
    const char *pszLabel;
    int ViewPreferences_t::*pMember;
    int iMinimum;
    int iMaximum;
};

constexpr IntegerOption_t GRID_OPTIONS[] = {
    { "gridIntensity", "Grid intensity (%)", &ViewPreferences_t::iGridIntensity, 0, 100 },
    { "highlightEvery", "Highlight every N grid lines", &ViewPreferences_t::iHighlightEvery, 1, 128 } };

struct DecimalOption_t
{
    const char *pszKey;
    const char *pszLabel;
    double ViewPreferences_t::*pMember;
    double dblMinimum;
    double dblMaximum;
    int iStepsPerUnit = 1;
};

constexpr DecimalOption_t DECIMAL_OPTIONS[] = {
    { "rotationStep", "Rotation step (degrees)", &ViewPreferences_t::dblRotationStep, 0.01, 180 },
    { "modelDistance", "Model distance (0 = far clip)", &ViewPreferences_t::dblModelDistance, 0, 65536 },
    { "farClip", "Back clipping plane (units)", &ViewPreferences_t::dblFarClip, 128, 65536 },
    { "horizontalFov", "Horizontal FOV (degrees)", &ViewPreferences_t::dblHorizontalFov, 30, 150 },
    { "mouseSensitivity", "Mouse sensitivity (multiplier)", &ViewPreferences_t::dblMouseSensitivity, 0.05, 10, 100 },
    { "forwardSpeed", "Forward speed (units/sec)", &ViewPreferences_t::dblForwardSpeed, 1, 8192 },
    { "timeToTopSpeed", "Time to top speed (sec)", &ViewPreferences_t::dblTimeToTopSpeed, 0, 5, 100 } };

#ifdef Q_OS_WIN
bool ThemedControl( QWidget &Widget )
{
    if ( qobject_cast<QPushButton *>( &Widget ) || qobject_cast<QComboBox *>( &Widget ) )
        return true;

    const auto *pTool = qobject_cast<QToolButton *>( &Widget );

    return pTool && ( pTool->toolButtonStyle() == Qt::ToolButtonTextOnly ||
                      ( pTool->defaultAction() && qobject_cast<QToolBar *>( pTool->parentWidget() ) ) );
}

class CWindowsControlStyle final : public QObject
{
public:
    explicit CWindowsControlStyle( QStyle &Style )
        : QObject( qApp ), m_Style( Style ), m_pLightButtons( WindowsButtonStyle( &Style ) ),
          m_pDarkButtons( WindowsButtonStyle( QStyleFactory::create( "fusion" ) ) )
    {
        m_pLightButtons->setParent( this );

        if ( m_pDarkButtons )
            m_pDarkButtons->setParent( this );

        qApp->installEventFilter( this );
        const auto PaletteValue = QApplication::palette();
        SetLight( PaletteValue.window().color().lightness() >= PaletteValue.windowText().color().lightness() );
    }

    void Add( QDialog &Dialog )
    {
        if ( m_Dialogs.contains( &Dialog ) )
            return;

        m_Dialogs.insert( &Dialog );
        connect( &Dialog, &QObject::destroyed, this, [this, pWidget = &Dialog]
                 {
                     m_Dialogs.remove( pWidget );
                 } );

        UpdateTree( Dialog );
    }

    void SetLight( bool bLight )
    {
        if ( m_bLight == bLight )
            return;

        m_bLight = bLight;

        if ( m_bLight )
        {
            auto PaletteValue = QApplication::palette();
            m_Style.polish( PaletteValue );
        }

        for ( auto pWidget : QApplication::allWidgets() )
            if ( !ThemedControl( *pWidget ) && Includes( *pWidget ) )
                Update( *pWidget );

        for ( auto pWidget : QApplication::allWidgets() )
            if ( ThemedControl( *pWidget ) )
                Update( *pWidget );
    }

private:
    bool eventFilter( QObject *pObject, QEvent *pEvent ) override
    {
        const auto Type = pEvent->type();

        if ( Type != QEvent::Polish && Type != QEvent::KeyPress && Type != QEvent::KeyRelease && Type != QEvent::Close )
            return false;

        auto pWidget = qobject_cast<QWidget *>( pObject );

        if ( !pWidget || !Includes( *pWidget ) )
            return false;

        if ( Type == QEvent::Polish )
        {
            Update( *pWidget );

            return false;
        }

        return ( m_bLight || Type != QEvent::KeyPress ) && m_Style.eventFilter( pObject, pEvent );
    }

    bool Includes( QWidget &Widget ) const
    {
        if ( ThemedControl( Widget ) )
            return true;

        for ( auto pParent = &Widget; pParent; pParent = pParent->parentWidget() )
            if ( auto pDialog = qobject_cast<QDialog *>( pParent ) )
                return m_Dialogs.contains( pDialog );

        return false;
    }

    void UpdateTree( QDialog &Dialog )
    {
        Update( Dialog );

        for ( auto pChild : Dialog.findChildren<QWidget *>() )
            if ( Includes( *pChild ) )
                Update( *pChild );
    }

    void Update( QWidget &Widget )
    {
        auto pCurrent = Widget.style();
        auto pApplication = QApplication::style();

        if ( pCurrent != &m_Style && pCurrent != pApplication && pCurrent != m_pLightButtons && pCurrent != m_pDarkButtons )
            return;

        if ( ThemedControl( Widget ) )
        {
            auto pThemed = m_bLight ? m_pLightButtons : m_pDarkButtons;

            if ( pCurrent != pThemed )
                Widget.setStyle( pThemed );
        }
        else if ( m_bLight && pCurrent != &m_Style )
        {
            Widget.setStyle( &m_Style );
        }
        else if ( !m_bLight && Widget.testAttribute( Qt::WA_SetStyle ) )
        {
            Widget.setStyle( nullptr );
        }
    }

    QStyle &m_Style;
    QStyle *m_pLightButtons;
    QStyle *m_pDarkButtons;
    bool m_bLight = false;
    QSet<QDialog *> m_Dialogs;
};

CWindowsControlStyle *WindowsControlStyle()
{
    static QPointer<CWindowsControlStyle> pAppearance;

    if ( !pAppearance && QApplication::platformName() == "windows" )
        if ( auto pStyle = QStyleFactory::create( "windowsvista" ) )
            pAppearance = new CWindowsControlStyle( *pStyle );

    return pAppearance;
}
#endif

}

void ApplyDialogStyle( QDialog &Dialog )
{
#ifdef Q_OS_WIN
    if ( auto pAppearance = WindowsControlStyle() )
        pAppearance->Add( Dialog );
#else
    Q_UNUSED( Dialog );
#endif
}

static QVariantList ColorValues( const ViewColors_t &Colors )
{
    QVariantList Values;

    for ( const auto &Color : Colors.Values )
        Values.push_back( Color );

    return Values;
}

static ViewColors_t ReadColors( const QVariantList &Values )
{
    ViewColors_t Colors;

    for ( int i = 0; i < ViewColors_t::Count && i < Values.size(); ++i )
    {
        const auto Color = Values[i].value<QColor>();

        if ( Color.isValid() )
            Colors.Values[i] = Color;
    }

    return Colors;
}

bool EditorOptions_t::EditViewColors( QWidget *pParent, CEditorSettings &Settings )
{
    QDialog Dialog( pParent );
    Dialog.setWindowTitle( QObject::tr( "Viewport Colours" ) );
    auto pLayout = new QVBoxLayout( &Dialog );
    auto pPresets = new QHBoxLayout;
    auto pNames = new QComboBox;
    pNames->setEditable( true );
    pNames->setInsertPolicy( QComboBox::NoInsert );
    pNames->lineEdit()->setPlaceholderText( QObject::tr( "Preset name" ) );
    auto Presets = Settings.Value( "Options/colourPresets" ).toMap();
    pNames->addItems( Presets.keys() );
    pNames->setCurrentIndex( -1 );
    pPresets->addWidget( pNames, 1 );
    auto pLoad = new QPushButton( QObject::tr( "Load" ) );
    auto pSave = new QPushButton( QObject::tr( "Save preset" ) );
    pPresets->addWidget( pLoad );
    pPresets->addWidget( pSave );
    pLayout->addLayout( pPresets );
    auto pList = new QListWidget;
    pList->addItems( { "2D background", "Minor grid", "Major grid", "World brushes", "Selected brushes", "Entity connections",
                       "Camera marker", "Vertex handles", "Clip plane", "Pointfile", "Portals", "Hull 0", "Hull 1", "Hull 2", "Hull 3", "3D background" } );
    pList->setCurrentRow( 0 );
    pList->setMinimumHeight( pList->sizeHintForRow( 0 ) * 10 );
    pLayout->addWidget( pList );

    auto pButtons = new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel | QDialogButtonBox::RestoreDefaults );
    auto pChange = pButtons->addButton( QObject::tr( "Change..." ), QDialogButtonBox::ActionRole );
    auto pReset = pButtons->addButton( QObject::tr( "Reset colour" ), QDialogButtonBox::ActionRole );
    pLayout->addWidget( pButtons );
    auto Colors = Views.Colors;
    auto Camera = Views.CameraColor;
    const auto fnColor = [&]( int i ) -> QColor &
    {
        return i == ViewColors_t::Count ? Camera : Colors.Values[i];
    };
    const auto fnRefresh = [&]
    {
        for ( int i = 0; i < pList->count(); ++i )
        {
            const auto &Color = fnColor( i );
            pList->item( i )->setData( Qt::DecorationRole, Color.isValid() ? QVariant( Color ) : QVariant{} );
            pList->item( i )->setToolTip( Color.isValid() ? Color.name() : QObject::tr( "Editor default" ) );
        }
    };
    const auto fnChange = [&]
    {
        if ( pList->currentRow() < 0 )
            return;

        auto &Color = fnColor( pList->currentRow() );
        const auto Choice = QColorDialog::getColor( Color.isValid() ? Color : QColor( Qt::white ), &Dialog );

        if ( Choice.isValid() )
        {
            Color = Choice;
            fnRefresh();
        }
    };
    QObject::connect( pList, &QListWidget::itemActivated, &Dialog, fnChange );
    QObject::connect( pChange, &QPushButton::clicked, &Dialog, fnChange );
    QObject::connect( pReset, &QPushButton::clicked, &Dialog, [&]
                      {
                          const int i = pList->currentRow();

                          if ( i < 0 )
                              return;

                          fnColor( i ) = i == ViewColors_t::Count ? ViewPreferences_t{}.CameraColor : ViewColors_t{}.Values[i];
                          fnRefresh();
                      } );
    QObject::connect( pButtons->button( QDialogButtonBox::RestoreDefaults ), &QPushButton::clicked, &Dialog, [&]
                      {
                          Colors = {};
                          Camera = ViewPreferences_t{}.CameraColor;
                          fnRefresh();
                      } );
    QObject::connect( pNames, &QComboBox::currentTextChanged, &Dialog, [&]( const QString &strName )
                      {
                          pLoad->setEnabled( Presets.contains( strName.trimmed() ) );
                          pSave->setEnabled( !strName.trimmed().isEmpty() );
                      } );
    pLoad->setEnabled( false );
    pSave->setEnabled( false );
    QObject::connect( pSave, &QPushButton::clicked, &Dialog, [&]
                      {
                          const auto strName = pNames->currentText().trimmed();
                          auto Values = ColorValues( Colors );
                          Values.push_back( Camera );
                          Presets.insert( strName, Values );

                          if ( pNames->findText( strName ) < 0 )
                              pNames->addItem( strName );

                          pNames->setCurrentText( strName );
                          pLoad->setEnabled( true );
                      } );
    QObject::connect( pLoad, &QPushButton::clicked, &Dialog, [&]
                      {
                          auto Values = Presets.value( pNames->currentText().trimmed() ).toList();

                          if ( !Values.empty() )
                          {
                              Camera = Values.takeLast().value<QColor>();
                              Colors = ReadColors( Values );
                              fnRefresh();
                          }
                      } );
    QObject::connect( pButtons, &QDialogButtonBox::accepted, &Dialog, &QDialog::accept );
    QObject::connect( pButtons, &QDialogButtonBox::rejected, &Dialog, &QDialog::reject );
    fnRefresh();

    if ( Dialog.exec() != QDialog::Accepted )
        return false;

    Settings.SetValue( "Options/colourPresets", Presets );
    Views.Colors = Colors;
    Views.CameraColor = Camera;

    return true;
}

void EditorOptions_t::Load( CEditorSettings &Settings )
{
    if ( Settings.Value( "Options/previewLighting" ).toBool() )
    {
        const auto fnMigrate = [&]( const QString &strKey, bool bCameraByDefault )
        {
            const auto Prior = Settings.Value( strKey ).toList();

            if ( ( Prior.isEmpty() && bCameraByDefault ) ||
                 ( Prior.size() == 2 && Prior[0].toInt() == int( Projection::Camera ) && Prior[1].toInt() != int( DisplayMode::Wireframe ) ) )
                Settings.SetValue( strKey, QVariantList{ int( Projection::Camera ), int( DisplayMode::LightingPreview ) } );
        };

        fnMigrate( "Layout/independentMode", true );

        for ( int iLoopIndex = 0; iLoopIndex < 4; ++iLoopIndex )
            fnMigrate( QString( "Layout/paneModes/%1" ).arg( iLoopIndex ), iLoopIndex == 0 );
    }

    Settings.Remove( "Options/previewLighting" );
    LoadShortcuts( Settings, Shortcuts );
    Theme = Settings.Value( "Options/darkMode", false ).toBool() ? EditorTheme::Dark : EditorTheme::Light;
    const auto strThemeKey = Settings.Value( "Options/theme" ).toString();

    for ( const auto &Choice : THEMES )
        if ( strThemeKey == Choice.pszKey )
            Theme = Choice.Theme;

    bIndependentWindows = Settings.Value( "Options/independentWindows", bIndependentWindows ).toBool();
    bLoadWindowPositions = Settings.Value( "Options/loadWindowPositions", bLoadWindowPositions ).toBool();
    bMultipleObjectProperties = Settings.Value( "Options/multipleObjectProperties", bMultipleObjectProperties ).toBool();
    bShowRoomDialog = Settings.Value( "Options/showRoomDialog", bShowRoomDialog ).toBool();
    bModernEntityProperties = Settings.Value( "Options/modernEntityProperties", bModernEntityProperties ).toBool();

    bStretchArches = Settings.Value( "Options/stretchArches", bStretchArches ).toBool();
    bFaceAlignedNewTextures = Settings.Value( "Options/faceAlignedNewTextures", bFaceAlignedNewTextures ).toBool();
    const auto fnRange = [&]( const QString &strKey, int iDefault, int iMin, int iMax )
    {
        const int iValue = Settings.Value( strKey, iDefault ).toInt();

        return iValue >= iMin && iValue <= iMax ? iValue : iDefault;
    };

    nHistoryLength = fnRange( "Options/historyLength", nHistoryLength, 1, 1000 );

    bAutosaveEnabled = Settings.Value( "Options/autosaveEnabled", bAutosaveEnabled ).toBool();
    nAutosaveMinutes = fnRange( "Options/autosaveMinutes", nAutosaveMinutes, 1, 120 );
    strAutosaveDirectory = Settings.Value( "Options/autosaveDirectory" ).toString();
    nAutosaveIterations = fnRange( "Options/autosaveIterations", nAutosaveIterations, 1, 1000 );
    nAutosaveMegabytes = fnRange( "Options/autosaveMegabytes", nAutosaveMegabytes, 1, 1048576 );

    Views.bLiveEntityPreview = Settings.Value( "Options/liveEntityPreview", true ).toBool();
    Views.bShowEntitySprites = Settings.Value( "Options/showEntitySprites", true ).toBool();
    Views.bShowBeams = Settings.Value( "Options/showBeams", true ).toBool();
    Views.bAnimateModels = Settings.Value( "Options/animateModels", true ).toBool();
    Views.bShowUV = Settings.Value( "Options/showUV", false ).toBool();
    Views.bVertexUVLock = Settings.Value( "Options/vertexUVLock", false ).toBool();
    Views.bSnapToVertex = Settings.Value( "Options/snapToVertex", false ).toBool();
    Views.bShowGizmo = Settings.Value( "Options/showGizmo", true ).toBool();
    Views.bShowHandles = Settings.Value( "Options/showHandles", false ).toBool();
    Views.bSelectThrough = Settings.Value( "Options/selectThrough", false ).toBool();
    Views.bLocalAxes = Settings.Value( "Options/localAxes", false ).toBool();
    Views.bAxisX = Settings.Value( "Options/axisX", false ).toBool();
    Views.bAxisY = Settings.Value( "Options/axisY", false ).toBool();
    Views.bAxisZ = Settings.Value( "Options/axisZ", false ).toBool();
    Views.bSnapToEdge = Settings.Value( "Options/snapToEdge", false ).toBool();
    Views.Colors = ReadColors( Settings.Value( "Options/viewportColours" ).toList() );
    if ( Settings.Contains( "Options/cameraBackground" ) )
        Views.CameraColor = Settings.Value( "Options/cameraBackground" ).value<QColor>();

    if ( !Views.CameraColor.isValid() )
        Views.CameraColor = ViewPreferences_t{}.CameraColor;

    const int nExtent = Settings.Value( "Options/gridExtent", 4096 ).toInt();
    Views.nGridExtent = nExtent > 0 ? nExtent : 4096;
    Views.bShowModels2D = Settings.Value( "Options/showModels2D", true ).toBool();

    Views.bTransparentToolTextures = Settings.Value( "Options/transparentToolTextures", Views.bTransparentToolTextures ).toBool();
    Views.bBrushEntityOpacity = Settings.Value( "Options/brushEntityOpacity", Views.bBrushEntityOpacity ).toBool();
    Views.bShowHintSkip = Settings.Value( "Options/showHintSkip", Views.bShowHintSkip ).toBool();
    Views.bShowTriggers = Settings.Value( "Options/showTriggers", Views.bShowTriggers ).toBool();
    Views.bShowClip = Settings.Value( "Options/showClip", Views.bShowClip ).toBool();
    Views.bTransparentNullFaces = Settings.Value( "Options/transparentNullFaces", false ).toBool();
    Views.bShowNullFaces = Settings.Value( "Options/showNullFaces", Views.bShowNullFaces ).toBool();
    Views.bPreviewSky = Settings.Value( "Options/previewSky", Views.bPreviewSky ).toBool();
    Views.bAnimateMaterials = Settings.Value( "Options/animateMaterials", Views.bAnimateMaterials ).toBool();
    Views.bSelectionOutline = Settings.Value( "Options/selectionOutline", Views.bSelectionOutline ).toBool();

    Views.bScaleTextureLock = Settings.Value( "Options/scaleTextureLock", Views.bScaleTextureLock ).toBool();
    Views.bTextureLock = Settings.Value( "Options/textureLock", Views.bTextureLock ).toBool();
    Views.bGroupWhileIgnoring = Settings.Value( "Options/groupWhileIgnoring", Views.bGroupWhileIgnoring ).toBool();
    Views.bSelectByHandles = Settings.Value( "Options/selectByHandles", Views.bSelectByHandles ).toBool();
    const int nSize = Settings.Value( "Options/newMapGridSize", nNewMapGridSize ).toInt();

    if ( std::ranges::find( NEW_MAP_GRID_SIZES, nSize ) != NEW_MAP_GRID_SIZES.end() )
        nNewMapGridSize = nSize;

    for ( const auto Option : OPTIONS_2_D )
        Views.*Option.pMember = Settings.Value( QStringLiteral( "Options/" ) + Option.pszKey, Views.*Option.pMember ).toBool();

    for ( const auto Option : OPTIONS_3_D )
        Views.*Option.pMember = Settings.Value( QStringLiteral( "Options/" ) + Option.pszKey, Views.*Option.pMember ).toBool();

    for ( const auto Option : GRID_OPTIONS )
        Views.*Option.pMember = fnRange( QStringLiteral( "Options/" ) + Option.pszKey, Views.*Option.pMember,
                                         Option.iMinimum, Option.iMaximum );

    for ( const auto Option : DECIMAL_OPTIONS )
    {
        bool bValid = false;
        const auto dblValue = Settings.Value( QStringLiteral( "Options/" ) + Option.pszKey, Views.*Option.pMember ).toDouble( &bValid );

        if ( bValid && dblValue >= Option.dblMinimum && dblValue <= Option.dblMaximum )
            Views.*Option.pMember = dblValue;
    }
}

void EditorOptions_t::Save( CEditorSettings &Settings ) const
{
    SaveShortcuts( Settings, Shortcuts );
    for ( const auto &Choice : THEMES )
        if ( Theme == Choice.Theme )
            Settings.SetValue( "Options/theme", Choice.pszKey );

    Settings.Remove( "Options/darkMode" );
    Settings.SetValue( "Options/independentWindows", bIndependentWindows );
    Settings.SetValue( "Options/loadWindowPositions", bLoadWindowPositions );
    Settings.SetValue( "Options/multipleObjectProperties", bMultipleObjectProperties );
    Settings.SetValue( "Options/showRoomDialog", bShowRoomDialog );
    Settings.SetValue( "Options/modernEntityProperties", bModernEntityProperties );

    Settings.SetValue( "Options/stretchArches", bStretchArches );
    Settings.SetValue( "Options/faceAlignedNewTextures", bFaceAlignedNewTextures );
    Settings.SetValue( "Options/newMapGridSize", nNewMapGridSize );
    Settings.SetValue( "Options/historyLength", nHistoryLength );

    Settings.SetValue( "Options/autosaveEnabled", bAutosaveEnabled );
    Settings.SetValue( "Options/autosaveMinutes", nAutosaveMinutes );
    Settings.SetValue( "Options/autosaveDirectory", strAutosaveDirectory );
    Settings.SetValue( "Options/autosaveIterations", nAutosaveIterations );
    Settings.SetValue( "Options/autosaveMegabytes", nAutosaveMegabytes );

    Settings.SetValue( "Options/liveEntityPreview", Views.bLiveEntityPreview );
    Settings.SetValue( "Options/showEntitySprites", Views.bShowEntitySprites );
    Settings.SetValue( "Options/showBeams", Views.bShowBeams );
    Settings.SetValue( "Options/animateModels", Views.bAnimateModels );
    Settings.SetValue( "Options/showUV", Views.bShowUV );
    Settings.SetValue( "Options/vertexUVLock", Views.bVertexUVLock );
    Settings.SetValue( "Options/snapToVertex", Views.bSnapToVertex );
    Settings.SetValue( "Options/showGizmo", Views.bShowGizmo );
    Settings.SetValue( "Options/showHandles", Views.bShowHandles );
    Settings.SetValue( "Options/selectThrough", Views.bSelectThrough );
    Settings.SetValue( "Options/localAxes", Views.bLocalAxes );
    Settings.SetValue( "Options/axisX", Views.bAxisX );
    Settings.SetValue( "Options/axisY", Views.bAxisY );
    Settings.SetValue( "Options/axisZ", Views.bAxisZ );
    Settings.SetValue( "Options/snapToEdge", Views.bSnapToEdge );
    Settings.SetValue( "Options/viewportColours", ColorValues( Views.Colors ) );
    Settings.SetValue( "Options/cameraBackground", Views.CameraColor );
    Settings.SetValue( "Options/gridExtent", Views.nGridExtent );
    Settings.SetValue( "Options/showModels2D", Views.bShowModels2D );

    Settings.SetValue( "Options/transparentToolTextures", Views.bTransparentToolTextures );
    Settings.SetValue( "Options/brushEntityOpacity", Views.bBrushEntityOpacity );
    Settings.SetValue( "Options/showHintSkip", Views.bShowHintSkip );
    Settings.SetValue( "Options/showTriggers", Views.bShowTriggers );
    Settings.SetValue( "Options/showClip", Views.bShowClip );
    Settings.SetValue( "Options/transparentNullFaces", Views.bTransparentNullFaces );
    Settings.SetValue( "Options/showNullFaces", Views.bShowNullFaces );
    Settings.SetValue( "Options/previewSky", Views.bPreviewSky );
    Settings.SetValue( "Options/animateMaterials", Views.bAnimateMaterials );
    Settings.SetValue( "Options/selectionOutline", Views.bSelectionOutline );

    Settings.SetValue( "Options/scaleTextureLock", Views.bScaleTextureLock );
    Settings.SetValue( "Options/textureLock", Views.bTextureLock );
    Settings.SetValue( "Options/groupWhileIgnoring", Views.bGroupWhileIgnoring );
    Settings.SetValue( "Options/selectByHandles", Views.bSelectByHandles );

    for ( const auto Option : OPTIONS_2_D )
        Settings.SetValue( QStringLiteral( "Options/" ) + Option.pszKey, Views.*Option.pMember );

    for ( const auto Option : OPTIONS_3_D )
        Settings.SetValue( QStringLiteral( "Options/" ) + Option.pszKey, Views.*Option.pMember );

    for ( const auto Option : GRID_OPTIONS )
        Settings.SetValue( QStringLiteral( "Options/" ) + Option.pszKey, Views.*Option.pMember );

    for ( const auto Option : DECIMAL_OPTIONS )
        Settings.SetValue( QStringLiteral( "Options/" ) + Option.pszKey, Views.*Option.pMember );
}

bool DarkEditorStyleActive()
{
    return dynamic_cast<CDarkEditorStyle *>( QApplication::style() ) != nullptr;
}

void EditorOptions_t::ApplyAppearance() const
{
#ifdef Q_OS_WIN
    auto pControls = WindowsControlStyle();
#endif
    const bool bDarkMode = Theme != EditorTheme::Light;
    const QString strStyle = bDarkMode ? "fusion" : "windows";

    const bool bDarkStyle = DarkEditorStyleActive();

    if ( Theme == EditorTheme::Dark && !bDarkStyle )
        QApplication::setStyle( new CDarkEditorStyle );
    else if ( Theme != EditorTheme::Dark && ( bDarkStyle || QApplication::style()->name().compare( strStyle, Qt::CaseInsensitive ) != 0 ) )
        QApplication::setStyle( strStyle );

    QApplication::styleHints()->setColorScheme( bDarkMode ? Qt::ColorScheme::Dark : Qt::ColorScheme::Light );
    QApplication::setPalette( Theme == EditorTheme::SteamOlive ? SteamOlivePalette() : QPalette{} );
    const auto PaletteValue = QApplication::palette();

    if ( ( PaletteValue.window().color().lightness() < PaletteValue.windowText().color().lightness() ) != bDarkMode )
    {
        QPalette Fallback( bDarkMode ? QColor( 55, 55, 55 ) : QColor( 240, 240, 240 ) );

        if ( bDarkMode )
        {
            Fallback.setColor( QPalette::Base, QColor( 35, 35, 35 ) );
            Fallback.setColor( QPalette::Link, QColor( 112, 183, 255 ) );
            Fallback.setColor( QPalette::LinkVisited, QColor( 208, 158, 255 ) );
        }

        QApplication::setPalette( Fallback );
    }
#ifdef Q_OS_WIN
    // Peter: Changing styles restores Qt's platform fonts for menus and other
    // widget classes. Apply the system smoothing preference after that reset.
    // https://github.com/qt/qtbase/blob/v6.10.2/src/widgets/kernel/qapplication.cpp#L939-L944
    ApplyWindowsFontSmoothing();

    if ( pControls )
        pControls->SetLight( !bDarkMode );
#endif
}

void EditorOptions_t::AddPages( QTabWidget &Tabs, const std::function<void( QColor )> &fnBackground )
{
    int iPage = 0;
    auto fnPage = [&]( const QString &strName, const QString &strHelp )
    {
        auto pWidget = new QWidget;
        pWidget->setWhatsThis( strHelp );
        Tabs.insertTab( iPage++, pWidget, strName );

        return new QVBoxLayout( pWidget );
    };

    auto fnGroup = []( QBoxLayout *pParent, const QString &strTitle )
    {
        auto pBox = new QGroupBox( strTitle );
        pParent->addWidget( pBox );

        return new QFormLayout( pBox );
    };

    auto fnAddSwitch = []( QFormLayout *pForm, const char *pszLabel, bool &bValue )
    {
        auto pControl = new QCheckBox( pszLabel );
        pControl->setChecked( bValue );
        QObject::connect( pControl, &QCheckBox::toggled, pControl, [&bValue]( bool bChecked )
                          {
                              bValue = bChecked;
                          } );

        pForm->addRow( pControl );

        return pControl;
    };

    auto pGeneral = fnPage( "General", "Window Setup applies when you open or create a map. Undo levels sets the "
                                       "history limit for each map. Stretch arches makes a partial arch fill its drawn rectangle. "
                                       "Autosave keeps recent iterations of each modified map in the selected directory." );
    auto pWindow = fnGroup( pGeneral, "Window Setup" );
    auto pThemeChoice = new QComboBox;
    pThemeChoice->setObjectName( "EditorTheme" );

    for ( const auto &Choice : THEMES )
        pThemeChoice->addItem( Choice.pszLabel, static_cast<int>( Choice.Theme ) );

    pThemeChoice->setCurrentIndex( pThemeChoice->findData( static_cast<int>( Theme ) ) );
    pWindow->addRow( "Theme", pThemeChoice );
    QObject::connect( pThemeChoice, &QComboBox::currentIndexChanged, pThemeChoice, [this, pThemeChoice]
                      {
                          Theme = static_cast<EditorTheme>( pThemeChoice->currentData().toInt() );
                          ApplyAppearance();
                      } );

    auto pIndependent = fnAddSwitch( pWindow, "Use independent window configurations for new maps", bIndependentWindows );
    auto pLoad = fnAddSwitch( pWindow, "Load default window positions with maps", bLoadWindowPositions );
    pLoad->setEnabled( bIndependentWindows );
    QObject::connect( pIndependent, &QCheckBox::toggled, pLoad, &QWidget::setEnabled );
    auto pMisc = fnGroup( pGeneral, "Miscellaneous" );
    fnAddSwitch( pMisc, "Allow multiple Object Properties windows", bMultipleObjectProperties )->setObjectName( "MultipleObjectProperties" );
    fnAddSwitch( pMisc, "Show Default Room Properties for new maps", bShowRoomDialog )->setObjectName( "ShowRoomDialog" );
    auto pModern = fnAddSwitch( pMisc, "Use modern Entity Properties dialogs", bModernEntityProperties );
    pModern->setObjectName( "ModernEntityProperties" );
    pModern->setToolTip( "Use the two-column property list and field help the next time you open Entity Properties." );

    auto pHistory = new IntegerField;
    pHistory->setObjectName( "UndoLevels" );
    pHistory->setRange( 1, 1000 );
    pHistory->setValue( nHistoryLength );
    QObject::connect( pHistory, &QSpinBox::valueChanged, pHistory, [this]( int iValue )
                      {
                          nHistoryLength = iValue;
                      } );

    pMisc->addRow( "Undo levels", pHistory );
    fnAddSwitch( pMisc, "Allow Group and Ungroup while Ignore Groups is active", Views.bGroupWhileIgnoring );
    fnAddSwitch( pMisc, "Stretch arches to fit original bounding rectangle", bStretchArches )->setObjectName( "StretchArches" );
    auto pRecovery = fnGroup( pGeneral, "Autosave" );
    auto pAutosave = fnAddSwitch( pRecovery, "Enable autosave", bAutosaveEnabled );
    pAutosave->setObjectName( "AutosaveEnabled" );

    auto pInterval = new IntegerField;
    pInterval->setObjectName( "AutosaveMinutes" );
    pInterval->setRange( 1, 120 );
    pInterval->setValue( nAutosaveMinutes );
    pInterval->setSuffix( " min" );
    pInterval->setEnabled( bAutosaveEnabled );
    QObject::connect( pInterval, &QSpinBox::valueChanged, pInterval, [this]( int iValue )
                      {
                          nAutosaveMinutes = iValue;
                      } );

    QObject::connect( pAutosave, &QCheckBox::toggled, pInterval, &QWidget::setEnabled );
    pRecovery->addRow( "Autosave interval", pInterval );

    auto pDirectoryRow = new QHBoxLayout;
    auto pDirectory = new QLineEdit( QDir::toNativeSeparators( strAutosaveDirectory ) );
    pDirectory->setObjectName( "AutosaveDirectory" );
    pDirectory->setPlaceholderText( QDir::toNativeSeparators( CRecoveryStore().Directory() ) );

    auto pBrowse = new QPushButton( "Browse..." );
    pBrowse->setObjectName( "BrowseAutosaveDirectory" );
    pDirectoryRow->addWidget( pDirectory, 1 );
    pDirectoryRow->addWidget( pBrowse );
    pRecovery->addRow( "Autosave Directory", pDirectoryRow );
    QObject::connect( pDirectory, &QLineEdit::textChanged, pDirectory, [this]( const QString &strText )
                      {
                          strAutosaveDirectory = QDir::fromNativeSeparators( strText.trimmed() );
                      } );

    QObject::connect( pBrowse, &QPushButton::clicked, pDirectory, [pDirectory]
                      {
                          const auto strInitial = pDirectory->text().isEmpty() ? pDirectory->placeholderText() : pDirectory->text();
                          const auto strPath = QFileDialog::getExistingDirectory( pDirectory, "Autosave Directory", strInitial );

                          if ( !strPath.isEmpty() )
                              pDirectory->setText( QDir::toNativeSeparators( strPath ) );
                      } );

    auto fnAddLimit = [&]( const char *pszName, const char *pszLabel, int &iValue, int iMaximum )
    {
        auto pSpin = new IntegerField;
        pSpin->setObjectName( pszName );
        pSpin->setRange( 1, iMaximum );
        pSpin->setValue( iValue );
        QObject::connect( pSpin, &QSpinBox::valueChanged, pSpin, [&iValue]( int iNext )
                          {
                              iValue = iNext;
                          } );

        pRecovery->addRow( pszLabel, pSpin );
    };

    fnAddLimit( "AutosaveIterations", "Number of map iterations to save", nAutosaveIterations, 1000 );
    fnAddLimit( "AutosaveMegabytes", "Amount of disk space used for autosaves (in megabytes)", nAutosaveMegabytes, 1048576 );
    pGeneral->addStretch();

    auto pPlanar = fnPage( "2D Views", "These controls affect selection, drawing, and the grid in orthographic views. "
                                       "Default grid size applies to new maps. Use [ and ] to change it while editing." );
    auto pColumns = new QHBoxLayout;
    pPlanar->addLayout( pColumns );
    auto pEditing = fnGroup( pColumns, "Options" );
    auto pGrid = fnGroup( pColumns, "Grid" );
    auto pGridSize = new QComboBox;
    pGridSize->setObjectName( "NewMapGridSize" );

    for ( int nSize : NEW_MAP_GRID_SIZES )
        pGridSize->addItem( QString::number( nSize ), nSize );

    pGridSize->setCurrentIndex( pGridSize->findData( nNewMapGridSize ) );
    QObject::connect( pGridSize, &QComboBox::currentIndexChanged, pGridSize, [this, pGridSize]( int iIndex )
                      {
                          nNewMapGridSize = pGridSize->itemData( iIndex ).toInt();
                      } );

    pGrid->addRow( "Default grid size", pGridSize );

    for ( const auto Option : OPTIONS_2_D )
    {
        fnAddSwitch( Option.SectionValue == Section::Grid ? pGrid : pEditing, Option.pszLabel, Views.*Option.pMember )
            ->setObjectName( Option.pszKey );
    }

    for ( const auto Option : GRID_OPTIONS )
    {
        auto pControl = new IntegerField;
        pControl->setObjectName( Option.pszKey );
        pControl->setRange( Option.iMinimum, Option.iMaximum );
        pControl->setValue( Views.*Option.pMember );
        QObject::connect( pControl, &QSpinBox::valueChanged, pControl, [this, Option]( int iValue )
                          {
                              Views.*Option.pMember = iValue;
                          } );

        if ( Option.pMember == &ViewPreferences_t::iGridIntensity )
        {
            auto pSlider = new QSlider( Qt::Horizontal );
            pSlider->setAccessibleName( Option.pszLabel );
            pSlider->setRange( Option.iMinimum, Option.iMaximum );
            pSlider->setValue( pControl->value() );
            QObject::connect( pSlider, &QSlider::valueChanged, pControl, &QSpinBox::setValue );
            QObject::connect( pControl, &QSpinBox::valueChanged, pSlider, &QSlider::setValue );

            auto pRow = new QHBoxLayout;
            pRow->addWidget( pSlider, 1 );
            pRow->addWidget( pControl );
            pGrid->addRow( Option.pszLabel, pRow );
        }
        else
        {
            pGrid->addRow( Option.pszLabel, pControl );
        }
    }

    auto pExtent = new IntegerField;
    pExtent->setObjectName( "GridExtent" );
    pExtent->setRange( 1, std::numeric_limits<int>::max() );
    pExtent->setValue( Views.nGridExtent );
    pExtent->setToolTip( "Display only. Your game and compiler determine map limits." );
    QObject::connect( pExtent, &QSpinBox::valueChanged, pExtent, [this]( int nExtent )
                      {
                          Views.nGridExtent = nExtent;
                      } );
    pGrid->addRow( "Grid extent", pExtent );
    pPlanar->addStretch();

    auto pCamera = fnPage( "3D Views", "The back clipping plane sets the camera’s drawing distance. Texture filtering "
                                       "smooths magnified surfaces. Hover over the camera view to move with WASD or the wheel. "
                                       "Z toggles mouselook. Forward speed and time to top speed control travel and acceleration. "
                                       "Horizontal FOV sets the perspective camera's field of view. "
                                       "Mouse sensitivity scales how far the camera turns when you move the mouse." );
    auto pPerformance = fnGroup( pCamera, "Performance" );
    auto pNavigation = fnGroup( pCamera, "Navigation" );
    auto pSelection = fnGroup( pCamera, "General" );
    auto pBackground = new QPushButton;
    pBackground->setObjectName( "CameraBackground" );
    pBackground->setAccessibleName( "Camera background" );
    pBackground->setToolTip( "Choose the 3D camera background colour" );
    pBackground->setSizePolicy( QSizePolicy::Expanding, QSizePolicy::Fixed );
    pBackground->setMinimumHeight( pExtent->sizeHint().height() );

    const auto fnUpdateSwatch = [this, pBackground]
    {
        pBackground->setStyleSheet( QString( "QPushButton#CameraBackground { background-color: %1; border: 1px solid palette(mid); } "
                                             "QPushButton#CameraBackground:hover, QPushButton#CameraBackground:focus { border: 2px solid palette(highlight); }" )
                                        .arg( Views.CameraColor.name() ) );
    };

    fnUpdateSwatch();
    pSelection->addRow( "Camera background", pBackground );
    QObject::connect( pBackground, &QPushButton::clicked, pBackground, [this, pBackground, fnBackground, fnUpdateSwatch]
                      {
                          QColorDialog Dialog( Views.CameraColor, pBackground->window() );
                          Dialog.setWindowTitle( "Camera background" );
                          Dialog.setOption( QColorDialog::DontUseNativeDialog );

                          if ( fnBackground )
                              QObject::connect( &Dialog, &QColorDialog::currentColorChanged, &Dialog, fnBackground );

                          if ( Dialog.exec() == QDialog::Accepted )
                              Views.CameraColor = Dialog.currentColor();

                          fnUpdateSwatch();

                          if ( fnBackground )
                              fnBackground( Views.CameraColor );
                      } );

    for ( const auto Option : OPTIONS_3_D )
    {
        auto pTarget = Option.SectionValue == Section::General ? pSelection : Option.SectionValue == Section::Performance ? pPerformance
                                                                                                                          : pNavigation;
        fnAddSwitch( pTarget, Option.pszLabel, Views.*Option.pMember );
    }

    QList<std::pair<QLabel *, DecimalField *>> CameraRows;
    int nLabelWidth = 0;
    int nValueWidth = 0;

    for ( const auto Option : DECIMAL_OPTIONS )
    {
        auto pControl = new DecimalField;
        pControl->setObjectName( Option.pszKey );
        pControl->setRange( Option.dblMinimum, Option.dblMaximum );
        pControl->setSingleStep( 1.0 / Option.iStepsPerUnit );
        pControl->setValue( Views.*Option.pMember );
        QObject::connect( pControl, &QDoubleSpinBox::valueChanged, pControl, [this, Option]( double dblValue )
                          {
                              Views.*Option.pMember = dblValue;
                          } );

        if ( Option.pMember == &ViewPreferences_t::dblRotationStep )
        {
            pControl->setToolTip( "Applies to rotation handles in both 2D and 3D views." );
            pEditing->addRow( Option.pszLabel, pControl );

            continue;
        }

        auto pSlider = new QSlider( Qt::Horizontal );
        pSlider->setAccessibleName( Option.pszLabel );
        pSlider->setObjectName( QString::fromLatin1( Option.pszKey ) + "Slider" );
        const int iStepsPerUnit = Option.iStepsPerUnit;
        pSlider->setRange( qRound( Option.dblMinimum * iStepsPerUnit ), qRound( Option.dblMaximum * iStepsPerUnit ) );
        pSlider->setValue( qRound( pControl->value() * iStepsPerUnit ) );
        QObject::connect( pSlider, &QSlider::valueChanged, pControl, [pControl, iStepsPerUnit]( int iValue )
                          {
                              pControl->setValue( double( iValue ) / iStepsPerUnit );
                          } );

        QObject::connect( pControl, &QDoubleSpinBox::valueChanged, pSlider, [pSlider, iStepsPerUnit]( double dblValue )
                          {
                              const QSignalBlocker Quiet( pSlider );
                              pSlider->setValue( qRound( dblValue * iStepsPerUnit ) );
                          } );

        auto pRow = new QHBoxLayout;
        pRow->addWidget( pSlider, 1 );
        pRow->addWidget( pControl );

        auto pLabel = new QLabel( Option.pszLabel );
        pLabel->setBuddy( pSlider );
        ( Option.pMember == &ViewPreferences_t::dblFarClip || Option.pMember == &ViewPreferences_t::dblModelDistance ? pPerformance : pNavigation )->addRow( pLabel, pRow );
        CameraRows.append( { pLabel, pControl } );
        nLabelWidth = std::max( nLabelWidth, pLabel->sizeHint().width() );
        nValueWidth = std::max( nValueWidth, pControl->sizeHint().width() );
    }

    for ( const auto &[pLabel, pControl] : CameraRows )
    {
        pLabel->setMinimumWidth( nLabelWidth );
        pControl->setMinimumWidth( nValueWidth );
    }

    pCamera->addStretch();
}

}
