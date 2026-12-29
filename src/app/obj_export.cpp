#include "main_window.h"

#include "io/map_document.h"
#include "map_window.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QLabel>
#include <QMessageBox>
#include <QRegularExpression>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QTextStream>
#include <QUrl>

namespace claw
{

namespace
{

enum class ExportScope
{
    All,
    Visible,
    Selected
};

struct ObjMaterial_t
{
    QString strName;
    QSize Size;
};

// Peter: Each brush shares positions across faces. UVs and normals belong to
// individual faces, so a corner can have several UVs without splitting the mesh.
QString WriteObj( const OpenMap_t &Map, const QString &strPath, ExportScope Scope, bool bImages, int &nMissing )
{
    const QFileInfo Target( strPath );
    const auto Destination = Target.absoluteDir();
    QTemporaryDir Stage( Destination.filePath( ".claw-XXXXXX" ) );

    if ( !Stage.isValid() )
        return Stage.errorString();

    auto strBase = Target.completeBaseName();
    strBase.replace( QRegularExpression( "[^A-Za-z0-9._-]" ), "_" );
    const auto strLibrary = strBase + ".mtl";
    QFile Geometry( Stage.filePath( Target.fileName() ) );
    QFile Library( Stage.filePath( strLibrary ) );

    if ( !Geometry.open( QIODevice::WriteOnly ) || !Library.open( QIODevice::WriteOnly ) )
        return "Cannot create temporary OBJ and MTL files.";

    QTextStream Obj( &Geometry );
    QTextStream Mtl( &Library );
    Obj.setRealNumberPrecision( 17 );
    Obj << "mtllib " << strLibrary << "\n";
    QMap<QString, ObjMaterial_t> Materials;
    QStringList Files;
    qint64 iVertex = 1;
    qint64 iUV = 1;
    qint64 iNormal = 1;

    for ( const auto &[ID, Brush] : Map.Document.Brushes() )
    {
        if ( ( Scope == ExportScope::Selected && !Map.Editing.GetSelection().contains( ID ) ) ||
             ( Scope == ExportScope::Visible && Map.Hidden.contains( ID ) ) )
            continue;

        Obj << "o brush_" << ID.nNumber << "\n";

        for ( auto Point : Brush.Vertices() )
            Obj << "v " << Point.dblX << ' ' << Point.dblY << ' ' << Point.dblZ << "\n";

        for ( const auto &Face : Brush.Faces() )
        {
            const auto &Texture = Face.Texture;
            const auto strTexture = QString::fromStdString( Texture.strName );
            auto &Material = Materials[strTexture];

            if ( Material.strName.isEmpty() )
            {
                const auto pTexture = Map.TextureCatalog.Find( strTexture );
                const bool bAvailable = pTexture && !pTexture->Image.isNull();

                // Peter: Escape separators and comment markers. Never turn a map's
                // material name into an output path.
                Material.strName = QString::fromLatin1( QUrl::toPercentEncoding( strTexture, "!+{}~$@" ) );

                if ( Material.strName.isEmpty() )
                    Material.strName = "%00";

                Mtl << "newmtl " << Material.strName << "\nKd 1 1 1\n";

                if ( bAvailable )
                {
                    Material.Size = pTexture->Image.size();

                    if ( bImages )
                    {
                        const auto strFile = strBase + "_tex" + QString::number( Materials.size() ) + ".png";

                        if ( !pTexture->Image.save( Stage.filePath( strFile ) ) )
                            return "Could not write " + strFile;

                        Files.push_back( strFile );
                        Mtl << "map_Kd " << strFile << "\n";
                    }
                }
                else
                {
                    ++nMissing;
                    Material.Size = { 64, 64 };
                    Mtl << "# Texture unavailable. UV reference size 64 x 64.\n";
                }
            }

            Obj << "usemtl " << Material.strName << "\n";
            const auto Normal = Face.Plane.vecNormal;
            Obj << "vn " << Normal.dblX << ' ' << Normal.dblY << ' ' << Normal.dblZ << "\n";

            for ( auto i : Face.Winding )
            {
                const auto UV = Texture.Texels( Brush.Vertices()[i] );
                Obj << "vt " << UV.dblX / Material.Size.width() << ' ' << 1.0 - UV.dblY / Material.Size.height() << "\n";
            }

            Obj << 'f';

            for ( auto i : Face.Winding )
                Obj << ' ' << iVertex + qint64( i ) << '/' << iUV++ << '/' << iNormal;

            Obj << "\n";
            ++iNormal;
        }

        iVertex += qint64( Brush.Vertices().size() );
    }

    if ( iNormal == 1 )
        return "There are no editable brush faces in this scope.";

    Obj.flush();
    Mtl.flush();

    if ( Obj.status() != QTextStream::Ok || Mtl.status() != QTextStream::Ok || !Geometry.flush() || !Library.flush() )
        return "Cannot finish writing the OBJ and MTL files. Check the available disk space.";

    Geometry.close();
    Library.close();
    Files << strLibrary << Target.fileName();

    // Peter: Publish the geometry last. QFile::rename refuses an existing
    // destination, including a sibling MTL or image from another export.
    QStringList Written;

    for ( const auto &strName : Files )
    {
        const auto strOutput = Destination.filePath( strName );

        if ( !QFile::rename( Stage.filePath( strName ), strOutput ) )
        {
            for ( const auto &strNew : Written )
                QFile::remove( strNew );

            return "Cannot create " + strName + ". Choose a new name and check folder permissions.";
        }

        Written.push_back( strOutput );
    }

    return {};
}

}

void CMainWindow::ExportObjFile( std::shared_ptr<OpenMap_t> pMap, const QString &strSuggestion )
{
    if ( !CanExportGeometry( pMap ) )
        return;

    QDialog Options( this );
    Options.setWindowTitle( tr( "Export OBJ" ) );
    auto pLayout = new QFormLayout( &Options );
    auto pScope = new QComboBox;
    pScope->addItems( { tr( "Entire map" ), tr( "Visible objects" ), tr( "Selected objects" ) } );
    pScope->setCurrentIndex( pMap->Editing.GetSelection().empty() ? 0 : 2 );
    pLayout->addRow( tr( "Brush geometry" ), pScope );
    auto pImages = new QCheckBox( tr( "Export available textures as PNG" ) );
    pLayout->addRow( pImages );
    pLayout->addRow( new QLabel( tr( "Missing textures use a 64 x 64 UV reference.\nChoose a new filename for the OBJ and MTL pair." ) ) );
    auto pButtons = new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel );
    connect( pButtons, &QDialogButtonBox::accepted, &Options, &QDialog::accept );
    connect( pButtons, &QDialogButtonBox::rejected, &Options, &QDialog::reject );
    pLayout->addRow( pButtons );

