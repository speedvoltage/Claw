#pragma once

#include "map_organization.h"
#include "point_entity_view.h"

#include <QColor>
#include <QElapsedTimer>
#include <QImage>
#include <QLineF>
#include <QMap>
#include <QMatrix4x4>
#include <QPointF>
#include <QPolygonF>
#include <QSize>
#include <QVector3D>

#include <algorithm>
#include <array>
#include <memory>
#include <optional>
#include <set>

namespace pble
{
    using ObjectDepths = std::vector<std::pair<double, MapMemberID>>;

    struct SkyboxPreview_t;
    struct TextureLights_t;

    inline bool InsideViewport( QPointF Pixel, QSize Size )
    {
        return Pixel.x() >= 0 && Pixel.y() >= 0 && Pixel.x() < Size.width() && Pixel.y() < Size.height();
    }

    enum class Projection
    {
        Camera,
        Top,
        Front,
        Side
    };
    enum class DisplayMode
    {
        Wireframe,
        Flat,
        Textured,
        ShadedTextured,
        LightingPreview,
        OrthoTexturedShaded
    };
    enum class ViewTool
    {
        Selection,
        Magnify,
        Camera,
        Block,
        Face,
        Entity,
        Clip,
        Vertex,
        Decal,
        Path,
        Cordon,
        Terrain,
        Extrude
    };
    enum class HandleMode
    {
        Resize,
        Rotate,
        Shear
    };
    enum class OverlayKind
    {
        None,
        Selection,
        Block,
        Marquee
    };

    struct FaceID_t
    {
        ObjectID_t Brush;
        std::size_t iFace{};

        auto operator<=>( const FaceID_t & ) const = default;
    };

    struct FaceHit
    {
        FaceID_t ID;
        Vec3 vecPoint;
        std::optional<BrushTransform_t> BrushPose{};
    };

    using MaterialImages = QMap<QString, QImage>;
    using BrushEntityColors = std::map<EntityId, MapColor>;

    struct BoundsFace_t
    {
        Projection View;
        Plane_t Plane;
        Vec3 vecCenter;
        Vec3 vecHalfRight;
        Vec3 vecHalfUp;

        Vec3 Position( int iHorizontal, int iVertical ) const
        {
            return vecCenter + vecHalfRight * iHorizontal + vecHalfUp * iVertical;
        }

        bool operator==( const BoundsFace_t & ) const = default;
    };

    struct EditHandle_t
    {
        QPointF Center;
        int iHorizontal{};
        int iVertical{};
        Vec3 vecPosition{};
        std::optional<BoundsFace_t> Face;

        bool operator==( const EditHandle_t & ) const = default;
    };

    enum class GizmoMode
    {
        Move,
        Rotate,
        Scale,
        Pivot
    };

    enum class GizmoHandle
    {
        None,
        X,
        Y,
        Z,
        XY,
        XZ,
        YZ,
        Uniform,
        Bounds
    };

    struct GizmoHandle_t
    {
        GizmoHandle Kind;
        Plane_t DragPlane;
        Vec3 vecAllowed;
        QLineF Shaft;
        QPolygonF Polygon;
        QPointF RotationPerPixel;
    };

    struct BlockSnap_t
    {
        Vec3 vecPosition;
        bool bEdge{};

        bool bCenter{};

        bool operator==( const BlockSnap_t & ) const = default;
    };

    struct EditOverlay_t
    {
        OverlayKind KindValue = OverlayKind::None;
        HandleMode Handles = HandleMode::Resize;
        std::optional<Bounds_t> Bounds;
        std::optional<BrushTransform_t> Transform;
        bool bDragging = false;
        bool bDuplicate = false;
        std::optional<QRectF> CameraBox;
        bool bEnclose = false;
        std::optional<BoundsFace_t> DragFace;
        std::optional<Bounds_t> GridBounds;
        std::optional<BrushTransform_t> DraftFrame;
        bool bCameraBlock = false;
        std::optional<BlockSnap_t> BlockSnap;
        std::optional<BrushTransform_t> BlockGuide;
        GizmoMode GizmoModeValue = GizmoMode::Move;
        BrushTransform_t GizmoBasis;
        std::optional<EditHandle_t> Grip;
        std::optional<Vec3> GizmoPivot;
        GizmoHandle Highlight = GizmoHandle::None;
        std::array<bool, 4> ScaleHandles{};
        bool bScaleTextureLock = false;
    };

