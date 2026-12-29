#include "brush_repair.h"
#include "source_archive.h"
#include <QFile>
#include <QFileDialog>
#include "view_state.h"
#include "io/source_plane.h"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPainter>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <limits>
#include <sstream>

namespace claw
{

namespace
{

bool Displayable( Vec3 vecPoint )
{
    return IsFinite( vecPoint ) && std::max( { std::abs( vecPoint.dblX ), std::abs( vecPoint.dblY ), std::abs( vecPoint.dblZ ) } ) <= 1e7;
}

// Peter: Fill only a planar convex polygon. Test every edge against
// every vertex so crossed polygons stay wireframe.
bool CanFill( std::span<const Vec3> Points )
{
    if ( Points.size() < 3 || Points.size() > 64 || !std::ranges::all_of( Points, Displayable ) )
        return false;

    const auto Plane = MapFacePlane( { Points[0], Points[1], Points[2] } );
    const auto Unit = Plane ? Plane->Unit() : std::nullopt;

    if ( !Unit )
        return false;

    for ( std::size_t i = 0; i < Points.size(); ++i )
    {
        const auto vecNext = Points[( i + 1 ) % Points.size()];
        const auto vecEdge = vecNext - Points[i];

        if ( vecNext == Points[i] || std::abs( Dot( Unit->vecNormal, Points[i] ) - Unit->dblDistance ) > 1e-5 )
            return false;

        for ( auto vecPoint : Points )
            if ( Dot( Cross( vecEdge, vecPoint - Points[i] ), Unit->vecNormal ) > 1e-6 )
                return false;
    }

    return true;
}

QString Number( double dblValue )
{
    return QString::number( dblValue, 'g', 17 );
}

QString Coordinates( Vec3 vecPoint )
{
    return Number( vecPoint.dblX ) + " " + Number( vecPoint.dblY ) + " " + Number( vecPoint.dblZ );
}

QString Points( std::span<const Vec3> Vertices )
{
    QStringList Lines;

    for ( auto vecPoint : Vertices )
        Lines << Coordinates( vecPoint );

    return Lines.join( '\n' );
}

bool ReadPoints( const QString &strText, std::vector<Vec3> &Vertices )
{
    if ( strText.size() > 32768 )
        return false;

    std::istringstream Input( strText.toStdString() );
    Input.imbue( std::locale::classic() );
    Vertices.clear();

    while ( !( Input >> std::ws ).eof() )
    {
        Vec3 vecPoint;

        if ( !( Input >> vecPoint.dblX >> vecPoint.dblY >> vecPoint.dblZ ) || !IsFinite( vecPoint ) || Vertices.size() >= CBrush::MAX_FACES )
            return false;

        Vertices.push_back( vecPoint );
    }

    return true;
}

template <typename... Numbers>
bool ReadNumbers( const QString &strText, Numbers &...Values )
{
    std::istringstream Input( strText.toStdString() );
    Input.imbue( std::locale::classic() );

    return ( Input >> ... >> Values ) && ( Input >> std::ws ).eof() && ( std::isfinite( Values ) && ... );
}

// Peter: Project only finite source handles. Dragging leaves the depth
// coordinate unchanged and edits the same numeric draft as the form.
class CRepairView final : public QWidget
{
public:
    explicit CRepairView( const MapRetainedBrush_t &Original, QPlainTextEdit &Vertices, QPlainTextEdit &PlanePoints )
        : m_Vertices( Vertices ), m_PlanePoints( PlanePoints )
    {
        DrawRetainedBrush( Original, false, &m_Original );
        setMinimumSize( 225, 210 );
        setObjectName( "RepairView" );
    }

    void SetProjection( int iProjection )
    {
        m_iProjection = iProjection;
        m_Drag.reset();
        update();
    }

