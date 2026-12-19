#include "main_window.h"
#include "keyboard_shortcuts.h"

#include "map_views.h"
#include "map_window.h"

#include <QComboBox>
#include <QCheckBox>
#include <QDialog>
#include <QMenu>
#include <QMdiArea>
#include <QPushButton>
#include <QRandomGenerator>
#include <QScreen>
#include <QStatusBar>
#include <QStyle>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <map>
#include <ranges>

namespace pble
{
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

        std::optional<TextureFace_t> LatestSelectedFace( const OpenMap_t &Map )
        {
            // Peter: Selection order is stored oldest first for face remapping. The newest surviving pick is the donor.
            for ( const auto ID : Map.FaceSelectionOrder | std::views::reverse )
            {
                if ( Map.Hidden.contains( ID.Brush ) )
                    continue;

                if ( const auto *pBrush = FaceBrush( Map, ID ) )
                    return TextureFace_t{ *pBrush, ID.iFace };
            }

            return {};
        }

        FaceValues ProjectionValues( const TextureProjection_t &Texture )
        {
            return { Texture.vecOffset.dblX, Texture.vecOffset.dblY, Texture.vecScale.dblX, Texture.vecScale.dblY, Texture.dblRotation, { Texture.vecUAxis.dblX, Texture.vecUAxis.dblY, Texture.vecUAxis.dblZ, Texture.vecVAxis.dblX, Texture.vecVAxis.dblY, Texture.vecVAxis.dblZ } };
        }

