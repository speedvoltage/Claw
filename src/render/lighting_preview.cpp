#include "lighting_preview.h"
#include "lighting_materials.h"
#include "material_preview.h"
#include "patch_radiosity.h"
#include "live_light_compiler.h"
#include "platform/resource_file.h"
#include "../io/map_document.h"
#include "../app/compile_staging.h"

#include "../app/entity_helpers.h"
#include "entity_editing.h"

#include <QFile>
#include <QCoreApplication>
#include <QFileInfo>
#include <QDateTime>
#include <QHash>
#include <QMutex>
#include <QCryptographicHash>
#include <QDir>
#include <QSaveFile>
#include <QStandardPaths>
#include <QScopeGuard>
#include <QThread>
#include <QThreadPool>
#include <QTemporaryDir>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <future>
#include <iterator>
#include <limits>
#include <numeric>
#include <numbers>
#include <set>
#include <sstream>
#include <thread>
#include <utility>

namespace pble
{
    namespace
    {
        double Length( Vec3 vecV )
        {
            return std::sqrt( Dot( vecV, vecV ) );
        }

        Vec3 Unit( Vec3 vecV )
        {
            const auto dblSize = Length( vecV );

            return dblSize > 1e-8 ? vecV * ( 1 / dblSize ) : Vec3{};
        }

        double Brightest( Vec3 vecRGB )
        {
            return std::max( { vecRGB.dblX, vecRGB.dblY, vecRGB.dblZ } );
        }

        QByteArray FileHash( const QString &strPath )
        {
            if ( strPath.isEmpty() )
                return {};

            QFile F( strPath );

            if ( !OpenResourceForReading( F ) )
                return {};

            QCryptographicHash SHA( QCryptographicHash::Sha256 );

            if ( !SHA.addData( &F ) )
                return {};

            return SHA.result();
        }

        struct FileState_t
        {
            qint64 nSize{ -1 };
            qint64 iModified{};
            qint64 iChanged{};

            bool operator==( const FileState_t & ) const = default;
        };

        FileState_t FileState( const QString &strPath )
        {
            const QFileInfo File( strPath );

            if ( strPath.isEmpty() || !File.isFile() )
                return {};

            return { File.size(), File.lastModified().toMSecsSinceEpoch(), File.metadataChangeTime().toMSecsSinceEpoch() };
        }

        struct ResourceFile_t
        {
            QString strPath;
            FileState_t State;

            bool operator==( const ResourceFile_t & ) const = default;
        };

        struct LightingFiles_t
        {
            quint64 iGeneration{ 1 };
            QVector<ResourceFile_t> Products;
            QVector<ResourceFile_t> Resources;
            std::atomic_bool Ready{};
        };

        QVector<ResourceFile_t> InspectResources( const QStringList &Paths )
        {
            QVector<ResourceFile_t> Files;
            Files.reserve( Paths.size() );

            for ( const auto &strPath : Paths )
                Files.append( { strPath, FileState( strPath ) } );

            return Files;
        }

        QStringList CompilerResources( const LightCompiler_t &Compiler )
        {
            auto Paths = Compiler.Programs + Compiler.Wads + Compiler.RADFiles;

            if ( !Compiler.strSolidHintWAD.isEmpty() )
                Paths.append( Compiler.strSolidHintWAD );

            for ( const auto &strProgram : Compiler.Programs )
            {
                const QFileInfo Tool( strProgram );
                const auto strName = Tool.completeBaseName().toLower();

                if ( !strName.startsWith( "sdhl" ) && !strName.startsWith( "resdhl" ) && !strName.startsWith( "hl" ) )
                    continue;

                const auto Dir = Tool.dir();
                Paths.append( Dir.filePath( "settings.txt" ) );

                if ( strName.contains( "csg" ) )
                    Paths.append( Dir.filePath( "wad.cfg" ) );

                if ( strName.contains( "rad" ) )
                    Paths.append( Dir.filePath( "lights.rad" ) );
            }

            Paths.removeDuplicates();

            return Paths;
        }

        QByteArray ResourceHash( const ResourceFile_t &File )
        {
            if ( File.State.nSize < 0 )
                return {};

            struct Digest_t
            {
                QMutex Mutex;
                FileState_t State;
                QByteArray Value;
            };

            static QMutex Mutex;
            static QHash<QString, std::shared_ptr<Digest_t>> Files;
            std::shared_ptr<Digest_t> pEntry;
            {
                QMutexLocker Lock( &Mutex );
                auto &pCurrent = Files[QFileInfo( File.strPath ).absoluteFilePath()];

                if ( !pCurrent )
                    pCurrent = std::make_shared<Digest_t>();

                pEntry = pCurrent;
            }
            QMutexLocker Lock( &pEntry->Mutex );

            if ( pEntry->State == File.State && !pEntry->Value.isEmpty() )
                return pEntry->Value;

            const auto Value = FileHash( File.strPath );

            if ( Value.isEmpty() || FileState( File.strPath ) != File.State )
                return {};

            pEntry->State = File.State;
            pEntry->Value = Value;

            return Value;
        }

        QByteArray InputHash( const MapFile_t &SourceValue, const TextureLights_t *pLights, const QVector<ResourceFile_t> &Resources,
                              QMap<QString, QByteArray> *pDigests = nullptr, const QMap<QString, QByteArray> &Staged = {} )
        {
            auto Encoded = WriteMap( SourceValue, MapTextPurpose::Compiler );
            const auto *pMap = std::get_if<std::string>( &Encoded );

            if ( !pMap )
                return {};

            QCryptographicHash SHA( QCryptographicHash::Sha256 );
            const auto fnField = [&]( QByteArrayView Value )
            {
                SHA.addData( QByteArray::number( Value.size() ) + ":" );
                SHA.addData( Value );
            };

            fnField( "rad-preview-3" );
            fnField( QByteArrayView( pMap->data(), qsizetype( pMap->size() ) ) );

            if ( pLights )
            {
                for ( const auto &[strKey, vecV] : pLights->Emission )
                {
                    fnField( QByteArray::fromStdString( strKey ) );

                    for ( double dblC : { vecV.dblX, vecV.dblY, vecV.dblZ } )
                        fnField( QByteArray::number( dblC, 'g', 17 ) );
                }

                if ( pLights->pCompiler )
                {
                    const auto &C = *pLights->pCompiler;

                    for ( const auto &File : Resources )
                    {
                        fnField( File.strPath.toUtf8() );
                        const auto Known = Staged.constFind( File.strPath );
                        const auto Digest = Known == Staged.cend() ? ResourceHash( File ) : Known.value();

                        if ( File.State.nSize >= 0 && Digest.isEmpty() )
                            return {};

                        if ( pDigests )
                            pDigests->insert( File.strPath, Digest );

                        fnField( Digest );
                    }

                    for ( const auto &strOption : C.RADOptions )
                        fnField( strOption.toUtf8() );

                    if ( !C.UnsupportedRADOptions.isEmpty() )
                    {
                        fnField( "unrepresented-rad-arguments" );

                        for ( const auto &strOption : C.UnsupportedRADOptions )
                            fnField( strOption.toUtf8() );
                    }
                }
            }

            return SHA.result();
        }

        QString ProvenanceFile( const QString &strPath )
        {
            const auto strCache = QStandardPaths::writableLocation( QStandardPaths::CacheLocation );
            const auto Key = QCryptographicHash::hash( QFileInfo( strPath ).canonicalFilePath().toUtf8(), QCryptographicHash::Sha256 ).toHex();

            return QDir( strCache ).absoluteFilePath( "lightmaps/" + QString::fromLatin1( Key ) + ".source" );
        }

        QByteArray ConfirmedBSPHash( const QString &strPath, const QByteArray &Input )
        {
            if ( Input.isEmpty() || !QFileInfo( strPath ).isFile() )
                return {};

            QFile Record( ProvenanceFile( strPath ) );

            if ( !Record.open( QIODevice::ReadOnly ) || Record.read( 32 ) != Input )
                return {};

            const auto Expected = Record.read( 32 );

            return Expected.size() == 32 ? Expected : QByteArray{};
        }

        Vec3 Intensity( std::string_view strValue )
        {
            std::istringstream Input{ std::string( strValue ) };
            Input.imbue( std::locale::classic() );
            std::array<double, 4> Components{};
            int nCount = 0;

            for ( double dblN; nCount < 4 && Input >> dblN; ++nCount )
            {
                if ( !std::isfinite( dblN ) )
                    return {};

                Components[nCount] = std::clamp( dblN, 0.0, 1000000.0 );
            }

            if ( nCount == 1 )
                return { Components[0], Components[0], Components[0] };

            if ( nCount < 3 )
                return {};

            return Vec3{ Components[0], Components[1], Components[2] } * ( nCount == 4 ? Components[3] / 255.0 : 1.0 );
        }

        enum class Source
        {
            Point,
            Spot,
            Sky,
            Surface
        };

        bool ValveRAD( const LightCompiler_t *pCompiler )
        {
            return pCompiler && QFileInfo( pCompiler->Programs.value( 3 ) ).completeBaseName().compare( "qrad", Qt::CaseInsensitive ) == 0;
        }

        bool ModernRAD( const QString &strProgram )
        {
            const auto strName = QFileInfo( strProgram ).completeBaseName().toLower();

            return strName == "hlrad" || strName == "hlrad_x64" || strName == "sdhlrad" || strName == "sdhlrad_x64" ||
                   strName == "resdhlrad" || strName == "resdhlrad_x64";
        }

        struct RADSettings_t
        {
            int iBounces = 8;
            double dblChop = 64;
            double dblGamma = 0.55;
            double dblScale = 2;
            double dblReflectGamma = 1.76;
            double dblReflectScale = 0.7;
            double dblSkyDiffusion = 1;
            double dblLimiter = 255;
            double dblTexChop = 32;
            bool bNeutralReflectance{};
            bool bGlobalSky{};
            bool bModern{};
            bool bExtra{};
            bool bFast{};
            bool bEmitterRange = true;
            bool bTextureScale = true;
            double dblBlur = 1;
        };

        RADSettings_t RADSettings( const LightCompiler_t *pCompiler )
        {
            RADSettings_t Settings;

            if ( !pCompiler )
                return Settings;

            if ( ValveRAD( pCompiler ) )
            {
                Settings.iBounces = 1;
                Settings.dblGamma = 0.5;
                Settings.dblScale = 1;
                Settings.bNeutralReflectance = true;
            }

            const auto strProgram = pCompiler->Programs.value( 3 );

            if ( ModernRAD( strProgram ) )
            {
                Settings.bGlobalSky = true;
                Settings.bModern = true;
                Settings.dblBlur = 1.5;

                if ( QFileInfo( strProgram ).completeBaseName().startsWith( "hlrad", Qt::CaseInsensitive ) )
                    Settings.dblLimiter = 188;
            }

            const auto &Args = pCompiler->RADOptions;

            for ( qsizetype iLoopIndex = 0; iLoopIndex < Args.size(); ++iLoopIndex )
            {
                const auto strKey = Args[iLoopIndex].toCaseFolded();

                if ( strKey == "-extra" )
                {
                    Settings.bExtra = true;

                    continue;
                }

                if ( strKey == "-fast" )
                {
                    Settings.bFast = true;

                    continue;
                }

                if ( strKey == "-noemitterrange" )
                {
                    Settings.bEmitterRange = false;

                    continue;
                }

                if ( strKey == "-notexscale" )
                {
                    Settings.bTextureScale = false;

                    continue;
                }

                if ( strKey == "-noskyfix" )
                {
                    Settings.bGlobalSky = false;

                    continue;
                }

                if ( strKey == "-pre25" )
                {
                    Settings.dblLimiter = 188;

                    continue;
                }

                if ( iLoopIndex + 1 == Args.size() )
                    continue;

                bool bValid{};
                const double dblN = Args[iLoopIndex + 1].toDouble( &bValid );

                if ( !bValid || !std::isfinite( dblN ) )
                    continue;

                if ( strKey == "-bounce" )
                    Settings.iBounces = int( std::clamp( dblN, 0.0, 32.0 ) );
                else if ( strKey == "-blur" && Settings.bModern )
                    Settings.dblBlur = std::clamp( dblN, 0.1, 16.0 );
                else if ( strKey == "-chop" )
                    Settings.dblChop = std::clamp( dblN, 8.0, 512.0 );
                else if ( strKey == "-texchop" )
                    Settings.dblTexChop = std::clamp( dblN, 1.0, 512.0 );
                else if ( strKey == "-gamma" )
                    Settings.dblGamma = std::clamp( dblN, 0.1, 4.0 );
                else if ( strKey == "-scale" )
                    Settings.dblScale = std::clamp( dblN, 0.0, 32.0 );
                else if ( strKey == "-sky" )
                    Settings.dblSkyDiffusion = std::max( 0.0, dblN );
                else if ( strKey == "-limiter" )
                    Settings.dblLimiter = dblN < 0 ? -1 : std::min( dblN, 255.0 );
                else if ( strKey == "-texreflectgamma" )
                    Settings.dblReflectGamma = std::clamp( dblN, 0.1, 4.0 );
                else if ( strKey == "-texreflectscale" )
                    Settings.dblReflectScale = std::clamp( dblN, 0.0, 1.0 );
            }

            return Settings;
        }

        struct Light_t
        {
            Source SourceValue{};
            Vec3 vecOrigin;
            Vec3 vecDirection;
            Vec3 vecEnergy;
            Vec3 vecDiffuse;
            Vec3 vecOppositeDiffuse;
            double dblInnerCos{};
            double dblOuterCos{};
            double dblRadius{};
            double dblFade = 1;
            bool bLinear{};
            std::string strPattern = "m";
            bool bHemisphereSky{};
            bool bGlobalSky{};
            bool bDetailedSky{};
            bool bModernSky{};
            std::optional<RadiatingPolygon_t> Emitter;

            bool operator==( const Light_t & ) const = default;
        };

        struct Solid_t
        {
            ObjectID_t ID;
            CBrush Brush;
            bool bCasts;
            std::vector<bool> Sky;
            std::string strOwner;
            std::vector<QImage> ShadowMasks;
            std::optional<EntityId> Model;

            bool operator==( const Solid_t & ) const = default;
        };

        struct Scene_t
        {
            std::vector<Solid_t> Solids;
            std::vector<Light_t> Lights;
            std::map<EntityId, Vec3> Models;
            std::map<std::string, Vec3> TextureLights;
            Vec3 vecAmbient;
        };

        bool CastsShadow( const MapEntity_t *pOwner, const LightCompiler_t *pCompiler )
        {
            if ( !pOwner )
                return true;

            const auto strName = FoldedEntityName( pOwner->strClassName );

            if ( strName == "func_detail" || strName == "func_group" )
                return true;

            if ( ValveRAD( pCompiler ) )
                return false;

            if ( pCompiler && ModernRAD( pCompiler->Programs.value( 3 ) ) )
            {
                const auto iFlags = int( std::clamp( EntityNumber( *pOwner, "zhlt_lightflags", 0 ), 0.0, 65535.0 ) );

                return ( iFlags & 2 ) && !pCompiler->RADOptions.contains( "-nopaque", Qt::CaseInsensitive );
            }

            return !strName.starts_with( "trigger_" ) && strName != "func_water" && strName != "func_friction" && strName != "func_ladder" &&
                   strName != "func_illusionary" && strName != "func_clip" && EntityNumber( *pOwner, "rendermode", 0 ) == 0;
        }

        Scene_t Snapshot( const CDocument &Document, const std::map<EntityId, Vec3> &Moving, const TextureLights_t *pTextures )
        {
            Scene_t Scene;
            const auto *pCompiler = pTextures ? pTextures->pCompiler.get() : nullptr;
            const auto Profile = RADSettings( pCompiler );

            for ( const auto &[strKey, strValue] : Document.Metadata().WorldProperties )
                if ( strKey == "_ambient" )
                    Scene.vecAmbient = Intensity( strValue ) * ( 1.0 / 255 );

            const EntityTargets_t Targets( Document, {} );
            std::map<std::string, std::string> Switches;

            for ( const auto &[ID, pEntity] : Document.Entities() )
            {
                const auto strKey = FoldedEntityName( EntityProperty( *pEntity, "targetname" ) );

                if ( strKey.empty() || !pEntity->IsPoint() || !EntityProperty( *pEntity, "_surface" ).empty() )
                    continue;

                const auto strName = FoldedEntityName( pEntity->strClassName );

                if ( strName == "light" || strName == "light_spot" || strName == "light_environment" )
                    Switches[strKey] = LightAppearance( *pEntity, false );
            }

            for ( const auto &[ID, pEntity] : Document.Entities() )
            {
                const auto strName = FoldedEntityName( pEntity->strClassName );

                if ( strName == "info_texlights" )
                {
                    for ( const auto &[strKey, strValue] : pEntity->Properties )
                    {
                        const auto strTexture = FoldedEntityName( strKey );

                        if ( strTexture != "origin" && strTexture != "angles" && strTexture != "targetname" && strTexture != "spawnflags" )
                            Scene.TextureLights[strTexture] = Intensity( strValue );
                    }

                    continue;
                }

                const auto strSurface = EntityProperty( *pEntity, "_surface" );

                if ( !strSurface.empty() && ( strName == "light" || strName == "light_surface" ) )
                {
                    Scene.TextureLights[FoldedEntityName( strSurface )] = Intensity( EntityProperty( *pEntity, "_light" ) );

                    continue;
                }

                auto Origin = Targets.Position( *pEntity );

                if ( const auto Shift = Moving.find( ID ); Shift != Moving.end() )
                    Origin = Shift->second;

                if ( !Origin || !pEntity->IsPoint() )
                    continue;

                if ( strName != "light" && strName != "light_spot" && strName != "light_environment" )
                {
                    Scene.Models.emplace( ID, *Origin );

                    continue;
                }

                const auto Aim = SpotLightGuide( Targets, *pEntity, *Origin, Moving );
                Light_t Light;
                const auto Shared = Switches.find( FoldedEntityName( EntityProperty( *pEntity, "targetname" ) ) );
                Light.strPattern = Shared == Switches.end() ? LightAppearance( *pEntity, false ) : Shared->second;

                if ( Light.strPattern == "a" )
                    continue;

                const bool bSky = strName == "light_environment" || EntityNumber( *pEntity, "_sky", 0 ) != 0;
                Light.SourceValue = bSky ? Source::Sky : ( strName == "light_spot" || !EntityProperty( *pEntity, "target" ).empty() ) ? Source::Spot
                                                                                                                                      : Source::Point;
                Light.vecOrigin = *Origin;
                const auto strTarget = EntityProperty( *pEntity, "target" );

                if ( Profile.bNeutralReflectance && Light.SourceValue == Source::Spot && !strTarget.empty() && !Targets.First( strTarget ) )
                    continue;

                Light.vecDirection = bSky && EntityProperty( *pEntity, "angle" ).empty() &&
                                             EntityProperty( *pEntity, "angles" ).empty() && EntityProperty( *pEntity, "pitch" ).empty() &&
                                             EntityProperty( *pEntity, "target" ).empty()
                                         ? Vec3{ 0, 0, -1 }
                                         : Aim.vecDirection;
                const auto strRaw = EntityProperty( *pEntity, "_light" );
                const Vec3 vecEnergy = Intensity( strRaw.empty() ? MissingLightBrightness( *pEntity ) : strRaw );

                if ( bSky )
                {
                    auto strDiffuse = EntityProperty( *pEntity, "_diffuse_light" );

                    if ( strDiffuse.empty() )
                        strDiffuse = EntityProperty( *pEntity, "_ambient" );

                    Light.vecDiffuse = strDiffuse.empty() ? vecEnergy : Intensity( strDiffuse );
                    const auto strOpposite = EntityProperty( *pEntity, "_diffuse_light2" );
                    Light.vecOppositeDiffuse = strOpposite.empty() ? Light.vecDiffuse : Intensity( strOpposite );
                    Light.bHemisphereSky = Profile.bNeutralReflectance;
                    Light.bGlobalSky = Profile.bGlobalSky;
                    Light.bModernSky = Profile.bModern;
                    Light.bDetailedSky = Document.Brushes().size() <= 32;
                    const double dblScale = Profile.bNeutralReflectance ? 2.0 : 1.0;
                    Light.vecEnergy = vecEnergy * ( dblScale / 255 );
                    Light.vecDiffuse = Light.vecDiffuse * ( Profile.dblSkyDiffusion * dblScale / ( 8 * 255 ) );
                    Light.vecOppositeDiffuse = Light.vecOppositeDiffuse * ( Profile.dblSkyDiffusion * dblScale / ( 8 * 255 ) );

                    if ( Light.bHemisphereSky )
                    {
                        Light.vecDiffuse = Light.vecEnergy * Profile.dblSkyDiffusion;
                        Light.vecOppositeDiffuse = Light.vecDiffuse;
                    }
                }
                else
                {
                    const auto dblPeak = Brightest( vecEnergy );
                    Light.vecEnergy = vecEnergy * ( ( Profile.bNeutralReflectance ? 2.0 : 1.0 ) * dblPeak * dblPeak / 2550 );
                    const double dblFade = EntityNumber( *pEntity, "_fade", 1 );
                    Light.dblFade = !Profile.bNeutralReflectance && dblFade > 0 ? std::max( 0.001, dblFade ) : 1;
                    Light.bLinear = !Profile.bModern && !Profile.bNeutralReflectance && EntityNumber( *pEntity, "_falloff", 0 ) == 1;
                    const auto dblReach = Brightest( Light.vecEnergy ) * 255 / Light.dblFade;
                    Light.dblRadius = Light.bLinear ? dblReach : std::sqrt( dblReach );

                    if ( Profile.bNeutralReflectance && dblPeak > 0 )
                        Light.dblRadius = std::numeric_limits<double>::infinity();
                }

                constexpr double RADIANS = std::numbers::pi / 180.0;
                Light.dblInnerCos = std::cos( Aim.dblInnerAngle * RADIANS );
                Light.dblOuterCos = std::cos( Aim.dblOuterAngle * RADIANS );
                Scene.Lights.push_back( Light );
            }

            Scene.Solids.reserve( Document.Brushes().size() );

            for ( const auto &[ID, Brush] : Document.Brushes() )
            {
                const auto Owner = Document.OwnerOf( ID );
                const auto *pEntity = Owner ? Document.FindEntity( *Owner ) : nullptr;
                auto strOwnerName = pEntity ? FoldedEntityName( pEntity->strClassName ) : "worldspawn";

                if ( strOwnerName == "func_detail" || strOwnerName == "func_group" )
                    strOwnerName = "worldspawn";

                Solid_t Solid{ ID, Brush, CastsShadow( pEntity, pCompiler ), {}, std::move( strOwnerName ), {} };

                if ( Solid.strOwner != "worldspawn" )
                    Solid.Model = Owner;

                const bool bMaskable = Solid.bCasts && Solid.strOwner != "worldspawn" && pCompiler &&
                                       ModernRAD( pCompiler->Programs.value( 3 ) ) && pTextures->pMaterials;
                bool bStructural = false;

                for ( const auto &Face : Brush.Faces() )
                {
                    const auto strName = FoldedEntityName( Face.Texture.strName );
                    Solid.Sky.push_back( strName == "sky" );

                    if ( bMaskable && strName.starts_with( '{' ) )
                    {
                        const auto Image = pTextures->pMaterials->constFind( QString::fromStdString( strName ) );

                        if ( Image != pTextures->pMaterials->cend() && Image->hasAlphaChannel() )
                        {
                            if ( Solid.ShadowMasks.empty() )
                                Solid.ShadowMasks.resize( Brush.Faces().size() );

                            Solid.ShadowMasks[Solid.Sky.size() - 1] = *Image;
                        }
                    }

                    bStructural |= strName != "origin" && strName != "clip" && !strName.starts_with( "cliphull" ) &&
                                   strName != "hint" && strName != "skip" && strName != "aaatrigger";
                }

                Solid.bCasts &= bStructural;
                Scene.Solids.push_back( std::move( Solid ) );
            }

            return Scene;
        }
    }

