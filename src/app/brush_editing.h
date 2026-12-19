#pragma once

#include "view_state.h"
#include "workplane.h"
#include "brush_geometry_edit.h"
#include "brush_vertices.h"
#include "face_construction.h"
#include "primitives.h"
#include "map_organization.h"
#include "core/entity_links.h"

#include <QObject>
#include <QCursor>
#include <QString>

#include <functional>
#include <utility>

namespace pble
{
    enum class ModelMode
    {
        Face,
        Move,
        Rotate,
        Scale,
        Resize,
        Chamfer,
        Fill,
        Hull,
        Linear,
        Grid,
        Radial
    };

    enum class TransformSpace
    {
        World,
        Selection,
        Workplane
    };

    struct ModelingParameters_t
    {
        ModelMode Mode = ModelMode::Face;
        FaceConstruction_t Face;
        TransformSpace Space = TransformSpace::World;
        int iAxis{};
        Vec3 vecAmount{ 64, 0, 0 };
        std::array<int, 3> Counts{ 4, 2, 1 };
        bool bRotateCopies = true;
        bool bValid = true;
    };

    struct ModelDraft_t
    {
        DocumentVersion_t Version{};
        ModelingParameters_t Parameters;
        std::set<FaceID_t> Faces;
        std::vector<BrushGeometryReplacement_t> Parts;
        std::vector<Bounds_t> Points;
        std::optional<BrushTransform_t> Transform;
        SurfaceWorkplane_t Frame;
        std::optional<Bounds_t> Bounds;
        Vec3 vecStart;
        Vec3 vecHandle;
        Vec3 vecSides;
        QPointF Press;
        ModelingParameters_t Initial;
        bool bDragging{};
        bool bMoved{};
        bool bHasDragged{};
        bool bRebase{};
        bool bPickPivot{};
        QString strIssue;

        bool HasPreview() const
        {
            return !Parts.empty() || !Points.empty();
        }
    };

    enum class BlockShape
    {
        Block,
        Wedge,
        Cylinder,
        Spike,
        Sphere,
        Arch,
        Torus,
        Prefab,
        Rock,
        Polygon,
        Stairs,
        Ramp,
        CurvedStairs,
        CurvedRamp
    };
    enum class SphereDetail
    {
        Sides,
        Subdivisions,
        FaceCount
    };
    enum class SelectionLevel
    {
        Groups,
        Objects,
        Solids
    };

    QCursor SelectionMoveCursor( qreal dblDevicePixelRatio );

    class BrushEditing final : public QObject
    {
        Q_OBJECT

    public:
        explicit BrushEditing( CDocument &Document, std::function<Bounds_t( const MapEntity_t & )> fnPointBounds = {},
                               EntityLinkSchema fnLinkSchema = {}, std::function<bool( const MapEntity_t & )> fnPointScalable = {},
                               ManagerKeyResolver fnManagerKey = {} );

        CDocument &Document() const
        {
            return m_Document;
        }

        const std::set<ObjectID_t> &GetSelection() const
        {
            return m_Selection;
        }

        const std::set<EntityId> &SelectedPoints() const
        {
            return m_PointSelection;
        }

        bool HasObjectSelection() const
        {
            return !m_Selection.empty() || !m_PointSelection.empty();
        }

        const EditOverlay_t &Overlay() const
        {
            return m_Overlay;
        }

        std::optional<BrushTransform_t> PointRotationPreview() const;
        std::optional<BrushTransform_t> PointScalePreview() const;
        bool TransformPointHandle( MapEntity_t &Entity, const BrushTransform_t &Transform, HandleMode Handle ) const;

        Projection MarqueeProjection() const
        {
            return m_MarqueeProjection;
        }

        const std::shared_ptr<const GeometryOverlay_t> &GeometryOverlay() const
        {
            return m_pGeometryOverlay;
        }

        ViewTool Tool() const
        {
            return m_Tool;
        }

