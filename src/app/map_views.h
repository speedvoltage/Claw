#pragma once

#include "brush_editing.h"
#include "terrain_brush.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QTimer>
#include <QWidget>

#include <array>
#include <memory>

class QLabel;
class QMenu;
class QScrollBar;
class QSplitter;
class QToolButton;

namespace pble
{
    class CBrushViewport;
    class CViewSplitter;
    class WaylandPointerLock;
    struct TerrainInteraction_t;

    QCursor SurfaceToolCursor( ViewTool Tool, qreal dblDevicePixelRatio );

    class MapViews final : public QWidget
    {
        Q_OBJECT

    public:
        explicit MapViews( BrushEditing &Editing, QWidget *pParent = nullptr );
        MapViews( BrushEditing &Editing, Projection SingleProjection, QWidget *pParent = nullptr );
        ~MapViews() override;

        const ViewState_t &ActiveState() const;

        const ViewState_t &PaneState( int iIndex ) const
        {
            return m_Panes.at( iIndex ).State;
        }

        void SetActiveState( const ViewState_t &State );
        void SetProjection( Projection ProjectionValue );
        void SetPaneMode( int iIndex, Projection ProjectionValue, DisplayMode Mode );
        void SetDisplayMode( DisplayMode Mode );
        void SetLightingBake( bool bEnabled );
        void OpenConstructionControls( bool bDimensions );
        void OpenModeling( ModelMode Mode );
        void StartWorkplanePick( PlanePick Pick = PlanePick::Face );
        void SetTool( ViewTool Tool, bool bActivateCamera = true );
        void ToggleMaximized();
        void Equalize();
        void AdjustGrid( int iDirection );
        void ToggleGrid();
        void ToggleSnap();
        void ToggleCameraGrid();
        void ToggleWorkplaneGrid();
        void SetGridSettings( int nSize, bool bVisible, bool bSnap );
        void CenterOrthographic( QVector3D vecPoint );
        void SetOrthographicZoom( double dblZoom );
        bool HandleCameraMovement( QKeyEvent *pEvent );
        void ApplyEdit( const EditResult &Edit );
        void SetSelection( std::set<ObjectID_t> SelectionValue );

        void SetEntityPicking( bool bActive )
        {
            m_bEntityPicking = bActive;
        }

        bool TryPickEntity( QObject *pReceiver, const QMouseEvent &Mouse, std::optional<EntityId> &Target );
        void SetMaterialImages( std::shared_ptr<const MaterialImages> pImages );
        void SetSkybox( std::shared_ptr<const SkyboxPreview_t> pSkybox );
        void SetTextureLights( std::shared_ptr<const TextureLights_t> pLights );
        void SetDecalPreview( std::shared_ptr<const DecalView_t> pDecal );
        void SetBrushEntityColors( std::shared_ptr<const BrushEntityColors> pColors );
        void SetFaceMask( const std::set<FaceID_t> &Faces, bool bVisible );
        void SetEntityPlacement( std::optional<Vec3> Position );
        void SetTrainPreview( std::shared_ptr<const TrainPreview_t> pPreview );
        void SetPathPreview( std::shared_ptr<const GeometryOverlay_t> pPreview );
        CBrushViewport *Viewport( int iIndex ) const
        {
            return m_Panes.at( iIndex ).pViewport;
        }

        void SetPointEntities( std::shared_ptr<const PointEntityDisplay_t> pDisplay );
        void SetAnnotations( std::shared_ptr<const GeometryOverlay_t> pOrthographic,
                             std::shared_ptr<const GeometryOverlay_t> pCordon, bool bHasLeakPoints );
        void ShowSavedCamera( const MapCamera_t &Camera );
        void RestoreCameraView( const CameraView &Camera );
        void SetHiddenBrushes( const std::set<ObjectID_t> &Hidden );
        void SetVISGroupMembers( const std::set<ObjectID_t> &Members );
        void SetVISGroupColors( std::shared_ptr<const std::map<ObjectID_t, Vec3>> pColors );
        void SetPreviewClock( const std::shared_ptr<CEntityPreviewClock> &pClock );
        void SetPreferences( const ViewPreferences_t &Preferences );
        QString CoordinateText() const;
        QString TerrainStatus() const;
        QString HitStatus() const;
        void AddObjectsAction( QMenu &Menu );

        BuildAxis TerrainAxis() const
        {
            return m_TerrainAxis;
        }

        bool TerrainNormalAxis() const
        {
            return m_bTerrainNormalAxis;
        }