    if ( Options.exec() != QDialog::Accepted )
        return;

    const auto Scope = static_cast<ExportScope>( pScope->currentIndex() );

    if ( Scope != ExportScope::Selected && !RetainedMapBrushes( pMap->Document.Metadata() ).empty() )
    {
        QMessageBox::warning( this, tr( "Export OBJ" ), tr( "This map includes unresolved source brushes without a mesh. Select editable brushes to export." ) );

        return;
    }

    auto strPath = QFileDialog::getSaveFileName( this, tr( "Export OBJ" ), strSuggestion, "Wavefront (*.obj *.OBJ)", nullptr, QFileDialog::DontConfirmOverwrite );

    if ( strPath.isEmpty() )
        return;

    if ( QFileInfo( strPath ).suffix().isEmpty() )
        strPath += ".obj";

    int nMissing{};
    const auto strError = strPath.endsWith( ".obj", Qt::CaseInsensitive ) ? WriteObj( *pMap, strPath, Scope, pImages->isChecked(), nMissing ) : tr( "Use the .obj extension." );

    if ( !strError.isEmpty() )
        QMessageBox::warning( this, tr( "Export OBJ" ), strError );
    else
        statusBar()->showMessage( tr( "Exported %1. Missing textures using 64 x 64 UVs: %2" ).arg( QFileInfo( strPath ).fileName() ).arg( nMissing ), 8000 );
}

}
