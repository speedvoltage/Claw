#pragma once

#include <QSettings>

class QApplication;

namespace pble
{
    QSettings OpenEditorSettings();
    QString InitializeApplicationIdentity( QApplication &Application );
}
