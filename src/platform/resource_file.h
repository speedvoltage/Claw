#pragma once

#include <QFile>

namespace pble
{
    bool OpenResourceForReading( QFile &File );
    bool CopyResourceFile( const QString &strSourcePath, const QString &strDestinationPath, QByteArray *pDigest = nullptr );
}
