#include "workplane.h"
#include "brush_editing.h"

#include <cmath>
#include <limits>

namespace pble
{
    bool ConstructionPointValid( Vec3 vecPoint, double dblLimit )
    {
        return IsFinite( vecPoint ) && std::max( { std::abs( vecPoint.dblX ), std::abs( vecPoint.dblY ), std::abs( vecPoint.dblZ ) } ) <= dblLimit;
    }

    Vec3 SurfaceWorkplane_t::Local( Vec3 vecPoint ) const
    {
        const auto vecDelta = vecPoint - Basis.vecOffset;

        return { Dot( vecDelta, Basis.vecXAxis ), Dot( vecDelta, Basis.vecYAxis ), Dot( vecDelta, Basis.vecZAxis ) };
    }

    Plane_t SurfaceWorkplane_t::Plane() const
    {
        return { Basis.vecZAxis, Dot( Basis.vecZAxis, Basis.vecOffset ) };
    }

    std::optional<SurfaceWorkplane_t> SurfaceWorkplane_t::Define( Vec3 vecOrigin, Vec3 vecNormal, Vec3 vecHeading )
    {
        const auto Normal = Plane_t{ vecNormal, 0 }.Unit();

        if ( !ConstructionPointValid( vecOrigin ) || !Normal || !IsFinite( vecHeading ) )
            return {};

        const auto vecZ = Normal->vecNormal;
        const auto Side = Plane_t{ Cross( vecZ, vecHeading ), 0 }.Unit();

        if ( !Side )
            return {};

        const auto vecY = Side->vecNormal;

        return SurfaceWorkplane_t{ {}, { Cross( vecY, vecZ ), vecY, vecZ, vecOrigin }, vecOrigin };
    }

    std::optional<SurfaceWorkplane_t> SurfaceWorkplane_t::FromFace( const CDocument &Document, FaceHit HitValue )
    {
        const auto *pBrush = Document.FindBrush( HitValue.ID.Brush );

        if ( !pBrush || HitValue.ID.iFace >= pBrush->Faces().size() )
            return {};

        const auto &Face = pBrush->Faces()[HitValue.ID.iFace];
        SurfaceWorkplane_t Plane{ HitValue.ID, {}, {} };
        double dblNearest = std::numeric_limits<double>::infinity();
        Vec3 vecLongestEdge{};
        double dblLongestSquared{};

        for ( std::size_t iLoopIndex = 0; iLoopIndex < Face.Winding.size(); ++iLoopIndex )
        {
            const auto vecCorner = pBrush->Vertices()[Face.Winding[iLoopIndex]];
            Plane.vecCenter = Plane.vecCenter + vecCorner;
            const auto vecD = vecCorner - HitValue.vecPoint;

            if ( const auto dblDistance = Dot( vecD, vecD ); dblDistance < dblNearest )
            {
                dblNearest = dblDistance;
                Plane.Basis.vecOffset = vecCorner;
            }

            const auto vecEdge = pBrush->Vertices()[Face.Winding[( iLoopIndex + 1 ) % Face.Winding.size()]] - vecCorner;

            if ( const auto dblLength = Dot( vecEdge, vecEdge ); dblLength > dblLongestSquared )
            {
                dblLongestSquared = dblLength;
                vecLongestEdge = vecEdge;
            }
        }

        if ( dblLongestSquared <= 0 )
            return {};

        Plane.vecCenter = Plane.vecCenter * ( 1.0 / Face.Winding.size() );
        Plane.Basis.vecXAxis = vecLongestEdge * ( 1.0 / std::sqrt( dblLongestSquared ) );
        Plane.Basis.vecZAxis = Face.Plane.vecNormal;
        Plane.Basis.vecYAxis = Cross( Plane.Basis.vecZAxis, Plane.Basis.vecXAxis );

        return Plane;
    }

    void BrushEditing::ConfigureConstruction( ConstructionSettings_t Settings )
    {
        if ( !std::isfinite( Settings.dblSurfaceStep ) || Settings.dblSurfaceStep <= 0 )
            return;

        m_ConstructionSettings = Settings;

        emit changed();
    }

