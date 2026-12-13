#include "build_options.h"
#include "dialog_unit_layout.h"

#include "editor_options.h"
#include "game_profiles.h"
#include "steam_game_launch.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHash>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QScopedValueRollback>
#include <QSettings>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QTextCursor>
#include <QVariant>
#include <QVBoxLayout>

#include <algorithm>
#include <functional>
#include <utility>

#ifdef Q_OS_WIN
#include <QtCore/qt_windows.h>
#endif

namespace pble
{
    namespace
    {
        constexpr auto SETTINGS_KEY = "BuildOptions/configuration";
        constexpr auto ARGUMENT_HINT = "Use double quotes to group arguments. Double a quote inside a quoted argument to include it.";

        enum class Action
        {
            Program,
            Directory,
            Copy,
            Check,
            Launch,
            Rename,
            Delete
        };

        const QStringList &ActionNames()
        {
            static const QStringList Names{ "Run executable", "Change Directory", "Copy File", "Check Output", "Launch game",
                                            "Rename File", "Delete File" };

            return Names;
        }

        const QStringList &VariableNames()
        {
            static const QStringList Names{ "map", "map_base", "map_name", "staged_bsp", "target_bsp", "stage_dir", "game_dir",
                                            "mod_dir", "maps_dir", "game_exe", "csg", "bsp", "vis", "rad" };

            return Names;
        }

        const CompileSequence_t *SelectedSequence( const CompileOptions_t &Options )
        {
            return Options.iSelectedSequence >= 0 && Options.iSelectedSequence < Options.Sequences.size()
                       ? &Options.Sequences[Options.iSelectedSequence]
                       : nullptr;
        }

        QString PathRelativeTo( const QString &strPath, const QString &strDirectory )
        {
            if ( strPath.isEmpty() )
                return {};

            if ( QDir::isAbsolutePath( strPath ) )
                return QDir::cleanPath( strPath );

            return QDir::isAbsolutePath( strDirectory ) ? QDir::cleanPath( QDir( strDirectory ).absoluteFilePath( strPath ) ) : QString{};
        }

        bool AbsolutePath( const QString &strPath )
        {
            return !strPath.isEmpty() && !strPath.contains( QChar::Null ) && QDir::isAbsolutePath( strPath );
        }

        QString ExtensionlessPath( const QString &strPath )
        {
            const QFileInfo File( strPath );

            return File.dir().filePath( File.completeBaseName() );
        }

        QString ShortPath( const QString &strPath )
        {
#ifdef Q_OS_WIN
            if ( QDir::isAbsolutePath( strPath ) && !strPath.isEmpty() )
            {
                const auto strNative = QDir::toNativeSeparators( strPath ).toStdWString();
                const auto nSize = GetShortPathNameW( strNative.c_str(), nullptr, 0 );

                if ( nSize )
                {
                    std::wstring strResult( nSize, L'\0' );
                    const auto iUsed = GetShortPathNameW( strNative.c_str(), strResult.data(), nSize );

                    if ( iUsed && iUsed < nSize )
                        return QDir::fromNativeSeparators( QString::fromWCharArray( strResult.data(), iUsed ) );
                }

                const QFileInfo File( strPath );

                if ( !File.exists() && !File.fileName().isEmpty() && File.absolutePath() != strPath )
                    return QDir( ShortPath( File.absolutePath() ) ).filePath( File.fileName() );
            }
#endif

            return strPath;
        }

        QHash<QString, QString> Variables( const GameProfile_t &Profile, const CompilePaths_t &Paths, bool bLongFilenames = true )
        {
            auto strGameDirectory = Profile.strGameDirectory;

            if ( strGameDirectory.isEmpty() && AbsolutePath( Profile.strExecutable ) )
                strGameDirectory = QFileInfo( Profile.strExecutable ).absolutePath();

            const auto strModDirectory = PathRelativeTo( Profile.strModDirectory, strGameDirectory );
            const auto strMapName = QFileInfo( Paths.strDestinationBSP.isEmpty() ? Paths.strMapPath : Paths.strDestinationBSP ).completeBaseName();
            const auto strMapsDirectory = Paths.strDestinationBSP.isEmpty() ? QString{} : QFileInfo( Paths.strDestinationBSP ).absolutePath();
            const auto strBaseGame = PathRelativeTo( Profile.strBaseGameDirectory, strGameDirectory );
            QHash<QString, QString> Values{ { "map", Paths.strMapPath }, { "staged_bsp", Paths.strStagedBSP }, { "target_bsp", Paths.strDestinationBSP }, { "stage_dir", Paths.strWorkingDirectory }, { "game_dir", strGameDirectory }, { "mod_dir", strModDirectory }, { "maps_dir", strMapsDirectory }, { "game_exe", Profile.strExecutable }, { "csg", Profile.strCSG }, { "bsp", Profile.strBSP }, { "vis", Profile.strVIS }, { "rad", Profile.strRAD }, { "gamedir", strBaseGame.isEmpty() ? strGameDirectory : strBaseGame } };

            if ( !bLongFilenames )
            {
                for ( auto &strValue : Values )
                    strValue = ShortPath( strValue );
            }

            const QFileInfo Map( Values.value( "map" ) );
            Values.insert( "map_base", ExtensionlessPath( Map.filePath() ) );
            Values.insert( "map_name", strMapName );
            Values.insert( "file", Map.completeBaseName() );
            const auto strPublished = Values.value( "target_bsp" );
            Values.insert( "published_file", strPublished.isEmpty() ? Map.completeBaseName() : QFileInfo( strPublished ).completeBaseName() );
            Values.insert( "ext", Map.suffix() );
            Values.insert( "path", Map.absolutePath() );
            Values.insert( "exedir", Values.value( "game_dir" ) );
            Values.insert( "bspdir", Values.value( "maps_dir" ) );
            Values.insert( "moddir", Values.value( "mod_dir" ) );
            Values.insert( "csg_exe", Values.value( "csg" ) );
            Values.insert( "bsp_exe", Values.value( "bsp" ) );
            Values.insert( "vis_exe", Values.value( "vis" ) );
            Values.insert( "light_exe", Values.value( "rad" ) );

            return Values;
        }

        bool NamesPublishedFile( const QString &strField )
        {
            static const QRegularExpression Maps( QStringLiteral( R"(\$(?:bspdir\b|\{(?:bspdir|maps_dir)\}))" ), QRegularExpression::CaseInsensitiveOption );

            return Maps.match( strField ).hasMatch();
        }

        bool Expand( QString &strField, const QHash<QString, QString> &Values, QString &strError, bool bGameMap = false, bool bBareVariables = true )
        {
            static const QStringList HammerNames{ "file", "ext", "path", "exedir", "bspdir", "gamedir", "moddir",
                                                  "csg_exe", "bsp_exe", "vis_exe", "light_exe", "game_exe" };
            const bool bPublished = bGameMap || NamesPublishedFile( strField );
            QString strResult;
            bool bHammerVariable{};
            strResult.reserve( strField.size() );

            for ( qsizetype iLoopIndex = 0; iLoopIndex < strField.size(); ++iLoopIndex )
            {
                const auto Character = strField[iLoopIndex];

                if ( Character != '$' || iLoopIndex + 1 == strField.size() )
                {
                    strResult += Character;
                }
                else if ( strField[iLoopIndex + 1] == '$' )
                {
                    strResult += '$';
                    ++iLoopIndex;
                }
                else if ( strField[iLoopIndex + 1] == '{' )
                {
                    const auto iEnd = strField.indexOf( '}', iLoopIndex + 2 );

                    if ( iEnd < 0 )
                    {
                        strError = "A build variable is missing its closing brace.";

                        return false;
                    }

                    const auto strKey = strField.mid( iLoopIndex + 2, iEnd - iLoopIndex - 2 );
                    const auto Value = Values.constFind( bPublished && strKey == "file" ? QStringLiteral( "published_file" ) : strKey );

                    if ( Value == Values.cend() || Value->isEmpty() )
                    {
                        strError = Value == Values.cend() ? QString( "Unknown build variable ${%1}." ).arg( strKey )
                                                          : QString( "Build variable ${%1} has no configured value." ).arg( strKey );

                        return false;
                    }

                    strResult += *Value;
                    iLoopIndex = iEnd;
                }
                else
                {
                    auto iEnd = iLoopIndex + 1;

                    while ( iEnd < strField.size() && ( strField[iEnd].isLetterOrNumber() || strField[iEnd] == '_' ) )
                        ++iEnd;

                    const auto strKey = strField.mid( iLoopIndex + 1, iEnd - iLoopIndex - 1 ).toLower();

                    if ( !bBareVariables || !HammerNames.contains( strKey ) )
                    {
                        strResult += Character;

                        continue;
                    }

                    const auto strValue = Values.value( bPublished && strKey == "file" ? QStringLiteral( "published_file" ) : strKey );

                    if ( strValue.isEmpty() )
                    {
                        strError = QString( "Build variable $%1 has no configured value." ).arg( strKey );

                        return false;
                    }

                    strResult += strValue;
                    bHammerVariable = true;
                    iLoopIndex = iEnd - 1;
                }
            }

            if ( strResult.contains( QChar::Null ) )
            {
                strError = "A build field contains a null character.";

                return false;
            }

            strField = bHammerVariable ? strResult.replace( '\\', '/' ) : std::move( strResult );

            return true;
        }

        bool ValidEnvironmentName( const QString &strName )
        {
            return !strName.isEmpty() && !std::ranges::any_of( strName, []( QChar C )
                                                               {
                                                                   return C == '=' || C.isNull() || C.isSpace();
                                                               } );
        }

        QStringList GameLaunchArguments( const GameProfile_t &Profile, const NormalCompileOptions_t &Options,
                                         const QHash<QString, QString> &Values, QString &strError )
        {
            QStringList Arguments;

            if ( !Profile.strModDirectory.isEmpty() )
            {
                const auto strMod = Values.value( "mod_dir" );

                if ( strMod.isEmpty() )
                {
                    strError = "Choose an absolute game installation directory before launching a relative mod.";

                    return {};
                }

                Arguments.append( { "-game", QDir( Values.value( "game_dir" ) ).relativeFilePath( strMod ) } );
            }

            for ( auto strArgument : Options.GameArguments )
            {
                if ( !Expand( strArgument, Values, strError, false, false ) )
                    return {};

                Arguments.append( std::move( strArgument ) );
            }

            return Arguments;
        }

        bool ExpandProgram( BuildProgram_t &Program, const QHash<QString, QString> &Values, const QProcessEnvironment &Environment,
                            const GameProfile_t &Profile, const NormalCompileOptions_t &Normal, QString &strError )
        {
            if ( !Expand( Program.strExecutable, Values, strError ) || !Expand( Program.strWorkingDirectory, Values, strError ) )
                return false;

            QStringList Arguments;

            for ( auto strArgument : Program.Arguments )
            {
                if ( strArgument == "${game_args}" )
                {
                    Arguments.append( GameLaunchArguments( Profile, Normal, Values, strError ) );

                    if ( !strError.isEmpty() )
                        return false;

                    continue;
                }

                const bool bMapArgument = !Arguments.isEmpty() && Arguments.back().compare( "+map", Qt::CaseInsensitive ) == 0;

                if ( !Expand( strArgument, Values, strError, bMapArgument ) )
                    return false;

                Arguments.append( std::move( strArgument ) );
            }

            Program.Arguments = std::move( Arguments );

            if ( Program.Environment )
            {
                auto Combined = Environment;

                for ( const auto &strName : Program.Environment->keys() )
                {
                    if ( !ValidEnvironmentName( strName ) )
                    {
                        strError = QString( "Invalid environment variable name %1." ).arg( strName );

                        return false;
                    }

                    auto strValue = Program.Environment->value( strName );

                    if ( !Expand( strValue, Values, strError ) )
                        return false;

                    Combined.insert( strName, strValue );
                }

                Program.Environment = std::move( Combined );
            }

            return true;
        }

        template <typename Enum>
        Enum SavedEnum( const QVariant &Value, Enum Last, Enum Fallback = {} )
        {
            bool bValid{};
            const auto nNumber = Value.toInt( &bValid );

            return bValid && nNumber >= 0 && nNumber <= static_cast<int>( Last ) ? static_cast<Enum>( nNumber ) : Fallback;
        }