    void SetPreview( const CBrush *pBrush )
    {
        m_Proposed.clear();

        if ( pBrush )
        {
            for ( const auto &Face : pBrush->Faces() )
            {
                auto vecLast = pBrush->Vertices()[Face.Winding.back()];

                for ( auto iVertex : Face.Winding )
                {
                    const auto vecPoint = pBrush->Vertices()[iVertex];

                    if ( Displayable( vecPoint ) && Displayable( vecLast ) )
                        m_Proposed.emplace_back( vecLast, vecPoint );

                    vecLast = vecPoint;
                }
            }
        }

        update();
    }

private:
    QPointF Project( Vec3 vecPoint ) const
    {
        if ( m_iProjection == 1 )
            return { vecPoint.dblY, -vecPoint.dblZ };

        if ( m_iProjection == 2 )
            return { vecPoint.dblX, -vecPoint.dblZ };

        return { vecPoint.dblX, -vecPoint.dblY };
    }

    QPointF Pixel( Vec3 vecPoint ) const
    {
        return ( Project( vecPoint ) - m_Center ) * m_dblScale + QRectF( rect() ).center();
    }

    QPlainTextEdit &Field() const
    {
        return m_Vertices.toPlainText().trimmed().isEmpty() ? m_PlanePoints : m_Vertices;
    }

    void paintEvent( QPaintEvent * ) override
    {
        QPainter Painter( this );
        Painter.fillRect( rect(), QColor( 32, 35, 40 ) );
        Painter.setRenderHint( QPainter::Antialiasing );
        std::vector<Vec3> Handles;

        if ( !ReadPoints( Field().toPlainText(), Handles ) || !std::ranges::all_of( Handles, Displayable ) )
            Handles.clear();

        if ( !m_Drag )
        {
            std::optional<Bounds_t> Bounds;
            const auto fnInclude = [&]( Vec3 vecPoint )
            {
                if ( Bounds )
                    Bounds->Include( vecPoint );
                else
                    Bounds = Bounds_t{ vecPoint, vecPoint };
            };

            for ( const auto &Line : m_Original.Lines )
            {
                fnInclude( Line.vecStart );
                fnInclude( Line.vecEnd );
            }

            for ( const auto &Line : m_Proposed )
                fnInclude( Line.first );

            for ( auto vecPoint : Handles )
                fnInclude( vecPoint );

            if ( !Bounds )
                return;

            m_Center = Project( ( Bounds->vecMins + Bounds->vecMaxs ) * 0.5 );
            const auto Extent = Project( Bounds->vecMaxs - Bounds->vecMins );
            m_dblScale = std::min( ( width() - 34 ) / std::max( 1.0, std::abs( Extent.x() ) ),
                                   ( height() - 34 ) / std::max( 1.0, std::abs( Extent.y() ) ) );
        }

        Painter.setPen( QPen( QColor( 255, 91, 83 ), 2 ) );

        for ( const auto &Line : m_Original.Lines )
            Painter.drawLine( Pixel( Line.vecStart ), Pixel( Line.vecEnd ) );

        Painter.setPen( QPen( QColor( 83, 229, 171 ), 1.5, Qt::DashLine ) );

        for ( const auto &Line : m_Proposed )
            Painter.drawLine( Pixel( Line.first ), Pixel( Line.second ) );

        Painter.setPen( QColor( 255, 220, 135 ) );
        Painter.setBrush( QColor( 251, 176, 47 ) );

        for ( auto vecPoint : Handles )
            Painter.drawEllipse( Pixel( vecPoint ), 4, 4 );
    }

    void mousePressEvent( QMouseEvent *pEvent ) override
    {
        if ( pEvent->button() != Qt::LeftButton || Field().isReadOnly() || !ReadPoints( Field().toPlainText(), m_Points ) )
            return;

        for ( std::size_t i = 0; i < m_Points.size(); ++i )
        {
            if ( Displayable( m_Points[i] ) && QLineF( Pixel( m_Points[i] ), pEvent->position() ).length() <= 6 )
            {
                m_Drag = i;
                m_Press = pEvent->position();
                break;
            }
        }
    }