        void SetTool( ViewTool Tool );
        void Deactivate();
        std::optional<Bounds_t> SelectionBounds() const;
        std::optional<Bounds_t> SelectionGridBounds( const ViewState_t &View ) const;
        void SetSelection( std::set<ObjectID_t> SelectionValue, bool bAdditive = false,
                           std::optional<std::set<EntityId>> Points = std::nullopt );

        bool SelectionWasAdditive() const
        {
            return m_bSelectionWasAdditive;
        }

        void SetObjectSelection( std::set<ObjectID_t> Brushes, const std::set<EntityId> &Points );

        void SetPointSelection( const std::set<EntityId> &Points )
        {
            SetObjectSelection( m_Selection, Points );
        }

        void RememberBlockReference( MapMemberID Member );
        void PreviewGroupTranslation( std::optional<Vec3> Delta );
        void SetIgnoreGroups( bool bEnabled );
        void SetSelectionLevel( SelectionLevel Level );

        SelectionLevel GetSelectionLevel() const
        {
            return m_SelectionLevel;
        }

        bool PivotEditing() const
        {
            return m_bPivotEditing;
        }

        void CycleSelectionHandles( bool bCamera = false );

        HandleMode CameraHandles() const
        {
            return m_CameraHandles;
        }

        void SetPivotEditing( bool bEnabled );
        std::optional<Vec3> Pivot() const;

        std::optional<Vec3> CustomPivot() const
        {
            if ( !m_bPivotEditing )
                return {};

            if ( m_Gesture && m_Gesture->ActionValue == Action::Pivot )
                return m_Gesture->PreviewPivot;

            return m_CustomPivot;
        }

        void SetPivot( std::optional<Vec3> Point );
        bool PlacePivot( const ViewState_t &View, QSize Size, QPointF Pixel, bool bSnap );

        void SetCurrentTexture( std::string strTexture )
        {
            m_strCurrentTexture = std::move( strTexture );
        }

        void SetTextureLock( bool bEnabled )
        {
            m_bTextureLock = bEnabled;
        }

        void SetVertexUVLock( bool bEnabled )
        {
            m_bVertexUVLock = bEnabled;
        }

        void SetScaleTextureLock( bool bEnabled )
        {
            m_bScaleTextureLock = bEnabled;
        }

        void SetFaceAlignmentForNewTextures( bool bEnabled )
        {
            m_bFaceAlignedNewTextures = bEnabled;
        }

        std::optional<EditResult> TransformSelection( const BrushTransform_t &Transform, bool bCopy = false, bool bKeepGroup = true,
                                                      std::optional<HandleMode> PointHandle = {} );
        void Reconcile( const EditResult &ResultValue );
        void ReconcileVisibility( const std::set<ObjectID_t> &Hidden );
        void Cancel();
        void InvalidateHitCycle( const ViewState_t &View );
        void HoverView( const ViewState_t &View );
        void ForgetView( const ViewState_t &View );

        const ViewState_t *LastHoveredOrtho() const
        {
            return m_pLastHoveredOrtho;
        }

        bool UsesCameraFootprint() const
        {
            return m_BlockShape != BlockShape::Prefab && m_BlockShape != BlockShape::Polygon;
        }

        bool SetDimensions( Vec3 vecBase, Vec3 vecSize );
        bool ConfirmDimensions();
        bool DrawingCameraBlock() const;
        void PauseCameraDraft();
        void ReanchorBlockHeight( const ViewState_t &View, QSize Size, QPointF Pixel );
        bool DrawingPolygon() const;
        bool ClosePolygon( const ViewState_t &View, QSize Size = {}, QPointF Pixel = {} );
        void RemovePolygonNode();
        GizmoMode GetGizmoMode() const
        {
            return m_GizmoMode;
        }