        BuildProgram_t NamedProgram( const QString &strExecutable, QStringList Arguments = {} )
        {
            BuildProgram_t Program;
            Program.strExecutable = strExecutable;
            Program.Arguments = std::move( Arguments );

            return Program;
        }

        QList<CompileSequence_t> StandardSequences()
        {
            auto Launch = NamedProgram( "$game_exe", { "${game_args}", "+map", "${map_name}" } );
            BuildStep_t Game{ "Launch game", true, BuildLaunch_t{ std::move( Launch ) } };
            Game.bDefaultGameDirectory = true;
            const auto fnSequence = [&]( QString strName, QStringList VISArguments, QStringList RADArguments )
            {
                VISArguments.append( "$path\\$file" );
                RADArguments.append( "$path\\$file" );

                return CompileSequence_t{ std::move( strName ), false, { { "CSG", true, NamedProgram( "$csg_exe", { "$path\\$file.$ext" } ) }, { "BSP", true, NamedProgram( "$bsp_exe", { "$path\\$file" } ) }, { "Verify BSP", true, BuildCheck_t{ "${staged_bsp}" } }, { "VIS", true, NamedProgram( "$vis_exe", std::move( VISArguments ) ) }, { "RAD", true, NamedProgram( "$light_exe", std::move( RADArguments ) ) }, { "Require BSP", true, BuildCheck_t{ "${staged_bsp}" } }, { "Publish BSP", true, BuildCopy_t{ "${staged_bsp}", "${target_bsp}" } }, Game } };
            };

            return { fnSequence( "Default", {}, {} ), fnSequence( "Fast", { "-fast" }, {} ), fnSequence( "Final", {}, { "-extra" } ) };
        }

        QVariantMap SaveProgram( const BuildProgram_t &Program )
        {
            QVariantMap Fields{ { "executable", Program.strExecutable }, { "arguments", Program.Arguments }, { "directory", Program.strWorkingDirectory }, { "window", static_cast<int>( Program.Window ) }, { "encoding", static_cast<int>( Program.OutputEncoding ) } };

            if ( Program.Environment )
            {
                QVariantMap Environment;

                for ( const auto &strName : Program.Environment->keys() )
                    Environment.insert( strName, Program.Environment->value( strName ) );

                Fields.insert( "environment", Environment );
            }

            return Fields;
        }

        BuildProgram_t LoadProgram( const QVariantMap &Fields )
        {
            auto Program = NamedProgram( Fields.value( "executable" ).toString(), Fields.value( "arguments" ).toStringList() );
            Program.strWorkingDirectory = Fields.value( "directory" ).toString();
            Program.Window = SavedEnum( Fields.value( "window" ), BuildWindowMode::NewConsole );
            Program.OutputEncoding = SavedEnum( Fields.value( "encoding" ), QStringConverter::LastEncoding, QStringConverter::Utf8 );

            if ( Fields.contains( "environment" ) )
            {
                Program.Environment.emplace();
                const auto Environment = Fields.value( "environment" ).toMap();

                for ( auto Entry = Environment.cbegin(); Entry != Environment.cend(); ++Entry )
                    if ( ValidEnvironmentName( Entry.key() ) )
                        Program.Environment->insert( Entry.key(), Entry.value().toString() );
            }

            return Program;
        }

        QVariantMap SaveStep( const BuildStep_t &StepValue )
        {
            QVariantMap Fields{ { "name", StepValue.strName }, { "enabled", StepValue.bEnabled }, { "action", static_cast<int>( StepValue.OperationValue.index() ) }, { "longFilenames", StepValue.bLongFilenames }, { "ensureFile", StepValue.bEnsureFile }, { "postFile", StepValue.strPostFile } };

            if ( StepValue.UseProcessWindow )
                Fields.insert( "useProcessWindow", *StepValue.UseProcessWindow );

            if ( StepValue.ParameterText )
                Fields.insert( "parameterText", *StepValue.ParameterText );

            if ( StepValue.bDefaultGameDirectory )
                Fields.insert( "defaultGameDirectory", true );

            if ( const auto *pProgram = std::get_if<BuildProgram_t>( &StepValue.OperationValue ) )
            {
                Fields.insert( "program", SaveProgram( *pProgram ) );
            }
            else if ( const auto *pDirectory = std::get_if<BuildChangeDirectory_t>( &StepValue.OperationValue ) )
            {
                Fields.insert( "path", pDirectory->strPath );
            }
            else if ( const auto *pCopy = std::get_if<BuildCopy_t>( &StepValue.OperationValue ) )
            {
                Fields.insert( "source", pCopy->strSource );
                Fields.insert( "destination", pCopy->strDestination );
            }
            else if ( const auto *pCheck = std::get_if<BuildCheck_t>( &StepValue.OperationValue ) )
            {
                Fields.insert( "path", pCheck->strPath );
                Fields.insert( "required", pCheck->bRequired );
            }
            else if ( const auto *pLaunch = std::get_if<BuildLaunch_t>( &StepValue.OperationValue ) )
            {
                Fields.insert( "program", SaveProgram( pLaunch->Program ) );
            }
            else if ( const auto *pRename = std::get_if<BuildRename_t>( &StepValue.OperationValue ) )
            {
                Fields.insert( "source", pRename->strSource );
                Fields.insert( "destination", pRename->strDestination );
            }
            else if ( const auto *pRemove = std::get_if<BuildDelete_t>( &StepValue.OperationValue ) )
            {
                Fields.insert( "path", pRemove->strPath );
            }

            return Fields;
        }

        BuildStep_t LoadStep( const QVariantMap &Fields )
        {
            BuildStep_t StepValue{ Fields.value( "name" ).toString(), Fields.value( "enabled", true ).toBool(), {} };
            StepValue.bLongFilenames = Fields.value( "longFilenames", true ).toBool();
            StepValue.bEnsureFile = Fields.value( "ensureFile" ).toBool();
            StepValue.strPostFile = Fields.value( "postFile" ).toString();

            if ( Fields.contains( "useProcessWindow" ) )
                StepValue.UseProcessWindow = Fields.value( "useProcessWindow" ).toBool();

            if ( Fields.contains( "parameterText" ) )
                StepValue.ParameterText = Fields.value( "parameterText" ).toString();

            StepValue.bDefaultGameDirectory = Fields.value( "defaultGameDirectory" ).toBool();

            switch ( SavedEnum( Fields.value( "action" ), Action::Delete ) )
            {
            case Action::Program:
                StepValue.OperationValue = LoadProgram( Fields.value( "program" ).toMap() );

                break;
            case Action::Directory:
                StepValue.OperationValue = BuildChangeDirectory_t{ Fields.value( "path" ).toString() };

                break;
            case Action::Copy:
                StepValue.OperationValue = BuildCopy_t{ Fields.value( "source" ).toString(), Fields.value( "destination" ).toString() };

                break;
            case Action::Check:
                StepValue.OperationValue = BuildCheck_t{ Fields.value( "path" ).toString(), Fields.value( "required", true ).toBool() };

                break;
            case Action::Launch:
                StepValue.OperationValue = BuildLaunch_t{ LoadProgram( Fields.value( "program" ).toMap() ) };

                break;
            case Action::Rename:
                StepValue.OperationValue = BuildRename_t{ Fields.value( "source" ).toString(), Fields.value( "destination" ).toString() };

                break;
            case Action::Delete:
                StepValue.OperationValue = BuildDelete_t{ Fields.value( "path" ).toString() };

                break;
            }

            return StepValue;
        }

        QString FormatArguments( const QStringList &Arguments )
        {
            QStringList Formatted;

            for ( auto strArgument : Arguments )
            {
                if ( strArgument.isEmpty() || std::ranges::any_of( strArgument, []( QChar C )
                                                                   {
                                                                       return C.isSpace() || C == '"';
                                                                   } ) )
                    strArgument = '"' + strArgument.replace( '"', "\"\"" ) + '"';

                Formatted.append( std::move( strArgument ) );
            }

            return Formatted.join( ' ' );
        }

        std::optional<QStringList> ParseArguments( QStringView strText )
        {
            QStringList Arguments;
            QString strArgument;
            bool bQuoted{};
            bool bStarted{};

            for ( qsizetype iLoopIndex = 0; iLoopIndex < strText.size(); ++iLoopIndex )
            {
                const auto Character = strText[iLoopIndex];

                if ( Character == '"' )
                {
                    if ( bQuoted && iLoopIndex + 1 < strText.size() && strText[iLoopIndex + 1] == '"' )
                    {
                        strArgument += '"';
                        ++iLoopIndex;
                    }
                    else
                    {
                        bQuoted = !bQuoted;
                    }

                    bStarted = true;
                }
                else if ( !bQuoted && Character.isSpace() )
                {
                    if ( bStarted )
                    {
                        Arguments.append( std::exchange( strArgument, {} ) );
                        bStarted = false;
                    }
                }
                else
                {
                    strArgument += Character;
                    bStarted = true;
                }
            }

            if ( bQuoted )
                return {};

            if ( bStarted )
                Arguments.append( std::move( strArgument ) );

            return Arguments;
        }

        template <class Step>
        auto ProgramIn( Step &StepValue ) -> decltype( std::get_if<BuildProgram_t>( &StepValue.OperationValue ) )
        {
            if ( auto *pLaunch = std::get_if<BuildLaunch_t>( &StepValue.OperationValue ) )
                return &pLaunch->Program;

            return std::get_if<BuildProgram_t>( &StepValue.OperationValue );
        }

        bool GameExecutable( const QString &strText )
        {
            return strText.compare( "$game_exe", Qt::CaseInsensitive ) == 0 || strText == "${game_exe}";
        }

        void SetExecutable( BuildStep_t &StepValue, const QString &strText )
        {
            const bool bGame = GameExecutable( strText );
            const bool bLaunch = std::holds_alternative<BuildLaunch_t>( StepValue.OperationValue );
            StepValue.bDefaultGameDirectory = bGame;

            if ( bGame != bLaunch )
            {
                const bool bCapture = StepValue.UsesProcessWindow();
                auto *pCurrent = ProgramIn( StepValue );
                auto Program = pCurrent ? *pCurrent : BuildProgram_t{};
                Program.strExecutable = strText;

                if ( bGame )
                    StepValue.OperationValue = BuildLaunch_t{ std::move( Program ) };
                else
                    StepValue.OperationValue = std::move( Program );

                StepValue.UseProcessWindow = bCapture;
            }
            else if ( auto *pCurrent = ProgramIn( StepValue ) )
            {
                pCurrent->strExecutable = strText;
            }
            else
            {
                StepValue.OperationValue = NamedProgram( strText );
            }
        }

        QString CommandName( const BuildStep_t &StepValue )
        {
            if ( const auto *pProgram = ProgramIn( StepValue ) )
                return pProgram->strExecutable;

            return ActionNames().at( static_cast<qsizetype>( StepValue.OperationValue.index() ) );
        }

        QString ParameterText( const BuildStep_t &StepValue )
        {
            if ( StepValue.ParameterText )
                return *StepValue.ParameterText;

            if ( const auto *pProgram = ProgramIn( StepValue ) )
                return FormatArguments( pProgram->Arguments );

            if ( const auto *pCopy = std::get_if<BuildCopy_t>( &StepValue.OperationValue ) )
                return FormatArguments( { pCopy->strSource, pCopy->strDestination } );

            if ( const auto *pRename = std::get_if<BuildRename_t>( &StepValue.OperationValue ) )
                return FormatArguments( { pRename->strSource, pRename->strDestination } );

            if ( const auto *pDirectory = std::get_if<BuildChangeDirectory_t>( &StepValue.OperationValue ) )
                return FormatArguments( { pDirectory->strPath } );

            if ( const auto *pCheck = std::get_if<BuildCheck_t>( &StepValue.OperationValue ) )
                return FormatArguments( { pCheck->strPath } );

            return FormatArguments( { std::get<BuildDelete_t>( StepValue.OperationValue ).strPath } );
        }

