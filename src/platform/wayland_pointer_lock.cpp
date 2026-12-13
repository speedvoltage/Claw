#include "wayland_pointer_lock.h"

#include "pointer-constraints-client.h"
#include "relative-pointer-client.h"

#include <QtGui/private/qhighdpiscaling_p.h>
#include <QtWaylandClient/private/qwaylanddisplay_p.h>
#include <QtWaylandClient/private/qwaylandinputdevice_p.h>
#include <QtWaylandClient/private/qwaylandintegration_p.h>
#include <QtWaylandClient/private/qwaylandwindow_p.h>
#include <QWidget>

namespace pble
{
    std::unique_ptr<WaylandPointerLock> WaylandPointerLock::Request( QWidget &Viewport )
    {
        auto *pIntegration = QtWaylandClient::QWaylandIntegration::instance();
        auto *pDisplay = pIntegration ? pIntegration->display() : nullptr;
        auto *pSeat = pDisplay ? pDisplay->lastInputDevice() : nullptr;

        if ( !pSeat || !pDisplay->inputDevices().contains( pSeat ) || !pSeat->pointer() || !Viewport.hasFocus() )
            return {};

        auto *pNativeWidget = Viewport.windowHandle() ? &Viewport : Viewport.nativeParentWidget();
        auto *pFocus = pSeat->pointerFocus();

        if ( !pNativeWidget || !pFocus || pFocus->window() != pNativeWidget->windowHandle() || !pFocus->wlSurface() )
            return {};

        auto *pWindow = pFocus->window();
        QRect Area = QHighDpi::toNativeLocalPosition( QRect( Viewport.mapTo( pNativeWidget, QPoint() ), Viewport.size() ), pWindow );
        const auto Margins = pFocus->clientSideMargins();
        Area.translate( Margins.left(), Margins.top() );

        if ( !QRectF( Area ).contains( pSeat->pointerSurfacePosition() ) )
            return {};

        zwp_pointer_constraints_v1 *pConstraints = nullptr;
        zwp_relative_pointer_manager_v1 *pManager = nullptr;

        for ( const auto &Global : pDisplay->globals() )
        {
            if ( !pConstraints && Global.interface == QLatin1String( zwp_pointer_constraints_v1_interface.name ) )
                pConstraints = static_cast<zwp_pointer_constraints_v1 *>(
                    wl_registry_bind( Global.registry, Global.id, &zwp_pointer_constraints_v1_interface, 1 ) );

            if ( !pManager && Global.interface == QLatin1String( zwp_relative_pointer_manager_v1_interface.name ) )
                pManager = static_cast<zwp_relative_pointer_manager_v1 *>(
                    wl_registry_bind( Global.registry, Global.id, &zwp_relative_pointer_manager_v1_interface, 1 ) );
        }

        std::unique_ptr<WaylandPointerLock> pCapture( new WaylandPointerLock );

        if ( pConstraints && pManager )
        {
            auto *pPointer = pSeat->pointer()->wl_pointer();
            auto *pRegion = pDisplay->compositor()->create_region();

            if ( pRegion )
            {
                wl_region_add( pRegion, Area.x(), Area.y(), Area.width(), Area.height() );
                pCapture->m_pRelative = zwp_relative_pointer_manager_v1_get_relative_pointer( pManager, pPointer );

                if ( pCapture->m_pRelative )
                    pCapture->m_pConstraint = zwp_pointer_constraints_v1_lock_pointer( pConstraints, pFocus->wlSurface(),
                                                                                       pPointer, pRegion, ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_ONESHOT );

                wl_region_destroy( pRegion );
            }
        }

        if ( pManager )
            zwp_relative_pointer_manager_v1_destroy( pManager );

        if ( pConstraints )
            zwp_pointer_constraints_v1_destroy( pConstraints );

        if ( !pCapture->m_pConstraint )
            return {};

        pCapture->m_pWindow = pWindow;
        static const zwp_locked_pointer_v1_listener LockEvents{
            []( void *pData, zwp_locked_pointer_v1 * )
            {
                static_cast<WaylandPointerLock *>( pData )->m_bLocked = true;
            },
            []( void *pData, zwp_locked_pointer_v1 * )
            {
                emit static_cast<WaylandPointerLock *>( pData )->released();
            } };
        static const zwp_relative_pointer_v1_listener RelativeEvents{
            []( void *pData, zwp_relative_pointer_v1 *, uint32_t, uint32_t, wl_fixed_t iDx, wl_fixed_t iDy,
                wl_fixed_t, wl_fixed_t )
            {
                auto *pCapture = static_cast<WaylandPointerLock *>( pData );

                if ( pCapture->m_bLocked && ( iDx || iDy ) )
                {
                    const QPointF Delta( wl_fixed_to_double( iDx ), wl_fixed_to_double( iDy ) );

                    emit pCapture->motion( QHighDpi::fromNativeLocalPosition( Delta, pCapture->m_pWindow ) );
                }
            } };
        zwp_locked_pointer_v1_add_listener( pCapture->m_pConstraint, &LockEvents, pCapture.get() );
        zwp_relative_pointer_v1_add_listener( pCapture->m_pRelative, &RelativeEvents, pCapture.get() );
        connect( pFocus, &QtWaylandClient::QWaylandWindow::wlSurfaceDestroyed, pCapture.get(), &WaylandPointerLock::released );
        connect( pSeat->pointer(), &QObject::destroyed, pCapture.get(), &WaylandPointerLock::released );

        return pCapture;
    }

    WaylandPointerLock::~WaylandPointerLock()
    {
        if ( m_pConstraint )
            zwp_locked_pointer_v1_destroy( m_pConstraint );

        if ( m_pRelative )
            zwp_relative_pointer_v1_destroy( m_pRelative );
    }
}
