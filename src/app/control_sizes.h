#pragma once

#include <QDoubleSpinBox>
#include <QLineEdit>
#include <QSpinBox>

#include <algorithm>

namespace pble
{
    inline int EditorButtonHeight( const QWidget &Widget )
    {
        return std::max( 24, Widget.fontMetrics().height() + 8 );
    }

    inline void PadEditorValue( QLineEdit &Edit )
    {
        Edit.setTextMargins( 4, 1, 4, 1 );
    }

    template <typename SpinBox>
    class CNumericField : public SpinBox
    {
    public:
        explicit CNumericField( QWidget *pParent = nullptr )
            : SpinBox( pParent )
        {
            PadEditorValue( *this->lineEdit() );
        }

        QSize sizeHint() const override
        {
            return Padded( SpinBox::sizeHint() );
        }

        QSize minimumSizeHint() const override
        {
            return Padded( SpinBox::minimumSizeHint() );
        }

    private:
        QSize Padded( QSize Size ) const
        {
            const auto Margins = this->lineEdit()->textMargins();

            return { Size.width() + Margins.left() + Margins.right(),
                     std::max( Size.height(), EditorButtonHeight( *this ) ) };
        }
    };

    using IntegerField = CNumericField<QSpinBox>;
    using DecimalField = CNumericField<QDoubleSpinBox>;
}
