#include "main_window.h"
#include "keyboard_shortcuts.h"

#include "map_views.h"
#include "map_window.h"

#include <QComboBox>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QLabel>
#include <QMenu>
#include <QMdiArea>
#include <QPushButton>
#include <QRandomGenerator>
#include <QScreen>
#include <QScrollArea>
#include <QStatusBar>
#include <QStyle>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <map>
#include <optional>
#include <ranges>

namespace claw
{

using std::optional;

namespace
{

const CBrush *FaceBrush( const OpenMap_t &Map, FaceID_t Face )
{
    const auto *pBrush = Map.Document.FindBrush( Face.Brush );

    return pBrush && Face.iFace < pBrush->Faces().size() ? pBrush : nullptr;
}

Vec3 Point( QVector3D vecVector )
{
    return { vecVector.x(), vecVector.y(), vecVector.z() };
}

bool SelectsFaces( FaceClickMode Mode )
{
    return Mode == FaceClickMode::Select || Mode == FaceClickMode::LiftAndSelect;
}

optional<TextureFace_t> LatestSelectedFace( const OpenMap_t &Map )
{
    const auto Face = Map.FaceSelection.Latest( [&]( FaceID_t ID )
                                                {
                                                    return !Map.Hidden.contains( ID.Brush ) && FaceBrush( Map, ID );
                                                } );

    if ( !Face )
        return {};

    return TextureFace_t{ *Map.Document.FindBrush( Face->Brush ), Face->iFace };
}

FaceValues ProjectionValues( const TextureProjection_t &Texture )
{
    return { Texture.vecOffset.dblX, Texture.vecOffset.dblY, Texture.vecScale.dblX, Texture.vecScale.dblY, Texture.dblRotation, { Texture.vecUAxis.dblX, Texture.vecUAxis.dblY, Texture.vecUAxis.dblZ, Texture.vecVAxis.dblX, Texture.vecVAxis.dblY, Texture.vecVAxis.dblZ } };
}

FaceSheet_t SheetFor( const OpenMap_t &Map )
{
    FaceSheet_t Sheet;
    const auto fnRetainCommon = []( optional<double> &Common, double dblNext )
    {
        if ( Common != dblNext )
            Common.reset();
    };

    for ( const auto ID : Map.FaceSelection.Faces() )
    {
        const auto *pBrush = FaceBrush( Map, ID );

        if ( !pBrush )
            continue;

        const auto &Face = pBrush->Faces()[ID.iFace];
        const auto &Texture = Face.Texture;

        if ( Sheet.iSelected++ == 0 )
        {
            Sheet.Values = ProjectionValues( Texture );
        }
        else
        {
            fnRetainCommon( Sheet.Values.OffsetU, Texture.vecOffset.dblX );
            fnRetainCommon( Sheet.Values.OffsetV, Texture.vecOffset.dblY );
            fnRetainCommon( Sheet.Values.ScaleU, Texture.vecScale.dblX );
            fnRetainCommon( Sheet.Values.ScaleV, Texture.vecScale.dblY );
            fnRetainCommon( Sheet.Values.Rotation, Texture.dblRotation );
            const auto Next = ProjectionValues( Texture );

            for ( std::size_t iLoopIndex = 0; iLoopIndex < Next.Axes.size(); ++iLoopIndex )
                fnRetainCommon( Sheet.Values.Axes[iLoopIndex], *Next.Axes[iLoopIndex] );
        }

        Sheet.iWorldAligned += IsFaceTextureAligned( Texture, Face.Plane.vecNormal, TextureAlignment::World );
        Sheet.iFaceAligned += IsFaceTextureAligned( Texture, Face.Plane.vecNormal, TextureAlignment::Face );
    }

    if ( Map.LiftedFace )
    {
        if ( const auto *pBrush = FaceBrush( Map, *Map.LiftedFace ) )
        {
            Sheet.Values = ProjectionValues( pBrush->Faces()[Map.LiftedFace->iFace].Texture );
            Sheet.bLifted = true;
        }
    }

    return Sheet;
}

optional<TextureProjection_t> WithValues( const TextureProjection_t &Texture, Vec3 vecRotationAxis, const FaceValues &Values,
                                          const TextureProjection_t *pRotationSource = nullptr )
{
    auto ProjectionValue = Values.Rotation ? RotateFaceTexture( pRotationSource ? *pRotationSource : Texture,
                                                                vecRotationAxis, *Values.Rotation )
                                           : optional{ Texture };

    if ( !ProjectionValue )
        return {};

    ProjectionValue->vecOffset = { Values.OffsetU.value_or( Texture.vecOffset.dblX ), Values.OffsetV.value_or( Texture.vecOffset.dblY ) };
    ProjectionValue->vecScale = { Values.ScaleU.value_or( Texture.vecScale.dblX ), Values.ScaleV.value_or( Texture.vecScale.dblY ) };
    const std::array Components{ &ProjectionValue->vecUAxis.dblX, &ProjectionValue->vecUAxis.dblY, &ProjectionValue->vecUAxis.dblZ,
                                 &ProjectionValue->vecVAxis.dblX, &ProjectionValue->vecVAxis.dblY, &ProjectionValue->vecVAxis.dblZ };

    for ( std::size_t iLoopIndex = 0; iLoopIndex < Components.size(); ++iLoopIndex )
        if ( Values.Axes[iLoopIndex] )
            *Components[iLoopIndex] = *Values.Axes[iLoopIndex];

    return ProjectionValue;
}

optional<TextureProjection_t> PaintValues( const TextureProjection_t &Texture, FaceValues Values )
{
    // Peter: Rotate the existing projection frame, including skew, independently of the face winding.
    const auto Axis = Texture.ProjectionNormal();

    if ( !Axis )
        return {};

    if ( Values.ScaleU && std::abs( *Values.ScaleU ) < 0.001 )
        Values.ScaleU = 1;

    if ( Values.ScaleV && std::abs( *Values.ScaleV ) < 0.001 )
        Values.ScaleV = 1;

    Values.Axes = {};

    return WithValues( Texture, *Axis, Values );
}

void NormalizeShifts( TextureProjection_t &Texture, const OpenMap_t &Map )
{
    const auto pMaterial = Map.TextureCatalog.Find( QString::fromStdString( Texture.strName ) );

    if ( !pMaterial || pMaterial->Image.isNull() )
        return;

    Texture.vecOffset.dblX = std::fmod( Texture.vecOffset.dblX, pMaterial->Image.width() );
    Texture.vecOffset.dblY = std::fmod( Texture.vecOffset.dblY, pMaterial->Image.height() );
}

using FaceUpdates = std::vector<std::pair<FaceID_t, TextureProjection_t>>;

optional<std::map<ObjectID_t, CBrush>> TexturedBrushes( const OpenMap_t &Map, const FaceUpdates &Updates )
{
    std::map<ObjectID_t, std::vector<FaceTextureChange_t>> Changes;

    for ( const auto &[ID, ProjectionValue] : Updates )
        Changes[ID.Brush].push_back( { ID.iFace, ProjectionValue } );

    std::map<ObjectID_t, CBrush> Brushes;

    for ( const auto &[ID, Replacement] : Changes )
    {
        const auto pBrush = Map.Document.FindBrush( ID );
        auto Updated = pBrush ? pBrush->WithFaceTextures( Replacement ) : std::nullopt;

        if ( !Updated )
            return {};

        Brushes.emplace( ID, std::move( *Updated ) );
    }

    return Brushes;
}

FaceUpdates FitSelection( const OpenMap_t &Map, const std::vector<TextureFace_t> &Faces, Vec2_t vecRepeats, bool bTogether )
{
    FaceUpdates Changes;
    auto Target = Faces.begin();

    for ( const auto ID : Map.FaceSelection.Faces() )
    {
        const auto &Face = Target->Brush.get().Faces()[Target->iIndex];
        const auto pTexture = Map.TextureCatalog.Find( QString::fromStdString( Face.Texture.strName ) );

        if ( !pTexture )
            return {};

        // Peter: Fit the requested span in texels. The original projection supplies the axes and mirror signs.
        const Vec2_t vecSize{ pTexture->Image.width() * vecRepeats.dblX, pTexture->Image.height() * vecRepeats.dblY };
        const auto Extent = bTogether ? std::span<const TextureFace_t>( Faces ) : std::span<const TextureFace_t>( &*Target, 1 );
        auto Projection = FitFaceTexture( Face.Texture, *Target, Extent, vecSize );

        if ( !Projection )
            return {};

        Changes.emplace_back( ID, std::move( *Projection ) );
        ++Target;
    }

    return Changes;
}

}

QString OpenMap_t::FaceMaterial() const
{
    if ( FaceTextureOverride )
        return *FaceTextureOverride;

    if ( LiftedFace )
        if ( const auto *pBrush = FaceBrush( *this, *LiftedFace ) )
            return QString::fromStdString( pBrush->Faces()[LiftedFace->iFace].Texture.strName );

    optional<QString> Common;

    for ( const auto ID : FaceSelection.Faces() )
    {
        if ( const auto *pBrush = FaceBrush( *this, ID ) )
        {
            const auto strName = QString::fromStdString( pBrush->Faces()[ID.iFace].Texture.strName );

            if ( Common && Common->compare( strName, Qt::CaseInsensitive ) != 0 )
                return {};

            Common = strName;
        }
    }

    return Common.value_or( strCurrentTexture );
}

void CMainWindow::FlipSelectedDecal( OpenMap_t &Map )
{
    const auto *pDecal = SelectedDecal( Map );

    if ( !pDecal )
        return;

    const FaceID_t Face{ pDecal->Brush, pDecal->iFace };
    const auto *pBrush = FaceBrush( Map, Face );

    if ( !pBrush )
        return;

    auto ProjectionValue = pBrush->Faces()[Face.iFace].Texture;
    const double dblCenter = ProjectionValue.Texels( pDecal->vecOrigin ).dblX;
    ProjectionValue.vecScale.dblX = -ProjectionValue.vecScale.dblX;
    ProjectionValue.vecOffset.dblX += dblCenter - ProjectionValue.Texels( pDecal->vecOrigin ).dblX;
    CommitFaceTextures( Map, { { Face, ProjectionValue } } );
}

void CMainWindow::InitializeFaceInspector()
{
    m_pFaceSheet = new QDialog( this, Qt::Tool );
    m_pFaceSheet->setAttribute( Qt::WA_ShowWithoutActivating );
    m_pFaceSheet->setObjectName( "Surface Editor" );
    m_pFaceSheet->setWindowTitle( tr( "Face Properties" ) );
    m_pFaceSheet->addAction( m_Tools.at( static_cast<std::size_t>( ViewTool::Face ) ) );
    m_pFaceInspector = new FaceInspector( m_pFaceSheet );
    addActions( m_pFaceInspector->actions() );
    auto pUV = m_pFaceInspector->findChild<QCheckBox *>( "ShowTextureAxes" );
    pUV->setChecked( m_Options.Views.bShowUV );
    connect( pUV, &QCheckBox::toggled, this, [this]( bool bChecked )
             {
                 m_Options.Views.bShowUV = bChecked;
                 m_Options.Save( m_Settings );
                 SetPreferences();
             } );

    auto *pLayout = new QVBoxLayout( m_pFaceSheet );
    pLayout->setContentsMargins( 0, 0, 0, 0 );
    const int iFrame = style()->pixelMetric( QStyle::PM_MdiSubWindowFrameWidth, nullptr, m_pFaceSheet );
    const int iTitle = style()->pixelMetric( QStyle::PM_TitleBarHeight, nullptr, m_pFaceSheet );
    const int nHeight = screen()->availableGeometry().height() - 2 * iFrame - iTitle;
    const QSize Preferred = m_pFaceInspector->sizeHint();

    if ( Preferred.height() > nHeight )
    {
        auto *pScroll = new QScrollArea( m_pFaceSheet );
        pScroll->setFrameShape( QFrame::NoFrame );
        pScroll->setWidgetResizable( true );
        pScroll->setWidget( m_pFaceInspector );
        pScroll->setFixedSize( Preferred.width() + style()->pixelMetric( QStyle::PM_ScrollBarExtent ), nHeight );
        pLayout->addWidget( pScroll );
    }
    else
    {
        pLayout->addWidget( m_pFaceInspector );
    }

    pLayout->setSizeConstraint( QLayout::SetFixedSize );

    m_pFaceInspector->SetTextureModels( m_pTextureGroups->model(), m_pTextures->model() );
    connect( m_pFaceInspector, &FaceInspector::textureGroupChosen, m_pTextureGroups, &QComboBox::setCurrentIndex );
    connect( m_pFaceInspector, &FaceInspector::textureChosen, this, [this]( const QString &strName )
             {
                 if ( auto pActive = CurrentMapWindow() )
                     SetCurrentTexture( *pActive->Map(), strName, true );
             } );
    connect( m_pFaceInspector, &FaceInspector::replaceTexturesRequested, this, [this]
             {
                 if ( auto pWindow = CurrentMapWindow() )
                     ReplaceTextures( *pWindow, pWindow->Map()->FaceMaterial() );
             } );

    for ( auto pButton : m_pFaceInspector->findChildren<QPushButton *>() )
        pButton->setAutoDefault( false );

    connect( m_pFaceInspector, &FaceInspector::browseTexturesRequested, this, [this]
             {
                 if ( auto pWindow = CurrentMapWindow() )
                     BrowseMapTextures( *pWindow, TextureBrowseTarget::Faces );
             } );

    m_pShowFaceSheet = m_pElements->addAction( tr( "Surface Editor" ) );
    m_pShowFaceSheet->setObjectName( "ShowFaceSheet" );
    m_pShowFaceSheet->setCheckable( true );
    connect( m_pShowFaceSheet, &QAction::triggered, this, [this]( bool bShown )
             {
                 if ( auto pActive = CurrentMapWindow() )
                     SetMapTool( *pActive, bShown ? ViewTool::Face : ViewTool::Selection );
             } );
    connect( m_pFaceSheet, &QDialog::rejected, this, [this]
             {
                 m_Settings.setValue( "Layout/faceProperties", m_pFaceSheet->saveGeometry() );

                 if ( auto pActive = CurrentMapWindow(); pActive && pActive->Map()->Tool == ViewTool::Face )
                     SetMapTool( *pActive, ViewTool::Selection );
             } );
    connect( m_pFaceInspector, &FaceInspector::clickModeChanged, this, [this]( FaceClickMode Mode )
             {
                 if ( auto pActive = CurrentMapWindow() )
                 {
                     auto &Map = *pActive->Map();
                     Map.FaceClickModeValue = Mode;

                     if ( SelectsFaces( Mode ) && Map.LiftedFace )
                     {
                         Map.LiftedFace.reset();
                     }

                     UpdateFaceInspector( &Map, false );
                 }
             } );
    connect( m_pFaceInspector, &FaceInspector::highlightChanged, this, [this]( bool bVisible )
             {
                 if ( auto pActive = CurrentMapWindow() )
                 {
                     pActive->Map()->bFaceHighlight = bVisible;
                     UpdateFaceViews( *pActive->Map() );
                 }
             } );
    connect( m_pFaceInspector, &FaceInspector::projectionEdited, this,
             [this, Previous = optional<DocumentVersion_t>{}, RotationSources = std::map<FaceID_t, TextureProjection_t>{}]( const FaceValues &Values, bool bContinuing ) mutable
             {
                 auto pActive = CurrentMapWindow();

                 if ( !pActive || pActive->Map()->Tool != ViewTool::Face )
                     return;

                 auto &Map = *pActive->Map();

                 if ( !bContinuing || Previous != Map.Document.Version() )
                 {
                     Previous.reset();
                     RotationSources.clear();
                 }

                 std::vector<std::pair<FaceID_t, TextureProjection_t>> Changes;

                 for ( auto ID : Map.FaceSelection.Faces() )
                 {
                     const auto *pBrush = FaceBrush( Map, ID );

                     if ( !pBrush )
                         return;

                     const auto &Face = pBrush->Faces()[ID.iFace];
                     auto Edit = Values;

                     if ( Edit.bRelativeRotation && Edit.Rotation )
                         *Edit.Rotation += Face.Texture.dblRotation;

                     const auto *pRotationSource = Edit.Rotation ? &RotationSources.try_emplace( ID, Face.Texture ).first->second : nullptr;
                     auto Projected = WithValues( Face.Texture, Face.Plane.vecNormal, Edit, pRotationSource );

                     if ( !Projected )
                         return;

                     Changes.emplace_back( ID, std::move( *Projected ) );
                 }

                 if ( const auto Version = CommitFaceTextures( Map, Changes, Previous ) )
                     Previous = Version;
             } );
    connect( m_pFaceInspector, &FaceInspector::adjustRequested, this, [this]( FaceAdjustment Adjustment )
             {
                 if ( auto pActive = CurrentMapWindow() )
                 {
                     AdjustFaces( *pActive->Map(), Adjustment );
                     UpdateFaceInspector( pActive->Map().get(), false );
                 }
             } );
}

void CMainWindow::PlaceFaceSheet()
{
    if ( m_pFaceSheet->restoreGeometry( m_Settings.value( "Layout/faceProperties" ).toByteArray() ) )
        return;

    m_pFaceSheet->adjustSize();

    QRect Workspace( m_pArea->mapToGlobal( QPoint{} ), m_pArea->size() );
    Workspace.adjust( Workspace.width() / 3, fontMetrics().height(), 0, 0 );
    const QRect Available = screen()->availableGeometry();
    Workspace = Workspace.intersected( Available );
    QPoint Position = QStyle::alignedRect( layoutDirection(), Qt::AlignHCenter | Qt::AlignTop, m_pFaceSheet->size(), Workspace ).topLeft();
    const int iTitle = style()->pixelMetric( QStyle::PM_TitleBarHeight, nullptr, m_pFaceSheet );
    const int iFrame = style()->pixelMetric( QStyle::PM_MdiSubWindowFrameWidth, nullptr, m_pFaceSheet );
    Position.setY( std::max( Available.top(), std::min( Position.y(), Available.bottom() + 1 - m_pFaceSheet->height() - iTitle - 2 * iFrame ) ) );
    m_pFaceSheet->move( Position );
}

void CMainWindow::SetMapTool( CMapWindow &Window, ViewTool Tool, bool bSeedFaceSelection )
{
    if ( Tool == ViewTool::Extrude && !m_Options.Views.bWorldBuilding )
        return;

    const auto pMap = Window.Map();

    if ( Tool == ViewTool::Face && !bSeedFaceSelection )
        pMap->bNeedsFaceSeed = false;

    if ( pMap->Tool != Tool )
    {
        pMap->Editing.Deactivate();

        if ( Tool != ViewTool::Entity && pMap->EntityDraft )
            CancelEntityDraft( *pMap );

        if ( Tool == ViewTool::Face && SelectsFaces( pMap->FaceClickModeValue ) )
        {
            const auto &Brushes = pMap->Editing.GetSelection();

            if ( bSeedFaceSelection && ( pMap->bNeedsFaceSeed || ( pMap->FaceSelection.Faces().empty() && !pMap->LiftedFace ) ) && !Brushes.empty() )
            {
                const auto ExplicitTexture = pMap->FaceTextureOverride;
                pMap->ResetFaceSelection();
                pMap->FaceTextureOverride = ExplicitTexture;

                for ( const auto ID : Brushes )
                {
                    if ( pMap->Hidden.contains( ID ) )
                        continue;

                    if ( const auto *pBrush = pMap->Document.FindBrush( ID ) )
                        for ( std::size_t iLoopIndex = 0; iLoopIndex < pBrush->Faces().size(); ++iLoopIndex )
                            pMap->FaceSelection.Select( { ID, iLoopIndex } );
                }
            }

            pMap->bNeedsFaceSeed = false;
        }
    }

    pMap->Tool = Tool;

    for ( auto pSibling : Windows( pMap.get() ) )
        pSibling->Views()->SetTool( Tool, pSibling == &Window );

    const auto *pActive = CurrentMapWindow();

    if ( pActive && pActive->Map() == pMap )
    {
        UpdateFaceSheetVisibility( pMap.get() );
        UpdateActions();
        UpdateObjectTypes( pMap.get() );
    }

    UpdateFaceViews( *pMap );
    UpdateAnnotationViews( *pMap );
}

void CMainWindow::UpdateFaceViews( OpenMap_t &Map )
{
    for ( auto pWindow : Windows( &Map ) )
        pWindow->Views()->SetFaceMask( Map.FaceSelection.Faces(), Map.bFaceHighlight && Map.Tool == ViewTool::Face );

    if ( ActiveDocument() == &Map.Document )
    {
        UpdateFaceInspector( &Map );
        UpdateActions();
    }
}

void CMainWindow::UpdateFaceInspector( const OpenMap_t *pMap, bool bResetValues )
{
    if ( !m_pFaceInspector )
        return;

    m_pFaceInspector->setEnabled( pMap && pMap->Tool == ViewTool::Face );
    m_pFaceInspector->Synchronize( pMap ? pMap->FaceClickModeValue : FaceClickMode::LiftAndSelect,
                                   !pMap || pMap->bFaceHighlight, pMap ? SheetFor( *pMap ) : FaceSheet_t{}, bResetValues );
    UpdateFaceTexturePreview( pMap );
}

void CMainWindow::ClearFaceSelection( OpenMap_t &Map )
{
    Map.ResetFaceSelection();
    UpdateFaceViews( Map );
}

void CMainWindow::HandleFaceClick( CMapWindow &Window, FaceHit HitValue, QVector3D vecRight, QVector3D vecUp,
                                   Qt::MouseButton Button, Qt::KeyboardModifiers Modifiers )
{
    auto &Map = *Window.Map();
    const auto *pBrush = FaceBrush( Map, HitValue.ID );

    if ( !pBrush || Map.Hidden.contains( HitValue.ID.Brush ) )
        return;

    const auto Mode = Map.FaceClickModeValue;
    const bool bRightClick = Button == Qt::RightButton;
    const bool bFromView = !bRightClick && Mode == FaceClickMode::ProjectFromView;

    const bool bOtherFaces = !bRightClick && Mode == FaceClickMode::NullUnselected;
    const bool bNull = bOtherFaces || ( !bRightClick && Mode == FaceClickMode::NullSelected );

    if ( bRightClick || bFromView || bNull || Mode == FaceClickMode::Material || PaintsFaceValues( Mode ) )
    {
        const bool bApplyValues = bRightClick || PaintsFaceValues( Mode );
        const bool bCopyAxes = !bRightClick && Mode == FaceClickMode::MaterialAxesAndValues;
        const bool bTransfer = bApplyValues && ( GestureActive( "drag.transfer", Modifiers ) ||
                                                 ( !bRightClick && ( GestureActive( "drag.whole", Modifiers ) || GestureActive( "drag.faceToggle", Modifiers ) ) ) );
        const auto Donor = bTransfer || bCopyAxes ? LatestSelectedFace( Map ) : std::nullopt;
        const auto Values = bApplyValues && !bTransfer ? m_pFaceInspector->Values() : FaceValues{};
        const bool bWholeBrush = bOtherFaces || ( bRightClick && GestureActive( "drag.whole", Modifiers ) );
        std::string strMaterial;

        if ( bNull )
            strMaterial = "NULL";
        else if ( !bFromView )
            strMaterial = Map.FaceMaterial().toStdString();

        const std::size_t iBegin = bWholeBrush ? 0 : HitValue.ID.iFace;
        const std::size_t iEnd = bWholeBrush ? pBrush->Faces().size() : HitValue.ID.iFace + 1;

        std::vector<std::pair<FaceID_t, TextureProjection_t>> Changes;

        for ( std::size_t iLoopIndex = iBegin; iLoopIndex < iEnd; ++iLoopIndex )
        {
            // Peter: NULL to Unselected spares the clicked face and affects only its siblings on this brush.
            // https://shared.akamai.steamstatic.com/store_item_assets/steam/apps/496450/manuals/VDKManual.pdf#page=67
            if ( bOtherFaces && iLoopIndex == HitValue.ID.iFace )
                continue;

            const auto &Face = pBrush->Faces()[iLoopIndex];
            optional<TextureProjection_t> ProjectionValue = Face.Texture;

            if ( bTransfer )
            {
                if ( Donor )
                    ProjectionValue = TransferFaceTexture( *Donor, { *pBrush, iLoopIndex } );
            }
            else if ( bApplyValues )
                ProjectionValue = PaintValues( Face.Texture, Values );
            else if ( bFromView )
                ProjectionValue = ProjectFaceTextureFromView( Face.Texture, Face.Plane.vecNormal, HitValue.vecPoint, Point( vecRight ), Point( -vecUp ) );

            if ( !ProjectionValue )
            {
                statusBar()->showMessage( "This texture projection could not be applied to the face.", 5000 );

                return;
            }

            ProjectionValue->strName = strMaterial.empty() ? Face.Texture.strName : strMaterial;

            if ( Donor && bTransfer )
                NormalizeShifts( *ProjectionValue, Map );

            if ( Donor && bCopyAxes )
            {
                const auto &Source = Donor->Brush.get().Faces()[Donor->iIndex];

                if ( &Source != &Face )
                {
                    ProjectionValue->vecUAxis = Source.Texture.vecUAxis;
                    ProjectionValue->vecVAxis = Source.Texture.vecVAxis;
                    ProjectionValue->vecOffset = Source.Texture.vecOffset;
                }
            }

            if ( *ProjectionValue != Face.Texture )
                Changes.emplace_back( FaceID_t{ HitValue.ID.Brush, iLoopIndex }, std::move( *ProjectionValue ) );
        }

        if ( !Changes.empty() )
            CommitFaceTextures( Map, Changes );

        return;
    }

    if ( Mode == FaceClickMode::Lift )
    {
        Map.LiftedFace = HitValue.ID;
        Map.FaceTextureOverride.reset();
        SetCurrentTexture( Map, QString::fromStdString( pBrush->Faces()[HitValue.ID.iFace].Texture.strName ) );
        UpdateFaceInspector( &Map );

        return;
    }

    const bool bExtend = GestureActive( "drag.faceToggle", Modifiers );
    const auto ExplicitTexture = Mode == FaceClickMode::Select ? Map.FaceTextureOverride : std::nullopt;

    if ( !bExtend )
        Map.ResetFaceSelection();
    else
        Map.LiftedFace.reset();

    Map.bNeedsFaceSeed = false;
    Map.FaceTextureOverride = ExplicitTexture;

    if ( GestureActive( "drag.whole", Modifiers ) )
    {
        for ( std::size_t iLoopIndex = 0; iLoopIndex < pBrush->Faces().size(); ++iLoopIndex )
            if ( iLoopIndex != HitValue.ID.iFace )
                Map.FaceSelection.Select( { HitValue.ID.Brush, iLoopIndex } );

        Map.FaceSelection.Select( HitValue.ID );
    }
    else if ( Map.FaceSelection.Faces().contains( HitValue.ID ) )
    {
        Map.FaceSelection.Deselect( HitValue.ID );
    }
    else
    {
        Map.FaceSelection.Select( HitValue.ID );
    }

    if ( Mode == FaceClickMode::LiftAndSelect && Map.FaceSelection.Faces().contains( HitValue.ID ) )
        SetCurrentTexture( Map, QString::fromStdString( pBrush->Faces()[HitValue.ID.iFace].Texture.strName ) );

    UpdateFaceViews( Map );
}

optional<DocumentVersion_t> CMainWindow::CommitFaceTextures( OpenMap_t &Map,
                                                             const std::vector<std::pair<FaceID_t, TextureProjection_t>> &Updates, optional<DocumentVersion_t> Previous )
{
    auto Brushes = TexturedBrushes( Map, Updates );

    if ( !Brushes )
    {
        statusBar()->showMessage( "The requested projection is invalid on a selected face.", 5000 );

        return {};
    }

    auto Edit = Map.Document.BeginEdit();

    for ( auto &[ID, Brush] : *Brushes )
        Edit.Replace( ID, std::move( Brush ) );

    if ( auto ResultValue = Map.Document.Commit( Edit, Previous ) )
    {
        RefreshDocument( Map.Document, *ResultValue );

        return ResultValue->Version;
    }

    return {};
}

void CMainWindow::PreviewDecal( CMapWindow &Window, optional<FaceHit> HitValue )
{
    const auto &Map = *Window.Map();
    std::shared_ptr<const DecalView_t> pPreview;
    const auto *pBrush = HitValue ? Map.Document.FindBrush( HitValue->ID.Brush ) : nullptr;

    if ( const auto *pTexture = pBrush ? Map.TextureCatalog.Find( Map.strCurrentTexture ) : nullptr )
    {
        const auto &Image = pTexture->DecalImage.isNull() ? pTexture->Image : pTexture->DecalImage;

        if ( auto Decal = ProjectDecalOnFace( HitValue->ID.Brush, *pBrush, HitValue->ID.iFace, HitValue->vecPoint, Image ) )
            pPreview = std::make_shared<DecalView_t>( std::move( *Decal ) );
    }

    Window.Views()->SetDecalPreview( std::move( pPreview ) );
}

void CMainWindow::FitTextureDialog( OpenMap_t &Map, const std::vector<TextureFace_t> &Faces )
{
    QDialog Dialog( m_pFaceSheet );
    Dialog.setWindowTitle( tr( "Fit Texture" ) );
    auto pLayout = new QFormLayout( &Dialog );
    auto pHorizontal = new QDoubleSpinBox;
    auto pVertical = new QDoubleSpinBox;

    for ( auto pField : { pHorizontal, pVertical } )
    {
        pField->setDecimals( 4 );
        pField->setRange( 0.0001, 65536 );
        pField->setSingleStep( 0.25 );
    }

    pHorizontal->setObjectName( "FitHorizontal" );
    pVertical->setObjectName( "FitVertical" );
    pHorizontal->setValue( m_Settings.value( "TextureFit/horizontal", 1.0 ).toDouble() );
    pVertical->setValue( m_Settings.value( "TextureFit/vertical", 1.0 ).toDouble() );
    pLayout->addRow( tr( "Horizontal repeats" ), pHorizontal );
    pLayout->addRow( tr( "Vertical repeats" ), pVertical );
    auto pTogether = new QCheckBox( tr( "Treat as one" ) );
    auto pPreview = new QCheckBox( tr( "Preview" ) );
    pTogether->setChecked( m_pFaceInspector->Together() );
    pPreview->setChecked( true );
    pLayout->addRow( pTogether );
    pLayout->addRow( pPreview );
    auto pError = new QLabel( tr( "Check the face textures and projection." ) );
    pError->setWordWrap( true );
    pLayout->addRow( pError );
    auto pButtons = new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel );
    pLayout->addRow( pButtons );
    connect( pButtons, &QDialogButtonBox::accepted, &Dialog, &QDialog::accept );
    connect( pButtons, &QDialogButtonBox::rejected, &Dialog, &QDialog::reject );

