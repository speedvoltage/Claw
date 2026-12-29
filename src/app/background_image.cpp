#include "main_window.h"
#include "map_window.h"
#include "map_views.h"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QImageReader>
#include <QInputDialog>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QStatusBar>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <iterator>

namespace claw
{

namespace
{

enum BackgroundCommand
{
    SET_IMAGE,
    EDIT_IMAGE,
    CLEAR_IMAGE,
    SHOW_IMAGE
};

bool LoadImage( ReferenceImage_t &Image )
{
    QImageReader Reader( Image.strPath );
    Reader.setDecideFormatFromContent( true );
    const auto Format = Reader.format().toLower();
    const auto Size = Reader.size();

    if ( ( Format != "png" && Format != "jpeg" && Format != "bmp" ) || Size.isEmpty() ||
         Size.width() > 8192 || Size.height() > 8192 || qint64( Size.width() ) * Size.height() > 16 * 1024 * 1024 )
        return false;

    Image.Image = Reader.read().convertToFormat( QImage::Format_RGBA8888 );

    if ( Image.bInvert )
        Image.Image.invertPixels();

    return !Image.Image.isNull();
}

class CReferencePreview final : public QWidget
{
public:
    explicit CReferencePreview( const QImage &Image )
        : m_Size( Image.size() )
    {
        m_Image = Image.scaled( QSize( 640, 420 ), Qt::KeepAspectRatio, Qt::SmoothTransformation );
        setFixedSize( m_Image.size() );
        setObjectName( "ReferencePreview" );
        setCursor( Qt::CrossCursor );
    }

    double PixelDistance() const
    {
        if ( m_Points.size() != 2 )
            return 0;

        const auto Delta = m_Points.back() - m_Points.front();

        return std::hypot( Delta.x() * m_Size.width() / width(), Delta.y() * m_Size.height() / height() );
    }

private:
    void mousePressEvent( QMouseEvent *pEvent ) override
    {
        if ( pEvent->button() != Qt::LeftButton )
            return;

        if ( m_Points.size() == 2 )
            m_Points.clear();

        m_Points.push_back( pEvent->position() );
        update();
    }

    void paintEvent( QPaintEvent * ) override
    {
        QPainter Painter( this );
        Painter.drawImage( 0, 0, m_Image );

        for ( auto Color : { Qt::black, Qt::yellow } )
        {
            Painter.setPen( QPen( Color, Color == Qt::black ? 3 : 1 ) );

            for ( auto Point : m_Points )
                Painter.drawEllipse( Point, 4, 4 );

            if ( m_Points.size() == 2 )
                Painter.drawLine( m_Points.front(), m_Points.back() );
        }
    }

