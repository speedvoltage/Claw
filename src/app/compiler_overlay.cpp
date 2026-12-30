#include "compiler_overlay.h"
#include "main_window.h"
#include "map_window.h"

#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDesktopServices>
#include <QDir>
#include <QUrl>
#include <QFileDialog>
#include <QFormLayout>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QStatusBar>

#include <cmath>

namespace claw
{

namespace
{

constexpr int MAX_OVERLAY_POINTS = 512 * 1024;

QString HullPath( const QString &strPath, int iHull )
{
    const QFileInfo Info( strPath );
    const auto strBase = Info.dir().filePath( Info.completeBaseName() );

    if ( QFileInfo::exists( strBase + ".p" + QString::number( iHull ) ) )
        return strBase + ".p" + QString::number( iHull );

    return strBase + ".P" + QString::number( iHull );
}

bool ReadPosition( const QList<QByteArray> &Fields, int i, Vec3 &Point )
{
    bool bX{}, bY{}, bZ{};
    Point = { Fields[i].toDouble( &bX ), Fields[i + 1].toDouble( &bY ), Fields[i + 2].toDouble( &bZ ) };

    return bX && bY && bZ && IsFinite( Point ) && std::max( { std::abs( Point.dblX ), std::abs( Point.dblY ), std::abs( Point.dblZ ) } ) < 1e7;
}

}

bool ReadPortalHeader( QFile &File, int &nLeaves, int &nPortals )
{
    auto Leaves = File.readLine( 64 ).trimmed();

    if ( Leaves == "PRT1" || Leaves == "PRT2" || Leaves == "PRT1-AM" )
        Leaves = File.readLine( 64 ).trimmed();

    bool bLeaves{}, bPortals{};
    nLeaves = Leaves.toInt( &bLeaves );
    nPortals = File.readLine( 64 ).trimmed().toInt( &bPortals );

    return bLeaves && bPortals && nLeaves > 0 && nLeaves <= MAX_OVERLAY_POINTS && nPortals >= 0 && nPortals <= MAX_OVERLAY_POINTS / 3;
}

static QString ReadPortals( QFile &File, CompilerOverlay_t &Result )
{
    int nPortals{};

    if ( !ReadPortalHeader( File, Result.nLeaves, nPortals ) )
        return "Invalid portal or leaf count.";

    int nDetails{};
    int nPoints{};

    while ( !File.atEnd() )
    {
        const auto Line = File.readLine( 65536 ).simplified();

        if ( Line.isEmpty() )
            continue;

        // Peter: Detail-aware BSP writes a count for each visibility leaf before the portals.
        if ( Result.Polygons.empty() && !Line.contains( ' ' ) )
        {
            bool bValid{};
            const int nDetailLeaves = Line.toInt( &bValid );

            if ( !bValid || nDetailLeaves < 0 || ++nDetails > Result.nLeaves )
                return "Invalid detail leaf count.";

            continue;
        }

        const auto Fields = Line.split( '(' );
        const auto Header = Fields.first().simplified().split( ' ' );

        if ( Header.size() != 3 || Result.Polygons.size() >= std::size_t( nPortals ) )
            return "Unexpected portal record.";

        CompilerPolygon_t Polygon;
        bool bCount{}, bFront{}, bBack{};
        const int nCount = Header[0].toInt( &bCount );
        Polygon.iFront = Header[1].toInt( &bFront );
        Polygon.iBack = Header[2].toInt( &bBack );

        if ( !bCount || nCount < 3 || nCount > 256 || Fields.size() != nCount + 1 || nCount > MAX_OVERLAY_POINTS - nPoints ||
             !bFront || !bBack || Polygon.iFront < 0 || Polygon.iBack < 0 || Polygon.iFront >= Result.nLeaves || Polygon.iBack >= Result.nLeaves ||
             Polygon.iFront == Polygon.iBack )
            return QString( "Invalid vertex count or leaf reference in portal %1." ).arg( Result.Polygons.size() + 1 );

        for ( int i = 1; i <= nCount; ++i )
        {
            auto Token = Fields[i].trimmed();

            if ( !Token.endsWith( ')' ) )
                return "Unclosed portal vertex.";

            Token.chop( 1 );
            const auto Values = Token.simplified().split( ' ' );
            Vec3 Point;

            if ( Values.size() != 3 || !ReadPosition( Values, 0, Point ) )
                return "Invalid portal coordinate.";

            if ( i == 1 )
                Polygon.Bounds = { Point, Point };
            else
                Polygon.Bounds.Include( Point );

            Polygon.Points.push_back( Point );
        }

        nPoints += nCount;
        Result.Polygons.push_back( std::move( Polygon ) );
    }

    if ( Result.Polygons.size() != std::size_t( nPortals ) || ( nDetails && nDetails != Result.nLeaves ) || File.error() != QFileDevice::NoError )
        return "Incomplete portal or detail leaf records.";

    return {};
}

QString ReadCompilerOverlay( const QString &strPath, CompilerOverlay_t &Overlay )
{
    QFile File( strPath );

    if ( !File.open( QIODevice::ReadOnly ) || File.size() > MAX_OVERLAY_BYTES )
        return "Cannot read compiler diagnostic or it exceeds 64 MiB.";

    const auto strType = QFileInfo( strPath ).suffix().toLower();

    if ( strType == "prt" )
    {
        CompilerOverlay_t Portals;
        Portals.strPath = strPath;
        const auto strError = ReadPortals( File, Portals );

        if ( strError.isEmpty() )
            Overlay = std::move( Portals );

        return strError;
    }

    if ( strType.size() != 2 || !strType.startsWith( 'p' ) || !QString( "0123" ).contains( strType.back() ) )
        return "Expected a .p0, .p1, .p2 or .p3 file.";

    CompilerOverlay_t Result;
    Result.strPath = strPath;
    int nPoints{};
    int nLines{};
    bool bTerminated = false;

    const auto fnError = [&]
    {
        return QString( "Invalid or incomplete hull polygon near line %1." ).arg( nLines );
    };

    while ( !File.atEnd() )
    {
        ++nLines;
        const auto Line = File.readLine( 512 ).simplified();

        if ( Line.isEmpty() )
            continue;

        // Peter: Traditional hulls store plane, texture, contents and count.
        // Detail-aware compilers prefix that record with the detail level.
        const auto Header = Line.split( ' ' );

        if ( Header.size() != 4 && Header.size() != 5 )
            return fnError();

        int nVertices{};
        bTerminated = true;

        for ( const auto &Field : Header )
        {
            bool bValid{};
            nVertices = Field.toInt( &bValid );

            if ( !bValid )
                return fnError();

            bTerminated &= nVertices == -1;
        }

        if ( bTerminated )
            continue;

        if ( nVertices < 3 || nVertices > 256 || nVertices > MAX_OVERLAY_POINTS - nPoints )
            return fnError();

        CompilerPolygon_t Polygon;

        for ( int i = 0; i < nVertices; ++i )
        {
            ++nLines;
            const auto Fields = File.readLine( 512 ).simplified().split( ' ' );
            Vec3 Point;

            if ( Fields.size() != 3 || !ReadPosition( Fields, 0, Point ) )
                return fnError();

            if ( !i )
                Polygon.Bounds = { Point, Point };
            else
                Polygon.Bounds.Include( Point );

            Polygon.Points.push_back( Point );
        }

        Result.Polygons.push_back( std::move( Polygon ) );
        nPoints += nVertices;
    }

    if ( !bTerminated || !nPoints || File.error() != QFileDevice::NoError )
        return fnError();

    Overlay = std::move( Result );

    return {};
}

void OpenCompilerFiles( QWidget *pParent, const QString &strDirectory )
{
    if ( strDirectory.isEmpty() || !QDir( strDirectory ).exists() )
    {
        QMessageBox::information( pParent, QObject::tr( "Compiler Files" ),
                                  QObject::tr( "Run CSG to generate hulls or BSP to generate portals for this map." ) );

        return;
    }

    if ( !QDesktopServices::openUrl( QUrl::fromLocalFile( strDirectory ) ) )
        QMessageBox::warning( pParent, QObject::tr( "Compiler Files" ), QDir::toNativeSeparators( strDirectory ) );
}

void CMainWindow::InitializeCompilerOverlays( QMenu *pMenu )
{
    MapAction( pMenu, tr( "Open Compiler Files" ), {}, [this]( CMapWindow &Window )
               {
                   OpenCompilerFiles( this, CompilerFilesDirectory( *Window.Map() ) );
               } );
    MapAction( pMenu, tr( "Load Hull File..." ), {}, [this]( CMapWindow &Window )
               {
                   const auto strFile = QFileDialog::getOpenFileName( this, tr( "Load Hull File" ), CompilerFilesDirectory( *Window.Map() ), tr( "Collision hulls (*.p0 *.p1 *.p2 *.p3 *.P0 *.P1 *.P2 *.P3)" ) );

                   if ( !strFile.isEmpty() )
                       LoadCompilerOverlay( *Window.Map(), strFile, true );
               } );
    MapAction( pMenu, tr( "Hull Display..." ), {}, [this]( CMapWindow &Window )
               {
                   EditCompilerOverlay( *Window.Map(), false );
               } );
    MapAction( pMenu, tr( "Unload Hull File" ), {}, [this]( CMapWindow &Window )
               {
                   auto &Map = *Window.Map();
                   Map.Annotations.pHull.reset();
                   UpdateAnnotationViews( Map );
               } );

    m_pLoadHulls = pMenu->addAction( tr( "Load Hulls after CSG" ) );
    m_pLoadHulls->setCheckable( true );
    m_pLoadHulls->setChecked( m_Settings.Value( "Overlays/LoadHulls", false ).toBool() );
    connect( m_pLoadHulls, &QAction::toggled, this, [this]( bool bLoad )
             {
                 m_Settings.SetValue( "Overlays/LoadHulls", bLoad );
             } );
    MapAction( pMenu, tr( "Load Portal File..." ), {}, [this]( CMapWindow &Window )
               {
                   const auto strFile = QFileDialog::getOpenFileName( this, tr( "Load Portal File" ), CompilerFilesDirectory( *Window.Map() ), tr( "Portals (*.prt *.PRT)" ) );

                   if ( !strFile.isEmpty() )
                       LoadCompilerOverlay( *Window.Map(), strFile, true );
               } );
    MapAction( pMenu, tr( "Portal Display..." ), {}, [this]( CMapWindow &Window )
               {
                   EditCompilerOverlay( *Window.Map(), true );
               } );
    MapAction( pMenu, tr( "Unload Portal File" ), {}, [this]( CMapWindow &Window )
               {
                   Window.Map()->Annotations.pPortals.reset();
                   UpdateAnnotationViews( *Window.Map() );
               } );

    m_pLoadPortals = pMenu->addAction( tr( "Load Portals after BSP" ) );
    m_pLoadPortals->setCheckable( true );
    m_pLoadPortals->setChecked( m_Settings.Value( "Overlays/LoadPortals", false ).toBool() );
    connect( m_pLoadPortals, &QAction::toggled, this, [this]( bool bLoad )
             {
                 m_Settings.SetValue( "Overlays/LoadPortals", bLoad );
             } );
    pMenu->addSeparator();
}

void CMainWindow::LoadCompilerOverlay( OpenMap_t &Map, const QString &strPath, bool bManual )
{
    auto pOverlay = std::make_shared<CompilerOverlay_t>();
    const auto strError = ReadCompilerOverlay( strPath, *pOverlay );

    if ( !strError.isEmpty() )
    {
        if ( bManual )
            QMessageBox::warning( this, tr( "Load Compiler Diagnostic" ), strError );
        else
            statusBar()->showMessage( strError, 10000 );

        return;
    }

    pOverlay->Version = Map.Document.Version();

    if ( pOverlay->nLeaves )
    {
        Map.Annotations.pPortals = pOverlay;
        UpdateAnnotationViews( Map );
        statusBar()->showMessage( tr( "%1 portals connecting %2 leaves" ).arg( pOverlay->Polygons.size() ).arg( pOverlay->nLeaves ), 8000 );

        return;
    }

    pOverlay->iHull = strPath.back().digitValue();
    Map.Annotations.pHull = pOverlay;
    UpdateAnnotationViews( Map );
    statusBar()->showMessage( tr( "Hull %1 - %2 polygons. Use Map > Hull Display to switch hulls." ).arg( strPath.back() ).arg( pOverlay->Polygons.size() ), 8000 );
}

void CMainWindow::EditCompilerOverlay( OpenMap_t &Map, bool bPortals )
{
    auto &pTarget = bPortals ? Map.Annotations.pPortals : Map.Annotations.pHull;
    const auto pCurrent = pTarget;

    if ( !pCurrent )
    {
        statusBar()->showMessage( tr( "Load the diagnostic file first." ), 5000 );

        return;
    }

    QDialog Dialog( this );
    Dialog.setWindowTitle( bPortals ? tr( "Portal Display" ) : tr( "Hull Display" ) );
    auto pLayout = new QFormLayout( &Dialog );
    auto pFile = new QComboBox( &Dialog );
    auto pInspect = new QSpinBox( &Dialog );
    const int iCurrent = bPortals ? 0 : pCurrent->strPath.back().digitValue();
    pInspect->setVisible( bPortals );
    pFile->setVisible( !bPortals );

    if ( bPortals )
    {
        pInspect->setRange( 0, int( pCurrent->Polygons.size() ) );
        pInspect->setSpecialValueText( tr( "All" ) );
        pLayout->addRow( tr( "Isolate portal" ), pInspect );
        auto pLeaves = new QLabel;
        pLayout->addRow( pLeaves );
        const auto fnDescribe = [pLeaves, pCurrent]( int iIndex )
        {
            if ( !iIndex )
                pLeaves->setText( tr( "%1 portals, %2 leaves" ).arg( pCurrent->Polygons.size() ).arg( pCurrent->nLeaves ) );
            else
            {
                const auto &Polygon = pCurrent->Polygons[iIndex - 1];
                pLeaves->setText( tr( "Connects leaves %1 and %2" ).arg( Polygon.iFront ).arg( Polygon.iBack ) );
            }
        };
        connect( pInspect, &QSpinBox::valueChanged, &Dialog, fnDescribe );
        pInspect->setValue( pCurrent->iInspect );
        fnDescribe( pCurrent->iInspect );
    }
    else
    {
        const QStringList Names{ tr( "0 - Point" ), tr( "1 - Standing" ), tr( "2 - Large" ), tr( "3 - Crouching" ) };

        for ( int i = 0; i < 4; ++i )
            if ( i == iCurrent || QFileInfo::exists( HullPath( pCurrent->strPath, i ) ) )
                pFile->addItem( Names[i], i );

        pFile->setCurrentIndex( pFile->findData( iCurrent ) );
        pLayout->addRow( tr( "Hull" ), pFile );
        pLayout->addRow( new QLabel( tr( "Current hull has %1 polygons. Sizes depend on compiler settings." ).arg( pCurrent->Polygons.size() ) ) );
    }

    const auto fnCheck = [&]( const QString &strLabel, bool bValue )
    {
        auto pCheck = new QCheckBox( strLabel );
        pCheck->setChecked( bValue );
        pLayout->addRow( pCheck );

        return pCheck;
    };

    auto pOrtho = fnCheck( tr( "Show in 2D" ), pCurrent->bOrtho );
    auto pCamera = fnCheck( tr( "Show in 3D" ), pCurrent->bCamera );
    auto pOnly = fnCheck( bPortals ? tr( "Portals only" ) : tr( "Hull only" ), pCurrent->bOnly );
    auto pSelection = fnCheck( tr( "Within selection bounds" ), pCurrent->bSelection );
    auto pFill = fnCheck( tr( "Fill polygons" ), pCurrent->bFill );
    auto pOpacity = new QSpinBox;
    pOpacity->setRange( 0, 100 );
    pOpacity->setSuffix( "%" );
    pOpacity->setValue( pCurrent->nOpacity );
    pLayout->addRow( tr( "Fill opacity" ), pOpacity );

    auto &Colors = m_Options.Views.Colors.Values;
    auto Color = Colors[bPortals ? ViewColors_t::Portal : ViewColors_t::Hull0 + iCurrent];
    auto pColor = new QPushButton( Color.name() );
    pLayout->addRow( tr( "Colour" ), pColor );
    connect( pFile, &QComboBox::currentIndexChanged, &Dialog, [&]
             {
                 Color = Colors[ViewColors_t::Hull0 + pFile->currentData().toInt()];
                 pColor->setText( Color.name() );
             } );
    connect( pColor, &QPushButton::clicked, &Dialog, [&]
             {
                 const auto Choice = QColorDialog::getColor( Color, &Dialog );

                 if ( Choice.isValid() )
                 {
                     Color = Choice;
                     pColor->setText( Color.name() );
                 }
             } );

    auto pButtons = new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel );
    connect( pButtons, &QDialogButtonBox::accepted, &Dialog, &QDialog::accept );
    connect( pButtons, &QDialogButtonBox::rejected, &Dialog, &QDialog::reject );
    pLayout->addRow( pButtons );

