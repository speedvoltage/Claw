#pragma once

#include <QStringList>

namespace pble
{
    struct BuildProgram_t;
    struct GameProfile_t;

    struct SteamInstallation_t
    {
        QString strRoot;
        QString strExecutable;
        QStringList Arguments;

        bool LaunchHalfLife( BuildProgram_t &Command ) const;
    };

    void ConfigureGameLaunch( BuildProgram_t &Command, const GameProfile_t &Profile );
}