    QImage m_Image;
    QSize m_Size;
    QList<QPointF> m_Points;
};

bool ImageProperties( QWidget *pParent, ReferenceImage_t &Image )
{
    QDialog Dialog( pParent );
    Dialog.setWindowTitle( QObject::tr( "Background Image Properties" ) );
    auto pLayout = new QVBoxLayout( &Dialog );
    auto pBody = new QHBoxLayout;
    pLayout->addLayout( pBody );
    auto pForm = new QFormLayout;
    pBody->addLayout( pForm );

    auto fnField = [&]( QString strName, double dblValue, double dblMin, double dblMax, int nDecimals = 2 )
    {
        auto pField = new QDoubleSpinBox;
        pField->setDecimals( nDecimals );
        pField->setRange( dblMin, dblMax );
        pField->setValue( dblValue );
        pForm->addRow( strName, pField );

        return pField;
    };
    auto fnCheck = [&]( QString strName, bool bValue )
    {
        auto pCheck = new QCheckBox( strName );
        pCheck->setChecked( bValue );
        pForm->addRow( pCheck );

        return pCheck;
    };

    auto pX = fnField( "Centre X (HU)", Image.dblX, -1048576, 1048576 );
    auto pY = fnField( "Centre Y (HU)", Image.dblY, -1048576, 1048576 );
    auto pScaleX = fnField( "Horizontal HU/pixel", Image.dblScaleX, 0.000001, 65536, 6 );
    auto pScaleY = fnField( "Vertical HU/pixel", Image.dblScaleY, 0.000001, 65536, 6 );
    auto pLock = fnCheck( "Lock aspect ratio", Image.bLock );
    const auto fnLink = [=]( QDoubleSpinBox *pFrom, QDoubleSpinBox *pTo )
    {
        QObject::connect( pFrom, &QDoubleSpinBox::valueChanged, pTo, [=]( double dblValue )
                          {
                              if ( pLock->isChecked() )
                                  pTo->setValue( dblValue );
                          } );
    };
    fnLink( pScaleX, pScaleY );
    fnLink( pScaleY, pScaleX );
    QObject::connect( pLock, &QCheckBox::toggled, pScaleY, [=]( bool bLock )
                      {
                          if ( bLock )
                              pScaleY->setValue( pScaleX->value() );
                      } );

    auto pAngle = fnField( "Rotation (degrees)", Image.dblRotation, -360, 360 );
    auto pOpacity = fnField( "Opacity (%)", Image.iOpacity, 0, 100, 0 );
    auto pBrightness = fnField( "Brightness", Image.iBrightness, 0, 510, 0 );
    auto pInvert = fnCheck( "Invert colours", Image.bInvert );
    auto pFilter = fnCheck( "Bilinear filtering", Image.bFilter );
    auto pReset = new QPushButton( "Reset transformation" );
    pForm->addRow( pReset );
    QObject::connect( pReset, &QPushButton::clicked, &Dialog, [=]
                      {
                          pX->setValue( 0 );
                          pY->setValue( 0 );
                          pAngle->setValue( 0 );
                          pScaleX->setValue( 1 );
                          pScaleY->setValue( 1 );
                      } );

    auto pRight = new QVBoxLayout;
    pBody->addLayout( pRight );
    auto pPreview = new CReferencePreview( Image.Image );
    pRight->addWidget( pPreview, 1, Qt::AlignCenter );
    pRight->addWidget( new QLabel( "Click two points on the image to set the scale." ) );
    auto pCalibrate = new QPushButton( "Calibrate..." );
    pRight->addWidget( pCalibrate );

    QObject::connect( pCalibrate, &QPushButton::clicked, &Dialog, [=, &Dialog]
                      {
                          const double dblDistance = pPreview->PixelDistance();

                          if ( dblDistance <= 0 )
                          {
                              QMessageBox::information( &Dialog, "Calibrate", "Pick two different points first." );

                              return;
                          }

                          bool bOK{};
                          const double dblUnits = QInputDialog::getDouble( &Dialog, "Calibrate", "Distance (HU)", dblDistance * pScaleX->value(), 0.001, 1048576, 3, &bOK );

                          if ( !bOK )
                              return;

                          const double dblScale = dblUnits / dblDistance;

                          if ( dblScale < pScaleX->minimum() || dblScale > pScaleX->maximum() )
                          {
                              QMessageBox::warning( &Dialog, "Calibrate", "That distance falls outside the supported scale." );

                              return;
                          }

                          pLock->setChecked( true );
                          pScaleX->setValue( dblScale );
                      } );

    auto pButtons = new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel );
    QObject::connect( pButtons, &QDialogButtonBox::accepted, &Dialog, &QDialog::accept );
    QObject::connect( pButtons, &QDialogButtonBox::rejected, &Dialog, &QDialog::reject );
    pLayout->addWidget( pButtons );

    if ( !Dialog.exec() )
        return false;

    Image.dblX = pX->value();
    Image.dblY = pY->value();
    Image.dblScaleX = pScaleX->value();
    Image.dblScaleY = pScaleY->value();
    Image.bLock = pLock->isChecked();
    Image.dblRotation = pAngle->value();
    Image.iOpacity = int( pOpacity->value() );
    Image.iBrightness = int( pBrightness->value() );

    if ( Image.bInvert != pInvert->isChecked() )
        Image.Image.invertPixels();

    Image.bInvert = pInvert->isChecked();
    Image.bFilter = pFilter->isChecked();

    return true;
}

}

void CMainWindow::InitializeBackgroundCommands( QMenu *pMenu )
{
    pMenu->addSeparator();

    for ( const auto &strName : { tr( "Set Background Image..." ), tr( "Background Image Properties..." ), tr( "Clear Background Image" ), tr( "Show Background Image" ) } )
    {
        const int iCommand = int( m_BackgroundActions.size() );
        m_BackgroundActions.append( MapAction( nullptr, strName, {}, [this, iCommand]( CMapWindow &Window )
                                               {
                                                   EditBackground( Window, iCommand );
                                               } ) );
    }

    m_BackgroundActions[SHOW_IMAGE]->setCheckable( true );
    auto pBefore = pMenu->addSeparator();
    connect( pMenu, &QMenu::aboutToShow, this, [this, pMenu, pBefore]
             {
                 AddBackgroundMenu( pMenu, pBefore );
             } );
}