    struct CompiledLightingSource_t : std::enable_shared_from_this<CompiledLightingSource_t>
    {
        QStringList Builds;
        QStringList Mounts;
        QStringList Resources;
        QMutex Mutex;
        QMutex Compiling;
        QMutex FileMutex;
        std::shared_ptr<LightingFiles_t> pActiveFiles;
        QElapsedTimer FileCheck;
        bool bScanning{};
        std::vector<std::function<void()>> FileListeners;
        QByteArray ExactKey;
        QByteArray ExternalKey;
        std::shared_ptr<CBSPLighting> pExact;
        std::shared_ptr<CBSPLighting> pExternal;
        quint64 iStamp{};
        quint64 iExactGeneration{};
        quint64 iTopologyStamp{};
        LightCompilerCache_t Topology;
        QMutex InteractionMutex;
        QMutex FrameMutex;
        std::shared_ptr<const InteractiveLighting_t> pInteraction;
        std::shared_ptr<const InteractiveLighting_t> pFinishedInteraction;
        std::shared_ptr<BakedLighting_t> pInteractionFrame;
        std::shared_ptr<BakedLighting_t> pFinishedFrame;
        std::shared_ptr<BakedLighting_t> pAuthoredFrame;
        std::shared_ptr<const InteractiveLighting_t> pAuthoredInteraction;
        QString strFinishedDiagnostic;
        std::map<EntityId, Vec3> InteractionDrag;
        quint64 iInteractionStamp{};
        quint64 iFinishedStamp{};
        quint64 iAuthoredStamp{};

        std::shared_ptr<const LightingFiles_t> CheckFiles( const std::function<void()> &fnFrameReady, bool bForce, bool &bPending )
        {
            QMutexLocker Lock( &FileMutex );

            if ( !pActiveFiles )
                pActiveFiles = std::make_shared<LightingFiles_t>();

            bPending = bScanning;

            if ( bScanning )
            {
                if ( bForce && fnFrameReady )
                    FileListeners.push_back( fnFrameReady );

                return pActiveFiles;
            }

            if ( !bForce && FileCheck.isValid() && !FileCheck.hasExpired( 2000 ) )
                return pActiveFiles;

            bScanning = true;
            bPending = true;

            if ( fnFrameReady )
                FileListeners.push_back( fnFrameReady );

            FileCheck.start();
            QThreadPool::globalInstance()->start( [pSelf = shared_from_this()]
                                                  {
                                                      auto Products = InspectResources( pSelf->Builds + pSelf->Mounts );
                                                      auto Resources = InspectResources( pSelf->Resources );
                                                      std::vector<std::function<void()>> Listeners;
                                                      {
                                                          QMutexLocker Guard( &pSelf->FileMutex );
                                                          auto &pFiles = pSelf->pActiveFiles;

                                                          if ( !pFiles->Ready || pFiles->Products != Products || pFiles->Resources != Resources )
                                                          {
                                                              if ( pFiles->Ready )
                                                              {
                                                                  const auto iNext = pFiles->iGeneration + 1;
                                                                  pFiles = std::make_shared<LightingFiles_t>();
                                                                  pFiles->iGeneration = iNext;
                                                              }

                                                              pFiles->Products = std::move( Products );
                                                              pFiles->Resources = std::move( Resources );
                                                              pFiles->Ready.store( true, std::memory_order_release );
                                                          }

                                                          pSelf->bScanning = false;
                                                          Listeners.swap( pSelf->FileListeners );
                                                      }

                                                      if ( auto *pApp = QCoreApplication::instance() )
                                                          for ( auto &fnListener : Listeners )
                                                              QMetaObject::invokeMethod( pApp, std::move( fnListener ), Qt::QueuedConnection );
                                                  },
                                                  1 );

            return pActiveFiles;
        }

        std::shared_ptr<CBSPLighting> Current( const QByteArray &Key, quint64 iRevision, const LightGamma_t &Gamma )
        {
            if ( Key.isEmpty() )
                return {};

            QMutexLocker Lock( &Mutex );

            if ( ExternalKey != Key || iStamp != iRevision )
            {
                auto Paths = Builds;
                std::stable_sort( Paths.begin(), Paths.end(), []( const auto &A, const auto &B )
                                  {
                                      return QFileInfo( A ).lastModified() > QFileInfo( B ).lastModified();
                                  } );

                Paths += Mounts;
                Paths.removeDuplicates();
                pExternal.reset();

                for ( const auto &strPath : Paths )
                {
                    const auto Digest = ConfirmedBSPHash( strPath, Key );

                    if ( !Digest.isEmpty() && ( pExternal = CBSPLighting::Read( strPath, Gamma, Digest ) ) )
                        break;
                }

                ExternalKey = Key;
                iStamp = iRevision;
            }

            return pExternal ? pExternal : ( Key == ExactKey && iExactGeneration == iRevision ? pExact : nullptr );
        }

        std::shared_ptr<CBSPLighting> Generate( const QByteArray &Key, MapFile_t SourceValue, const TextureLights_t &Lights,
                                                quint64 iRevision, const std::atomic_bool &Canceled, QString *pDiagnostic,
                                                const QVector<ResourceFile_t> &ExpectedFiles, const QMap<QString, QByteArray> &Digests )
        {
            if ( !Lights.pCompiler || Key.isEmpty() )
                return {};

            while ( !Compiling.tryLock( 40 ) )
                if ( Canceled )
                    return {};

            const auto Unlock = qScopeGuard( [&]
                                             {
                                                 Compiling.unlock();
                                             } );

            if ( Canceled )
                return {};

            if ( auto pCached = Current( Key, iRevision, Lights.Gamma ) )
                return pCached;

            if ( iTopologyStamp != iRevision )
            {
                Topology = {};
                iTopologyStamp = iRevision;
            }

            const auto fnStable = [&]
            {
                if ( InspectResources( Resources ) == ExpectedFiles )
                    return true;

                Topology = {};

                if ( pDiagnostic )
                    *pDiagnostic = QObject::tr( "The compiler inputs changed during this bake." );

                return false;
            };

            if ( !fnStable() )
                return {};

            auto pBSP = CompilePreviewLighting( std::move( SourceValue ), *Lights.pCompiler, Lights.Gamma, Canceled, &Topology, pDiagnostic, &Digests );

            if ( !fnStable() )
                return {};

            if ( !pBSP || Canceled )
                return {};

            QMutexLocker Lock( &Mutex );
            ExactKey = Key;
            iExactGeneration = iRevision;
            pExact = pBSP;

            return pBSP;
        }
    };

    namespace
    {
        double GetAxis( Vec3 vecP, int iLoopIndex )
        {
            return iLoopIndex == 0 ? vecP.dblX : iLoopIndex == 1 ? vecP.dblY
                                                                 : vecP.dblZ;
        }

        Bounds_t Encompass( Bounds_t A, const Bounds_t &B )
        {
            return { { std::min( A.vecMins.dblX, B.vecMins.dblX ), std::min( A.vecMins.dblY, B.vecMins.dblY ), std::min( A.vecMins.dblZ, B.vecMins.dblZ ) },
                     { std::max( A.vecMaxs.dblX, B.vecMaxs.dblX ), std::max( A.vecMaxs.dblY, B.vecMaxs.dblY ), std::max( A.vecMaxs.dblZ, B.vecMaxs.dblZ ) } };
        }

        double RayEntry( const Bounds_t &Bounds, Vec3 vecPoint, Vec3 vecInverse, double dblExtent )
        {
            constexpr double MISS = std::numeric_limits<double>::infinity();
            double dblFirst = 0;

            for ( int iLoopIndex = 0; iLoopIndex < 3; ++iLoopIndex )
            {
                const double dblStart = GetAxis( vecPoint, iLoopIndex );
                const double dblReciprocal = GetAxis( vecInverse, iLoopIndex );
                const double dblLow = GetAxis( Bounds.vecMins, iLoopIndex );
                const double dblHigh = GetAxis( Bounds.vecMaxs, iLoopIndex );

                if ( dblReciprocal == 0 )
                {
                    if ( dblStart < dblLow || dblStart > dblHigh )
                        return MISS;
                }
                else
                {
                    const double dblA = ( dblLow - dblStart ) * dblReciprocal;
                    const double dblB = ( dblHigh - dblStart ) * dblReciprocal;
                    dblFirst = std::max( dblFirst, std::min( dblA, dblB ) );
                    dblExtent = std::min( dblExtent, std::max( dblA, dblB ) );

                    if ( dblFirst > dblExtent )
                        return MISS;
                }
            }

            return dblFirst;
        }

        class CShadowGeometry
        {
        public:
            explicit CShadowGeometry( const std::vector<Solid_t> &Solids )
                : m_Solids( Solids )
            {
                for ( std::size_t iLoopIndex = 0; iLoopIndex < Solids.size(); ++iLoopIndex )
                    if ( Solids[iLoopIndex].bCasts )
                    {
                        m_Indices.push_back( iLoopIndex );
                        m_bMaskedModels |= !Solids[iLoopIndex].ShadowMasks.empty();
                    }

                if ( !m_Indices.empty() )
                    Build( 0, m_Indices.size() );
            }

            enum class Hit
            {
                Empty,
                Solid,
                Sky
            };

            bool HasMaskedModels() const
            {
                return m_bMaskedModels;
            }

            struct Surface_t
            {
                const Solid_t *pSolid{};
                size_t iFace{};
                Vec3 vecPosition;
            };

            Hit Trace( Vec3 vecPoint, Vec3 vecDirection, double dblExtent, bool bNearestSky = false, Surface_t *pSurface = nullptr ) const
            {
                Hit HitValue = Hit::Empty;
                const auto fnInverse = []( double dblSlope )
                {
                    return std::abs( dblSlope ) < 1e-10 ? 0.0 : 1.0 / dblSlope;
                };

                const Vec3 vecReciprocal{ fnInverse( vecDirection.dblX ), fnInverse( vecDirection.dblY ), fnInverse( vecDirection.dblZ ) };

                if ( !m_Nodes.empty() && RayEntry( m_Nodes.front().Bounds, vecPoint, vecReciprocal, dblExtent ) <= dblExtent )
                    GetVisit( 0, vecPoint, vecDirection, vecReciprocal, dblExtent, bNearestSky || pSurface, HitValue, pSurface );

                return HitValue;
            }

            std::vector<const CBrush *> Neighbors( const Solid_t &Solid, bool bWithinModel = false ) const
            {
                std::vector<const CBrush *> ResultValue;

                if ( m_Nodes.empty() )
                    return ResultValue;

                auto Bounds = Solid.Brush.Bounds();
                constexpr Vec3 MARGIN{ 0.125, 0.125, 0.125 };
                Bounds.vecMins = Bounds.vecMins - MARGIN;
                Bounds.vecMaxs = Bounds.vecMaxs + MARGIN;
                const auto fnIntersects = [&]( const Bounds_t &Other )
                {
                    return Other.vecMaxs.dblX >= Bounds.vecMins.dblX && Other.vecMins.dblX <= Bounds.vecMaxs.dblX &&
                           Other.vecMaxs.dblY >= Bounds.vecMins.dblY && Other.vecMins.dblY <= Bounds.vecMaxs.dblY &&
                           Other.vecMaxs.dblZ >= Bounds.vecMins.dblZ && Other.vecMins.dblZ <= Bounds.vecMaxs.dblZ;
                };

                std::vector<size_t> PendingValue{ 0 };

                while ( !PendingValue.empty() )
                {
                    const auto iIndex = PendingValue.back();
                    PendingValue.pop_back();
                    const auto &Node = m_Nodes[iIndex];

                    if ( !fnIntersects( Node.Bounds ) )
                        continue;

                    if ( Node.iRight )
                    {
                        PendingValue.push_back( Node.iRight );
                        PendingValue.push_back( iIndex + 1 );
                    }
                    else
                    {
                        for ( auto iLoopIndex = Node.iFirst; iLoopIndex < Node.iEnd; ++iLoopIndex )
                        {
                            const auto &Other = m_Solids[m_Indices[iLoopIndex]];

                            if ( Other.ID != Solid.ID && ( !bWithinModel || Other.Model == Solid.Model ) && fnIntersects( Other.Brush.Bounds() ) )
                                ResultValue.push_back( &Other.Brush );
                        }
                    }
                }

                return ResultValue;
            }

        private:
            struct Node_t
            {
                Bounds_t Bounds;
                std::size_t iFirst;
                std::size_t iEnd;
                std::size_t iRight{};
            };

            const std::vector<Solid_t> &m_Solids;
            std::vector<std::size_t> m_Indices;
            std::vector<Node_t> m_Nodes;
            bool m_bMaskedModels{};

            static bool TransparentAt( const Solid_t &Solid, size_t iFace, Vec3 vecPoint )
            {
                const auto &Mask = Solid.ShadowMasks[iFace];

                if ( Mask.isNull() )
                    return false;

                const auto vecUV = Solid.Brush.Faces()[iFace].Texture.Texels( vecPoint );
                const auto fnRepeat = []( double dblCoordinate, int nSize )
                {
                    const auto iWrapped = int( std::fmod( std::floor( dblCoordinate ), double( nSize ) ) );

                    return iWrapped < 0 ? iWrapped + nSize : iWrapped;
                };

                return qAlpha( Mask.pixel( fnRepeat( vecUV.dblX, Mask.width() ), fnRepeat( vecUV.dblY, Mask.height() ) ) ) < 128;
            }

            std::size_t Build( std::size_t iFirst, std::size_t iEnd )
            {
                auto Bounds = m_Solids[m_Indices[iFirst]].Brush.Bounds();

                for ( auto iLoopIndex = iFirst + 1; iLoopIndex < iEnd; ++iLoopIndex )
                    Bounds = Encompass( Bounds, m_Solids[m_Indices[iLoopIndex]].Brush.Bounds() );

                const auto iIndex = m_Nodes.size();
                m_Nodes.push_back( { Bounds, iFirst, iEnd } );

                if ( iEnd - iFirst > 6 )
                {
                    const auto vecSize = Bounds.vecMaxs - Bounds.vecMins;
                    const int iSplit = vecSize.dblX > vecSize.dblY && vecSize.dblX > vecSize.dblZ ? 0 : vecSize.dblY > vecSize.dblZ ? 1
                                                                                                                                    : 2;
                    const auto iMiddle = iFirst + ( iEnd - iFirst ) / 2;
                    std::nth_element( m_Indices.begin() + iFirst, m_Indices.begin() + iMiddle, m_Indices.begin() + iEnd,
                                      [&]( auto A, auto B )
                                      {
                                          const auto &Left = m_Solids[A].Brush.Bounds();
                                          const auto &Right = m_Solids[B].Brush.Bounds();

                                          return GetAxis( Left.vecMins + Left.vecMaxs, iSplit ) < GetAxis( Right.vecMins + Right.vecMaxs, iSplit );
                                      } );
                    Build( iFirst, iMiddle );
                    m_Nodes[iIndex].iRight = Build( iMiddle, iEnd );
                }

                return iIndex;
            }

            void GetVisit( std::size_t iIndex, Vec3 vecPoint, Vec3 vecDirection, Vec3 vecInverse, double &dblExtent, bool bNearest, Hit &HitValue, Surface_t *pSurface ) const
            {
                const auto &Node = m_Nodes[iIndex];

                if ( Node.iRight )
                {
                    auto iFirst = iIndex + 1;
                    auto iSecond = Node.iRight;
                    auto dblNear = RayEntry( m_Nodes[iFirst].Bounds, vecPoint, vecInverse, dblExtent );
                    auto dblFar = RayEntry( m_Nodes[iSecond].Bounds, vecPoint, vecInverse, dblExtent );

                    if ( dblNear > dblFar )
                    {
                        std::swap( iFirst, iSecond );
                        std::swap( dblNear, dblFar );
                    }

                    if ( dblNear <= dblExtent )
                        GetVisit( iFirst, vecPoint, vecDirection, vecInverse, dblExtent, bNearest, HitValue, pSurface );

                    if ( dblFar <= dblExtent && ( bNearest || HitValue == Hit::Empty ) )
                        GetVisit( iSecond, vecPoint, vecDirection, vecInverse, dblExtent, bNearest, HitValue, pSurface );

                    return;
                }

                for ( auto iLoopIndex = Node.iFirst; iLoopIndex < Node.iEnd; ++iLoopIndex )
                {
                    const auto &Solid = m_Solids[m_Indices[iLoopIndex]];

                    if ( RayEntry( Solid.Brush.Bounds(), vecPoint, vecInverse, dblExtent ) > dblExtent )
                        continue;

                    double dblEntry = 0;
                    double dblExit = dblExtent;
                    size_t iEnteringFace = 0;
                    size_t iExitingFace = 0;
                    bool bEntered = false;
                    bool bExited = false;

                    for ( std::size_t iInnerIndex = 0; iInnerIndex < Solid.Brush.Faces().size(); ++iInnerIndex )
                    {
                        const auto &Plane = Solid.Brush.Faces()[iInnerIndex].Plane;
                        const double dblDistance = Plane.dblDistance - Dot( vecPoint, Plane.vecNormal );
                        const double dblSlope = Dot( vecDirection, Plane.vecNormal );

                        if ( std::abs( dblSlope ) < 1e-10 )
                        {
                            if ( dblDistance < -1e-6 )
                            {
                                dblExit = -1;

                                break;
                            }
                        }
                        else if ( dblSlope < 0 )
                        {
                            if ( const auto dblDepth = dblDistance / dblSlope; dblDepth > dblEntry )
                            {
                                dblEntry = dblDepth;
                                iEnteringFace = iInnerIndex;
                                bEntered = true;
                            }
                        }
                        else
                        {
                            if ( const auto dblDepth = dblDistance / dblSlope; dblDepth < dblExit )
                            {
                                dblExit = dblDepth;
                                iExitingFace = iInnerIndex;
                                bExited = true;
                            }
                        }

                        if ( dblEntry > dblExit )
                            break;
                    }

                    if ( dblEntry < dblExtent && dblEntry <= dblExit && dblExit > 0 )
                    {
                        if ( !Solid.ShadowMasks.empty() && ( !bEntered || TransparentAt( Solid, iEnteringFace, vecPoint + vecDirection * dblEntry ) ) )
                        {
                            if ( !bExited || TransparentAt( Solid, iExitingFace, vecPoint + vecDirection * dblExit ) )
                                continue;

                            dblEntry = dblExit;
                            iEnteringFace = iExitingFace;
                        }

                        dblExtent = dblEntry;
                        HitValue = Solid.Sky[iEnteringFace] ? Hit::Sky : Hit::Solid;

                        if ( pSurface )
                            *pSurface = { &Solid, iEnteringFace, vecPoint + vecDirection * dblEntry };

                        if ( !bNearest )
                            return;
                    }
                }
            }
        };

        bool InRange( const Light_t &Light, const Bounds_t &B )
        {
            if ( Light.SourceValue == Source::Sky )
                return true;

            const auto &vecP = Light.vecOrigin;
            const auto vecNearPoint = Vec3{ std::clamp( vecP.dblX, B.vecMins.dblX, B.vecMaxs.dblX ), std::clamp( vecP.dblY, B.vecMins.dblY, B.vecMaxs.dblY ),
                                            std::clamp( vecP.dblZ, B.vecMins.dblZ, B.vecMaxs.dblZ ) };

            return Dot( vecP - vecNearPoint, vecP - vecNearPoint ) < Light.dblRadius * Light.dblRadius;
        }