        BrushTransform_t GizmoBasis() const;
        std::optional<Bounds_t> LocalSelectionBounds( const BrushTransform_t &Basis ) const;
        void SetWorldBuilding( bool bEnabled );
        void SetGizmoMode( GizmoMode Mode );
        bool BeginGizmo( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers = {} );
        GizmoHandle ActiveGizmo() const;
        std::array<bool, 4> ScaleHandles( Vec3 vecPivot, const BrushTransform_t &Basis ) const;
        void BeginPointDrag( EntityId ID, const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers, bool bSelected );
        bool DrawingCameraBox() const
        {
            return m_Gesture && m_Gesture->ActionValue == Action::CameraBox;
        }

        bool PreservingSelection() const;
        bool Press( ViewTool Tool, const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers );
        bool SelectionHasPriorityAt( const ViewState_t &View, QSize Size, QPointF Pixel ) const;
        void Move( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers );
        void Release( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers );
        void ReanchorGizmo( const ViewState_t &View, QSize Size, QPointF Pixel );
        void ReanchorVertexDrag( const ViewState_t &View, QSize Size, QPointF Pixel );
        bool AcceptDraft( const ViewState_t &View, bool bContained );
        bool CycleHit( const ViewState_t &View, int iStep );
        bool PickBrushForProperties( const ViewState_t &View, QSize Size, QPointF Pixel );
        bool ContextPick( const ViewState_t &View, QSize Size, QPointF Pixel );
        void PaintSelectionStroke( const ViewState_t &View, QSize Size, QPointF Start, QPointF End, double dblSpriteSeconds );

        bool PointerDown() const
        {
            return ( m_Gesture && m_Gesture->ActionValue != Action::BlockHeight ) || m_ClipDrag || m_VertexDrag;
        }

        std::optional<QCursor> EditCursor( const ViewState_t &View, QSize Size, std::optional<QPointF> Pixel,
                                           Qt::KeyboardModifiers Modifiers, qreal dblDevicePixelRatio ) const;
        bool CyclingHits() const;
        bool HasDraft() const;
        bool HasGeometryDraft() const;

        bool HasVertexSelection() const
        {
            return !m_VerticesSelected.empty();
        }

        BlockShape GetBlockShape() const
        {
            return m_BlockShape;
        }

        std::size_t PrimitiveSides() const
        {
            return m_nPrimitiveSides;
        }

        std::size_t SphereSubdivisions() const
        {
            return m_nSphereSubdivisions;
        }

        SphereDetail GetSphereDetail() const
        {
            return m_SphereDetail;
        }

        std::size_t SphereSides() const
        {
            return m_nSphereSides;
        }

        std::size_t SphereFaceCount() const
        {
            return m_SphereFaceCount.value_or( m_iSphereSuggestedFaces );
        }

        ArchParameters_t ArchParameters() const
        {
            return m_ArchParameters;
        }

        TorusParameters_t TorusParameters() const
        {
            return m_TorusParameters;
        }

        void SetBlockShape( BlockShape Shape );
        const StairParameters_t &StairParameters() const
        {
            return m_Stairs;
        }
        void SetStairParameters( StairParameters_t Settings );

        void SetPrimitiveSides( std::size_t nSides );
        void SetSphereSubdivisions( std::size_t nSubdivisions );
        void SetSphereSides( std::size_t nSides );
        void SetSphereDetail( SphereDetail Detail );
        void SetSphereFaceCount( std::size_t iFaces );
        void SetArchParameters( ArchParameters_t Parameters );
        void SetTorusParameters( TorusParameters_t Parameters );

        void SetReturnToBlock( bool bEnabled )
        {
            m_bReturnToBlock = bEnabled;
        }

