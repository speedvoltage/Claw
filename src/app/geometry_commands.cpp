#include "control_sizes.h"
#include "keyboard_shortcuts.h"
#include "main_window.h"

#include "map_views.h"
#include "map_window.h"

#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QFontDialog>
#include <QFontInfo>
#include <QLineEdit>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QScrollArea>
#include <QScrollBar>
#include <QMetaProperty>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStatusBar>
#include <QVBoxLayout>

#include <algorithm>

namespace claw
{

namespace
{

constexpr double DISTANCE_LIMIT = 65536;

class CCompactDecimalField final : public DecimalField
{
protected:
    QString textFromValue( double dblValue ) const override
    {
        QString strText = DecimalField::textFromValue( dblValue );
        const auto strZero = locale().zeroDigit();
        const auto strTenths = locale().decimalPoint() + strZero;

        while ( strText.endsWith( strZero ) && !strText.endsWith( strTenths ) )
            strText.chop( strZero.size() );

        return strText;
    }
};

QDoubleSpinBox *GetDecimalField( QFormLayout &Form, const QString &strLabel, const char *pszName, double dblValue,
                                 double dblMinimum, double dblMaximum, int iDecimals = 3 )
{
    DecimalField *pField = iDecimals == 6 ? new DecimalField : new CCompactDecimalField;
    pField->setObjectName( pszName );
    pField->setDecimals( iDecimals );
    pField->setRange( dblMinimum, dblMaximum );
    pField->setValue( dblValue );
    Form.addRow( strLabel, pField );

    return pField;
}

QSpinBox *GetIntegerField( QFormLayout &Form, const QString &strLabel, const char *pszName, int iMin, int iMax, int iValue )
{
    auto pSpin = new IntegerField;
    pSpin->setObjectName( pszName );
    pSpin->setRange( iMin, iMax );
    pSpin->setValue( iValue );
    Form.addRow( strLabel, pSpin );

    return pSpin;
}

QDialogButtonBox *AddDialogButtons( QDialog &Dialog, QVBoxLayout &Layout )
{
    auto pButtons = new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &Dialog );
    Layout.addWidget( pButtons );
    QObject::connect( pButtons, &QDialogButtonBox::accepted, &Dialog, &QDialog::accept );
    QObject::connect( pButtons, &QDialogButtonBox::rejected, &Dialog, &QDialog::reject );

    return pButtons;
}

}

class CPrimitivePanel final : public QScrollArea
{
public:
    explicit CPrimitivePanel( CEditorSettings &Settings )
        : m_Settings( Settings )
    {
        setObjectName( "PrimitiveSettings" );
        setWidgetResizable( true );
        setHorizontalScrollBarPolicy( Qt::ScrollBarAlwaysOff );
        setFrameShape( QFrame::NoFrame );
        setSizePolicy( QSizePolicy::Ignored, QSizePolicy::Maximum );

        auto pContents = new QWidget;
        m_pLayout = new QVBoxLayout( pContents );
        m_pLayout->setContentsMargins( 0, 0, 0, 0 );
        m_pLayout->setSpacing( ROW_GAP );
        m_pLayout->setAlignment( Qt::AlignTop );
        setWidget( pContents );

        m_pForm = new QFormLayout;
        Compact( *m_pForm );
        m_pLayout->addLayout( m_pForm );
    }

    QSize sizeHint() const override
    {
        return { 0, 7 * EditorButtonHeight( *this ) + 6 * ROW_GAP };
    }

    QSize minimumSizeHint() const override
    {
        return { 0, 2 * EditorButtonHeight( *this ) + ROW_GAP };
    }

    QFormLayout &Form()
    {
        return *m_pForm;
    }

    void Bind( BrushEditing *pEditing, BlockShape Shape, QLabel *pCountLabel, QPushButton *pCreate, QPushButton *pCancel )
    {
        if ( m_pEditing == pEditing && m_Shape == Shape && m_pPage )
            return;

        delete m_pPage;
        m_pPage = nullptr;
        m_bPendingSave = false;
        m_pEditing = pEditing;
        m_Shape = Shape;

        if ( !pEditing )
            return;

        QScopedValueRollback Binding( m_bBinding, true );
        m_pPage = new QWidget;
        m_pLayout->addWidget( m_pPage );
        auto pForm = new QFormLayout( m_pPage );
        Compact( *pForm );

        if ( Shape == BlockShape::Text )
            AddTextFields( *pForm, *pEditing );
        else if ( Shape == BlockShape::Arch )
            AddArchFields( *pForm, *pEditing );
        else if ( Shape == BlockShape::Torus )
            AddTorusFields( *pForm, *pEditing );
        else if ( Shape >= BlockShape::Stairs && Shape <= BlockShape::CurvedRamp )
            AddStairFields( *pForm, *pEditing );
        else if ( Shape == BlockShape::Polygon )
        {
            auto pHint = new QLabel( tr( "Place corners in a view. Close the outline to adjust the bounds." ) );
            pHint->setWordWrap( true );
            pHint->setSizePolicy( QSizePolicy::Ignored, QSizePolicy::Preferred );
            pForm->addRow( pHint );
        }

        if ( Shape != BlockShape::Text && Shape != BlockShape::Polygon && Shape != BlockShape::Torus && Shape != BlockShape::CurvedRamp && Shape != BlockShape::CurvedStairs )
            AddDimensions( *pForm, *pEditing );

        if ( pCountLabel )
        {
            auto Labels = m_pPage->findChildren<QLabel *>( QString(), Qt::FindDirectChildrenOnly );
            Labels.append( pCountLabel );
            int nWidth = 0;

            for ( auto *pLabel : Labels )
                nWidth = std::max( nWidth, pLabel->sizeHint().width() );

            for ( auto *pLabel : Labels )
                pLabel->setMinimumWidth( nWidth );
        }

        for ( auto pField : m_pPage->findChildren<QAbstractSpinBox *>() )
        {
            pField->setSizePolicy( QSizePolicy::Ignored, QSizePolicy::Fixed );
            pField->setMinimumWidth( fontMetrics().horizontalAdvance( "0000" ) + 20 );
            pField->setMinimumHeight( EditorButtonHeight( *this ) );
        }

        const auto fnRefresh = [=, this]
        {
            const bool bOutline = m_pEditing->DrawingPolygon();
            pCreate->setEnabled( m_pEditing->CanCreatePrimitive() );
            pCancel->setEnabled( m_pEditing->HasDraft() || bOutline );

            if ( m_bPendingSave && m_pEditing->GetBlockShape() == m_Shape && m_pEditing->CanCreatePrimitive() )
                SaveFields();
        };

        connect( pEditing, &BrushEditing::changed, m_pPage, fnRefresh );
        fnRefresh();
        verticalScrollBar()->setValue( 0 );
    }

private:
    static constexpr int ROW_GAP = 3;

