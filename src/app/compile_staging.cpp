#include "pack_directory.h"
#include "compile_staging.h"
#include "map_window.h"
#include "io/map_document.h"
#include "io/cordon.h"
#include "texture_catalog.h"
#include "entity_editing.h"
#include "entity_links.h"
#include "platform/resource_file.h"

#include <QDir>
#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QSaveFile>

#include <algorithm>
#include <cmath>

namespace claw
{

MapReadResult CompileMapSnapshot( const OpenMap_t &Map, bool bVisibleOnly, bool bIncludeBrushSources )
{
    if ( NeedsRecoveryCopy( Map.Document.Metadata() ) )
        return MapFileError_t{ "Unresolved source records prevent compiling or exporting. Use Check for Problems and File > Save Recovery Copy." };

    auto Snapshot = SnapshotMap( Map.Document, bVisibleOnly ? &Map.Hidden : nullptr, bIncludeBrushSources,
                                 bVisibleOnly ? &Map.HiddenPoints : nullptr );

    if ( !Map.Annotations.bPathsVisible && Snapshot.RMF )
        Snapshot.RMF->Paths.clear();

    if ( Map.Annotations.bCordonEnabled && Map.Annotations.Cordon )
        return CordonMap( std::move( Snapshot ), *Map.Annotations.Cordon, 16, Map.Annotations.strCordonMaterial.toStdString() );

    return Snapshot;
}

QStringList BuildPointfiles( const QString &strBase )
{
    QStringList Paths;

    for ( const auto *pszSuffix : { ".lin", ".pts" } )
    {
        const QFileInfo File( strBase + pszSuffix );

        if ( File.isFile() && File.size() > 0 )
            Paths.append( File.absoluteFilePath() );
    }

    return Paths;
}

namespace
{

bool AnySolid( const std::vector<MapObject_t> &Objects, const auto &fnMatch )
{
    for ( const auto &Object : Objects )
    {
        if ( const auto *pSolid = std::get_if<MapSolid_t>( &Object.Data ) )
        {
            if ( fnMatch( *pSolid ) )
                return true;
        }
        else if ( const auto *pGroup = std::get_if<MapGroup_t>( &Object.Data ) )
        {
            if ( AnySolid( pGroup->Objects, fnMatch ) )
                return true;
        }
        else if ( const auto *pEntity = std::get_if<MapEntity_t>( &Object.Data ) )
        {
            if ( std::ranges::any_of( pEntity->Solids, fnMatch ) )
                return true;
        }
    }

    return false;
}

bool UsesSolidHint( const MapSolid_t &Solid )
{
    const auto *pBrush = std::get_if<CBrush>( &Solid.Geometry );

    return pBrush && std::ranges::any_of( pBrush->Faces(), []( const BrushFace_t &Face )
                                          {
                                              return QLatin1StringView( Face.Texture.strName.data(), qsizetype( Face.Texture.strName.size() ) )
                                                         .compare( QLatin1StringView( "SOLIDHINT" ), Qt::CaseInsensitive ) == 0;
                                          } );
}

QString CheckDuplicateWAD( const QDir &Staging, const QString &strFirstSource, const QString &strOtherSource )
{
    QFile First( Staging.filePath( QFileInfo( strFirstSource ).fileName() ) );

    if ( IsArchiveResource( strOtherSource ) )
    {
        const auto Bytes = ReadAssetBytes( strOtherSource, 256 * 1024 * 1024 );

        if ( !Bytes.isEmpty() && First.open( QIODevice::ReadOnly ) && First.size() == Bytes.size() && First.read( Bytes.size() ) == Bytes )
            return {};

        return QStringLiteral( "Conflicting or unreadable WADs with the same filename. %1 and %2" ).arg( strFirstSource, strOtherSource );
    }

    QFile Other( strOtherSource );

    if ( First.open( QIODevice::ReadOnly ) && OpenResourceForReading( Other ) )
    {
        constexpr qint64 CHUNK_SIZE = 64 * 1024;

        for ( ;; )
        {
            const auto FirstBytes = First.read( CHUNK_SIZE );
            const auto OtherBytes = Other.read( CHUNK_SIZE );

            if ( First.error() != QFileDevice::NoError || Other.error() != QFileDevice::NoError )
                break;

            if ( FirstBytes != OtherBytes )
                return QStringLiteral( "Two different WADs have the same filename:\n%1\n%2\n"
                                       "Remove one from the map or configuration, or give them distinct filenames "
                                       "and update their references." )
                    .arg( strFirstSource, strOtherSource );

            if ( FirstBytes.isEmpty() )
                return {};
        }
    }

    return QStringLiteral( "Could not compare WADs with the same filename:\n%1\n%2\n"
                           "Check that both archives are readable and run the build again." )
        .arg( strFirstSource, strOtherSource );
}

}

QString CompilerPrecisionWarning( const MapFile_t &Snapshot )
{
    // Peter: Short edges can disappear when the compiler snaps planes.
    // Report the first example. The exact limit varies by tool and angle.
    constexpr double SHORT_EDGE = 1.0 / 32;
    QString strWarning;
    const auto fnCheck = [&]( const MapSolid_t &Solid )
    {
        const auto *pBrush = std::get_if<CBrush>( &Solid.Geometry );

        if ( !pBrush )
            return false;

        const auto &Points = pBrush->Vertices();

        for ( const auto &Face : pBrush->Faces() )
        {
            if ( Face.Winding.empty() )
                continue;

            auto iPrevious = Face.Winding.back();

            for ( auto iVertex : Face.Winding )
            {
                const auto vecStart = Points[iPrevious];
                const auto vecEdge = Points[iVertex] - vecStart;
                const double dblSquared = Dot( vecEdge, vecEdge );

                if ( dblSquared <= SHORT_EDGE * SHORT_EDGE )
                {
                    strWarning = QStringLiteral( "Warning: %1-unit edge near (%2, %3, %4). The compiler may reject this brush or lose a thin wall. "
                                                 "Inspect the cut and check the compiled opening and collision." )
                                     .arg( std::sqrt( dblSquared ) )
                                     .arg( vecStart.dblX )
                                     .arg( vecStart.dblY )
                                     .arg( vecStart.dblZ );

                    return true;
                }

                iPrevious = iVertex;
            }
        }

        return false;
    };

    AnySolid( Snapshot.Objects, fnCheck );

    return strWarning;
}

QString CompilerSolidHintWAD( const QString &strCSG, const CTextureCatalog &Catalog )
{
    if ( strCSG.isEmpty() || Catalog.Find( "SOLIDHINT" ) )
        return {};

    const auto Directory = QFileInfo( strCSG ).absoluteDir();

    for ( const auto *pszName : { "sdhlt.wad", "zhlt.wad" } )
    {
        const QFileInfo Archive( Directory.filePath( pszName ) );

        if ( Archive.isFile() )
            return Archive.absoluteFilePath();
    }

    return {};
}

QStringList CompileWADPaths( const MapFile_t &Snapshot, QStringList Archives, const QString &strSolidHintWAD )
{
    if ( !strSolidHintWAD.isEmpty() && !Archives.contains( strSolidHintWAD ) && AnySolid( Snapshot.Objects, UsesSolidHint ) )
        Archives.append( strSolidHintWAD );

    return Archives;
}

bool StagedWadsMatch( const QStringList &Archives, const QDir &Staging, const QMap<QString, QByteArray> &Digests )
{
    QMap<QString, QByteArray> Checked;

    for ( const auto &strSource : Archives )
    {
        const auto strName = QFileInfo( strSource ).fileName();
        const auto strKey = strName.toCaseFolded();

        if ( !Checked.contains( strKey ) )
        {
            QFile Staged( Staging.filePath( strName ) );
            QCryptographicHash Hash( QCryptographicHash::Sha256 );

            if ( !Staged.open( QIODevice::ReadOnly ) || !Hash.addData( &Staged ) )
                return false;

            Checked.insert( strKey, Hash.result() );
        }

        if ( Checked.value( strKey ) != Digests.value( strSource ) )
            return false;
    }

    return true;
}

QString StageCompileWads( MapFile_t &Snapshot, const QDir &Staging, const QStringList &Archives,
                          const QMap<QString, QByteArray> *pDigests, QMap<QString, QByteArray> *pCopied )
{
    if ( Archives.isEmpty() )
        return {};

    QStringList Names;
    QHash<QString, QString> FirstSources;

    for ( const auto &strSource : Archives )
    {
        const auto strFilename = QFileInfo( strSource ).fileName();

        if ( !strFilename.endsWith( ".wad", Qt::CaseInsensitive ) )
            return QStringLiteral( "The mounted archive needs a .wad filename for compilation:\n%1\n"
                                   "Rename the archive and update its map or configuration reference." )
                .arg( strSource );

        if ( std::ranges::any_of( strFilename, []( QChar Ch )
                                  {
                                      return Ch == ';' || Ch == '"' || Ch == '\\' || Ch == ':' || Ch.category() == QChar::Other_Control;
                                  } ) )
            return QStringLiteral( "The WAD filename cannot be used in the map's WAD list:\n%1\n"
                                   "Rename the archive and update its map or configuration reference." )
                .arg( strSource );

        const auto strKey = strFilename.toCaseFolded();
        const auto First = FirstSources.constFind( strKey );

        if ( First != FirstSources.constEnd() )
        {
            if ( const auto strError = CheckDuplicateWAD( Staging, First.value(), strSource ); !strError.isEmpty() )
                return strError;

            if ( pCopied )
                pCopied->insert( strSource, pCopied->value( First.value() ) );

            continue;
        }

        QByteArray Digest;

        if ( IsArchiveResource( strSource ) )
        {
            const auto Bytes = ReadAssetBytes( strSource, 256 * 1024 * 1024 );
            QFile Output( Staging.filePath( strFilename ) );

            if ( Bytes.isEmpty() || !Output.open( QIODevice::WriteOnly | QIODevice::NewOnly ) || Output.write( Bytes ) != Bytes.size() || !Output.flush() )
                return QStringLiteral( "Cannot stage the packed WAD %1." ).arg( strSource );

            if ( pCopied )
                Digest = QCryptographicHash::hash( Bytes, QCryptographicHash::Sha256 );
        }
        else if ( !CopyResourceFile( strSource, Staging.filePath( strFilename ), pCopied ? &Digest : nullptr ) )
            return QStringLiteral( "Could not stage %1 in the build directory." ).arg( strSource );

        if ( pCopied )
            pCopied->insert( strSource, Digest );

        Names.push_back( strFilename );
        FirstSources.insert( strKey, strSource );
    }

    if ( pDigests && !StagedWadsMatch( Archives, Staging, *pDigests ) )
        return QStringLiteral( "A mounted WAD changed while staging the bake." );

    for ( const auto &[strKey, strValue] : Snapshot.WorldProperties )
    {
        if ( QString::fromStdString( strKey ).compare( "wad", Qt::CaseInsensitive ) != 0 )
            continue;

        for ( auto strReference : QString::fromStdString( strValue ).split( ';', Qt::SkipEmptyParts ) )
        {
            strReference = strReference.trimmed();
            const auto strLeaf = QFileInfo( QString( strReference ).replace( '\\', '/' ) ).fileName();

            if ( !FirstSources.contains( strLeaf.toCaseFolded() ) && !strReference.isEmpty() )
                Names.push_back( strReference );
        }
    }

    std::erase_if( Snapshot.WorldProperties, []( const auto &Item )
                   {
                       return QString::fromStdString( Item.first ).compare( "wad", Qt::CaseInsensitive ) == 0;
                   } );

    Snapshot.WorldProperties.emplace_back( "wad", Names.join( ';' ).toStdString() );

    return {};
}

static void PrepareCompilerOrigins( std::vector<MapObject_t> &Objects )
{
    for ( auto &Object : Objects )
    {
        if ( auto pGroup = std::get_if<MapGroup_t>( &Object.Data ) )
            PrepareCompilerOrigins( pGroup->Objects );

        auto pEntity = std::get_if<MapEntity_t>( &Object.Data );

        if ( !pEntity || pEntity->IsPoint() || !pEntity->RMFOrigin || !EntityProperty( *pEntity, "origin" ).empty() )
            continue;

        const auto Frame = BrushEntityFrame( *pEntity );

        if ( Frame && Frame->OriginSource == BrushOriginSource::Brush )
            pEntity->RMFOrigin.reset();
    }
}

QString WriteStagedMap( const QString &strPath, MapFile_t &Snapshot, const QString &strCSG )
{
    PrepareCompilerOrigins( Snapshot.Objects );
    const bool bValveCSG = QFileInfo( strCSG ).completeBaseName().compare( "qcsg", Qt::CaseInsensitive ) == 0;
    const auto ResultValue = WriteMap( Snapshot, bValveCSG ? MapTextPurpose::ValveCSG : MapTextPurpose::Compiler );

    if ( const auto *pFailure = std::get_if<MapFileError_t>( &ResultValue ) )
        return QString::fromStdString( pFailure->strMessage );

    const auto &strBytes = std::get<std::string>( ResultValue );
    const auto nLength = static_cast<qint64>( strBytes.size() );
    QSaveFile File( strPath );

    if ( !File.open( QIODevice::WriteOnly ) || File.write( strBytes.data(), nLength ) != nLength || !File.commit() )
        return File.errorString();

    return {};
}

bool StageTextureLights( const QStringList &Paths, const QString &strDestination, const QMap<QString, QByteArray> *pDigests,
                         QMap<QString, QByteArray> *pObserved )
{
    QSaveFile Merged( strDestination );

    if ( !Merged.open( QIODevice::WriteOnly ) )
        return false;

    for ( const auto &strPath : Paths )
    {
        if ( !QFileInfo( strPath ).isFile() )
        {
            if ( pDigests && !pDigests->value( strPath ).isEmpty() )
                return false;

            if ( pObserved )
                pObserved->insert( strPath, {} );

            continue;
        }

        QFile Input( strPath );

        if ( !OpenResourceForReading( Input ) || Input.size() > 4 * 1024 * 1024 )
            return false;

        const auto BytesValue = Input.readAll();

        if ( pDigests || pObserved )
        {
            const auto Hash = QCryptographicHash::hash( BytesValue, QCryptographicHash::Sha256 );

            if ( pDigests && Hash != pDigests->value( strPath ) )
                return false;

            if ( pObserved )
                pObserved->insert( strPath, Hash );
        }

        if ( Input.error() != QFileDevice::NoError || Merged.write( BytesValue ) != BytesValue.size() || Merged.write( "\n" ) != 1 )
            return false;
    }

    return Merged.commit();
}

}
