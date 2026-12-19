#pragma once

#include <QStringList>

#include <functional>
#include <optional>

class QComboBox;
class QSettings;
class QWidget;

namespace pble
{
    class CTextureCatalog;

    enum class TextureLibraryAction
    {
        Choose,
        Mark,
        Replace
    };

    struct TextureLibraryResult_t
    {
        QString strMaterial;
        TextureLibraryAction ActionValue;
        QString strGroup;
    };

    void InstallTextureListThumbnails( QComboBox &Box, std::function<const CTextureCatalog *()> fnCatalog );
    void PopulateTextureGroups( QComboBox &Combo, const QStringList &Paths, const QString &strSelected, const QString &strAllLabel );
    std::optional<TextureLibraryResult_t> BrowseTextures( QWidget &Parent, QSettings &Settings, CTextureCatalog &Catalog,
                                                          const QString &strCurrent, const QStringList &Used, const QStringList &Recent, const QString &strGroup = {}, bool bChooseOnly = false );
}