    static void Compact( QFormLayout &Form )
    {
        Form.setContentsMargins( 0, 0, 0, 0 );
        Form.setSpacing( ROW_GAP );
        Form.setRowWrapPolicy( QFormLayout::DontWrapRows );
        Form.setFieldGrowthPolicy( QFormLayout::AllNonFixedFieldsGrow );
        Form.setFormAlignment( Qt::AlignTop );
    }

    void AddDimensions( QFormLayout &Form, BrushEditing &Editing )
    {
        const auto pWidth = GetDecimalField( Form, tr( "Width" ), "PrimitiveWidth", 0, 0, DISTANCE_LIMIT );
        const auto pLength = GetDecimalField( Form, tr( "Length" ), "PrimitiveLength", 0, 0, DISTANCE_LIMIT );
        const auto pHeight = GetDecimalField( Form, tr( "Height" ), "PrimitiveHeight", 0, -DISTANCE_LIMIT, DISTANCE_LIMIT );
        const auto fnSize = [&Editing]
        {
            const auto &Overlay = Editing.Overlay();
            const auto Box = Overlay.GridBounds.value_or( Overlay.Bounds.value_or( Bounds_t{} ) );
            auto Size = Box.vecMaxs - Box.vecMins;

            if ( Editing.DrawingCameraBlock() )
                Size.dblZ = Box.vecMaxs.dblZ + Box.vecMins.dblZ;

            return Size;
        };

        const auto fnRefresh = [=, &Editing]
        {
            const bool bBounds = Editing.HasDraft() && Editing.Overlay().Bounds;
            const auto Size = fnSize();

            for ( auto pField : { pWidth, pLength, pHeight } )
                pField->setEnabled( bBounds && !Editing.PointerDown() );

            const QSignalBlocker Width( pWidth );
            const QSignalBlocker Length( pLength );
            const QSignalBlocker Height( pHeight );
            pWidth->setValue( bBounds ? Size.dblX : 0 );
            pLength->setValue( bBounds ? Size.dblY : 0 );
            pHeight->setValue( bBounds ? Size.dblZ : 0 );
        };

        for ( auto pField : { pWidth, pLength, pHeight } )
        {
            pField->setToolTip( tr( "Draft size in Hammer units along the construction axes." ) );

            if ( pField != pHeight )
                pField->setSpecialValueText( tr( "-" ) );

            connect( pField, &QDoubleSpinBox::valueChanged, m_pPage, [=, &Editing]
                     {
                         auto Size = fnSize();

                         if ( pField == pWidth )
                             Size.dblX = pWidth->value();
                         else if ( pField == pLength )
                             Size.dblY = pLength->value();
                         else
                             Size.dblZ = pHeight->value();

                         if ( !Editing.ResizeDraft( Size ) )
                             fnRefresh();
                     } );
        }

        connect( &Editing, &BrushEditing::changed, m_pPage, fnRefresh );
        fnRefresh();
    }

    QString SettingsKey() const
    {
        return QStringLiteral( "Primitives/%1" ).arg( int( m_Shape ) );
    }

    void RestoreFields()
    {
        const auto Record = m_Settings.Value( SettingsKey() ).toMap();

        for ( auto pField : m_pPage->findChildren<QWidget *>( QString(), Qt::FindDirectChildrenOnly ) )
            if ( Record.contains( pField->objectName() ) )
                pField->setProperty( pField->metaObject()->userProperty().name(), Record.value( pField->objectName() ) );
    }

    void SaveFields()
    {
        if ( m_bBinding )
            return;

        m_bPendingSave = m_pEditing->HasDraft() && !m_pEditing->CanCreatePrimitive();

        if ( m_bPendingSave )
            return;

        QVariantMap Record;

        for ( auto pField : m_pPage->findChildren<QWidget *>( QString(), Qt::FindDirectChildrenOnly ) )
        {
            if ( pField->objectName() == "TextFont" )
                Record.insert( "typeface", pField->property( "typeface" ) );

            if ( pField->objectName().isEmpty() || ( m_Shape != BlockShape::Text && pField->objectName().startsWith( "Primitive" ) ) )
                continue;

            const auto Property = pField->metaObject()->userProperty();

            if ( Property.isValid() )
                Record.insert( pField->objectName(), Property.read( pField ) );
        }

        m_Settings.SetValue( SettingsKey(), Record );
    }

