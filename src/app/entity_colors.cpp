#include "entity_colors.h"

#include "assets/fgd.h"
#include "editor_options.h"

#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QStyleOptionButton>
#include <QStyleOptionSlider>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <functional>

namespace pble
{
    namespace
    {
        class CHueStrip final : public QSlider
        {
        public:
            CHueStrip()
                : QSlider( Qt::Vertical )
            {
            }

        protected:
            void mousePressEvent( QMouseEvent *pEvent ) override
            {
                if ( pEvent->button() == Qt::LeftButton )
                    Pick( pEvent->position().y() );
                else
                    QSlider::mousePressEvent( pEvent );
            }

            void mouseMoveEvent( QMouseEvent *pEvent ) override
            {
                if ( pEvent->buttons().testFlag( Qt::LeftButton ) )
                    Pick( pEvent->position().y() );
                else
                    QSlider::mouseMoveEvent( pEvent );
            }

        private:
            void Pick( qreal dblY )
            {
                QStyleOptionSlider Option;
                initStyleOption( &Option );
                const auto Groove = style()->subControlRect( QStyle::CC_Slider, &Option, QStyle::SC_SliderGroove, this );
                const int iThumb = style()->subControlRect( QStyle::CC_Slider, &Option, QStyle::SC_SliderHandle, this ).height();
                setValue( QStyle::sliderValueFromPosition( minimum(), maximum(), qRound( dblY - Groove.top() - iThumb * 0.5 ),
                                                           std::max( 1, Groove.height() - iThumb ), Option.upsideDown ) );
            }
        };

        class CColorSwatchButton final : public QPushButton
        {
        public:
            explicit CColorSwatchButton( const QString &strCaption )
                : QPushButton( strCaption )
            {
            }

        protected:
            void paintEvent( QPaintEvent * ) override
            {
                QStyleOptionButton Option;
                initStyleOption( &Option );
                Option.icon = {};
                Option.text.clear();
                QPainter Painter( this );
                style()->drawControl( QStyle::CE_PushButton, &Option, &Painter, this );
                const auto Swatch = iconSize();
                const int nLabelWidth = fontMetrics().horizontalAdvance( text() );
                const int iX = ( width() - Swatch.width() - 4 - nLabelWidth ) / 2;
                icon().paint( &Painter, QRect( iX, ( height() - Swatch.height() ) / 2, Swatch.width(), Swatch.height() ) );
                Painter.setPen( palette().buttonText().color() );
                Painter.drawText( QRect( iX + Swatch.width() + 4, 0, nLabelWidth + 1, height() ), Qt::AlignVCenter | Qt::AlignLeft, text() );
            }
        };

        class CColorField final : public QWidget
        {
        public:
            int m_iHue{};
            int m_iSaturation{};
            int m_iValue{};
            std::function<void( int, int )> m_fnChange;

            CColorField()
            {
                setObjectName( "SaturationValue" );
                setAccessibleName( tr( "Saturation and value" ) );
                setMinimumSize( 190, 160 );
                setCursor( Qt::CrossCursor );
            }

            void paintEvent( QPaintEvent * ) override
            {
                QPainter P( this );
                QLinearGradient Color( 0, 0, width() - 1, 0 );
                Color.setColorAt( 0, Qt::white );
                Color.setColorAt( 1, QColor::fromHsv( m_iHue, 255, 255 ) );
                P.fillRect( rect(), Color );

                QLinearGradient Shade( 0, 0, 0, height() - 1 );
                Shade.setColorAt( 0, Qt::transparent );
                Shade.setColorAt( 1, Qt::black );
                P.fillRect( rect(), Shade );
                P.setRenderHint( QPainter::Antialiasing );
                const QPointF At( m_iSaturation / 255.0 * ( width() - 1 ), ( 1 - m_iValue / 255.0 ) * ( height() - 1 ) );
                P.setPen( QPen( Qt::black, 3 ) );
                P.drawEllipse( At, 5, 5 );
                P.setPen( QPen( Qt::white, 1 ) );
                P.drawEllipse( At, 5, 5 );
            }

            void mousePressEvent( QMouseEvent *pE ) override
            {
                if ( pE->button() == Qt::LeftButton )
                    Pick( pE->position() );
            }

            void mouseMoveEvent( QMouseEvent *pE ) override
            {
                if ( pE->buttons().testFlag( Qt::LeftButton ) )
                    Pick( pE->position() );
            }

