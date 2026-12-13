#pragma once

#include <QAbstractNativeEventFilter>
#include <QCursor>
#include <QObject>

#include <map>

class QPainter;

namespace pble
{
    class WindowsFaceCursors final : public QObject, public QAbstractNativeEventFilter
    {
        Q_OBJECT

    public:
        WindowsFaceCursors();
        static WindowsFaceCursors &Instance();
        QCursor Cursor( qreal dblDevicePixelRatio, void ( *fnDrawBucket )( QPainter & ) );

    signals:
        void changed();

    private:
        bool nativeEventFilter( const QByteArray &, void *pMessage, qintptr * ) override;
        std::map<qreal, QCursor> m_Cursors;
    };
}