void CMainWindow::AddBackgroundMenu( QMenu *pMenu, QAction *pBefore )
{
    const auto pWindow = CurrentMapWindow();

    if ( !pWindow )
        return;

    const int iView = int( pWindow->Views()->ActiveState().ProjectionValue ) - 1;
    const auto &Backgrounds = pWindow->Map()->Annotations.Backgrounds;
    const auto pImage = iView < 0 ? nullptr : Backgrounds[iView];
    m_BackgroundActions[SHOW_IMAGE]->setChecked( pImage && pImage->bShow );

    for ( auto pAction : m_BackgroundActions )
        pMenu->removeAction( pAction );

    bool bSet = !pImage;
    bool bEdit = pImage != nullptr;

    if ( iView < 0 )
    {
        // Peter: Only the main View menu offers a projection picker from the camera.
        if ( !pBefore )
            return;

        const auto nEmpty = std::count( Backgrounds.begin(), Backgrounds.end(), nullptr );
        bSet = nEmpty > 0;
        bEdit = nEmpty < std::ssize( Backgrounds );
    }

    if ( bSet )
        pMenu->insertAction( pBefore, m_BackgroundActions[SET_IMAGE] );

    if ( bEdit )
    {
        pMenu->insertAction( pBefore, m_BackgroundActions[EDIT_IMAGE] );
        pMenu->insertAction( pBefore, m_BackgroundActions[CLEAR_IMAGE] );
        pMenu->insertAction( pBefore, m_BackgroundActions[SHOW_IMAGE] );
    }
}

void CMainWindow::EditBackground( CMapWindow &Window, int iCommand )
{
    const auto pMap = Window.Map();
    auto &Backgrounds = pMap->Annotations.Backgrounds;
    int iView = int( Window.Views()->ActiveState().ProjectionValue ) - 1;

    if ( iView < 0 )
    {
        const QStringList Views{ "Top (X/Y)", "Front (Y/Z)", "Side (X/Z)" };
        const bool bNeedsImage = iCommand != SET_IMAGE;
        QStringList Choices;

        for ( int i = 0; i < Views.size(); ++i )
        {
            const bool bHasImage = Backgrounds[i] != nullptr;

            if ( bHasImage == bNeedsImage )
                Choices.append( Views[i] );
        }

        if ( Choices.isEmpty() )
            return;

        bool bAccepted = false;
        const auto strView = QInputDialog::getItem( this, "Background Image", "Projection", Choices, 0, false, &bAccepted );
        iView = int( Views.indexOf( strView ) );

        if ( !bAccepted || iView < 0 )
            return;
    }

    auto &pTarget = Backgrounds[iView];
    auto pImage = pTarget ? std::make_shared<ReferenceImage_t>( *pTarget ) : std::make_shared<ReferenceImage_t>();

    if ( iCommand == CLEAR_IMAGE )
        pTarget.reset();
    else
    {
        if ( iCommand == SET_IMAGE || !pTarget || pTarget->Image.isNull() )
        {
            const QString strPath = QFileDialog::getOpenFileName( this, tr( "Set Background Image" ), QFileInfo( pMap->strFilePath ).absolutePath(), "Images (*.png *.bmp *.jpg *.jpeg *.PNG *.BMP *.JPG *.JPEG)" );

            if ( strPath.isEmpty() )
                return;

            if ( !pTarget )
            {
                const auto pViews = Window.Views();
                const auto *pView = &pViews->ActiveState();

                for ( int i = 0; i < pViews->PaneCount() && int( pView->ProjectionValue ) != iView + 1; ++i )
                    pView = &pViews->PaneState( i );

                if ( int( pView->ProjectionValue ) == iView + 1 )
                {
                    const auto Center = pView->GridCoordinates( { pView->vecCenter.x(), pView->vecCenter.y(), pView->vecCenter.z() } );
                    pImage->dblX = pView->ProjectionValue == Projection::Front ? Center.dblY : Center.dblX;
                    pImage->dblY = pView->ProjectionValue == Projection::Top ? Center.dblY : Center.dblZ;
                }
            }

            pImage->strPath = strPath;

            if ( !LoadImage( *pImage ) )
            {
                QMessageBox::warning( this, "Background Image", "Choose a readable PNG, BMP or JPEG up to 16 megapixels and 8192 pixels per side." );

                return;
            }

            pImage->bShow = true;
        }
        else if ( iCommand == SHOW_IMAGE )
            pImage->bShow = !pImage->bShow;

        if ( iCommand == EDIT_IMAGE && !ImageProperties( this, *pImage ) )
            return;

        pTarget = pImage;
    }

    m_BackgroundActions[SHOW_IMAGE]->setChecked( pTarget && pTarget->bShow );
    UpdateAnnotationViews( *pMap );
    RememberCamera( *pMap );
}