        void ResolveSuns( Scene_t &Scene )
        {
            std::vector<Light_t> Lights;

            if ( std::ranges::any_of( Scene.Lights, []( const Light_t &Light )
                                      {
                                          return Light.bGlobalSky;
                                      } ) )
            {
                for ( auto &Light : Scene.Lights )
                {
                    const auto Prior = Light.bGlobalSky ? std::ranges::find_if( Lights, [&]( const Light_t &Other )
                                                                                {
                                                                                    return Other.bGlobalSky && Other.vecDirection == Light.vecDirection && Other.strPattern == Light.strPattern;
                                                                                } )
                                                        : Lights.end();

                    if ( Prior == Lights.end() )
                    {
                        Lights.push_back( std::move( Light ) );
                    }
                    else
                    {
                        Prior->vecEnergy = Prior->vecEnergy + Light.vecEnergy;
                        Prior->vecDiffuse = Prior->vecDiffuse + Light.vecDiffuse;
                        Prior->vecOppositeDiffuse = Prior->vecOppositeDiffuse + Light.vecOppositeDiffuse;
                    }
                }

                Scene.Lights = std::move( Lights );

                return;
            }

            std::vector<size_t> Sky;

            for ( size_t iLoopIndex = 0; iLoopIndex < Scene.Lights.size(); ++iLoopIndex )
                if ( Scene.Lights[iLoopIndex].bHemisphereSky )
                    Sky.push_back( iLoopIndex );

            if ( Sky.size() < 2 )
                return;

            const CShadowGeometry World( Scene.Solids );
            const auto Lamps = Scene.Lights;

            for ( size_t iLoopIndex = 0; iLoopIndex + 1 < Sky.size(); ++iLoopIndex )
            {
                const auto vecOrigin = Lamps[Sky[iLoopIndex]].vecOrigin;

                for ( size_t iInnerIndex = Sky.size() - 1; iInnerIndex > iLoopIndex; --iInnerIndex )
                {
                    const auto vecDelta = Lamps[Sky[iInnerIndex]].vecOrigin - vecOrigin;
                    const double dblDistance = Length( vecDelta );

                    if ( dblDistance > 0.25 && World.Trace( vecOrigin, vecDelta * ( 1 / dblDistance ), dblDistance - 0.125 ) != CShadowGeometry::Hit::Empty )
                        continue;

                    Scene.Lights[Sky[iLoopIndex]] = Lamps[Sky[iInnerIndex]];
                    Scene.Lights[Sky[iLoopIndex]].vecOrigin = vecOrigin;

                    break;
                }
            }
        }

        const std::vector<Vec3> &SkyDirections()
        {
            static const auto Directions = []
            {
                std::vector<Vec3> Vertices;
                const double dblPhi = ( 1 + std::sqrt( 5.0 ) ) / 2;

                for ( const int iA : { -1, 1 } )
                    for ( const int iB : { -1, 1 } )
                    {
                        Vertices.push_back( Unit( { double( iA ), 0, iB * dblPhi } ) );
                        Vertices.push_back( Unit( { 0, iB * dblPhi, double( iA ) } ) );
                        Vertices.push_back( Unit( { iB * dblPhi, double( iA ), 0 } ) );
                    }

                using Triangle = std::array<int, 3>;
                std::vector<Triangle> Triangles;

                for ( int iA = 0; iA < 12; ++iA )
                    for ( int iB = iA + 1; iB < 12; ++iB )
                        for ( int iC = iB + 1; iC < 12; ++iC )
                        {
                            if ( Dot( Vertices[iA], Vertices[iB] ) > 0 && Dot( Vertices[iB], Vertices[iC] ) > 0 && Dot( Vertices[iC], Vertices[iA] ) > 0 )
                                Triangles.push_back( { iA, iB, iC } );
                        }

                for ( int iDepth = 0; iDepth < 2; ++iDepth )
                {
                    std::map<std::pair<int, int>, int> Edges;
                    const auto fnMidpoint = [&]( int iA, int iB )
                    {
                        auto [It, bInserted] = Edges.try_emplace( std::minmax( iA, iB ), int( Vertices.size() ) );

                        if ( bInserted )
                            Vertices.push_back( Unit( Vertices[iA] + Vertices[iB] ) );

                        return It->second;
                    };

                    std::vector<Triangle> Next;

                    for ( const auto &[iA, iB, iC] : Triangles )
                    {
                        const int iAb = fnMidpoint( iA, iB );
                        const int iBc = fnMidpoint( iB, iC );
                        const int iCa = fnMidpoint( iC, iA );
                        Next.insert( Next.end(), { { iA, iAb, iCa }, { iAb, iB, iBc }, { iBc, iC, iCa }, { iAb, iBc, iCa } } );
                    }

                    Triangles = std::move( Next );
                }

                return Vertices;
            }();

            return Directions;
        }

        Vec3 Illuminate( Vec3 vecPoint, Vec3 vecNormal, const std::vector<const Light_t *> &Sources, const CShadowGeometry &Shadows, Vec3 vecColor,
                         bool bRefined = false )
        {
            using Hit = CShadowGeometry::Hit;
            const bool bOmnidirectional = vecNormal == Vec3{};
            const auto fnDiffuse = [&]( Vec3 vecDir )
            {
                return bOmnidirectional ? 1.0 : std::max( 0.0, Dot( vecNormal, vecDir ) );
            };

            const Light_t *pSky = nullptr;
            double dblSkyDistance = std::numeric_limits<double>::infinity();

            for ( const auto *pLight : Sources )
            {
                if ( pLight->SourceValue != Source::Sky || pLight->bGlobalSky )
                    continue;

                const auto vecDelta = pLight->vecOrigin - vecPoint;
                const auto dblSquared = Dot( vecDelta, vecDelta );

                if ( dblSquared < dblSkyDistance )
                {
                    dblSkyDistance = dblSquared;
                    pSky = pLight;
                }
            }

            for ( const auto *pLight : Sources )
            {
                if ( pLight->SourceValue == Source::Sky )
                {
                    if ( !pLight->bGlobalSky && pLight != pSky )
                        continue;

                    const auto vecDir = pLight->vecDirection * -1;
                    const double dblIncidence = fnDiffuse( vecDir );

                    if ( dblIncidence > 0 && Shadows.Trace( vecPoint, vecDir, 131072, true ) == Hit::Sky )
                        vecColor = vecColor + pLight->vecEnergy * dblIncidence;

                    if ( Brightest( pLight->vecDiffuse ) <= 0 && Brightest( pLight->vecOppositeDiffuse ) <= 0 )
                        continue;

                    const auto vecIncoming = bOmnidirectional ? Vec3{ 0, 0, 1 } : vecNormal;

                    if ( pLight->bHemisphereSky )
                    {
                        const auto &Sphere = SkyDirections();
                        const size_t nCount = bRefined || pLight->bDetailedSky ? Sphere.size() : 42;
                        double dblWeight = 0;

                        for ( size_t iLoopIndex = 0; iLoopIndex < nCount; ++iLoopIndex )
                        {
                            const double dblCosine = Dot( vecIncoming, Sphere[iLoopIndex] );

                            if ( dblCosine > 0.001 && Shadows.Trace( vecPoint, Sphere[iLoopIndex], 10000, true ) == Hit::Sky )
                                dblWeight += dblCosine;
                        }

                        vecColor = vecColor + pLight->vecDiffuse * ( dblWeight / ( 2 * nCount ) );
                    }
                    else if ( pLight->bModernSky )
                    {
                        static const auto Directions = []
                        {
                            std::array<std::vector<Vec3>, 3> Sets;

                            for ( size_t iSet = 0; iSet < Sets.size(); ++iSet )
                            {
                                const int nCount = std::array{ 12, 64, 256 }[iSet];

                                for ( int iLoopIndex = 0; iLoopIndex < nCount; ++iLoopIndex )
                                {
                                    const double dblZ = 1.0 - 2.0 * ( iLoopIndex + 0.5 ) / nCount;
                                    const double dblRadius = std::sqrt( 1 - dblZ * dblZ );
                                    const double dblAngle = iLoopIndex * 2.399963229728653;
                                    Sets[iSet].push_back( { dblRadius * std::cos( dblAngle ), dblRadius * std::sin( dblAngle ), dblZ } );
                                }
                            }

                            return Sets;
                        }();
                        const auto &Sphere = Directions[pLight->bDetailedSky ? 2 : bRefined ? 1
                                                                                            : 0];

                        for ( const auto vecRay : Sphere )
                        {
                            const double dblWeight = bOmnidirectional ? 0.5 : std::max( 0.0, Dot( vecIncoming, vecRay ) );

                            if ( dblWeight > 0 && Shadows.Trace( vecPoint, vecRay, 131072, true ) == Hit::Sky )
                            {
                                const double dblMix = ( 1 - Dot( vecDir, vecRay ) ) * 0.5;
                                const auto vecDiffuseColor = pLight->vecDiffuse * ( 1 - dblMix ) + pLight->vecOppositeDiffuse * dblMix;
                                vecColor = vecColor + vecDiffuseColor * ( 4 * dblWeight / Sphere.size() );
                            }
                        }
                    }
                    else if ( Shadows.Trace( vecPoint, vecIncoming, 131072, true ) == Hit::Sky )
                    {
                        const auto dblMix = ( 1 - Dot( vecDir, vecIncoming ) ) * 0.5;
                        const auto vecDiffuseColor = pLight->vecDiffuse * ( 1 - dblMix ) + pLight->vecOppositeDiffuse * dblMix;
                        vecColor = vecColor + vecDiffuseColor;
                    }

                    continue;
                }

                const auto vecDelta = pLight->vecOrigin - vecPoint;
                const double dblDistance = Length( vecDelta );

                if ( dblDistance >= pLight->dblRadius || dblDistance < 1e-7 )
                    continue;

                const auto vecDirection = vecDelta * ( 1 / dblDistance );

                if ( pLight->Emitter )
                {
                    const auto dblView = pLight->Emitter->ProjectedArea( vecPoint, vecNormal, 2 );

                    if ( dblView > 0 && Shadows.Trace( vecPoint, vecDirection, dblDistance - 0.125 ) == Hit::Empty )
                        vecColor = vecColor + pLight->vecEnergy * dblView;

                    continue;
                }

                double dblFactor = fnDiffuse( vecDirection );

                if ( pLight->SourceValue == Source::Spot )
                {
                    const double dblAngle = -Dot( vecDirection, pLight->vecDirection );
                    const auto dblPenumbra = dblAngle >= pLight->dblInnerCos ? 1 : std::clamp( ( dblAngle - pLight->dblOuterCos ) / std::max( 1e-8, pLight->dblInnerCos - pLight->dblOuterCos ), 0.0, 1.0 );
                    dblFactor *= std::max( 0.0, dblAngle ) * dblPenumbra;
                }

                if ( pLight->SourceValue == Source::Surface )
                    dblFactor *= std::max( 0.0, -Dot( vecDirection, pLight->vecDirection ) );

                if ( dblFactor <= 0 || Shadows.Trace( vecPoint, vecDirection, dblDistance - 0.5 ) != Hit::Empty )
                    continue;

                const auto dblAttenuation = pLight->dblFade * ( pLight->bLinear ? dblDistance : dblDistance * dblDistance );
                vecColor = vecColor + pLight->vecEnergy * ( dblFactor / std::max( 1.0, dblAttenuation ) );
            }

            return vecColor;
        }

        LightChart_t MakeChart( const CBrush &Brush, const BrushFace_t &Face, const BSPLightFace_t *pCompiled, bool bUseTextureGrid = false )
        {
            LightChart_t Chart;
            const auto vecN = Face.Plane.vecNormal;
            Chart.vecU = Unit( Cross( std::abs( vecN.dblZ ) > 0.9 ? Vec3{ 0, 1, 0 } : Vec3{ 0, 0, 1 }, vecN ) );
            Chart.vecV = Cross( vecN, Chart.vecU );
            const auto vecUVNormal = pCompiled ? Cross( pCompiled->vecU, pCompiled->vecV ) : Vec3{};
            auto vecOffset = Face.Texture.vecOffset;

            if ( pCompiled && std::abs( Dot( vecUVNormal, vecN ) ) > 1e-8 * Length( vecUVNormal ) )
            {
                Chart.bCompiled = true;
                Chart.bTextureGrid = true;
                Chart.vecU = pCompiled->vecU;
                Chart.vecV = pCompiled->vecV;
                vecOffset = pCompiled->vecOffset;
            }
            else if ( bUseTextureGrid && Face.Texture.ValidForNormal( vecN ) )
            {
                Chart.vecU = Face.Texture.vecUAxis * ( 1.0 / Face.Texture.vecScale.dblX );
                Chart.vecV = Face.Texture.vecVAxis * ( 1.0 / Face.Texture.vecScale.dblY );
                Chart.bTextureGrid = true;
            }

            const auto vecStart = Brush.Vertices()[Face.Winding.front()];
            Chart.vecMins = Chart.vecMaxs = { Dot( vecStart, Chart.vecU ), Dot( vecStart, Chart.vecV ) };

            for ( const auto iLoopIndex : Face.Winding )
            {
                const auto vecP = Brush.Vertices()[iLoopIndex];
                const auto dblU = Dot( vecP, Chart.vecU );
                const auto dblV = Dot( vecP, Chart.vecV );
                Chart.vecMins = { std::min( Chart.vecMins.dblX, dblU ), std::min( Chart.vecMins.dblY, dblV ) };
                Chart.vecMaxs = { std::max( Chart.vecMaxs.dblX, dblU ), std::max( Chart.vecMaxs.dblY, dblV ) };
            }

            if ( Chart.bTextureGrid )
            {
                const auto fnAlign = []( double dblX, double dblOffset, bool bHigh )
                {
                    const auto dblV = ( dblX + dblOffset ) / 16;

                    return ( bHigh ? std::ceil( dblV ) : std::floor( dblV ) ) * 16 - dblOffset;
                };

                Chart.vecMins = { fnAlign( Chart.vecMins.dblX, vecOffset.dblX, false ), fnAlign( Chart.vecMins.dblY, vecOffset.dblY, false ) };
                Chart.vecMaxs = { fnAlign( Chart.vecMaxs.dblX, vecOffset.dblX, true ), fnAlign( Chart.vecMaxs.dblY, vecOffset.dblY, true ) };
            }

            return Chart;
        }

        Vec3 OnPolygon( Vec3 vecSample, const CBrush &Brush, const BrushFace_t &Face, Vec3 vecCenter, bool bStockGrid, bool bModernGrid = false )
        {
            bool bOutside = false;
            auto vecNearest = vecCenter;
            auto dblDistance = std::numeric_limits<double>::infinity();

            for ( std::size_t iLoopIndex = 0; iLoopIndex < Face.Winding.size(); ++iLoopIndex )
            {
                const auto vecA = Brush.Vertices()[Face.Winding[iLoopIndex]];
                const auto vecB = Brush.Vertices()[Face.Winding[( iLoopIndex + 1 ) % Face.Winding.size()]];
                const auto vecEdge = vecB - vecA;
                const auto vecSide = Cross( vecEdge, Face.Plane.vecNormal );
                bOutside |= Dot( vecSample - vecA, vecSide ) * Dot( vecCenter - vecA, vecSide ) < -1e-8;
                const auto vecClosest = vecA + vecEdge * std::clamp( Dot( vecSample - vecA, vecEdge ) / std::max( 1e-12, Dot( vecEdge, vecEdge ) ), 0.0, 1.0 );
                const auto dblSquared = Dot( vecSample - vecClosest, vecSample - vecClosest );

                if ( dblSquared < dblDistance )
                {
                    vecNearest = vecClosest;
                    dblDistance = dblSquared;
                }
            }

            const auto vecClamped = bOutside ? vecNearest : vecSample;

            if ( bModernGrid && !bOutside && dblDistance > 0.001 )
                return vecSample + Face.Plane.vecNormal * 0.5;

            if ( bStockGrid )
            {
                const auto vecAxis = Cross( Face.Texture.vecUAxis, Face.Texture.vecVAxis );
                const auto dblProjection = Dot( vecAxis, Face.Plane.vecNormal );
                const auto vecOffset = std::abs( dblProjection ) > 1e-8 ? vecAxis * ( 1 / dblProjection ) : Face.Plane.vecNormal;

                return vecClamped + vecOffset;
            }

            return vecClamped + Unit( vecCenter - vecClamped ) * 0.25 + Face.Plane.vecNormal * 0.5;
        }

        struct LuxelFilter_t
        {
            std::vector<double> Weights;

            explicit LuxelFilter_t( double dblWidth )
            {
                const double dblHalf = dblWidth * 0.5;
                const int iRadius = int( std::ceil( dblHalf - 0.5 ) );

                for ( int iOffset = -iRadius; iOffset <= iRadius; ++iOffset )
                    Weights.push_back( ( std::min( dblHalf, iOffset + 0.5 ) - std::max( -dblHalf, iOffset - 0.5 ) ) / dblWidth );
            }

            Vec3 At( std::span<const Vec3> Samples, int nWidth, int nHeight, int iX, int iY ) const
            {
                Vec3 vecSum;
                const int iRadius = int( Weights.size() / 2 );

                for ( int iDy = -iRadius; iDy <= iRadius; ++iDy )
                {
                    const int iRow = std::clamp( iY + iDy, 0, nHeight - 1 ) * nWidth;

                    for ( int iDx = -iRadius; iDx <= iRadius; ++iDx )
                    {
                        const int iCol = std::clamp( iX + iDx, 0, nWidth - 1 );
                        vecSum = vecSum + Samples[iRow + iCol] * ( Weights[iDy + iRadius] * Weights[iDx + iRadius] );
                    }
                }

                return vecSum;
            }
        };

        struct ModelShadowSampleGrid_t
        {
            Vec2_t vecOrigin;
            float flStep{};
            Vec3 vecWorldU;
            Vec3 vecWorldV;
            const TextureProjection_t *pProjection{};

            ModelShadowSampleGrid_t( const CBrush &Brush, const BrushFace_t &Face, const LightChart_t &Chart,
                                     const CShadowGeometry &Shadows, bool bEnabled, bool bFast,
                                     Vec3 vecPlaneOrigin, Vec3 vecAxisU, Vec3 vecAxisV, Vec3 vecCenter )
            {
                if ( !bEnabled || !Shadows.HasMaskedModels() || !Chart.bTextureGrid )
                    return;

                const auto fnExposedMinimum = [&]( bool bAlongU )
                {
                    const int iStrips = bAlongU ? Chart.nWidth : Chart.nHeight;
                    const int iAcross = bAlongU ? Chart.nHeight : Chart.nWidth;

                    for ( int iLoopIndex = 0; iLoopIndex < iStrips; ++iLoopIndex )
                    {
                        double dblMinimum = std::numeric_limits<double>::infinity();

                        for ( int iInnerIndex = 0; iInnerIndex < iAcross; ++iInnerIndex )
                        {
                            const auto dblU = std::lerp( Chart.vecMins.dblX, Chart.vecMaxs.dblX, double( bAlongU ? iLoopIndex : iInnerIndex ) / ( Chart.nWidth - 1 ) );
                            const auto dblV = std::lerp( Chart.vecMins.dblY, Chart.vecMaxs.dblY, double( bAlongU ? iInnerIndex : iLoopIndex ) / ( Chart.nHeight - 1 ) );
                            const auto vecP = OnPolygon( vecPlaneOrigin + vecAxisU * dblU + vecAxisV * dblV, Brush, Face, vecCenter, false );

                            if ( Shadows.Trace( vecP, Face.Plane.vecNormal, 0.125 ) == CShadowGeometry::Hit::Empty )
                            {
                                const auto vecUV = Face.Texture.Texels( vecP - Face.Plane.vecNormal * 0.5 );
                                dblMinimum = std::min( dblMinimum, bAlongU ? vecUV.dblX : vecUV.dblY );
                            }
                        }

                        if ( std::isfinite( dblMinimum ) )
                            return dblMinimum;
                    }

                    return std::numeric_limits<double>::infinity();
                };

                const auto dblS = fnExposedMinimum( true );

                if ( !std::isfinite( dblS ) )
                    return;

                const auto dblT = fnExposedMinimum( false );

                if ( !std::isfinite( dblT ) )
                    return;

                flStep = bFast ? 16.0f : 16.0f / 3.0f;
                const auto fnStart = [&]( double dblMinimum )
                {
                    return float( ( std::floor( dblMinimum / flStep + 0.49 ) - 0.5 ) * flStep );
                };

                vecOrigin = { fnStart( dblS ), fnStart( dblT ) };
                vecWorldU = vecAxisU;
                vecWorldV = vecAxisV;
                pProjection = &Face.Texture;
            }

            Vec3 Position( Vec3 vecPoint ) const
            {
                if ( !pProjection )
                    return vecPoint;

                const auto vecUV = pProjection->Texels( vecPoint );
                const auto fnDelta = [&]( double dblCoordinate, double dblStart )
                {
                    const auto dblCell = std::round( ( dblCoordinate - dblStart ) / flStep - 0.5 );
                    const double dblCenter = float( dblStart + ( dblCell + 0.5 ) * flStep );

                    return std::abs( dblCenter - dblCoordinate ) < 0.001 ? dblCenter - dblCoordinate : 0.0;
                };

                return vecPoint + vecWorldU * fnDelta( vecUV.dblX, vecOrigin.dblX ) + vecWorldV * fnDelta( vecUV.dblY, vecOrigin.dblY );
            }
        };

        Vec3 FaceCenter( const CBrush &Brush, const BrushFace_t &Face )
        {
            Vec3 vecSum;

            for ( const auto iIndex : Face.Winding )
                vecSum = vecSum + Brush.Vertices()[iIndex];

            return vecSum * ( 1.0 / double( Face.Winding.size() ) );
        }

        bool PackCharts( BakedLighting_t &Baked, int iSide, double dblSpacing, int nLimit = 48 )
        {
            int iX = 0;
            int iY = 1;
            int iRow = 0;

            for ( auto &[ID, Charts] : Baked.Charts )
            {
                for ( auto &Chart : Charts )
                {
                    const auto fnSize = [&]( double dblLength )
                    {
                        return int( std::clamp( std::ceil( dblLength / ( Chart.bTextureGrid ? dblSpacing * 0.5 : dblSpacing ) ) + 1, 2.0, Chart.bCompiled ? 512.0 : double( nLimit ) ) );
                    };

                    Chart.nWidth = fnSize( Chart.vecMaxs.dblX - Chart.vecMins.dblX );
                    Chart.nHeight = fnSize( Chart.vecMaxs.dblY - Chart.vecMins.dblY );

                    if ( Chart.nWidth > iSide || Chart.nHeight >= iSide )
                        return false;

                    if ( iX + Chart.nWidth > iSide )
                    {
                        iY += iRow;
                        iRow = iX = 0;
                    }

                    if ( iY + Chart.nHeight > iSide )
                        return false;

                    Chart.iX = iX;
                    Chart.iY = iY;
                    iX += Chart.nWidth;
                    iRow = std::max( iRow, Chart.nHeight );
                }
            }

            Baked.Atlas = QImage( iSide, iY + iRow, QImage::Format_RGBA8888 );
            Baked.Atlas.fill( Qt::black );

            return !Baked.Atlas.isNull();
        }

