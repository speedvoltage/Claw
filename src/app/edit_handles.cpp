#include "view_state.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace pble
{
    std::optional<TranslationHandle_t> ViewState_t::TranslationHandleAt( const CDocument &Document, QPointF Pixel, QSize Size ) const
    {
        if ( !Overlay.TranslationPivot )
            return {};

        const auto Center = HandleScreenPosition( *Overlay.TranslationPivot, Size );

        if ( !Center )
            return {};

        const double dblDistanceToPivot = QLineF( *Center, Pixel ).length();

        if ( dblDistanceToPivot < 11 || dblDistanceToPivot > 108 )
            return {};

        const auto Offset = Pixel - *Center;
        auto Handles = TranslationHandles( Document, Size );
        const TranslationHandle_t *pBest = nullptr;
        double dblClosest = 7;

        for ( const auto &Handle : Handles )
        {
            if ( Handle.Shaft.isNull() )
            {
                if ( Handle.Polygon.containsPoint( Offset, Qt::OddEvenFill ) )
                    pBest = &Handle;

                continue;
            }

            const auto Start = Handle.Shaft.p1();
            const auto Span = Handle.Polygon[1] - Start;
            const double dblT = std::clamp( QPointF::dotProduct( Offset - Start, Span ) / QPointF::dotProduct( Span, Span ), 0.0, 1.0 );
            const double dblDistance = QLineF( Offset, Start + Span * dblT ).length();

            if ( dblDistance < dblClosest )
            {
                dblClosest = dblDistance;
                pBest = &Handle;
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