        QString ReadParameters( BuildStep_t &StepValue )
        {
            if ( !StepValue.ParameterText )
                return {};

            const auto Arguments = ParseArguments( *StepValue.ParameterText );

            if ( !Arguments )
                return "Close the quoted parameter before running this command.";

            if ( auto *pProgram = ProgramIn( StepValue ) )
            {
                pProgram->Arguments = *Arguments;

                return {};
            }

            const bool bPair = std::holds_alternative<BuildCopy_t>( StepValue.OperationValue ) || std::holds_alternative<BuildRename_t>( StepValue.OperationValue );

            if ( Arguments->size() != ( bPair ? 2 : 1 ) )
                return bPair ? "Enter the source and destination as two parameters." : "Enter one path as the parameter.";

            if ( auto *pDirectory = std::get_if<BuildChangeDirectory_t>( &StepValue.OperationValue ) )
                pDirectory->strPath = Arguments->front();
            else if ( auto *pCopy = std::get_if<BuildCopy_t>( &StepValue.OperationValue ) )
                *pCopy = { Arguments->front(), Arguments->back() };
            else if ( auto *pRename = std::get_if<BuildRename_t>( &StepValue.OperationValue ) )
                *pRename = { Arguments->front(), Arguments->back() };
            else if ( auto *pCheck = std::get_if<BuildCheck_t>( &StepValue.OperationValue ) )
                pCheck->strPath = Arguments->front();
            else
                std::get<BuildDelete_t>( StepValue.OperationValue ).strPath = Arguments->front();

            return {};
        }

        bool NeedsShortStageName( const BuildStep_t &StepValue )
        {
            if ( !StepValue.bEnabled || StepValue.bLongFilenames )
                return false;

            const auto fnStaged = []( const QString &strField )
            {
                static const QRegularExpression Names( QStringLiteral( R"((?<!\$)\$(?:file\b|\{(?:map|map_base|file|staged_bsp)\}))" ),
                                                       QRegularExpression::CaseInsensitiveOption );

                return Names.match( strField ).hasMatch() && !NamesPublishedFile( strField );
            };

            if ( StepValue.bEnsureFile && fnStaged( StepValue.strPostFile ) )
                return true;

            const auto *pProgram = ProgramIn( StepValue );

            if ( pProgram )
            {
                if ( fnStaged( pProgram->strWorkingDirectory ) || fnStaged( pProgram->strExecutable ) )
                    return true;

                if ( pProgram->Environment )
                    for ( const auto &strName : pProgram->Environment->keys() )
                        if ( fnStaged( pProgram->Environment->value( strName ) ) )
                            return true;
            }

            const auto Parameters = ParseArguments( ParameterText( StepValue ) );

            if ( Parameters )
            {
                bool bGameMap{};

                for ( const auto &strArgument : *Parameters )
                {
                    if ( !bGameMap && fnStaged( strArgument ) )
                        return true;

                    bGameMap = pProgram && strArgument.compare( "+map", Qt::CaseInsensitive ) == 0;
                }
            }

            return false;
        }

        CompilePlanResult_t NormalPlan( const GameProfile_t &Profile, const NormalCompileOptions_t &Options, const CompilePaths_t &Paths,
                                        QProcessEnvironment Environment )
        {
            const bool bEntities = Options.CSG == CompileCSGMode::EntitiesOnly;
            const bool bCSG = Options.CSG != CompileCSGMode::Skip;
            const bool bBSP = Options.bBSP && !bEntities;
            const bool bVIS = Options.VIS != CompileVISMode::Skip;
            const bool bRAD = Options.RAD != CompileRADMode::Skip;
            const bool bPublish = bEntities || bBSP || bVIS || bRAD;
            const auto strBase = ExtensionlessPath( Paths.strMapPath );

            if ( bPublish && ( !AbsolutePath( Paths.strStagedBSP ) || QDir::cleanPath( Paths.strStagedBSP ) != QDir::cleanPath( strBase + ".bsp" ) ) )
                return { {}, "A normal build needs a staged BSP next to the MAP with the same base name." };

            if ( ( bPublish || Options.bLaunchGame ) && !AbsolutePath( Paths.strDestinationBSP ) )
                return { {}, "Choose an absolute path for the game's BSP." };

            if ( bPublish && QDir::cleanPath( Paths.strStagedBSP ) == QDir::cleanPath( Paths.strDestinationBSP ) )
                return { {}, "Choose a published BSP path outside the build staging directory." };

            BuildPlan_t Plan{ Paths.strWorkingDirectory, std::move( Environment ), {} };
            const auto fnAdd = [&Plan]( const QString &strName, auto OperationValue )
            {
                Plan.Steps.append( BuildStep_t{ strName, true, std::move( OperationValue ) } );
            };

            if ( bEntities || ( !bBSP && ( bVIS || bRAD ) ) )
            {
                fnAdd( "Require previous BSP", BuildCheck_t{ Paths.strDestinationBSP } );
                fnAdd( "Stage previous BSP", BuildCopy_t{ Paths.strDestinationBSP, Paths.strStagedBSP } );
                const auto strPortals = ExtensionlessPath( Paths.strDestinationBSP ) + ".prt";

                if ( bVIS && QFileInfo( strPortals ).isFile() )
                    fnAdd( "Stage previous portals", BuildCopy_t{ strPortals, strBase + ".prt" } );
            }

            if ( bCSG )
            {
                QStringList Arguments;

                if ( bEntities )
                    Arguments.append( "-onlyents" );

                Arguments.append( Paths.strMapPath );
                fnAdd( "CSG", NamedProgram( Profile.strCSG, std::move( Arguments ) ) );
            }

            if ( bBSP )
                fnAdd( "BSP", NamedProgram( Profile.strBSP, { strBase } ) );

            if ( bEntities || bBSP )
                fnAdd( "Verify BSP", BuildCheck_t{ Paths.strStagedBSP } );

            if ( bVIS )
            {
                QStringList Arguments;

                if ( Options.VIS == CompileVISMode::Fast )
                    Arguments.append( "-fast" );

                Arguments.append( strBase );
                fnAdd( "VIS", NamedProgram( Profile.strVIS, std::move( Arguments ) ) );
            }

            if ( bRAD )
            {
                QStringList Arguments;

                if ( Options.RAD == CompileRADMode::Extra )
                    Arguments.append( "-extra" );

                Arguments.append( strBase );
                fnAdd( "RAD", NamedProgram( Profile.strRAD, std::move( Arguments ) ) );
            }

            if ( bPublish )
            {
                if ( !( bEntities || bBSP ) || bVIS || bRAD )
                    fnAdd( "Require BSP", BuildCheck_t{ Paths.strStagedBSP } );

                fnAdd( "Publish BSP", BuildCopy_t{ Paths.strStagedBSP, Paths.strDestinationBSP } );
            }
            else if ( Options.bLaunchGame )
            {
                fnAdd( "Require existing BSP", BuildCheck_t{ Paths.strDestinationBSP } );
            }

            if ( Options.bLaunchGame )
            {
                const auto Values = Variables( Profile, Paths );
                QString strError;
                auto Command = NamedProgram( Profile.strExecutable, GameLaunchArguments( Profile, Options, Values, strError ) );

                if ( !strError.isEmpty() )
                    return { {}, QString( "Game arguments. %1" ).arg( strError ) };

                Command.strWorkingDirectory = Values.value( "game_dir" );
                Command.Arguments.append( { "+map", Values.value( "map_name" ) } );
                ConfigureGameLaunch( Command, Profile );
                fnAdd( "Launch game", BuildLaunch_t{ std::move( Command ) } );
            }

            return { std::move( Plan ), {}, strBase };
        }

        CompilePlanResult_t ExpertPlan( const GameProfile_t &Profile, const CompileSequence_t &Sequence, const NormalCompileOptions_t &Normal,
                                        const CompilePaths_t &Paths,
                                        QProcessEnvironment Environment )
        {
            auto Steps = Sequence.Steps;
            auto LongPaths = Variables( Profile, Paths );
            const auto bNeedShortPaths = std::ranges::any_of( Steps, []( const BuildStep_t &StepValue )
                                                              {
                                                                  return StepValue.bEnabled && !StepValue.bLongFilenames;
                                                              } );

            auto ShortPaths = bNeedShortPaths ? Variables( Profile, Paths, false ) : LongPaths;

            if ( ShortPaths.value( "file" ) != LongPaths.value( "file" ) && std::ranges::any_of( Steps, NeedsShortStageName ) )
            {
                const auto strStem = ShortPaths.value( "file" );

                for ( auto *pNames : { &LongPaths, &ShortPaths } )
                {
                    const auto strBase = QDir( pNames->value( "path" ) ).filePath( strStem );
                    pNames->insert( "file", strStem );
                    pNames->insert( "map_base", strBase );
                    pNames->insert( "map", strBase + '.' + ShortPaths.value( "ext" ) );

                    if ( QDir::cleanPath( Paths.strStagedBSP ) == QDir::cleanPath( ExtensionlessPath( Paths.strMapPath ) + ".bsp" ) )
                        pNames->insert( "staged_bsp", strBase + ".bsp" );
                }
            }

            for ( qsizetype iIndex = 0; iIndex < Steps.size(); ++iIndex )
            {
                auto &StepValue = Steps[iIndex];

                if ( !StepValue.bEnabled )
                    continue;

                const auto &Values = StepValue.bLongFilenames ? LongPaths : ShortPaths;
                auto strError = ReadParameters( StepValue );

                if ( strError.isEmpty() && StepValue.bEnsureFile )
                    Expand( StepValue.strPostFile, Values, strError );

                if ( strError.isEmpty() )
                {
                    if ( auto *pProgram = ProgramIn( StepValue ) )
                    {
                        if ( StepValue.bDefaultGameDirectory && pProgram->strWorkingDirectory.isEmpty() )
                            pProgram->strWorkingDirectory = Values.value( "exedir" );

                        if ( ExpandProgram( *pProgram, Values, Environment, Profile, Normal, strError ) &&
                             std::holds_alternative<BuildLaunch_t>( StepValue.OperationValue ) && !StepValue.UsesProcessWindow() && !StepValue.bEnsureFile )
                            ConfigureGameLaunch( *pProgram, Profile );
                    }
                    else if ( auto *pDirectory = std::get_if<BuildChangeDirectory_t>( &StepValue.OperationValue ) )
                    {
                        Expand( pDirectory->strPath, Values, strError );
                    }
                    else if ( auto *pCopy = std::get_if<BuildCopy_t>( &StepValue.OperationValue ) )
                    {
                        if ( Expand( pCopy->strSource, Values, strError ) && Expand( pCopy->strDestination, Values, strError ) &&
                             !Paths.strDestinationBSP.isEmpty() && pCopy->strDestination == ShortPaths.value( "target_bsp" ) )
                            pCopy->strDestination = Paths.strDestinationBSP;
                    }
                    else if ( auto *pRename = std::get_if<BuildRename_t>( &StepValue.OperationValue ) )
                    {
                        if ( Expand( pRename->strSource, Values, strError ) )
                            Expand( pRename->strDestination, Values, strError );
                    }
                    else if ( auto *pCheck = std::get_if<BuildCheck_t>( &StepValue.OperationValue ) )
                    {
                        Expand( pCheck->strPath, Values, strError );
                    }
                    else
                    {
                        Expand( std::get<BuildDelete_t>( StepValue.OperationValue ).strPath, Values, strError );
                    }
                }

                if ( !strError.isEmpty() )
                {
                    const auto strName = StepValue.strName.isEmpty() ? QString::number( iIndex + 1 ) : StepValue.strName;

                    return { {}, QString( "Build step %1. %2" ).arg( strName, strError ) };
                }
            }

            return { BuildPlan_t{ Paths.strWorkingDirectory, std::move( Environment ), std::move( Steps ) }, {}, LongPaths.value( "map_base" ) };
        }

        QString VariableToken( const QString &strName )
        {
            return QString( "${%1}" ).arg( strName );
        }

        QHBoxLayout *FieldRow( QWidget *pParent, QLineEdit *pField )
        {
            auto *pLayout = new QHBoxLayout( pParent );
            pLayout->setContentsMargins( 0, 0, 0, 0 );
            pLayout->addWidget( pField, 1 );

            return pLayout;
        }

        QComboBox *VariablePicker( QWidget *pParent )
        {
            auto *pPicker = new QComboBox( pParent );
            pPicker->addItem( "Insert variable" );

            for ( const auto &strName : VariableNames() )
            {
                const auto strToken = VariableToken( strName );
                pPicker->addItem( strToken, strToken );
            }

            return pPicker;
        }

        void ConnectPicker( QComboBox *pPicker, const std::function<void( const QString & )> &fnInsert )
        {
            QObject::connect( pPicker, &QComboBox::currentIndexChanged, pPicker, [pPicker, fnInsert]( int iIndex )
                              {
                                  if ( iIndex <= 0 )
                                      return;

                                  fnInsert( pPicker->currentData().toString() );
                                  pPicker->setCurrentIndex( 0 );
                              } );
        }

