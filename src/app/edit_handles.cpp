#include "view_state.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace pble
{
    std::optional<GizmoHandle_t> ViewState_t::GizmoHandleAt( const CDocument &Document, QPointF Pixel, QSize Size ) const
    {
        if ( !Overlay.GizmoPivot )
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

    std::vector<EditHandle_t> ViewState_t::EditHandles( QSize Size ) const
    {
        if ( ProjectionValue == Projection::Camera || !Overlay.Bounds || Overlay.bDragging )
            return {};

        const auto Rect = GridRect( Overlay.GridBounds.value_or( GridBounds( *Overlay.Bounds ) ), Size );
        const auto Lower = Rect.bottomLeft() + QPointF( -6, 6 );
        const auto Upper = Rect.topRight() + QPointF( 6, -6 );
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

            if ( std::abs( Offset.x() ) <= 4 && std::abs( Offset.y() ) <= 4 && dblDistance < dblClosest )
            {
                dblClosest = dblDistance;
                ResultValue = Handle;
            }
        }

        return ResultValue;
    }
}
