#pragma once

#include "view_state.h"
#include "core/entity_links.h"

#include <QTemporaryFile>

namespace claw
{

struct MapAnnotationDrag_t
{
    enum class Kind
    {
        PlaceCamera,
        NewCamera,
        CameraEye,
        CameraTarget,
        NewPath,
        PathNode,
        InsertNode,
        Cordon,
        PointMove,
        PointRadius
    };
    Kind KindValue;
    Projection ProjectionValue;
    Vec3 vecStart;
    Vec3 vecCurrent;
    std::size_t iObject{};
    std::int32_t iNode{};
    DocumentVersion_t Base{};
    EntityId Entity{};
    Vec3 vecCursor{};
    bool bGroupMove{};
    std::optional<Vec3> CordonHandle;
    bool bClone{};
    std::optional<double> Radius;
};

struct MapAnnotations_t
{
    std::optional<std::uint64_t> SelectedSource;
    ReferenceImages Backgrounds{};
    bool bPointsVisible = true;
    bool bUnknownVisible = true;
    bool bPathsVisible = true;
    bool bConnectionsVisible = true;
    bool bManagerConnectionsVisible = true;
    bool bPreviewMotion = false;
    double dblMotionStartSeconds{};
    bool bCordonEnabled = false;
    QString strCordonMaterial = "SKY";
    std::optional<Bounds_t> Cordon;

    std::set<std::string> PathClasses;

    std::string_view PathKey( const MapEntity_t &Entity ) const
    {
        return PathLinkKey( Entity, !PathClasses.empty() && PathClasses.contains( FoldedEntityName( Entity.strClassName ) ) );
    }

    bool ShowsPoint( const MapEntity_t &Entity ) const
    {
        return bPointsVisible && ( bPathsVisible || PathKey( Entity ).empty() );
    }

    std::optional<Bounds_t> ActiveCordon() const
    {
        return bCordonEnabled ? Cordon : std::nullopt;
    }

    std::shared_ptr<const CompilerOverlay_t> pHull;
    std::shared_ptr<const CompilerOverlay_t> pPortals;
    QString strPointfilePath;
    std::unique_ptr<QTemporaryFile> pPointfileCopy;
    std::vector<Vec3> LeakPoints;
    std::size_t iLeakPointIndex{};
    std::optional<std::size_t> SelectedPath;
    std::optional<std::int32_t> SelectedNode;
    std::optional<MapCamera_t> LastCamera;
    std::optional<MapAnnotationDrag_t> DragValue;
    std::shared_ptr<const GeometryOverlay_t> pOrthographic;
    std::shared_ptr<const GeometryOverlay_t> pCordonOverlay;
};

}
