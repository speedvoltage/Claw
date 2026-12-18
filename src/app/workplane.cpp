#include "workplane.h"
#include "brush_editing.h"

#include <cmath>
#include <limits>

namespace pble
{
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

    void BrushEditing::SetPickingWorkplane( bool bPicking )
    {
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
