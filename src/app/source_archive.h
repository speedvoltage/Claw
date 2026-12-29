#pragma once

#include "io/map_file.h"

#include <QByteArray>

class QFile;
class QWidget;

namespace claw
{

MapReadResult ArchiveLargeSource( QFile &File, QWidget &Parent, bool &bCancelled );
bool ReadArchivedSource( const MapSource_t &Source, QByteArray *pPreview = nullptr, QFile *pDestination = nullptr );

}