    void AddTextFields( QFormLayout &Form, BrushEditing &Editing )
    {
        const TextParameters_t Defaults;
        const auto Record = m_Settings.Value( SettingsKey() ).toMap();
        auto pText = new QLineEdit( Defaults.strText );
        pText->setObjectName( "PrimitiveText" );
        pText->installEventFilter( this );
        Form.addRow( tr( "Text" ), pText );

        auto pFont = new QPushButton;
        pFont->setObjectName( "TextFont" );
        Form.addRow( tr( "Font" ), pFont );
        auto pMode = new QComboBox;
        pMode->setObjectName( "TextSizing" );
        pMode->addItems( { tr( "Fit to Box" ), tr( "Fixed Height" ) } );
        Form.addRow( tr( "Sizing" ), pMode );

        auto pKeep = new QCheckBox( tr( "Keep proportions" ) );
        pKeep->setObjectName( "TextProportions" );
        pKeep->setChecked( Defaults.bKeepProportions );
        Form.addRow( pKeep );
        auto pHeight = GetDecimalField( Form, tr( "Height" ), "TextHeight", Defaults.dblHeight, 0.01, DISTANCE_LIMIT );
        pHeight->setToolTip( tr( "Capital letter height in Hammer units." ) );
        auto pDepth = GetDecimalField( Form, tr( "Depth" ), "TextDepth", Defaults.dblDepth, 0.01, DISTANCE_LIMIT );
        pDepth->setToolTip( tr( "Distance perpendicular to the drawing plane in Hammer units." ) );
        auto pSpacing = GetDecimalField( Form, tr( "Spacing" ), "TextSpacing", Defaults.dblSpacing, 0, DISTANCE_LIMIT );
        pSpacing->setToolTip( tr( "Additional letter spacing in Hammer units." ) );
        auto pQuality = new QComboBox;
        pQuality->setObjectName( "TextCurves" );
        pQuality->addItems( { tr( "Coarse" ), tr( "Medium" ), tr( "Fine" ) } );
        pQuality->setCurrentIndex( int( Defaults.Quality ) );
        Form.addRow( tr( "Curves" ), pQuality );

        QWidget *Fields[] = { pText, pFont, pMode, pQuality };

        for ( auto pField : Fields )
        {
            pField->setSizePolicy( QSizePolicy::Ignored, QSizePolicy::Fixed );
            pField->setMinimumHeight( EditorButtonHeight( *this ) );
        }

        RestoreFields();
        const auto fnFont = [pFont]( const QFont &Font )
        {
            const QFontInfo Info( Font );
            const auto strStyle = Info.styleName().isEmpty() && Info.bold() ? tr( "Bold" ) : Info.styleName();
            const auto strName = ( Info.family() + " " + strStyle ).trimmed();
            pFont->setProperty( "typeface", Font );
            pFont->setToolTip( strName );
            pFont->setText( pFont->fontMetrics().elidedText( strName, Qt::ElideRight, pFont->fontMetrics().horizontalAdvance( "Arial Bold..." ) ) );
        };

        fnFont( Record.value( "typeface", Defaults.Font ).value<QFont>() );
        const auto fnUpdate = [=, this, &Editing, &Form]
        {
            TextParameters_t Settings;
            Settings.strText = pText->text();
            Settings.Font = pFont->property( "typeface" ).value<QFont>();
            Settings.bFixedHeight = pMode->currentIndex() == 1;
            Settings.bKeepProportions = pKeep->isChecked();
            Settings.dblHeight = pHeight->value();
            Settings.dblDepth = pDepth->value();
            Settings.dblSpacing = pSpacing->value();
            Settings.Quality = TextQuality( pQuality->currentIndex() );
            Form.setRowVisible( pKeep, !Settings.bFixedHeight );
            Form.setRowVisible( pHeight, Settings.bFixedHeight );
            Editing.SetTextParameters( Settings );

            if ( !Settings.strText.trimmed().isEmpty() && Settings.strText.size() <= MAX_TEXT_LENGTH )
                SaveFields();
        };

        fnUpdate();
        connect( pText, &QLineEdit::textChanged, m_pPage, fnUpdate );
        connect( pFont, &QPushButton::clicked, m_pPage, [=, this]
                 {
                     bool bChosen = false;
                     const QPointer<QWidget> Page = m_pPage;
                     const auto Font = QFontDialog::getFont( &bChosen, pFont->property( "typeface" ).value<QFont>(), this, tr( "Text font" ), QFontDialog::ScalableFonts );

                     if ( bChosen && Page )
                     {
                         fnFont( Font );
                         fnUpdate();
                     }
                 } );
        connect( pKeep, &QCheckBox::toggled, m_pPage, fnUpdate );
        connect( pMode, &QComboBox::currentIndexChanged, m_pPage, fnUpdate );
        connect( pQuality, &QComboBox::currentIndexChanged, m_pPage, fnUpdate );

        for ( auto pField : { pHeight, pDepth, pSpacing } )
            connect( pField, &QDoubleSpinBox::valueChanged, m_pPage, fnUpdate );
    }

    void keyPressEvent( QKeyEvent *pEvent ) override
    {
        if ( m_pEditing && ShortcutMatches( "viewport.cancel", *pEvent ) && ( m_pEditing->HasDraft() || m_pEditing->DrawingPolygon() ) )
        {
            m_pEditing->Cancel();
            pEvent->accept();

            return;
        }

        QScrollArea::keyPressEvent( pEvent );
    }

    bool eventFilter( QObject *pObject, QEvent *pEvent ) override
    {
        if ( pEvent->type() == QEvent::ShortcutOverride && qobject_cast<QLineEdit *>( pObject ) )
        {
            pEvent->accept();

            return true;
        }

        return QScrollArea::eventFilter( pObject, pEvent );
    }

    void AddStairFields( QFormLayout &Form, BrushEditing &Editing )
    {
        const StairParameters_t S;
        const bool bCurved = m_Shape == BlockShape::CurvedStairs || m_Shape == BlockShape::CurvedRamp;
        auto pCount = GetIntegerField( Form, bCurved ? tr( "Segments" ) : tr( "Steps" ), "StairCount", 1, 128, S.nSteps );
        auto pWidth = GetDecimalField( Form, tr( "Path width" ), "StairWidth", S.dblWidth, 0.01, DISTANCE_LIMIT );
        auto pStart = GetDecimalField( Form, tr( "Start angle" ), "StairStart", S.dblStart, -360, 360 );
        auto pTurn = GetDecimalField( Form, tr( "Turn angle" ), "StairTurn", S.dblTurn, -1440, 1440 );
        auto pOpen = new QCheckBox( tr( "Open underneath" ) );
        auto pReverse = new QCheckBox( tr( "Reverse climb" ) );
        pOpen->setObjectName( "StairOpen" );
        pReverse->setObjectName( "StairReverse" );
        pOpen->setChecked( S.bOpen );
        pReverse->setChecked( S.bReverse );
        Form.addRow( pOpen );
        auto pThickness = GetDecimalField( Form, tr( "Thickness" ), "StairThickness", S.dblThickness, 0.01, DISTANCE_LIMIT );
        Form.addRow( pReverse );
        pThickness->setEnabled( S.bOpen );
        Form.setRowVisible( pCount, m_Shape != BlockShape::Ramp );

        for ( auto pField : { pWidth, pStart, pTurn } )
            Form.setRowVisible( pField, bCurved );

        RestoreFields();
        const auto fnUpdate = [=, this, &Editing]
        {
            pThickness->setEnabled( pOpen->isChecked() );
            Editing.SetStairParameters( { pCount->value(), pWidth->value(), pStart->value(), pTurn->value(), pThickness->value(), pOpen->isChecked(), pReverse->isChecked() } );

            const double dblTurn = std::abs( pTurn->value() );

            if ( !bCurved || ( dblTurn >= 1 && dblTurn < 180 * pCount->value() && ( dblTurn <= 360 || pOpen->isChecked() ) ) )
                SaveFields();
        };

        fnUpdate();
        connect( pCount, &QSpinBox::valueChanged, this, fnUpdate );
        connect( pOpen, &QCheckBox::toggled, this, fnUpdate );
        connect( pReverse, &QCheckBox::toggled, this, fnUpdate );

        for ( auto pField : { pWidth, pStart, pTurn, pThickness } )
            connect( pField, &QDoubleSpinBox::valueChanged, this, fnUpdate );
    }