    struct GeometryLine_t
    {
        Vec3 vecStart;
        Vec3 vecEnd;
        Vec3 vecColor;
        std::optional<Vec3> EndColor{};
        bool bShowInCamera{};
    };

    inline constexpr double VERTEX_GRIP_DIAMETER = 9;

    struct GeometryHandle_t
    {
        Vec3 vecPosition;
        Vec3 vecColor;
        bool bEdge{};
    };

    struct ClipDimensions_t
    {
        Bounds_t Retained;
        Vec3 vecClipSide;
    };

    struct GeometryOverlay_t
    {
        std::vector<GeometryLine_t> Lines;
        std::vector<GeometryHandle_t> Handles;
        std::map<ObjectID_t, CBrush> VertexPreviews;
        std::optional<Vec3> VertexScaleOrigin;
        bool bModelPreview{};
        bool bClipping{};
        std::vector<ClipDimensions_t> ClipBounds;
    };

    struct TrainPreview_t
    {
        BrushTransform_t Pose;
        std::vector<ObjectID_t> Brushes;
        std::optional<CBrush> Proxy;
        std::vector<Vec3> Route;
        std::set<EntityId> BeamStarts;
        std::set<EntityId> BeamEnds;

        bool Contains( ObjectID_t ID ) const
        {
            return std::ranges::find( Brushes, ID ) != Brushes.end();
        }
    };

    struct TerrainGridPatch_t
    {
        std::vector<ObjectID_t> Members;
        std::vector<GeometryLine_t> Lines;
    };

    struct TerrainOverlay_t
    {
        std::set<ObjectID_t> GridSources;
        Vec3 vecBrushColor;
        std::vector<Vec3> BrushTriangles;
        std::vector<GeometryLine_t> Lines;
        Vec3 vecHandle;
        Vec3 vecHandleNormal{ 0, 0, 1 };
        std::set<ObjectID_t> Members;
        std::shared_ptr<const std::vector<CBrush>> pGenerated;
        std::vector<std::shared_ptr<const std::vector<CBrush>>> Adjoining;
    };

    inline constexpr double VERTEX_SCALE_ORIGIN_RADIUS = 8.0;

    class CEntityPreviewClock
    {
    public:
        CEntityPreviewClock()
        {
            m_Timer.start();
        }

        double Seconds() const
        {
            return m_dblOffset + ( m_bPlaying ? m_Timer.nsecsElapsed() / 1e9 : 0.0 );
        }

        bool Playing() const
        {
            return m_bPlaying;
        }

        void SetSeconds( double dblValue )
        {
            m_dblOffset = dblValue;
            m_Timer.restart();
        }

        void SetPlaying( bool bValue )
        {
            if ( bValue != m_bPlaying )
            {
                SetSeconds( Seconds() );
                m_bPlaying = bValue;
            }
        }

        void SetModelsPlaying( bool bPlaying )
        {
            if ( bPlaying == m_bModelsPlaying )
                return;

            if ( bPlaying )
                m_dblModelOffset += Seconds() - m_dblModelPause;
            else
                m_dblModelPause = Seconds();

            m_bModelsPlaying = bPlaying;
        }

        double ModelSeconds( double dblNow ) const
        {
            return ( m_bModelsPlaying ? dblNow : m_dblModelPause ) - m_dblModelOffset;
        }

    private:
        bool m_bModelsPlaying = true;
        double m_dblModelPause{};
        double m_dblModelOffset{};
        QElapsedTimer m_Timer;
        double m_dblOffset{};
        bool m_bPlaying = true;
    };

