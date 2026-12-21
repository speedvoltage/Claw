#pragma once

#include <QObject>
#include <QStringView>

namespace claw
{
    class BuildRunner;

    enum class CompileLineKind
    {
        Normal,
        Warning,
        Error
    };

    bool CompileLeakDiagnostic( QStringView strLine, bool bFollowsLeak = false );
    CompileLineKind GetCompileLineKind( QStringView strLine, bool bFollowsLeak = false );
    int RunCompileTerminal( int nArgc, char *Argv[] );

    class CompileTerminal final : public QObject
    {
        Q_OBJECT

    public:
        using QObject::QObject;
        void Open( BuildRunner &Runner );

    signals:
        void unavailable( const QString &reason );
    };
}