void CMainWindow::RememberBackgrounds( const OpenMap_t &Map, const QString &strKey )
{
    const auto Directory = QFileInfo( Map.strFilePath ).absoluteDir();
    QVariantList Images;

    for ( const auto &pImage : Map.Annotations.Backgrounds )
    {
        QVariantMap Record;

        if ( pImage )
        {
            const bool bLoaded = !pImage->Image.isNull();
            Record = { { "path", bLoaded ? Directory.relativeFilePath( pImage->strPath ) : pImage->strPath },
                       { "local", bLoaded },
                       { "x", pImage->dblX },
                       { "y", pImage->dblY },
                       { "scaleX", pImage->dblScaleX },
                       { "scaleY", pImage->dblScaleY },
                       { "angle", pImage->dblRotation },
                       { "lock", pImage->bLock },
                       { "invert", pImage->bInvert },
                       { "filter", pImage->bFilter },
                       { "brightness", pImage->iBrightness },
                       { "opacity", pImage->iOpacity },
                       { "show", pImage->bShow } };
        }

        Images.append( Record );
    }

    m_Settings.SetValue( strKey + "/backgrounds", Images );
}

void CMainWindow::RestoreBackgrounds( OpenMap_t &Map, const QString &strKey )
{
    const auto &RMF = Map.Document.Metadata().RMF;
    const auto Directory = QFileInfo( Map.strFilePath ).absoluteDir();
    const auto Images = m_Settings.Value( strKey + "/backgrounds" ).toList();

    if ( RMF && RMF->Cordon && !Map.Annotations.Cordon )
        Map.Annotations.Cordon = RMF->Cordon;

    for ( int i = 0; i < 3; ++i )
    {
        auto pImage = std::make_shared<ReferenceImage_t>();
        const auto Record = Images.value( i ).toMap();

        if ( Images.isEmpty() && RMF && !RMF->Backgrounds[i].strPath.empty() )
        {
            const auto &Source = RMF->Backgrounds[i];
            pImage->strPath = QString::fromStdString( Source.strPath );
            pImage->dblScaleX = pImage->dblScaleY = Source.dblScale > 0 && Source.dblScale <= 65536 ? Source.dblScale : 1;
            pImage->dblX = Source.iX;
            pImage->dblY = Source.iY;
            pImage->bFilter = Source.iFilter != 0;
            pImage->bInvert = Source.iInvert != 0;
            pImage->iBrightness = std::clamp( int( Source.iBrightness ), 0, 510 );
            pImage->bShow = false;
        }
        else if ( !Record.isEmpty() )
        {
            pImage->strPath = Record.value( "path" ).toString();
            pImage->dblX = Record.value( "x" ).toDouble();
            pImage->dblY = Record.value( "y" ).toDouble();
            pImage->dblScaleX = Record.value( "scaleX" ).toDouble();
            pImage->dblScaleY = Record.value( "scaleY" ).toDouble();
            pImage->dblRotation = Record.value( "angle" ).toDouble();
            pImage->bLock = Record.value( "lock" ).toBool();
            pImage->bFilter = Record.value( "filter" ).toBool();
            pImage->bInvert = Record.value( "invert" ).toBool();
            pImage->bShow = Record.value( "show" ).toBool();
            pImage->iBrightness = Record.value( "brightness" ).toInt();
            pImage->iOpacity = Record.value( "opacity" ).toInt();

            if ( Record.value( "local" ).toBool() )
            {
                pImage->strPath = Directory.absoluteFilePath( pImage->strPath );

                if ( !LoadImage( *pImage ) )
                {
                    pImage->bShow = false;
                    LogMessage( tr( "Cannot load background image %1" ).arg( pImage->strPath ), QtWarningMsg );
                }
            }
        }
        else
            continue;

        Map.Annotations.Backgrounds[i] = pImage;
    }

    if ( !Images.isEmpty() || RMF )
        UpdateAnnotationViews( Map );
}

}
