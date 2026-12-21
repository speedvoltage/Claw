#include "view_state.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace claw
{
    std::optional<GizmoHandle_t> ViewState_t::GizmoHandleAt( const CDocument &Document, QPointF Pixel, QSize Size ) const
    {
        if ( !Overlay.GizmoPivot || !Preferences.bWorldBuilding || !Preferences.bShowGizmo )
            return {};

        const auto Center = HandleScreenPosition( *Overlay.GizmoPivot, Size );

        if ( !Center )
            return {};

        const double dblDistanceToPivot = QLineF( *Center, Pixel ).length();

        const bool bRotate = Overlay.GizmoModeValue == GizmoMode::Rotate;
        const bool bScale = Overlay.GizmoModeValue == GizmoMode::Scale;

        if ( ( !bScale && dblDistanceToPivot < 11 ) || ( !bRotate && dblDistanceToPivot > 320 ) )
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

    bool ViewState_t::ShowBounds() const
    {
        return ProjectionValue == Projection::Camera && Preferences.bWorldBuilding && Preferences.bShowHandles && Overlay.GizmoPivot && Overlay.Bounds;
    }

    std::vector<EditHandle_t> ViewState_t::EditHandles( QSize Size ) const
    {
        if ( !Overlay.Bounds || Overlay.bDragging )
            return {};

        if ( ProjectionValue == Projection::Camera )
        {
            if ( !ShowBounds() )
                return {};

            const auto &[vecMin, vecMax] = Overlay.GridBounds ? *Overlay.GridBounds : *Overlay.Bounds;
            const auto Basis = Overlay.GridBounds ? Overlay.GizmoBasis : BrushTransform_t{};
            const auto vecAllowed = Preferences.AllowedAxes();
            const auto vecHalf = ( vecMax - vecMin ) * 0.5;
            const auto vecMiddlePoint = ( vecMin + vecMax ) * 0.5;
            const Vec3 vecEye{ vecCameraPosition.x(), vecCameraPosition.y(), vecCameraPosition.z() };
            const auto Forward = CameraForward();
            const Vec3 vecForward{ Forward.x(), Forward.y(), Forward.z() };
            std::vector<EditHandle_t> Grips;
            Grips.reserve( 26 );

            for ( int z = -1; z <= 1; ++z )
            {
                for ( int y = -1; y <= 1; ++y )
                {
                    for ( int x = -1; x <= 1; ++x )
                    {
                        const int nAxes = std::abs( x ) + std::abs( y ) + std::abs( z );

                        if ( !nAxes || ( Overlay.Handles == HandleMode::Rotate && nAxes != 3 ) ||
                             ( Overlay.Handles == HandleMode::Shear && nAxes != 2 ) )
                            continue;

                        if ( Overlay.Handles == HandleMode::Resize &&
                             ( ( x && !vecAllowed.dblX ) || ( y && !vecAllowed.dblY ) || ( z && !vecAllowed.dblZ ) ) )
                            continue;

                        const auto vecAt = Basis.Apply( vecMiddlePoint + Vec3{ x * vecHalf.dblX, y * vecHalf.dblY, z * vecHalf.dblZ } );
                        const auto Pixel = HandleScreenPosition( vecAt, Size );

                        if ( !Pixel || !QRectF( QPointF{}, Size ).contains( *Pixel ) )
                            continue;

                        const auto vecSight = OrthoCamera() ? vecForward : vecAt - vecEye;
                        EditHandle_t Grip{ *Pixel, 0, 0, vecAt };
                        double dblBest = -1;

                        // Peter: An edge resizes both incident sides. A corner uses its best projected pair.
                        const auto fnTry = [&]( Projection View, Vec3 vecNormal, Vec3 vecRight, Vec3 vecUp, int iH, int iV )
                        {
                            const int nNeeded = Overlay.Handles == HandleMode::Shear ? 1 : std::min( nAxes, 2 );
                            const double dblScore = std::abs( Dot( vecNormal, vecSight ) );

                            if ( std::abs( iH ) + std::abs( iV ) != nNeeded || dblScore <= dblBest )
                                return;

                            if ( Overlay.Handles == HandleMode::Rotate && !Dot( vecAllowed, vecNormal ) )
                                return;

                            if ( Overlay.Handles == HandleMode::Shear && !Dot( vecAllowed, iH ? vecUp : vecRight ) )
                                return;

                            const Plane_t Plane{ vecNormal, Dot( vecAt, vecNormal ) };

                            const auto vecMiddle = vecAt - vecRight * iH - vecUp * iV;
                            Grip.Face = BoundsFace_t{ View, Plane, vecMiddle, vecRight, vecUp };
                            Grip.iHorizontal = iH;
                            Grip.iVertical = iV;
                            dblBest = dblScore;
                        };

                        const auto vecX = Basis.vecXAxis * vecHalf.dblX;
                        const auto vecY = Basis.vecYAxis * vecHalf.dblY;
                        const auto vecZ = Basis.vecZAxis * vecHalf.dblZ;
                        fnTry( Projection::Top, Basis.vecZAxis, vecX, vecY, x, y );
                        fnTry( Projection::Side, Basis.vecYAxis, vecX, vecZ, x, z );
                        fnTry( Projection::Front, Basis.vecXAxis, vecY, vecZ, y, z );

                        if ( Grip.Face )
                            Grips.push_back( Grip );
                    }
                }
            }

            return Grips;
        }

        if ( Overlay.bCameraBlock )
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

    std::optional<EditHandle_t> ViewState_t::EditHandleAt( QPointF Pixel, QSize Size, int iCycle ) const
    {
        if ( ProjectionValue == Projection::Camera )
        {
            auto Hits = EditHandles( Size );
            std::erase_if( Hits, [&]( const auto &Grip )
                           {
                               return QLineF( Pixel, Grip.Center ).length() > 7;
                           } );

            if ( Hits.empty() )
                return {};

            std::stable_sort( Hits.begin(), Hits.end(), [&]( const auto &A, const auto &B )
                              {
                                  return QLineF( Pixel, A.Center ).length() < QLineF( Pixel, B.Center ).length();
                              } );

            auto It = std::find( Hits.begin(), Hits.end(), Overlay.Grip.value_or( EditHandle_t{} ) );
            const int n = int( Hits.size() );

            if ( It != Hits.end() && ( iCycle || QLineF( It->Center, Hits.front().Center ).length() <= 2 ) )
                return Hits[( int( It - Hits.begin() ) + iCycle + n ) % n];

            return Hits.front();
        }

        std::optional<EditHandle_t> ResultValue;
        double dblClosest = std::numeric_limits<double>::infinity();

        for ( const auto &Handle : EditHandles( Size ) )
        {
            const auto Offset = Handle.Center - Pixel;
            const double dblDistance = QPointF::dotProduct( Offset, Offset );

            constexpr double dblTolerance = 4;

            if ( std::abs( Offset.x() ) <= dblTolerance && std::abs( Offset.y() ) <= dblTolerance && dblDistance < dblClosest )
            {
                dblClosest = dblDistance;
                ResultValue = Handle;
            }
        }

        return ResultValue;
    }
}