    const auto Before = Map.Document.Version();
    FaceUpdates Updates;
    const auto fnRefresh = [&]
    {
        if ( Before != Map.Document.Version() || Map.FaceSelection.Faces().size() != Faces.size() )
        {
            Dialog.reject();

            return;
        }

        Updates = FitSelection( Map, Faces, { pHorizontal->value(), pVertical->value() }, pTogether->isChecked() );
        auto Brushes = TexturedBrushes( Map, Updates );
        const bool bValid = Brushes && !Brushes->empty();
        pButtons->button( QDialogButtonBox::Ok )->setEnabled( bValid );
        pError->setVisible( !bValid );
        std::shared_ptr<GeometryOverlay_t> pOverlay;

        if ( bValid && pPreview->isChecked() )
        {
            pOverlay = std::make_shared<GeometryOverlay_t>();
            pOverlay->VertexPreviews = std::move( *Brushes );
        }

        for ( auto pWindow : Windows( &Map ) )
            pWindow->Views()->SetFacePreview( pOverlay );
    };

    connect( pHorizontal, &QDoubleSpinBox::valueChanged, &Dialog, fnRefresh );
    connect( pVertical, &QDoubleSpinBox::valueChanged, &Dialog, fnRefresh );
    connect( pTogether, &QCheckBox::toggled, &Dialog, fnRefresh );
    connect( pPreview, &QCheckBox::toggled, &Dialog, fnRefresh );
    ApplyDialogStyle( Dialog );
    fnRefresh();
    const bool bAccepted = Dialog.exec() == QDialog::Accepted;