    void AddArchFields( QFormLayout &Form, BrushEditing &Editing )
    {
        ArchParameters_t S;
        S.bStretchToBounds = Editing.ArchParameters().bStretchToBounds;
        auto pSegments = GetIntegerField( Form, tr( "Segments" ), "ArchSegments", 1, int( CBrush::MAX_FACES ), int( S.nSegments ) );
        auto pWall = GetDecimalField( Form, tr( "Width" ), "ArchWallThickness", S.dblWallThickness, -DISTANCE_LIMIT, DISTANCE_LIMIT );
        pWall->setToolTip( tr( "Positive thickness extends inward. Negative thickness extends outward." ) );
        auto pStart = GetDecimalField( Form, tr( "Start (°)" ), "ArchStartDegrees", S.dblStartDegrees, -360, 360 );
        auto pSweep = GetDecimalField( Form, tr( "Arc (°)" ), "ArchSweepDegrees", S.dblSweepDegrees, -360, 360 );
        auto pRise = GetDecimalField( Form, tr( "Rise / step" ), "ArchRisePerSegment", S.dblRisePerSegment, -DISTANCE_LIMIT, DISTANCE_LIMIT );
        auto pStretch = new QCheckBox( tr( "Stretch to bounds" ) );
        pStretch->setObjectName( "ArchStretchToBounds" );
        pStretch->setChecked( S.bStretchToBounds );
        Form.addRow( pStretch );

        RestoreFields();
        const auto fnChanged = [=, this, &Editing]
        {
            Editing.SetArchParameters( { std::size_t( pSegments->value() ), pWall->value(), pStart->value(), pSweep->value(),
                                         pRise->value(), pStretch->isChecked() } );

            if ( pSweep->value() != 0 && std::abs( pSweep->value() ) < 180 * pSegments->value() && pWall->value() != 0 )
                SaveFields();
        };

        fnChanged();
        connect( pSegments, &QSpinBox::valueChanged, &Editing, fnChanged );

        for ( auto pField : { pWall, pStart, pSweep, pRise } )
            connect( pField, &QDoubleSpinBox::valueChanged, &Editing, fnChanged );

        connect( pStretch, &QCheckBox::toggled, &Editing, fnChanged );
        connect( &Editing, &BrushEditing::changed, pStretch, [pStretch, &Editing]
                 {
                     const QSignalBlocker Quiet( pStretch );
                     pStretch->setChecked( Editing.ArchParameters().bStretchToBounds );
                 } );
    }

    void AddTorusFields( QFormLayout &Form, BrushEditing &Editing )
    {
        const TorusParameters_t S;
        auto pSegments = GetIntegerField( Form, tr( "Segments" ), "TorusSegments", 1, 32, int( S.nSegments ) );
        auto pSweep = GetDecimalField( Form, tr( "Sweep (°)" ), "TorusSweepDegrees", S.dblSweepDegrees, -360, 360 );
        pSweep->setToolTip( tr( "A full turn closes the ring. Smaller angles leave the tube ends exposed." ) );
        auto pSides = GetIntegerField( Form, tr( "Tube sides" ), "TorusSides", 3, 16, int( S.nSides ) );
        auto pWidth = GetDecimalField( Form, tr( "Width (%)" ), "TorusTubePercent", S.dblTubePercent, 1, 99, 1 );
        pWidth->setToolTip( tr( "Tube diameter as a percentage of the ring's outer radius." ) );

        auto pHollow = new QCheckBox( tr( "Hollow tube" ) );
        pHollow->setObjectName( "TorusHollow" );
        pHollow->setChecked( S.bHollow );
        Form.addRow( pHollow );

        auto pWall = GetDecimalField( Form, tr( "Wall" ), "TorusWallThickness", S.dblWallThickness, 1, DISTANCE_LIMIT );
        pWall->setEnabled( S.bHollow );

        auto pTriangulate = new QCheckBox( tr( "Triangulate faces" ) );
        pTriangulate->setObjectName( "TorusTriangulate" );
        pTriangulate->setChecked( S.bTriangulate );
        pTriangulate->setToolTip( tr( "Add editable diagonals to each brush face. The brush count stays the same." ) );
        Form.addRow( pTriangulate );

        RestoreFields();
        const auto fnChanged = [=, this, &Editing]
        {
            pWall->setEnabled( pHollow->isChecked() );
            Editing.SetTorusParameters( { std::size_t( pSegments->value() ), std::size_t( pSides->value() ),
                                          pWidth->value(), pHollow->isChecked(), pWall->value(), pSweep->value(),
                                          pTriangulate->isChecked() } );

            if ( pSweep->value() != 0 && std::abs( pSweep->value() ) < 180 * pSegments->value() && pWall->value() != 0 )
                SaveFields();
        };

        fnChanged();
        connect( pSegments, &QSpinBox::valueChanged, &Editing, fnChanged );
        connect( pSweep, &QDoubleSpinBox::valueChanged, &Editing, fnChanged );
        connect( pSides, &QSpinBox::valueChanged, &Editing, fnChanged );
        connect( pWidth, &QDoubleSpinBox::valueChanged, &Editing, fnChanged );
        connect( pHollow, &QCheckBox::toggled, &Editing, fnChanged );
        connect( pWall, &QDoubleSpinBox::valueChanged, &Editing, fnChanged );
        connect( pTriangulate, &QCheckBox::toggled, &Editing, fnChanged );
    }

    CEditorSettings &m_Settings;
    QVBoxLayout *m_pLayout{};
    QFormLayout *m_pForm{};
    QWidget *m_pPage{};
    QPointer<BrushEditing> m_pEditing;
    BlockShape m_Shape{};
    bool m_bBinding{};
    bool m_bPendingSave{};
};

