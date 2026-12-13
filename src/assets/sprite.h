#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace pble
{
    inline constexpr std::size_t MAX_SPRITE_BYTES = 64 * 1024 * 1024;
    inline constexpr std::size_t MAX_SPRITE_DECODED_BYTES = 64 * 1024 * 1024;
    inline constexpr std::size_t MAX_SPRITE_FRAMES = 4096;
    inline constexpr std::uint32_t MAX_SPRITE_DIMENSION = 4096;

    enum class SpriteOrientation
    {
        ViewParallelUpright,
        FacingUpright,
        ViewParallel,
        Oriented,
        ViewParallelOriented
    };
    enum class SpriteTextureFormat
    {
        Normal,
        Additive,
        IndexAlpha,
        AlphaTest
    };

    struct SpriteFrame_t
    {
        std::int32_t iOriginX{};
        std::int32_t iOriginY{};
        std::uint32_t nWidth{};
        std::uint32_t nHeight{};
        std::vector<std::uint8_t> RGBAValue;
    };

    struct SpriteGroup_t
    {
        std::vector<float> CumulativeEndSeconds;
        std::vector<SpriteFrame_t> FramesValue;
    };

    struct GoldSrcSprite_t
    {
        SpriteOrientation Orientation{};
        SpriteTextureFormat Format{};
        float flRadius{};
        std::uint32_t nMaxWidth{};
        std::uint32_t nMaxHeight{};
        float flBeamLength{};
        bool bRandomSync{};
        std::vector<std::variant<SpriteFrame_t, SpriteGroup_t>> FramesValue;
    };

    struct SpriteError_t
    {
        std::string strMessage;
    };

    using SpriteReadResult = std::variant<GoldSrcSprite_t, SpriteError_t>;

    SpriteReadResult ReadGoldSrcSprite( std::string_view strBytes );
}
