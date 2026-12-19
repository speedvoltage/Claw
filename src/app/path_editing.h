#pragma once

#include "core/document.h"
#include <QString>


namespace pble
{
    struct OpenMap_t;

    struct PathDraft_t
    {
        std::vector<Vec3> Nodes;
        std::vector<Vec3> Guide;
        QString strIssue;
        Vec3 vecHandle;
        double dblRadius{};
        double dblDeviation{};
        int nSegments{};
        std::size_t iMiddle{};
    };

    PathDraft_t BevelPath( const std::vector<Vec3> &Controls, double dblRadius, int nSegments, double dblTolerance );
    QString ValidatePath( OpenMap_t &Map, const PathDraft_t &Draft, int nExisting, int nExtent );
}