        QWidget *PathField( QLineEdit *pField )
        {
            auto *pRow = new QWidget;
            auto *pLayout = FieldRow( pRow, pField );
            auto *pPicker = VariablePicker( pRow );
            pLayout->addWidget( pPicker );
            ConnectPicker( pPicker, [pField]( const QString &strToken )
                           {
                               pField->insert( strToken );
                               pField->setFocus();
                           } );

            return pRow;
        }

        class CStepDialog final : public QDialog
        {
        public:
            CStepDialog( QWidget &Parent, const BuildStep_t &StepValue )
                : QDialog( &Parent ), m_Result( StepValue )
            {
                setWindowTitle( "Additional Command Settings" );
                setObjectName( "BuildStepDialog" );

                auto *pLayout = new QVBoxLayout( this );
                auto *pSettings = new QFormLayout;
                m_pName->setObjectName( "BuildStepName" );
                m_pEnabled->setObjectName( "BuildStepEnabled" );
                m_pAction->setObjectName( "BuildStepAction" );
                m_pAction->addItems( ActionNames() );
                pSettings->addRow( "Name", m_pName );
                pSettings->addRow( "Command", m_pAction );
                pSettings->addRow( m_pEnabled );
                pLayout->addLayout( pSettings );

                m_pPages->addWidget( ProgramPage() );
                m_pPages->addWidget( DirectoryPage() );
                m_pPages->addWidget( CopyPage() );
                m_pPages->addWidget( CheckPage() );
                pLayout->addWidget( m_pPages );
                m_pError->setWordWrap( true );
                pLayout->addWidget( m_pError );
                m_pError->hide();

                auto *pButtons = new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel );
                pLayout->addWidget( pButtons );
                connect( pButtons, &QDialogButtonBox::accepted, this, [this]
                         {
                             Save();
                         } );
                connect( pButtons, &QDialogButtonBox::rejected, this, &QDialog::reject );
                connect( m_pAction, &QComboBox::currentIndexChanged, this, [this]( int iIndex )
                         {
                             const auto ActionValue = static_cast<Action>( iIndex );
                             const int iPage = ActionValue == Action::Launch ? 0 : ActionValue == Action::Rename ? 2
                                                                               : ActionValue == Action::Delete   ? 3
                                                                                                                 : iIndex;
                             m_pPages->setCurrentIndex( iPage );
                             m_pRequired->setVisible( ActionValue == Action::Check );
                             m_pEncoding->setEnabled( iIndex != static_cast<int>( Action::Launch ) );
                             m_pError->hide();
                         } );

                Populate( StepValue );
                resize( 700, sizeHint().height() );
            }

            BuildStep_t GetResult() const
            {
                return m_Result;
            }

        private:
            QWidget *ProgramPage()
            {
                auto *pPage = new QWidget;
                auto *pForm = new QFormLayout( pPage );
                m_pExecutable->setObjectName( "BuildStepExecutable" );

                auto *pCommandRow = new QWidget;
                auto *pCommandLayout = FieldRow( pCommandRow, m_pExecutable );
                auto *pCommands = new QComboBox;
                pCommands->setObjectName( "BuildExecutablePicker" );
                pCommands->addItem( "Choose profile tool" );
                pCommands->addItem( "CSG compiler", VariableToken( "csg" ) );
                pCommands->addItem( "BSP compiler", VariableToken( "bsp" ) );
                pCommands->addItem( "VIS compiler", VariableToken( "vis" ) );
                pCommands->addItem( "RAD compiler", VariableToken( "rad" ) );
                pCommands->addItem( "Game executable", VariableToken( "game_exe" ) );
                pCommandLayout->addWidget( pCommands );
                ConnectPicker( pCommands, [this]( const QString &strToken )
                               {
                                   m_pExecutable->setText( strToken );
                               } );

                auto *pBrowse = new QPushButton( "Browse…" );
                pBrowse->setAutoDefault( false );
                pCommandLayout->addWidget( pBrowse );
                connect( pBrowse, &QPushButton::clicked, this, [this]
                         {
                             const auto strPath = QFileDialog::getOpenFileName( this, "Choose executable" );

                             if ( !strPath.isEmpty() )
                                 m_pExecutable->setText( strPath );
                         } );

                pForm->addRow( "Executable", pCommandRow );

                m_pArguments->setObjectName( "BuildStepArguments" );
                m_pArguments->setToolTip( ARGUMENT_HINT );

                auto *pArgumentsRow = new QWidget;
                auto *pArgumentsLayout = FieldRow( pArgumentsRow, m_pArguments );
                auto *pParameters = new QComboBox;
                pParameters->setObjectName( "BuildParameterPicker" );
                pParameters->addItem( "Insert parameter" );

                for ( const auto pszFlag : { "-onlyents", "-fast", "-extra", "-hlbsp", "-wadpath", "+map" } )
                    pParameters->addItem( pszFlag, pszFlag );

                auto *pVariables = VariablePicker( pArgumentsRow );
                pVariables->addItem( "${game_args}", "${game_args}" );
                pVariables->setItemData( pVariables->count() - 1, tr( "The mod and game arguments from Normal mode" ), Qt::ToolTipRole );
                pVariables->setObjectName( "BuildArgumentVariables" );

                pArgumentsLayout->addWidget( pParameters );
                pArgumentsLayout->addWidget( pVariables );
                const auto fnAppendArgument = [this]( const QString &strToken )
                {
                    const auto strText = m_pArguments->text();
                    m_pArguments->setText( strText.isEmpty() || strText.back().isSpace() ? strText + strToken : strText + ' ' + strToken );
                };

                ConnectPicker( pParameters, fnAppendArgument );
                ConnectPicker( pVariables, fnAppendArgument );
                pForm->addRow( "Arguments", pArgumentsRow );

                m_pProgramDirectory->setObjectName( "BuildStepWorkingDirectory" );
                m_pProgramDirectory->setPlaceholderText( "Use the command's default directory" );
                pForm->addRow( "Working directory", PathField( m_pProgramDirectory ) );
                m_pEnvironment->setObjectName( "BuildStepEnvironment" );
                m_pEnvironment->setPlaceholderText( "One NAME=value override per line" );
                m_pEnvironment->setMaximumHeight( 100 );
                pForm->addRow( "Environment", m_pEnvironment );
                m_pWindow->setObjectName( "BuildStepWindow" );
                m_pWindow->addItems( { "Default", "Hidden (Windows)", "New console (Windows)" } );
                pForm->addRow( "Process window", m_pWindow );
                m_pEncoding->setObjectName( "BuildStepOutputEncoding" );
                m_pEncoding->addItem( "UTF-8", QStringConverter::Utf8 );
                m_pEncoding->addItem( "System encoding", QStringConverter::System );
                m_pEncoding->addItem( "Latin-1", QStringConverter::Latin1 );
                pForm->addRow( "Output encoding", m_pEncoding );

                return pPage;
            }

            QWidget *DirectoryPage()
            {
                auto *pPage = new QWidget;
                auto *pForm = new QFormLayout( pPage );
                m_pDirectory->setObjectName( "BuildStepDirectory" );
                pForm->addRow( "Directory", PathField( m_pDirectory ) );

                return pPage;
            }

            QWidget *CopyPage()
            {
                auto *pPage = new QWidget;
                auto *pForm = new QFormLayout( pPage );
                m_pSource->setObjectName( "BuildStepCopySource" );
                m_pDestination->setObjectName( "BuildStepCopyDestination" );
                pForm->addRow( "Source", PathField( m_pSource ) );
                pForm->addRow( "Destination", PathField( m_pDestination ) );

                return pPage;
            }

            QWidget *CheckPage()
            {
                auto *pPage = new QWidget;
                auto *pForm = new QFormLayout( pPage );
                m_pCheck->setObjectName( "BuildStepCheckPath" );
                m_pRequired->setObjectName( "BuildStepCheckRequired" );
                m_pRequired->setChecked( true );
                pForm->addRow( "File", PathField( m_pCheck ) );
                pForm->addRow( m_pRequired );

                return pPage;
            }

            void Populate( const BuildStep_t &StepValue )
            {
                m_pName->setText( StepValue.strName );
                m_pEnabled->setChecked( StepValue.bEnabled );
                m_pAction->setCurrentIndex( static_cast<int>( StepValue.OperationValue.index() ) );

                if ( const auto *pProgram = std::get_if<BuildProgram_t>( &StepValue.OperationValue ) )
                {
                    PopulateProgram( *pProgram );
                }
                else if ( const auto *pDirectory = std::get_if<BuildChangeDirectory_t>( &StepValue.OperationValue ) )
                {
                    m_pDirectory->setText( pDirectory->strPath );
                }
                else if ( const auto *pCopy = std::get_if<BuildCopy_t>( &StepValue.OperationValue ) )
                {
                    m_pSource->setText( pCopy->strSource );
                    m_pDestination->setText( pCopy->strDestination );
                }
                else if ( const auto *pCheck = std::get_if<BuildCheck_t>( &StepValue.OperationValue ) )
                {
                    m_pCheck->setText( pCheck->strPath );
                    m_pRequired->setChecked( pCheck->bRequired );
                }
                else if ( const auto *pLaunch = std::get_if<BuildLaunch_t>( &StepValue.OperationValue ) )
                {
                    PopulateProgram( pLaunch->Program );
                }
                else if ( const auto *pRename = std::get_if<BuildRename_t>( &StepValue.OperationValue ) )
                {
                    m_pSource->setText( pRename->strSource );
                    m_pDestination->setText( pRename->strDestination );
                }
                else if ( const auto *pRemove = std::get_if<BuildDelete_t>( &StepValue.OperationValue ) )
                {
                    m_pCheck->setText( pRemove->strPath );
                }
            }

            void PopulateProgram( const BuildProgram_t &Program )
            {
                m_pExecutable->setText( Program.strExecutable );
                m_pArguments->setText( FormatArguments( Program.Arguments ) );
                m_pProgramDirectory->setText( Program.strWorkingDirectory );
                m_pWindow->setCurrentIndex( static_cast<int>( Program.Window ) );
                auto iEncoding = m_pEncoding->findData( Program.OutputEncoding );

                if ( iEncoding < 0 && Program.OutputEncoding >= QStringConverter::Utf8 && Program.OutputEncoding <= QStringConverter::LastEncoding )
                {
                    m_pEncoding->addItem( QString::fromLatin1( QStringConverter::nameForEncoding( Program.OutputEncoding ) ), Program.OutputEncoding );
                    iEncoding = m_pEncoding->count() - 1;
                }

                m_pEncoding->setCurrentIndex( std::max( 0, iEncoding ) );

                if ( Program.Environment )
                {
                    QStringList Lines;
                    auto Names = Program.Environment->keys();
                    Names.sort();

                    for ( const auto &strName : Names )
                        Lines.append( strName + '=' + Program.Environment->value( strName ) );

                    m_pEnvironment->setPlainText( Lines.join( '\n' ) );
                }
            }

            std::optional<BuildProgram_t> SelectedProgram()
            {
                const auto Arguments = ParseArguments( m_pArguments->text() );

                if ( !Arguments )
                {
                    m_pError->setText( "Close the quoted argument before continuing." );

                    return {};
                }

                auto Program = NamedProgram( m_pExecutable->text(), *Arguments );
                Program.strWorkingDirectory = m_pProgramDirectory->text();
                Program.Window = static_cast<BuildWindowMode>( m_pWindow->currentIndex() );
                Program.OutputEncoding = static_cast<QStringConverter::Encoding>( m_pEncoding->currentData().toInt() );
                const auto Lines = m_pEnvironment->toPlainText().split( '\n' );

                for ( const auto &strLine : Lines )
                {
                    if ( strLine.trimmed().isEmpty() )
                        continue;

                    const auto iEquals = strLine.indexOf( '=' );
                    const auto strName = strLine.left( iEquals );

                    if ( iEquals <= 0 || !ValidEnvironmentName( strName ) )
                    {
                        m_pError->setText( "Enter one environment override as NAME=value on each line." );

                        return {};
                    }

                    if ( !Program.Environment )
                        Program.Environment.emplace();

                    Program.Environment->insert( strName, strLine.mid( iEquals + 1 ) );
                }

                return Program;
            }

