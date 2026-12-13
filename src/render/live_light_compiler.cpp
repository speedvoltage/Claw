#include "live_light_compiler.h"
#include "../app/compile_staging.h"
#include "../app/build_runner.h"
#include "entity_editing.h"
#include "entity_links.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QEventLoop>
#include <QRegularExpression>
#include <QTimer>
#include <QSaveFile>
#include <QTemporaryDir>
#include <QtEndian>

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>

namespace pble
{
    namespace
    {
        bool RunTool( const QString &strProgram, QStringList Arguments, const QDir &Directory, const std::atomic_bool &Canceled,
                      QString strLog = {}, bool *pCrashed = nullptr, QString *pDiagnostic = nullptr )
        {
            if ( Canceled.load() )
                return false;

            const auto strName = QFileInfo( strProgram ).fileName();

            if ( !QFileInfo( strProgram ).isExecutable() )
            {
                if ( pDiagnostic )
                    *pDiagnostic = QStringLiteral( "Compiler unavailable: %1" ).arg( strProgram );

                return false;
            }

            Arguments.append( "preview" );

            BuildProgram_t Command{ strProgram, Arguments, Directory.absolutePath() };
            Command.Window = BuildWindowMode::Hidden;

            BuildPlan_t Plan;
            Plan.strWorkingDirectory = Directory.absolutePath();
            Plan.Steps.append( { strName, true, Command } );
            Plan.bBackgroundBake = true;
            BuildRunner Runner;
            QEventLoop Loop;
            QTimer CancelPoll;
            CancelPoll.setInterval( 16 );
            std::optional<BuildResult> ResultValue;
            QObject::connect( &CancelPoll, &QTimer::timeout, &Runner, [&]
                              {
                                  if ( Canceled )
                                      Runner.Cancel();
                              } );

            QObject::connect( &Runner, &BuildRunner::finished, &Loop, [&]( const BuildResult &Value )
                              {
                                  ResultValue = Value;
                                  Loop.quit();
                              } );

            if ( !Runner.Start( std::move( Plan ) ) )
            {
                if ( pDiagnostic )
                    *pDiagnostic = QStringLiteral( "Could not start %1" ).arg( strName );

                return false;
            }

            CancelPoll.start();

            if ( !ResultValue )
                Loop.exec();

            if ( pCrashed )
                *pCrashed = ResultValue && ResultValue->bProcessCrashed;

            const bool bSuccess = ResultValue && ResultValue->Status == BuildStatus::Succeeded;

            if ( !bSuccess && !Canceled )
            {
                const auto strTranscript = Runner.Transcript().right( 16384 );

                if ( !strLog.isEmpty() )
                {
                    QFile Output( strLog );

                    if ( Output.open( QIODevice::WriteOnly ) )
                        Output.write( strTranscript.toUtf8() );
                }

                if ( pDiagnostic )
                {
                    QString strDetail;
                    bool bAfterBanner = false;

                    for ( const auto &strLine : strTranscript.split( '\n', Qt::SkipEmptyParts ) )
                    {
                        auto strMessage = strLine.simplified();
                        strMessage.remove( '*' );
                        strMessage = strMessage.trimmed();

                        if ( strMessage.isEmpty() )
                            continue;

                        if ( strMessage.compare( "error", Qt::CaseInsensitive ) == 0 || strMessage.compare( "fatal error", Qt::CaseInsensitive ) == 0 )
                        {
                            bAfterBanner = true;

                            continue;
                        }

                        if ( bAfterBanner || strMessage.contains( "error", Qt::CaseInsensitive ) || strMessage.contains( "fatal", Qt::CaseInsensitive ) )
                        {
                            strDetail = strMessage.left( 240 );

                            break;
                        }
                    }

                    if ( strDetail.isEmpty() && ResultValue )
                        strDetail = ResultValue->strMessage;

                    static const QRegularExpression MissingTexture( QStringLiteral( R"(\btexture\s+(\S+)\s+not found\b)" ),
                                                                    QRegularExpression::CaseInsensitiveOption );
                    const auto Missing = MissingTexture.match( strDetail );
                    *pDiagnostic = Missing.hasMatch()
                                       ? QObject::tr( "Missing texture %1\nAdd the WAD containing %1 in Texture Library → WADs → Add WAD.\n%2 - %3" )
                                             .arg( Missing.captured( 1 ), strName, strDetail )
                                       : strName + " - " + strDetail;
                }
            }

            return bSuccess;
        }