        void SetTerrainAxis( BuildAxis AxisValue );
        void SetTerrainBrush( const TerrainBrushSettings_t &Settings );
        void SetTerrainMaskHidden( bool bHidden );
        void SetTerrainPanelOpen( bool bOpen );
        QString SewTerrain();
        void SetTerrainNormalAxis( bool bEnabled );
        QString ZoomText() const;
        QByteArray SplitterState() const;
        bool RestoreSplitterState( const QByteArray &LayoutBytes );

        int PaneCount() const
        {
            return m_nCount;
        }

        bool IsViewMaximized() const
        {
            return m_bMaximized;
        }

    signals:
        void terrainCommitted( const EditResult &result );
        void terrainAxisChanged( BuildAxis axis );
        void statusChanged();
        void cameraViewChanged( CameraView camera );
        void paneModeChosen( int index, Projection projection, DisplayMode mode );
        void hideSmallGridChanged( bool hide );
        void objectPropertiesRequested();
        void selectionContextRequested( QPoint globalPosition );
        void synchronizedZoomRequested( double zoom );
        void cameraCenterRequested( QVector3D point );
        void faceClicked( FaceHit hit, QVector3D right, QVector3D up, Qt::MouseButton button, Qt::KeyboardModifiers modifiers );
        void faceClickMissed( Qt::KeyboardModifiers modifiers );
        void pointEntityClicked( EntityId id, Qt::KeyboardModifiers modifiers );
        void brushOriginMoved( EntityId id, Vec3 origin );
        void pointEntityClickMissed( Qt::KeyboardModifiers modifiers );
        void pointMoveStarted( EntityId id, Projection projection, Vec3 point, bool clone );
        void pointPlacementMoved( Vec3 point, Projection projection );
        void pointPlacementOnFace( FaceHit hit, Qt::KeyboardModifiers modifiers );
        void pointPlacementConfirmed();
        void pointPlacementCancelled();
        void decalPlacementOnFace( FaceHit hit );
        void decalHoverChanged( std::optional<FaceHit> hit );
        void annotationPressed( Projection projection, Vec3 point, Vec3 snapped, double radius, Qt::KeyboardModifiers modifiers );
        void annotationMoved( Vec3 point, bool snap );
        void annotationReleased( Vec3 point, bool moved, bool snap );
        void annotationCancelled();
        void annotationKeyRequested( int key );
        void pathContextRequested( Projection projection, Vec3 point, double radius, QPoint globalPosition );

    protected:
        bool eventFilter( QObject *pObject, QEvent *pEvent ) override;

    private:
        struct Pane_t
        {
            ViewState_t State;
            QWidget *pPanel{};
            CBrushViewport *pViewport{};
            QToolButton *pLabel{};
            QAction *pSmallGridAction{};
            QWidget *pCrosshair{};
            QLabel *pDiagnostics{};
            bool bShowCameraDiagnostics{};
            QScrollBar *pHorizontal{};
            QScrollBar *pVertical{};
            std::optional<QPointF> Cursor;
            std::optional<QVector3D> WorldGridCenter;
            QElapsedTimer FrameClock;
            double dblFramesPerSecond{};
        };

