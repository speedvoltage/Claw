#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace claw
{

inline constexpr std::size_t MAX_WAD_BYTES = 128 * 1024 * 1024;
inline constexpr std::size_t MAX_WAD_DECODED_BYTES = 192 * 1024 * 1024;
inline constexpr std::size_t MAX_WAD_TEXTURES = 8192;
inline constexpr std::uint32_t MAX_WAD_TEXTURE_DIMENSION = 4096;

struct WADTexture_t
{
    std::string strName;
    std::uint32_t nWidth{};
    std::uint32_t nHeight{};
    std::vector<std::uint8_t> RGBAValue;
    std::vector<std::uint8_t> DecalRGBA{};
};

struct WADArchive_t
{
    std::vector<WADTexture_t> Textures;
    std::size_t iSkippedEntries{};
};

struct WADError_t
{
    std::string strMessage;
};

using WADReadResult = std::variant<WADArchive_t, WADError_t>;

// Peter: Views borrow the input bytes. An empty mip is an external BSP reference.
struct MipTexture_t
{
    std::string_view strName;
    std::uint32_t nWidth;
    std::uint32_t nHeight;
    std::string_view strMip;
    std::string_view strPixels;
    std::string_view strPalette;
};

struct TextureIndex_t
{
    std::vector<MipTexture_t> Textures;
    std::size_t nSkipped{};
};

using TextureIndexResult = std::variant<TextureIndex_t, WADError_t>;

TextureIndexResult ReadWADIndex( std::string_view strBytes );
TextureIndexResult ReadBSPTextures( std::string_view strBytes );
std::variant<std::string, WADError_t> WriteWAD3( std::span<const std::string_view> Mips );
WADReadResult ReadWAD3( std::string_view strBytes );

}