        bool EnsurePreviewVisibility( const QString &strPath, bool bReplace, QStringList &Adjustments )
        {
            QFile File( strPath );

            if ( !File.open( QIODevice::ReadWrite ) || File.size() > std::numeric_limits<qint32>::max() - 65536 )
                return false;

            constexpr int HEADER_SIZE = 4 + 15 * 8;
            auto Header = File.read( HEADER_SIZE );

            if ( Header.size() != HEADER_SIZE || qFromLittleEndian<qint32>( Header.constData() ) != 30 )
                return false;

            const auto fnOffset = [&]( int iLump )
            {
                return qFromLittleEndian<qint32>( Header.constData() + 4 + 8 * iLump );
            };

            const auto fnLength = [&]( int iLump )
            {
                return qFromLittleEndian<qint32>( Header.constData() + 8 + 8 * iLump );
            };

            const auto fnValid = [&]( int iLump )
            {
                return fnOffset( iLump ) >= HEADER_SIZE && fnLength( iLump ) > 0 && qint64( fnOffset( iLump ) ) + fnLength( iLump ) <= File.size();
            };

            constexpr int VISIBILITY = 4;
            constexpr int LEAVES = 10;
            constexpr int MODELS = 14;
            constexpr int LEAF_SIZE = 28;

            if ( !bReplace && fnLength( VISIBILITY ) != 0 )
                return fnValid( VISIBILITY );

            Adjustments << QStringLiteral( "All leaves were treated as visible because the map has no usable VIS data." );
            const int nCount = fnLength( LEAVES ) / LEAF_SIZE;

            if ( !fnValid( LEAVES ) || fnLength( LEAVES ) % LEAF_SIZE || nCount < 2 || nCount > 65536 ||
                 !fnValid( MODELS ) || fnLength( MODELS ) < 64 || !File.seek( fnOffset( MODELS ) + 52 ) )
                return false;

            const auto Field = File.read( 4 );

            if ( Field.size() != 4 )
                return false;

            const int iWorldLeaves = qFromLittleEndian<qint32>( Field.constData() );

            if ( iWorldLeaves <= 0 || iWorldLeaves >= nCount || !File.seek( fnOffset( LEAVES ) ) )
                return false;

            auto LeafData = File.read( fnLength( LEAVES ) );

            if ( LeafData.size() != fnLength( LEAVES ) )
                return false;

            for ( int iLoopIndex = 1; iLoopIndex <= iWorldLeaves; ++iLoopIndex )
                qToLittleEndian<qint32>( 0, LeafData.data() + LEAF_SIZE * iLoopIndex + 4 );

            const QByteArray AllVisible( ( iWorldLeaves + 7 ) / 8, std::bit_cast<char>( quint8{ 255 } ) );
            const auto iEnd = File.size();
            const int iPadding = int( ( 4 - iEnd % 4 ) % 4 );
            qToLittleEndian<qint32>( qint32( iEnd + iPadding ), Header.data() + 4 + 8 * VISIBILITY );
            qToLittleEndian<qint32>( qint32( AllVisible.size() ), Header.data() + 8 + 8 * VISIBILITY );

            return File.seek( iEnd ) && File.write( QByteArray( iPadding, '\0' ) ) == iPadding &&
                   File.write( AllVisible ) == AllVisible.size() && File.seek( fnOffset( LEAVES ) ) &&
                   File.write( LeafData ) == LeafData.size() && File.seek( 0 ) && File.write( Header ) == Header.size() && File.flush();
        }

