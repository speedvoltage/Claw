#pragma once

#include <QObject>
#include <QPointF>

#include <memory>

class QWidget;
class QWindow;
struct zwp_locked_pointer_v1;
struct zwp_relative_pointer_v1;

namespace pble
{
    class WaylandPointerLock final : public QObject
    {
        Q_OBJECT

    public:
        static std::unique_ptr<WaylandPointerLock> Request( QWidget &Viewport );
        ~WaylandPointerLock() override;

        bool Locked() const
        {
            return m_bLocked;
        }

    signals:
        void motion( QPointF delta );
        void released();

    private:
        WaylandPointerLock() = default;

        QWindow *m_pWindow{};
        zwp_locked_pointer_v1 *m_pConstraint{};
        zwp_relative_pointer_v1 *m_pRelative{};
        bool m_bLocked{};
    };
}
