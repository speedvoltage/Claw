#pragma once

#include "bsp_lighting.h"

#include <QImage>
#include <QMutex>

#include <functional>
#include <map>
#include <memory>
#include <stop_token>
#include <vector>

class QObject;

namespace pble
{
    class CLightingMaterials : public std::enable_shared_from_this<CLightingMaterials>
    {
    public:
        using Pyramid = std::vector<QImage>;

        explicit CLightingMaterials( LightGamma_t Settings )
            : m_Gamma( Settings )
        {
        }

        std::shared_ptr<const Pyramid> Request( const QString &strName, const QImage &SourceValue, bool bKeyed, QObject *pViewport, std::function<void()> fnReady );

    private:
        struct Entry_t
        {
            qint64 iSourceKey{};
            bool bKeyed{};
            bool bScheduled{};
            QImage PendingValue;
            std::stop_source Stop;
            std::shared_ptr<const Pyramid> pLevels;
            std::map<QObject *, std::function<void()>> Callbacks;
        };

        static void Prepare( std::weak_ptr<CLightingMaterials> pOwner, const QString &strName, LightGamma_t Settings );
        LightGamma_t m_Gamma;
        QMutex m_Mutex;
        std::map<QString, Entry_t> m_Entries;
    };
}