        void NormalizeLights( std::vector<MapObject_t> &Objects, std::vector<Vec3> &Origins )
        {
            for ( auto &Obj : Objects )
            {
                if ( auto *pGroup = std::get_if<MapGroup_t>( &Obj.Data ) )
                    NormalizeLights( pGroup->Objects, Origins );

                auto *pEntity = std::get_if<MapEntity_t>( &Obj.Data );

                if ( !pEntity || !pEntity->IsPoint() )
                    continue;

                const auto strName = FoldedEntityName( pEntity->strClassName );

                if ( strName != "light" && strName != "light_spot" && strName != "light_environment" )
                    continue;

                if ( !EntityProperty( *pEntity, "_surface" ).empty() )
                    continue;

                const auto Position = EntityOrigin( *pEntity );

                if ( !Position )
                    continue;

                Origins.push_back( *Position );
                pEntity->RMFOrigin = Vec3{};
                std::erase_if( pEntity->Properties, []( const auto &Pair )
                               {
                                   const auto Key = FoldedEntityName( Pair.first );

                                   return Key == "origin" || Key == "_light" || Key == "_cone" || Key == "_cone2" || Key == "_fade" ||
                                          Key == "_falloff" || Key == "_diffuse_light" || Key == "_diffuse_light2" || Key == "pitch" ||
                                          Key == "angle" || Key == "angles";
                               } );
            }
        }

        QByteArray TopologyKey( MapFile_t SourceValue, std::vector<Vec3> &Origins )
        {
            NormalizeLights( SourceValue.Objects, Origins );
            auto Encoded = WriteMap( SourceValue );
            const auto *pMap = std::get_if<std::string>( &Encoded );

            if ( !pMap )
                return {};

            return QCryptographicHash::hash( QByteArrayView( pMap->data(), qsizetype( pMap->size() ) ), QCryptographicHash::Sha256 );
        }

        QByteArrayView BSPLump( QByteArrayView BSP, int iIndex )
        {
            constexpr int HEADER = 4 + 15 * 8;

            if ( BSP.size() < HEADER || qFromLittleEndian<qint32>( BSP.data() ) != 30 )
                return {};

            const auto iOff = qFromLittleEndian<qint32>( BSP.data() + 4 + iIndex * 8 );
            const auto iLen = qFromLittleEndian<qint32>( BSP.data() + 8 + iIndex * 8 );

            if ( iOff < HEADER || iLen < 0 || qint64( iOff ) + iLen > BSP.size() )
                return {};

            return BSP.sliced( iOff, iLen );
        }

        std::optional<int> LeafAt( QByteArrayView BSP, Vec3 vecPoint )
        {
            const auto Nodes = BSPLump( BSP, 5 );
            const auto Planes = BSPLump( BSP, 1 );
            const auto Model = BSPLump( BSP, 14 );
            const auto Leaves = BSPLump( BSP, 10 );

            if ( Model.size() < 64 )
                return {};

            auto iNode = qFromLittleEndian<qint32>( Model.data() + 36 );

            for ( qsizetype iDepth = 0; iNode >= 0 && iDepth <= Nodes.size() / 24; ++iDepth )
            {
                if ( iNode >= Nodes.size() / 24 )
                    return {};

                const auto *pszN = Nodes.data() + 24 * iNode;
                const auto iPlane = qFromLittleEndian<qint32>( pszN );

                if ( iPlane < 0 || iPlane >= Planes.size() / 20 )
                    return {};

                const auto *pszP = Planes.data() + 20 * iPlane;
                const auto fnRead = [&]( int iLoopIndex )
                {
                    return std::bit_cast<float>( qFromLittleEndian<quint32>( pszP + 4 * iLoopIndex ) );
                };

                const double dblSide = Dot( vecPoint, { fnRead( 0 ), fnRead( 1 ), fnRead( 2 ) } ) - fnRead( 3 );
                iNode = qFromLittleEndian<qint16>( pszN + ( dblSide > 0 ? 4 : 6 ) );
            }

            const auto iLeaf = -qint64( iNode ) - 1;

            return iLeaf >= 0 && iLeaf < Leaves.size() / 28 ? std::optional<int>{ int( iLeaf ) } : std::nullopt;
        }

