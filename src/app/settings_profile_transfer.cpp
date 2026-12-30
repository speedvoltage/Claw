#include "settings_transfer.h"
#include "build_options.h"
#include "editor_settings.h"
#include "game_profiles.h"

#include <QFileInfo>
#include <QJsonArray>

namespace claw
{

namespace
{

// Peter: The normal readers supply defaults for missing fields. I compare
// the supplied fields with what those readers would actually keep.
bool MatchesRecord( const QJsonValue &Input, const QJsonValue &Saved )
{
    if ( Input == Saved )
        return true;

    if ( Input.isObject() && Saved.isObject() )
    {
        const auto Fields = Input.toObject();
        const auto Result = Saved.toObject();

        for ( auto It = Fields.begin(); It != Fields.end(); ++It )
            if ( Result.contains( It.key() ) && !MatchesRecord( It.value(), Result.value( It.key() ) ) )
                return false;

        return true;
    }

    if ( !Input.isArray() || !Saved.isArray() )
        return false;

    const auto Source = Input.toArray();
    const auto Result = Saved.toArray();

    if ( Source.size() != Result.size() )
        return false;

    for ( qsizetype i = 0; i < Source.size(); ++i )
        if ( !MatchesRecord( Source[i], Result[i] ) )
            return false;

    return true;
}

bool CleanBuild( const QJsonObject &Build, QJsonObject &Clean )
{
    const auto Sequences = Build.value( "sequences" ).toArray();
    QSet<QString> Names;

    for ( const auto &Value : Sequences )
    {
        const auto Sequence = Value.toObject();
        const auto strName = Sequence.value( "name" ).toString().trimmed().toCaseFolded();

        if ( strName.isEmpty() || Names.contains( strName ) )
            return false;

        Names.insert( strName );

        for ( const auto &Step : Sequence.value( "steps" ).toArray() )
        {
            const auto Fields = Step.toObject();
            const auto strAction = Fields.value( "action" ).toString();

            if ( strAction.isEmpty() )
                return false;

            if ( strAction == "program" || strAction == "launch" )
            {
                const auto Program = Fields.value( "program" ).toObject();

                if ( !Program.value( "executable" ).isString() )
                    return false;
            }
        }
    }

    if ( !MatchesRecord( Build, Clean ) )
        return false;

    auto Commands = Clean.value( "sequences" ).toArray();

    for ( auto Command : Commands )
    {
        auto Sequence = Command.toObject();
        auto Steps = Sequence.value( "steps" ).toArray();

        for ( auto Step : Steps )
        {
            auto Fields = Step.toObject();

            if ( Fields.contains( "program" ) )
            {
                auto Program = Fields.value( "program" ).toObject();
                Program.remove( "environment" );
                Fields.insert( "program", Program );
                Step = Fields;
            }
        }

        Sequence.insert( "steps", Steps );
        Command = Sequence;
    }

    Clean.insert( "sequences", Commands );

    return true;
}

void MissingResources( const GameProfiles_t &Profiles, QStringList &Warnings )
{
    auto fnCheck = [&]( const QString &strPath )
    {
        if ( !strPath.isEmpty() && Warnings.size() < 12 && !QFileInfo::exists( strPath ) )
            Warnings.append( strPath );
    };

    for ( const auto &strWad : Profiles.WADFiles )
        fnCheck( strWad );

    for ( const auto &Profile : Profiles.Profiles )
    {
        for ( const auto &strPath : { Profile.strGameDirectory, Profile.strBaseGameDirectory, Profile.strModDirectory, Profile.strExecutable,
                                      Profile.strModelViewer, Profile.strCSG, Profile.strBSP, Profile.strVIS, Profile.strRAD } )
            fnCheck( strPath );

        for ( const auto &strPath : Profile.FGDFiles + Profile.WADFiles )
            fnCheck( Profile.ResourcePath( strPath ) );
    }
}

}

QString TransferProfiles( const QJsonObject &Source, QJsonObject &Destination, QStringList *pWarnings )
{
    const auto Config = Source.value( "configuration" ).toObject();
    const auto Entries = Config.value( "profiles" ).toArray();
    const auto Builds = Source.value( "buildOptions" );
    const auto strProblem = QObject::tr( "Check game profile IDs, unique names, engines, paths and the default profile." );

    if ( Entries.isEmpty() || Entries.size() > 1024 || ( !Builds.isUndefined() && !Builds.isObject() ) )
        return strProblem;

    CEditorSettings Input( { { "gameProfiles", Source } } );
    const auto Profiles = LoadGameProfiles( Input );

    if ( Profiles.Profiles.size() != Entries.size() )
        return strProblem;

    CEditorSettings Clean;
    SaveGameProfiles( Clean, Profiles );
    const auto Verified = Clean.Values().value( "gameProfiles" ).toObject().value( "configuration" ).toObject();

    if ( !MatchesRecord( Config, Verified ) )
        return strProblem;

    auto Existing = Destination.value( "configuration" ).toObject();
    auto Combined = Existing.value( "profiles" ).toArray();
    auto Commands = Destination.value( "buildOptions" ).toObject();
    const auto Incoming = Builds.toObject();

    for ( qsizetype i = 0; i < Entries.size(); ++i )
    {
        const auto Fields = Entries[i].toObject();
        const auto strID = Fields.value( "id" ).toString();
        const auto Canonical = Verified.value( "profiles" ).toArray().at( i ).toObject();

        if ( strID.isEmpty() || !Fields.contains( "name" ) || !Fields.contains( "engine" ) ||
             ( Fields.contains( "textureTransparency" ) && Fields.value( "textureTransparency" ) != Canonical.value( "textureTransparency" ) ) )
            return strProblem;

        qsizetype iTarget = 0;

        while ( iTarget < Combined.size() && Combined[iTarget].toObject().value( "id" ) != strID )
            ++iTarget;

        if ( iTarget == Combined.size() )
            Combined.append( Canonical );
        else
        {
            auto ExistingProfile = Combined.at( iTarget ).toObject();

            for ( auto It = Canonical.begin(); It != Canonical.end(); ++It )
                if ( Fields.contains( It.key() ) )
                    ExistingProfile.insert( It.key(), It.value() );

            Combined[iTarget] = ExistingProfile;
        }

        if ( Incoming.contains( strID ) )
        {
            CEditorSettings Saved;
            SaveCompileOptions( Saved, strID, LoadCompileOptions( Input, strID ) );
            auto Build = Saved.Values().value( "gameProfiles" ).toObject().value( "buildOptions" ).toObject().value( strID ).toObject();

            if ( !Incoming.value( strID ).isObject() || !CleanBuild( Incoming.value( strID ).toObject(), Build ) )
                return QObject::tr( "Invalid compiler settings or command sequence for %1." ).arg( Profiles.Profiles[i].strName );

            Commands.insert( strID, Build );
        }
    }

    Existing.insert( "profiles", Combined );

    for ( const auto *pszField : { "defaultId", "wadFiles" } )
        if ( Config.contains( pszField ) || !Existing.contains( pszField ) )
            Existing.insert( pszField, Verified.value( pszField ) );

    Destination.insert( "configuration", Existing );

    if ( !Commands.isEmpty() )
        Destination.insert( "buildOptions", Commands );

    CEditorSettings Proposed( { { "gameProfiles", Destination } } );

    if ( LoadGameProfiles( Proposed ).Profiles.size() != Combined.size() )
        return QObject::tr( "An existing profile has the same name but a different ID. Rename one of the profiles first." );

    if ( pWarnings )
        MissingResources( Profiles, *pWarnings );

    return {};
}

}