    bool BrushEditing::SetWorkplane( const SurfaceWorkplane_t &Frame )
    {
        if ( m_ConstructionSettings.bLocked || HasDraft() || PointerDown() )
            return false;

        m_ConstructionSettings.bAutoGrid = false;
        m_ConstructionSettings.bSurfaceGrid = false;
        m_BlockFace.reset();
        m_Overlay.BlockSnap.reset();
        m_Overlay.BlockGuide.reset();
        m_Workplane = Frame;
        m_SuspendedBlock.reset();
        m_bPickingWorkplane = false;

        emit changed();

        return true;
    }

    void BrushEditing::SetPickingWorkplane( bool bPicking, PlanePick Pick )
    {
        if ( bPicking && m_bWorldBuilding && m_ConstructionSettings.bLocked )
            return;

        m_PlanePick = Pick;

        if ( m_bPickingWorkplane != bPicking )
        {
            m_BlockFace.reset();
            m_Overlay.BlockSnap.reset();
            m_Overlay.BlockGuide.reset();
            m_bPickingWorkplane = bPicking;

            emit changed( false );
        }
    }

    bool BrushEditing::PickWorkplane( const ViewState_t &View, QSize Size, QPointF Pixel )
    {
        if ( !m_bPickingWorkplane )
            return false;

        if ( View.ProjectionValue == Projection::Camera )
        {
            if ( const auto HitValue = View.PickFace( m_Document, Pixel, Size ) )
            {
                if ( auto Plane = SurfaceWorkplane_t::FromFace( m_Document, *HitValue ) )
                {
                    if ( m_PlanePick == PlanePick::Origin || m_PlanePick == PlanePick::Vertex )
                    {
                        const auto vecOrigin = m_PlanePick == PlanePick::Origin ? HitValue->vecPoint : Plane->Basis.vecOffset;
                        Plane = m_Workplane.value_or( SurfaceWorkplane_t{} );
                        Plane->vecCenter = vecOrigin;
                        Plane->Basis.vecOffset = vecOrigin;
                        Plane->Face = {};
                    }
                    else if ( m_PlanePick == PlanePick::Edge )
                    {
                        const auto &Brush = *m_Document.FindBrush( HitValue->ID.Brush );
                        const auto &Loop = Brush.Faces()[HitValue->ID.iFace].Winding;
                        double dblBest = std::numeric_limits<double>::infinity();

                        for ( std::size_t i = 0; i < Loop.size(); ++i )
                        {
                            const auto vecA = Brush.Vertices()[Loop[i]];
                            const auto vecEdge = Brush.Vertices()[Loop[( i + 1 ) % Loop.size()]] - vecA;
                            const auto vecClosest = vecA + vecEdge * std::clamp( Dot( HitValue->vecPoint - vecA, vecEdge ) / Dot( vecEdge, vecEdge ), 0.0, 1.0 );
                            const auto vecDelta = vecClosest - HitValue->vecPoint;

                            if ( Dot( vecDelta, vecDelta ) >= dblBest )
                                continue;

                            dblBest = Dot( vecDelta, vecDelta );
                            Plane = SurfaceWorkplane_t::Define( vecClosest, Brush.Faces()[HitValue->ID.iFace].Plane.vecNormal, vecEdge );
                        }

                        if ( !Plane )
                            return true;

                        Plane->Face = HitValue->ID;
                    }

                    if ( !m_Workplane || m_Workplane->Basis != Plane->Basis )
                    {
                        if ( HasDraft() || PointerDown() )
                            Cancel();

                        m_SuspendedBlock.reset();
                    }

                    m_Workplane = std::move( Plane );
                    SetPickingWorkplane( false );
                }
            }
        }

        return true;
    }

    void BrushEditing::ClearWorkplane()
    {
        if ( m_bWorldBuilding && m_ConstructionSettings.bLocked )
            return;

        if ( DrawingCameraBlock() )
            CancelPointerGesture();

        if ( m_Workplane )
        {
            if ( HasDraft() || PointerDown() )
                Cancel();

            m_SuspendedBlock.reset();
            m_Workplane.reset();
        }

        m_BlockFace.reset();
        m_Overlay.BlockSnap.reset();
        m_bPickingWorkplane = false;

        emit changed( false );
    }
}