        bool PrepareRADTextureAxes( const QString &strPath, QStringList &Adjustments )
        {
            QFile Input( strPath );

            if ( !Input.open( QIODevice::ReadOnly ) || Input.size() > 256 * 1024 * 1024 )
                return false;

            QByteArray Data = Input.readAll();

            if ( Data.size() != Input.size() )
                return false;

            Input.close();
            const auto Faces = BSPLump( Data, 7 );
            const auto Planes = BSPLump( Data, 1 );
            const auto Texinfo = BSPLump( Data, 6 );

            if ( Faces.isEmpty() )
                return true;

            if ( Faces.size() % 20 || Planes.size() % 20 || Texinfo.size() % 40 )
                return false;

            const auto fnVectorAt = []( const char *pszStart )
            {
                const auto fnComponent = []( const char *pszP )
                {
                    return std::bit_cast<float>( qFromLittleEndian<quint32>( pszP ) );
                };

                return Vec3{ fnComponent( pszStart ), fnComponent( pszStart + 4 ), fnComponent( pszStart + 8 ) };
            };

            const auto iFaceOffset = Faces.data() - Data.constData();
            QByteArray Amended;
            std::map<std::pair<int, int>, quint16> Replacements;

            for ( qsizetype iOffset = 0; iOffset < Faces.size(); iOffset += 20 )
            {
                const auto *pszFace = Faces.data() + iOffset;
                const auto iPlane = qFromLittleEndian<quint16>( pszFace );
                const auto iIndex = qFromLittleEndian<quint16>( pszFace + 10 );

                if ( iPlane >= Planes.size() / 20 || iIndex >= Texinfo.size() / 40 )
                    return false;

                const auto *pszRecord = Texinfo.data() + 40 * iIndex;
                const auto vecNormal = fnVectorAt( Planes.data() + 20 * iPlane );
                const auto vecU = fnVectorAt( pszRecord );
                const auto vecV = fnVectorAt( pszRecord + 16 );
                const auto vecUVNormal = Cross( vecU, vecV );

                if ( std::abs( Dot( vecNormal, vecUVNormal ) ) > 1e-8 * std::hypot( vecUVNormal.dblX, vecUVNormal.dblY, vecUVNormal.dblZ ) )
                    continue;

                if ( Amended.isEmpty() )
                    Amended = Texinfo.toByteArray();

                auto [Found, bInserted] = Replacements.try_emplace( { iPlane, iIndex } );

                if ( bInserted )
                {
                    if ( Amended.size() / 40 >= std::numeric_limits<qint16>::max() )
                        return false;

                    Found->second = quint16( Amended.size() / 40 );
                    const auto Basis = TextureProjection_t::ForNormal( vecNormal );
                    QByteArray Adjusted( pszRecord, 40 );
                    const auto fnWriteAxis = [&]( int iStart, Vec3 vecDirection, Vec3 vecOriginal )
                    {
                        const double dblScale = std::hypot( vecOriginal.dblX, vecOriginal.dblY, vecOriginal.dblZ );
                        const auto vecAxis = vecDirection * ( dblScale > 0 ? dblScale : 1 );

                        for ( auto dblComponent : { vecAxis.dblX, vecAxis.dblY, vecAxis.dblZ } )
                        {
                            qToLittleEndian( std::bit_cast<quint32>( float( dblComponent ) ), Adjusted.data() + iStart );
                            iStart += 4;
                        }
                    };

                    fnWriteAxis( 0, Basis.vecUAxis, vecU );
                    fnWriteAxis( 16, Basis.vecVAxis, vecV );
                    Amended += Adjusted;
                }

                qToLittleEndian( Found->second, Data.data() + iFaceOffset + iOffset + 10 );
            }

            if ( Amended.isEmpty() )
                return true;

            Adjustments << QStringLiteral( "Temporary lightmap axes were repaired on %1 degenerate face projections." ).arg( Replacements.size() );
            Data.append( ( 4 - Data.size() % 4 ) % 4, char( 0 ) );
            qToLittleEndian( qint32( Data.size() ), Data.data() + 4 + 8 * 6 );
            qToLittleEndian( qint32( Amended.size() ), Data.data() + 8 + 8 * 6 );
            QSaveFile Output( strPath );

            return Output.open( QIODevice::WriteOnly ) && Output.write( Data ) == Data.size() &&
                   Output.write( Amended ) == Amended.size() && Output.commit();
        }