namespace
{

class CVertexScaleDialog final : public QDialog
{
public:
    CVertexScaleDialog( BrushEditing &Editing, QWidget *pParent )
        : QDialog( pParent, Qt::Tool ), m_pEditing( &Editing )
    {
        setAttribute( Qt::WA_DeleteOnClose );
        setObjectName( "VertexScaleDialog" );
        setWindowTitle( tr( "Scale" ) );

        auto pLayout = new QFormLayout( this );
        pLayout->setSizeConstraint( QLayout::SetFixedSize );
        m_pFactor = new CCompactDecimalField;
        m_pFactor->setObjectName( "VertexScaleFactor" );
        m_pFactor->setDecimals( 4 );
        m_pFactor->setRange( -1024, 1024 );
        m_pFactor->setSingleStep( 0.1 );
        m_pFactor->setValue( 1 );
        BindGestureTip( *m_pFactor, "dialog.scale", tr( "Changes apply immediately. %1 or Escape closes Scale." ) );

        auto pCaption = new QLabel( tr( "&Scale:" ) );
        pCaption->setBuddy( m_pFactor );
        pLayout->addRow( pCaption );
        pLayout->addRow( m_pFactor );

        auto pAxes = new QHBoxLayout;
        const std::array Labels{ QStringLiteral( "X" ), QStringLiteral( "Y" ), QStringLiteral( "Z" ) };

        for ( int iLoopIndex : { 2, 1, 0 } )
        {
            m_Locks[iLoopIndex] = new QCheckBox( Labels[iLoopIndex] );
            m_Locks[iLoopIndex]->setObjectName( "VertexScaleLock" + Labels[iLoopIndex] );
            m_Locks[iLoopIndex]->setAccessibleName( tr( "Lock %1 axis" ).arg( Labels[iLoopIndex] ) );
            m_Locks[iLoopIndex]->setToolTip( tr( "Keep the original %1 coordinate" ).arg( Labels[iLoopIndex] ) );
            pAxes->addWidget( m_Locks[iLoopIndex] );
            connect( m_Locks[iLoopIndex], &QCheckBox::toggled, this, &CVertexScaleDialog::ApplyScale );
        }

        pLayout->addRow( tr( "Lock:" ), pAxes );
        connect( m_pFactor, &QDoubleSpinBox::valueChanged, this, &CVertexScaleDialog::ApplyScale );
        connect( &Editing, &BrushEditing::vertexScaleTargetChanged, this, [this]
                 {
                     const QSignalBlocker Quiet( m_pFactor );
                     m_pFactor->setValue( 1 );
                     m_pFactor->setEnabled( m_pEditing->HasVertexSelection() );
                 } );
        auto pApply = new QShortcut( this );
        BindShortcut( "dialog.scale", *pApply );
        pApply->setContext( Qt::WidgetWithChildrenShortcut );
        connect( pApply, &QShortcut::activated, this, &QDialog::accept );

        connect( &Editing, &BrushEditing::changed, this, [this]
                 {
                     if ( !m_bFinishing && !m_pEditing->VertexScaleActive() )
                         QDialog::done( Rejected );
                 } );
        connect( &Editing, &QObject::destroyed, this, [this]
                 {
                     QDialog::done( Rejected );
                 } );

        m_pFactor->setFocus();
        m_pFactor->selectAll();
    }

    void done( int iResult ) override
    {
        if ( m_bFinishing )
            return;

        const QScopedValueRollback Guard( m_bFinishing, true );

        if ( m_pEditing && m_pEditing->VertexScaleActive() )
        {
            if ( iResult == Accepted )
                m_pFactor->interpretText();

            m_pEditing->EndVertexScale();
        }

        QDialog::done( iResult );
    }

private:
    void ApplyScale()
    {
        if ( m_pEditing )
            m_pEditing->SetVertexScale( m_pFactor->value(), { m_Locks[0]->isChecked(), m_Locks[1]->isChecked(),
                                                              m_Locks[2]->isChecked() } );
    }

    QPointer<BrushEditing> m_pEditing;
    QDoubleSpinBox *m_pFactor;
    std::array<QCheckBox *, 3> m_Locks{};
    bool m_bFinishing{};
};

}