        void SetPrimitiveReorientation( bool bEnabled );
        void CycleGeometryMode();
        std::optional<Vec3> PathControlPoint( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers,
                                              Vec3 vecAnchor, std::optional<BrushTransform_t> &Frame, bool bDrag ) const;
        bool CanToggleClipPoints() const;
        bool ThreePointClip() const;
        void ToggleCameraClipPoints();
        void RemoveClipPoint();
        bool CancelClipDrag();
        std::optional<Vec3> CameraClipMarker( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers ) const;
        bool ConfirmClip();
        void ToggleClipDimensions();
        bool CarveSelection( const std::set<ObjectID_t> &Hidden );
        bool HollowSelection( double dblThickness );
        bool MergeSelection();
        bool DropSelection( const ViewState_t &View, bool bAlign );
        bool SplitSelectedEdges();
        void SetVertexContext( const ViewState_t &View, QSize Size, QPointF Pixel );

        void ClearVertexContext()
        {
            m_VertexContextFace.reset();
        }

        bool SplitSelectedFace();
        bool TriangulateFace();
        bool WeldSelectedVertices();
        bool SnapByVertex( int iGrid );
        void SetPickingWorkplane( bool bPicking, PlanePick Pick = PlanePick::Face );
        bool SetWorkplane( const SurfaceWorkplane_t &Frame );
        const ConstructionSettings_t &ConstructionSettings() const
        {
            return m_ConstructionSettings;
        }
        void SetConstructionLimit( double dblLimit )
        {
            m_dblWorldLimit = dblLimit;
        }

        const std::optional<ModelDraft_t> &Model() const
        {
            return m_Model;
        }
        void BeginModel( ModelMode Mode, std::set<FaceID_t> Faces = {} );
        void PreviewModel( ModelingParameters_t Parameters );
        void ModelPress( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers );
        void ModelMove( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers );
        void EndModelDrag();
        void PickModelPivot();
        bool ConfirmModel();
        bool RepeatFaces( const std::set<FaceID_t> &Faces );
        void CancelModel();
        bool SetClipPlane( const SurfaceWorkplane_t &Frame );

        void ConfigureConstruction( ConstructionSettings_t Settings );

        bool PickingWorkplane() const
        {
            return m_bPickingWorkplane;
        }

        bool PickWorkplane( const ViewState_t &View, QSize Size, QPointF Pixel );
        void ClearWorkplane();

        const std::optional<SurfaceWorkplane_t> &Workplane() const
        {
            return m_Workplane;
        }

        void ClearVertexSelection();

        std::size_t SelectedVertexHandleCount() const
        {
            return m_VerticesSelected.size();
        }

        bool BeginVertexScale();

        bool VertexScaleActive() const
        {
            return m_VertexScale.has_value();
        }

        void SetVertexScale( double dblFactor, std::array<bool, 3> Locked );
        void EndVertexScale();
        void HoverCameraBlock( const ViewState_t &View, QSize Size, std::optional<QPointF> Pixel, Qt::KeyboardModifiers Modifiers );
        std::optional<FaceID_t> BlockFace() const
        {
            return m_BlockFace;
        }

        void HoverExtrude( const std::optional<FaceHit> &Hit );

        std::optional<FaceID_t> ExtrusionFace() const
        {
            if ( m_Gesture && m_Gesture->bExtendBrush && m_Gesture->Extrusion )
                return {};

            return m_ExtrudeFace;
        }

        void CancelPointerGesture();
        bool NudgeVertices( const ViewState_t &View, int iHorizontal, int iVertical );
        QString GeometryStatus() const;

    signals:
        void changed( bool geometryOverlayChanged = true );
        void objectSelectionChanged();
        void committed( const EditResult &result );
        void prefabDraftRequested();
        void primitiveReset();
        void polygonNotice( const QString &strMessage );
        void selectedPointCopies( const std::vector<EntityId> &points );
        void confirmVertexMerge( bool &accepted );
        void vertexScaleTargetChanged();

    private:
        struct BlockReference_t
        {
            std::optional<MapMemberID> Member;
            std::optional<Bounds_t> Bounds;
        };