    struct ViewPreferences_t
    {
        bool bCrosshair = false;
        bool bScrollbars = true;
        bool bDrawVertices = true;
        bool bDrawBrushDimensions = true;
        bool bWhiteOnBlack = true;
        bool bVISGroupColors = true;
        bool bHighlight64 = false;
        bool bHighlightGridLines = true;
        bool bHighlight1024 = true;
        bool bDottedGrid = false;
        bool bHideSmallGrid = true;
        bool bFilterTextures = true;
        bool bLiveEntityPreview = true;
        bool bShowEntitySprites = true;
        bool bShowBeams = true;
        bool bShowModels2D = true;
        bool bAnimateModels = true;
        bool bVertexUVLock = false;
        bool bSnapToVertex = false;
        bool bWorldBuilding = true;
        bool bShowGizmo = true;
        bool bShowHandles = false;
        bool bLocalAxes = false;
        bool bAxisX = false;
        bool bAxisY = false;
        bool bAxisZ = false;
        bool bSelectThrough = false;

        bool bSnapToEdge = false;
        bool bShowUV = false;
        int nGridExtent = 4096;
        QColor CameraColor{ 100, 100, 100 };
        double dblModelDistance{};
        bool bTransparentToolTextures = false;
        bool bBrushEntityOpacity = true;
        bool bShowHintSkip = true;
        bool bShowTriggers = true;
        bool bShowClip = true;
        bool bShowNullFaces = true;
        bool bPreviewSky = true;
        bool bAnimateMaterials = true;
        bool bSelectionOutline = false;
        bool bMouseLook = true;
        bool bReverseMouseY = false;
        bool bCenterOnCamera = false;
        bool bCenterHandlesOnly = false;
        bool bSelectByHandles = false;
        bool bAutomaticSelection = false;
        bool bReverseSelection = false;
        bool bSnapRotation = false;
        bool bArrowNudge = false;
        bool bNudgeInHoveredView = true;
        bool bKeepGroupWhenCloning = true;
        bool bGroupWhileIgnoring = false;
        bool bReorientPrimitives = true;
        bool bTextureLock = true;
        bool bScaleTextureLock = false;
        int iGridIntensity = 30;
        int iHighlightEvery = 8;
        double dblFarClip = 5000.0;
        double dblHorizontalFov = 90.0;
        double dblMouseSensitivity = 1.0;
        double dblForwardSpeed = 1000.0;
        double dblTimeToTopSpeed = 0.5;

        Vec3 AllowedAxes() const
        {
            if ( !bWorldBuilding || !( bAxisX || bAxisY || bAxisZ ) )
                return { 1, 1, 1 };

            return { double( bAxisX ), double( bAxisY ), double( bAxisZ ) };
        }
    };

    struct CameraPose_t
    {
        QVector3D vecPosition;
        double dblYaw = 90.0;
        double dblPitch = 0.0;
    };

    struct CameraView
    {
        CameraPose_t Pose;
        DisplayMode Mode;
        double dblHalfWidth;
        CameraPose_t Perspective;
    };

    struct ViewState_t
    {
        static constexpr int DEFAULT_GRID_SIZE = 64;

        std::optional<Vec3> ClipMarker;
        std::vector<QLineF> CandidateOutline;
        void OutlineMembers( const CDocument &Document, const std::vector<MapMemberID> &Members, QSize Size );

        Projection ProjectionValue = Projection::Camera;
        std::optional<BrushTransform_t> OrthoWorkplane;
        ViewTool Tool = ViewTool::Selection;
        DisplayMode DisplayModeValue = DisplayMode::Wireframe;
        QVector3D vecCenter;
        QVector3D vecCameraPosition;
        double dblYaw = 90.0;
        double dblPitch = 0.0;
        double dblOrthoHalfWidth = 256.0;
        CameraPose_t PerspectivePose;
        double dblZoom = 0.25;
        qreal dblPixelRatio = 1;
        int nGridSize = DEFAULT_GRID_SIZE;
        bool bGridVisible = true;
        bool bSnapEnabled = true;
        bool bCameraGridVisible = false;
        bool bWorkplaneGridVisible = false;
        double dblWorkplaneStep{};
        BrushTransform_t WorkplaneGridBasis;
        bool bShowWorldAxes = false;
        ViewPreferences_t Preferences;
        QColor CameraBackground{ Qt::black };