void CMainWindow::InitializeGeometryCommands( QMenu *pMenu, QMenu *pAdditional )
{
    auto pGeometry = pAdditional->addMenu( "Geometry" );
    m_pCycleClip = MapAction( pGeometry, "Cycle Clip Sides", {}, []( CMapWindow &Window )
                              {
                                  Window.Map()->Editing.CycleGeometryMode();
                              } );

    m_pThreePointClip = MapAction( pGeometry, "Three-point clipping", {}, []( CMapWindow &Window )
                                   {
                                       Window.Map()->Editing.ToggleCameraClipPoints();
                                   } );
    m_pThreePointClip->setCheckable( true );

    m_pCycleVertex = MapAction( pGeometry, "Cycle Vertex Handles", {}, []( CMapWindow &Window )
                                {
                                    Window.Map()->Editing.CycleGeometryMode();
                                } );

    m_pCarve = MapAction( pMenu, "Carve", QKeySequence( "Ctrl+Shift+C" ), [this]( CMapWindow &Window )
                          {
                              auto &Map = *Window.Map();
                              QString strReason;

                              if ( !Map.Editing.CarveSelection( Map.Hidden, &strReason ) )
                              {
                                  statusBar()->showMessage( strReason, 8000 );
                                  LogMessage( strReason, QtInfoMsg );
                              }
                          } );

    m_pHollow = MapAction( pMenu, "Make Hollow", QKeySequence( "Ctrl+Shift+H" ), [this]( CMapWindow &Window )
                           {
                               HollowSelectedBrushes( Window );
                           } );

    m_pMerge = MapAction( pMenu, "Merge Brushes", QKeySequence( "Ctrl+Shift+M" ), [this]( CMapWindow &Window )
                          {
                              QString strReason;

                              if ( !Window.Map()->Editing.MergeSelection( &strReason ) )
                              {
                                  LogMessage( strReason, QtWarningMsg );
                                  QMessageBox::information( this, tr( "Cannot merge brushes" ), strReason );
                              }
                          } );

    m_SelectionActions.append( { m_pCarve, m_pHollow, m_pMerge } );

    for ( const bool bAlign : { false, true } )
    {
        auto pDrop = MapAction( pMenu, bAlign ? tr( "Move Object and Align To Normal" ) : tr( "Move Object" ), {},
                                [this, bAlign]( CMapWindow &Window )
                                {
                                    if ( !Window.Map()->Editing.DropSelection( Window.Views()->ActiveState(), bAlign ) )
                                        statusBar()->showMessage( tr( "No selected object could move onto a visible surface below it." ), 5000 );
                                } );
        pDrop->setObjectName( bAlign ? "MoveObjectAlignNormal" : "MoveObject" );
    }

    auto pPivot = MapAction( pGeometry, tr( "Edit Pivot" ), QKeySequence( "P" ), [this]( CMapWindow &Window )
                             {
                                 auto &Editing = Window.Map()->Editing;
                                 const bool bEnable = !Editing.PivotEditing();

                                 if ( bEnable )
                                     SetMapTool( Window, ViewTool::Selection );

                                 Editing.SetPivotEditing( bEnable );
                             } );

    pPivot->setObjectName( "EditPivot" );
    pPivot->setCheckable( true );
    pPivot->setAutoRepeat( false );
    MapAction( pGeometry, tr( "Set Pivot Coordinates..." ), {}, [this]( CMapWindow &Window )
               {
                   auto &Editing = Window.Map()->Editing;
                   const auto Start = Editing.Pivot();

                   if ( !Start )
                       return;

                   QDialog Dialog( this );
                   Dialog.setWindowTitle( tr( "Selection Pivot" ) );
                   QVBoxLayout Layout( &Dialog );
                   auto pForm = new QFormLayout;
                   Layout.addLayout( pForm );
                   auto pX = GetDecimalField( *pForm, "X", "PivotX", Start->dblX, -1e9, 1e9, 6 );
                   auto pY = GetDecimalField( *pForm, "Y", "PivotY", Start->dblY, -1e9, 1e9, 6 );
                   auto pZ = GetDecimalField( *pForm, "Z", "PivotZ", Start->dblZ, -1e9, 1e9, 6 );
                   AddDialogButtons( Dialog, Layout );

                   if ( Dialog.exec() == QDialog::Accepted )
                   {
                       Editing.SetPivotEditing( true );
                       Editing.SetPivot( Vec3{ pX->value(), pY->value(), pZ->value() } );
                   }
               } );

    auto pResetPivot = MapAction( pGeometry, tr( "Reset Pivot" ), {}, []( CMapWindow &Window )
                                  {
                                      Window.Map()->Editing.SetPivot( {} );
                                  } );

    pResetPivot->setObjectName( "ResetSelectionPivot" );
    m_pWeldVertices = MapAction( pGeometry, tr( "Weld Vertices" ), QKeySequence( "Ctrl+Alt+W" ), [this]( CMapWindow &Window )
                                 {
                                     if ( !Window.Map()->Editing.WeldSelectedVertices() )
                                         statusBar()->showMessage( tr( "These vertices cannot meet without collapsing a solid." ), 5000 );
                                 } );

    m_pSplitEdges = MapAction( pGeometry, tr( "Split Face" ), QKeySequence( "Ctrl+F" ), [this]( CMapWindow &Window )
                               {
                                   if ( !Window.Map()->Editing.SplitSelectedFace() )
                                       statusBar()->showMessage( tr( "Select two nonadjacent corners or two opposing edges of one face." ), 5000 );
                               } );

    m_pScaleVertices = MapAction( pGeometry, "Scale Vertices...", QKeySequence( "Alt+E" ), [this]( CMapWindow &Window )
                                  {
                                      ScaleSelectedVertices( Window );
                                  } );

    m_pTriangulateFace = MapAction( pGeometry, tr( "Triangulate" ), QKeySequence( "Ctrl+Alt+T" ), [this]( CMapWindow &Window )
                                    {
                                        if ( !Window.Map()->Editing.TriangulateFace() )
                                            statusBar()->showMessage( tr( "Select a polygonal brush or corners of the face to triangulate." ), 5000 );
                                    } );

    m_pTriangulateFace->setToolTip( tr( "Draw diagonals within the selected brush faces to create editable triangles." ) );
    m_pSnapVertex = MapAction( pGeometry, tr( "Snap by Vertex" ), QKeySequence( "Ctrl+B" ), []( CMapWindow &Window )
                               {
                                   Window.Map()->Editing.SnapByVertex( Window.Views()->ActiveState().nGridSize );
                               } );

    m_pSnapVertex->setToolTip( tr( "Move the selected handles together to snap their active vertex to the grid." ) );

    for ( auto pAction : { m_pWeldVertices, m_pSplitEdges, m_pTriangulateFace, m_pScaleVertices, m_pSnapVertex } )
        pAction->setShortcutVisibleInContextMenu( true );

    for ( auto pAction : { m_pCarve, m_pHollow, m_pSplitEdges, m_pScaleVertices, m_pTriangulateFace, m_pWeldVertices, m_pSnapVertex } )
        pAction->setAutoRepeat( false );
}