        enum class Action
        {
            Draw,
            Move,
            Pivot,
            Resize,
            Rotate,
            Shear,
            CameraPick,
            CameraBox,
            Extrude,
            BlockFootprint,
            BlockHeight,
            Toggle
        };

        void UpdateExtrusion( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers );
        void FinishExtrusion( const ViewState_t &View, QSize Size, QPointF Pixel );
        void UpdateRingRotation( const ViewState_t &View, QSize Size, QPointF Pixel, Vec3 vecHit, bool bSnap );
        void PreviewRotation( bool bSnap );
        void PreviewGizmoTransform( const BrushTransform_t &Transform, bool bScaling, std::optional<HandleMode> PointHandle );
        void UpdateGizmoScale( const ViewState_t &View, QPointF Pixel, Vec3 vecHit, Qt::KeyboardModifiers Modifiers );
        bool CanScalePoint( const MapEntity_t &Entity ) const;
        bool StageSelectionTransform( CBrushEdit &Edit, const BrushTransform_t &Transform, bool bLockProjection,
                                      bool bAdjustTextureScale, std::optional<HandleMode> PointHandle ) const;

        struct Gesture_t
        {
            const ViewState_t *pView{};
            DocumentVersion_t Version;
            Action ActionValue = Action::Draw;
            OverlayKind Target = OverlayKind::None;
            QPointF PressPixel;
            QPointF BlockGrabOffset;
            bool bRebaseBlock{};
            QPointF HeightPerPixel;
            double dblStartHeight{};
            double dblExtrusionDepth{};
            bool bExtendBrush{};
            std::optional<BrushFragment_t> Extrusion;
            GizmoHandle Gizmo = GizmoHandle::None;
            Plane_t DragPlane;
            Vec3 vecDragPivot;
            BrushTransform_t Basis;
            std::optional<Vec3> PreviewPivot;
            std::optional<Vec3> PreviousRadius;
            QPointF RotationPerPixel;
            double dblTotalAngle{};
            double dblEffectiveAngle{};
            double dblReferenceSpan{};
            std::optional<CBrushEdit> PendingEdit;
            Vec3 vecGizmoMotion;
            bool bReanchorGizmo{};
            bool bGizmoSampleValid = true;
            double dblShearOffset{};
            Vec3 vecAllowed;
            Vec3 vecPressWorld;
            Bounds_t Bounds{};
            EditHandle_t Handle{};
            std::optional<Qt::CursorShape> ResizeCursor;
            EditOverlay_t PreviousOverlay;
            Projection PreviousPrimitiveProjection{};
            std::uint32_t nPreviousRockSeed{};
            std::set<ObjectID_t> PreviousSelection;
            BlockReference_t PreviousBlockReference;
            bool bMoved{};
            bool bCycleHandles{};
            bool bSnappedStart{};
            std::optional<MapMemberID> PressedMember;
            Qt::KeyboardModifiers Modifiers{};
        };

        enum class ClipKeep
        {
            Behind,
            Beyond,
            Both
        };

        struct ClipDraft_t
        {
            Vec3 vecDepth;
            Vec3 vecFirst;
            Vec3 vecSecond;
            std::optional<Vec3> Third{};
            std::optional<DocumentVersion_t> CameraVersion;
            BrushTransform_t Frame;
            bool bThreePoint{};
            bool bHasSecond{};
        };
        enum class ClipHandle
        {
            First,
            Second,
            Third
        };

        struct ClipPlacement_t
        {
            ClipHandle Handle;
            Vec3 vecPoint;
            BrushTransform_t Frame;
            bool bGrip{};
        };

        std::optional<ClipPlacement_t> CameraClipPlacement( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers ) const;

        struct ClipDrag_t
        {
            ClipHandle Handle;
            Vec3 vecPressWorld;
            ClipDraft_t Initial;
            bool bMoveAll{};
            const ViewState_t *pCamera{};
            QPointF Press;
            bool bAdjustDepth{};
            std::optional<ClipDraft_t> Before;
        };
        enum class VertexMode
        {
            Both,
            Vertices,
            Edges
        };

