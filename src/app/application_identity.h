#pragma once

#include <QSettings>

class QApplication;

namespace claw
{
    QSettings OpenEditorSettings();
    QString InitializeApplicationIdentity( QApplication &Application );
}