void CMainWindow::InitializePrimitiveControls( QFormLayout *pForm )
{
    m_pObjectForm = pForm;
    m_pPrimitivePanel = new CPrimitivePanel( m_Settings );
    pForm->addRow( m_pPrimitivePanel );
    auto &Fields = m_pPrimitivePanel->Form();

    m_pSphereCountMode = new QComboBox;
    m_pSphereCountMode->setObjectName( "SphereCountMode" );
    m_pSphereCountMode->setAccessibleName( tr( "Sphere detail" ) );
    m_pSphereCountMode->addItem( tr( "Sides" ), int( SphereDetail::Sides ) );
    m_pSphereCountMode->addItem( tr( "Subdivisions" ), int( SphereDetail::Subdivisions ) );
    m_pSphereCountMode->addItem( tr( "Face count" ), int( SphereDetail::FaceCount ) );
    Fields.addRow( m_pSphereCountMode );
    m_pPrimitiveSides = new IntegerField;
    m_pPrimitiveSides->setObjectName( "PrimitiveSides" );
    m_pPrimitiveSides->setRange( 3, 64 );
    Fields.addRow( "Sides", m_pPrimitiveSides );

    m_pReturnToBlock = new QCheckBox( tr( "Return to Block" ) );
    m_pReturnToBlock->setObjectName( "ReturnToBlock" );
    m_pReturnToBlock->setToolTip( tr( "Return to Block after creating a primitive." ) );
    m_pReturnToBlock->setChecked( m_Settings.Value( "Options/returnToBlock", false ).toBool() );
    pForm->addRow( m_pReturnToBlock );

    m_pPrimitiveButtons = new QWidget;
    auto pButtons = new QHBoxLayout( m_pPrimitiveButtons );
    pButtons->setContentsMargins( 0, 0, 0, 0 );
    pButtons->setSpacing( 3 );
    auto pCreate = new QPushButton( tr( "Create" ) );
    auto pCancel = new QPushButton( tr( "Cancel" ) );
    pCreate->setObjectName( "CreatePrimitive" );
    pCancel->setObjectName( "CancelPrimitive" );
    pCreate->setSizePolicy( QSizePolicy::Ignored, QSizePolicy::Fixed );
    pCancel->setSizePolicy( QSizePolicy::Ignored, QSizePolicy::Fixed );
    pButtons->addWidget( pCreate );
    pButtons->addWidget( pCancel );
    pForm->addRow( m_pPrimitiveButtons );

    connect( pCreate, &QPushButton::clicked, this, [this]
             {
                 if ( auto pWindow = CurrentMapWindow() )
                 {
                     auto &Editing = pWindow->Map()->Editing;

                     if ( Editing.DrawingCameraBlock() )
                         Editing.ConfirmDimensions();
                     else
                         Editing.AcceptDraft( pWindow->Views()->ActiveState(), false );
                 }
             } );
    connect( pCancel, &QPushButton::clicked, this, [this]
             {
                 if ( auto pWindow = CurrentMapWindow() )
                     pWindow->Map()->Editing.Cancel();
             } );

    connect( m_pReturnToBlock, &QCheckBox::toggled, this, [this]( bool bChecked )
             {
                 m_Settings.SetValue( "Options/returnToBlock", bChecked );

                 for ( auto pWindow : Windows() )
                     pWindow->Map()->Editing.SetReturnToBlock( bChecked );
             } );

    connect( m_pObjectCategories, &QComboBox::activated, this, [this]( int iIndex )
             {
                 auto *pActive = CurrentMapWindow();

                 if ( !pActive )
                     return;

                 auto &Map = *pActive->Map();

                 if ( Map.Tool == ViewTool::Entity )
                 {
                     Map.strPointGroup = m_pObjectCategories->itemData( iIndex ).toString();
                     Map.bPointClassEntered = false;
                     UpdateObjectTypes( &Map );
                 }
                 else if ( Map.Tool == ViewTool::Block )
                 {
                     Map.Editing.SetBlockShape( iIndex == 1 ? BlockShape::Prefab : BlockShape::Block );
                     UpdateObjectTypes( &Map );
                 }
             } );
    connect( m_pObjectTypes, &QComboBox::currentIndexChanged, this, [this]( int iIndex )
             {
                 const auto *pActive = CurrentMapWindow();
                 const auto Shape = m_pObjectTypes->itemData( iIndex );

                 if ( pActive && pActive->Map()->Tool == ViewTool::Block && Shape.isValid() )
                 {
                     auto &Map = *pActive->Map();

                     if ( Map.Editing.GetBlockShape() == BlockShape::Prefab )
                         Map.strSelectedPrefab = m_pObjectTypes->itemText( iIndex );
                     else
                     {
                         auto &Editing = Map.Editing;
                         const auto Kind = static_cast<BlockShape>( Shape.toInt() );
                         Editing.SetBlockShape( Kind );

                         if ( Kind == BlockShape::Cylinder || Kind == BlockShape::Spike || Kind == BlockShape::Rock )
                             Editing.SetPrimitiveSides( m_Settings.Value( QStringLiteral( "Primitives/%1/sides" ).arg( int( Kind ) ), 8 ).toUInt() );
                         else if ( Kind == BlockShape::Sphere )
                         {
                             Editing.SetSphereSides( m_Settings.Value( "Primitives/sphere/sides", 8 ).toUInt() );
                             Editing.SetSphereSubdivisions( m_Settings.Value( "Primitives/sphere/subdivisions", 2 ).toUInt() );
                             Editing.SetSphereDetail( SphereDetail( std::clamp( m_Settings.Value( "Primitives/sphere/detail", 0 ).toInt(), 0, 2 ) ) );

                             if ( m_Settings.Contains( "Primitives/sphere/faces" ) )
                                 Editing.SetSphereFaceCount( m_Settings.Value( "Primitives/sphere/faces" ).toUInt() );
                         }
                     }

                     UpdatePrimitiveControls( &Map );
                 }
             } );
    connect( m_pSphereCountMode, &QComboBox::currentIndexChanged, this, [this]( int iChoice )
             {
                 if ( auto pActive = CurrentMapWindow(); pActive && pActive->Map()->Tool == ViewTool::Block &&
                                                         pActive->Map()->Editing.GetBlockShape() == BlockShape::Sphere )
                 {
                     m_Settings.SetValue( "Primitives/sphere/detail", iChoice );
                     pActive->Map()->Editing.SetSphereDetail( static_cast<SphereDetail>( m_pSphereCountMode->itemData( iChoice ).toInt() ) );
                     UpdatePrimitiveControls( pActive->Map().get() );
                 }
             } );
    connect( m_pPrimitiveSides, &QSpinBox::valueChanged, this, [this]( int nSides )
             {
                 if ( auto pActive = CurrentMapWindow(); pActive && pActive->Map()->Tool == ViewTool::Block )
                 {
                     auto &Editing = pActive->Map()->Editing;

                     if ( Editing.GetBlockShape() == BlockShape::Sphere && Editing.GetSphereDetail() == SphereDetail::FaceCount )
                         Editing.SetSphereFaceCount( std::size_t( nSides ) );
                     else if ( Editing.GetBlockShape() == BlockShape::Sphere && Editing.GetSphereDetail() == SphereDetail::Sides )
                         Editing.SetSphereSides( std::size_t( nSides ) );
                     else if ( Editing.GetBlockShape() == BlockShape::Sphere )
                         Editing.SetSphereSubdivisions( std::size_t( nSides ) );
                     else
                         Editing.SetPrimitiveSides( std::size_t( nSides ) );

                     if ( Editing.GetBlockShape() == BlockShape::Sphere )
                     {
                         const auto Detail = Editing.GetSphereDetail();
                         const auto Key = Detail == SphereDetail::Sides ? "sides" : Detail == SphereDetail::FaceCount ? "faces"
                                                                                                                      : "subdivisions";
                         m_Settings.SetValue( QStringLiteral( "Primitives/sphere/" ) + Key, nSides );
                     }
                     else
                         m_Settings.SetValue( QStringLiteral( "Primitives/%1/sides" ).arg( int( Editing.GetBlockShape() ) ), nSides );
                 }
             } );
}

