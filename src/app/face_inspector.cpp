#include "face_inspector.h"
#include "keyboard_shortcuts.h"
#include "texture_catalog.h"
#include "control_sizes.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPixmap>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QVBoxLayout>

#include <functional>
#include <tuple>

namespace claw
{
    class CFaceValueField final : public DecimalField
    {
    public:
        CFaceValueField( QWidget *pParent, double dblInitial, std::function<void( double, bool )> fnSubmit )
            : DecimalField( pParent ), m_dblInitial( dblInitial ), m_fnSubmit( std::move( fnSubmit ) )
        {
            setDecimals( 6 );
            setRange( -1000000001, 1000000000 );
            connect( lineEdit(), &QLineEdit::textEdited, this, [this]( QString strText )
                     {
                         if ( !m_bSelected )
                             return;

                         m_bTyping = true;
                         auto iPosition = lineEdit()->cursorPosition();

                         if ( strText.trimmed().isEmpty() || validate( strText, iPosition ) != QValidator::Acceptable )
                             return;

                         const auto dblNumber = valueFromText( strText );

                         if ( dblNumber == minimum() || ( m_dblInitial == 1 && dblNumber == 0 ) )
                             return;

                         const bool bContinuing = m_bSubmitted;
                         m_bSubmitted = true;
                         const QScopedValueRollback Guard( m_bApplying, true );
                         m_fnSubmit( dblNumber, bContinuing );
                     } );
            connect( this, &QDoubleSpinBox::editingFinished, this, [this]
                     {
                         if ( m_bTyping )
                             Synchronize( m_Source, true, m_bSelected );
                     } );
        }

        QSize sizeHint() const override
        {
            return { fontMetrics().horizontalAdvance( "-00.00" ) + 26, DecimalField::sizeHint().height() };
        }

        QSize minimumSizeHint() const override
        {
            return sizeHint();
        }

        void Synchronize( std::optional<double> Value, bool bReset, bool bSelected )
        {
            m_bSelected = bSelected;

            if ( m_bApplying )
            {
                m_Source = Value;
                m_dblDisplayed = Value.value_or( minimum() );

                return;
            }

            if ( !bReset && Value == m_Source )
                return;

            m_bTyping = m_bSubmitted = false;
            m_Source = Value;
            setValue( m_Source.value_or( minimum() ) );
            m_dblDisplayed = this->value();
            lineEdit()->setText( textFromValue( m_dblDisplayed ) );
        }

        std::optional<double> Setting() const
        {
            if ( !isEnabled() || lineEdit()->text().trimmed().isEmpty() )
                return {};

            if ( value() == m_dblDisplayed )
                return m_Source;

            return value();
        }

        std::optional<double> EditedSetting() const
        {
            return value() == m_dblDisplayed ? std::nullopt : Setting();
        }

    protected:
        StepEnabled stepEnabled() const override
        {
            return lineEdit()->text().trimmed().isEmpty() ? StepUpEnabled | StepDownEnabled : QDoubleSpinBox::stepEnabled();
        }

        void stepBy( int nSteps ) override
        {
            if ( lineEdit()->text().trimmed().isEmpty() )
                setValue( m_dblInitial );

            QDoubleSpinBox::stepBy( nSteps );

            if ( m_dblInitial == 1 && value() == 0 && nSteps != 0 )
                QDoubleSpinBox::stepBy( nSteps > 0 ? 1 : -1 );

            m_bTyping = m_bSubmitted = false;

            if ( m_bSelected && value() != minimum() && ( m_dblInitial != 1 || value() != 0 ) )
                m_fnSubmit( value(), false );
        }

        QValidator::State validate( QString &strText, int &iPosition ) const override
        {
            return strText.trimmed().isEmpty() ? QValidator::Acceptable : QDoubleSpinBox::validate( strText, iPosition );
        }

        double valueFromText( const QString &strText ) const override
        {
            return strText.trimmed().isEmpty() ? minimum() : QDoubleSpinBox::valueFromText( strText );
        }

        QString textFromValue( double dblValue ) const override
        {
            if ( dblValue == minimum() )
                return {};

            auto strText = QDoubleSpinBox::textFromValue( dblValue );

            if ( strText.contains( locale().decimalPoint() ) )
            {
                while ( strText.endsWith( locale().zeroDigit() ) )
                    strText.chop( locale().zeroDigit().size() );

                if ( strText.endsWith( locale().decimalPoint() ) )
                    strText.chop( locale().decimalPoint().size() );
            }

            return strText;
        }