        struct VertexHandle_t
        {
            ObjectID_t Brush;
            std::size_t iFirst;
            std::size_t iSecond;

            bool IsEdge() const
            {
                return iFirst != iSecond;
            }

            auto operator<=>( const VertexHandle_t & ) const = default;
        };

        struct VertexDrag_t
        {
            Vec3 vecStart;
            Vec3 vecAnchor;
            Vec3 vecRawDelta;
            bool bScaleOrigin{};
            std::optional<VertexHandle_t> IsolateOnClick{};
            QPointF ClickPixel{};
            Vec3 vecLastValid{};
        };

        struct VertexScale_t
        {
            Vec3 vecOrigin;
            Vec3 vecFactors{ 1, 1, 1 };
            GeometryEditBaseline_t Baseline;
            std::set<VertexHandle_t> Handles;
            std::map<ObjectID_t, std::vector<MappedVertex_t>> Inserted;
            bool bOriginMoved{};
        };

        void PlacePolygonNode( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers, bool bPreview );
        void SetBlockHover( std::optional<BlockSnap_t> Snap, std::optional<FaceID_t> Face = {}, std::optional<BrushTransform_t> Guide = {} );
        BrushTransform_t BlockFrame( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers, std::optional<FaceID_t> &Face ) const;
        double BlockHeight( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers );
        void SnapAdjacentCorners( const ViewState_t &View, QSize Size, Vec3 vecRaw, Vec3 &vecCorner, Qt::KeyboardModifiers Modifiers );
        std::optional<BlockSnap_t> CameraPlaneSnap( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers, Plane_t Plane, bool bFirst = false ) const;
        double ConstructionCoordinate( double dblValue, const ViewState_t &View, Qt::KeyboardModifiers Modifiers ) const;
        bool FitsConstructionFace( const Bounds_t &Local, const BrushTransform_t &Frame ) const;
        void UpdateCameraBlock( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers, bool bLockFootprint );
        Bounds_t BlockDepth( const ViewState_t &View, Vec3 vecPress, Qt::KeyboardModifiers Modifiers );
        void ResetGeometryDraft( bool bKeepVertexScale = false );
        std::vector<ObjectID_t> SelectionHits( const ViewState_t &View, QSize Size, QPointF Pixel, bool bIncludeInteriors = false ) const;
        bool InsideSelectionBounds( const ViewState_t &View, QSize Size, QPointF Pixel ) const;
        bool GroupBoundsHavePriority() const;
        bool GeometryPress( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers );
        std::optional<Bounds_t> BlockReferenceGridBounds( const ViewState_t &View ) const;
        bool PickVertexBrush( const ViewState_t &View, QSize Size, QPointF Pixel, bool bAdditive );
        bool NeedsThirdClipPoint() const;
        bool PressCameraClip( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers );
        void MoveCameraClip( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers );
        std::optional<Vec3> ClipPoint( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers,
                                       const BrushTransform_t &Frame ) const;
        bool PressVertexHandle( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers );

        static constexpr double SNAP_RADIUS = 7;