        bool RunRAD( const LightCompiler_t &Compiler, const QStringList &Options, const QDir &Directory, const std::atomic_bool &Canceled,
                     LightCompilerCache_t *pCache, QString *pDiagnostic, QStringList &Adjustments )
        {
            const auto &strRAD = Compiler.Programs[3];

            if ( QFileInfo( strRAD ).completeBaseName().compare( "qrad", Qt::CaseInsensitive ) != 0 ||
                 Options.contains( "-chop" ) || Options.contains( "-maxchop" ) )
                return RunTool( strRAD, Options, Directory, Canceled, {}, nullptr, pDiagnostic );

            const auto fnRecordSpacing = [&]( const QStringList &Settings )
            {
                Adjustments << QStringLiteral( "Stock QRAD required coarser patch spacing (%1)." ).arg( Settings.join( ' ' ) );
            };

            if ( pCache && !pCache->RADPatchOptions.isEmpty() )
            {
                fnRecordSpacing( pCache->RADPatchOptions );

                return RunTool( strRAD, Options + pCache->RADPatchOptions, Directory, Canceled, {}, nullptr, pDiagnostic );
            }

            const auto strPath = Directory.filePath( "preview-rad.log" );
            bool bCrashed = false;

            if ( RunTool( strRAD, Options, Directory, Canceled, strPath, &bCrashed, pDiagnostic ) )
                return true;

            QFile Log( strPath );

            if ( Canceled || !Log.open( QIODevice::ReadOnly ) )
                return false;

            Log.seek( std::max<qint64>( 0, Log.size() - 4096 ) );
            const auto NativeOutput = Log.readAll();
            QStringList PatchOptions{ "-chop", "128" };

            if ( NativeOutput.contains( "MAX_PATCHES" ) || bCrashed )
                PatchOptions << "-maxchop" << "256";
            else if ( !NativeOutput.contains( "transfer < 0" ) )
                return false;

            if ( !RunTool( strRAD, Options + PatchOptions, Directory, Canceled, {}, nullptr, pDiagnostic ) )
                return false;

            if ( pCache )
                pCache->RADPatchOptions = PatchOptions;

            fnRecordSpacing( PatchOptions );

            return true;
        }

        bool SameLightLeaves( const LightCompilerCache_t &Cache, const std::vector<Vec3> &Positions )
        {
            if ( Cache.LightOrigins.size() != Positions.size() )
                return false;

            for ( size_t iLoopIndex = 0; iLoopIndex < Positions.size(); ++iLoopIndex )
            {
                if ( Cache.LightOrigins[iLoopIndex] == Positions[iLoopIndex] )
                    continue;

                const auto From = LeafAt( Cache.BSP, Cache.LightOrigins[iLoopIndex] );

                if ( !From || From != LeafAt( Cache.BSP, Positions[iLoopIndex] ) )
                    return false;
            }

            return true;
        }

