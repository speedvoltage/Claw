#pragma once

#include "io/prefab.h"

#include <QByteArray>

#include <set>

namespace pble
{
    inline constexpr auto BRUSH_CLIPBOARD_FORMAT = "application/x-projectw-brushes";
    inline constexpr auto OBJECT_CLIPBOARD_FORMAT = "application/x-projectw-objects";
    inline constexpr auto MAP_SELECTION_CLIPBOARD_FORMAT = "application/x-projectw-map-selection";

    struct ClipboardBrush_t
    {
        CBrush Brush;
        std::uint32_t iGroup{};
    };

    struct ClipboardSelection_t
    {
        std::vector<ClipboardBrush_t> Brushes;
        Bounds_t Bounds;
        qsizetype nEncodedSize{};
    };

    std::optional<QByteArray> EncodeBrushes( const CDocument &Document, const std::set<ObjectID_t> &SelectionValue );
    std::optional<ClipboardSelection_t> DecodeBrushes( const QByteArray &BytesValue );

    std::optional<EditResult> PasteBrushesAtCenter( CDocument &Document, const ClipboardSelection_t &SourceValue,
                                                    Vec3 vecViewCenter, bool bTextureLock );
    std::optional<EditResult> PasteSpecialBrushes( CDocument &Document, const ClipboardSelection_t &SourceValue,
                                                   const PasteSettings_t &Settings, Vec3 vecViewCenter );
}