void CMainWindow::UpdatePrimitiveControls( OpenMap_t *pMap )
{
    const bool bBuilding = pMap && pMap->Tool == ViewTool::Block;
    const auto Shape = bBuilding ? pMap->Editing.GetBlockShape() : BlockShape::Block;
    const bool bSphere = Shape == BlockShape::Sphere;
    const auto Detail = bSphere ? pMap->Editing.GetSphereDetail() : SphereDetail::Sides;
    const bool bShowSides = Shape == BlockShape::Cylinder || Shape == BlockShape::Spike || Shape == BlockShape::Rock || bSphere;
    const bool bShowCountLabel = bShowSides && !bSphere;
    auto &Fields = m_pPrimitivePanel->Form();
    auto *pCountLabel = static_cast<QLabel *>( Fields.labelForField( m_pPrimitiveSides ) );
    Fields.setRowVisible( m_pSphereCountMode, bSphere );

    if ( bSphere )
    {
        const QSignalBlocker Quiet( m_pSphereCountMode );
        m_pSphereCountMode->setCurrentIndex( m_pSphereCountMode->findData( int( Detail ) ) );
    }

    if ( bShowSides )
    {
        const QSignalBlocker Quiet( m_pPrimitiveSides );

        if ( bSphere && Detail == SphereDetail::Sides )
        {
            m_pPrimitiveSides->setRange( 3, 16 );
            m_pPrimitiveSides->setValue( int( pMap->Editing.SphereSides() ) );
        }
        else if ( bSphere && Detail == SphereDetail::FaceCount )
        {
            m_pPrimitiveSides->setRange( 4, int( MAX_EXACT_SPHERE_FACES ) );
            m_pPrimitiveSides->setValue( int( pMap->Editing.SphereFaceCount() ) );
        }
        else
        {
            const int nMinimum = Shape == BlockShape::Rock ? 4 : 3;
            m_pPrimitiveSides->setRange( bSphere ? 1 : nMinimum, bSphere ? 4 : 64 );
            m_pPrimitiveSides->setValue( int( bSphere ? pMap->Editing.SphereSubdivisions() : pMap->Editing.PrimitiveSides() ) );
        }

        const auto strLabel = Shape == BlockShape::Rock ? tr( "Faces" ) : tr( "Sides" );
        pCountLabel->setText( strLabel );
        m_pPrimitiveSides->setAccessibleName( bSphere ? m_pSphereCountMode->currentText() : strLabel );
    }

    Fields.setRowVisible( m_pPrimitiveSides, bShowSides );
    pCountLabel->setVisible( bShowCountLabel );
    const bool bActive = bBuilding && Shape != BlockShape::Prefab;
    m_pObjectForm->setRowVisible( m_pPrimitivePanel, bActive );
    m_pObjectForm->setRowVisible( m_pReturnToBlock, bActive );
    m_pObjectForm->setRowVisible( m_pPrimitiveButtons, bActive );
    m_pPrimitivePanel->Bind( bActive ? &pMap->Editing : nullptr, Shape, bShowCountLabel ? pCountLabel : nullptr,
                             m_pPrimitiveButtons->findChild<QPushButton *>( "CreatePrimitive" ),
                             m_pPrimitiveButtons->findChild<QPushButton *>( "CancelPrimitive" ) );
}

void CMainWindow::HollowSelectedBrushes( CMapWindow &Window )
{
    const auto pMap = Window.Map();
    QInputDialog Input( this );
    Input.setObjectName( "HollowThickness" );
    Input.setWindowTitle( "Hollow" );
    Input.setLabelText( "How thick do you want the walls? Use a negative number to hollow outward." );
    Input.setInputMode( QInputDialog::DoubleInput );
    Input.setDoubleDecimals( 3 );
    Input.setDoubleRange( -DISTANCE_LIMIT, DISTANCE_LIMIT );
    Input.setDoubleValue( 32 );

    if ( auto pSpin = Input.findChild<QDoubleSpinBox *>() )
    {
        if ( auto pEdit = pSpin->findChild<QLineEdit *>() )
        {
            PadEditorValue( *pEdit );
            pSpin->setMinimumSize( pSpin->sizeHint().width() + pEdit->textMargins().left() + pEdit->textMargins().right(),
                                   EditorButtonHeight( *pSpin ) );
        }
    }

    if ( Input.exec() != QDialog::Accepted || Windows( pMap.get() ).isEmpty() )
        return;

    if ( !pMap->Editing.HollowSelection( Input.doubleValue() ) )
        statusBar()->showMessage( "The selected brushes could not be hollowed at that thickness.", 5000 );
}

void CMainWindow::ScaleSelectedVertices( CMapWindow &Window )
{
    if ( m_pVertexScaleDialog && m_pVertexScaleDialog->isVisible() )
    {
        m_pVertexScaleDialog->raise();
        m_pVertexScaleDialog->activateWindow();

        return;
    }

    auto &Editing = Window.Map()->Editing;

    if ( !Editing.BeginVertexScale() )
        return;

    auto pDialog = new CVertexScaleDialog( Editing, this );
    m_pVertexScaleDialog = pDialog;
    pDialog->adjustSize();
    pDialog->show();
    auto pPane = Window.Views()->focusProxy();
    const QRect PaneRect( pPane->mapToGlobal( QPoint{} ), pPane->size() );
    const QRect Screen = pPane->screen()->availableGeometry();
    const QSize Size = pDialog->frameGeometry().size();
    const auto Area = PaneRect.intersected( Screen ).adjusted( 8, 8, -8, -8 );
    pDialog->move( std::max( Screen.left(), Area.right() - Size.width() + 1 ),
                   std::max( Screen.top(), Area.bottom() - Size.height() + 1 ) );
    pDialog->activateWindow();
}

}