        Vec3 Reflectivity( const QImage &Image, const RADSettings_t &Settings, const std::atomic_bool &Canceled );

        double ModernPatchSpacing( const BrushFace_t &Face, double dblChop, const RADSettings_t &Settings )
        {
            if ( !Settings.bTextureScale )
                return dblChop;

            const auto vecNormal = Face.Plane.vecNormal;
            const auto fnSpan = [&]( Vec3 vecAxis, double dblScale )
            {
                return std::abs( dblScale ) / std::max( 1e-8, Length( vecAxis - vecNormal * Dot( vecAxis, vecNormal ) ) );
            };

            return std::max( 1.0, dblChop * std::sqrt( fnSpan( Face.Texture.vecUAxis, Face.Texture.vecScale.dblX ) * fnSpan( Face.Texture.vecVAxis, Face.Texture.vecScale.dblY ) ) );
        }

        bool InteractivePatchBudget( const Scene_t &Scene, const RADSettings_t &Settings )
        {
            if ( !Settings.bModern || !Settings.iBounces || Scene.Solids.size() > 32 || Scene.Lights.size() > 64 )
                return false;

            double dblPatches{};

            for ( const auto &Solid : Scene.Solids )
            {
                for ( const auto &Face : Solid.Brush.Faces() )
                {
                    const auto bEmitting = Scene.TextureLights.contains( FoldedEntityName( Face.Texture.strName ) );
                    const auto dblChop = ModernPatchSpacing( Face, bEmitting ? Settings.dblTexChop : std::max( 128.0, Settings.dblChop ), Settings );
                    const auto vecCenter = FaceCenter( Solid.Brush, Face );
                    double dblArea{};
                    double dblPerimeter{};

                    for ( size_t iLoopIndex = 0; iLoopIndex < Face.Winding.size(); ++iLoopIndex )
                    {
                        const auto vecA = Solid.Brush.Vertices()[Face.Winding[iLoopIndex]] - vecCenter;
                        const auto vecB = Solid.Brush.Vertices()[Face.Winding[( iLoopIndex + 1 ) % Face.Winding.size()]] - vecCenter;
                        dblArea += 0.5 * Length( Cross( vecA, vecB ) );
                        dblPerimeter += Length( vecB - vecA );
                    }

                    dblPatches += 1 + dblPerimeter / ( 2 * dblChop ) + dblArea / ( dblChop * dblChop );

                    if ( dblPatches > 320 )
                        return false;
                }
            }

            return true;
        }

        void AddSurfaceLights( Scene_t &Scene, const TextureLights_t *pTextures, const std::atomic_bool &Canceled )
        {
            if ( pTextures )
                Scene.TextureLights.insert( pTextures->Emission.begin(), pTextures->Emission.end() );

            if ( Scene.TextureLights.empty() )
                return;

            const auto Settings = RADSettings( pTextures ? pTextures->pCompiler.get() : nullptr );
            std::optional<CShadowGeometry> Shadows;
            std::map<std::string, Vec3> Radiances;

            if ( Settings.bModern )
                Shadows.emplace( Scene.Solids );

            const double dblScale = ValveRAD( pTextures ? pTextures->pCompiler.get() : nullptr ) ? 2.0 : 1.0;

            for ( const auto &Solid : Scene.Solids )
            {
                if ( Canceled )
                    return;

                for ( const auto &Face : Solid.Brush.Faces() )
                {
                    const auto Found = Scene.TextureLights.find( FoldedEntityName( Face.Texture.strName ) );

                    if ( Found == Scene.TextureLights.end() )
                        continue;

                    if ( Settings.bModern )
                    {
                        const auto [Material, bInserted] = Radiances.try_emplace( Found->first );

                        if ( bInserted )
                        {
                            const auto Image = pTextures->pMaterials ? pTextures->pMaterials->value( QString::fromStdString( Found->first ) ) : QImage{};
                            const auto vecAlbedo = Reflectivity( Image, Settings, Canceled );
                            const auto vecE = Found->second;
                            Material->second = Vec3{ vecAlbedo.dblX * vecE.dblX, vecAlbedo.dblY * vecE.dblY, vecAlbedo.dblZ * vecE.dblZ } * ( 1 / ( 255 * std::numbers::pi ) );
                        }

                        const auto vecRadiance = Material->second;

                        if ( Brightest( vecRadiance ) <= 0 )
                            continue;

                        const auto vecNormal = Face.Plane.vecNormal;
                        const auto Neighbors = Shadows->Neighbors( Solid, true );
                        SplitLightFace( Solid.Brush, Face, ModernPatchSpacing( Face, Settings.dblTexChop, Settings ), [&]( Vec3 vecCenter, double dblArea, const auto &PolygonValue, const LuxelBounds_t & )
                                        {
                                            Light_t Light;
                                            Light.SourceValue = Source::Surface;
                                            Light.vecOrigin = vecCenter + vecNormal * 0.5;
                                            Light.vecDirection = vecNormal;
                                            Light.vecEnergy = vecRadiance;
                                            Light.dblRadius = std::sqrt( Brightest( vecRadiance ) * dblArea * 25500 );
                                            Light.Emitter.emplace( PolygonValue, vecCenter, vecNormal, dblArea, Settings.bEmitterRange );
                                            Scene.Lights.push_back( std::move( Light ) );

                                            return int( Scene.Lights.size() - 1 );
                                        },
                                        Canceled, false, Neighbors, true );

                        continue;
                    }

                    const auto vecCenter = FaceCenter( Solid.Brush, Face );
                    double dblArea = 0;

                    for ( std::size_t iLoopIndex = 0; iLoopIndex < Face.Winding.size(); ++iLoopIndex )
                    {
                        const auto vecA = Solid.Brush.Vertices()[Face.Winding[iLoopIndex]] - vecCenter;
                        const auto vecB = Solid.Brush.Vertices()[Face.Winding[( iLoopIndex + 1 ) % Face.Winding.size()]] - vecCenter;
                        dblArea += Length( Cross( vecA, vecB ) ) * 0.5;
                    }

                    const auto dblPower = Brightest( Found->second );

                    if ( dblPower > 0 )
                    {
                        Light_t Light;
                        Light.SourceValue = Source::Surface;
                        Light.vecOrigin = vecCenter + Face.Plane.vecNormal;
                        Light.vecDirection = Face.Plane.vecNormal;
                        Light.vecEnergy = Found->second * ( dblScale * dblArea * 0.1 / 255 );
                        Light.dblRadius = std::sqrt( Brightest( Light.vecEnergy ) * 255 );
                        Scene.Lights.push_back( Light );
                    }
                }
            }
        }

        using MatchedPatches = std::map<ObjectID_t, std::vector<std::vector<const BSPLightFace_t *>>>;

        MatchedPatches MatchScene( const Scene_t &Scene, const CBSPLighting &BSP, int &nCount, const std::atomic_bool &Canceled )
        {
            MatchedPatches Found;
            nCount = 0;

            for ( const auto &Solid : Scene.Solids )
            {
                if ( Canceled )
                    return {};

                auto &Faces = Found[Solid.ID];

                for ( const auto &Face : Solid.Brush.Faces() )
                {
                    auto Patches = BSP.Patches( Solid.Brush, Face, Solid.strOwner );

                    if ( !Patches.empty() )
                        ++nCount;

                    Faces.push_back( std::move( Patches ) );
                }
            }

            return Found;
        }

        Vec3 SurfaceColor( const BakedLighting_t &Baked, const QImage &Atlas, const CShadowGeometry::Surface_t &HitValue )
        {
            const auto &Chart = Baked.Charts.at( HitValue.pSolid->ID )[HitValue.iFace];
            const auto vecUV = Baked.Coordinates( &Chart, HitValue.vecPosition );
            const double dblX = std::clamp( vecUV.dblX * Atlas.width() - 0.5, double( Chart.iX ), double( Chart.iX + Chart.nWidth - 1 ) );
            const double dblY = std::clamp( vecUV.dblY * Atlas.height() - 0.5, double( Chart.iY ), double( Chart.iY + Chart.nHeight - 1 ) );
            const auto fnRead = [&]( int iPx, int iPy )
            {
                const auto *pRGB = Atlas.constScanLine( std::min( iPy, Chart.iY + Chart.nHeight - 1 ) ) + 4 * std::min( iPx, Chart.iX + Chart.nWidth - 1 );

                return Vec3{ double( pRGB[0] ), double( pRGB[1] ), double( pRGB[2] ) } * ( 1.0 / 255 );
            };

            const int iA = int( dblX );
            const int iB = int( dblY );
            const auto vecTop = fnRead( iA, iB ) * ( 1 - ( dblX - iA ) ) + fnRead( iA + 1, iB ) * ( dblX - iA );
            const auto vecBottom = fnRead( iA, iB + 1 ) * ( 1 - ( dblX - iA ) ) + fnRead( iA + 1, iB + 1 ) * ( dblX - iA );

            return vecTop * ( 1 - ( dblY - iB ) ) + vecBottom * ( dblY - iB );
        }

        bool SampleModelFloor( BakedLighting_t &Frame, const CShadowGeometry &Shadows, EntityId ID, Vec3 vecPoint )
        {
            CShadowGeometry::Surface_t Floor;

            if ( Shadows.Trace( vecPoint + Vec3{ 0, 0, 1 }, { 0, 0, -1 }, 2048, true, &Floor ) != CShadowGeometry::Hit::Solid )
                return false;

            const auto &Chart = Frame.Charts.at( Floor.pSolid->ID )[Floor.iFace];
            Frame.ModelCoordinates[ID] = Frame.Coordinates( &Chart, Floor.vecPosition );
            Frame.ModelLight[ID] = SurfaceColor( Frame, Frame.Atlas, Floor );

            return true;
        }

        Vec3 Reflectivity( const QImage &Image, const RADSettings_t &Settings, const std::atomic_bool &Canceled )
        {
            if ( Settings.bNeutralReflectance )
                return { 0.4, 0.4, 0.4 };

            if ( Image.isNull() )
                return { 0.4, 0.4, 0.4 };

            Vec3 vecSum;

            if ( Settings.bModern )
            {
                std::array<double, 256> ComponentValue;

                for ( size_t iLoopIndex = 0; iLoopIndex < ComponentValue.size(); ++iLoopIndex )
                    ComponentValue[iLoopIndex] = std::pow( iLoopIndex / 255.0, Settings.dblReflectGamma );

                const auto RGBAValue = Image.convertToFormat( QImage::Format_RGBA8888 );

                for ( int iY = 0; iY < RGBAValue.height(); ++iY )
                {
                    if ( Canceled )
                        return {};

                    const auto *pPixel = RGBAValue.constScanLine( iY );

                    for ( int iX = 0; iX < RGBAValue.width(); ++iX, pPixel += 4 )
                    {
                        if ( !pPixel[3] )
                            continue;

                        vecSum = vecSum + Vec3{ ComponentValue[pPixel[0]], ComponentValue[pPixel[1]], ComponentValue[pPixel[2]] } * ( pPixel[3] / 255.0 );
                    }
                }

                return vecSum * ( Settings.dblReflectScale / ( double( RGBAValue.width() ) * RGBAValue.height() ) );
            }

            const int iW = std::min( Image.width(), 32 );
            const int iH = std::min( Image.height(), 32 );

            for ( int iInnerIndex = 0; iInnerIndex < iH; ++iInnerIndex )
            {
                for ( int iLoopIndex = 0; iLoopIndex < iW; ++iLoopIndex )
                {
                    const auto C = Image.pixelColor( ( 2 * iLoopIndex + 1 ) * Image.width() / ( 2 * iW ), ( 2 * iInnerIndex + 1 ) * Image.height() / ( 2 * iH ) );
                    vecSum = vecSum + Vec3{ std::pow( C.redF(), Settings.dblReflectGamma ), std::pow( C.greenF(), Settings.dblReflectGamma ),
                                            std::pow( C.blueF(), Settings.dblReflectGamma ) } *
                                          C.alphaF();
                }
            }

            return vecSum * ( Settings.dblReflectScale / ( iW * iH ) );
        }

        class CLightEncoding
        {
        public:
            CLightEncoding( const LightGamma_t &Gamma, const RADSettings_t &Settings, bool bRaw = false )
                : m_Style( StyleZeroTransfer( Gamma ) ), m_dblGamma( Settings.dblGamma ), m_dblScale( Settings.dblScale ), m_bStock( Settings.bNeutralReflectance ),
                  m_dblLimit( Settings.dblLimiter < 0 ? std::numeric_limits<double>::infinity() : std::pow( Settings.dblLimiter / 255, 1 / m_dblGamma ) ),
                  m_bClassic( Gamma.bClassicPreview )
            {
                if ( bRaw )
                    std::iota( m_Style.begin(), m_Style.end(), 0 );
            }

            Vec3 operator()( Vec3 vecLinear ) const
            {
                if ( m_bClassic )
                    return { PackClassicRadiance( vecLinear.dblX ), PackClassicRadiance( vecLinear.dblY ), PackClassicRadiance( vecLinear.dblZ ) };

                vecLinear = vecLinear * m_dblScale;
                const double dblPeak = Brightest( vecLinear );

                if ( dblPeak > m_dblLimit )
                    vecLinear = vecLinear * ( m_dblLimit / dblPeak );

                const auto fnChannel = [&]( double dblValue )
                {
                    const double dblLevel = std::clamp( dblValue, 0.0, 1.0 );
                    const auto iEncoded = m_bStock ? long( 256 * std::pow( dblLevel * ( 255.0 / 256 ), m_dblGamma ) ) : std::lround( 255 * std::pow( dblLevel, m_dblGamma ) );

                    return m_Style[std::clamp( iEncoded, 0L, 255L )] / 255.0;
                };

                return { fnChannel( vecLinear.dblX ), fnChannel( vecLinear.dblY ), fnChannel( vecLinear.dblZ ) };
            }

        private:
            std::array<unsigned char, 256> m_Style;
            double m_dblGamma;
            double m_dblScale;
            bool m_bStock;
            double m_dblLimit;
            bool m_bClassic;
        };

        struct LightSample_t
        {
            Vec3 vecPoint;
            qsizetype iPixel;
        };

        struct Radiosity_t
        {
            std::map<ObjectID_t, std::vector<PatchFace_t>> Faces;
            std::vector<LightPatch_t> Mesh;
        };

        Radiosity_t SolveIndirect( const Scene_t &Scene, const CShadowGeometry &Shadows, const TextureLights_t *pTextures,
                                   const RADSettings_t &Settings, const std::atomic_bool &Canceled );

        struct ReflectedSample_t
        {
            size_t iFace;
            size_t iSample;
        };

        struct PreviewFace_t
        {
            Vec3 vecNormal;
            Vec3 vecReflectance;
            LightChart_t Chart;
            size_t iFirst{};
            std::vector<ReflectedSample_t> Incident;
        };

        template <class Work>
        void ParallelLightRows( size_t nCount, const std::atomic_bool &Canceled, const Work &fnWork )
        {
            std::atomic_size_t Next{};
            const auto fnRun = [&]
            {
                while ( !Canceled.load( std::memory_order_relaxed ) )
                {
                    const auto iFirst = Next.fetch_add( 8, std::memory_order_relaxed );

                    if ( iFirst >= nCount )
                        break;

                    for ( size_t iLoopIndex = iFirst; iLoopIndex < std::min( nCount, iFirst + 8 ); ++iLoopIndex )
                        fnWork( iLoopIndex );
                }
            };

            const int iWorkers = std::min( int( ( nCount + 31 ) / 32 ), std::clamp( QThread::idealThreadCount() / 2, 1, 6 ) );
            std::vector<std::jthread> Threads;

            for ( int iLoopIndex = 1; iLoopIndex < iWorkers; ++iLoopIndex )
                Threads.emplace_back( fnRun );

            fnRun();
        }

        struct InteractiveGeometry_t
        {
            explicit InteractiveGeometry_t( const Scene_t &Scene )
                : Solids( Scene.Solids ), Shadows( Solids )
            {
            }

            std::vector<Solid_t> Solids;
            CShadowGeometry Shadows;
            BakedLighting_t Layout;
            std::vector<size_t> FirstFace;
            std::vector<PreviewFace_t> Faces;
            std::vector<LightSample_t> Samples;
        };

        constexpr int HEMISPHERE_SAMPLES = 12;

        std::shared_ptr<InteractiveGeometry_t> PreviewGeometry( const Scene_t &Scene, const TextureLights_t *pTextures,
                                                                const RADSettings_t &Settings, const std::atomic_bool &Canceled )
        {
            auto pMesh = std::make_shared<InteractiveGeometry_t>( Scene );
            const bool bFineGrid = Scene.Solids.size() <= 32;

            for ( const auto &Solid : pMesh->Solids )
            {
                if ( Canceled )
                    return {};

                auto &Charts = pMesh->Layout.Charts[Solid.ID];

                for ( const auto &Face : Solid.Brush.Faces() )
                    Charts.push_back( MakeChart( Solid.Brush, Face, nullptr, bFineGrid ) );
            }

            int iSide = 256;
            double dblSpacing = bFineGrid ? 32 : 80;

            while ( !PackCharts( pMesh->Layout, iSide, dblSpacing, bFineGrid ? 32 : 8 ) )
            {
                if ( iSide < 4096 )
                    iSide *= 2;
                else if ( dblSpacing < 1048576 )
                    dblSpacing *= 2;
                else
                    return {};
            }

            std::map<std::string, Vec3> Reflectance;
            size_t nSamples = 0;

            for ( const auto &Solid : pMesh->Solids )
            {
                pMesh->FirstFace.push_back( pMesh->Faces.size() );
                const auto &Charts = pMesh->Layout.Charts.at( Solid.ID );

                for ( size_t iLoopIndex = 0; iLoopIndex < Charts.size(); ++iLoopIndex )
                {
                    const auto &Face = Solid.Brush.Faces()[iLoopIndex];
                    const auto strName = FoldedEntityName( Face.Texture.strName );
                    auto [Material, bInserted] = Reflectance.try_emplace( strName );

                    if ( bInserted && !Solid.Sky[iLoopIndex] && strName != "null" && strName != "origin" && strName != "skip" && strName != "hint" && strName != "clip" )
                    {
                        const auto Image = pTextures && pTextures->pMaterials ? pTextures->pMaterials->value( QString::fromStdString( strName ) ) : QImage{};
                        Material->second = Reflectivity( Image, Settings, Canceled );
                    }

                    pMesh->Faces.push_back( { Face.Plane.vecNormal, Material->second, Charts[iLoopIndex], nSamples, {} } );
                    nSamples += size_t( Charts[iLoopIndex].nWidth ) * Charts[iLoopIndex].nHeight;
                }
            }

            pMesh->Samples.resize( nSamples );
            const auto iStride = pMesh->Layout.Atlas.bytesPerLine();
            ParallelLightRows( pMesh->Solids.size(), Canceled, [&]( size_t iS )
                               {
                                   const auto &Solid = pMesh->Solids[iS];

                                   for ( size_t iLoopIndex = 0; iLoopIndex < Solid.Brush.Faces().size(); ++iLoopIndex )
                                   {
                                       const auto &Face = Solid.Brush.Faces()[iLoopIndex];
                                       auto &Out = pMesh->Faces[pMesh->FirstFace[iS] + iLoopIndex];
                                       const auto &Chart = Out.Chart;
                                       const auto vecCenter = FaceCenter( Solid.Brush, Face );
                                       const auto vecUVNormal = Cross( Chart.vecU, Chart.vecV );
                                       const auto dblInverseDet = 1.0 / Dot( vecUVNormal, Out.vecNormal );
                                       const auto vecAxisU = Cross( Chart.vecV, Out.vecNormal ) * dblInverseDet;
                                       const auto vecAxisV = Cross( Out.vecNormal, Chart.vecU ) * dblInverseDet;
                                       const auto vecPlaneOrigin = vecUVNormal * ( Face.Plane.dblDistance * dblInverseDet );
                                       const ModelShadowSampleGrid_t ShadowGrid( Solid.Brush, Face, Chart, pMesh->Shadows, Settings.bModern, Settings.bFast,
                                                                                 vecPlaneOrigin, vecAxisU, vecAxisV, vecCenter );

                                       for ( int iY = 0; iY < Chart.nHeight; ++iY )
                                       {
                                           for ( int iX = 0; iX < Chart.nWidth; ++iX )
                                           {
                                               const auto dblU = std::lerp( Chart.vecMins.dblX, Chart.vecMaxs.dblX, double( iX ) / ( Chart.nWidth - 1 ) );
                                               const auto dblV = std::lerp( Chart.vecMins.dblY, Chart.vecMaxs.dblY, double( iY ) / ( Chart.nHeight - 1 ) );
                                               const auto vecP = vecPlaneOrigin + vecAxisU * dblU + vecAxisV * dblV;
                                               pMesh->Samples[Out.iFirst + iY * Chart.nWidth + iX] = { OnPolygon( ShadowGrid.Position( vecP ), Solid.Brush, Face, vecCenter, Settings.bNeutralReflectance, Settings.bModern ),
                                                                                                       ( Chart.iY + iY ) * iStride + 4 * ( Chart.iX + iX ) };
                                           }
                                       }

                                       if ( !Settings.iBounces || !Solid.bCasts || Solid.Sky[iLoopIndex] )
                                           continue;

                                       const auto vecOrigin = vecCenter + Out.vecNormal * 0.5;
                                       const auto vecTangent = Unit( vecAxisU );
                                       const auto vecBitangent = Cross( Out.vecNormal, vecTangent );

                                       for ( int iRay = 0; iRay < HEMISPHERE_SAMPLES; ++iRay )
                                       {
                                           const double dblR2 = ( iRay + 0.5 ) / HEMISPHERE_SAMPLES;
                                           const double dblTheta = iRay * 2.399963229728653;
                                           const auto vecDir = Out.vecNormal * std::sqrt( 1 - dblR2 ) +
                                                               ( vecTangent * std::cos( dblTheta ) + vecBitangent * std::sin( dblTheta ) ) * std::sqrt( dblR2 );
                                           CShadowGeometry::Surface_t HitValue;

                                           if ( pMesh->Shadows.Trace( vecOrigin, vecDir, 8192, true, &HitValue ) != CShadowGeometry::Hit::Solid )
                                               continue;

                                           const auto iIndex = pMesh->FirstFace[HitValue.pSolid - pMesh->Solids.data()] + HitValue.iFace;
                                           const auto &Target = pMesh->Faces[iIndex];

                                           if ( Dot( Target.vecNormal, vecDir ) >= 0 || iIndex == pMesh->FirstFace[iS] + iLoopIndex )
                                               continue;

                                           const auto fnCoord = []( double dblPosition, double dblLo, double dblHi, int nSize )
                                           {
                                               return int( std::lround( ( nSize - 1 ) * std::clamp( ( dblPosition - dblLo ) / std::max( dblHi - dblLo, 1e-8 ), 0.0, 1.0 ) ) );
                                           };

                                           const auto &C = Target.Chart;
                                           const auto iX = fnCoord( Dot( HitValue.vecPosition, C.vecU ), C.vecMins.dblX, C.vecMaxs.dblX, C.nWidth );
                                           const auto iY = fnCoord( Dot( HitValue.vecPosition, C.vecV ), C.vecMins.dblY, C.vecMaxs.dblY, C.nHeight );
                                           Out.Incident.push_back( { iIndex, Target.iFirst + iY * C.nWidth + iX } );
                                       }
                                   }
                               } );

            return Canceled ? nullptr : pMesh;
        }
    }