        private:
            void Pick( QPointF P )
            {
                m_fnChange( std::clamp( qRound( 255 * P.x() / ( width() - 1 ) ), 0, 255 ),
                            std::clamp( 255 - qRound( 255 * P.y() / ( height() - 1 ) ), 0, 255 ) );
            }
        };

        QIcon ColorIcon( QColor Color, QSize Size )
        {
            QPixmap Image( Size );
            Image.fill( Color );

            QPainter P( &Image );
            P.setPen( QColor( 80, 80, 80 ) );
            P.drawRect( Image.rect().adjusted( 0, 0, -1, -1 ) );

            return QIcon( Image );
        }
    }

    std::optional<ChosenMapColor_t> ChooseMapColor( QWidget &Parent, QColor Initial, const std::vector<MapColor> &PaletteValue, bool bEditAlpha )
    {
        QPointer<QDialog> pPicker = new QDialog( &Parent );
        auto &Dialog = *pPicker;
        Dialog.setObjectName( "MapColorPicker" );
        Dialog.setWindowTitle( QObject::tr( "Choose Color" ) );
        Dialog.resize( 510, 385 );

        auto *pLayout = new QVBoxLayout( &Dialog );
        auto *pBody = new QHBoxLayout;
        pLayout->addLayout( pBody, 1 );
        auto *pField = new CColorField;
        pBody->addWidget( pField, 1 );

        auto *pHueBar = new CHueStrip;
        pHueBar->setObjectName( "HueStrip" );
        pHueBar->setAccessibleName( QObject::tr( "Hue" ) );
        pHueBar->setRange( 0, 359 );
        pHueBar->setStyleSheet( "QSlider::groove:vertical { width: 18px; background: qlineargradient(x1:0,y1:1,x2:0,y2:0,"
                                "stop:0 red,stop:0.167 yellow,stop:0.333 lime,stop:0.5 cyan,stop:0.667 blue,stop:0.833 magenta,stop:1 red); }"
                                "QSlider::handle:vertical { height: 5px; background: white; border: 1px solid black; margin: 0 -2px; }" );
        pBody->addWidget( pHueBar );

        auto *pChannels = new QGridLayout;
        pBody->addLayout( pChannels );
        std::array<QSpinBox *, 6> Inputs{};
        const std::array Labels{ "R", "G", "B", "H", "S", "V" };

        for ( int iLoopIndex = 0; iLoopIndex < 6; ++iLoopIndex )
        {
            auto *pInput = new QSpinBox;
            pInput->setObjectName( QStringLiteral( "Color" ) + QLatin1String( Labels[iLoopIndex] ) );
            pInput->setRange( 0, iLoopIndex == 3 ? 359 : iLoopIndex > 3 ? 100
                                                                        : 255 );

            if ( iLoopIndex > 3 )
                pInput->setSuffix( "%" );

            auto *pLabel = new QLabel( Labels[iLoopIndex] );
            pLabel->setBuddy( pInput );
            pChannels->addWidget( pLabel, iLoopIndex % 3, 2 * ( iLoopIndex / 3 ) );
            pChannels->addWidget( pInput, iLoopIndex % 3, 2 * ( iLoopIndex / 3 ) + 1 );
            Inputs[iLoopIndex] = pInput;
        }

        auto *pHex = new QLineEdit;
        pHex->setObjectName( "ColorHex" );
        pHex->setMaxLength( 7 );
        pChannels->addWidget( new QLabel( QObject::tr( "Hex" ) ), 3, 0 );
        pChannels->addWidget( pHex, 3, 1, 1, 3 );
        auto *pInitialSwatch = new CColorSwatchButton( QObject::tr( "Original" ) );
        auto *pNextSwatch = new CColorSwatchButton( QObject::tr( "Current" ) );
        pNextSwatch->setFocusPolicy( Qt::NoFocus );
        pInitialSwatch->setIcon( ColorIcon( Initial, { 32, 18 } ) );
        pChannels->addWidget( pInitialSwatch, 4, 0, 1, 2 );
        pChannels->addWidget( pNextSwatch, 4, 2, 1, 2 );
        pNextSwatch->setAutoDefault( false );
        pInitialSwatch->setAutoDefault( false );
        QSpinBox *pAlpha = nullptr;

        if ( bEditAlpha )
        {
            pAlpha = new QSpinBox;
            pAlpha->setObjectName( "ColorAlpha" );
            pAlpha->setRange( 0, 255 );
            pAlpha->setValue( Initial.alpha() );

            pChannels->addWidget( new QLabel( QObject::tr( "Alpha" ) ), 5, 0 );
            pChannels->addWidget( pAlpha, 5, 1 );
        }

        pChannels->setRowStretch( 6, 1 );
        QColor Color = Initial;
        const auto fnRefresh = [&]( QColor Updated )
        {
            if ( pAlpha )
                Updated.setAlpha( pAlpha->value() );

            Color = Updated;

            if ( Updated.hsvHue() >= 0 )
                pField->m_iHue = Updated.hsvHue();

            pField->m_iSaturation = Updated.hsvSaturation();
            pField->m_iValue = Updated.value();
            pField->update();
            const int Values[]{ Color.red(), Color.green(), Color.blue(), pField->m_iHue,
                                qRound( pField->m_iSaturation * 100.0 / 255 ), qRound( pField->m_iValue * 100.0 / 255 ) };

            for ( int iLoopIndex = 0; iLoopIndex < 6; ++iLoopIndex )
            {
                const QSignalBlocker Blocker( Inputs[iLoopIndex] );
                Inputs[iLoopIndex]->setValue( Values[iLoopIndex] );
            }

            const QSignalBlocker Quiet( pHueBar );
            pHueBar->setValue( pField->m_iHue );
            pHex->setText( Color.name().toUpper() );
            pNextSwatch->setIcon( ColorIcon( Color, { 32, 18 } ) );
        };

        pField->m_fnChange = [&]( int iSaturation, int iValue )
        {
            fnRefresh( QColor::fromHsv( pField->m_iHue, iSaturation, iValue ) );
        };

        QObject::connect( pHueBar, &QSlider::valueChanged, &Dialog, [&]( int iHue )
                          {
                              pField->m_iHue = iHue;
                              fnRefresh( QColor::fromHsv( iHue, pField->m_iSaturation, pField->m_iValue ) );
                          } );

        for ( int iLoopIndex = 0; iLoopIndex < 6; ++iLoopIndex )
            QObject::connect( Inputs[iLoopIndex], &QSpinBox::valueChanged, &Dialog, [&, iLoopIndex]
                              {
                                  if ( iLoopIndex < 3 )
                                  {
                                      fnRefresh( QColor( Inputs[0]->value(), Inputs[1]->value(), Inputs[2]->value() ) );
                                  }
                                  else
                                  {
                                      pField->m_iHue = Inputs[3]->value();
                                      fnRefresh( QColor::fromHsv( pField->m_iHue, qRound( Inputs[4]->value() * 2.55 ), qRound( Inputs[5]->value() * 2.55 ) ) );
                                  }
                              } );

        QObject::connect( pHex, &QLineEdit::editingFinished, &Dialog, [&]
                          {
                              const auto Candidate = QColor::fromString( pHex->text() );
                              fnRefresh( Candidate.isValid() ? Candidate : Color );
                          } );

        if ( pAlpha )
            QObject::connect( pAlpha, &QSpinBox::valueChanged, &Dialog, [&]
                              {
                                  fnRefresh( Color );
                              } );

        QObject::connect( pInitialSwatch, &QPushButton::clicked, &Dialog, [&]
                          {
                              if ( pAlpha )
                                  pAlpha->setValue( Initial.alpha() );

                              fnRefresh( Initial );
                          } );

        fnRefresh( Initial );
        auto Colors = PaletteValue;
        auto *pStored = new QGroupBox( QObject::tr( "Map palette" ) );
        auto *pTiles = new QGridLayout( pStored );
        pLayout->addWidget( pStored );
        std::array<QToolButton *, 24> Swatches{};
        int iSelected = -1;
        auto *pAdd = new QPushButton( QObject::tr( "Add color" ) );
        auto *pRemove = new QPushButton( QObject::tr( "Remove" ) );
        const auto fnShowPalette = [&]
        {
            for ( int iLoopIndex = 0; iLoopIndex < int( Swatches.size() ); ++iLoopIndex )
            {
                auto *pSwatch = Swatches[iLoopIndex];
                const bool bValid = iLoopIndex < int( Colors.size() );
                pSwatch->setEnabled( bValid );
                pSwatch->setChecked( bValid && iSelected == iLoopIndex );

                if ( bValid )
                {
                    const auto &C = Colors[iLoopIndex];
                    const QColor StoredColor( C[0], C[1], C[2] );
                    pSwatch->setIcon( ColorIcon( StoredColor, { 22, 16 } ) );
                    pSwatch->setToolTip( StoredColor.name() );
                }
                else
                {
                    pSwatch->setIcon( {} );
                    pSwatch->setToolTip( {} );
                }
            }

            pAdd->setEnabled( Colors.size() < Swatches.size() );
            pRemove->setEnabled( iSelected >= 0 && iSelected < int( Colors.size() ) );
        };

        for ( int iLoopIndex = 0; iLoopIndex < int( Swatches.size() ); ++iLoopIndex )
        {
            auto *pSwatch = Swatches[iLoopIndex] = new QToolButton;
            pSwatch->setAccessibleName( QObject::tr( "Map color %1" ).arg( iLoopIndex + 1 ) );
            pSwatch->setIconSize( { 22, 16 } );
            pSwatch->setCheckable( true );
            pTiles->addWidget( pSwatch, iLoopIndex / 12, iLoopIndex % 12 );
            QObject::connect( pSwatch, &QToolButton::clicked, &Dialog, [&, iLoopIndex]
                              {
                                  iSelected = iLoopIndex;
                                  const auto &C = Colors[iLoopIndex];
                                  fnRefresh( QColor( C[0], C[1], C[2] ) );
                                  fnShowPalette();
                              } );
        }

        auto *pButtons = new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel );
        pButtons->addButton( pAdd, QDialogButtonBox::ActionRole );
        pButtons->addButton( pRemove, QDialogButtonBox::ActionRole );
        pLayout->addWidget( pButtons );
        QObject::connect( pAdd, &QPushButton::clicked, &Dialog, [&]
                          {
                              iSelected = int( Colors.size() );
                              Colors.push_back( { std::uint8_t( Color.red() ), std::uint8_t( Color.green() ), std::uint8_t( Color.blue() ) } );
                              fnShowPalette();
                          } );