        std::optional<Vec3> ConstructionTarget( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers ) const;
        std::optional<Vec3> SnapTarget( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers,
                                        const Plane_t *pPlane = nullptr, const Bounds_t *pSearch = nullptr, bool bEdges = false, bool bCenters = false ) const;
        void GeometryMove( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers );
        void GeometryRelease( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers );
        bool PrepareGeometryTextures( std::vector<BrushGeometryReplacement_t> &Replacements ) const;
        bool ApplyGeometry( std::vector<BrushGeometryReplacement_t> Replacements, bool bSelectAdded );
        bool BuildModelParts( ModelDraft_t &Draft );
        bool BuildSelectionParts( ModelDraft_t &Draft );
        bool BuildEdgeParts( ModelDraft_t &Draft );
        bool BuildHullParts( std::vector<BrushGeometryReplacement_t> &Replacements ) const;
        void DrawModel( GeometryOverlay_t &Overlay ) const;
        void RebuildGeometryOverlay( bool bGeometryOverlayChanged );
        std::optional<std::vector<CBrush>> PrimitiveBrushes( PrimitiveEdges *pSurfaceEdges = nullptr, PolygonFit *pFit = nullptr ) const;
        std::optional<std::vector<BrushGeometryReplacement_t>> ClipReplacements() const;
        std::vector<std::pair<VertexHandle_t, Vec3>> VertexHandles( const std::map<ObjectID_t, CBrush> *pPreviews = nullptr ) const;
        std::set<VertexHandle_t> RemappedVertexSelection( const std::vector<BrushGeometryReplacement_t> &Replacements,
                                                          const BrushTransform_t &Transform, const VertexScale_t *pScale = nullptr ) const;
        std::vector<MappedVertex_t> MappedPoints( ObjectID_t Brush, const VertexScale_t *pScale = nullptr ) const;
        std::map<ObjectID_t, std::set<std::size_t>> SelectedVertexIndices( const std::set<VertexHandle_t> &Handles ) const;
        std::optional<std::vector<BrushGeometryReplacement_t>> VertexReplacements( const BrushTransform_t &Transform,
                                                                                   bool *pMerges = nullptr, const VertexScale_t *pScale = nullptr ) const;
        void SelectVertexBox( const ViewState_t &View, QSize Size, QRectF Area, bool bToggle, bool bContained );
        void SetVertexSelection( std::set<VertexHandle_t> Handles );
        void SelectVertexHandles( std::set<VertexHandle_t> Handles );
        void RetainVertexHandles( const std::set<VertexHandle_t> &Handles );
        bool EditVertices( const BrushTransform_t &Transform );
        void ResetVertexScaleTarget();
        bool CheckVertexScaleVersion();
        void ApplyVertexScale();

        void RestoreSelectionOverlay( HandleMode Mode = HandleMode::Resize );
        void RefreshBlockReference();
        std::optional<Bounds_t> SelectedBrushBounds( bool bVisibleOnly, const BrushTransform_t *pTransform = nullptr ) const;
        Bounds_t PointBounds( const MapEntity_t &Entity ) const;
        std::optional<Bounds_t> ObjectBounds( bool bVisibleOnly, const BrushTransform_t *pTransform = nullptr ) const;
        void ClearHitCycle();
        void ChooseHit( ObjectID_t ID );
        void SelectCameraBox( const ViewState_t &View, QSize Size, QRectF Box, bool bToggle, bool bContained );
        void SelectMembers( const ViewState_t &View, const std::set<MapMemberID> &Hits, bool bAdditive );
        std::set<ObjectID_t> VisibleGroup( ObjectID_t ID, const std::set<ObjectID_t> &Hidden ) const;
        void FinishCommit( const EditResult &ResultValue, bool bSelectAdded );
        void PublishGeometryCommit( const EditResult &ResultValue );
        void ReconcileDocumentVersion();
        CDocument &m_Document;
        std::function<Bounds_t( const MapEntity_t & )> m_fnPointBounds;
        EntityLinkSchema m_fnLinkSchema;
        ManagerKeyResolver m_fnManagerKey;
        std::function<bool( const MapEntity_t & )> m_fnPointScalable;
        BlockReference_t m_BlockReference;
        DocumentVersion_t m_SeenVersion;
        std::set<ObjectID_t> m_Selection;
        std::set<EntityId> m_PointSelection;
        EditOverlay_t m_Overlay;
        std::optional<Gesture_t> m_Gesture;
        ViewTool m_Tool = ViewTool::Selection;
        bool m_bWorldBuilding = true;
        bool m_bCameraPolygon{};
        GizmoMode m_GizmoMode = GizmoMode::Move;
        HandleMode m_CameraHandles = HandleMode::Resize;
        Projection m_MarqueeProjection = Projection::Top;
        bool m_bMarqueeAdd{};
        struct VertexMarquee_t
        {
            QSize Size;
            QVector3D vecCenter;
            double dblZoom{};
            qreal dblPixelRatio{};
            bool bContained{};
        };

