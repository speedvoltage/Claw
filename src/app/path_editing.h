#pragma once

#include "core/document.h"
#include <QString>

class QDialog;

namespace claw
{

struct OpenMap_t;
class CMapWindow;
class CMainWindow;

enum class PathCommand
{
    Select,
    Reverse,
    Split,
    Merge
};

struct PathChange_t
{
    std::set<EntityId> Nodes;
    std::map<EntityId, std::string> Targets;
    QString strLink;
    QString strOtherDirection;
};

QString PlanPathChange( OpenMap_t &Map, PathCommand Command, PathChange_t &Change );
void EditPathChain( CMainWindow &Editor, CMapWindow &Window, PathCommand Command );

void ShowPathDialog( CMapWindow &Window, QDialog *pDialog );
void ShowTrainPlayback( CMapWindow &Window, std::vector<MapEntity_t> Path, int iCameraPane = -1 );

struct PathCorner_t
{
    EntityId First;
    EntityId Middle;
    EntityId Last;
    std::vector<Vec3> Controls;
    std::string strClass;
    std::string strBase;

    bool operator==( const PathCorner_t & ) const = default;
};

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

QString ResolvePathCorner( OpenMap_t &Map, PathCorner_t &Corner );
PathDraft_t DrawPathCurve( const std::vector<Vec3> &Points, int nSegments, double dblTolerance );
PathDraft_t BevelPath( const std::vector<Vec3> &Controls, double dblRadius, int nSegments, double dblTolerance );
QString ValidatePath( OpenMap_t &Map, const PathDraft_t &Draft, int nExisting, int nExtent );
std::vector<MapEntity_t> PathEntities( OpenMap_t &Map, const PathDraft_t &Draft, const PathCorner_t *pCorner, std::string strClass, std::string strBase );
std::optional<EditResult> CommitPath( CDocument &Document, const PathCorner_t *pCorner, std::vector<MapEntity_t> Nodes );

}
