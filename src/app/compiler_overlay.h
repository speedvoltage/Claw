#pragma once

#include "core/document.h"

#include <QString>

class QFile;
class QWidget;

namespace claw
{

inline constexpr qint64 MAX_OVERLAY_BYTES = 64 * 1024 * 1024;

void OpenCompilerFiles( QWidget *pParent, const QString &strDirectory );

struct CompilerPolygon_t
{
    std::vector<Vec3> Points;
    Bounds_t Bounds{};
    int iFront{};
    int iBack{};
};

struct CompilerOverlay_t
{
    QString strPath;
    DocumentVersion_t Version;
    std::vector<CompilerPolygon_t> Polygons;
    int iHull{};
    int nLeaves{};
    int iInspect{};
    int nOpacity = 30;
    bool bFill{};
    bool bOnly{};
    bool bSelection{};
    bool bCamera = true;
    bool bOrtho = true;
};

bool ReadPortalHeader( QFile &File, int &nLeaves, int &nPortals );
QString ReadCompilerOverlay( const QString &strPath, CompilerOverlay_t &Overlay );

}