    private:
        double m_dblInitial;
        std::function<void( double, bool )> m_fnSubmit;
        bool m_bSelected{};
        bool m_bApplying{};
        bool m_bTyping{};
        bool m_bSubmitted{};
        std::optional<double> m_Source;
        double m_dblDisplayed{};
    };

    FaceInspector::FaceInspector( QWidget *pParent )
        : QWidget( pParent )
    {
        setObjectName( "SurfaceInspector" );

        auto pLayout = new QVBoxLayout( this );
        pLayout->setContentsMargins( 8, 5, 8, 6 );
        pLayout->setSpacing( 3 );

        auto pProjection = new QGridLayout;
        pProjection->setHorizontalSpacing( 3 );
        pProjection->setVerticalSpacing( 2 );

        for ( int iColumn : { 1, 2, 3 } )
            pProjection->setColumnStretch( iColumn, 1 );

        setMinimumWidth( 290 );
        m_pPreview = new QLabel( this );
        m_pPreview->setObjectName( "FaceTexturePreview" );
        m_pPreview->setAccessibleName( tr( "Current texture preview" ) );
        m_pPreview->setAlignment( Qt::AlignCenter );
        m_pPreview->setFrameStyle( QFrame::StyledPanel | QFrame::Sunken );
        m_pPreview->setFixedSize( 184, 176 );
        pLayout->addLayout( pProjection );
        pProjection->addWidget( new QLabel( tr( "Scale:" ), this ), 0, 1 );
        pProjection->addWidget( new QLabel( tr( "Shift:" ), this ), 0, 2 );
        const auto fnNumber = [this]( const char *pszName, const QString &strAccessibleName, double dblInitial,
                                      std::optional<double> FaceValues::*pMember )
        {
            auto pField = new CFaceValueField( this, dblInitial, [this, pMember]( double dblValue, bool bContinuing )
                                               {
                                                   FaceValues Edit;
                                                   Edit.*pMember = dblValue;

                                                   emit projectionEdited( Edit, bContinuing );
                                               } );

            pField->setObjectName( pszName );
            pField->setAccessibleName( strAccessibleName );
            pField->setSizePolicy( QSizePolicy::Expanding, QSizePolicy::Fixed );
            pField->Synchronize( std::nullopt, true, false );

            return pField;
        };

        m_pScaleU = fnNumber( "FaceScaleU", tr( "X scale" ), 1, &FaceValues::ScaleU );
        m_pScaleV = fnNumber( "FaceScaleV", tr( "Y scale" ), 1, &FaceValues::ScaleV );
        m_pShiftU = fnNumber( "FaceShiftU", tr( "X shift" ), 0, &FaceValues::OffsetU );
        m_pShiftV = fnNumber( "FaceShiftV", tr( "Y shift" ), 0, &FaceValues::OffsetV );
        const auto fnAxis = [&]( int iRow, int iColumn, const QString &strLabel, CFaceValueField *pField )
        {
            auto pCaption = new QLabel( strLabel, this );
            pCaption->setBuddy( pField );
            pProjection->addWidget( pCaption, iRow, iColumn, Qt::AlignRight );
            pProjection->addWidget( pField, iRow, iColumn + 1 );
        };

        fnAxis( 1, 0, tr( "X:" ), m_pScaleU );
        fnAxis( 2, 0, tr( "Y:" ), m_pScaleV );
        pProjection->addWidget( m_pShiftU, 1, 2 );
        pProjection->addWidget( m_pShiftV, 2, 2 );

        auto pVectors = new QGridLayout;
        pLayout->addLayout( pVectors );

        for ( int iLoopIndex = 0; iLoopIndex < 6; ++iLoopIndex )
        {
            const QString strName = QString( iLoopIndex < 3 ? 'U' : 'V' ) + QStringLiteral( "XYZ" ).at( iLoopIndex % 3 );
            auto pField = new CFaceValueField( this, 0, [this, iLoopIndex]( double dblValue, bool bContinuing )
                                               {
                                                   FaceValues Edit;
                                                   Edit.Axes[iLoopIndex] = dblValue;

                                                   emit projectionEdited( Edit, bContinuing );
                                               } );

            m_Axes[iLoopIndex] = pField;
            pField->setObjectName( "FaceAxis" + strName );
            pField->setAccessibleName( tr( "Texture axis %1" ).arg( strName ) );

            if ( iLoopIndex % 3 == 0 )
                pVectors->addWidget( new QLabel( iLoopIndex == 0 ? tr( "U axis" ) : tr( "V axis" ), this ), iLoopIndex / 3, 0 );

            pVectors->addWidget( pField, iLoopIndex / 3, iLoopIndex % 3 + 1 );
        }

        auto pShortcuts = new QHBoxLayout;
        pLayout->addLayout( pShortcuts );

        for ( const auto &[strLabel, Command, pszName] : { std::tuple{ tr( "Apply NULL" ), FaceAdjustment::NoDraw, "FaceNoDraw" },
                                                           std::tuple{ tr( "Random X shift" ), FaceAdjustment::RandomShiftU, "FaceRandomShiftU" },
                                                           std::tuple{ tr( "Random Y shift" ), FaceAdjustment::RandomShiftV, "FaceRandomShiftV" } } )
        {
            auto pButton = new QPushButton( strLabel, this );
            pButton->setObjectName( pszName );
            pShortcuts->addWidget( pButton );
            connect( pButton, &QPushButton::clicked, this, [this, Command]
                     {
                         emit adjustRequested( Command );
                     } );
        }

        m_pJustificationControls = new QWidget( this );

        auto pJustify = new QGridLayout( m_pJustificationControls );
        pJustify->setContentsMargins( 0, 0, 0, 0 );
        pJustify->setSpacing( 2 );
        pJustify->addWidget( new QLabel( tr( "Justify:" ), this ), 0, 0, 1, 3 );
        const auto fnJustifyButton = [&]( const char *pszName, const QString &strCaption, const QString &strDescription,
                                          int iRow, int iColumn, TextureJustify Direction )
        {
            auto pButton = new QPushButton( strCaption, m_pJustificationControls );
            pButton->setObjectName( pszName );
            pButton->setToolTip( strDescription );
            pButton->setAccessibleName( strDescription );
            pButton->setSizePolicy( QSizePolicy::Ignored, QSizePolicy::Fixed );
            pButton->setMinimumWidth( pButton->fontMetrics().horizontalAdvance( strCaption ) + 10 );
            pJustify->addWidget( pButton, iRow, iColumn );
            connect( pButton, &QPushButton::clicked, this, [this, Direction]
                     {
                         m_Justification = Direction;

                         emit adjustRequested( FaceAdjustment::Justify );
                     } );
        };

        fnJustifyButton( "JustifyFaceLeft", tr( "L" ), tr( "Justify left" ), 2, 0, TextureJustify::Left );
        fnJustifyButton( "JustifyFaceRight", tr( "R" ), tr( "Justify right" ), 2, 2, TextureJustify::Right );
        fnJustifyButton( "JustifyFaceTop", tr( "T" ), tr( "Justify top" ), 1, 1, TextureJustify::Top );
        fnJustifyButton( "JustifyFaceBottom", tr( "B" ), tr( "Justify bottom" ), 3, 1, TextureJustify::Bottom );
        fnJustifyButton( "JustifyFaceCenter", tr( "C" ), tr( "Center texture" ), 2, 1, TextureJustify::Center );

        auto pFit = new QPushButton( tr( "Fit" ), m_pJustificationControls );
        pFit->setObjectName( "FitFaceTexture" );
        pFit->setSizePolicy( QSizePolicy::Ignored, QSizePolicy::Fixed );
        pFit->setMinimumWidth( pFit->fontMetrics().horizontalAdvance( pFit->text() ) + 10 );
        pJustify->addWidget( pFit, 1, 0 );
        connect( pFit, &QPushButton::clicked, this, [this]
                 {
                     emit adjustRequested( FaceAdjustment::Fit );
                 } );

        auto pAlignmentRow = new QHBoxLayout;
        pLayout->insertLayout( 1, pAlignmentRow );
        pAlignmentRow->addWidget( m_pJustificationControls, 1 );

        m_pRotation = fnNumber( "FaceRotation", tr( "Rotation" ), 0, &FaceValues::Rotation );

        auto pRotationLabel = new QLabel( tr( "Rotation:" ), this );
        pRotationLabel->setBuddy( m_pRotation );
        pProjection->addWidget( pRotationLabel, 0, 3 );
        pProjection->addWidget( m_pRotation, 1, 3 );

        m_pTogether = new QCheckBox( tr( "Treat as one" ), this );
        m_pTogether->setObjectName( "JoinFaceAlignment" );

        m_pAlignmentControls = new QWidget( this );

        auto pAlign = new QGridLayout( m_pAlignmentControls );
        pAlign->setContentsMargins( 0, 0, 0, 0 );
        pAlign->setVerticalSpacing( 2 );
        pAlign->addWidget( new QLabel( tr( "Align:" ), this ), 0, 0, 1, 2 );
        const auto fnAlignment = [&]( const char *pszName, const QString &strCaption, FaceAdjustment Command, int iColumn )
        {
            auto pBox = new QCheckBox( strCaption, m_pAlignmentControls );
            pBox->setObjectName( pszName );
            pAlign->addWidget( pBox, 1, iColumn );
            connect( pBox, &QCheckBox::clicked, this, [this, Command]
                     {
                         emit adjustRequested( Command );
                     } );

            return pBox;
        };

        m_pWorld = fnAlignment( "WorldFaceAlignment", tr( "World" ), FaceAdjustment::WorldAlignment, 0 );
        m_pFace = fnAlignment( "PlaneFaceAlignment", tr( "Face" ), FaceAdjustment::FaceAlignment, 1 );
        pAlign->addWidget( m_pTogether, 2, 0, 1, 2 );
        pAlignmentRow->addWidget( m_pAlignmentControls, 1 );

        auto pUV = new QCheckBox( tr( "Show U/V axes" ), this );
        pUV->setObjectName( "ShowTextureAxes" );
        pUV->setToolTip( tr( "Red shows increasing U, green shows increasing V." ) );
        pAlign->addWidget( pUV, 3, 0, 1, 2 );

        auto pRotate = new QHBoxLayout;
        pRotate->addWidget( new QLabel( tr( "Rotate:" ), this ) );
        pLayout->insertLayout( 2, pRotate );

        for ( int iDegrees : { 0, 45, 60, 90 } )
        {
            auto pButton = new QPushButton( iDegrees ? QString::number( iDegrees ) : tr( "Reset" ), this );
            pButton->setObjectName( QString( "FaceRotate%1" ).arg( iDegrees ) );
            pButton->setSizePolicy( QSizePolicy::Ignored, QSizePolicy::Fixed );

            if ( iDegrees )
            {
                BindGestureTip( *pButton, "drag.reverse", tr( "Rotate by %1 degrees. Hold %2 to reverse." ).arg( iDegrees ).replace( "%2", "%1" ) );
                pRotate->addWidget( pButton, 1 );
            }
            else
                pProjection->addWidget( pButton, 2, 3 );

            connect( pButton, &QPushButton::clicked, this, [this, iDegrees]
                     {
                         const int iDelta = GestureActive( "drag.reverse", QApplication::keyboardModifiers() ) ? -iDegrees : iDegrees;

                         if ( m_bPainting )
                         {
                             m_pRotation->setValue( iDegrees ? m_pRotation->Setting().value_or( 0 ) + iDelta : 0 );

                             return;
                         }

                         FaceValues Edit;
                         Edit.Rotation = iDelta;
                         Edit.bRelativeRotation = iDegrees != 0;
                         emit projectionEdited( Edit, false );
                     } );
        }

        auto pRule = new QFrame;
        pRule->setFrameShape( QFrame::HLine );
        pLayout->addWidget( pRule );

        auto pGroupHeading = new QHBoxLayout;
        auto pGroupLabel = new QLabel( tr( "Texture group:" ), this );
        pGroupHeading->addWidget( pGroupLabel );

        m_pDimensions = new QLabel( this );
        m_pDimensions->setObjectName( "FaceTextureDimensions" );
        m_pDimensions->setAlignment( Qt::AlignCenter );
        pGroupHeading->addStretch();
        pLayout->addLayout( pGroupHeading );

        m_pGroups = new QComboBox( this );
        m_pGroups->setObjectName( "FaceTextureGroup" );
        m_pGroups->setSizeAdjustPolicy( QComboBox::AdjustToMinimumContentsLengthWithIcon );
        pGroupLabel->setBuddy( m_pGroups );
        pLayout->addWidget( m_pGroups );

        auto pMaterialLabel = new QLabel( tr( "Current texture:" ), this );
        pLayout->addWidget( pMaterialLabel );

        m_pMaterials = new QComboBox( this );
        m_pMaterials->setObjectName( "FaceCurrentTexture" );
        m_pMaterials->setEditable( true );
        m_pMaterials->setInsertPolicy( QComboBox::NoInsert );
        m_pMaterials->setSizeAdjustPolicy( QComboBox::AdjustToMinimumContentsLengthWithIcon );
        pMaterialLabel->setBuddy( m_pMaterials );
        pLayout->addWidget( m_pMaterials );
        connect( m_pGroups, &QComboBox::activated, this, &FaceInspector::textureGroupChosen );
        connect( m_pMaterials, &QComboBox::activated, this, [this]
                 {
                     emit textureChosen( m_pMaterials->currentText() );
                 } );
        connect( m_pMaterials->lineEdit(), &QLineEdit::editingFinished, this, [this]
                 {
                     if ( m_pMaterials->lineEdit()->isModified() )
                     {
                         m_pMaterials->lineEdit()->setModified( false );

                         emit textureChosen( m_pMaterials->currentText() );
                     }
                 } );

        auto pPainting = new QGridLayout;
        pPainting->setSpacing( 3 );
        pLayout->addLayout( pPainting );

        m_pHide = new QPushButton( tr( "Hide mask" ), this );
        m_pHide->setCheckable( true );
        m_pHide->setObjectName( "HideFaceHighlight" );
        pPainting->addWidget( m_pPreview, 0, 0, 6, 1 );
        pPainting->setRowStretch( 3, 1 );
        pPainting->addWidget( m_pDimensions, 4, 1 );
        pPainting->addWidget( m_pHide, 5, 1 );
        connect( m_pHide, &QPushButton::toggled, this, [this]( bool bHide )
                 {
                     emit highlightChanged( !bHide );
                 } );

        auto pApply = new QPushButton( tr( "Apply" ), this );
        pApply->setObjectName( "ApplyFaceValues" );
        pPainting->addWidget( pApply, 2, 1 );
        connect( pApply, &QPushButton::clicked, this, [this]
                 {
                     emit adjustRequested( FaceAdjustment::Values );
                 } );

        auto pBrowse = new QPushButton( tr( "Browse..." ), this );
        pBrowse->setObjectName( "FaceBrowseTextures" );
        pPainting->addWidget( pBrowse, 0, 1 );
        connect( pBrowse, &QPushButton::clicked, this, &FaceInspector::browseTexturesRequested );

        auto pReplace = new QPushButton( tr( "Replace..." ), this );
        pReplace->setObjectName( "FaceReplaceTextures" );
        pPainting->addWidget( pReplace, 1, 1 );
        connect( pReplace, &QPushButton::clicked, this, &FaceInspector::replaceTexturesRequested );

        m_pMode = new QPushButton( this );
        m_pMode->setObjectName( "FaceClickMode" );

        auto pModes = new QMenu( m_pMode );
        m_pMode->setMenu( pModes );

        const auto fnMode = [&]( const QString &strName, const QString &strShortcut )
        {
            auto pAction = pModes->addAction( strName );
            pAction->setCheckable( true );
            BindShortcut( strShortcut, *pAction );
            addAction( pAction );
            const auto Mode = static_cast<FaceClickMode>( pModes->actions().size() - 1 );

            connect( pAction, &QAction::triggered, this, [this, Mode]
                     {
                         emit clickModeChanged( Mode );
                     } );
        };

        fnMode( tr( "Lift+Select" ), "face.liftSelect" );
        fnMode( tr( "Lift Values" ), "face.lift" );
        fnMode( tr( "Select" ), "face.select" );
        fnMode( tr( "Apply Texture" ), "face.material" );
        fnMode( tr( "Apply (texture + values)" ), "face.values" );
        fnMode( tr( "Apply (texture + axes + values)" ), "face.axes" );
        fnMode( tr( "NULL to Selected" ), "face.nullSelected" );
        fnMode( tr( "NULL to Unselected" ), "face.nullUnselected" );
        fnMode( tr( "Align to View" ), "face.alignView" );

        m_pMode->setSizePolicy( QSizePolicy::Ignored, QSizePolicy::Fixed );
        pLayout->addWidget( m_pMode );

        for ( auto pButton : findChildren<QPushButton *>() )
            pButton->setFixedHeight( EditorButtonHeight( *pButton ) );
    }

