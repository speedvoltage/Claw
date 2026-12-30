#pragma once

#include <QJsonObject>

namespace claw
{

constexpr int SETTINGS_SCHEMA_VERSION = 2;

bool SafeFile( const QString &strPath );
bool ReadConfiguration( const QString &strPath, QJsonObject &Data );
bool SaveConfiguration( const QString &strPath, const QJsonObject &Previous, const QJsonObject &Updated );
void SaveWindowState( const QString &strDirectory, const QByteArray &Original, const QByteArray &Bars );

}
