#pragma once

#include <QList>
#include <QMetaType>
#include <QObject>
#include <QProcessEnvironment>
#include <QStringConverter>
#include <QStringList>

#include <memory>
#include <functional>
#include <optional>
#include <variant>

namespace claw
{
    struct BuildResult;
}

namespace projectw
{
    // Peter: Qt string-based connections use this qualified argument name.
    using BuildResult = claw::BuildResult;
}

namespace claw
{
    enum class BuildWindowMode
    {
        Default,
        Hidden,
        NewConsole
    };

    struct BuildProgram_t
    {
        QString strExecutable;
        QStringList Arguments;
        QString strWorkingDirectory;
        std::optional<QProcessEnvironment> Environment;
        BuildWindowMode Window{};
        QStringConverter::Encoding OutputEncoding = QStringConverter::Utf8;
    };

    struct BuildChangeDirectory_t
    {
        QString strPath;
    };

    struct BuildCopy_t
    {
        QString strSource;
        QString strDestination;
    };

    struct BuildCheck_t
    {
        QString strPath;
        bool bRequired = true;
    };

    struct BuildLaunch_t
    {
        BuildProgram_t Program;
    };

    struct BuildRename_t
    {
        QString strSource;
        QString strDestination;
    };

    struct BuildDelete_t
    {
        QString strPath;
    };

    struct BuildStep_t
    {
        QString strName;
        bool bEnabled = true;
        std::variant<BuildProgram_t, BuildChangeDirectory_t, BuildCopy_t, BuildCheck_t, BuildLaunch_t, BuildRename_t, BuildDelete_t> OperationValue;
        bool bLongFilenames = true;
        bool bEnsureFile{};
        QString strPostFile{};
        std::optional<bool> UseProcessWindow{};
        std::optional<QString> ParameterText{};
        bool bDefaultGameDirectory{};

        bool UsesProcessWindow() const
        {
            return UseProcessWindow.value_or( !std::holds_alternative<BuildLaunch_t>( OperationValue ) );
        }
    };

    struct BuildInputFile_t
    {
        qsizetype iStep{};
        qsizetype iArgument{};
        QString strSourcePath;
        QString strPrefixFile{};
        QString strMergedFile{};

        bool operator==( const BuildInputFile_t & ) const = default;
    };

    struct BuildPlan_t
    {
        QString strWorkingDirectory;
        QProcessEnvironment Environment = QProcessEnvironment::systemEnvironment();
        QList<BuildStep_t> Steps;
        QList<BuildInputFile_t> InputFallbacks{};
        bool bBackgroundBake{};
        bool bRetainFullTranscript{};
    };

    enum class BuildStatus
    {
        Succeeded,
        Failed,
        Cancelled
    };

    struct BuildResult
    {
        BuildStatus Status{};
        qsizetype iStep = -1;
        QString strMessage;
        bool bProcessCrashed{};
    };

    class BuildRunner final : public QObject
    {
        Q_OBJECT

    public:
        explicit BuildRunner( QObject *pParent = nullptr );
        ~BuildRunner() override;

        bool Start( BuildPlan_t Plan );
        void Cancel();
        bool Running() const;
        QString Transcript() const;
        QString ReadTranscript( quint64 &iPosition, qsizetype iMaxCharacters ) const;
        using TranscriptReader = std::function<QString( quint64 &, qsizetype )>;
        TranscriptReader RetainedTranscript() const;

    signals:
        void stepStarted( qsizetype index, const QString &name );
        void stepSucceeded( qsizetype index );
        void transcriptChanged();
        void finished( const projectw::BuildResult &result );

    private:
        struct State_t;
        std::unique_ptr<State_t> m_pState;
    };
}

Q_DECLARE_METATYPE( projectw::BuildResult )