    void FaceInspector::SetTextureModels( QAbstractItemModel *pGroups, QAbstractItemModel *pMaterials )
    {
        m_pGroups->setModel( pGroups );
        m_pMaterials->setModel( pMaterials );
    }

    void FaceInspector::SetCurrentTexture( const QString &strName, const QImage &Image, int iGroupIndex )
    {
        const QSignalBlocker QuietMaterials( m_pMaterials );
        const QSignalBlocker QuietGroups( m_pGroups );
        m_pGroups->setCurrentIndex( iGroupIndex );

        if ( m_pMaterials->currentText() != strName )
            m_pMaterials->setEditText( strName );

        if ( Image.isNull() )
        {
            m_pPreview->clear();
            m_pDimensions->clear();
        }
        else
        {
            const auto Scaled = Image.scaled( m_pPreview->contentsRect().size(), Qt::KeepAspectRatio );
            m_pPreview->setPixmap( QPixmap::fromImage( Scaled ) );
            m_pDimensions->setText( tr( "%1x%2" ).arg( Image.width() ).arg( Image.height() ) );
        }
    }

    FaceValues FaceInspector::Values() const
    {
        FaceValues Values{ m_pShiftU->Setting(), m_pShiftV->Setting(), m_pScaleU->Setting(), m_pScaleV->Setting(), m_pRotation->Setting() };

        for ( std::size_t iLoopIndex = 0; iLoopIndex < m_Axes.size(); ++iLoopIndex )
            Values.Axes[iLoopIndex] = m_Axes[iLoopIndex]->EditedSetting();

        return Values;
    }