    struct InteractiveLighting_t
    {
        std::shared_ptr<const InteractiveGeometry_t> pMesh;
        std::shared_ptr<const BakedLighting_t> pFrame;
        std::vector<Light_t> Lights;
        std::vector<Vec3> Direct;
        Vec3 vecAmbient;
        std::map<std::string, std::shared_ptr<const InteractiveLighting_t>> StyleHistory;
    };

    struct LightmapAnimation_t
    {
        struct Sample_t
        {
            int iAtlasX;
            int iAtlasY;
            LightmapTap_t Tap;
        };

        struct Patch_t
        {
            std::shared_ptr<const StyledLightmap_t> pLight;
            QPoint Origin;
            std::vector<Sample_t> Samples;
        };

        explicit LightmapAnimation_t( const LightGamma_t &Gamma )
            : Transfer( Gamma )
        {
        }

        LightTransfer_t Transfer;
        std::vector<Patch_t> Patches;
        std::set<std::string> Patterns;
        std::set<std::pair<ObjectID_t, size_t>> Faces;
        std::shared_ptr<const LightmapAnimation_t> pPrevious;
        std::shared_ptr<const LightmapAnimation_t> pProjected;
        QImage ProjectedAtlas;
        std::vector<Sample_t> ProjectionValue;

        void ProjectFrom( const BakedLighting_t &SourceValue )
        {
            pProjected = SourceValue.pAnimation;
            ProjectedAtlas = SourceValue.Atlas;

            if ( pProjected )
                Patterns.insert( pProjected->Patterns.begin(), pProjected->Patterns.end() );
        }

        static LightmapTap_t Locate( const BakedLighting_t &SourceValue, const LightChart_t &Chart, Vec3 vecPoint )
        {
            const auto vecUV = SourceValue.Coordinates( &Chart, vecPoint );
            const double dblX = std::clamp( vecUV.dblX * SourceValue.Atlas.width() - 0.5, double( Chart.iX ), double( Chart.iX + Chart.nWidth - 1 ) );
            const double dblY = std::clamp( vecUV.dblY * SourceValue.Atlas.height() - 0.5, double( Chart.iY ), double( Chart.iY + Chart.nHeight - 1 ) );

            return { int( dblX ), int( dblY ), float( dblX - int( dblX ) ), float( dblY - int( dblY ) ) };
        }

        size_t Add( std::shared_ptr<const StyledLightmap_t> pLight, QPoint Origin = {} )
        {
            for ( const auto &Layer : pLight->Layers )
                if ( AnimatedPattern( Layer.strPattern ) )
                    Patterns.insert( Layer.strPattern );

            Patches.push_back( { std::move( pLight ), Origin, {} } );

            return Patches.size() - 1;
        }

        void Paint( QImage &Frame, qint64 iTick ) const
        {
            if ( pPrevious )
                pPrevious->Paint( Frame, iTick );

            for ( const auto &Patch : Patches )
            {
                const auto &Map = *Patch.pLight;
                const auto Colors = Map.Colors( Transfer, iTick );

                if ( Patch.Samples.empty() )
                {
                    for ( int iY = 0; iY < Map.nHeight; ++iY )
                    {
                        auto *pDest = Frame.scanLine( Patch.Origin.y() + iY ) + 4 * Patch.Origin.x();

                        for ( int iX = 0; iX < Map.nWidth; ++iX, pDest += 4 )
                            std::copy_n( Colors[size_t( iY ) * Map.nWidth + iX].data(), 3, pDest );
                    }
                }
                else
                {
                    for ( const auto &Sample : Patch.Samples )
                    {
                        const auto vecC = Sample.Tap.Sample( Colors, Map.nWidth, Map.nHeight );
                        auto *pDest = Frame.scanLine( Sample.iAtlasY ) + 4 * Sample.iAtlasX;
                        pDest[0] = uchar( std::lround( 255 * vecC.dblX ) );
                        pDest[1] = uchar( std::lround( 255 * vecC.dblY ) );
                        pDest[2] = uchar( std::lround( 255 * vecC.dblZ ) );
                    }
                }
            }

            if ( ProjectionValue.empty() )
                return;

            QImage From = ProjectedAtlas;

            if ( pProjected )
                pProjected->Paint( From, iTick );

            for ( const auto &Dest : ProjectionValue )
            {
                const auto &P = Dest.Tap;
                const auto *pA = From.constScanLine( P.iY ) + 4 * P.iX;
                const auto *pB = From.constScanLine( std::min( P.iY + 1, From.height() - 1 ) ) + 4 * P.iX;
                const int iDx = P.iX + 1 < From.width() ? 4 : 0;
                auto *pOut = Frame.scanLine( Dest.iAtlasY ) + 4 * Dest.iAtlasX;

                for ( int iC = 0; iC < 3; ++iC )
                    pOut[iC] = uchar( std::lround( std::lerp( std::lerp( float( pA[iC] ), float( pA[iC + iDx] ), P.flFx ),
                                                              std::lerp( float( pB[iC] ), float( pB[iC + iDx] ), P.flFx ), P.flFy ) ) );
            }
        }
    };

    namespace
    {
        std::shared_ptr<BakedLighting_t> InteractiveBake( const Scene_t &Scene, DocumentVersion_t Version,
                                                          const TextureLights_t *pTextures, std::shared_ptr<const InteractiveLighting_t> &pHistory,
                                                          const std::atomic_bool &Canceled, bool bRaw = false )
        {
            const auto Settings = RADSettings( pTextures ? pTextures->pCompiler.get() : nullptr );
            const bool bReuse = pHistory && pHistory->pMesh->Solids == Scene.Solids;
            auto pNext = std::make_shared<InteractiveLighting_t>();
            pNext->pMesh = bReuse ? pHistory->pMesh : PreviewGeometry( Scene, pTextures, Settings, Canceled );

            if ( !pNext->pMesh || Canceled )
                return {};

            const auto &Mesh = *pNext->pMesh;
            pNext->vecAmbient = Scene.vecAmbient;
            pNext->Lights = Scene.Lights;
            std::vector<const Light_t *> Added;
            std::vector<const Light_t *> Removed;

            if ( bReuse )
            {
                std::vector<bool> Used( pNext->Lights.size() );

                for ( const auto &Old : pHistory->Lights )
                {
                    size_t iLoopIndex = 0;

                    while ( iLoopIndex < Used.size() && ( Used[iLoopIndex] || pNext->Lights[iLoopIndex] != Old ) )
                        ++iLoopIndex;

                    if ( iLoopIndex < Used.size() )
                        Used[iLoopIndex] = true;
                    else
                        Removed.push_back( &Old );
                }

                for ( size_t iLoopIndex = 0; iLoopIndex < Used.size(); ++iLoopIndex )
                    if ( !Used[iLoopIndex] )
                        Added.push_back( &pNext->Lights[iLoopIndex] );
            }

            const auto fnSky = []( const Light_t *pLamp )
            {
                return pLamp->SourceValue == Source::Sky;
            };

            const bool bDelta = bReuse && !std::ranges::any_of( Removed, fnSky ) && !std::ranges::any_of( Added, fnSky );

            if ( !bDelta )
            {
                Removed.clear();
                Added.clear();

                for ( const auto &Lamp : pNext->Lights )
                    Added.push_back( &Lamp );
            }

            pNext->Direct.resize( Mesh.Samples.size() );
            ParallelLightRows( Mesh.Solids.size(), Canceled, [&]( size_t iS )
                               {
                                   const auto &Solid = Mesh.Solids[iS];
                                   const auto fnInBrush = [&]( const std::vector<const Light_t *> &Sources )
                                   {
                                       std::vector<const Light_t *> Local;

                                       for ( const auto *pLamp : Sources )
                                           if ( InRange( *pLamp, Solid.Brush.Bounds() ) )
                                               Local.push_back( pLamp );

                                       return Local;
                                   };

                                   const auto Plus = fnInBrush( Added );
                                   const auto Minus = fnInBrush( Removed );

                                   for ( size_t iLoopIndex = 0; iLoopIndex < Solid.Brush.Faces().size(); ++iLoopIndex )
                                   {
                                       const auto &F = Mesh.Faces[Mesh.FirstFace[iS] + iLoopIndex];

                                       for ( size_t iInnerIndex = F.iFirst; iInnerIndex < F.iFirst + size_t( F.Chart.nWidth ) * F.Chart.nHeight; ++iInnerIndex )
                                       {
                                           auto vecColor = bDelta ? pHistory->Direct[iInnerIndex] + Scene.vecAmbient - pHistory->vecAmbient : Scene.vecAmbient;
                                           const auto vecP = Mesh.Samples[iInnerIndex].vecPoint;

                                           if ( !Minus.empty() )
                                               vecColor = vecColor - Illuminate( vecP, F.vecNormal, Minus, Mesh.Shadows, {} );

                                           if ( !Plus.empty() )
                                               vecColor = Illuminate( vecP, F.vecNormal, Plus, Mesh.Shadows, vecColor );

                                           pNext->Direct[iInnerIndex] = { std::max( vecColor.dblX, 0.0 ), std::max( vecColor.dblY, 0.0 ), std::max( vecColor.dblZ, 0.0 ) };
                                       }
                                   }
                               } );

            if ( Canceled )
                return {};

            const bool bPatchBounce = InteractivePatchBudget( Scene, Settings );
            const auto Radiosity = bPatchBounce ? SolveIndirect( Scene, Mesh.Shadows, pTextures, Settings, Canceled ) : Radiosity_t{};
            std::vector<Vec3> Reflected( Mesh.Faces.size() );
            std::vector<Vec3> Previous( Mesh.Faces.size() );

            for ( int iBounce = 0; !bPatchBounce && iBounce < std::min( 4, Settings.iBounces ); ++iBounce )
            {
                for ( size_t iLoopIndex = 0; iLoopIndex < Mesh.Faces.size(); ++iLoopIndex )
                {
                    Vec3 vecIncoming;

                    for ( const auto &HitValue : Mesh.Faces[iLoopIndex].Incident )
                    {
                        const auto vecC = pNext->Direct[HitValue.iSample] + Previous[HitValue.iFace];
                        const auto vecR = Mesh.Faces[HitValue.iFace].vecReflectance;
                        vecIncoming = vecIncoming + Vec3{ vecC.dblX * vecR.dblX, vecC.dblY * vecR.dblY, vecC.dblZ * vecR.dblZ };
                    }

                    Reflected[iLoopIndex] = vecIncoming * ( 1.0 / HEMISPHERE_SAMPLES );
                }

                Previous.swap( Reflected );
            }

            auto pResult = std::make_shared<BakedLighting_t>( Mesh.Layout );
            pResult->KindValue = LightingFrameKind::Interactive;
            const auto Gamma = pTextures ? pTextures->Gamma : LightGamma_t{};
            pResult->dblTextureGamma = Gamma.dblTexture / Gamma.dblGamma;
            pResult->dblOverbright = Gamma.MaterialModulation();
            pResult->Version = Version;
            const CLightEncoding Encode( Gamma, Settings, bRaw );
            const LuxelFilter_t Filter( Settings.dblBlur );
            auto *pPixels = pResult->Atlas.bits();
            ParallelLightRows( Mesh.Solids.size(), Canceled, [&]( size_t iS )
                               {
                                   const auto &Solid = Mesh.Solids[iS];
                                   const auto Indirect = Radiosity.Faces.find( Solid.ID );

                                   for ( size_t iLoopIndex = 0; iLoopIndex < Solid.Brush.Faces().size(); ++iLoopIndex )
                                   {
                                       const auto iIndex = Mesh.FirstFace[iS] + iLoopIndex;
                                       const auto &F = Mesh.Faces[iIndex];
                                       Vec3 vecGlow;

                                       if ( const auto Found = Scene.TextureLights.find( FoldedEntityName( Solid.Brush.Faces()[iLoopIndex].Texture.strName ) ); Found != Scene.TextureLights.end() )
                                           vecGlow = Found->second * ( 1 / ( Settings.bModern ? 255.0 : std::max( 255.0, Brightest( Found->second ) ) ) );

                                       for ( size_t iInnerIndex = F.iFirst; iInnerIndex < F.iFirst + size_t( F.Chart.nWidth ) * F.Chart.nHeight; ++iInnerIndex )
                                       {
                                           const auto iCell = iInnerIndex - F.iFirst;
                                           const auto vecDirect = Filter.Weights.size() > 1 && F.Chart.bTextureGrid ? Filter.At( std::span( pNext->Direct ).subspan( F.iFirst ), F.Chart.nWidth, F.Chart.nHeight,
                                                                                                                                 int( iCell % F.Chart.nWidth ), int( iCell / F.Chart.nWidth ) )
                                                                                                                    : pNext->Direct[iInnerIndex];
                                           const auto vecC = vecDirect + ( Indirect != Radiosity.Faces.end() ? Indirect->second[iLoopIndex].Indirect( Mesh.Samples[iInnerIndex].vecPoint, Radiosity.Mesh ) : Previous[iIndex] );
                                           const auto vecRGB = Encode( Settings.bModern ? vecC + vecGlow : Vec3{ std::max( vecC.dblX, vecGlow.dblX ), std::max( vecC.dblY, vecGlow.dblY ), std::max( vecC.dblZ, vecGlow.dblZ ) } );
                                           auto *pPixel = pPixels + Mesh.Samples[iInnerIndex].iPixel;
                                           pPixel[0] = uchar( std::lround( 255 * vecRGB.dblX ) );
                                           pPixel[1] = uchar( std::lround( 255 * vecRGB.dblY ) );
                                           pPixel[2] = uchar( std::lround( 255 * vecRGB.dblZ ) );
                                       }
                                   }
                               } );

            if ( Canceled )
                return {};

            for ( const auto &[ID, vecPosition] : Scene.Models )
                SampleModelFloor( *pResult, Mesh.Shadows, ID, vecPosition );

            pNext->pFrame = pResult;
            pHistory = std::move( pNext );

            return pResult;
        }

        std::shared_ptr<BakedLighting_t> RelightDetail( const BakedLighting_t &Base, const InteractiveLighting_t &Before,
                                                        const InteractiveLighting_t &After, const std::map<EntityId, Vec3> &Models,
                                                        const std::atomic_bool &Canceled )
        {
            const auto &Mesh = *After.pMesh;
            const auto &Old = Before.pFrame->Atlas;
            const auto &Changed = After.pFrame->Atlas;
            auto pResult = std::make_shared<BakedLighting_t>( Base );
            pResult->KindValue = LightingFrameKind::Interactive;
            pResult->strBakeNotes.clear();
            pResult->Version = After.pFrame->Version;
            pResult->iCompiledFaces = 0;
            pResult->ModelLight = After.pFrame->ModelLight;
            pResult->ModelCoordinates.clear();
            auto *pOut = pResult->Atlas.bits();
            const auto iStride = pResult->Atlas.bytesPerLine();
            const auto &DetailedCharts = Base.Charts;
            const bool bStyled = Base.pAnimation || Before.pFrame->pAnimation || After.pFrame->pAnimation;
            std::shared_ptr<LightmapAnimation_t> pAnimation;
            std::vector<std::vector<LightmapAnimation_t::Sample_t>> Projections;
            std::vector<std::vector<size_t>> Replaced;
            std::set<std::string> Dynamic;

            if ( bStyled )
            {
                pAnimation = std::make_shared<LightmapAnimation_t>( LightGamma_t{} );
                pAnimation->pPrevious = Base.pAnimation;

                if ( Base.pAnimation )
                {
                    pAnimation->Faces = Base.pAnimation->Faces;
                    pAnimation->Patterns = Base.pAnimation->Patterns;
                }

                pAnimation->ProjectFrom( *After.pFrame );
                Projections.resize( Mesh.Solids.size() );
                Replaced.resize( Mesh.Solids.size() );

                for ( const auto &[strP, pH] : Before.StyleHistory )
                    if ( AnimatedPattern( strP ) )
                        Dynamic.insert( strP );

                for ( const auto &[strP, pH] : After.StyleHistory )
                    if ( AnimatedPattern( strP ) )
                        Dynamic.insert( strP );
            }

            ParallelLightRows( Mesh.Solids.size(), Canceled, [&]( size_t iS )
                               {
                                   const auto &Solid = Mesh.Solids[iS];
                                   const auto &Charts = DetailedCharts.at( Solid.ID );

                                   for ( size_t iLoopIndex = 0; iLoopIndex < Charts.size(); ++iLoopIndex )
                                   {
                                       const auto &F = Mesh.Faces[Mesh.FirstFace[iS] + iLoopIndex];
                                       const auto &Coarse = F.Chart;
                                       const auto fnAnimated = [&]( const BakedLighting_t &Frame )
                                       {
                                           return Frame.pAnimation && Frame.pAnimation->Faces.contains( { Solid.ID, iLoopIndex } );
                                       };

                                       const bool bAnimatedFace = bStyled && ( fnAnimated( Base ) || fnAnimated( *Before.pFrame ) || fnAnimated( *After.pFrame ) );
                                       bool bDiffers = false;

                                       for ( int iY = 0; iY < Coarse.nHeight && !bDiffers; ++iY )
                                       {
                                           const auto *pA = Old.constScanLine( Coarse.iY + iY ) + 4 * Coarse.iX;
                                           const auto *pB = Changed.constScanLine( Coarse.iY + iY ) + 4 * Coarse.iX;
                                           bDiffers = std::memcmp( pA, pB, size_t( 4 ) * Coarse.nWidth ) != 0;
                                       }

                                       if ( bAnimatedFace && !bDiffers )
                                       {
                                           for ( const auto &strPattern : Dynamic )
                                           {
                                               const auto A = Before.StyleHistory.find( strPattern );
                                               const auto B = After.StyleHistory.find( strPattern );

                                               for ( int iY = 0; iY < Coarse.nHeight && !bDiffers; ++iY )
                                               {
                                                   const auto *pLeft = A == Before.StyleHistory.end() ? nullptr : A->second->pFrame->Atlas.constScanLine( Coarse.iY + iY ) + 4 * Coarse.iX;
                                                   const auto *pRight = B == After.StyleHistory.end() ? nullptr : B->second->pFrame->Atlas.constScanLine( Coarse.iY + iY ) + 4 * Coarse.iX;

                                                   for ( int iX = 0; iX < Coarse.nWidth * 4 && !bDiffers; ++iX )
                                                       if ( iX % 4 != 3 )
                                                           bDiffers = ( pLeft ? pLeft[iX] : 0 ) != ( pRight ? pRight[iX] : 0 );
                                               }

                                               if ( bDiffers )
                                                   break;
                                           }
                                       }

                                       if ( !bDiffers )
                                           continue;

                                       if ( bAnimatedFace )
                                           Replaced[iS].push_back( iLoopIndex );

                                       const auto &Chart = Charts[iLoopIndex];
                                       const auto &Face = Solid.Brush.Faces()[iLoopIndex];
                                       const double dblDet = Dot( Cross( Chart.vecU, Chart.vecV ), F.vecNormal );
                                       const auto vecU = Cross( Chart.vecV, F.vecNormal ) * ( 1 / dblDet );
                                       const auto vecV = Cross( F.vecNormal, Chart.vecU ) * ( 1 / dblDet );
                                       const auto vecOrigin = Cross( Chart.vecU, Chart.vecV ) * ( Face.Plane.dblDistance / dblDet ) + vecU * Chart.vecMins.dblX + vecV * Chart.vecMins.dblY;
                                       const auto vecDu = vecU * ( ( Chart.vecMaxs.dblX - Chart.vecMins.dblX ) / ( Chart.nWidth - 1 ) );
                                       const auto vecDv = vecV * ( ( Chart.vecMaxs.dblY - Chart.vecMins.dblY ) / ( Chart.nHeight - 1 ) );
                                       const double dblSx = ( Coarse.nWidth - 1 ) / std::max( 1e-8, Coarse.vecMaxs.dblX - Coarse.vecMins.dblX );
                                       const double dblSy = ( Coarse.nHeight - 1 ) / std::max( 1e-8, Coarse.vecMaxs.dblY - Coarse.vecMins.dblY );

                                       for ( int iY = 0; iY < Chart.nHeight; ++iY )
                                       {
                                           auto *pPixel = pOut + ( Chart.iY + iY ) * iStride + 4 * Chart.iX;
                                           auto vecPoint = vecOrigin + vecDv * iY;

                                           for ( int iX = 0; iX < Chart.nWidth; ++iX, vecPoint = vecPoint + vecDu, pPixel += 4 )
                                           {
                                               const double dblTx = std::clamp( ( Dot( Coarse.vecU, vecPoint ) - Coarse.vecMins.dblX ) * dblSx, 0.0, double( Coarse.nWidth - 1 ) );
                                               const double dblTy = std::clamp( ( Dot( Coarse.vecV, vecPoint ) - Coarse.vecMins.dblY ) * dblSy, 0.0, double( Coarse.nHeight - 1 ) );
                                               const int iX0 = int( dblTx );
                                               const int iY0 = int( dblTy );

                                               if ( bAnimatedFace )
                                                   Projections[iS].push_back( { Chart.iX + iX, Chart.iY + iY, { Coarse.iX + iX0, Coarse.iY + iY0, float( dblTx - iX0 ), float( dblTy - iY0 ) } } );

                                               const auto fnRead = [&]( const QImage &Image, int iChannel )
                                               {
                                                   const auto *pA = Image.constScanLine( Coarse.iY + iY0 ) + 4 * Coarse.iX + iChannel;
                                                   const auto *pB = Image.constScanLine( Coarse.iY + std::min( iY0 + 1, Coarse.nHeight - 1 ) ) + 4 * Coarse.iX + iChannel;
                                                   const int iX1 = std::min( iX0 + 1, Coarse.nWidth - 1 );

                                                   return std::lerp( std::lerp( double( pA[4 * iX0] ), double( pA[4 * iX1] ), dblTx - iX0 ),
                                                                     std::lerp( double( pB[4 * iX0] ), double( pB[4 * iX1] ), dblTx - iX0 ), dblTy - iY0 );
                                               };

                                               for ( int iC = 0; iC < 3; ++iC )
                                               {
                                                   const double dblWas = fnRead( Old, iC );
                                                   const double dblNow = fnRead( Changed, iC );
                                                   const double dblAdjusted = bAnimatedFace ? dblNow : dblNow < dblWas ? pPixel[iC] * ( dblNow / dblWas )
                                                                                                                       : pPixel[iC] + dblNow - dblWas;
                                                   pPixel[iC] = uchar( std::lround( std::clamp( dblAdjusted, 0.0, 255.0 ) ) );
                                               }
                                           }
                                       }
                                   }
                               } );

            if ( bStyled && !Canceled )
            {
                for ( size_t iS = 0; iS < Mesh.Solids.size(); ++iS )
                {
                    for ( const auto iLoopIndex : Replaced[iS] )
                    {
                        const auto Key = std::pair{ Mesh.Solids[iS].ID, iLoopIndex };

                        if ( After.pFrame->pAnimation && After.pFrame->pAnimation->Faces.contains( Key ) )
                            pAnimation->Faces.insert( Key );
                        else
                            pAnimation->Faces.erase( Key );
                    }

                    pAnimation->ProjectionValue.insert( pAnimation->ProjectionValue.end(), Projections[iS].begin(), Projections[iS].end() );
                }

                pResult->pAnimation = pAnimation->Faces.empty() ? nullptr : std::move( pAnimation );
            }

            for ( const auto &[ID, vecPosition] : Models )
            {
                if ( Canceled )
                    return {};

                SampleModelFloor( *pResult, Mesh.Shadows, ID, vecPosition );
            }

            return Canceled ? nullptr : pResult;
        }

