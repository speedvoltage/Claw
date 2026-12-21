#pragma once

#include "build_runner.h"

class QSettings;
class QWidget;

namespace claw
{
    struct GameProfile_t;

    enum class CompileMode
    {
        Normal,
        Expert
    };
    enum class CompileCSGMode
    {
        Full,
        EntitiesOnly,
        Skip
    };
    enum class CompileVISMode
    {
        Normal,
        Fast,
        Skip
    };
    enum class CompileRADMode
    {
        Normal,
        Extra,
        Skip
    };

    struct NormalCompileOptions_t
    {
        CompileCSGMode CSG{};
        bool bBSP = true;
        CompileVISMode VIS{};
        CompileRADMode RAD{};
        bool bVisibleOnly{};
        bool bLaunchGame = true;
        QStringList GameArguments;
    };

    struct CompileSequence_t
    {
        QString strName;
        bool bVisibleOnly{};
        QList<BuildStep_t> Steps;
    };

    struct CompileOptions_t
    {
        CompileMode Mode{};
        NormalCompileOptions_t Normal;
        QList<CompileSequence_t> Sequences;
        qsizetype iSelectedSequence = -1;
    };

    struct CompilePaths_t
    {
        QString strWorkingDirectory;
        QString strMapPath;
        QString strStagedBSP;
        QString strDestinationBSP;
    };

    struct CompilePlanResult_t
    {
        std::optional<BuildPlan_t> Plan;
        QString strError;
        QString strStagedMapBase{};
    };

    struct RADBuildSettings_t
    {
        QStringList Arguments;
        QStringList DefinitionFiles;
        QStringList UnsupportedArguments;
        QList<BuildInputFile_t> InputFallbacks;

        bool operator==( const RADBuildSettings_t & ) const = default;
    };

    RADBuildSettings_t RADBuildSettings( const GameProfile_t &Profile, const CompileOptions_t &Options, const QString &strSourcePath );

    CompileOptions_t LoadCompileOptions( QSettings &Settings, const QString &strProfileID );
    void SaveCompileOptions( QSettings &Settings, const QString &strProfileID, const CompileOptions_t &Options );
    bool EditCompileOptions( QWidget &Parent, const GameProfile_t &Profile, CompileOptions_t &Options );
    bool CompileVisibleOnly( const CompileOptions_t &Options );
    CompilePlanResult_t MakeCompilePlan( const GameProfile_t &Profile, const CompileOptions_t &Options, const CompilePaths_t &Paths,
                                         QProcessEnvironment Environment = QProcessEnvironment::systemEnvironment() );
}
