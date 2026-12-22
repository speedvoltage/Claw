#pragma once

#include "geometry.h"

#include <QFont>
#include <QSizeF>
#include <QString>

#include <vector>

namespace claw
{

inline constexpr int MAX_TEXT_LENGTH = 1024;

enum class TextQuality
{
    Coarse,
    Medium,
    Fine
};

struct TextParameters_t
{
    QString strText = QStringLiteral( "CLAW" );
    QFont Font{ QStringLiteral( "Arial" ), 10, QFont::Bold };
    bool bFixedHeight{};
    bool bKeepProportions = true;
    double dblHeight = 64;
    double dblDepth = 12;
    double dblSpacing = 2;
    TextQuality Quality = TextQuality::Medium;
};

struct TextGeometry_t
{
    QSizeF Size;
    std::vector<std::vector<Vec2_t>> Parts;
    int nTriangles{};
    QString strIssue;
};

TextGeometry_t BuildTextGeometry( const TextParameters_t &Settings, QSizeF Box );

}
