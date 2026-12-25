#pragma once

#include <QStringList>

class QWidget;

namespace claw
{

struct GameProfile_t;
class CTextureCatalog;

QStringList RecoverMapTextures( QWidget &Parent, const GameProfile_t *pProfile, const CTextureCatalog *pCatalog, const QStringList &Used );

}
