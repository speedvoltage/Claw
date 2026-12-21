#pragma once

#include <QString>

class QRhi;

namespace claw
{
    bool PrepareViewportVulkan( QString &strError );
    bool VerifyViewportVulkan( QRhi *pDevice, QString &strError );
}
