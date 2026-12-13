#pragma once

#include "document.h"
#include "game_engine.h"
#include "bsp_lighting.h"

#include <QElapsedTimer>
#include <QImage>
#include <QMap>
#include <QStringList>

#include <map>
#include <functional>
#include <memory>

class QTemporaryDir;

namespace pble
{
    struct CompiledLightingSource_t;
    struct InteractiveLighting_t;
    struct LightmapAnimation_t;
    struct LightCompiler_t;
    class CLightingMaterials;
    struct LightingBuildInputs_t;
    struct TiledMaterialSurface_t;

    struct TextureLights_t
    {
        QString strProfileID;
        double dblMaxAnisotropy{ 16 };
        std::map<std::string, Vec3> Emission;
        LightGamma_t Gamma;
        std::shared_ptr<CompiledLightingSource_t> pCompiled;
        std::shared_ptr<const QMap<QString, QImage>> pMaterials;
        std::shared_ptr<const LightCompiler_t> pCompiler;
        std::shared_ptr<CLightingMaterials> pFilteredMaterials;
        std::shared_ptr<const TextureLights_t> pClassic;
    };

    std::shared_ptr<const TextureLights_t> ReadTextureLights( const QStringList &Files, const QStringList &CompiledPaths = {},
                                                              const CDocument *pAuthored = nullptr, const QStringList &GameConfigs = {},
                                                              std::shared_ptr<const QMap<QString, QImage>> pMaterials = {}, const QStringList &MountedBSPPaths = {},
                                                              std::shared_ptr<const LightCompiler_t> pCompiler = {}, QString strProfileID = {}, GameEngine Engine = GameEngine::GoldSrc );
    void RememberCompiledLighting( const QString &strPath, const CDocument &Document, const std::shared_ptr<const TextureLights_t> &pLights );
    std::shared_ptr<const LightingBuildInputs_t> CaptureLightingBuildInputs( const std::shared_ptr<const TextureLights_t> &pLights );
    void RecordStagedLighting( const QString &strProduct, const QString &strStagedProduct, const CDocument &Document, std::shared_ptr<const TextureLights_t> pLights,
                               std::shared_ptr<const LightingBuildInputs_t> pInputs, std::shared_ptr<QTemporaryDir> pStaging,
                               QMap<QString, QByteArray> StagedRAD, std::function<void()> fnFinished );

    struct LightChart_t
    {
        Vec3 vecU;
        Vec3 vecV;
        Vec2_t vecMins;
        Vec2_t vecMaxs;
        int iX{};
        int iY{};
        int nWidth{};
        int nHeight{};
        bool bCompiled{};
        bool bTextureGrid{};
        std::shared_ptr<const std::vector<TiledMaterialSurface_t>> pMaterialTiles;

        bool operator==( const LightChart_t & ) const = default;
    };

    enum class LightingFrameKind
    {
        Interactive,
        Estimated,
        Compiled
    };

    struct BakedLighting_t
    {
        DocumentVersion_t Version;
        QImage Atlas;
        std::map<ObjectID_t, std::vector<LightChart_t>> Charts;
        std::map<EntityId, Vec3> ModelLight;
        std::map<EntityId, Vec2_t> ModelCoordinates;
        std::shared_ptr<const LightmapAnimation_t> pAnimation;
        int iCompiledFaces{};
        LightingFrameKind KindValue = LightingFrameKind::Estimated;
        QString strBakeNotes;
        bool bAdjustedBake{};
        double dblTextureGamma{ 1 };
        double dblOverbright{ 1 };
        Vec2_t Coordinates( const LightChart_t *pChart, Vec3 vecPoint ) const;
        QImage AtlasAt( qint64 iTick ) const;
        qint64 NextStyleChange( qint64 iTick ) const;
        Vec3 ModelColor( EntityId ID, const QImage &Frame ) const;
    };

    class CLightingPreview
    {
    public:
        CLightingPreview() = default;

        CLightingPreview( const CLightingPreview & ) = delete;

        CLightingPreview &operator=( const CLightingPreview & ) = delete;

        ~CLightingPreview();
        void Update( const CDocument &Document, const std::shared_ptr<const TextureLights_t> &pTextureLights,
                     const std::map<EntityId, Vec3> &MovingLights = {}, std::function<void()> fnFrameReady = {},
                     bool bFastBake = true );
        void Cancel();
        void RetryFailedBake();

        bool GetPending() const
        {
            return bool( m_pTask ) || m_bCheckingFiles;
        }

        QString FrameStatus( DocumentVersion_t Version, const std::map<EntityId, Vec3> &Moving ) const;

        const QString &Diagnostic() const
        {
            return m_pResult && !m_pResult->strBakeNotes.isEmpty() ? m_pResult->strBakeNotes : m_strDiagnostic;
        }

        const std::shared_ptr<const BakedLighting_t> &GetResult() const
        {
            return m_pResult;
        }

    private:
        struct Task_t;
        struct WorkerQueue_t;
        std::shared_ptr<WorkerQueue_t> m_pQueue;
        std::shared_ptr<Task_t> m_pTask;
        std::shared_ptr<const InteractiveLighting_t> m_pInteractive;
        std::shared_ptr<const BakedLighting_t> m_pResult;
        std::shared_ptr<const BakedLighting_t> m_pCommitted;
        std::shared_ptr<const InteractiveLighting_t> m_pSettledInteraction;
        std::shared_ptr<const BakedLighting_t> m_pSettledFrame;
        std::shared_ptr<const TextureLights_t> m_pUsedLights;
        std::optional<DocumentVersion_t> m_CompletedVersion;
        std::map<EntityId, Vec3> m_DisplayedDrag;
        quint64 m_iUsedStamp{};
        quint64 m_iUsedDocument{};
        QString m_strDiagnostic;
        bool m_bPreviousResources{};
        bool m_bUsedFastBake{ true };
        bool m_bCheckingFiles{};
        bool m_bVerifyingSelection{};
    };
}
