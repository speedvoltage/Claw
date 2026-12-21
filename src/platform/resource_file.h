#pragma once

#include <QFile>

namespace claw
{
    bool OpenResourceForReading( QFile &File );
    bool CopyResourceFile( const QString &strSourcePath, const QString &strDestinationPath, QByteArray *pDigest = nullptr );
}