        FaceSheet_t SheetFor( const OpenMap_t &Map )
        {
            FaceSheet_t Sheet;
            const auto fnRetainCommon = []( std::optional<double> &Common, double dblNext )
            {
                if ( Common != dblNext )
                    Common.reset();
            };

            for ( const auto ID : Map.SelectedFaces )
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

        std::optional<TextureProjection_t> WithValues( const TextureProjection_t &Texture, Vec3 vecRotationAxis, const FaceValues &Values,
                                                       const TextureProjection_t *pRotationSource = nullptr )
        {
            auto ProjectionValue = Values.Rotation ? RotateFaceTexture( pRotationSource ? *pRotationSource : Texture,
                                                                        vecRotationAxis, *Values.Rotation )
                                                   : std::optional{ Texture };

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

        std::optional<TextureProjection_t> PaintValues( const TextureProjection_t &Texture, FaceValues Values )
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
    }

    QString OpenMap_t::FaceMaterial() const
    {
        if ( FaceTextureOverride )
            return *FaceTextureOverride;

        if ( LiftedFace )
            if ( const auto *pBrush = FaceBrush( *this, *LiftedFace ) )
                return QString::fromStdString( pBrush->Faces()[LiftedFace->iFace].Texture.strName );

        std::optional<QString> Common;

        for ( const auto ID : SelectedFaces )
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

    const DecalView_t *CMainWindow::SelectedDecal( const OpenMap_t &Map ) const
    {
        if ( !Map.pPointDisplay || Map.PointSelection.size() != 1 || !Map.Editing.GetSelection().empty() )
            return nullptr;

        const auto Found = std::ranges::find( Map.pPointDisplay->Points, *Map.PointSelection.begin(), &PointEntityView_t::ID );

        return Found == Map.pPointDisplay->Points.end() ? nullptr : Found->pDecal.get();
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

        auto pLayout = new QVBoxLayout( m_pFaceSheet );
        pLayout->setContentsMargins( 0, 0, 0, 0 );
        pLayout->addWidget( m_pFaceInspector );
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
                 [this, Previous = std::optional<DocumentVersion_t>{}, RotationSources = std::map<FaceID_t, TextureProjection_t>{}]( const FaceValues &Values, bool bContinuing ) mutable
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

                     for ( auto ID : Map.SelectedFaces )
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
        Workspace = Workspace.intersected( screen()->availableGeometry() );
        m_pFaceSheet->move( QStyle::alignedRect( layoutDirection(), Qt::AlignHCenter | Qt::AlignTop,
                                                 m_pFaceSheet->size(), Workspace )
                                .topLeft() );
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

                if ( bSeedFaceSelection && ( pMap->bNeedsFaceSeed || ( pMap->SelectedFaces.empty() && !pMap->LiftedFace ) ) && !Brushes.empty() )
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
                                pMap->SelectFace( { ID, iLoopIndex } );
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
            pWindow->Views()->SetFaceMask( Map.SelectedFaces, Map.bFaceHighlight && Map.Tool == ViewTool::Face );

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
                std::optional<TextureProjection_t> ProjectionValue = Face.Texture;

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
                    Map.SelectFace( { HitValue.ID.Brush, iLoopIndex } );

            Map.SelectFace( HitValue.ID );
        }
        else if ( Map.SelectedFaces.contains( HitValue.ID ) )
        {
            Map.DeselectFace( HitValue.ID );
        }
        else
        {
            Map.SelectFace( HitValue.ID );
        }

        if ( Mode == FaceClickMode::LiftAndSelect && Map.SelectedFaces.contains( HitValue.ID ) )
            SetCurrentTexture( Map, QString::fromStdString( pBrush->Faces()[HitValue.ID.iFace].Texture.strName ) );

        UpdateFaceViews( Map );
    }

    std::optional<DocumentVersion_t> CMainWindow::CommitFaceTextures( OpenMap_t &Map,
                                                                      const std::vector<std::pair<FaceID_t, TextureProjection_t>> &Updates, std::optional<DocumentVersion_t> Previous )
    {
        std::map<ObjectID_t, std::vector<FaceTextureChange_t>> Changes;

        for ( const auto &[ID, ProjectionValue] : Updates )
            Changes[ID.Brush].push_back( { ID.iFace, ProjectionValue } );

        auto Edit = Map.Document.BeginEdit();

        for ( const auto &[ID, Replacement] : Changes )
        {
            const auto *pBrush = Map.Document.FindBrush( ID );
            auto Updated = pBrush ? pBrush->WithFaceTextures( Replacement ) : std::nullopt;

            if ( !Updated )
            {
                statusBar()->showMessage( "The requested projection is invalid on a selected face.", 5000 );

                return {};
            }

            Edit.Replace( ID, std::move( *Updated ) );
        }

        if ( auto ResultValue = Map.Document.Commit( Edit, Previous ) )
        {
            RefreshDocument( Map.Document, *ResultValue );

            return ResultValue->Version;
        }

        return {};
    }

    void CMainWindow::PreviewDecal( CMapWindow &Window, std::optional<FaceHit> HitValue )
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

    void CMainWindow::AdjustFaces( OpenMap_t &Map, FaceAdjustment Adjustment )
    {
        std::vector<TextureFace_t> Faces;

        for ( const auto ID : Map.SelectedFaces )
            if ( const auto *pBrush = FaceBrush( Map, ID ) )
                Faces.push_back( { *pBrush, ID.iFace } );

        if ( Faces.empty() || Faces.size() != Map.SelectedFaces.size() )
            return;

        const bool bFitOrJustify = Adjustment == FaceAdjustment::Fit || Adjustment == FaceAdjustment::Justify;
        const bool bTogether = bFitOrJustify && m_pFaceInspector->Together();
        const auto Values = m_pFaceInspector->Values();
        const auto strMaterial = Adjustment == FaceAdjustment::Values ? Map.FaceMaterial().toStdString() : std::string{};
        std::vector<std::pair<FaceID_t, TextureProjection_t>> Changes;
        auto Target = Faces.begin();

        for ( const auto ID : Map.SelectedFaces )
        {
            const auto &Face = Target->Brush.get().Faces()[Target->iIndex];
            std::optional<TextureProjection_t> ProjectionValue;

            if ( bFitOrJustify )
            {
                const auto *pTexture = Map.TextureCatalog.Find( QString::fromStdString( Face.Texture.strName ) );

                if ( !pTexture )
                {
                    statusBar()->showMessage( "Load the selected face textures before fitting or aligning them.", 5000 );

                    return;
                }

                const Vec2_t vecSize{ double( pTexture->Image.width() ), double( pTexture->Image.height() ) };
                const auto Extent = bTogether ? std::span<const TextureFace_t>( Faces ) : std::span<const TextureFace_t>( &*Target, 1 );
                ProjectionValue = Adjustment == FaceAdjustment::Fit ? FitFaceTexture( Face.Texture, *Target, Extent, vecSize )
                                                                    : JustifyFaceTexture( Face.Texture, *Target, Extent, vecSize, m_pFaceInspector->Justification() );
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
