#pragma once

#include "bsp_lighting.h"

#include <QStringList>
#include <QByteArray>
#include <QMap>

#include <atomic>

namespace claw
{
    struct LightCompiler_t
    {
        QStringList Programs;
        QStringList Wads;
        QStringList RADFiles;
        QStringList RADOptions;
        QStringList UnsupportedRADOptions;
        QString strSolidHintWAD;
    };

    struct LightCompilerCache_t
    {
        QByteArray TopologyKey;
        QByteArray BSP;
        QMap<QString, QByteArray> Sidecars;
        std::vector<Vec3> LightOrigins;
        QStringList RADPatchOptions;
        QStringList BSPAdjustments;
    };

    std::shared_ptr<CBSPLighting> CompilePreviewLighting( MapFile_t SourceValue, const LightCompiler_t &Compiler,
                                                          const LightGamma_t &Gamma, const std::atomic_bool &Canceled,
                                                          LightCompilerCache_t *pCache = nullptr, QString *pDiagnostic = nullptr,
                                                          const QMap<QString, QByteArray> *pInputDigests = nullptr );
}
