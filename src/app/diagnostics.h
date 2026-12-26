#pragma once

#include <QString>

namespace claw
{

class CMainWindow;

QString ReportDirectory();
void ObserveEditor( CMainWindow &Window );
void DiagnosticWarning( const QString &strText, QtMsgType Severity );

}
