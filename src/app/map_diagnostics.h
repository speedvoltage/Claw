#pragma once

#include "view_state.h"
#include "io/map_document.h"

#include <QDialog>
#include <QString>
#include <QTimer>

#include <cstddef>
#include <functional>
#include <optional>
#include <set>
#include <variant>
#include <vector>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QTableWidget;

namespace claw
{

struct FGDCatalog_t;
struct GameProfile_t;
struct MapAnnotations_t;
class CTextureCatalog;

enum class EntityReportType
{
    Any,
    Point,
    Brush
};
enum class EntityReportVisibility
{
    Any,
    Visible,
    Hidden
};
enum class EntityReportCommand
{
    Mark,
    MarkAndGoTo,
    Properties,
    Hide,
    Restore,
    Delete
};

struct EntityReportFilter_t
{
    EntityReportType Type = EntityReportType::Any;
    EntityReportVisibility Visibility = EntityReportVisibility::Any;
    QString strClassName;
    QString strKey;
    QString strValue;
    bool bExact = false;
    int iSortColumn = -1;
    Qt::SortOrder Order = Qt::AscendingOrder;
};

struct EntityReportRow_t
{
    EntityId ID;
    QString strClassName;
    QString strTargetName;
    QString strTarget;
    EntityReportType Type;
    bool bHidden;
};

struct EntityReportResults_t
{
    std::vector<EntityReportRow_t> Rows;
    std::size_t nTotal{};
};

struct EntityReportAction_t
{
    EntityReportCommand Command;
    std::vector<EntityId> Entities;
    DocumentVersion_t Version;
};

EntityReportResults_t ReportEntities( const CDocument &Document, const std::set<ObjectID_t> &HiddenBrushes,
                                      const std::set<EntityId> &HiddenPoints, const EntityReportFilter_t &Filter, const MapAnnotations_t *pAnnotations = nullptr );

class CEntityReport final : public QDialog
{
public:
    CEntityReport( QWidget &Parent, std::function<void()> fnRefresh,
                   std::function<void( const EntityReportAction_t & )> fnRun );

    void Refresh( const CDocument &Document, const std::set<ObjectID_t> &HiddenBrushes, const std::set<EntityId> &HiddenPoints,
                  const MapAnnotations_t *pAnnotations, bool bForce = false );

private:
    QComboBox *m_pType{};
    QComboBox *m_pVisibility{};
    QComboBox *m_pClasses{};
    QLineEdit *m_pKey{};
    QLineEdit *m_pValue{};
    QCheckBox *m_pExact{};
    QTableWidget *m_pTable{};
    QLabel *m_pSummary{};
    QTimer m_TypingDelay;
    DocumentVersion_t m_Version{};
    EntityReportResults_t m_Matches;
    std::function<void()> m_fnUpdateButtons;
};

enum class MapIssueKind
{
    MissingPlayerStart,
    UnknownClass,
    WrongClassType,
    UnknownKey,
    PointPosition,
    MissingMaterial,
    EmptyMaterial,
    UnmatchedTarget,
    ReconstructedBrush,
    EmptySourceBrush,
    PartialSource,
    Serialization,
    Geometry,
    Projection,
    Contents,
    OriginBrush,
    AnimatedTexture,
    DuplicateKey,
    InvalidProperty,
    BrokenConnection,
    MissingResource,
    InvalidModel,
    CompileLimit
};
enum class MapDiagnosticCommand
{
    Navigate,
    Properties,
    Fix,
    FixAll
};

using MapIssueTarget = std::variant<std::monostate, EntityId, FaceID_t, RetainedMapBrushLocation_t, ObjectID_t>;

struct MapIssue_t
{
    MapIssueKind KindValue;
    QString strMessage;
    MapIssueTarget Target;
    std::optional<std::size_t> PropertyRow{};
};

struct MapCheckResults_t
{
    std::vector<MapIssue_t> Issues;
    std::size_t nTotal{};
    std::size_t iFirst{};
};

struct MapDiagnosticAction_t
{
    MapDiagnosticCommand Command;
    MapIssue_t Issue;
};

MapCheckResults_t CheckMap( const CDocument &Document, const FGDCatalog_t *pClasses, const CTextureCatalog &Textures,
                            const GameProfile_t *pProfile = nullptr, int nEntityLimit = 0, int nModelLimit = 0,
                            std::size_t iFirst = 0, const QString &strSerializationProblem = {} );
bool CanRepairMaterial( MapIssueKind KindValue, const QString &strCurrentMaterial, const CTextureCatalog &Textures );
std::vector<std::pair<FaceID_t, TextureProjection_t>> MaterialRepairs( const CDocument &Document, const CTextureCatalog &Textures,
                                                                       const QString &strCurrentMaterial, MapIssueKind KindValue, FaceID_t Face, bool bAll );
void ShowMapDiagnostics( QWidget &Parent, const CDocument &Document, const FGDCatalog_t *pClasses,
                         const CTextureCatalog &Textures, const QString &strCurrentMaterial,
                         const std::function<void( const MapDiagnosticAction_t & )> &fnHandle, const GameProfile_t *pProfile = nullptr,
                         const QString &strSerializationProblem = {} );

struct MapWADUsage_t
{
    QString strPath;
    std::size_t iReferencedTextures{};
    std::size_t nReferencedDecodedBytes{};
};

struct MapInformation_t
{
    std::size_t iSolids{};
    std::size_t iFaces{};
    std::size_t iPointEntities{};
    std::size_t iBrushEntities{};
    std::size_t iReferencedTextures{};
    std::size_t iUnresolvedTextures{};
    std::size_t nReferencedDecodedBytes{};
    std::size_t nCatalogDecodedBytes{};
    std::vector<MapWADUsage_t> Archives;
};

MapInformation_t MapInformation( const CDocument &Document, const CTextureCatalog &Textures );
void ShowMapInformation( QWidget &Parent, const MapInformation_t &Info );
std::optional<ObjectID_t> CompilerBrushAt( const CDocument &Document, std::size_t nZeroBasedEntityNumber,
                                           std::size_t nZeroBasedBrushNumber, const std::set<ObjectID_t> *pExcluded = nullptr );

}