        bool ModelInRange( Vec3 vecOrigin ) const;
        std::shared_ptr<CEntityPreviewClock> pPreviewClock = std::make_shared<CEntityPreviewClock>();
        std::set<ObjectID_t> SelectionValue;
        EditOverlay_t Overlay;
        std::shared_ptr<const GeometryOverlay_t> pGeometryOverlay;
        std::shared_ptr<const TerrainOverlay_t> pTerrainOverlay;
        bool bTerrainMaskHidden = false;
        std::shared_ptr<const std::vector<TerrainGridPatch_t>> pTerrainGrid;
        std::shared_ptr<const GeometryOverlay_t> pMapAnnotations;
        std::shared_ptr<const GeometryOverlay_t> pPathPreview;
        std::shared_ptr<const TrainPreview_t> pTrainPreview;
        std::shared_ptr<const GeometryOverlay_t> pCordonOverlay;
        std::set<ObjectID_t> HiddenBrushes;
        std::set<ObjectID_t> VISGroupMembers;
        std::shared_ptr<const std::map<ObjectID_t, Vec3>> pVISGroupColors;
        std::shared_ptr<const BrushEntityColors> pBrushEntityColors;
        std::shared_ptr<const MaterialImages> pMaterialImages;
        std::shared_ptr<const SkyboxPreview_t> pSkybox;
        std::shared_ptr<const TextureLights_t> pTextureLights;
        bool bFastLightingBake{ true };
        std::shared_ptr<const DecalView_t> pDecalPreview;
        std::shared_ptr<const std::set<FaceID_t>> pFaceMask;
        std::shared_ptr<const PointEntityDisplay_t> pPointEntities;
        std::optional<Vec3> BrushOriginPreview;
        mutable std::optional<double> RenderedMotionSeconds;
        std::optional<Vec3> EntityPlacement;
        bool bFaceMaskVisible = true;

        static constexpr double MIN_ZOOM = 1.0 / 32.0;
        static constexpr double MAX_ZOOM = 256.0;

        bool OrthoCamera() const
        {
            return ProjectionValue == Projection::Camera && DisplayModeValue == DisplayMode::OrthoTexturedShaded;
        }

        CameraPose_t CameraPose() const
        {
            return { vecCameraPosition, dblYaw, dblPitch };
        }

        CameraView GetCameraView() const
        {
            return { CameraPose(), DisplayModeValue, dblOrthoHalfWidth, PerspectivePose };
        }

        void SetCameraPose( const CameraPose_t &Pose );
        Vec3 TowardEye( Vec3 vecPosition ) const;
        void ZoomOrthoCamera( double dblHalfWidth );
        void ChangeCameraMode( DisplayMode Mode, const CDocument &Document, QSize Size );

        bool FilledCamera() const
        {
            return ProjectionValue == Projection::Camera && DisplayModeValue != DisplayMode::Wireframe;
        }

        bool TexturedCamera() const
        {
            return FilledCamera() && DisplayModeValue != DisplayMode::Flat;
        }