            void Save()
            {
                auto Previous = m_Result;
                Previous.ParameterText.reset();
                m_Result.strName = m_pName->text().trimmed();
                m_Result.bEnabled = m_pEnabled->isChecked();
                const auto ActionValue = static_cast<Action>( m_pAction->currentIndex() );

                switch ( ActionValue )
                {
                case Action::Program:
                case Action::Launch:
                {
                    auto Program = SelectedProgram();

                    if ( !Program )
                    {
                        m_pError->show();

                        return;
                    }

                    if ( ActionValue == Action::Program )
                        m_Result.OperationValue = std::move( *Program );
                    else
                        m_Result.OperationValue = BuildLaunch_t{ std::move( *Program ) };

                    break;
                }
                case Action::Directory:
                    m_Result.OperationValue = BuildChangeDirectory_t{ m_pDirectory->text() };

                    break;
                case Action::Copy:
                    m_Result.OperationValue = BuildCopy_t{ m_pSource->text(), m_pDestination->text() };

                    break;
                case Action::Check:
                    m_Result.OperationValue = BuildCheck_t{ m_pCheck->text(), m_pRequired->isChecked() };

                    break;
                case Action::Rename:
                    m_Result.OperationValue = BuildRename_t{ m_pSource->text(), m_pDestination->text() };

                    break;
                case Action::Delete:
                    m_Result.OperationValue = BuildDelete_t{ m_pCheck->text() };

                    break;
                }

                const auto EnteredParameters = std::exchange( m_Result.ParameterText, std::nullopt );

                if ( m_Result.OperationValue.index() != Previous.OperationValue.index() || CommandName( m_Result ) != CommandName( Previous ) )
                    m_Result.bDefaultGameDirectory = false;

                if ( m_Result.OperationValue.index() == Previous.OperationValue.index() && ParameterText( m_Result ) == ParameterText( Previous ) )
                    m_Result.ParameterText = EnteredParameters;

                accept();
            }

            QLineEdit *m_pName = new QLineEdit;
            QCheckBox *m_pEnabled = new QCheckBox( "Enabled" );
            QComboBox *m_pAction = new QComboBox;
            QStackedWidget *m_pPages = new QStackedWidget;
            QLineEdit *m_pExecutable = new QLineEdit;
            QLineEdit *m_pArguments = new QLineEdit;
            QLineEdit *m_pProgramDirectory = new QLineEdit;
            QPlainTextEdit *m_pEnvironment = new QPlainTextEdit;
            QComboBox *m_pWindow = new QComboBox;
            QComboBox *m_pEncoding = new QComboBox;
            QLineEdit *m_pDirectory = new QLineEdit;
            QLineEdit *m_pSource = new QLineEdit;
            QLineEdit *m_pDestination = new QLineEdit;
            QLineEdit *m_pCheck = new QLineEdit;
            QCheckBox *m_pRequired = new QCheckBox( "Required" );
            QLabel *m_pError = new QLabel;
            BuildStep_t m_Result;
        };

        class CNormalPanel final : public QWidget
        {
        public:
            explicit CNormalPanel( const NormalCompileOptions_t &Options )
                : m_SavedArguments( Options.GameArguments )
            {
                auto *pLayout = new QVBoxLayout( this );
                pLayout->setContentsMargins( 0, 0, 0, 0 );
                setMinimumWidth( 280 );

                auto *pParameters = new QLabel( "&Additional game parameters:" );
                pParameters->setBuddy( m_pArguments );
                pLayout->addWidget( pParameters );
                pLayout->addWidget( m_pArguments );
                m_pArguments->setObjectName( "BuildNormalGameArguments" );
                m_pArguments->setText( FormatArguments( Options.GameArguments ) );
                m_pArguments->setToolTip( ARGUMENT_HINT );

                auto *pStages = new QGridLayout;
                const auto fnAddStage = [&]( QString strTitle, QString strName, int iRow, int iColumn, int iSelected,
                                             std::initializer_list<std::pair<QString, int>> Choices, QButtonGroup &Group )
                {
                    auto *pBox = new QGroupBox( strTitle );
                    pBox->setObjectName( strName );

                    auto *pButtons = new QVBoxLayout( pBox );

                    for ( const auto &[strLabel, iID] : Choices )
                    {
                        auto *pButton = new QRadioButton( strLabel );
                        pButtons->addWidget( pButton );
                        Group.addButton( pButton, iID );
                        pButton->setChecked( iID == iSelected );
                    }

                    pButtons->addStretch();
                    pStages->addWidget( pBox, iRow, iColumn );

                    return pBox;
                };

                fnAddStage( "Run &CSG", "BuildNormalCsg", 0, 0, int( Options.CSG ),
                            { { "No", int( CompileCSGMode::Skip ) }, { "Normal", int( CompileCSGMode::Full ) }, { "Entities only", int( CompileCSGMode::EntitiesOnly ) } }, m_CSG );
                auto *pBSPBox = fnAddStage( "Run &BSP", "BuildNormalBsp", 0, 1, Options.bBSP,
                                            { { "No", 0 }, { "Normal", 1 } }, m_BSP );
                fnAddStage( "Run &VIS", "BuildNormalVis", 1, 0, int( Options.VIS ),
                            { { "No", int( CompileVISMode::Skip ) }, { "Normal", int( CompileVISMode::Normal ) }, { "Fast", int( CompileVISMode::Fast ) } }, m_VIS );
                fnAddStage( "Run &RAD", "BuildNormalRad", 1, 1, int( Options.RAD ),
                            { { "No", int( CompileRADMode::Skip ) }, { "Normal", int( CompileRADMode::Normal ) }, { "Extra", int( CompileRADMode::Extra ) } }, m_RAD );
                pStages->setColumnStretch( 0, 1 );
                pStages->setColumnStretch( 1, 1 );
                pLayout->addLayout( pStages );
                m_pSkipGame->setObjectName( "BuildNormalSkipGame" );
                m_pSkipGame->setChecked( !Options.bLaunchGame );
                m_pVisible->setObjectName( "BuildNormalVisibleOnly" );
                m_pVisible->setChecked( Options.bVisibleOnly );
                pLayout->addWidget( m_pSkipGame );
                pLayout->addWidget( m_pVisible );
                connect( m_CSG.button( int( CompileCSGMode::EntitiesOnly ) ), &QAbstractButton::toggled, pBSPBox, &QWidget::setDisabled );
                connect( m_pSkipGame, &QCheckBox::toggled, m_pArguments, &QWidget::setDisabled );
                connect( m_pSkipGame, &QCheckBox::toggled, pParameters, &QWidget::setDisabled );
                pBSPBox->setEnabled( Options.CSG != CompileCSGMode::EntitiesOnly );
                m_pArguments->setEnabled( Options.bLaunchGame );
                pParameters->setEnabled( Options.bLaunchGame );
            }

            std::optional<NormalCompileOptions_t> Options( bool bActive ) const
            {
                const auto Arguments = ParseArguments( m_pArguments->text() );

                if ( !Arguments && bActive && !m_pSkipGame->isChecked() )
                    return {};

                return NormalCompileOptions_t{ static_cast<CompileCSGMode>( m_CSG.checkedId() ), m_BSP.checkedId() == 1,
                                               static_cast<CompileVISMode>( m_VIS.checkedId() ), static_cast<CompileRADMode>( m_RAD.checkedId() ),
                                               m_pVisible->isChecked(), !m_pSkipGame->isChecked(), Arguments.value_or( m_SavedArguments ) };
            }

        private:
            QStringList m_SavedArguments;
            QButtonGroup m_CSG;
            QButtonGroup m_BSP;
            QButtonGroup m_VIS;
            QButtonGroup m_RAD;
            QCheckBox *m_pVisible = new QCheckBox( "&Save visible objects only" );
            QCheckBox *m_pSkipGame = new QCheckBox( "&Don't run the game" );
            QLineEdit *m_pArguments = new QLineEdit;
        };

        QPushButton *NamedButton( const QString &strText, const QString &strName )
        {
            auto *pButton = new QPushButton( strText );
            pButton->setObjectName( strName );
            pButton->setAutoDefault( false );

            return pButton;
        }

        class CConfigurationDialog final : public QDialog
        {
        public:
            CConfigurationDialog( QWidget &Parent, QList<CompileSequence_t> &Sequences, int iSelected )
                : QDialog( &Parent ), m_Sequences( Sequences )
            {
                setObjectName( "BuildConfigurationDialog" );
                setWindowTitle( "Run Map Configurations" );
                auto *pLayout = new CDialogUnitLayout( *this, { 181, 114 } );
                m_pList->setObjectName( "BuildConfigurationList" );
                auto *pAdd = NamedButton( "&New", "BuildAddSequence" );
                auto *pClose = NamedButton( "&Close", "BuildCloseConfigurations" );
                pLayout->Place( m_pList, { 7, 7, 108, 100 }, { 0, 1, 0, 1 } );
                pLayout->Place( pAdd, { 124, 7, 50, 14 }, { 1, 1 } );
                pLayout->Place( m_pRemove, { 124, 24, 50, 14 }, { 1, 1 } );
                pLayout->Place( m_pRename, { 124, 42, 50, 14 }, { 1, 1 } );
                pLayout->Place( m_pCopy, { 124, 60, 50, 14 }, { 1, 1 } );
                pLayout->Place( pClose, { 124, 93, 50, 14 }, { 1, 1, 1, 1 } );

                for ( const auto &Sequence : m_Sequences )
                    m_pList->addItem( Sequence.strName );

                connect( m_pList, &QListWidget::currentRowChanged, this, [this]( int iRow )
                         {
                             for ( auto *pControl : { m_pRemove, m_pRename, m_pCopy } )
                                 pControl->setEnabled( iRow >= 0 );
                         } );
                connect( pAdd, &QPushButton::clicked, this, [this]
                         {
                             EditName( NameAction::New );
                         } );
                connect( m_pRename, &QPushButton::clicked, this, [this]
                         {
                             EditName( NameAction::Rename );
                         } );
                connect( m_pCopy, &QPushButton::clicked, this, [this]
                         {
                             EditName( NameAction::Copy );
                         } );
                connect( m_pRemove, &QPushButton::clicked, this, [this]
                         {
                             const int iRow = m_pList->currentRow();

                             if ( iRow >= 0 )
                             {
                                 m_Sequences.removeAt( iRow );
                                 delete m_pList->takeItem( iRow );
                             }
                         } );
                connect( pClose, &QPushButton::clicked, this, &QDialog::accept );
                pClose->setDefault( true );
                m_pList->setCurrentRow( iSelected );

                for ( auto *pControl : { m_pRemove, m_pRename, m_pCopy } )
                    pControl->setEnabled( iSelected >= 0 );

                ApplyDialogStyle( *this );
                resize( pLayout->sizeHint() );
            }

            int Selected() const
            {
                return m_pList->currentRow();
            }

        private:
            enum class NameAction
            {
                New,
                Rename,
                Copy
            };

            void EditName( NameAction ActionValue )
            {
                const int iRow = Selected();

                if ( iRow < 0 && ActionValue != NameAction::New )
                    return;

                QString strTitle = "New Configuration";
                QString strInitial;

                if ( ActionValue == NameAction::Rename )
                {
                    strTitle = "Rename Configuration";
                    strInitial = m_Sequences[iRow].strName;
                }
                else if ( ActionValue == NameAction::Copy )
                {
                    strTitle = "Copy Configuration";
                    strInitial = tr( "Copy of %1" ).arg( m_Sequences[iRow].strName );
                }

                bool bConfirmed{};
                const auto strName = QInputDialog::getText( this, strTitle, "Configuration name:", QLineEdit::Normal, strInitial, &bConfirmed ).trimmed();

                if ( !bConfirmed || strName.isEmpty() )
                    return;

                for ( qsizetype iLoopIndex = 0; iLoopIndex < m_Sequences.size(); ++iLoopIndex )
                {
                    if ( ( ActionValue != NameAction::Rename || iLoopIndex != iRow ) && m_Sequences[iLoopIndex].strName.compare( strName, Qt::CaseInsensitive ) == 0 )
                    {
                        QMessageBox::information( this, strTitle, "A configuration already has that name." );

                        return;
                    }
                }

                if ( ActionValue == NameAction::Rename )
                {
                    m_Sequences[iRow].strName = strName;
                    m_pList->item( iRow )->setText( strName );
                }
                else
                {
                    auto Sequence = ActionValue == NameAction::Copy ? m_Sequences[iRow] : CompileSequence_t{};
                    Sequence.strName = strName;
                    m_Sequences.append( std::move( Sequence ) );
                    m_pList->addItem( strName );
                    m_pList->setCurrentRow( m_pList->count() - 1 );
                }
            }