        VertexMarquee_t m_VertexMarquee;
        const ViewState_t *m_pHitView{};
        const ViewState_t *m_pLastHoveredOrtho{};
        std::vector<ObjectID_t> m_Hits;
        std::size_t m_iHitIndex{};
        bool m_bToggleHit{};
        std::set<ObjectID_t> m_HitBase;
        std::set<ObjectID_t> m_HiddenBrushes;
        std::string m_strCurrentTexture;
        bool m_bTextureLock{};
        bool m_bScaleTextureLock{};
        bool m_bVertexUVLock{};
        bool m_bFaceAlignedNewTextures{};
        SelectionLevel m_SelectionLevel = SelectionLevel::Groups;
        bool m_bPivotEditing{};
        std::optional<Vec3> m_CustomPivot;
        bool m_bSelectionWasAdditive{};
        BlockShape m_BlockShape = BlockShape::Block;
        std::size_t m_nPrimitiveSides = 8;
        std::uint32_t m_nRockSeed{};
        std::vector<Vec3> m_PolygonNodes;
        std::optional<Vec3> m_PolygonCursor;
        double m_dblPolygonTop{};
        std::size_t m_nSphereSubdivisions = 2;
        std::optional<std::size_t> m_SphereFaceCount;
        std::size_t m_nSphereSides = 8;
        std::size_t m_iSphereSuggestedFaces = 64;
        SphereDetail m_SphereDetail = SphereDetail::Sides;
        ArchParameters_t m_ArchParameters;
        StairParameters_t m_Stairs;
        TorusParameters_t m_TorusParameters;
        bool m_bReturnToBlock{};
        Projection m_PrimitiveProjection = Projection::Top;
        bool m_bReorientPrimitives = true;
        std::optional<SurfaceWorkplane_t> m_Workplane;
        std::optional<ModelDraft_t> m_Model;
        std::optional<ModelingParameters_t> m_LastFaceEdit;
        std::set<FaceID_t> m_EndFaces;
        DocumentVersion_t m_EndVersion{};
        PlanePick m_PlanePick = PlanePick::Face;
        ConstructionSettings_t m_ConstructionSettings;
        double m_dblWorldLimit = 4096;
        std::optional<FaceID_t> m_ConstructionFace;
        bool m_bPickingWorkplane{};
        ClipKeep m_ClipKeep = ClipKeep::Behind;
        bool m_bClipDimensions = true;
        std::optional<ClipDraft_t> m_ClipDraft;
        std::optional<ClipDrag_t> m_ClipDrag;
        VertexMode m_VertexMode = VertexMode::Both;
        std::set<VertexHandle_t> m_VerticesSelected;
        std::optional<VertexHandle_t> m_VertexAnchor;
        std::optional<FaceID_t> m_BlockFace;
        std::optional<FaceID_t> m_ExtrudeFace;
        std::optional<FaceID_t> m_VertexContextFace;
        std::map<ObjectID_t, std::vector<MappedVertex_t>> m_VerticesInserted;
        std::optional<VertexDrag_t> m_VertexDrag;
        std::optional<VertexScale_t> m_VertexScale;
        Vec3 m_vecVertexDelta;
        std::shared_ptr<const GeometryOverlay_t> m_pGeometryOverlay;
        QString m_strGeometryDetail;
        QString m_strGeometryIssue;
        std::optional<EditOverlay_t> m_SuspendedBlock;
    };
}
