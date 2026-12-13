#pragma once

#include "core/document.h"
#include "assets/fgd.h"

#include <QColor>

class QWidget;

namespace pble
{
    struct FGDClass_t;
    struct FGDProperty_t;
    struct FGDCatalog_t;

    struct ChosenMapColor_t
    {
        QColor Color;
        std::vector<MapColor> PaletteValue;
    };

    std::optional<ChosenMapColor_t> ChooseMapColor( QWidget &Parent, QColor Initial, const std::vector<MapColor> &PaletteValue,
                                                    bool bEditAlpha = false );
    bool IsEntityColor( const FGDProperty_t &Field );
    const FGDProperty_t *PreferredEntityColor( const FGDClass_t *pDefinition );
    QColor FieldColor( const FGDProperty_t &Field, const QString &strValue );
    std::string ColorFieldValue( const FGDProperty_t &Field, const QColor &Color, QString strPrevious );
    void ReplaceVisualField( MapProperties &Properties, const std::string &strKey, const std::optional<std::string> &Value );
    std::optional<EditResult> CommitVisualFields( CDocument &Document, const std::map<EntityId, MapProperties> &Fields,
                                                  const std::vector<MapColor> *pPalette = nullptr );
    std::optional<EditResult> EditEntityColors( QWidget &Parent, CDocument &Document, const std::map<EntityId, FGDProperty_t> &Fields );
}
