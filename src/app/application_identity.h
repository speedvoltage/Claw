#pragma once

#include "editor_settings.h"

class QApplication;

namespace claw
{

QString LocalDataDirectory();
QString InitializeApplicationIdentity( QApplication &Application );
QString ImportLegacySettings( CEditorSettings &Settings, const QString &strDirectory, const QString &strPreviousOrganization,
                              bool bScoped, bool bPortable );

}
