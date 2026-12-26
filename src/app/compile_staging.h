#pragma once

#include "io/map_file.h"

#include <QStringList>
#include <QMap>

class QDir;

namespace claw
{

class CTextureCatalog;
struct OpenMap_t;

MapReadResult CompileMapSnapshot( const OpenMap_t &Map, bool bVisibleOnly, bool bIncludeBrushSources = false );
QString CompilerPrecisionWarning( const MapFile_t &Snapshot );
QString CompilerSolidHintWAD( const QString &strCSG, const CTextureCatalog &Catalog );
QStringList CompileWADPaths( const MapFile_t &Snapshot, QStringList Archives, const QString &strSolidHintWAD );
QString StageCompileWads( MapFile_t &Snapshot, const QDir &Staging, const QStringList &Archives,
                          const QMap<QString, QByteArray> *pDigests = nullptr, QMap<QString, QByteArray> *pCopied = nullptr );
bool StageTextureLights( const QStringList &Paths, const QString &strDestination,
                         const QMap<QString, QByteArray> *pDigests = nullptr, QMap<QString, QByteArray> *pObserved = nullptr );
bool StagedWadsMatch( const QStringList &Archives, const QDir &Staging, const QMap<QString, QByteArray> &Digests );
QString WriteStagedMap( const QString &strPath, MapFile_t &Snapshot, const QString &strCSG );
QStringList BuildPointfiles( const QString &strBase );

}