    bool FaceInspector::Together() const
    {
        return m_pTogether->isChecked();
    }

    void FaceInspector::Synchronize( FaceClickMode Mode, bool bHighlight, const FaceSheet_t &Sheet, bool bResetValues )
    {
        const QSignalBlocker QuietHighlight( m_pHide );
        const auto Actions = m_pMode->menu()->actions();
        auto pCurrent = Actions.at( static_cast<int>( Mode ) );

        for ( auto pAction : Actions )
        {
            pAction->setEnabled( isEnabled() );
            pAction->setChecked( pAction == pCurrent );
        }

        m_pMode->setText( tr( "Mode: %1" ).arg( pCurrent->text() ) );
        m_pMode->setToolTip( pCurrent->text() );
        m_pHide->setChecked( !bHighlight );
        setAccessibleDescription( Sheet.iSelected ? tr( "%1 faces selected" ).arg( Sheet.iSelected )
                                  : Sheet.bLifted ? tr( "Lifted face" )
                                                  : tr( "No faces selected" ) );
        m_pJustificationControls->setEnabled( Sheet.iSelected != 0 );
        m_pWorld->setEnabled( Sheet.iSelected != 0 );
        m_pFace->setEnabled( Sheet.iSelected != 0 );
        m_pTogether->setEnabled( Sheet.iSelected != 0 );

        // Peter: In paint modes the fields describe the next click. Typing must not edit the donor.
        m_bPainting = PaintsFaceValues( Mode );
        const bool bLiveEdit = Sheet.iSelected != 0 && !m_bPainting;
        m_pShiftU->Synchronize( Sheet.Values.OffsetU, bResetValues, bLiveEdit );
        m_pShiftV->Synchronize( Sheet.Values.OffsetV, bResetValues, bLiveEdit );
        m_pScaleU->Synchronize( Sheet.Values.ScaleU, bResetValues, bLiveEdit );
        m_pScaleV->Synchronize( Sheet.Values.ScaleV, bResetValues, bLiveEdit );
        m_pRotation->Synchronize( Sheet.Values.Rotation, bResetValues, bLiveEdit );

        for ( std::size_t iLoopIndex = 0; iLoopIndex < m_Axes.size(); ++iLoopIndex )
            m_Axes[iLoopIndex]->Synchronize( Sheet.Values.Axes[iLoopIndex], bResetValues, bLiveEdit );

        const auto fnSetAlignment = [&]( QCheckBox *pBox, std::size_t nCount )
        {
            const bool bMixed = nCount != 0 && nCount != Sheet.iSelected;
            pBox->setTristate( bMixed );
            pBox->setCheckState( bMixed ? Qt::PartiallyChecked : nCount ? Qt::Checked
                                                                        : Qt::Unchecked );
        };

        fnSetAlignment( m_pWorld, Sheet.iWorldAligned );
        fnSetAlignment( m_pFace, Sheet.iFaceAligned );
    }
}