            QList<CompileSequence_t> &m_Sequences;
            QListWidget *m_pList = new QListWidget;
            QPushButton *m_pRemove = NamedButton( "&Remove", "BuildRemoveSequence" );
            QPushButton *m_pRename = NamedButton( "R&ename", "BuildRenameSequence" );
            QPushButton *m_pCopy = NamedButton( "&Copy", "BuildCopySequence" );
        };

        class CExpertPanel final : public QWidget
        {
        public:
            CExpertPanel( QList<CompileSequence_t> Sequences, qsizetype iSelected )
                : m_Sequences( std::move( Sequences ) )
            {
                auto *pLayout = new CDialogUnitLayout( *this, { 360, 161 } );
                auto *pEdit = NamedButton( "&Edit", "BuildEditConfigurations" );
                m_pSequencesBox->setObjectName( "BuildSequences" );
                m_pSequencesBox->setSizeAdjustPolicy( QComboBox::AdjustToMinimumContentsLengthWithIcon );

                auto *pConfigurations = new QLabel( "&Configurations:" );
                pConfigurations->setBuddy( m_pSequencesBox );
                m_pSteps->setObjectName( "BuildSteps" );
                m_pSteps->setHorizontalScrollMode( QAbstractItemView::ScrollPerPixel );

                auto *pCommands = new QLabel( "Compile/run co&mmands:" );
                pCommands->setBuddy( m_pSteps );
                m_pVisible->setObjectName( "BuildExpertVisibleOnly" );
                pLayout->Place( pConfigurations, { 7, 7, 129, 8 } );
                pLayout->Place( m_pSequencesBox, { 7, 16, 129, 14 }, { 0, 0.5 } );
                pLayout->Place( pEdit, { 141, 16, 50, 14 }, { 0.5, 0.5 } );
                pLayout->Place( pCommands, { 7, 31, 129, 8 } );
                pLayout->Place( m_pSteps, { 7, 40, 129, 102 }, { 0, 0.5, 0, 1 } );
                pLayout->Place( m_pAdd, { 141, 41, 50, 14 }, { 0.5, 0.5 } );
                pLayout->Place( m_pRemove, { 141, 59, 50, 14 }, { 0.5, 0.5 } );
                pLayout->Place( m_pEarlier, { 141, 82, 50, 14 }, { 0.5, 0.5 } );
                pLayout->Place( m_pLater, { 141, 101, 50, 14 }, { 0.5, 0.5 } );
                pLayout->Place( m_pToggle, { 141, 122, 50, 14 }, { 0.5, 0.5 } );
                pLayout->Place( m_pVisible, { 7, 151, 109, 10 }, { 0, 0, 1, 1 } );
                pLayout->Place( m_pProperties, { 199, 13, 153, 146 }, { 0.5, 1, 0, 1 } );
                BuildProperties();
                BuildMenus();

                connect( m_pSequencesBox, &QComboBox::currentIndexChanged, this, [this]
                         {
                             ReloadSteps();
                         } );
                connect( pEdit, &QPushButton::clicked, this, [this]
                         {
                             CConfigurationDialog Dialog( *this, m_Sequences, m_pSequencesBox->currentIndex() );
                             Dialog.exec();
                             ReloadSequences( Dialog.Selected() );
                         } );
                connect( m_pVisible, &QCheckBox::toggled, this, [this]( bool bVisible )
                         {
                             if ( auto *pSequence = CurrentSequence() )
                                 pSequence->bVisibleOnly = bVisible;
                         } );
                connect( m_pSteps, &QListWidget::currentRowChanged, this, [this]
                         {
                             ShowStep();
                         } );
                connect( m_pSteps, &QListWidget::itemChanged, this, [this]( QListWidgetItem *pItem )
                         {
                             if ( auto *pSequence = CurrentSequence() )
                                 pSequence->Steps[m_pSteps->row( pItem )].bEnabled = pItem->checkState() == Qt::Checked;

                             UpdateToggle();
                         } );
                connect( m_pToggle, &QPushButton::clicked, this, [this]
                         {
                             auto *pSequence = CurrentSequence();

                             if ( !pSequence )
                                 return;

                             const bool bEnable = !std::ranges::all_of( pSequence->Steps, &BuildStep_t::bEnabled );

                             for ( auto &StepValue : pSequence->Steps )
                                 StepValue.bEnabled = bEnable;

                             ReloadSteps( m_pSteps->currentRow() );
                         } );
                connect( m_pAdd, &QPushButton::clicked, this, [this]
                         {
                             if ( auto *pSequence = CurrentSequence() )
                             {
                                 BuildStep_t StepValue;
                                 StepValue.bLongFilenames = false;
                                 StepValue.UseProcessWindow = true;
                                 pSequence->Steps.append( std::move( StepValue ) );
                                 ReloadSteps( m_pSteps->count() );
                                 m_pCommand->setFocus();
                             }
                         } );
                connect( m_pRemove, &QPushButton::clicked, this, [this]
                         {
                             const int iRow = m_pSteps->currentRow();

                             if ( auto *pSequence = CurrentSequence(); pSequence && iRow >= 0 )
                             {
                                 pSequence->Steps.removeAt( iRow );
                                 ReloadSteps( iRow );
                             }
                         } );
                connect( m_pEarlier, &QPushButton::clicked, this, [this]
                         {
                             MoveStep( -1 );
                         } );
                connect( m_pLater, &QPushButton::clicked, this, [this]
                         {
                             MoveStep( 1 );
                         } );

                m_pSteps->setContextMenuPolicy( Qt::ActionsContextMenu );
                m_pAdvanced = m_pSteps->addAction( "Additional command settings..." );
                m_pAdvanced->setObjectName( "BuildAdditionalSettings" );
                connect( m_pAdvanced, &QAction::triggered, this, [this]
                         {
                             if ( auto *pStep = CurrentStep() )
                             {
                                 CStepDialog Dialog( *this, *pStep );

                                 if ( Dialog.exec() == QDialog::Accepted )
                                 {
                                     *pStep = Dialog.GetResult();
                                     ReloadSteps( m_pSteps->currentRow() );
                                 }
                             }
                         } );

                ReloadSequences( iSelected < 0 && !m_Sequences.isEmpty() ? 0 : iSelected );
            }

            const QList<CompileSequence_t> &Sequences() const
            {
                return m_Sequences;
            }

            qsizetype Selected() const
            {
                return m_pSequencesBox->currentIndex();
            }

        private:
            void BuildProperties()
            {
                m_pProperties->setObjectName( "BuildCommandProperties" );
                auto *pLayout = new CDialogUnitLayout( *m_pProperties, { 153, 146 } );

                auto *pCommandLabel = new QLabel( "&Command:" );
                pCommandLabel->setBuddy( m_pCommand );

                auto *pParameterLabel = new QLabel( "&Parameters:" );
                pParameterLabel->setBuddy( m_pParameters );
                m_pCommand->setObjectName( "BuildStepExecutable" );
                m_pParameters->setObjectName( "BuildStepParameters" );
                m_pParameters->setTabChangesFocus( true );
                m_pParameters->setToolTip( ARGUMENT_HINT );

                m_pLongNames->setObjectName( "BuildLongFilenames" );
                m_pEnsureFile->setObjectName( "BuildEnsureFile" );
                m_pEnsureFile->setAccessibleName( "Ensure file post-exists:" );
                m_pPostFile->setObjectName( "BuildPostFile" );
                m_pProcessWindow->setObjectName( "BuildUseProcessWindow" );
                pLayout->Place( pCommandLabel, { 7, 10, 104, 8 } );
                pLayout->Place( m_pCommand, { 7, 19, 104, 14 }, { 0, 1 } );
                pLayout->Place( m_pCmds, { 115, 19, 32, 14 }, { 1, 1 } );
                pLayout->Place( pParameterLabel, { 8, 39, 104, 8 } );
                pLayout->Place( m_pParameters, { 7, 48, 104, 39 }, { 0, 1, 0, 1 } );
                pLayout->Place( m_pParms, { 115, 48, 32, 14 }, { 1, 1 } );
                pLayout->Place( m_pLongNames, { 7, 93, 78, 10 }, { 0, 0, 1, 1 } );
                pLayout->Place( m_pEnsureFile, { 7, 104, 51, 20 }, { 0, 0, 1, 1 } );
                pLayout->Place( m_pPostFile, { 59, 106, 88, 14 }, { 0, 1, 1, 1 } );
                pLayout->Place( m_pProcessWindow, { 7, 128, 82, 10 }, { 0, 0, 1, 1 } );

                connect( m_pCommand, &QLineEdit::textChanged, this, [this]( const QString &strText )
                         {
                             EditCommand( strText );
                         } );
                connect( m_pParameters, &QPlainTextEdit::textChanged, this, [this]
                         {
                             if ( auto *pStep = EditingStep() )
                             {
                                 pStep->ParameterText = m_pParameters->toPlainText();
                                 ReadParameters( *pStep );
                                 UpdateRow( *pStep );
                             }
                         } );
                connect( m_pLongNames, &QCheckBox::toggled, this, [this]( bool bEnabled )
                         {
                             if ( auto *pStep = EditingStep() )
                                 pStep->bLongFilenames = bEnabled;
                         } );
                connect( m_pEnsureFile, &QCheckBox::toggled, this, [this]( bool bEnabled )
                         {
                             if ( auto *pStep = EditingStep() )
                                 pStep->bEnsureFile = bEnabled;

                             m_pPostFile->setEnabled( bEnabled );
                         } );
                connect( m_pPostFile, &QLineEdit::textChanged, this, [this]( const QString &strText )
                         {
                             if ( auto *pStep = EditingStep() )
                                 pStep->strPostFile = strText;
                         } );
                connect( m_pProcessWindow, &QCheckBox::toggled, this, [this]( bool bEnabled )
                         {
                             if ( auto *pStep = EditingStep() )
                                 pStep->UseProcessWindow = bEnabled;
                         } );
            }

            void BuildMenus()
            {
                auto *pCommands = new QMenu( m_pCmds );
                pCommands->setObjectName( "BuildCommandsMenu" );
                pCommands->addAction( "Executable", this, [this]
                                      {
                                          const auto strPath = QFileDialog::getOpenFileName( this, "Choose executable" );

                                          if ( !strPath.isEmpty() )
                                              ChooseCommand( QDir::toNativeSeparators( strPath ) );
                                      } );

                const auto fnAddCommand = [&]( const QString &strLabel, const QString &strValue )
                {
                    pCommands->addAction( strLabel, this, [this, strValue]
                                          {
                                              ChooseCommand( strValue );
                                          } );
                };

                for ( const auto *pszLabel : { "Change Directory", "Copy File", "Delete File", "Rename File" } )
                    fnAddCommand( pszLabel, pszLabel );

                pCommands->addSeparator();
                fnAddCommand( "CSG program", "$csg_exe" );
                fnAddCommand( "BSP program", "$bsp_exe" );
                fnAddCommand( "VIS program", "$vis_exe" );
                fnAddCommand( "LIGHT program", "$light_exe" );
                fnAddCommand( "Game program", "$game_exe" );
                connect( m_pCmds, &QPushButton::clicked, this, [this, pCommands]
                         {
                             pCommands->popup( m_pCmds->mapToGlobal( QPoint( 0, m_pCmds->height() ) ) );
                         } );

                auto *pParameters = new QMenu( m_pParms );
                pParameters->setObjectName( "BuildParametersMenu" );
                const auto fnAddParameter = [&]( const QString &strLabel, const QString &strValue )
                {
                    pParameters->addAction( strLabel, this, [this, strValue]
                                            {
                                                m_pParameters->insertPlainText( strValue );
                                                m_pParameters->setFocus();
                                            } );
                };

                fnAddParameter( "Map Filename (no extension)", "$file" );
                fnAddParameter( "Map Filename (with extension)", "$file.$ext" );
                fnAddParameter( "Map Path (no filename)", "$path" );
                pParameters->addSeparator();
                fnAddParameter( "Game Executable Directory", "$exedir" );
                fnAddParameter( "BSP Directory", "$bspdir" );
                fnAddParameter( "Game Directory", "$gamedir" );
                fnAddParameter( "Mod Directory", "$moddir" );
                connect( m_pParms, &QPushButton::clicked, this, [this, pParameters]
                         {
                             pParameters->popup( m_pParms->mapToGlobal( QPoint( 0, m_pParms->height() ) ) );
                         } );
            }