        QVector3D CameraForward() const;
        QVector3D RightAxis() const;
        QVector3D UpAxis() const;
        static BrushTransform_t WorldToGrid( const BrushTransform_t &Frame );
        static Bounds_t TransformBounds( Bounds_t Bounds, const BrushTransform_t &Transform );
        BrushTransform_t WorldToGrid() const;
        Vec3 GridCoordinates( Vec3 vecPosition ) const;
        Vec3 GridPosition( Vec3 vecCoordinates ) const;
        Bounds_t GridBounds( Bounds_t World ) const;
        Bounds_t WorldBounds( Bounds_t Local ) const;
        QRectF GridRect( Bounds_t Local, QSize Size ) const;
        QVector3D WorldAt( QPointF Pixel, QSize Size ) const;
        Vec3 PointOnHandlePlane( QPointF Pixel, QSize Size, Vec3 vecAnchor ) const;
        std::optional<Vec3> IntersectPlane( QPointF Pixel, QSize Size, Plane_t Plane ) const;
        std::optional<Vec3> BlockPlaneHit( QPointF Pixel, QSize Size, const BrushTransform_t &Frame ) const;
        std::optional<Vec3> NearestEdgePoint( Vec3 vecStart, Vec3 vecEnd, QPointF Pixel, QSize Size ) const;
        QPointF BlockHeightPerPixel( QPointF Pixel, QSize Size, Vec3 vecBase, Vec3 vecNormal, bool bProjectVertical = false ) const;
        std::optional<QPointF> HandleScreenPosition( Vec3 vecPosition, QSize Size ) const;
        QPointF ScreenAt( QVector3D vecWorld, QSize Size ) const;
        QMatrix4x4 ViewProjection( QSize Size ) const;
        void ZoomAt( double dblScale, QPointF Pixel, QSize Size );
        void PanBy( QPointF PixelDelta );
        void RotateBy( QPointF PixelDelta );
        void TurnBy( double dblYawDelta, double dblPitchDelta );
        void MoveBy( double dblRight, double dblUp, double dblForward );
        void DragCamera( QPointF Delta, bool bLeft, bool bRight, bool bShift );
        double TravelDistance( double dblElapsed ) const;

        int SnapStep() const
        {
            return bSnapEnabled ? nGridSize : 1;
        }

        double SnapCoordinate( double dblValue ) const;
        QVector3D Snap( QVector3D vecPoint ) const;
        Vec3 PlanarTranslation( Vec3 vecDelta, Vec3 vecAnchor, bool bSnapToGrid ) const;
        BrushTransform_t SelectionRotation( Vec3 angDegrees, Vec3 vecPivot, Bounds_t Bounds, bool bSnapToGrid ) const;
        static double PresetZoom( int iDigit );
        std::vector<GizmoHandle_t> GizmoHandles( const CDocument &Document, QSize Size ) const;
        std::optional<GizmoHandle_t> GizmoHandleAt( const CDocument &Document, QPointF Pixel, QSize Size ) const;
        std::optional<Vec3> GizmoHit( QPointF Pixel, QSize Size, Plane_t Plane ) const;
        bool ShowBounds() const;
        std::vector<EditHandle_t> EditHandles( QSize Size ) const;
        std::optional<EditHandle_t> EditHandleAt( QPointF Pixel, QSize Size, int iCycle = 0 ) const;
        bool InOrthoPickBounds( const Bounds_t &Bounds, QPointF Pixel, QSize Size ) const;
        std::vector<ObjectID_t> Hits( const CDocument &Document, QPointF Pixel, QSize Size, bool bIncludeInteriors = false, ObjectDepths *pDepths = nullptr ) const;
        std::optional<ObjectID_t> Pick( const CDocument &Document, QPointF Pixel, QSize Size ) const;
        std::optional<FaceHit> PickFace( const CDocument &Document, QPointF Pixel, QSize Size, bool bSkipSelected = false ) const;
        std::optional<EntityId> PickPointEntity( const CDocument &Document, QPointF Pixel, QSize Size,
                                                 double dblSpriteSeconds = 0, bool bPreferSelected = false, double *pHitDepth = nullptr, ObjectDepths *pDepths = nullptr ) const;
    };

    struct SpriteViewportFrame_t
    {
        const QImage *pImage;
        std::array<Vec3, 4> Corners;
        double dblDelay;
    };

    std::optional<SpriteViewportFrame_t> SpriteViewportFrame( const PointEntityView_t &Point, const ViewState_t &View,
                                                              double dblSeconds );
}