        void Initialize();
        void CreatePane( int iIndex, QSplitter *pRow );
        void Activate( int iIndex, bool bFocus );
        void Refresh( int iIndex );
        void UpdateLabel( int iIndex );
        void UpdateDiagnostics( int iIndex );
        void UpdateCursor( int iIndex );
        void UpdateCameraHover( int iIndex, std::optional<QPointF> Pixel );
        void UpdateCrosshair( int iIndex );
        void ZoomPane( int iIndex, double dblZoom, QPointF Anchor, bool bSynchronized );
        void CameraChanged( int iIndex, bool bMoved );
        void EndNavigation();
        void ToggleMouseLook( int iIndex );
        void AdvanceCamera();
        MapViews *HoveredSibling() const;
        void StopCameraMovement();
        bool HandleKey( int iIndex, QKeyEvent *pEvent );
        bool HandleArrowKey( int iIndex, QKeyEvent *pEvent );
        const ViewState_t &NudgeView( const ViewState_t &Focused ) const;
        void SyncEditing();
        void CancelCameraGesture();
        void CancelPointer();
        void HoverTerrain( int iPane, QPointF Pixel );
        void BeginTerrainStroke( int iPane, QPointF Pixel, Qt::KeyboardModifiers Modifiers );
        void MoveTerrainStroke( int iPane, QPointF Pixel, Qt::KeyboardModifiers Modifiers );
        void FinishTerrainStroke( int iPane, QPointF Pixel, Qt::KeyboardModifiers Modifiers );
        void ClearTerrain();
        void UpdateTerrainOverlay();
        void UpdateTerrainGrid();
        void UpdateTerrainAxis();
        BuildAxis m_TerrainAxis = BuildAxis::Z;
        TerrainBrushSettings_t m_TerrainBrush;
        bool m_bTerrainPanelOpen = false;
        std::optional<DocumentVersion_t> m_TerrainGridVersion;
        std::set<ObjectID_t> m_TerrainGridSelection;
        bool m_bTerrainNormalAxis = true;
        std::unique_ptr<TerrainInteraction_t> m_pTerrain;
        int m_iTerrainDragPane = -1;
        void ShowBrushOriginPreview( std::optional<Vec3> Origin );
        bool PressBrushOrigin( int iIndex, const QMouseEvent &Event );
        bool DragBrushOrigin( int iIndex, QEvent &Event );
        void ShowCreateContext( int iIndex, QPoint Position );
        BrushEditing &m_Editing;
        CDocument &m_Document;
        std::array<Pane_t, 4> m_Panes;
        CViewSplitter *m_Columns[2]{};
        CViewSplitter *m_pRows{};
        QWidget *m_pDividerIntersection{};
        int m_iActive{};
        int m_iHovered = -1;
        int m_nCount = 4;
        ViewTool m_Tool = ViewTool::Selection;
        bool m_bHasLeakPoints{};
        bool m_bMaximized{};
        QByteArray m_NormalSplitters;
        bool m_bSpace{};
        Qt::MouseButton m_OrthoPanButton = Qt::NoButton;
        bool m_bReleasingMouse{};
        bool m_bEditingDimensions{};
        bool m_bMouseLook{};
#if defined( Q_OS_LINUX )
        std::unique_ptr<WaylandPointerLock> m_pWaylandLock;
#endif
        QPointF m_LastMouse;
        QPoint m_PreviousGlobalCursor;
        std::set<int> m_MovementKeys;
        std::map<int, int> m_HeldCameraKeys;
        int m_iNavigationKey{};
        int m_iMovementPane = -1;
        QTimer m_MovementTimer;
        struct ObjectHit_t
        {
            std::vector<MapMemberID> Members;
            QString strLabel;
            Vec3 vecCenter;
            bool bEntity{};
        };

        struct HitCycle_t
        {
            int iPane{};
            std::shared_ptr<QMouseEvent> Press;
            DocumentVersion_t Version;
            std::vector<ObjectHit_t> Hits;
            int iIndex{};
            int iWheel{};
            bool bToggle{};
            bool bStarted{};
            bool bBrushPick{};
        };

        std::vector<ObjectHit_t> ObjectsAt( int iPane, QPointF Pixel ) const;
        void SelectHits( const std::vector<ObjectHit_t> &Hits, const std::vector<int> &Indices, bool bAdd, bool bToggle );
        bool RouteViewportEvent( QObject *pObject, QEvent *pEvent, bool bDeferred );
        void StepHit( int iStep );
        void EndHitCycle( bool bConfirm );
        std::optional<HitCycle_t> m_HitCycle;
        std::function<void()> m_fnChooseObjects;
        void PrepareObjectsAction( int iPane, QPoint Position );
        void ShowObjectChooser( int iPane, QPoint Position, std::vector<ObjectHit_t> Hits );
        QTimer m_HitTimer;
        int m_iGesturePane = -1;
        int m_iPaintPane = -1;
        int m_iPivotPane = -1;
        QPointF m_PivotOrigin;
        QPointF m_PivotOffset;
        QPointF m_PaintOrigin;
        QPointF m_PaintLast;
        bool m_bPaintMoved{};
        int m_iAnnotationPane = -1;

        struct OriginDrag_t
        {
            int iPane;
            EntityId ID;
            DocumentVersion_t Version;
            QPointF Cursor;
            Vec3 vecOrigin;
        };

        std::optional<OriginDrag_t> m_OriginDrag;
        int m_iEntityPlacementPane = -1;
        QPointF m_AnnotationOrigin;
        Qt::KeyboardModifiers m_CursorModifiers{};
        Qt::KeyboardModifiers m_PaintModifiers{};
        bool m_bPlainPointMove{};
        bool m_bEntityPicking{};
        bool m_bCyclePointHandles{};
        QElapsedTimer m_MovementClock;
        double m_dblStrafeTime{};
        double m_dblForwardTime{};
    };
}