    if ( Dialog.exec() != QDialog::Accepted )
        return;

    const int iHull = pFile->currentData().toInt();
    auto pOverlay = std::make_shared<CompilerOverlay_t>();

    if ( iHull != iCurrent )
    {
        const auto strError = ReadCompilerOverlay( HullPath( pCurrent->strPath, iHull ), *pOverlay );

        if ( !strError.isEmpty() )
        {
            QMessageBox::warning( this, Dialog.windowTitle(), strError );

            return;
        }

        pOverlay->Version = pCurrent->Version;
    }
    else
        *pOverlay = *pCurrent;

    pOverlay->iHull = iHull;
    pOverlay->nOpacity = pOpacity->value();
    pOverlay->bFill = pFill->isChecked();
    pOverlay->bOnly = pOnly->isChecked();
    pOverlay->bSelection = pSelection->isChecked();
    pOverlay->bCamera = pCamera->isChecked();
    pOverlay->bOrtho = pOrtho->isChecked();
    pOverlay->iInspect = pInspect->value();
    Colors[bPortals ? ViewColors_t::Portal : ViewColors_t::Hull0 + iHull] = Color;
    m_Options.Save( m_Settings );
    SetPreferences();

    if ( pOverlay->bOnly )
    {
        auto &pOther = bPortals ? Map.Annotations.pHull : Map.Annotations.pPortals;

        if ( pOther && pOther->bOnly )
        {
            auto pUpdated = std::make_shared<CompilerOverlay_t>( *pOther );
            pUpdated->bOnly = false;
            pOther = pUpdated;
        }
    }

    pTarget = pOverlay;
    UpdateAnnotationViews( Map );
}

}
