#pragma once

#include <QJsonObject>
#include <QSet>
#include <QStringList>

class QWidget;

namespace claw
{

enum class SettingsGroup
{
    General,
    Appearance,
    Camera,
    Viewports,
    Grid,
    Snapping,
    Editing,
    Tools,
    Autosave,
    Shortcuts,
    Games
};

using SettingsGroups = QSet<SettingsGroup>;

QString TransferProfiles( const QJsonObject &Source, QJsonObject &Destination, QStringList *pWarnings );
SettingsGroups AvailableSettings( const QJsonObject &Data );
QString ReadSettingsFile( const QString &strPath, QJsonObject &Data );
QString ExportSettingsFile( const QString &strPath, const QString &strDirectory, const QJsonObject &Draft, const SettingsGroups &Groups );
QString ImportPreferences( const QJsonObject &Data, const SettingsGroups &Groups, QJsonObject &Draft, QStringList &Warnings );
void RestorePreferences( QJsonObject &Draft );

bool ImportSettingsDialog( QWidget &Parent, QJsonObject &Draft );
void ExportSettingsDialog( QWidget &Parent, const QString &strDirectory, const QJsonObject &Draft );
bool RestoreSettingsDialog( QWidget &Parent, QJsonObject &Draft );

}