    for ( auto pWindow : Windows( &Map ) )
        pWindow->Views()->SetFacePreview( {} );

    if ( bAccepted && Before == Map.Document.Version() && !Updates.empty() )
    {
        m_Settings.setValue( "TextureFit/horizontal", pHorizontal->value() );
        m_Settings.setValue( "TextureFit/vertical", pVertical->value() );
        CommitFaceTextures( Map, Updates );
    }
}

void CMainWindow::AdjustFaces( OpenMap_t &Map, FaceAdjustment Adjustment )
{
    std::vector<TextureFace_t> Faces;

    for ( const auto ID : Map.FaceSelection.Faces() )
        if ( const auto *pBrush = FaceBrush( Map, ID ) )
            Faces.push_back( { *pBrush, ID.iFace } );

    if ( Faces.empty() || Faces.size() != Map.FaceSelection.Faces().size() )
        return;

    const bool bTogether = m_pFaceInspector->Together();

    if ( Adjustment == FaceAdjustment::FitRepeats )
    {
        FitTextureDialog( Map, Faces );

        return;
    }

    if ( Adjustment == FaceAdjustment::Fit )
    {
        const auto Updates = FitSelection( Map, Faces, { 1, 1 }, bTogether );

        if ( Updates.empty() )
            statusBar()->showMessage( tr( "Check that the face textures are loaded and the projection is valid." ), 5000 );
        else
            CommitFaceTextures( Map, Updates );

        return;
    }

    const auto Values = m_pFaceInspector->Values();
    const auto strMaterial = Adjustment == FaceAdjustment::Values ? Map.FaceMaterial().toStdString() : std::string{};
    std::vector<std::pair<FaceID_t, TextureProjection_t>> Changes;
    auto Target = Faces.begin();

    for ( const auto ID : Map.FaceSelection.Faces() )
    {
        const auto &Face = Target->Brush.get().Faces()[Target->iIndex];
        optional<TextureProjection_t> ProjectionValue;

        if ( Adjustment == FaceAdjustment::Justify )
        {
            const auto *pTexture = Map.TextureCatalog.Find( QString::fromStdString( Face.Texture.strName ) );

            if ( !pTexture )
            {
                statusBar()->showMessage( "Load the selected face textures before fitting or aligning them.", 5000 );

                return;
            }

            const Vec2_t vecSize{ double( pTexture->Image.width() ), double( pTexture->Image.height() ) };
            const auto Extent = bTogether ? std::span<const TextureFace_t>( Faces ) : std::span<const TextureFace_t>( &*Target, 1 );
            ProjectionValue = JustifyFaceTexture( Face.Texture, *Target, Extent, vecSize, m_pFaceInspector->Justification() );
        }
        else if ( Adjustment == FaceAdjustment::NoDraw )
        {
            ProjectionValue = Face.Texture;
            ProjectionValue->strName = "NULL";
        }
        else if ( Adjustment == FaceAdjustment::RandomShiftU || Adjustment == FaceAdjustment::RandomShiftV )
        {
            const bool bHorizontal = Adjustment == FaceAdjustment::RandomShiftU;
            const auto *pTexture = Map.TextureCatalog.Find( QString::fromStdString( Face.Texture.strName ) );
            const int iPeriod = std::max( 1, pTexture ? ( bHorizontal ? pTexture->Image.width() : pTexture->Image.height() ) : 64 );
            ProjectionValue = Face.Texture;
            auto &dblShift = bHorizontal ? ProjectionValue->vecOffset.dblX : ProjectionValue->vecOffset.dblY;

            if ( iPeriod > 1 && dblShift >= 0 && dblShift < iPeriod && dblShift == std::floor( dblShift ) )
            {
                const int iNext = QRandomGenerator::global()->bounded( iPeriod - 1 );
                dblShift = iNext >= dblShift ? iNext + 1 : iNext;
            }
            else
            {
                dblShift = QRandomGenerator::global()->bounded( iPeriod );
            }
        }
        else if ( Adjustment == FaceAdjustment::Values )
        {
            ProjectionValue = WithValues( Face.Texture, Face.Plane.vecNormal, Values );

            if ( ProjectionValue && !strMaterial.empty() )
                ProjectionValue->strName = strMaterial;
        }
        else
        {
            const auto Alignment = Adjustment == FaceAdjustment::WorldAlignment ? TextureAlignment::World : TextureAlignment::Face;
            ProjectionValue = AlignFaceTexture( Face.Texture, Face.Plane.vecNormal, Alignment );
        }

        if ( !ProjectionValue )
        {
            statusBar()->showMessage( "The requested projection is invalid on a selected face.", 5000 );

            return;
        }

        Changes.emplace_back( ID, std::move( *ProjectionValue ) );
        ++Target;
    }

    CommitFaceTextures( Map, Changes );
}

}