        struct IncidentLuxel_t
        {
            Vec3 vecPoint;
            Vec3 vecEnergy;
            Vec2_t vecTexel;
        };

        std::vector<IncidentLuxel_t> StockPatchSamples( const CBrush &Brush, const BrushFace_t &Face, const std::vector<const Light_t *> &Sources,
                                                        const CShadowGeometry &Shadows, const std::atomic_bool &Canceled )
        {
            const auto Chart = MakeChart( Brush, Face, nullptr, true );
            const auto vecUVNormal = Cross( Chart.vecU, Chart.vecV );
            const auto dblInverseDet = 1.0 / Dot( vecUVNormal, Face.Plane.vecNormal );
            const auto vecOrigin = vecUVNormal * ( Face.Plane.dblDistance * dblInverseDet );
            const auto vecAxisU = Cross( Chart.vecV, Face.Plane.vecNormal ) * dblInverseDet;
            const auto vecAxisV = Cross( Face.Plane.vecNormal, Chart.vecU ) * dblInverseDet;
            const auto vecCenter = FaceCenter( Brush, Face );
            const auto fnIntervals = []( double dblExtent )
            {
                return int( std::clamp( std::ceil( dblExtent / 16 ), 1.0, 128.0 ) );
            };

            const int nWidth = fnIntervals( Chart.vecMaxs.dblX - Chart.vecMins.dblX );
            const int nHeight = fnIntervals( Chart.vecMaxs.dblY - Chart.vecMins.dblY );
            std::vector<IncidentLuxel_t> Samples;

            for ( int iY = 0; iY <= nHeight && !Canceled; ++iY )
            {
                const auto dblV = std::lerp( Chart.vecMins.dblY, Chart.vecMaxs.dblY, double( iY ) / nHeight );

                for ( int iX = 0; iX <= nWidth; ++iX )
                {
                    const auto dblU = std::lerp( Chart.vecMins.dblX, Chart.vecMaxs.dblX, double( iX ) / nWidth );
                    const auto vecPoint = OnPolygon( vecOrigin + vecAxisU * dblU + vecAxisV * dblV, Brush, Face, vecCenter, true );
                    const auto vecEnergy = Illuminate( vecPoint, Face.Plane.vecNormal, Sources, Shadows, {}, true ) * 0.5;

                    if ( vecEnergy.dblX + vecEnergy.dblY + vecEnergy.dblZ >= 3.0 / 255 )
                        Samples.push_back( { vecPoint, vecEnergy, Face.Texture.Texels( vecPoint ) } );
                }
            }

            return Samples;
        }

        Vec3 StockPatchEnergy( const std::vector<Vec3> &PolygonValue, Vec3 vecCenter, const std::vector<IncidentLuxel_t> &Samples,
                               const LuxelBounds_t &Luxels, const CShadowGeometry &Shadows )
        {
            Bounds_t Bounds{ PolygonValue.front(), PolygonValue.front() };

            for ( const auto vecP : PolygonValue )
                Bounds = Encompass( Bounds, { vecP, vecP } );

            constexpr Vec3 PADDING{ 16, 16, 16 };
            Bounds.vecMins = Bounds.vecMins - PADDING;
            Bounds.vecMaxs = Bounds.vecMaxs + PADDING;
            Vec3 vecEnergy;
            int nCount = 0;

            for ( const auto &[vecPoint, vecValue, vecUV] : Samples )
            {
                if ( vecUV.dblX < Luxels.vecMins.dblX - 1e-6 || vecUV.dblX > Luxels.vecMaxs.dblX + 1e-6 ||
                     vecUV.dblY < Luxels.vecMins.dblY - 1e-6 || vecUV.dblY > Luxels.vecMaxs.dblY + 1e-6 )
                    continue;

                if ( vecPoint.dblX < Bounds.vecMins.dblX || vecPoint.dblX > Bounds.vecMaxs.dblX || vecPoint.dblY < Bounds.vecMins.dblY || vecPoint.dblY > Bounds.vecMaxs.dblY ||
                     vecPoint.dblZ < Bounds.vecMins.dblZ || vecPoint.dblZ > Bounds.vecMaxs.dblZ )
                    continue;

                const auto vecDelta = vecPoint - vecCenter;
                const auto dblDistance = Length( vecDelta );

                if ( dblDistance > 0.125 && Shadows.Trace( vecCenter, vecDelta * ( 1 / dblDistance ), dblDistance - 0.125 ) != CShadowGeometry::Hit::Empty )
                    continue;

                vecEnergy = vecEnergy + vecValue;
                ++nCount;
            }

            return nCount ? vecEnergy * ( 1.0 / nCount ) : Vec3{};
        }

        Radiosity_t SolveIndirect( const Scene_t &Scene, const CShadowGeometry &Shadows, const TextureLights_t *pTextures,
                                   const RADSettings_t &Settings, const std::atomic_bool &Canceled )
        {
            Radiosity_t ResultValue;

            if ( !Settings.iBounces || Scene.Lights.empty() )
                return ResultValue;

            std::map<std::string, Vec3> Reflectance;
            const auto fnIgnored = []( const std::string &strName )
            {
                return strName == "null" || strName == "origin" || strName == "clip" || strName == "hint" ||
                       strName == "skip" || strName == "aaatrigger" || strName.starts_with( "cliphull" );
            };

            double dblArea{};

            for ( const auto &Solid : Scene.Solids )
            {
                if ( Canceled )
                    return {};

                for ( size_t iLoopIndex = 0; iLoopIndex < Solid.Brush.Faces().size(); ++iLoopIndex )
                {
                    const auto strName = FoldedEntityName( Solid.Brush.Faces()[iLoopIndex].Texture.strName );

                    if ( Solid.Sky[iLoopIndex] || fnIgnored( strName ) )
                        continue;

                    const auto [Material, bInserted] = Reflectance.try_emplace( strName );

                    if ( bInserted )
                    {
                        const auto Image = pTextures && pTextures->pMaterials ? pTextures->pMaterials->value( QString::fromStdString( strName ) ) : QImage{};
                        Material->second = Reflectivity( Image, Settings, Canceled );
                    }
                }

                const auto vecSide = Solid.Brush.Bounds().vecMaxs - Solid.Brush.Bounds().vecMins;
                dblArea += 2 * ( vecSide.dblX * vecSide.dblY + vecSide.dblX * vecSide.dblZ + vecSide.dblY * vecSide.dblZ );
            }

            const double dblCoarse = std::max( Settings.dblChop, std::sqrt( dblArea / 2500 ) );

            struct PatchGroup_t
            {
                std::vector<PatchFace_t> Faces;
                std::vector<LightPatch_t> Mesh;
            };

            std::vector<PatchGroup_t> Groups( Scene.Solids.size() );
            const auto &Albedo = std::as_const( Reflectance );
            ParallelLightRows( Scene.Solids.size(), Canceled, [&]( size_t iIndex )
                               {
                                   const auto &Solid = Scene.Solids[iIndex];
                                   auto &[Faces, Mesh] = Groups[iIndex];
                                   std::vector<const Light_t *> Sources;
                                   const auto Neighbors = Settings.bNeutralReflectance || Settings.bModern ? Shadows.Neighbors( Solid, Settings.bModern ) : std::vector<const CBrush *>{};

                                   for ( const auto &Light : Scene.Lights )
                                       if ( InRange( Light, Solid.Brush.Bounds() ) )
                                           Sources.push_back( &Light );

                                   for ( size_t iLoopIndex = 0; iLoopIndex < Solid.Brush.Faces().size(); ++iLoopIndex )
                                   {
                                       const auto &Face = Solid.Brush.Faces()[iLoopIndex];
                                       const auto strName = FoldedEntityName( Face.Texture.strName );

                                       if ( Solid.Sky[iLoopIndex] || fnIgnored( strName ) )
                                       {
                                           Faces.emplace_back();

                                           continue;
                                       }

                                       const auto vecMaterial = Albedo.at( strName );
                                       const auto vecN = Face.Plane.vecNormal;
                                       const auto vecCenter = FaceCenter( Solid.Brush, Face );
                                       const bool bLocal = std::ranges::any_of( Sources, [&]( const Light_t *pLamp )
                                                                                {
                                                                                    return pLamp->SourceValue != Source::Sky && Length( pLamp->vecOrigin - vecCenter ) < 900;
                                                                                } );

                                       const auto Samples = Settings.bNeutralReflectance ? StockPatchSamples( Solid.Brush, Face, Sources, Shadows, Canceled )
                                                                                         : std::vector<IncidentLuxel_t>{};
                                       double dblSpacing = bLocal ? Settings.dblChop : dblCoarse;

                                       if ( Settings.bModern )
                                           dblSpacing = ModernPatchSpacing( Face, Scene.TextureLights.contains( strName ) ? Settings.dblTexChop : std::max( 128.0, dblSpacing ), Settings );

                                       Faces.push_back( SplitLightFace( Solid.Brush, Face, dblSpacing, [&]( Vec3 vecP, double dblPatchArea, const auto &Poly, const LuxelBounds_t &Luxels )
                                                                        {
                                                                            const auto vecStart = vecP + vecN * ( Settings.bNeutralReflectance ? 1.0 : 0.5 );

                                                                            if ( Shadows.Trace( vecStart, vecN, 0.125 ) != CShadowGeometry::Hit::Empty )
                                                                                return -1;

                                                                            auto Direct = Settings.bNeutralReflectance ? StockPatchEnergy( Poly, vecStart, Samples, Luxels, Shadows ) : Illuminate( vecStart, vecN, Sources, Shadows, Scene.vecAmbient );

                                                                            if ( !Settings.bNeutralReflectance && ( bLocal || ( Settings.bModern && !Sources.empty() ) ) )
                                                                            {
                                                                                Vec3 vecIntegrated;

                                                                                for ( size_t iInnerIndex = 0; iInnerIndex < Poly.size(); ++iInnerIndex )
                                                                                {
                                                                                    if ( Canceled )
                                                                                        return -1;

                                                                                    const auto A = Poly[iInnerIndex] - vecP;
                                                                                    const auto B = Poly[( iInnerIndex + 1 ) % Poly.size()] - vecP;
                                                                                    const double dblTriangleArea = 0.5 * std::abs( Dot( vecN, Cross( A, B ) ) );
                                                                                    const int nSteps = int( std::clamp( std::ceil( std::max( Length( A ), Length( B ) ) / 16 ), 1.0, 6.0 ) );

                                                                                    for ( int iU = 0; iU < nSteps; ++iU )
                                                                                    {
                                                                                        for ( int iV = 0; iV < nSteps - iU; ++iV )
                                                                                        {
                                                                                            const auto fnSample = [&]( double dblShift )
                                                                                            {
                                                                                                return Illuminate( vecStart + A * ( ( iU + dblShift ) / nSteps ) + B * ( ( iV + dblShift ) / nSteps ), vecN, Sources, Shadows, Scene.vecAmbient );
                                                                                            };

                                                                                            vecIntegrated = vecIntegrated + fnSample( 1.0 / 3 ) * ( dblTriangleArea / ( nSteps * nSteps ) );

                                                                                            if ( iU + iV + 1 < nSteps )
                                                                                                vecIntegrated = vecIntegrated + fnSample( 2.0 / 3 ) * ( dblTriangleArea / ( nSteps * nSteps ) );
                                                                                        }
                                                                                    }
                                                                                }

                                                                                Direct = vecIntegrated * ( 1 / dblPatchArea );
                                                                            }

                                                                            Mesh.push_back( { vecStart, vecN, Direct, vecMaterial, {}, dblPatchArea } );

                                                                            if ( Settings.bModern )
                                                                                Mesh.back().Emitter.emplace( Poly, vecP, vecN, dblPatchArea, Settings.bEmitterRange );

                                                                            return int( Mesh.size() - 1 );
                                                                        },
                                                                        Canceled, Settings.bNeutralReflectance, Neighbors, Settings.bModern ) );
                                   }
                               } );

            if ( Canceled )
                return {};

            size_t nPatchCount = 0;

            for ( const auto &Group : Groups )
                nPatchCount += Group.Mesh.size();

            ResultValue.Mesh.reserve( nPatchCount );

            for ( size_t iLoopIndex = 0; iLoopIndex < Groups.size(); ++iLoopIndex )
            {
                if ( Canceled )
                    return {};

                auto &[Faces, Mesh] = Groups[iLoopIndex];
                const int iOffset = int( ResultValue.Mesh.size() );
                std::move( Mesh.begin(), Mesh.end(), std::back_inserter( ResultValue.Mesh ) );

                for ( auto &Face : Faces )
                {
                    for ( auto &Region : Face.Regions )
                        for ( auto &iPatch : Region.Patches )
                            if ( iPatch >= 0 )
                                iPatch += iOffset;

                    if ( Settings.bModern )
                        Face.ConnectPatches( ResultValue.Mesh );
                }

                ResultValue.Faces.emplace( Scene.Solids[iLoopIndex].ID, std::move( Faces ) );
            }

            Groups.clear();
            BounceLight( ResultValue.Mesh, Settings.iBounces, [&]( Vec3 vecFrom, Vec3 vecTo )
                         {
                             const auto vecDelta = vecTo - vecFrom;
                             const double dblDistance = Length( vecDelta );

                             return dblDistance > 1e-6 && Shadows.Trace( vecFrom, vecDelta * ( 1 / dblDistance ), dblDistance - 0.125 ) == CShadowGeometry::Hit::Empty;
                         },
                         Canceled, Settings.bNeutralReflectance );

            return ResultValue;
        }

