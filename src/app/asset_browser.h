#pragma once

#include <QString>
#include <optional>

class QWidget;

namespace claw
{
    struct GameProfile_t;
    struct SoundBinding_t;
    enum class AssetKind
    {
        None,
        Model,
        Sprite,
        Sound
    };

    std::optional<QString> BrowseEntityAsset( QWidget &Parent, const GameProfile_t &Profile, AssetKind KindValue,
                                              const QString &strCurrent, const SoundBinding_t *pSound = nullptr );
}