        QObject::connect( pRemove, &QPushButton::clicked, &Dialog, [&]
                          {
                              Colors.erase( Colors.begin() + iSelected );
                              iSelected = -1;
                              fnShowPalette();
                          } );

        fnShowPalette();
        QObject::connect( pButtons, &QDialogButtonBox::accepted, &Dialog, &QDialog::accept );
        QObject::connect( pButtons, &QDialogButtonBox::rejected, &Dialog, &QDialog::reject );
        ApplyDialogStyle( Dialog );
        const bool bAccepted = Dialog.exec() == QDialog::Accepted && pPicker;
        delete pPicker.data();

        return bAccepted ? std::optional{ ChosenMapColor_t{ Color, std::move( Colors ) } } : std::nullopt;
    }

    bool IsEntityColor( const FGDProperty_t &Field )
    {
        return Field.strType == "color255" || Field.strType == "color1" || Field.strKey == "rendercolor" || Field.strKey == "_light";
    }

    const FGDProperty_t *PreferredEntityColor( const FGDClass_t *pDefinition )
    {
        if ( !pDefinition )
            return nullptr;

        for ( const char *pszKey : { "_light", "rendercolor" } )
            for ( const auto &Field : pDefinition->Properties )
                if ( Field.strKey == pszKey )
                    return &Field;

        const auto It = std::ranges::find_if( pDefinition->Properties, IsEntityColor );

        return It == pDefinition->Properties.end() ? nullptr : &*It;
    }

    QColor FieldColor( const FGDProperty_t &Field, const QString &strValue )
    {
        const auto Parts = strValue.simplified().split( ' ', Qt::SkipEmptyParts );

        if ( Parts.size() < 3 )
            return Qt::white;

        const double dblScale = Field.strType == "color1" ? 255 : 1;
        const auto fnChannel = [&]( int iLoopIndex )
        {
            const double dblNumber = Parts[iLoopIndex].toDouble() * dblScale;

            return std::isnan( dblNumber ) ? 0 : qRound( std::clamp( dblNumber, 0.0, 255.0 ) );
        };

        return { fnChannel( 0 ), fnChannel( 1 ), fnChannel( 2 ) };
    }

    std::string ColorFieldValue( const FGDProperty_t &Field, const QColor &Color, QString strPrevious )
    {
        auto Parts = strPrevious.simplified().split( ' ', Qt::SkipEmptyParts );
        const QString strBrightness = Parts.size() == 1 && Field.strKey == "_light" ? Parts.front() : QString{};

        while ( Parts.size() < 3 )
            Parts.append( QString{} );

        const int Channels[]{ Color.red(), Color.green(), Color.blue() };

        for ( int iLoopIndex = 0; iLoopIndex < 3; ++iLoopIndex )
            Parts[iLoopIndex] = Field.strType == "color1" ? QString::number( Channels[iLoopIndex] / 255.0, 'g', 6 ) : QString::number( Channels[iLoopIndex] );

        if ( !strBrightness.isEmpty() )
            Parts.append( strBrightness );

        return Parts.join( ' ' ).toStdString();
    }

    void ReplaceVisualField( MapProperties &Fields, const std::string &strKey, const std::optional<std::string> &Value )
    {
        if ( !Value )
        {
            std::erase_if( Fields, [&]( const auto &Field )
                           {
                               return Field.first == strKey;
                           } );

            return;
        }

        for ( auto It = Fields.rbegin(); It != Fields.rend(); ++It )
            if ( It->first == strKey )
            {
                It->second = *Value;

                return;
            }

        Fields.emplace_back( strKey, *Value );
    }

    std::optional<EditResult> CommitVisualFields( CDocument &Document, const std::map<EntityId, MapProperties> &Fields,
                                                  const std::vector<MapColor> *pPalette )
    {
        auto Map = Document.Metadata();
        bool bChanged = false;

        if ( pPalette && ( Map.RMF ? Map.RMF->ColorPalette != *pPalette : !pPalette->empty() ) )
        {
            if ( !Map.RMF )
                Map.RMF.emplace();

            Map.RMF->ColorPalette = *pPalette;
            bChanged = true;
        }

        const auto fnAssign = [&]( MapProperties &Destination, EntityId ID )
        {
            const auto Found = Fields.find( ID );

            if ( Found != Fields.end() && Destination != Found->second )
            {
                Destination = Found->second;
                bChanged = true;
            }
        };

        fnAssign( Map.WorldProperties, {} );
        const auto fnVisit = [&]( const auto &fnSelf, std::vector<MapObject_t> &Objects ) -> void
        {
            for ( auto &Object : Objects )
            {
                if ( auto *pEntity = std::get_if<MapEntity_t>( &Object.Data ) )
                    fnAssign( pEntity->Properties, pEntity->ID );
                else if ( auto *pGroup = std::get_if<MapGroup_t>( &Object.Data ) )
                    fnSelf( fnSelf, pGroup->Objects );
            }
        };

        if ( !Fields.empty() )
            fnVisit( fnVisit, Map.Objects );

        if ( !bChanged )
            return {};

        auto Edit = Document.BeginEdit();
        Edit.SetMetadata( std::move( Map ) );

        return Document.Commit( Edit );
    }

    std::optional<EditResult> EditEntityColors( QWidget &Parent, CDocument &Document, const std::map<EntityId, FGDProperty_t> &Fields )
    {
        if ( Fields.empty() )
            return {};

        const auto fnValues = [&]( EntityId ID ) -> const MapProperties *
        {
            if ( ID == EntityId{} )
                return &Document.Metadata().WorldProperties;

            const auto *pEntity = Document.FindEntity( ID );

            return pEntity ? &pEntity->Properties : nullptr;
        };

        const auto fnRead = []( const MapProperties &Keys, const FGDProperty_t &Field )
        {
            for ( auto It = Keys.rbegin(); It != Keys.rend(); ++It )
                if ( It->first == Field.strKey )
                    return QString::fromStdString( It->second );

            return QString::fromStdString( Field.DefaultValue.value_or( "" ) );
        };

        const auto &[First, Field] = *Fields.begin();
        const auto *pKeys = fnValues( First );

        if ( !pKeys )
            return {};

        const auto &Native = Document.Metadata().RMF;
        auto Chosen = ChooseMapColor( Parent, FieldColor( Field, fnRead( *pKeys, Field ) ), Native ? Native->ColorPalette : std::vector<MapColor>{} );

        if ( !Chosen )
            return {};

        std::map<EntityId, MapProperties> Replacements;

        for ( const auto &[ID, Target] : Fields )
        {
            const auto *pCurrent = fnValues( ID );

            if ( !pCurrent )
                return {};

            auto &Next = Replacements.emplace( ID, *pCurrent ).first->second;
            ReplaceVisualField( Next, Target.strKey, ColorFieldValue( Target, Chosen->Color, fnRead( *pCurrent, Target ) ) );
        }

        return CommitVisualFields( Document, Replacements, &Chosen->PaletteValue );
    }
}