        std::shared_ptr<BakedLighting_t> Bake( const Scene_t &Scene, DocumentVersion_t Version, const TextureLights_t *pTextures,
                                               const std::shared_ptr<CBSPLighting> &pBSP, const BakedLighting_t *pFallback,
                                               const std::atomic_bool &Canceled, bool bRaw = false )
        {
            auto pBaked = std::make_shared<BakedLighting_t>();
            pBaked->Version = Version;
            const auto Settings = RADSettings( pTextures ? pTextures->pCompiler.get() : nullptr );
            const auto Gamma = pTextures ? pTextures->Gamma : LightGamma_t{};
            pBaked->dblTextureGamma = Gamma.dblTexture / Gamma.dblGamma;
            pBaked->dblOverbright = Gamma.MaterialModulation();
            const CLightEncoding RADOutput( Gamma, Settings, bRaw );
            const int iDensity = Settings.bModern && Settings.bExtra && !Settings.bFast ? 3 : 1;
            const LuxelFilter_t Filter( Settings.dblBlur * iDensity );
            auto pAnimation = std::make_shared<LightmapAnimation_t>( Gamma );
            std::map<const StyledLightmap_t *, size_t> AnimationPatches;
            MatchedPatches Matched;

            if ( pBSP )
            {
                int iCandidates{};
                Matched = MatchScene( Scene, *pBSP, iCandidates, Canceled );

                if ( !iCandidates || Canceled )
                    return {};
            }

            for ( const auto &Solid : Scene.Solids )
            {
                if ( Canceled )
                    return {};

                auto &Charts = pBaked->Charts[Solid.ID];

                for ( size_t iLoopIndex = 0; iLoopIndex < Solid.Brush.Faces().size(); ++iLoopIndex )
                {
                    const auto &Face = Solid.Brush.Faces()[iLoopIndex];
                    const auto *pPatch = pBSP && !Matched.at( Solid.ID )[iLoopIndex].empty() ? Matched.at( Solid.ID )[iLoopIndex].front() : nullptr;
                    auto &Chart = Charts.emplace_back( MakeChart( Solid.Brush, Face, pPatch, true ) );

                    if ( pPatch && IsTiledMaterial( Face.Texture.strName ) )
                        Chart.pMaterialTiles = std::make_shared<const std::vector<TiledMaterialSurface_t>>(
                            TiledMaterialSurfaces( Solid.Brush, Face, Matched.at( Solid.ID )[iLoopIndex], &Canceled ) );
                }
            }

            int iSide = 256;
            double dblSpacing = 32;

            while ( !PackCharts( *pBaked, iSide, dblSpacing ) )
            {
                if ( iSide < 4096 )
                    iSide *= 2;
                else if ( dblSpacing < 1048576 )
                    dblSpacing *= 2;
                else
                    return {};
            }

            const CShadowGeometry Shadows( Scene.Solids );
            const auto Radiosity = pBSP ? Radiosity_t{} : SolveIndirect( Scene, Shadows, pTextures, Settings, Canceled );
            auto *pAtlas = pBaked->Atlas.bits();
            const auto iStride = pBaked->Atlas.bytesPerLine();
            const auto &ChartMap = std::as_const( pBaked->Charts );
            quint64 nCompilerSamples{};
            quint64 nSurfaceSamples{};
            const auto fnShadeSolid = [&]( size_t iIndex )
            {
                const auto &Solid = Scene.Solids[iIndex];
                std::vector<const Light_t *> Sources;

                for ( const auto &Light : Scene.Lights )
                    if ( InRange( Light, Solid.Brush.Bounds() ) )
                        Sources.push_back( &Light );

                const auto Indirect = Radiosity.Faces.find( Solid.ID );
                const auto &Charts = ChartMap.at( Solid.ID );

                for ( std::size_t iLoopIndex = 0; iLoopIndex < Charts.size(); ++iLoopIndex )
                {
                    const auto &Chart = Charts[iLoopIndex];
                    const auto &Face = Solid.Brush.Faces()[iLoopIndex];
                    const auto vecCenter = FaceCenter( Solid.Brush, Face );
                    const auto vecN = Face.Plane.vecNormal;
                    const double dblDet = Dot( Cross( Chart.vecU, Chart.vecV ), vecN );
                    const auto vecWorldU = Cross( Chart.vecV, vecN ) * ( 1 / dblDet );
                    const auto vecWorldV = Cross( vecN, Chart.vecU ) * ( 1 / dblDet );
                    const auto vecPlaneOrigin = Cross( Chart.vecU, Chart.vecV ) * ( Face.Plane.dblDistance / dblDet );
                    const double dblPadding = 16 * ( Length( vecWorldU ) + Length( vecWorldV ) );
                    const ModelShadowSampleGrid_t ShadowGrid( Solid.Brush, Face, Chart, Shadows, Settings.bModern && !pBSP, Settings.bFast,
                                                              vecPlaneOrigin, vecWorldU, vecWorldV, vecCenter );
                    const auto fnPointAt = [&]( double dblX, double dblY )
                    {
                        const auto dblU = std::lerp( Chart.vecMins.dblX, Chart.vecMaxs.dblX, dblX / ( Chart.nWidth - 1 ) );
                        const auto dblV = std::lerp( Chart.vecMins.dblY, Chart.vecMaxs.dblY, dblY / ( Chart.nHeight - 1 ) );

                        return vecPlaneOrigin + vecWorldU * dblU + vecWorldV * dblV;
                    };

                    const int nSampleWidth = ( Chart.nWidth - 1 ) * iDensity + 1;
                    const int nSampleHeight = ( Chart.nHeight - 1 ) * iDensity + 1;
                    std::vector<Vec3> DirectSamples;

                    if ( !pBSP && Chart.bTextureGrid && ( Filter.Weights.size() > 1 || iDensity > 1 ) )
                    {
                        DirectSamples.reserve( size_t( nSampleWidth ) * nSampleHeight );

                        for ( int iSy = 0; iSy < nSampleHeight; ++iSy )
                        {
                            if ( Canceled )
                                return;

                            for ( int iSx = 0; iSx < nSampleWidth; ++iSx )
                            {
                                const auto vecP = OnPolygon( ShadowGrid.Position( fnPointAt( double( iSx ) / iDensity, double( iSy ) / iDensity ) ), Solid.Brush, Face, vecCenter, false, true );
                                DirectSamples.push_back( Illuminate( vecP, vecN, Sources, Shadows, Scene.vecAmbient, true ) );
                            }
                        }
                    }

                    const auto *pPatches = Chart.bCompiled ? &Matched.at( Solid.ID )[iLoopIndex] : nullptr;
                    const auto nPriorSamples = nCompilerSamples;

                    if ( pBSP )
                        nSurfaceSamples += quint64( Chart.nWidth ) * Chart.nHeight;

                    Vec3 vecGlow;
                    const auto Found = Scene.TextureLights.find( FoldedEntityName( Face.Texture.strName ) );

                    if ( Found != Scene.TextureLights.end() )
                        vecGlow = Found->second * ( 1 / ( Settings.bModern ? 255.0 : std::max( 255.0, Brightest( Found->second ) ) ) );

                    for ( int iY = 0; iY < Chart.nHeight; ++iY )
                    {
                        if ( Canceled.load( std::memory_order_relaxed ) )
                            return;

                        auto *pPixel = pAtlas + ( Chart.iY + iY ) * iStride + Chart.iX * 4;

                        for ( int iX = 0; iX < Chart.nWidth; ++iX, pPixel += 4 )
                        {
                            const auto vecP = fnPointAt( iX, iY );
                            const BSPLightFace_t *pSource = nullptr;
                            LightmapTap_t Tap;
                            const auto Retail = pPatches ? CBSPLighting::Sample( *pPatches, vecP, dblPadding, &pSource, &Tap ) : std::nullopt;

                            if ( pSource && pSource->pAnimation )
                            {
                                pAnimation->Faces.emplace( Solid.ID, iLoopIndex );
                                const auto [It, bInserted] = AnimationPatches.try_emplace( pSource->pAnimation.get() );

                                if ( bInserted )
                                    It->second = pAnimation->Add( pSource->pAnimation );

                                pAnimation->Patches[It->second].Samples.push_back( { Chart.iX + iX, Chart.iY + iY, Tap } );
                            }

                            Vec3 vecColor;

                            if ( Retail )
                            {
                                vecColor = *Retail;
                                ++nCompilerSamples;
                            }
                            else if ( pFallback )
                            {
                                vecColor = SurfaceColor( *pFallback, pFallback->Atlas, { &Solid, iLoopIndex, vecP } );

                                if ( pFallback->pAnimation && pFallback->pAnimation->Faces.contains( { Solid.ID, iLoopIndex } ) )
                                {
                                    pAnimation->Faces.emplace( Solid.ID, iLoopIndex );
                                    pAnimation->ProjectionValue.push_back( { Chart.iX + iX, Chart.iY + iY,
                                                                             LightmapAnimation_t::Locate( *pFallback, pFallback->Charts.at( Solid.ID )[iLoopIndex], vecP ) } );
                                }
                            }
                            else
                            {
                                vecColor = DirectSamples.empty() ? Illuminate( OnPolygon( ShadowGrid.Position( vecP ), Solid.Brush, Face, vecCenter, Settings.bNeutralReflectance, Settings.bModern ), vecN, Sources, Shadows, Scene.vecAmbient, true ) : Filter.At( DirectSamples, nSampleWidth, nSampleHeight, iX * iDensity, iY * iDensity );

                                if ( Indirect != Radiosity.Faces.end() )
                                    vecColor = vecColor + Indirect->second[iLoopIndex].Indirect( vecP, Radiosity.Mesh );

                                vecColor = RADOutput( Settings.bModern ? vecColor + vecGlow : Vec3{ std::max( vecColor.dblX, vecGlow.dblX ), std::max( vecColor.dblY, vecGlow.dblY ), std::max( vecColor.dblZ, vecGlow.dblZ ) } );
                            }

                            pPixel[0] = uchar( std::lround( 255 * std::clamp( vecColor.dblX, 0.0, 1.0 ) ) );
                            pPixel[1] = uchar( std::lround( 255 * std::clamp( vecColor.dblY, 0.0, 1.0 ) ) );
                            pPixel[2] = uchar( std::lround( 255 * std::clamp( vecColor.dblZ, 0.0, 1.0 ) ) );
                            pPixel[3] = 255;
                        }
                    }

                    if ( nPriorSamples != nCompilerSamples )
                        ++pBaked->iCompiledFaces;
                }
            };

            if ( pBSP || pFallback )
            {
                for ( size_t iLoopIndex = 0; iLoopIndex < Scene.Solids.size() && !Canceled; ++iLoopIndex )
                    fnShadeSolid( iLoopIndex );
            }
            else
            {
                ParallelLightRows( Scene.Solids.size(), Canceled, fnShadeSolid );
            }

            if ( Canceled )
                return {};

            if ( pBSP )
            {
                if ( !nCompilerSamples )
                    return {};

                pBaked->bAdjustedBake = !pBSP->m_strPreviewAdjustments.isEmpty();
                pBaked->strBakeNotes = QObject::tr( "%1 of %2 surface samples use compiler lightmaps." ).arg( nCompilerSamples ).arg( nSurfaceSamples );

                if ( nCompilerSamples < nSurfaceSamples )
                    pBaked->strBakeNotes += QObject::tr( " Remaining surface samples use the editor estimate." );

                if ( pBaked->bAdjustedBake )
                    pBaked->strBakeNotes += '\n' + pBSP->m_strPreviewAdjustments;
            }

            if ( !pAnimation->Faces.empty() )
            {
                if ( !pAnimation->ProjectionValue.empty() )
                    pAnimation->ProjectFrom( *pFallback );

                pBaked->pAnimation = std::move( pAnimation );
            }

            std::vector<const Light_t *> Sources;

            for ( const auto &[ID, vecPosition] : Scene.Models )
            {
                if ( Canceled.load( std::memory_order_relaxed ) )
                    return {};

                const auto vecPoint = vecPosition + Vec3{ 0, 0, 1 };

                if ( SampleModelFloor( *pBaked, Shadows, ID, vecPosition ) )
                    continue;

                Sources.clear();

                for ( const auto &Light : Scene.Lights )
                    if ( InRange( Light, { vecPoint, vecPoint } ) )
                        Sources.push_back( &Light );

                pBaked->ModelLight[ID] = RADOutput( Illuminate( vecPoint, {}, Sources, Shadows, Scene.vecAmbient ) );
            }

            pBaked->KindValue = pBaked->iCompiledFaces ? LightingFrameKind::Compiled : LightingFrameKind::Estimated;

            return pBaked;
        }

        std::shared_ptr<BakedLighting_t> AuthoredBake( const Scene_t &Scene, DocumentVersion_t Version, const TextureLights_t *pTextures,
                                                       const std::atomic_bool &Canceled, std::shared_ptr<const InteractiveLighting_t> *pInteractive = nullptr )
        {
            const bool bLayered = std::ranges::any_of( Scene.Lights, []( const Light_t &Light )
                                                       {
                                                           return Light.strPattern != "m";
                                                       } );

            if ( !bLayered )
            {
                return pInteractive ? InteractiveBake( Scene, Version, pTextures, *pInteractive, Canceled )
                                    : Bake( Scene, Version, pTextures, {}, nullptr, Canceled );
            }

            std::map<std::string, std::vector<Light_t>> Groups{ { "m", {} } };

            for ( const auto &Light : Scene.Lights )
                Groups[Light.strPattern].push_back( Light );

            std::map<std::string, std::shared_ptr<BakedLighting_t>> Layers;
            std::map<std::string, std::shared_ptr<const InteractiveLighting_t>> Histories;
            Scene_t Pass = Scene;
            std::shared_ptr<const InteractiveLighting_t> pGeometry = pInteractive ? *pInteractive : nullptr;

            for ( auto &[strPattern, Lights] : Groups )
            {
                if ( Canceled )
                    return {};

                Pass.Lights = std::move( Lights );
                Pass.vecAmbient = strPattern == "m" ? Scene.vecAmbient : Vec3{};
                Pass.TextureLights = strPattern == "m" ? Scene.TextureLights : std::map<std::string, Vec3>{};
                auto pPrior = pGeometry;

                if ( pInteractive && *pInteractive )
                {
                    const auto Found = ( *pInteractive )->StyleHistory.find( strPattern );

                    if ( Found != ( *pInteractive )->StyleHistory.end() )
                        pPrior = Found->second;
                }

                auto pLayer = pInteractive ? InteractiveBake( Pass, Version, pTextures, pPrior, Canceled, true )
                                           : Bake( Pass, Version, pTextures, {}, nullptr, Canceled, true );

                if ( !pLayer || Canceled )
                    return {};

                Layers[strPattern] = std::move( pLayer );

                if ( pInteractive )
                {
                    Histories[strPattern] = pPrior;
                    pGeometry = std::move( pPrior );
                }
            }

            auto pResult = std::make_shared<BakedLighting_t>( *Layers.at( "m" ) );
            const auto Gamma = pTextures ? pTextures->Gamma : LightGamma_t{};
            auto pAnimation = std::make_shared<LightmapAnimation_t>( Gamma );

            for ( const auto &[ID, Charts] : pResult->Charts )
            {
                for ( const auto &Chart : Charts )
                {
                    if ( Canceled )
                        return {};

                    auto pMap = std::make_shared<StyledLightmap_t>();
                    pMap->nWidth = Chart.nWidth;
                    pMap->nHeight = Chart.nHeight;
                    bool bChanges = false;

                    for ( const auto &[strPattern, pLayer] : Layers )
                    {
                        LightmapLayer_t Image{ strPattern, {} };
                        Image.Pixels.reserve( size_t( Chart.nWidth ) * Chart.nHeight );
                        bool bVisible = false;

                        for ( int iY = 0; iY < Chart.nHeight; ++iY )
                        {
                            const auto *pRGB = pLayer->Atlas.constScanLine( Chart.iY + iY ) + 4 * Chart.iX;

                            for ( int iX = 0; iX < Chart.nWidth; ++iX, pRGB += 4 )
                            {
                                Image.Pixels.push_back( { pRGB[0], pRGB[1], pRGB[2] } );
                                bVisible |= ( pRGB[0] | pRGB[1] | pRGB[2] ) != 0;
                            }
                        }

                        if ( !bVisible )
                            continue;

                        bChanges |= AnimatedPattern( strPattern );
                        pMap->Layers.push_back( std::move( Image ) );
                    }

                    const auto Colors = pMap->Colors( pAnimation->Transfer, 0 );

                    for ( int iY = 0; iY < Chart.nHeight; ++iY )
                    {
                        auto *pOut = pResult->Atlas.scanLine( Chart.iY + iY ) + 4 * Chart.iX;

                        for ( int iX = 0; iX < Chart.nWidth; ++iX, pOut += 4 )
                            std::copy_n( Colors[size_t( iY ) * Chart.nWidth + iX].data(), 3, pOut );
                    }

                    if ( bChanges )
                    {
                        pAnimation->Faces.emplace( ID, size_t( &Chart - Charts.data() ) );
                        pAnimation->Add( std::move( pMap ), { Chart.iX, Chart.iY } );
                    }
                }
            }

            if ( !pAnimation->Patches.empty() )
                pResult->pAnimation = std::move( pAnimation );

            for ( auto &[ID, vecColor] : pResult->ModelLight )
            {
                if ( pResult->ModelCoordinates.contains( ID ) )
                {
                    vecColor = pResult->ModelColor( ID, pResult->Atlas );
                }
                else if ( Gamma.bClassicPreview )
                {
                    Vec3 vecSum;

                    for ( const auto &[strPattern, pLayer] : Layers )
                    {
                        const auto Found = pLayer->ModelLight.find( ID );

                        if ( Found == pLayer->ModelLight.end() )
                            continue;

                        const auto vecC = Found->second;
                        vecSum = vecSum + Vec3{ UnpackClassicRadiance( vecC.dblX ), UnpackClassicRadiance( vecC.dblY ), UnpackClassicRadiance( vecC.dblZ ) } * ( LightStyleValue( strPattern, 0 ) / 264.0 );
                    }

                    vecColor = { PackClassicRadiance( vecSum.dblX ), PackClassicRadiance( vecSum.dblY ), PackClassicRadiance( vecSum.dblZ ) };
                }
                else
                {
                    Vec3 vecSum;

                    for ( const auto &[strPattern, pLayer] : Layers )
                    {
                        const auto Found = pLayer->ModelLight.find( ID );

                        if ( Found != pLayer->ModelLight.end() )
                            vecSum = vecSum + Found->second * ( 255 * LightStyleValue( strPattern, 0 ) );
                    }

                    const LightTransfer_t Transfer( Gamma );
                    vecColor = Vec3{ double( Transfer( int( std::lround( vecSum.dblX ) ) ) ), double( Transfer( int( std::lround( vecSum.dblY ) ) ) ),
                                     double( Transfer( int( std::lround( vecSum.dblZ ) ) ) ) } *
                               ( 1.0 / 255 );
                }
            }

            if ( pInteractive )
            {
                auto pNext = std::make_shared<InteractiveLighting_t>( *Histories.at( "m" ) );
                pNext->pFrame = pResult;
                pNext->StyleHistory = std::move( Histories );
                *pInteractive = std::move( pNext );
            }

            return pResult;
        }
    }

    std::shared_ptr<const TextureLights_t> ReadTextureLights( const QStringList &Files, const QStringList &CompiledPaths,
                                                              const CDocument *pAuthored, const QStringList &GameConfigs,
                                                              std::shared_ptr<const QMap<QString, QImage>> pMaterials,
                                                              const QStringList &MountedBSPPaths, std::shared_ptr<const LightCompiler_t> pCompiler,
                                                              QString strProfileID, GameEngine Engine )
    {
        auto pResult = std::make_shared<TextureLights_t>();
        pResult->strProfileID = std::move( strProfileID );
        pResult->Gamma.Engine = Engine;
        pResult->dblMaxAnisotropy = Engine == GameEngine::Xash3D ? 8 : 16;
        pResult->pCompiler = std::move( pCompiler );
        pResult->pMaterials = std::move( pMaterials );

        if ( pResult->pCompiler || pAuthored )
        {
            pResult->pCompiled = std::make_shared<CompiledLightingSource_t>();
            pResult->pCompiled->Builds = CompiledPaths;
            pResult->pCompiled->Mounts = MountedBSPPaths;

            if ( pResult->pCompiler )
                pResult->pCompiled->Resources = CompilerResources( *pResult->pCompiler );
        }

        for ( const auto &strPath : GameConfigs )
        {
            QFile Config( strPath );

            if ( !OpenResourceForReading( Config ) )
                continue;

            while ( !Config.atEnd() )
            {
                const auto Line = Config.readLine().simplified();
                const auto iSpace = Line.indexOf( ' ' );

                if ( iSpace <= 0 )
                    continue;

                const auto Key = Line.first( iSpace );
                auto Value = Line.sliced( iSpace + 1 );
                Value.replace( "\"", "" );
                bool bOk{};
                const double dblN = Value.toDouble( &bOk );

                if ( !bOk || !std::isfinite( dblN ) )
                    continue;

                if ( Key == "gamma" )
                    pResult->Gamma.dblGamma = std::clamp( dblN, 1.8, 3.0 );
                else if ( Key == "lightgamma" )
                    pResult->Gamma.dblLight = std::clamp( dblN, 0.5, 4.0 );
                else if ( Key == "texgamma" )
                    pResult->Gamma.dblTexture = std::clamp( dblN, 0.5, 4.0 );
                else if ( Key == "brightness" )
                    pResult->Gamma.dblBrightness = std::clamp( dblN, 0.0, 4.0 );
                else if ( Key == "gl_overbright" )
                    pResult->Gamma.bOverbright = dblN != 0;
                else if ( ( Engine == GameEngine::GoldSrc && Key == "gl_ansio" ) || ( Engine == GameEngine::Xash3D && Key == "gl_anisotropy" ) )
                    pResult->dblMaxAnisotropy = std::clamp( dblN, 1.0, 16.0 );
            }
        }

        for ( const auto &strPath : Files )
        {
            QFile File( strPath );

            if ( !OpenResourceForReading( File ) )
                continue;

            while ( !File.atEnd() )
            {
                const auto strLine = QString::fromUtf8( File.readLine() ).section( "//", 0, 0 ).section( '#', 0, 0 ).simplified();
                const auto iSpace = strLine.indexOf( ' ' );

                if ( iSpace <= 0 )
                    continue;

                pResult->Emission[strLine.left( iSpace ).toCaseFolded().toStdString()] = Intensity( strLine.mid( iSpace + 1 ).toStdString() );
            }
        }

        pResult->pFilteredMaterials = std::make_shared<CLightingMaterials>( pResult->Gamma );

        auto pClassic = std::make_shared<TextureLights_t>();
        pClassic->strProfileID = pResult->strProfileID;
        pClassic->Gamma.Engine = Engine;
        pClassic->Gamma.dblGamma = pClassic->Gamma.dblTexture = 2.2;
        pClassic->Gamma.bClassicPreview = true;
        pClassic->pMaterials = pResult->pMaterials;
        pClassic->Emission = pResult->Emission;
        pClassic->dblMaxAnisotropy = pResult->dblMaxAnisotropy;
        pClassic->pFilteredMaterials = std::make_shared<CLightingMaterials>( pClassic->Gamma );

        if ( pAuthored )
            pClassic->pCompiled = std::make_shared<CompiledLightingSource_t>();

        pResult->pClassic = std::move( pClassic );

        return pResult;
    }

    static void WriteLightingReceipt( const QString &strPath, const QByteArray &Input, const QByteArray &BSP )
    {
        if ( Input.isEmpty() || BSP.isEmpty() )
            return;

        const QFileInfo Target( ProvenanceFile( strPath ) );

        if ( !Target.dir().mkpath( "." ) )
            return;

        QSaveFile Record( Target.absoluteFilePath() );

        if ( Record.open( QIODevice::WriteOnly ) && Record.write( Input ) == Input.size() && Record.write( BSP ) == BSP.size() )
            Record.commit();
    }

    struct LightingBuildInputs_t
    {
        QStringList Paths;
        QVector<ResourceFile_t> Files;
    };

    std::shared_ptr<const LightingBuildInputs_t> CaptureLightingBuildInputs( const std::shared_ptr<const TextureLights_t> &pLights )
    {
        auto pInputs = std::make_shared<LightingBuildInputs_t>();

        if ( pLights && pLights->pCompiler )
            pInputs->Paths = CompilerResources( *pLights->pCompiler );

        pInputs->Files = InspectResources( pInputs->Paths );

        return pInputs;
    }

    void RememberCompiledLighting( const QString &strPath, const CDocument &Document, const std::shared_ptr<const TextureLights_t> &pLights )
    {
        const auto pInputs = CaptureLightingBuildInputs( pLights );
        const auto Key = InputHash( SnapshotMap( Document ), pLights.get(), pInputs->Files );
        WriteLightingReceipt( strPath, Key, FileHash( strPath ) );
    }

    void RecordStagedLighting( const QString &strProduct, const QString &strStagedProduct, const CDocument &Document, std::shared_ptr<const TextureLights_t> pLights,
                               std::shared_ptr<const LightingBuildInputs_t> pInputs, std::shared_ptr<QTemporaryDir> pStaging,
                               QMap<QString, QByteArray> StagedRAD, std::function<void()> fnFinished )
    {
        QThreadPool::globalInstance()->start( [strProduct, strStagedProduct, ProductState = FileState( strProduct ), pInput = Document.ReadSnapshot(),
                                               pLights = std::move( pLights ), pInputs = std::move( pInputs ), pStaging = std::move( pStaging ),
                                               StagedRAD = std::move( StagedRAD ), fnFinished = std::move( fnFinished )]() mutable
                                              {
                                                  const auto Notify = qScopeGuard( [&]
                                                                                   {
                                                                                       if ( auto *pApp = QCoreApplication::instance(); pApp && fnFinished )
                                                                                           QMetaObject::invokeMethod( pApp, std::move( fnFinished ), Qt::QueuedConnection );
                                                                                   } );

                                                  if ( !pLights || !pLights->pCompiler || !pInputs || !pStaging || pInputs->Files != InspectResources( pInputs->Paths ) )
                                                      return;

                                                  QMap<QString, QByteArray> Digests;
                                                  QMap<QString, QByteArray> StagedWads;
                                                  const auto Snapshot = SnapshotMap( *pInput );
                                                  const auto Wads = CompileWADPaths( Snapshot, pLights->pCompiler->Wads, pLights->pCompiler->strSolidHintWAD );

                                                  for ( const auto &strSource : Wads )
                                                  {
                                                      const auto Known = StagedRAD.constFind( strSource );

                                                      if ( Known != StagedRAD.cend() )
                                                          StagedWads.insert( strSource, Known.value() );
                                                  }

                                                  const auto Key = InputHash( Snapshot, pLights.get(), pInputs->Files, &Digests, StagedWads );
                                                  pInput.reset();

                                                  if ( Key.isEmpty() || !StagedWadsMatch( Wads, QDir( pStaging->path() ), Digests ) )
                                                      return;

                                                  for ( auto It = StagedRAD.cbegin(); It != StagedRAD.cend(); ++It )
                                                      if ( Digests.value( It.key() ) != It.value() )
                                                          return;

                                                  const auto BSP = FileHash( strStagedProduct );

                                                  if ( !BSP.isEmpty() && FileHash( strProduct ) == BSP && FileState( strProduct ) == ProductState && InspectResources( pInputs->Paths ) == pInputs->Files )
                                                      WriteLightingReceipt( strProduct, Key, BSP );
                                              } );
    }

