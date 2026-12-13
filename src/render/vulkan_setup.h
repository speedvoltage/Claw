#pragma once

#include <QString>

class QRhi;

namespace pble
{
    bool PrepareViewportVulkan( QString &strError );
    bool VerifyViewportVulkan( QRhi *pDevice, QString &strError );
}
