#pragma once

#include <QSettings>

class QApplication;

namespace claw
{

QString PortableDataDirectory();
QSettings OpenEditorSettings();
QString InitializeApplicationIdentity( QApplication &Application );

}