    Vec2_t BakedLighting_t::Coordinates( const LightChart_t *pChart, Vec3 vecP ) const
    {
        if ( !pChart )
            return { 0.5 / Atlas.width(), 0.5 / Atlas.height() };

        const auto fnCoord = []( double dblPosition, double dblLow, double dblHigh )
        {
            return std::clamp( ( dblPosition - dblLow ) / std::max( 1e-8, dblHigh - dblLow ), 0.0, 1.0 );
        };

        return { ( pChart->iX + 0.5 + ( pChart->nWidth - 1 ) * fnCoord( Dot( vecP, pChart->vecU ), pChart->vecMins.dblX, pChart->vecMaxs.dblX ) ) / Atlas.width(),
                 ( pChart->iY + 0.5 + ( pChart->nHeight - 1 ) * fnCoord( Dot( vecP, pChart->vecV ), pChart->vecMins.dblY, pChart->vecMaxs.dblY ) ) / Atlas.height() };
    }

    QImage BakedLighting_t::AtlasAt( qint64 iTick ) const
    {
        auto Frame = Atlas;

        if ( pAnimation && iTick > 0 )
            pAnimation->Paint( Frame, iTick );

        return Frame;
    }

    qint64 BakedLighting_t::NextStyleChange( qint64 iTick ) const
    {
        auto iNext = std::numeric_limits<qint64>::max();

        if ( pAnimation )
            for ( const auto &strPattern : pAnimation->Patterns )
            {
                const int iValue = LightStyleValue( strPattern, iTick );

                for ( size_t iLoopIndex = 1; iLoopIndex <= strPattern.size(); ++iLoopIndex )
                    if ( LightStyleValue( strPattern, iTick + iLoopIndex ) != iValue )
                    {
                        iNext = std::min( iNext, iTick + qint64( iLoopIndex ) );

                        break;
                    }
            }

        return iNext;
    }

    Vec3 BakedLighting_t::ModelColor( EntityId ID, const QImage &Frame ) const
    {
        const auto Found = ModelCoordinates.find( ID );

        if ( Found == ModelCoordinates.end() || Frame.isNull() )
        {
            const auto Color = ModelLight.find( ID );

            return Color == ModelLight.end() ? Vec3{ 1, 1, 1 } : Color->second;
        }

        const double dblX = std::clamp( Found->second.dblX * Frame.width() - 0.5, 0.0, double( Frame.width() - 1 ) );
        const double dblY = std::clamp( Found->second.dblY * Frame.height() - 0.5, 0.0, double( Frame.height() - 1 ) );
        const int iA = int( dblX );
        const int iB = int( dblY );
        const auto fnPixel = [&]( int iLoopIndex, int iInnerIndex )
        {
            const auto *pC = Frame.constScanLine( std::min( iInnerIndex, Frame.height() - 1 ) ) + 4 * std::min( iLoopIndex, Frame.width() - 1 );

            return Vec3{ double( pC[0] ), double( pC[1] ), double( pC[2] ) } * ( 1.0 / 255 );
        };

        const auto vecTop = fnPixel( iA, iB ) * ( 1 - ( dblX - iA ) ) + fnPixel( iA + 1, iB ) * ( dblX - iA );
        const auto vecBottom = fnPixel( iA, iB + 1 ) * ( 1 - ( dblX - iA ) ) + fnPixel( iA + 1, iB + 1 ) * ( dblX - iA );

        return vecTop * ( 1 - ( dblY - iB ) ) + vecBottom * ( dblY - iB );
    }

    struct CLightingPreview::Task_t
    {
        DocumentVersion_t Version;
        quint64 iStamp{};
        bool bFastBake{};
        std::shared_ptr<const TextureLights_t> pLights;
        std::map<EntityId, Vec3> Moving;
        std::shared_ptr<BakedLighting_t> pResult;
        QString strDiagnostic;
        std::atomic<std::shared_ptr<const BakedLighting_t>> Latest;
        std::atomic<std::shared_ptr<const BakedLighting_t>> Refined;
        std::atomic<std::shared_ptr<const InteractiveLighting_t>> History;
        std::atomic_bool Canceled{};
        std::atomic_bool StopRefinement{};
        std::atomic_bool Finished{};
    };

    struct CLightingPreview::WorkerQueue_t : std::enable_shared_from_this<WorkerQueue_t>
    {
        QMutex Mutex;
        bool bRunning{};
        std::function<void()> fnQueued;

        void Submit( std::function<void()> fnJob )
        {
            QMutexLocker Lock( &Mutex );
            fnQueued = std::move( fnJob );

            if ( bRunning )
                return;

            bRunning = true;
            Schedule();
        }

        void Schedule()
        {
            QThreadPool::globalInstance()->start( [pSelf = shared_from_this()]
                                                  {
                                                      std::function<void()> fnCurrent;
                                                      {
                                                          QMutexLocker Lock( &pSelf->Mutex );
                                                          fnCurrent.swap( pSelf->fnQueued );
                                                      }

                                                      if ( fnCurrent )
                                                          fnCurrent();

                                                      QMutexLocker Lock( &pSelf->Mutex );

                                                      if ( pSelf->fnQueued )
                                                          pSelf->Schedule();
                                                      else
                                                          pSelf->bRunning = false;
                                                  } );
        }

        void Discard()
        {
            QMutexLocker Lock( &Mutex );
            fnQueued = {};
        }
    };

    CLightingPreview::~CLightingPreview()
    {
        Cancel();
    }

    QString CLightingPreview::FrameStatus( DocumentVersion_t Version, const std::map<EntityId, Vec3> &Moving ) const
    {
        if ( !m_pResult )
            return QObject::tr( "Preparing lighting" );

        if ( m_bPreviousResources || m_pResult->Version != Version || Moving != m_DisplayedDrag )
            return QObject::tr( "Updating · previous lighting" );

        if ( m_bVerifyingSelection )
            return QObject::tr( "Verifying lighting inputs" );

        if ( m_pResult->KindValue == LightingFrameKind::Compiled )
            return ( !m_pResult->bAdjustedBake ? QObject::tr( "Compiler bake · %1 matched faces" ) : QObject::tr( "Adjusted compiler bake · %1 matched faces" ) ).arg( m_pResult->iCompiledFaces );

        if ( !m_strDiagnostic.isEmpty() && !m_pTask )
            return QObject::tr( "Estimated lighting · %1" ).arg( m_strDiagnostic.section( '\n', 0, 0 ) );

        if ( m_pTask && m_pTask->bFastBake && Moving.empty() )
            return QObject::tr( "Estimated lighting · baking" );

        return m_pResult->KindValue == LightingFrameKind::Interactive ? QObject::tr( "Interactive lighting" ) : QObject::tr( "Estimated lighting" );
    }

    void CLightingPreview::Cancel()
    {
        if ( m_pTask )
        {
            m_pTask->Canceled.store( true, std::memory_order_relaxed );
            m_pTask->StopRefinement.store( true, std::memory_order_relaxed );

            if ( m_pQueue )
                m_pQueue->Discard();
        }
    }

    void CLightingPreview::RetryFailedBake()
    {
        if ( !m_pTask && m_pCommitted && m_pCommitted->KindValue != LightingFrameKind::Compiled )
        {
            m_pCommitted.reset();
            m_CompletedVersion.reset();
            m_strDiagnostic.clear();
        }
    }

    void CLightingPreview::Update( const CDocument &Document, const std::shared_ptr<const TextureLights_t> &pTextureLights,
                                   const std::map<EntityId, Vec3> &MovingLights, std::function<void()> fnFrameReady, bool bFastBake )
    {
        const auto pCache = pTextureLights ? pTextureLights->pCompiled : nullptr;
        const bool bOtherDocument = m_iUsedDocument != Document.Version().iDocumentID;
        const bool bNewInputs = bOtherDocument || m_pUsedLights != pTextureLights;
        m_bCheckingFiles = false;
        const auto pFiles = pCache ? pCache->CheckFiles( fnFrameReady, bNewInputs, m_bCheckingFiles ) : nullptr;
        m_bVerifyingSelection = m_bCheckingFiles && ( bNewInputs || m_bVerifyingSelection );
        const quint64 iDiskStamp = pFiles ? pFiles->iGeneration : 0;

        if ( m_pUsedLights != pTextureLights || m_iUsedStamp != iDiskStamp || bOtherDocument )
        {
            const auto fnProfile = []( const auto &Lights )
            {
                return Lights ? Lights->strProfileID : QString{};
            };

            if ( bOtherDocument || fnProfile( m_pUsedLights ) != fnProfile( pTextureLights ) ||
                 ( m_pUsedLights && pTextureLights && ( m_pUsedLights->Gamma.Engine != pTextureLights->Gamma.Engine || m_pUsedLights->Gamma.bClassicPreview != pTextureLights->Gamma.bClassicPreview ) ) )
                m_pResult.reset();

            m_bPreviousResources = bool( m_pResult );
            m_strDiagnostic.clear();
            m_pInteractive.reset();
            m_pCommitted.reset();
            m_pSettledFrame.reset();
            m_pSettledInteraction.reset();
            m_CompletedVersion.reset();
            m_DisplayedDrag.clear();
            m_pUsedLights = pTextureLights;
            m_iUsedStamp = iDiskStamp;
            m_iUsedDocument = Document.Version().iDocumentID;
        }

        if ( m_bUsedFastBake != bFastBake )
        {
            m_bPreviousResources = bool( m_pResult );
            m_pCommitted.reset();
            m_pSettledFrame.reset();
            m_pSettledInteraction.reset();
            m_CompletedVersion.reset();
            m_strDiagnostic.clear();
            m_bUsedFastBake = bFastBake;
        }

        if ( m_pTask && m_pTask->Version.iDocumentID == Document.Version().iDocumentID && m_pTask->pLights == pTextureLights && m_pTask->iStamp == iDiskStamp )
            if ( auto pHistory = m_pTask->History.load() )
                m_pInteractive = std::move( pHistory );

        if ( m_pTask && ( m_pTask->Version != Document.Version() || m_pTask->pLights != pTextureLights || m_pTask->iStamp != iDiskStamp ||
                          m_pTask->Moving != MovingLights || m_pTask->bFastBake != bFastBake || m_pTask->Canceled ) )
        {
            Cancel();
            m_pTask.reset();
        }

        if ( m_pTask )
        {
            if ( auto pLatest = m_pTask->Latest.load() )
            {
                m_pResult = std::move( pLatest );
                m_bPreviousResources = false;
                m_strDiagnostic.clear();
                m_DisplayedDrag = m_pTask->Moving;
            }

            if ( auto pRefined = m_pTask->Refined.load() )
            {
                m_pSettledFrame = std::move( pRefined );
                m_pSettledInteraction = m_pTask->History.load();
            }
        }

        if ( m_pTask && m_pTask->Finished.load( std::memory_order_acquire ) )
        {
            if ( m_pTask->pResult )
            {
                m_pResult = std::move( m_pTask->pResult );
                m_bPreviousResources = false;
                m_strDiagnostic = m_pTask->strDiagnostic;

                if ( m_pTask->Moving.empty() )
                {
                    m_pCommitted = m_pSettledFrame = m_pResult;
                    m_pSettledInteraction = m_pTask->History.load();
                }

                m_DisplayedDrag = m_pTask->Moving;
                m_CompletedVersion = m_pTask->Version;
            }

            m_pTask.reset();
        }

        if ( m_pTask )
            return;

        if ( MovingLights.empty() && m_pCommitted && m_pCommitted->Version == Document.Version() )
        {
            m_DisplayedDrag.clear();
            m_pResult = m_pCommitted;

            return;
        }

        if ( !MovingLights.empty() && m_CompletedVersion == Document.Version() && m_DisplayedDrag == MovingLights )
            return;

        if ( pCache && MovingLights.empty() )
        {
            QMutexLocker Lock( &pCache->FrameMutex );
            const auto &pCached = bFastBake ? pCache->pFinishedFrame : pCache->pAuthoredFrame;
            const auto iStamp = bFastBake ? pCache->iFinishedStamp : pCache->iAuthoredStamp;

            if ( pCached && iStamp == iDiskStamp && pCached->Version == Document.Version() )
            {
                m_pCommitted = m_pResult = pCached;
                m_bPreviousResources = false;
                m_strDiagnostic = bFastBake ? pCache->strFinishedDiagnostic : QString{};
                m_pSettledFrame = m_pResult;
                m_pSettledInteraction = bFastBake ? pCache->pFinishedInteraction : pCache->pAuthoredInteraction;
                m_CompletedVersion = Document.Version();
                m_DisplayedDrag.clear();

                return;
            }
        }

        m_pTask = std::make_shared<Task_t>();
        m_pTask->Version = Document.Version();
        m_pTask->pLights = pTextureLights;
        m_pTask->bFastBake = bFastBake;
        m_pTask->iStamp = iDiskStamp;
        m_pTask->Moving = MovingLights;

        if ( !m_pQueue )
            m_pQueue = std::make_shared<WorkerQueue_t>();

        m_pQueue->Submit( [pTask = m_pTask, pInput = std::shared_ptr<const CDocument>( Document.ReadSnapshot() ), pCache, pFiles,
                           pHistory = m_pInteractive, fnFrameReady = std::move( fnFrameReady ),
                           pSettled = m_pSettledFrame, pBaseline = m_pSettledInteraction]() mutable
                          {
                              QElapsedTimer ClockValue;
                              ClockValue.start();
                              const auto fnWake = [&]
                              {
                                  if ( fnFrameReady && !pTask->Canceled && QCoreApplication::instance() )
                                      QMetaObject::invokeMethod( QCoreApplication::instance(), fnFrameReady, Qt::QueuedConnection );
                              };

                              const auto Done = qScopeGuard( [&]
                                                             {
                                                                 if ( pCache && pTask->bFastBake && pTask->pResult && pTask->Moving.empty() && !pTask->Canceled &&
                                                                      ( pTask->pResult->KindValue == LightingFrameKind::Compiled || !pTask->pLights->pCompiler ) )
                                                                 {
                                                                     QMutexLocker Lock( &pCache->FrameMutex );
                                                                     pCache->pFinishedFrame = pTask->pResult;
                                                                     pCache->strFinishedDiagnostic = pTask->strDiagnostic;
                                                                     pCache->pFinishedInteraction = pTask->History.load();
                                                                     pCache->iFinishedStamp = pTask->iStamp;
                                                                 }

                                                                 if ( pCache && !pTask->bFastBake && pTask->pResult && pTask->Moving.empty() && !pTask->Canceled )
                                                                 {
                                                                     QMutexLocker Lock( &pCache->FrameMutex );
                                                                     pCache->pAuthoredFrame = pTask->pResult;
                                                                     pCache->pAuthoredInteraction = pTask->History.load();
                                                                     pCache->iAuthoredStamp = pTask->iStamp;
                                                                 }

                                                                 pTask->Finished.store( true, std::memory_order_release );
                                                                 fnWake();
                                                             } );

                              if ( pTask->Canceled )
                                  return;

                              auto Scene = Snapshot( *pInput, pTask->Moving, pTask->pLights.get() );

                              if ( !pCache || !pTask->Moving.empty() || !pTask->bFastBake ||
                                   ( !pTask->pLights->pCompiler && pCache->Builds.isEmpty() && pCache->Mounts.isEmpty() ) )
                                  pInput.reset();

                              if ( pTask->Canceled )
                                  return;

                              ResolveSuns( Scene );
                              AddSurfaceLights( Scene, pTask->pLights.get(), pTask->Canceled );
                              const auto pQuick = [&]
                              {
                                  if ( !pCache )
                                      return AuthoredBake( Scene, pTask->Version, pTask->pLights.get(), pTask->Canceled, &pHistory );

                                  while ( !pCache->InteractionMutex.tryLock( 8 ) )
                                      if ( pTask->Canceled )
                                          return std::shared_ptr<BakedLighting_t>{};

                                  const auto Unlock = qScopeGuard( [&]
                                                                   {
                                                                       pCache->InteractionMutex.unlock();
                                                                   } );

                                  if ( pTask->Canceled )
                                      return std::shared_ptr<BakedLighting_t>{};

                                  if ( pCache->iInteractionStamp == pTask->iStamp && pCache->pInteraction )
                                  {
                                      pHistory = pCache->pInteraction;

                                      if ( pCache->pInteractionFrame->Version == pTask->Version && pCache->InteractionDrag == pTask->Moving )
                                          return pCache->pInteractionFrame;
                                  }

                                  auto pFrame = AuthoredBake( Scene, pTask->Version, pTask->pLights.get(), pTask->Canceled, &pHistory );

                                  if ( pFrame )
                                  {
                                      pCache->pInteraction = pHistory;
                                      pCache->pInteractionFrame = pFrame;
                                      pCache->iInteractionStamp = pTask->iStamp;
                                      pCache->InteractionDrag = pTask->Moving;
                                  }

                                  return pFrame;
                              }();

                              if ( !pQuick || pTask->Canceled )
                                  return;

                              pTask->History.store( pHistory );
                              auto pDisplay = pQuick;
                              const bool bKeepDetail = pSettled && pSettled->KindValue != LightingFrameKind::Interactive && pBaseline && pBaseline->pMesh == pHistory->pMesh;

                              if ( bKeepDetail )
                              {
                                  pDisplay = RelightDetail( *pSettled, *pBaseline, *pHistory, Scene.Models, pTask->Canceled );

                                  if ( !pDisplay )
                                      return;
                              }

                              if ( !pTask->Moving.empty() )
                              {
                                  pTask->pResult = pDisplay;

                                  return;
                              }

                              if ( !pTask->bFastBake )
                              {
                                  const auto Settings = RADSettings( pTask->pLights ? pTask->pLights->pCompiler.get() : nullptr );

                                  if ( !Settings.iBounces || Scene.Lights.empty() )
                                  {
                                      pTask->pResult = pDisplay;

                                      return;
                                  }

                                  pTask->Latest.store( pDisplay );
                                  fnWake();

                                  if ( Scene.Solids.size() > 32 )
                                      while ( ClockValue.elapsed() < 140 && !pTask->Canceled )
                                          QThread::msleep( 8 );

                                  if ( !pTask->Canceled )
                                  {
                                      pTask->pResult = AuthoredBake( Scene, pTask->Version, pTask->pLights.get(), pTask->Canceled );

                                      if ( pTask->pResult )
                                          pTask->pResult->KindValue = LightingFrameKind::Interactive;
                                  }

                                  return;
                              }

                              pTask->Latest.store( pDisplay );
                              fnWake();
                              auto SourceValue = pInput ? std::optional{ SnapshotMap( *pInput ) } : std::nullopt;
                              pInput.reset();

                              while ( pFiles && !pFiles->Ready.load( std::memory_order_acquire ) )
                              {
                                  if ( pTask->Canceled )
                                      return;

                                  QThread::msleep( 2 );
                              }

                              QMap<QString, QByteArray> Digests;
                              const auto Key = SourceValue ? InputHash( *SourceValue, pTask->pLights.get(), pFiles->Resources, &Digests ) : QByteArray{};

                              if ( pCache && !pTask->Canceled )
                              {
                                  if ( const auto pHit = pCache->Current( Key, pTask->iStamp, pTask->pLights->Gamma ) )
                                  {
                                      pTask->pResult = Bake( Scene, pTask->Version, pTask->pLights.get(), pHit, pQuick.get(), pTask->Canceled );

                                      if ( !pTask->pResult && !pTask->Canceled )
                                          pTask->strDiagnostic = QObject::tr( "The BSP has no usable lightmap samples on the authored surfaces." );
                                  }

                                  if ( pTask->pResult )
                                      return;
                              }

                              std::future<std::shared_ptr<CBSPLighting>> Compiler;

                              if ( SourceValue && pCache && pTask->pLights->pCompiler && !Key.isEmpty() )
                              {
                                  Compiler = std::async( std::launch::async, [&]
                                                         {
                                                             while ( ClockValue.elapsed() < 140 && !pTask->Canceled )
                                                                 QThread::msleep( 8 );

                                                             if ( pTask->Canceled )
                                                                 return std::shared_ptr<CBSPLighting>{};

                                                             auto pExact = pCache->Generate( Key, std::move( *SourceValue ), *pTask->pLights, pTask->iStamp, pTask->Canceled, &pTask->strDiagnostic,
                                                                                             pFiles->Resources, Digests );

                                                             if ( !pExact && !pTask->Canceled && pTask->strDiagnostic.isEmpty() )
                                                                 pTask->strDiagnostic = QObject::tr( "The configured compiler did not produce usable lightmaps." );

                                                             if ( pExact )
                                                                 pTask->StopRefinement = true;

                                                             return pExact;
                                                         } );
                              }

                              std::shared_ptr<BakedLighting_t> pRefinement;

                              if ( !Compiler.valid() || !bKeepDetail || !pSettled->iCompiledFaces )
                                  pRefinement = AuthoredBake( Scene, pTask->Version, pTask->pLights.get(), pTask->StopRefinement );

                              if ( pTask->Canceled )
                                  return;

                              if ( !Compiler.valid() )
                              {
                                  if ( pTask->strDiagnostic.isEmpty() && ( !pTask->pLights || !pTask->pLights->pCompiler ) )
                                      pTask->strDiagnostic = QObject::tr( "Choose CSG, BSP and RAD in Options → Build Programs to bake this map." );

                                  pTask->pResult = std::move( pRefinement );

                                  return;
                              }

                              if ( pRefinement && !pTask->StopRefinement )
                              {
                                  pTask->Refined.store( pRefinement );
                                  pTask->Latest.store( pRefinement );
                                  fnWake();
                              }

                              const auto pExact = Compiler.get();

                              if ( pTask->Canceled )
                                  return;

                              if ( pExact )
                              {
                                  pTask->pResult = Bake( Scene, pTask->Version, pTask->pLights.get(), pExact, pQuick.get(), pTask->Canceled );

                                  if ( !pTask->pResult && !pTask->Canceled )
                                      pTask->strDiagnostic = QObject::tr( "The compiler produced no usable lightmap samples on the authored surfaces." );
                              }

                              if ( !pTask->pResult && !pTask->Canceled )
                                  pTask->pResult = pRefinement ? std::move( pRefinement ) : AuthoredBake( Scene, pTask->Version, pTask->pLights.get(), pTask->Canceled );
                          } );
    }
}
