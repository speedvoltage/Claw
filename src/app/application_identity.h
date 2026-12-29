#pragma once

#include <QSettings>

class QApplication;

namespace claw
{

QString PortableDataDirectory();
QSettings OpenEditorSettings();
QSettings OpenPortableSettings();
bool UsesIniSettings( const QSettings &Settings );
bool EnsureReadableSettings( QSettings &Settings );
bool PreparePortableLayout( const QString &strDirectory );
QSettings OpenLayoutSettings();
bool InitializePortableLayout( QSettings &Settings );
void RememberAutosaveDirectory( QSettings &Settings, const QString &strDirectory );
QString StoredProfileID( const QSettings &Settings, const QString &strID );
QString OriginalProfileID( const QSettings &Settings, const QString &strID );
QVariant ReadSettingsRecord( const QSettings &Settings, const QString &strKey );
void WriteSettingsRecord( QSettings &Settings, const QString &strKey, const QVariant &Value );
QString InitializeApplicationIdentity( QApplication &Application );

}