    void mouseMoveEvent( QMouseEvent *pEvent ) override
    {
        if ( !m_Drag || !( pEvent->buttons() & Qt::LeftButton ) )
            return;

        auto Edited = m_Points;
        auto &Point = Edited[*m_Drag];
        const auto Delta = ( pEvent->position() - m_Press ) / m_dblScale;
        ( m_iProjection == 1 ? Point.dblY : Point.dblX ) += Delta.x();
        ( m_iProjection == 0 ? Point.dblY : Point.dblZ ) -= Delta.y();
        Field().setPlainText( Points( Edited ) );
    }

    void mouseReleaseEvent( QMouseEvent * ) override
    {
        m_Drag.reset();
        update();
    }

    QPlainTextEdit &m_Vertices;
    QPlainTextEdit &m_PlanePoints;
    GeometryOverlay_t m_Original;
    std::vector<std::pair<Vec3, Vec3>> m_Proposed;
    std::vector<Vec3> m_Points;
    std::optional<std::size_t> m_Drag;
    QPointF m_Center;
    QPointF m_Press;
    double m_dblScale = 1;
    int m_iProjection{};
};

QString Summary( const MapRetainedBrush_t &Before, const CBrush &Brush )
{
    double dblFarthest = 0;
    bool bMeasured = false;
    bool bTopology = Before.Faces.size() != Brush.Faces().size();
    QStringList Changed;

    for ( std::size_t i = 0; i < Brush.Faces().size(); ++i )
    {
        const auto &Face = Brush.Faces()[i];
        bool bChanged = i >= Before.Faces.size() || Face.Texture != Before.Faces[i].Texture;

        if ( i < Before.Loops.size() && !Before.Loops[i].Vertices.empty() )
        {
            const auto &Vertices = Before.Loops[i].Vertices;
            bTopology |= Vertices.size() != Face.Winding.size();
            bMeasured = true;

            for ( auto vecPoint : Vertices )
            {
                double dblClosest = std::numeric_limits<double>::max();

                for ( auto iVertex : Face.Winding )
                {
                    const auto vecDelta = vecPoint - Brush.Vertices()[iVertex];
                    dblClosest = std::min( dblClosest, std::hypot( vecDelta.dblX, vecDelta.dblY, vecDelta.dblZ ) );
                }

                bChanged |= dblClosest > 1e-10;
                dblFarthest = std::max( dblFarthest, dblClosest );
            }
        }
        else
            bChanged = true;

        if ( bChanged )
            Changed << QString::number( i + 1 );
    }

    return QObject::tr( "%1 faces, %2 vertices, volume %3 cubic units. Original volume unverified. Maximum corner to nearest face vertex distance %4. %5 Changed or rebuilt faces %6." )
        .arg( Brush.Faces().size() )
        .arg( Brush.Vertices().size() )
        .arg( Brush.Volume(), 0, 'g', 10 )
        .arg( bMeasured ? Number( dblFarthest ) : QObject::tr( "unknown" ),
              bTopology ? QObject::tr( "Face or corner count changes." ) : QObject::tr( "No known count changes." ),
              Changed.empty() ? QObject::tr( "none" ) : Changed.join( ", " ).left( 140 ) );
}

}

std::optional<Bounds_t> DrawRetainedBrush( const MapRetainedBrush_t &Record, bool bSelected, GeometryOverlay_t *pGraph )
{
    std::optional<Bounds_t> Bounds;

    if ( Record.bOpaque && Record.strProblem.find( "Non-finite" ) != std::string::npos )
        return {};

    const Vec3 vecColor = bSelected ? Vec3{ 1, 0.6, 0.1 } : Vec3{ 1, 0.05, 0.05 };

    for ( std::size_t i = 0; i < Record.Faces.size(); ++i )
    {
        const bool bWinding = i < Record.Loops.size() && !Record.Loops[i].Vertices.empty();
        const auto Vertices = bWinding ? std::span<const Vec3>( Record.Loops[i].Vertices ) : std::span<const Vec3>( Record.Faces[i].Points );

        if ( pGraph && bWinding && pGraph->PrimitiveTriangles.size() < 300000 && CanFill( Vertices ) )
        {
            for ( std::size_t j = 2; j < Vertices.size(); ++j )
                pGraph->PrimitiveTriangles.insert( pGraph->PrimitiveTriangles.end(), { Vertices[0], Vertices[j - 1], Vertices[j] } );
        }

        for ( std::size_t j = 0; j < Vertices.size(); ++j )
        {
            const auto vecPoint = Vertices[j];

            if ( !Displayable( vecPoint ) )
                continue;

            if ( Bounds )
                Bounds->Include( vecPoint );
            else
                Bounds = Bounds_t{ vecPoint, vecPoint };

            if ( !pGraph || pGraph->Lines.size() >= 200000 )
                continue;

            const auto vecNext = Vertices[( j + 1 ) % Vertices.size()];

            if ( Displayable( vecNext ) && vecNext != vecPoint )
                pGraph->Lines.push_back( { vecPoint, vecNext, vecColor, {}, true, false, Record.nIdentity } );

            if ( pGraph->Handles.size() < 100000 && ( bSelected || !bWinding || Vertices.size() == 1 ) )
                pGraph->Handles.push_back( { vecPoint, vecColor, false, false } );
        }
    }

    return Bounds;
}

void ShowOriginalRecord( QWidget &Parent, const MapSource_t &Source, const MapRetainedBrush_t *pRecord )
{
    const auto nTotal = Source.nUncompressed ? std::size_t( Source.nUncompressed ) : Source.strBytes.size();
    const auto iStart = std::min( nTotal, pRecord ? pRecord->iStart : Source.iUndecoded );
    const auto iEnd = pRecord ? std::clamp( pRecord->iEnd, iStart, nTotal ) : nTotal;
    const auto nSize = std::min<std::size_t>( iEnd - iStart, 65536 );
    QByteArray Bytes;

    if ( Source.nUncompressed )
    {
        if ( !ReadArchivedSource( Source, &Bytes ) )
            return;
    }
    else
        Bytes = QByteArray::fromRawData( Source.strBytes.data() + iStart, qsizetype( nSize ) );

    QDialog Dialog( &Parent );
    Dialog.setWindowTitle( QObject::tr( "Original %1 %2 record" ).arg( QString::fromStdString( Source.strFormat ), QString::fromStdString( Source.strVersion ) ) );
    auto pLayout = new QVBoxLayout( &Dialog );
    pLayout->addWidget( new QLabel( QObject::tr( "Offset %1. Showing %2 of %3 bytes from the immutable source." ).arg( iStart ).arg( nSize ).arg( iEnd - iStart ) ) );
    auto pText = new QPlainTextEdit;
    pText->setReadOnly( true );

    if ( Source.strFormat == "MAP" || Source.strFormat == "VMF" || Source.strFormat == "SMF" )
        pText->setPlainText( QString::fromUtf8( Bytes ) );
    else
    {
        QString strDump;

        for ( qsizetype i = 0; i < Bytes.size(); i += 16 )
            strDump += QString::number( iStart + i ) + "    " + QString::fromLatin1( Bytes.mid( i, 16 ).toHex( ' ' ) ) + "\n";

        pText->setPlainText( strDump );
    }

    pLayout->addWidget( pText );
    auto *pExtract = new QPushButton( QObject::tr( "Extract Complete Original File..." ) );
    pLayout->addWidget( pExtract );
    QObject::connect( pExtract, &QPushButton::clicked, &Dialog, [&]
                      {
                          const auto strPath = QFileDialog::getSaveFileName( &Dialog, QObject::tr( "Extract to a New File" ) );

                          if ( strPath.isEmpty() )
                              return;

                          QFile File( strPath );

                          if ( !File.open( QIODevice::WriteOnly | QIODevice::NewOnly ) )
                          {
                              QMessageBox::warning( &Dialog, QObject::tr( "Choose an unused filename" ), File.errorString() );

                              return;
                          }

                          if ( !ReadArchivedSource( Source, nullptr, &File ) || !File.flush() )
                          {
                              File.remove();
                              QMessageBox::warning( &Dialog, QObject::tr( "Extraction failed" ), QObject::tr( "Could not write the complete original file." ) );
                          }
                      } );

    Dialog.resize( 720, 440 );
    Dialog.exec();
}

std::optional<EditResult> ShowBrushRepair( QWidget &Parent, CDocument &Document, const RetainedView_t &Item )
{
    const auto Version = Document.Version();
    const auto Source = Document.Metadata().pSource;
    const auto Original = *Item.pRecord;
    auto Draft = Original;
    Draft.Loops.resize( Draft.Faces.size() );
    QDialog Dialog( &Parent );
    Dialog.setObjectName( "BrushRepair" );
    Dialog.setWindowTitle( QObject::tr( "Inspect and Repair Brush" ) );
    auto pLayout = new QVBoxLayout( &Dialog );
    auto pReason = new QLabel( QString::fromStdString( Draft.strProblem ) );
    pReason->setWordWrap( true );
    pReason->setTextFormat( Qt::PlainText );
    pLayout->addWidget( pReason );
    auto pTools = new QHBoxLayout;
    pLayout->addLayout( pTools );
    auto pFace = new QComboBox;
    pFace->setObjectName( "RepairFace" );
    pTools->addWidget( pFace, 1 );
    auto pAdd = new QPushButton( QObject::tr( "Add Face" ) );
    auto pRemove = new QPushButton( QObject::tr( "Remove Face" ) );
    auto pReverse = new QPushButton( QObject::tr( "Reverse Winding" ) );
    auto pOriginal = new QPushButton( QObject::tr( "Show Original" ) );

    for ( auto *pButton : { pAdd, pRemove, pReverse, pOriginal } )
        pTools->addWidget( pButton );

    pOriginal->setEnabled( bool( Source ) );
    QObject::connect( pOriginal, &QPushButton::clicked, &Dialog, [&]
                      {
                          ShowOriginalRecord( Dialog, *Source, &Original );
                      } );
    auto pForm = new QFormLayout;
    auto pEditor = new QHBoxLayout;
    pLayout->addLayout( pEditor );
    pEditor->addLayout( pForm, 2 );
    auto pVertices = new QPlainTextEdit;
    pVertices->setObjectName( "RepairVertices" );
    pVertices->setMaximumHeight( 112 );
    pForm->addRow( QObject::tr( "Vertices (X Y Z)" ), pVertices );
    auto pPoints = new QPlainTextEdit;
    pPoints->setObjectName( "RepairPlanePoints" );
    pPoints->setMaximumHeight( 76 );
    pForm->addRow( QObject::tr( "Three plane points" ), pPoints );
    auto pPlane = new QLineEdit;
    pPlane->setObjectName( "RepairPlane" );
    pForm->addRow( QObject::tr( "Normal X Y Z and distance" ), pPlane );
    auto pTexture = new QLineEdit;
    pForm->addRow( QObject::tr( "Texture" ), pTexture );
    auto pU = new QLineEdit;
    auto pV = new QLineEdit;
    auto pRotation = new QLineEdit;
    pForm->addRow( QObject::tr( "U axis X Y Z, shift, scale" ), pU );
    pForm->addRow( QObject::tr( "V axis X Y Z, shift, scale" ), pV );
    pForm->addRow( QObject::tr( "Rotation" ), pRotation );
    auto pBasis = new QComboBox;
    pBasis->setObjectName( "RepairBasis" );
    pBasis->addItems( { QObject::tr( "Intersect plane points" ), QObject::tr( "Intersect stored planes" ), QObject::tr( "Rebuild from winding vertices" ) } );
    pBasis->setCurrentIndex( !Draft.Loops.empty() && Draft.Loops.front().Plane ? 1 : 0 );
    pForm->addRow( QObject::tr( "Reconstruction" ), pBasis );
    auto pDiagram = new QVBoxLayout;
    pEditor->addLayout( pDiagram, 1 );
    auto pProjection = new QComboBox;
    pProjection->addItems( { QObject::tr( "Top (X/Y)" ), QObject::tr( "Front (Y/Z)" ), QObject::tr( "Side (X/Z)" ) } );
    pDiagram->addWidget( pProjection );
    auto pView = new CRepairView( Original, *pVertices, *pPoints );
    pDiagram->addWidget( pView, 1 );
    auto pGuide = new QLabel( QObject::tr( "Red shows the starting samples. Drag the orange points on the current face. Green dashes show the proposed solid." ) );
    pGuide->setWordWrap( true );
    pDiagram->addWidget( pGuide );
    QObject::connect( pProjection, &QComboBox::currentIndexChanged, pView, &CRepairView::SetProjection );
    auto pResult = new QLabel;
    pResult->setTextFormat( Qt::PlainText );
    pResult->setWordWrap( true );
    pResult->setMinimumHeight( pResult->fontMetrics().lineSpacing() * 4 );
    pResult->setObjectName( "RepairSummary" );
    pResult->setText( QObject::tr( "Choose which samples define the replacement. Other samples remain in the archived source." ) );
    pLayout->addWidget( pResult );
    auto pButtons = new QDialogButtonBox( QDialogButtonBox::Cancel );
    auto pDelete = pButtons->addButton( QObject::tr( "Delete Brush..." ), QDialogButtonBox::DestructiveRole );
    pDelete->setObjectName( "DeleteRetainedBrush" );
    auto pPreview = pButtons->addButton( QObject::tr( "Preview Repair" ), QDialogButtonBox::ActionRole );
    auto pKeep = pButtons->addButton( QObject::tr( "Keep Draft" ), QDialogButtonBox::ActionRole );
    auto pApply = pButtons->addButton( QObject::tr( "Apply Repair" ), QDialogButtonBox::ActionRole );
    pPreview->setObjectName( "PreviewRepair" );
    pApply->setObjectName( "ApplyRepair" );
    pKeep->setObjectName( "KeepDraft" );
    pApply->setEnabled( false );
    pLayout->addWidget( pButtons );
    QObject::connect( pButtons, &QDialogButtonBox::rejected, &Dialog, &QDialog::reject );
    std::size_t iFace = 0;
    std::optional<EditResult> Change;

    QObject::connect( pDelete, &QPushButton::clicked, &Dialog, [&]
                      {
                          const auto *pOwner = Item.Location.Owner ? Document.FindEntity( *Item.Location.Owner ) : nullptr;
                          const bool bLast = pOwner && pOwner->Solids.empty() && pOwner->RetainedBrushes.size() == 1;
                          const auto strPrompt = bLast ? QObject::tr( "Delete this brush and its otherwise empty brush entity? Undo restores both." )
                                                       : QObject::tr( "Delete this source brush? Undo restores the original record." );

                          if ( QMessageBox::question( &Dialog, QObject::tr( "Delete Brush" ), strPrompt, QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel ) == QMessageBox::Yes && Document.Version() == Version )
                          {
                              Change = RemoveRetainedMapBrushes( Document, { &Item.Location, 1 } );

                              if ( Change )
                                  Dialog.accept();
                          }
                      } );

    const auto fnRead = [&]() -> bool
    {
        if ( iFace >= Draft.Faces.size() )
            return true;

        auto Face = Draft.Faces[iFace];
        auto Loop = Draft.Loops[iFace];
        auto &Texture = Face.Texture;
        std::vector<Vec3> Triangle;
        Plane_t Plane;
        const bool bStored = !pPlane->text().trimmed().isEmpty();

        if ( !ReadPoints( pVertices->toPlainText(), Loop.Vertices ) || !ReadPoints( pPoints->toPlainText(), Triangle ) || Triangle.size() != 3 ||
             ( bStored && !ReadNumbers( pPlane->text(), Plane.vecNormal.dblX, Plane.vecNormal.dblY, Plane.vecNormal.dblZ, Plane.dblDistance ) ) ||
             !ReadNumbers( pU->text(), Texture.vecUAxis.dblX, Texture.vecUAxis.dblY, Texture.vecUAxis.dblZ, Texture.vecOffset.dblX, Texture.vecScale.dblX ) ||
             !ReadNumbers( pV->text(), Texture.vecVAxis.dblX, Texture.vecVAxis.dblY, Texture.vecVAxis.dblZ, Texture.vecOffset.dblY, Texture.vecScale.dblY ) ||
             !ReadNumbers( pRotation->text(), Texture.dblRotation ) )
        {
            pResult->setText( QObject::tr( "Enter finite coordinates as X Y Z triples. Use three plane points, four plane values or blank, and five values per texture axis." ) );

            return false;
        }

        std::ranges::copy( Triangle, Face.Points.begin() );
        Loop.Plane = bStored ? std::optional{ Plane } : std::nullopt;

        if ( pTexture->isModified() )
            Texture.strName = pTexture->text().toStdString();

        Draft.Faces[iFace] = std::move( Face );
        Draft.Loops[iFace] = std::move( Loop );

        return true;
    };
    const auto fnPopulate = [&]
    {
        const QSignalBlocker Blocker( pFace );
        pFace->clear();

        for ( std::size_t i = 0; i < Draft.Faces.size(); ++i )
            pFace->addItem( QObject::tr( "Face %1" ).arg( i + 1 ) );

        pFace->setCurrentIndex( int( iFace ) );
        const bool bFace = iFace < Draft.Faces.size();

        for ( auto *pField : { pPlane, pTexture, pU, pV, pRotation } )
            pField->setEnabled( bFace && !Draft.bOpaque );

        pVertices->setReadOnly( !bFace || Draft.bOpaque );
        pPoints->setReadOnly( !bFace || Draft.bOpaque );
        pReverse->setEnabled( bFace && !Draft.bOpaque );
        pRemove->setEnabled( Draft.Faces.size() > 1 && !Draft.bOpaque );
        pAdd->setEnabled( Draft.Faces.size() < CBrush::MAX_FACES && !Draft.bOpaque );
        pKeep->setEnabled( !Draft.bOpaque );
        pPreview->setEnabled( bFace && !Draft.bOpaque );
        pApply->setEnabled( false );

        if ( !bFace )
            return;

        const auto &Face = Draft.Faces[iFace];
        const auto &Loop = Draft.Loops[iFace];
        const auto &Texture = Face.Texture;
        pVertices->setPlainText( Points( Loop.Vertices ) );
        pPoints->setPlainText( Points( Face.Points ) );
        pPlane->setText( Loop.Plane ? Coordinates( Loop.Plane->vecNormal ) + " " + Number( Loop.Plane->dblDistance ) : QString{} );
        pTexture->setText( QString::fromStdString( Texture.strName ) );
        pU->setText( Coordinates( Texture.vecUAxis ) + " " + Number( Texture.vecOffset.dblX ) + " " + Number( Texture.vecScale.dblX ) );
        pV->setText( Coordinates( Texture.vecVAxis ) + " " + Number( Texture.vecOffset.dblY ) + " " + Number( Texture.vecScale.dblY ) );
        pRotation->setText( Number( Texture.dblRotation ) );
    };
    const auto fnDirty = [&]
    {
        pView->SetPreview( nullptr );
        pApply->setEnabled( false );
        pResult->setText( QObject::tr( "Preview the selected reconstruction to validate these samples." ) );
    };
    const auto fnPreview = [&]
    {
        pApply->setEnabled( false );

        if ( !fnRead() )
            return false;

        const auto Result = PreviewRetainedBrush( Draft, RepairBasis( pBasis->currentIndex() ) );
        const auto *pSolid = std::get_if<MapSolid_t>( &Result );

        if ( pSolid )
        {
            pView->SetPreview( &std::get<CBrush>( pSolid->Geometry ) );
            pResult->setText( Summary( Original, std::get<CBrush>( pSolid->Geometry ) ) );
            pApply->setEnabled( true );
        }
        else
            pResult->setText( QString::fromStdString( std::get<MapFileError_t>( Result ).strMessage ) );

        return true;
    };
    const auto fnCommit = [&]( bool bApply )
    {
        if ( Document.Version() != Version || !fnPreview() || ( bApply && !pApply->isEnabled() ) )
            return;

        if ( !bApply )
            Draft.strProblem = pApply->isEnabled() ? "Draft is valid for the selected reconstruction. Preview and apply to finish." : pResult->text().toStdString();

        Change = EditRetainedMapBrush( Document, Item.Location, Draft, bApply ? std::optional{ RepairBasis( pBasis->currentIndex() ) } : std::nullopt );

        if ( Change )
            Dialog.accept();
        else
            pResult->setText( QObject::tr( "Could not apply the transaction. Recheck the brush and retry." ) );
    };

    fnPopulate();
    QObject::connect( pFace, &QComboBox::currentIndexChanged, &Dialog, [&]( int iIndex )
                      {
                          if ( !fnRead() )
                          {
                              const QSignalBlocker Blocker( pFace );
                              pFace->setCurrentIndex( int( iFace ) );

                              return;
                          }

                          iFace = std::size_t( iIndex );
                          fnPopulate();
                      } );
    QObject::connect( pAdd, &QPushButton::clicked, &Dialog, [&]
                      {
                          if ( !fnRead() )
                              return;

                          iFace = Draft.Faces.size();
                          Draft.Faces.emplace_back();
                          Draft.Loops.emplace_back();
                          fnPopulate();
                      } );
    QObject::connect( pRemove, &QPushButton::clicked, &Dialog, [&]
                      {
                          if ( QMessageBox::question( &Dialog, QObject::tr( "Remove Face" ), QObject::tr( "Remove this face from the draft? The archive retains the original." ), QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel ) != QMessageBox::Yes )
                              return;

                          Draft.Faces.erase( Draft.Faces.begin() + iFace );
                          Draft.Loops.erase( Draft.Loops.begin() + iFace );
                          iFace = std::min( iFace, Draft.Faces.size() - 1 );
                          fnPopulate();
                      } );
    QObject::connect( pReverse, &QPushButton::clicked, &Dialog, [&]
                      {
                          if ( !fnRead() )
                              return;

                          auto &Loop = Draft.Loops[iFace];
                          std::ranges::reverse( Loop.Vertices );
                          std::ranges::reverse( Loop.TextureCoordinates );
                          std::swap( Draft.Faces[iFace].Points[1], Draft.Faces[iFace].Points[2] );

                          if ( Loop.Plane )
                              Loop.Plane = Plane_t{ Loop.Plane->vecNormal * -1, -Loop.Plane->dblDistance };

                          fnPopulate();
                      } );

    for ( auto *pField : { pPlane, pTexture, pU, pV, pRotation } )
        QObject::connect( pField, &QLineEdit::textChanged, &Dialog, fnDirty );

    QObject::connect( pBasis, &QComboBox::currentIndexChanged, &Dialog, fnDirty );
    QObject::connect( pPoints, &QPlainTextEdit::textChanged, &Dialog, fnDirty );
    QObject::connect( pVertices, &QPlainTextEdit::textChanged, &Dialog, fnDirty );
    QObject::connect( pPreview, &QPushButton::clicked, &Dialog, fnPreview );
    QObject::connect( pApply, &QPushButton::clicked, &Dialog, [&]
                      {
                          fnCommit( true );
                      } );
    QObject::connect( pKeep, &QPushButton::clicked, &Dialog, [&]
                      {
                          fnCommit( false );
                      } );
    Dialog.resize( 870, 665 );
    Dialog.exec();

    return Change;
}

}
