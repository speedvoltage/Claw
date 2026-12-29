#pragma once

#include "core/geometry.h"

#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace claw
{

enum class FGDClassKind
{
    Base,
    Point,
    Solid
};
enum class FGDClassFlag
{
    Angle,
    Light,
    Path,
    Radius,
    Alpha,
    Flare,
    Spline,
    NoScale,
    EccentricFix,
    Count
};

enum class FGDVisualHelper
{
    Sprite,
    IconSprite,
    Studio
};

struct FGDLocation_t
{
    std::filesystem::path File;
    std::size_t iLine{};
    std::size_t iColumn{};
};

struct FGDDiagnostic_t
{
    FGDLocation_t Location;
    std::string strMessage;
};

struct FGDChoice_t
{
    std::string strValue;
    std::string strLabel;
    std::string strDescription;
};

struct FGDFlag_t
{
    std::uint32_t iBit{};
    std::string strLabel;
    bool bEnabledByDefault{};
    std::string strDescription;
};

struct FGDProperty_t
{
    std::string strKey;
    std::string strType;
    std::string strLabel;
    std::optional<std::string> DefaultValue;
    std::string strDescription;
    std::vector<FGDChoice_t> Choices;
    std::vector<FGDFlag_t> Flags;
    std::string strExtension{};
};

struct FGDClass_t
{
    FGDClassKind KindValue{};
    std::string strName;
    std::string strTitle;
    std::string strDescription;
    std::vector<std::string> Bases;
    std::optional<Bounds_t> Bounds;
    std::optional<std::array<std::uint8_t, 3>> Color;
    std::optional<std::string> Sprite;
    std::optional<std::string> IconSprite;
    std::optional<std::string> Studio;
    std::vector<FGDProperty_t> Properties;
    FGDLocation_t Location;
    bool bDecal{};
    std::optional<int> Sequence;
    std::optional<std::string> SequenceName;
    std::optional<int> Body;
    std::optional<int> Skin;
    std::filesystem::path SpriteSource;
    std::filesystem::path IconSource;
    std::filesystem::path StudioSource;
    std::optional<FGDVisualHelper> VisualHelper;
    bool bOriginHelper{};
    bool bStrict{};
    std::bitset<static_cast<std::size_t>( FGDClassFlag::Count )> EditorFlags{};
    std::optional<Vec3> Offset{};
    std::optional<std::string> Group{};
    std::optional<std::string> Shape{};
    std::optional<std::string> Particle{};
    std::optional<std::string> Instance{};
    std::optional<Vec3> BobParameters{};
    std::optional<Vec3> AlternateBobParameters{};
    bool bNode{};

    std::string_view KeyFor( std::string_view strType, std::string_view strDefault ) const;

    bool HasFlag( FGDClassFlag Flag ) const
    {
        return EditorFlags.test( static_cast<std::size_t>( Flag ) );
    }
};

enum class FGDAutoMatch
{
    ClassName,
    Texture,
    WorldTexture,
    Type
};

struct FGDAutoRule_t
{
    FGDAutoMatch Match{};
    std::string strValue;
    bool bPrefix{};
};

struct FGDAutoGroup_t
{
    std::string strPath;
    bool bReplace{};
    std::vector<FGDAutoRule_t> Rules;
};

struct FGDCatalog_t
{
    std::vector<FGDClass_t> Classes;
    std::vector<FGDDiagnostic_t> Diagnostics;
    std::vector<FGDAutoGroup_t> AutoGroups;
    std::vector<FGDClass_t> ClassGroups{};
    std::int64_t nRequiredWorldSize{};
    std::map<std::filesystem::path, std::shared_ptr<const std::string>> ExtensionSources{};

    const FGDClass_t *Find( std::string_view strName ) const;
};

using FGDReadFile = std::function<std::optional<std::string>( const std::filesystem::path & )>;
using FGDReadResult = std::variant<FGDCatalog_t, FGDDiagnostic_t>;

enum class FGDReadMode
{
    Validate,
    Editor,
    Jack
};

std::string_view FGDValueError( const FGDProperty_t &Field, std::string_view strValue );
FGDReadResult ReadFGDCatalog( std::span<const std::filesystem::path> Roots, const FGDReadFile &fnReadFile, int nWorldSize = 8192,
                              FGDReadMode Mode = FGDReadMode::Validate );

}
