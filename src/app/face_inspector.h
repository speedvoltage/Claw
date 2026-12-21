#pragma once

#include "core/face_texture.h"

#include <QWidget>

#include <optional>
#include <array>

class QAbstractItemModel;
class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;

namespace claw
{
    class CFaceValueField;

    enum class FaceClickMode
    {
        LiftAndSelect,
        Lift,
        Select,
        Material,
        MaterialAndValues,
        MaterialAxesAndValues,
        NullSelected,
        NullUnselected,
        ProjectFromView
    };

    inline bool PaintsFaceValues( FaceClickMode Mode )
    {
        return Mode == FaceClickMode::MaterialAndValues || Mode == FaceClickMode::MaterialAxesAndValues;
    }

    enum class FaceAdjustment
    {
        Values,
        WorldAlignment,
        FaceAlignment,
        Fit,
        Justify,
        NoDraw,
        RandomShiftU,
        RandomShiftV
    };

    struct FaceValues
    {
        std::optional<double> OffsetU;
        std::optional<double> OffsetV;
        std::optional<double> ScaleU;
        std::optional<double> ScaleV;
        std::optional<double> Rotation;
        std::array<std::optional<double>, 6> Axes{};
        bool bRelativeRotation{};
    };

    struct FaceSheet_t
    {
        FaceValues Values;
        std::size_t iSelected{};
        bool bLifted{};
        std::size_t iWorldAligned{};
        std::size_t iFaceAligned{};
    };

    class FaceInspector final : public QWidget
    {
        Q_OBJECT

    public:
        explicit FaceInspector( QWidget *pParent );
        FaceValues Values() const;

        TextureJustify Justification() const
        {
            return m_Justification;
        }

        bool Together() const;
        void SetTextureModels( QAbstractItemModel *pGroups, QAbstractItemModel *pMaterials );
        void SetCurrentTexture( const QString &strName, const QImage &Image, int iGroupIndex );
        void Synchronize( FaceClickMode Mode, bool bHighlight, const FaceSheet_t &Sheet, bool bResetValues );

    signals:
        void browseTexturesRequested();
        void replaceTexturesRequested();
        void textureGroupChosen( int index );
        void textureChosen( const QString &material );
        void clickModeChanged( FaceClickMode mode );
        void highlightChanged( bool visible );
        void adjustRequested( FaceAdjustment adjustment );
        void projectionEdited( FaceValues values, bool continuing );

    private:
        bool m_bPainting{};
        QPushButton *m_pMode;
        QPushButton *m_pHide;
        QComboBox *m_pGroups;
        QComboBox *m_pMaterials;
        QLabel *m_pPreview;
        QLabel *m_pDimensions;
        QWidget *m_pJustificationControls;
        QWidget *m_pAlignmentControls;
        CFaceValueField *m_pShiftU;
        CFaceValueField *m_pShiftV;
        CFaceValueField *m_pScaleU;
        CFaceValueField *m_pScaleV;
        CFaceValueField *m_pRotation;
        std::array<CFaceValueField *, 6> m_Axes{};
        QCheckBox *m_pWorld;
        QCheckBox *m_pFace;
        QCheckBox *m_pTogether;
        TextureJustify m_Justification = TextureJustify::Left;
    };
}
