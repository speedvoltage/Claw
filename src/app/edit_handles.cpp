#include "view_state.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace pble
{
    std::optional<GizmoHandle_t> ViewState_t::GizmoHandleAt( const CDocument &Document, QPointF Pixel, QSize Size ) const
    {
        if ( !Overlay.GizmoPivot || Overlay.GizmoModeValue == GizmoMode::Bounds )
            return {};

        const auto Center = HandleScreenPosition( *Overlay.GizmoPivot, Size );

        if ( !Center )
            return {};

        const double dblDistanceToPivot = QLineF( *Center, Pixel ).length();

        const bool bRotate = Overlay.GizmoModeValue == GizmoMode::Rotate;
        const bool bScale = Overlay.GizmoModeValue == GizmoMode::Scale;

        if ( ( !bScale && dblDistanceToPivot < 11 ) || dblDistanceToPivot > ( bRotate ? 155 : 115 ) )
            return {};

        const auto Offset = Pixel - *Center;
        auto Handles = GizmoHandles( Document, Size );
        const GizmoHandle_t *pBest = nullptr;
        double dblClosest = 7;

        const auto fnTestSegment = [&]( const GizmoHandle_t &Handle, QPointF Start, QPointF End )
        {
            const auto Span = End - Start;
            const double dblLengthSquared = QPointF::dotProduct( Span, Span );

            if ( dblLengthSquared <= 1e-8 )
                return;

            const double dblT = std::clamp( QPointF::dotProduct( Offset - Start, Span ) / dblLengthSquared, 0.0, 1.0 );
            const double dblDistance = QLineF( Offset, Start + Span * dblT ).length();

            if ( dblDistance < dblClosest )
            {
                dblClosest = dblDistance;
                pBest = &Handle;
            }
        };

        for ( const auto &Handle : Handles )
        {
            if ( bRotate )
            {
                auto Previous = Handle.Polygon.back();

                for ( const auto Point : Handle.Polygon )
                {
                    fnTestSegment( Handle, Previous, Point );
                    Previous = Point;
                }
            }
            else if ( bScale )
            {
                if ( Handle.Polygon.boundingRect().adjusted( -3, -3, 3, 3 ).contains( Offset ) )
                {
                    if ( Handle.Kind == GizmoHandle::Uniform )
                        return Handle;

                    pBest = &Handle;
                    dblClosest = 0;
                }
                else if ( !Handle.Shaft.isNull() )
                    fnTestSegment( Handle, Handle.Shaft.p1(), Handle.Shaft.p2() );
            }
            else if ( Handle.Shaft.isNull() )
            {
                if ( Handle.Polygon.containsPoint( Offset, Qt::OddEvenFill ) )
                    pBest = &Handle;
            }
            else
            {
                fnTestSegment( Handle, Handle.Shaft.p1(), Handle.Polygon[1] );
            }
        }

        if ( !pBest )
            return {};

        return *pBest;
    }

    std::optional<BoundsFace_t> ViewState_t::BoundsFace() const
    {
        if ( ProjectionValue != Projection::Camera || Overlay.GizmoModeValue != GizmoMode::Bounds || !Overlay.GizmoPivot || !Overlay.Bounds )
            return {};

        if ( Overlay.DragFace )
            return Overlay.DragFace;

        const auto &[vecMin, vecMax] = *Overlay.Bounds;
        const auto vecHalf = ( vecMax - vecMin ) * 0.5;
        auto vecFaceCenter = ( vecMin + vecMax ) * 0.5;
        const auto vecForward = CameraForward();
        const Vec3 vecEye{ vecCameraPosition.x(), vecCameraPosition.y(), vecCameraPosition.z() };
        const Vec3 vecDirection = OrthoCamera() ? Vec3{ -vecForward.x(), -vecForward.y(), -vecForward.z() } : vecEye - vecFaceCenter;

        if ( std::abs( vecDirection.dblZ ) >= std::max( std::abs( vecDirection.dblX ), std::abs( vecDirection.dblY ) ) )
        {
            vecFaceCenter.dblZ = vecDirection.dblZ < 0 ? vecMin.dblZ : vecMax.dblZ;

            return BoundsFace_t{ Projection::Top, { { 0, 0, 1 }, vecFaceCenter.dblZ }, vecFaceCenter, { vecHalf.dblX, 0, 0 }, { 0, vecHalf.dblY, 0 } };
        }

        if ( std::abs( vecDirection.dblY ) >= std::abs( vecDirection.dblX ) )
        {
            vecFaceCenter.dblY = vecDirection.dblY < 0 ? vecMin.dblY : vecMax.dblY;

            return BoundsFace_t{ Projection::Side, { { 0, 1, 0 }, vecFaceCenter.dblY }, vecFaceCenter, { vecHalf.dblX, 0, 0 }, { 0, 0, vecHalf.dblZ } };
        }

        vecFaceCenter.dblX = vecDirection.dblX < 0 ? vecMin.dblX : vecMax.dblX;

        return BoundsFace_t{ Projection::Front, { { 1, 0, 0 }, vecFaceCenter.dblX }, vecFaceCenter, { 0, vecHalf.dblY, 0 }, { 0, 0, vecHalf.dblZ } };
    }

    std::vector<EditHandle_t> ViewState_t::EditHandles( QSize Size ) const
    {
        if ( !Overlay.Bounds || Overlay.bDragging )
            return {};

        const auto Face = BoundsFace();
        QPointF Lower;
        QPointF Upper;

        if ( ProjectionValue == Projection::Camera )
        {
            if ( !Face )
                return {};
        }
        else
        {
            const auto Rect = GridRect( Overlay.GridBounds.value_or( GridBounds( *Overlay.Bounds ) ), Size );
            Lower = Rect.bottomLeft() + QPointF( -6, 6 );
            Upper = Rect.topRight() + QPointF( 6, -6 );
        }

        const auto Middle = ( Lower + Upper ) * 0.5;
        std::vector<EditHandle_t> ResultValue;
        ResultValue.reserve( 8 );

        for ( int iV = -1; iV <= 1; ++iV )
        {
            for ( int iH = -1; iH <= 1; ++iH )
            {
                if ( !iH && !iV )
                    continue;

                const bool bCorner = iH && iV;

                if ( ( Overlay.Handles == HandleMode::Rotate && !bCorner ) ||
                     ( Overlay.Handles == HandleMode::Shear && bCorner ) )
                    continue;

                if ( Face )
                {
                    const auto vecPosition = Face->Position( iH, iV );
                    const auto Pixel = HandleScreenPosition( vecPosition, Size );

                    if ( !Pixel || !QRectF( QPointF{}, Size ).contains( *Pixel ) || !GizmoHit( *Pixel, Size, Face->Plane ) )
                        continue;

                    if ( Overlay.Handles == HandleMode::Rotate )
                    {
                        const auto vecNormal = Face->Plane.vecNormal;
                        const auto vecRadius = vecPosition - *Overlay.GizmoPivot;
                        const auto vecPivot = *Overlay.GizmoPivot + vecNormal * Dot( vecNormal, vecRadius );
                        const auto Center = HandleScreenPosition( vecPivot, Size );

                        if ( !Center || QLineF( *Center, *Pixel ).length() < 8 )
                            continue;
                    }

                    // Peter: Suppress handles that collapse together in the camera.
                    const auto Horizontal = HandleScreenPosition( Face->Position( iH ? 0 : 1, iV ), Size );
                    const auto Vertical = HandleScreenPosition( Face->Position( iH, iV ? 0 : 1 ), Size );

                    if ( !Horizontal || !Vertical || QLineF( *Horizontal, *Pixel ).length() < 10 || QLineF( *Vertical, *Pixel ).length() < 10 )
                        continue;

                    ResultValue.push_back( { *Pixel, iH, iV, vecPosition } );

                    continue;
                }

                const double dblX = iH < 0 ? Lower.x() : iH > 0 ? Upper.x()
                                                                : Middle.x();
                const double dblY = iV < 0 ? Lower.y() : iV > 0 ? Upper.y()
                                                                : Middle.y();
                ResultValue.push_back( { { dblX, dblY }, iH, iV } );
            }
        }

        return ResultValue;
    }

    std::optional<EditHandle_t> ViewState_t::EditHandleAt( QPointF Pixel, QSize Size ) const
    {
        std::optional<EditHandle_t> ResultValue;
        double dblClosest = std::numeric_limits<double>::infinity();

        for ( const auto &Handle : EditHandles( Size ) )
        {
            const auto Offset = Handle.Center - Pixel;
            const double dblDistance = QPointF::dotProduct( Offset, Offset );

            const double dblTolerance = ProjectionValue == Projection::Camera ? 6 : 4;

            if ( std::abs( Offset.x() ) <= dblTolerance && std::abs( Offset.y() ) <= dblTolerance && dblDistance < dblClosest )
            {
                dblClosest = dblDistance;
                ResultValue = Handle;
            }
        }

        return ResultValue;
    }
}
