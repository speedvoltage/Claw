#pragma once

#include <QJsonObject>
#include <QVariant>

namespace claw
{

QStringList SettingPath( const QString &strKey );
QJsonObject ConsolidateSettings( QJsonObject Editor, QJsonObject Profiles, QJsonObject Shortcuts, QJsonObject Layout );
QJsonValue EncodeSetting( const QString &strKey, const QVariant &Value );
QVariant DecodeSetting( const QString &strKey, const QJsonValue &Value );

}
