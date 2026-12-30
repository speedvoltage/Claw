#pragma once

#include <QJsonObject>
#include <QVariant>

namespace claw
{

void AssignSetting( QJsonObject &Data, const QStringList &Fields, const QJsonValue &Value, qsizetype iField = 0 );
QStringList SettingPath( const QString &strKey );
QJsonObject ConsolidateSettings( QJsonObject Editor, QJsonObject Profiles, QJsonObject Shortcuts, QJsonObject Layout );
QJsonValue EncodeSetting( const QString &strKey, const QVariant &Value );
QVariant DecodeSetting( const QString &strKey, const QJsonValue &Value );

}