        QByteArray ReadProduct( const QString &strPath )
        {
            QFile File( strPath );

            if ( !File.open( QIODevice::ReadOnly ) || File.size() > 128 * 1024 * 1024 )
                return {};

            auto Data = File.readAll();

            return File.error() == QFileDevice::NoError ? Data : QByteArray{};
        }

        bool WriteProduct( const QString &strPath, const QByteArray &Data )
        {
            QFile File( strPath );

            return File.open( QIODevice::WriteOnly ) && File.write( Data ) == Data.size() && File.flush();
        }
    }

    std::shared_ptr<CBSPLighting> CompilePreviewLighting( MapFile_t SourceValue, const LightCompiler_t &Compiler,
                                                          const LightGamma_t &Gamma, const std::atomic_bool &Canceled,
                                                          LightCompilerCache_t *pCache, QString *pDiagnostic,
                                                          const QMap<QString, QByteArray> *pInputDigests )
    {
        if ( pDiagnostic )
            pDiagnostic->clear();

        const auto fnFail = [&]( QString strMessage ) -> std::shared_ptr<CBSPLighting>
        {
            if ( pDiagnostic )
                *pDiagnostic = std::move( strMessage );

            return {};
        };

        if ( Canceled.load() )
            return {};

        if ( Compiler.Programs.size() != 4 )
            return fnFail( QStringLiteral( "Incomplete compiler profile. Configure CSG, BSP and RAD in Build Programs." ) );

        const QStringList Stages{ QStringLiteral( "CSG" ), QStringLiteral( "BSP" ), QStringLiteral( "VIS" ), QStringLiteral( "RAD" ) };

        for ( int iStage : { 0, 1, 3 } )
        {
            if ( Compiler.Programs[iStage].isEmpty() )
                return fnFail( QObject::tr( "Choose a %1 compiler in Options → Build Programs." ).arg( Stages[iStage] ) );

            if ( !QFileInfo( Compiler.Programs[iStage] ).isExecutable() )
            {
                return fnFail( QObject::tr( "%1 compiler unavailable: %2" ).arg( Stages[iStage], Compiler.Programs[iStage] ) );
            }
        }

        QTemporaryDir Temporary( QDir::temp().filePath( "pble-light-XXXXXX" ) );

        if ( !Temporary.isValid() )
            return fnFail( Temporary.errorString() );

        const QDir Directory( Temporary.path() );
        std::erase_if( SourceValue.WorldProperties, []( const auto &Kv )
                       {
                           return QString::fromStdString( Kv.first ).compare( "wad", Qt::CaseInsensitive ) == 0;
                       } );

        const auto Wads = CompileWADPaths( SourceValue, Compiler.Wads, Compiler.strSolidHintWAD );

        if ( const auto strError = StageCompileWads( SourceValue, Directory, Wads, pInputDigests ); !strError.isEmpty() )
            return fnFail( strError );

        if ( Canceled.load() )
            return {};

        if ( const auto strError = WriteStagedMap( Directory.filePath( "preview.map" ), SourceValue, Compiler.Programs[0] ); !strError.isEmpty() )
            return fnFail( strError );

        QStringList RAD = Compiler.RADOptions;

        if ( !Compiler.RADFiles.isEmpty() )
        {
            if ( !StageTextureLights( Compiler.RADFiles, Directory.filePath( "preview-lights.rad" ), pInputDigests ) )
                return fnFail( QStringLiteral( "Could not stage texture lights for the native compiler." ) );

            RAD << "-lights" << "preview-lights.rad";
        }

        const auto strBSP = Directory.filePath( "preview.bsp" );
        std::vector<Vec3> Positions;
        const auto strExecutable = QFileInfo( Compiler.Programs[0] ).completeBaseName().toLower();
        const bool bEntityUpdate = pCache && ( strExecutable == "qcsg" || strExecutable == "hlcsg" || strExecutable == "hlcsg_x64" ||
                                               strExecutable == "sdhlcsg" || strExecutable == "sdhlcsg_x64" );
        const auto Key = bEntityUpdate ? TopologyKey( SourceValue, Positions ) : QByteArray{};
        const bool bReuse = !Key.isEmpty() && pCache->TopologyKey == Key && !pCache->BSP.isEmpty() && SameLightLeaves( *pCache, Positions );
        QStringList Adjustments;

        if ( bReuse )
        {
            Adjustments = pCache->BSPAdjustments;

            if ( !WriteProduct( strBSP, pCache->BSP ) )
                return {};

            for ( auto It = pCache->Sidecars.cbegin(); It != pCache->Sidecars.cend(); ++It )
                if ( !WriteProduct( Directory.filePath( It.key() ), It.value() ) )
                    return {};

            if ( !RunTool( Compiler.Programs[0], { "-onlyents" }, Directory, Canceled ) )
            {
                *pCache = {};

                return Canceled ? nullptr : CompilePreviewLighting( std::move( SourceValue ), Compiler, Gamma, Canceled, pCache, pDiagnostic, pInputDigests );
            }
        }
        else
        {
            if ( !RunTool( Compiler.Programs[0], {}, Directory, Canceled, {}, nullptr, pDiagnostic ) ||
                 !RunTool( Compiler.Programs[1], {}, Directory, Canceled, {}, nullptr, pDiagnostic ) ||
                 !QFileInfo::exists( strBSP ) )
                return {};

            const auto Portals = QFileInfo( Directory.filePath( "preview.prt" ) );
            const bool bVisible = Portals.size() > 0 && !Compiler.Programs[2].isEmpty() &&
                                  RunTool( Compiler.Programs[2], {}, Directory, Canceled );

            if ( Canceled )
                return {};

            if ( !bVisible )
                QFile::remove( Directory.filePath( "preview.err" ) );

            if ( !EnsurePreviewVisibility( strBSP, !bVisible, Adjustments ) || !PrepareRADTextureAxes( strBSP, Adjustments ) )
                return {};

            if ( !Key.isEmpty() )
            {
                LightCompilerCache_t Fresh{ Key, ReadProduct( strBSP ), {}, std::move( Positions ) };
                Fresh.BSPAdjustments = Adjustments;

                for ( const auto &strFile : Directory.entryList( { "preview.ext", "preview.wa_", "preview.hsz" }, QDir::Files ) )
                    Fresh.Sidecars.insert( strFile, ReadProduct( Directory.filePath( strFile ) ) );

                *pCache = std::move( Fresh );
            }
        }

        if ( !RunRAD( Compiler, RAD, Directory, Canceled, Key.isEmpty() ? nullptr : pCache, pDiagnostic, Adjustments ) || Canceled )
        {
            if ( bReuse && !Canceled )
            {
                *pCache = {};

                return CompilePreviewLighting( std::move( SourceValue ), Compiler, Gamma, Canceled, pCache, pDiagnostic, pInputDigests );
            }

            return {};
        }

        auto pLighting = CBSPLighting::Read( strBSP, Gamma );

        if ( pLighting )
        {
            if ( !Compiler.UnsupportedRADOptions.isEmpty() )
                Adjustments << QObject::tr( "The preview omitted Expert RAD arguments: %1" ).arg( Compiler.UnsupportedRADOptions.join( ' ' ) );

            pLighting->m_strPreviewAdjustments = Adjustments.join( '\n' );
        }

        if ( !pLighting && bReuse && !Canceled )
        {
            *pCache = {};

            return CompilePreviewLighting( std::move( SourceValue ), Compiler, Gamma, Canceled, pCache, pDiagnostic, pInputDigests );
        }

        if ( pDiagnostic && pLighting )
            pDiagnostic->clear();

        return pLighting;
    }
}