            CompileSequence_t *CurrentSequence()
            {
                const int iRow = m_pSequencesBox->currentIndex();

                return iRow >= 0 && iRow < m_Sequences.size() ? &m_Sequences[iRow] : nullptr;
            }

            BuildStep_t *CurrentStep()
            {
                auto *pSequence = CurrentSequence();
                const int iRow = m_pSteps->currentRow();

                return pSequence && iRow >= 0 && iRow < pSequence->Steps.size() ? &pSequence->Steps[iRow] : nullptr;
            }

            BuildStep_t *EditingStep()
            {
                return m_bLoading ? nullptr : CurrentStep();
            }

            void ReloadSequences( qsizetype iSelectedIndex )
            {
                const QSignalBlocker Block( m_pSequencesBox );
                m_pSequencesBox->clear();

                for ( const auto &Sequence : m_Sequences )
                    m_pSequencesBox->addItem( Sequence.strName );

                m_pSequencesBox->setCurrentIndex( static_cast<int>( iSelectedIndex ) );
                ReloadSteps();
            }

            void UpdateToggle()
            {
                const auto *pSequence = CurrentSequence();
                m_pToggle->setEnabled( pSequence && !pSequence->Steps.isEmpty() );
                const bool bAll = m_pToggle->isEnabled() && std::ranges::all_of( pSequence->Steps, &BuildStep_t::bEnabled );
                m_pToggle->setText( bAll ? tr( "Deselect All" ) : tr( "Select All" ) );
            }

            void ReloadSteps( int iSelectedRow = 0 )
            {
                const QSignalBlocker StepBlock( m_pSteps );
                const QSignalBlocker VisibleBlock( m_pVisible );
                m_pSteps->clear();
                auto *pSequence = CurrentSequence();
                m_pVisible->setChecked( pSequence && pSequence->bVisibleOnly );
                m_pVisible->setEnabled( pSequence != nullptr );
                m_pAdd->setEnabled( pSequence != nullptr );

                if ( pSequence )
                {
                    for ( const auto &StepValue : pSequence->Steps )
                    {
                        auto *pItem = new QListWidgetItem( RowText( StepValue ), m_pSteps );
                        pItem->setToolTip( StepValue.strName );
                        pItem->setCheckState( StepValue.bEnabled ? Qt::Checked : Qt::Unchecked );
                    }

                    m_pSteps->setCurrentRow( std::min( iSelectedRow, m_pSteps->count() - 1 ) );
                }

                UpdateToggle();
                ShowStep();
            }

            void ShowStep()
            {
                const QScopedValueRollback Guard( m_bLoading, true );
                const auto *pStep = CurrentStep();
                const int iRow = m_pSteps->currentRow();
                m_pProperties->setEnabled( pStep != nullptr );
                m_pRemove->setEnabled( pStep != nullptr );
                m_pEarlier->setEnabled( iRow > 0 );
                m_pLater->setEnabled( iRow >= 0 && iRow + 1 < m_pSteps->count() );
                m_pAdvanced->setEnabled( pStep != nullptr );
                m_pCommand->setText( pStep ? CommandName( *pStep ) : QString{} );
                m_pParameters->setPlainText( pStep ? ParameterText( *pStep ) : QString{} );
                m_pLongNames->setChecked( pStep && pStep->bLongFilenames );
                m_pEnsureFile->setChecked( pStep && pStep->bEnsureFile );
                m_pPostFile->setEnabled( pStep && pStep->bEnsureFile );
                m_pPostFile->setText( pStep ? pStep->strPostFile : QString{} );
                m_pProcessWindow->setChecked( pStep && pStep->UsesProcessWindow() );
            }

            static QString RowText( const BuildStep_t &StepValue )
            {
                auto strCommand = CommandName( StepValue );
                const auto strParameters = ParameterText( StepValue ).simplified();

                if ( !strParameters.isEmpty() )
                    strCommand += ' ' + strParameters;

                return strCommand;
            }

            void UpdateRow( const BuildStep_t &StepValue )
            {
                const QSignalBlocker Block( m_pSteps );
                m_pSteps->currentItem()->setText( RowText( StepValue ) );
            }

            void ChooseCommand( const QString &strText )
            {
                const QSignalBlocker Block( m_pCommand );
                m_pCommand->setText( strText );
                EditCommand( strText );
            }

            void EditCommand( const QString &strText )
            {
                auto *pStep = EditingStep();

                if ( !pStep )
                    return;

                const auto strParameters = ParameterText( *pStep );
                const auto KindValue = static_cast<Action>( ActionNames().indexOf( strText.trimmed() ) );

                switch ( KindValue )
                {
                case Action::Directory:
                    pStep->OperationValue = BuildChangeDirectory_t{};

                    break;
                case Action::Copy:
                    pStep->OperationValue = BuildCopy_t{};

                    break;
                case Action::Rename:
                    pStep->OperationValue = BuildRename_t{};

                    break;
                case Action::Delete:
                    pStep->OperationValue = BuildDelete_t{};

                    break;
                case Action::Check:
                    if ( !std::holds_alternative<BuildCheck_t>( pStep->OperationValue ) )
                        pStep->OperationValue = BuildCheck_t{};

                    break;
                default:
                    SetExecutable( *pStep, strText );
                }

                if ( !ProgramIn( *pStep ) )
                    pStep->bDefaultGameDirectory = false;

                pStep->ParameterText = strParameters;
                ReadParameters( *pStep );
                UpdateRow( *pStep );
            }

            void MoveStep( int iOffset )
            {
                auto *pSequence = CurrentSequence();
                const int iRow = m_pSteps->currentRow();

                if ( !pSequence || iRow < 0 || iRow + iOffset < 0 || iRow + iOffset >= m_pSteps->count() )
                    return;

                pSequence->Steps.swapItemsAt( iRow, iRow + iOffset );
                ReloadSteps( iRow + iOffset );
            }

            QList<CompileSequence_t> m_Sequences;
            bool m_bLoading{};
            QComboBox *m_pSequencesBox = new QComboBox;
            QListWidget *m_pSteps = new QListWidget;
            QAction *m_pAdvanced{};
            QPushButton *m_pAdd = NamedButton( "&New", "BuildAddStep" );
            QPushButton *m_pRemove = NamedButton( "&Remove", "BuildRemoveStep" );
            QPushButton *m_pEarlier = NamedButton( "Move &Up", "BuildMoveStepUp" );
            QPushButton *m_pLater = NamedButton( "Move &Down", "BuildMoveStepDown" );
            QPushButton *m_pToggle = NamedButton( "Select All", "BuildToggleSteps" );
            QCheckBox *m_pVisible = new QCheckBox( "Run with &visible objects only" );
            QGroupBox *m_pProperties = new QGroupBox( "Command Properties" );
            QLineEdit *m_pCommand = new QLineEdit;
            QPushButton *m_pCmds = NamedButton( "Cmds", "BuildCommandPicker" );
            QPlainTextEdit *m_pParameters = new QPlainTextEdit;
            QPushButton *m_pParms = NamedButton( "Parms", "BuildParameterPicker" );
            QCheckBox *m_pLongNames = new QCheckBox( "Use &Long filenames" );
            QCheckBox *m_pEnsureFile = new QCheckBox( "&Ensure file\npost-exists:" );
            QLineEdit *m_pPostFile = new QLineEdit;
            QCheckBox *m_pProcessWindow = new QCheckBox( "Use &Process window" );
        };
    }

    CompileOptions_t LoadCompileOptions( QSettings &Settings, const QString &strProfileID )
    {
        CompileOptions_t Options;
        const auto Values = Settings.value( SETTINGS_KEY ).toMap().value( strProfileID ).toMap();
        const auto Normal = Values.value( "normal" ).toMap();
        Options.Mode = SavedEnum( Values.value( "mode" ), CompileMode::Expert );
        Options.Normal.CSG = SavedEnum( Normal.value( "csg" ), CompileCSGMode::Skip );
        Options.Normal.bBSP = Normal.value( "bsp", true ).toBool();
        Options.Normal.VIS = SavedEnum( Normal.value( "vis" ), CompileVISMode::Skip );
        Options.Normal.RAD = SavedEnum( Normal.value( "rad" ), CompileRADMode::Skip );
        Options.Normal.bVisibleOnly = Normal.value( "visibleOnly" ).toBool();
        Options.Normal.bLaunchGame = Normal.value( "launchGame", true ).toBool();
        Options.Normal.GameArguments = Normal.value( "gameArguments" ).toStringList();

        for ( const auto &Value : Values.value( "sequences" ).toList() )
        {
            const auto Saved = Value.toMap();
            CompileSequence_t Sequence{ Saved.value( "name" ).toString(), Saved.value( "visibleOnly" ).toBool(), {} };

            for ( const auto &StepValue : Saved.value( "steps" ).toList() )
            {
                const auto Fields = StepValue.toMap();
                auto Command = LoadStep( Fields );

                if ( !Fields.contains( "longFilenames" ) && Command.strName == "Launch game" &&
                     ( Sequence.strName == "Default" || Sequence.strName == "Fast" || Sequence.strName == "Final" ) )
                {
                    if ( auto *pLaunch = std::get_if<BuildLaunch_t>( &Command.OperationValue ); pLaunch &&
                                                                                                pLaunch->Program.strExecutable == "${game_exe}" && pLaunch->Program.strWorkingDirectory == "${game_dir}" &&
                                                                                                pLaunch->Program.Arguments == QStringList{ "${game_args}", "+map", "${map_name}" } )
                    {
                        pLaunch->Program.strWorkingDirectory.clear();
                        Command.bDefaultGameDirectory = true;
                    }
                }

                Sequence.Steps.append( std::move( Command ) );
            }

            Options.Sequences.append( std::move( Sequence ) );
        }

        if ( !Values.value( "standardSequencesInstalled" ).toBool() )
        {
            for ( auto Preset : StandardSequences() )
            {
                if ( std::ranges::none_of( Options.Sequences, [&]( const CompileSequence_t &Existing )
                                           {
                                               return Existing.strName.compare( Preset.strName, Qt::CaseInsensitive ) == 0;
                                           } ) )
                    Options.Sequences.append( std::move( Preset ) );
            }
        }

        const auto iSelected = Values.value( "selectedSequence", -1 ).toLongLong();

        if ( iSelected >= 0 && iSelected < Options.Sequences.size() )
            Options.iSelectedSequence = static_cast<qsizetype>( iSelected );
        else if ( !Options.Sequences.isEmpty() )
            Options.iSelectedSequence = 0;

        return Options;
    }

    void SaveCompileOptions( QSettings &Settings, const QString &strProfileID, const CompileOptions_t &Options )
    {
        const auto &Normal = Options.Normal;
        const QVariantMap NormalValues{ { "csg", static_cast<int>( Normal.CSG ) }, { "bsp", Normal.bBSP }, { "vis", static_cast<int>( Normal.VIS ) }, { "rad", static_cast<int>( Normal.RAD ) }, { "visibleOnly", Normal.bVisibleOnly }, { "launchGame", Normal.bLaunchGame }, { "gameArguments", Normal.GameArguments } };
        QVariantList Sequences;

        for ( const auto &Sequence : Options.Sequences )
        {
            QVariantList Steps;

            for ( const auto &StepValue : Sequence.Steps )
                Steps.append( SaveStep( StepValue ) );

            Sequences.append( QVariantMap{ { "name", Sequence.strName }, { "visibleOnly", Sequence.bVisibleOnly }, { "steps", Steps } } );
        }

        auto Profiles = Settings.value( SETTINGS_KEY ).toMap();
        Profiles.insert( strProfileID, QVariantMap{ { "mode", static_cast<int>( Options.Mode ) }, { "normal", NormalValues }, { "standardSequencesInstalled", true }, { "sequences", Sequences }, { "selectedSequence", static_cast<qlonglong>( Options.iSelectedSequence ) } } );
        Settings.setValue( SETTINGS_KEY, Profiles );
    }

    RADBuildSettings_t RADBuildSettings( const GameProfile_t &Profile, const CompileOptions_t &Options, const QString &strSourcePath )
    {
        RADBuildSettings_t ResultValue;

        if ( Options.Mode != CompileMode::Expert || !SelectedSequence( Options ) )
        {
            if ( Options.Normal.RAD == CompileRADMode::Extra )
                ResultValue.Arguments << "-extra";

            return ResultValue;
        }

        const QFileInfo Map( strSourcePath.isEmpty() ? QDir( Profile.ResourceRoots().value( 0 ) ).filePath( "untitled.map" ) : strSourcePath );
        const auto Root = Map.absoluteDir();
        const auto strBase = Map.completeBaseName();
        const auto strBSP = strBase + ".bsp";
        const CompilePaths_t Paths{ Root.absolutePath(), Root.filePath( strBase + ".map" ), Root.filePath( strBSP ),
                                    Profile.CompiledMapPath( strSourcePath, strBSP ) };
        const auto Plan = MakeCompilePlan( Profile, Options, Paths );

        if ( !Plan.Plan || Profile.strRAD.isEmpty() )
            return ResultValue;

        QDir Working( Plan.Plan->strWorkingDirectory );
        const QFileInfo LightCompiler( Profile.ResourcePath( Profile.strRAD ) );
        const QMap<QString, int> Parameters{ { "-lights", 1 }, { "-bounce", 1 }, { "-chop", 1 }, { "-maxchop", 1 }, { "-texchop", 1 }, { "-ambient", 3 }, { "-gamma", 1 }, { "-scale", 1 }, { "-direct", 1 }, { "-dscale", 1 }, { "-smooth", 1 }, { "-texreflectgamma", 1 }, { "-texreflectscale", 1 }, { "-minlight", 1 }, { "-dlight", 1 }, { "-lightskip", 1 }, { "-sky", 1 }, { "-limiter", 1 }, { "-threads", 1 }, { "-extra", 0 }, { "-notexscale", 0 }, { "-circus", 0 }, { "-nolerp", 0 }, { "-noskyfix", 0 }, { "-pre25", 0 }, { "-fast", 0 }, { "-blur", 1 }, { "-nopaque", 0 }, { "-fade", 1 }, { "-falloff", 1 }, { "-smooth2", 1 }, { "-coring", 1 }, { "-texlightgap", 1 }, { "-nospread", 0 }, { "-pcf", 1 }, { "-blurclamp", 1 }, { "-ao", 0 }, { "-aoall", 0 }, { "-aoscale", 1 }, { "-aogain", 1 }, { "-aolevel", 1 }, { "-aominweight", 1 }, { "-aoopacity", 1 }, { "-aocolor", 3 }, { "-colourgamma", 3 }, { "-colourscale", 3 }, { "-colourjitter", 3 }, { "-jitter", 3 }, { "-softsky", 1 }, { "-skylevel", 1 }, { "-depth", 1 }, { "-blockopaque", 1 }, { "-notextures", 0 }, { "-customshadowwithbounce", 0 }, { "-rgbtransfers", 0 }, { "-compress", 1 }, { "-rgbcompress", 1 }, { "-noemitterrange", 0 }, { "-nobleedfix", 0 }, { "-nostudioshadow", 0 }, { "-nostudiolightspot", 0 }, { "-vismatrix", 1 }, { "-noallocblockcheck", 0 }, { "-texdata", 1 }, { "-lightdata", 1 }, { "-incremental", 0 }, { "-gpu", 0 }, { "-gpuauto", 0 }, { "-gpu-gather", 0 }, { "-gpu-transfers", 0 }, { "-gpuadapter", 1 }, { "-nogpu-gather", 0 }, { "-nogpu-transfers", 0 }, { "-nolog", 0 }, { "-estimate", 0 }, { "-noinfo", 0 }, { "-profile", 0 }, { "-chart", 0 }, { "-verbose", 0 } };

        for ( qsizetype iStepIndex = 0; iStepIndex < Plan.Plan->Steps.size(); ++iStepIndex )
        {
            const auto &StepValue = Plan.Plan->Steps[iStepIndex];

            if ( !StepValue.bEnabled )
                continue;

            if ( const auto *pCd = std::get_if<BuildChangeDirectory_t>( &StepValue.OperationValue ) )
            {
                Working = QDir( Working.absoluteFilePath( pCd->strPath ) );

                continue;
            }

            const auto *pCommand = std::get_if<BuildProgram_t>( &StepValue.OperationValue );

            if ( !pCommand || QFileInfo( Working.absoluteFilePath( pCommand->strExecutable ) ) != LightCompiler )
                continue;

            ResultValue.DefinitionFiles.clear();
            ResultValue.Arguments.clear();
            ResultValue.UnsupportedArguments.clear();
            const auto Directory = pCommand->strWorkingDirectory.isEmpty() ? Working : QDir( Working.absoluteFilePath( pCommand->strWorkingDirectory ) );

            for ( qsizetype iLoopIndex = 0; iLoopIndex < pCommand->Arguments.size(); ++iLoopIndex )
            {
                const auto strArg = pCommand->Arguments[iLoopIndex].toLower();
                const auto Setting = Parameters.constFind( strArg );

                if ( Setting == Parameters.cend() || iLoopIndex + Setting.value() >= pCommand->Arguments.size() )
                {
                    const auto Input = QFileInfo( pCommand->Arguments[iLoopIndex] );

                    if ( strArg.startsWith( '-' ) || Input.completeBaseName().compare( strBase, Qt::CaseInsensitive ) != 0 )
                        ResultValue.UnsupportedArguments << pCommand->Arguments[iLoopIndex];

                    continue;
                }

                if ( strArg == "-lights" )
                {
                    const auto strSource = Directory.absoluteFilePath( pCommand->Arguments[iLoopIndex + 1] );

                    if ( Profile.UsesValveRAD() )
                        ResultValue.DefinitionFiles.clear();

                    ResultValue.DefinitionFiles << strSource;
                    ResultValue.InputFallbacks.append( { iStepIndex, iLoopIndex + 1, strSource } );
                }
                else
                {
                    ResultValue.Arguments << strArg << pCommand->Arguments.mid( iLoopIndex + 1, Setting.value() );
                }

                iLoopIndex += Setting.value();
            }
        }

        return ResultValue;
    }

    bool CompileVisibleOnly( const CompileOptions_t &Options )
    {
        if ( Options.Mode == CompileMode::Normal )
            return Options.Normal.bVisibleOnly;

        const auto *pSequence = SelectedSequence( Options );

        return pSequence && pSequence->bVisibleOnly;
    }

    CompilePlanResult_t MakeCompilePlan( const GameProfile_t &Profile, const CompileOptions_t &Options, const CompilePaths_t &Paths,
                                         QProcessEnvironment Environment )
    {
        if ( !AbsolutePath( Paths.strWorkingDirectory ) || !AbsolutePath( Paths.strMapPath ) )
            return { {}, "The build needs an absolute staging directory and MAP path." };

        if ( Environment.inheritsFromParent() )
            Environment = QProcessEnvironment::systemEnvironment();

        if ( Options.Mode == CompileMode::Normal )
            return NormalPlan( Profile, Options.Normal, Paths, std::move( Environment ) );

        if ( const auto *pSequence = SelectedSequence( Options ) )
            return ExpertPlan( Profile, *pSequence, Options.Normal, Paths, std::move( Environment ) );

        return { {}, "Choose an expert build sequence." };
    }

    bool EditCompileOptions( QWidget &Parent, const GameProfile_t &Profile, CompileOptions_t &Options )
    {
        QDialog Dialog( &Parent );
        Dialog.setObjectName( "BuildOptionsDialog" );

        auto *pLayout = new QVBoxLayout( &Dialog );
        auto *pNormal = new CNormalPanel( Options.Normal );
        auto *pExpert = new CExpertPanel( Options.Sequences, Options.iSelectedSequence );
        pLayout->addWidget( pNormal, 1 );
        pLayout->addWidget( pExpert, 1 );

        auto *pError = new QLabel;
        pError->setWordWrap( true );
        pLayout->addWidget( pError );
        pError->hide();

        auto *pButtons = new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel );

        auto *pChangeMode = new QPushButton;
        pChangeMode->setAutoDefault( false );
        pChangeMode->setObjectName( "BuildOptionsMode" );

        auto *pFooter = new QHBoxLayout;
        pFooter->addWidget( pChangeMode );
        pFooter->addStretch();
        pFooter->addWidget( pButtons );
        pLayout->addLayout( pFooter );
        pButtons->button( QDialogButtonBox::Ok )->setDefault( true );
        auto Mode = Options.Mode;
        const auto NormalMargins = pLayout->contentsMargins();
        const auto iNormalSpacing = pLayout->spacing();
        auto *pButtonLayout = qobject_cast<QBoxLayout *>( pButtons->layout() );
        const int iNormalButtonSpacing = pButtonLayout ? pButtonLayout->spacing() : 0;
        const auto fnShowMode = [&]
        {
            const bool bNormalMode = Mode == CompileMode::Normal;
            const DialogUnits_t U( Dialog );
            const auto strTitle = Profile.strName.isEmpty() ? QString( "Run Map" ) : QString( "Run Map - %1" ).arg( Profile.strName );
            Dialog.setWindowTitle( bNormalMode ? strTitle : QStringLiteral( "Run Map [Advanced]" ) );
            pNormal->setVisible( bNormalMode );
            pExpert->setVisible( !bNormalMode );
            pChangeMode->setText( bNormalMode ? "&Expert" : "&Normal" );
            pButtons->button( QDialogButtonBox::Ok )->setText( bNormalMode ? QStringLiteral( "OK" ) : QStringLiteral( "&Go!" ) );
            pLayout->setContentsMargins( bNormalMode ? NormalMargins : QMargins{} );
            pLayout->setSpacing( bNormalMode ? iNormalSpacing : 0 );
            pFooter->setContentsMargins( bNormalMode ? QMargins{} : QMargins( U.X( 7 ), U.Y( 6 ), U.X( 8 ), U.Y( 7 ) ) );

            for ( auto *pControl : { pChangeMode, pButtons->button( QDialogButtonBox::Ok ), pButtons->button( QDialogButtonBox::Cancel ) } )
            {
                if ( bNormalMode )
                {
                    pControl->setMinimumSize( 0, 0 );
                    pControl->setMaximumSize( QWIDGETSIZE_MAX, QWIDGETSIZE_MAX );
                }
                else
                {
                    pControl->setFixedSize( U.X( pControl == pChangeMode ? 55 : 50 ), U.Y( 14 ) );
                }
            }

            if ( pButtonLayout )
                pButtonLayout->setSpacing( bNormalMode ? iNormalButtonSpacing : U.X( 5 ) );

            pError->hide();
            pLayout->activate();
            Dialog.resize( bNormalMode ? Dialog.sizeHint() : QSize( U.X( 360 ), U.Y( 188 ) ).expandedTo( Dialog.minimumSizeHint() ) );
        };

        QObject::connect( pChangeMode, &QPushButton::clicked, &Dialog, [&]
                          {
                              Mode = Mode == CompileMode::Normal ? CompileMode::Expert : CompileMode::Normal;
                              fnShowMode();
                          } );

        QObject::connect( pButtons, &QDialogButtonBox::rejected, &Dialog, &QDialog::reject );
        QObject::connect( pButtons, &QDialogButtonBox::accepted, &Dialog, [&]
                          {
                              const auto Settings = pNormal->Options( Mode == CompileMode::Normal );

                              if ( !Settings )
                              {
                                  pError->setText( "Close the quoted game argument before continuing." );
                                  pError->show();
                              }
                              else if ( Mode == CompileMode::Expert && pExpert->Selected() < 0 )
                              {
                                  pError->setText( "Choose or create an expert build sequence." );
                                  pError->show();
                              }
                              else
                              {
                                  Options = { Mode, *Settings, pExpert->Sequences(), pExpert->Selected() };
                                  Dialog.accept();
                              }
                          } );

        ApplyDialogStyle( Dialog );
        fnShowMode();
        const bool bRun = Dialog.exec() == QDialog::Accepted;

        if ( !bRun )
        {
            Options.Mode = Mode;
            Options.Sequences = pExpert->Sequences();
            Options.iSelectedSequence = pExpert->Selected();
        }

        return bRun;
    }
}
