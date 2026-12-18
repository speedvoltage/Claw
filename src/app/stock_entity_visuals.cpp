#include "stock_entity_visuals.h"

#include "assets/fgd.h"
#include "game_profiles.h"
#include "pack_directory.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSettings>
#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <limits>
#include <locale>
#include <numbers>
#include <span>
#include <sstream>
#include <string_view>

namespace pble
{
    enum class StockPose
    {
        Still,
        FirstSequence,
        Idle,
        Scientist,
        SittingScientist,
        DeadScientist,
        DeadBarney,
        Grunt,
        DeadGrunt,
        DeadHev,
        Turret,
        Snark,
        SnarkNest,
        Satchel,
        Tripmine,
        TripminePickup,
        PlayerStart
    };

    struct StockStudioModel_t
    {
        std::string_view strClassname;
        const char *pszFilename;
        StockPose Pose = StockPose::Still;
    };

    namespace
    {
        std::string PropertyValue( const MapEntity_t &Entity, const char *pszKey )
        {
            const auto Property = std::find_if( Entity.Properties.rbegin(), Entity.Properties.rend(), [&]( const auto &Pair )
                                                {
                                                    return QString::fromStdString( Pair.first ).compare( pszKey, Qt::CaseInsensitive ) == 0;
                                                } );

            return Property == Entity.Properties.rend() ? std::string{} : Property->second;
        }

        double NumericProperty( const MapEntity_t &Entity, const char *pszKey, double dblFallback )
        {
            bool bOk = false;
            const double dblValue = QString::fromStdString( PropertyValue( Entity, pszKey ) ).toDouble( &bOk );

            return bOk && std::isfinite( dblValue ) ? dblValue : dblFallback;
        }

        Vec3 VectorProperty( const MapEntity_t &Entity, const char *pszKey, Vec3 vecFallback )
        {
            std::istringstream Input( PropertyValue( Entity, pszKey ) );
            Input.imbue( std::locale::classic() );
            Vec3 vecValue;

            return Input >> vecValue.dblX >> vecValue.dblY >> vecValue.dblZ && ( Input >> std::ws ).eof() && IsFinite( vecValue ) ? vecValue : vecFallback;
        }

        Vec3 PointAngles( const MapEntity_t &Entity )
        {
            const auto dblYaw = NumericProperty( Entity, "angle", 0 );

            return VectorProperty( Entity, "angles",
                                   dblYaw == -1 ? Vec3{ -90, 0, 0 } : dblYaw == -2 ? Vec3{ 90, 0, 0 }
                                                                                   : Vec3{ 0, dblYaw, 0 } );
        }

        Vec3 RenderColor( const MapEntity_t &Entity )
        {
            const auto vecColor = VectorProperty( Entity, "rendercolor", { 255, 255, 255 } );

            return { std::clamp( vecColor.dblX, 0.0, 255.0 ) / 255, std::clamp( vecColor.dblY, 0.0, 255.0 ) / 255,
                     std::clamp( vecColor.dblZ, 0.0, 255.0 ) / 255 };
        }

        std::optional<Vec3> BulbColor( const MapEntity_t &Entity, const FGDClass_t *pDefinition, const QString &strPath )
        {
            const auto strClassname = FoldedEntityName( Entity.strClassName );
            const bool bLightClass = strClassname == "light" || strClassname == "light_environment";
            const auto strName = QStringView( strPath ).sliced( strPath.lastIndexOf( '/' ) + 1 );

            if ( !bLightClass && strName.compare( u"lightbulb.spr", Qt::CaseInsensitive ) &&
                 strName.compare( u"light.spr", Qt::CaseInsensitive ) && strName.compare( u"light_environment.spr", Qt::CaseInsensitive ) )
                return {};

            auto strValue = EntityProperty( Entity, "_light" );

            if ( !strValue.empty() )
                return ParseLightColorBrightness( strValue ).vecColor;

            if ( pDefinition )
            {
                const auto Field = std::ranges::find_if( pDefinition->Properties, []( const FGDProperty_t &P )
                                                         {
                                                             return FoldedEntityName( P.strKey ) == "_light";
                                                         } );

                if ( Field != pDefinition->Properties.end() )
                    return ParseLightColorBrightness( Field->DefaultValue.value_or( "" ) ).vecColor;
            }

            return bLightClass ? std::optional<Vec3>{ { 1, 1, 1 } } : std::nullopt;
        }

        double EntityScale( const MapEntity_t &Entity )
        {
            const auto dblValue = NumericProperty( Entity, "scale", 1 );

            return dblValue > 0 ? std::clamp( dblValue, MIN_POINT_SCALE, MAX_POINT_SCALE ) : 1;
        }

        struct StockIcon_t
        {
            std::string_view strClassname;
            const char *pszSprite;
            const char *pszClassic = nullptr;
        };

        constexpr StockIcon_t ICONS[] = {
            { "ambient_generic", "ambient_generic", "speaker" }, { "env_global", "env_global" }, { "env_sound", "speaker" }, { "light", "light", "lightbulb" }, { "light_environment", "light_environment", "lightbulb" }, { "multi_manager", "multi_manager" }, { "multisource", "multisource" }, { "speaker", "speaker" }, { "trigger_auto", "trigger_auto" }, { "trigger_camera", "trigger_camera" }, { "trigger_changetarget", "trigger_changetarget" }, { "trigger_relay", "trigger_relay" } };

        constexpr StockStudioModel_t MODELS[] = {
            { "ammo_357", "w_357ammobox" },
            { "ammo_9mmar", "w_9mmarclip" },
            { "ammo_9mmbox", "w_chainammo" },
            { "ammo_9mmclip", "w_9mmclip" },
            { "ammo_argrenades", "w_argrenade" },
            { "ammo_buckshot", "w_shotbox" },
            { "ammo_crossbow", "w_crossbow_clip" },
            { "ammo_egonclip", "w_chainammo" },
            { "ammo_gaussclip", "w_gaussammo" },
            { "ammo_glockclip", "w_9mmclip" },
            { "ammo_mp5clip", "w_9mmarclip" },
            { "ammo_mp5grenades", "w_argrenade" },
            { "ammo_rpgclip", "w_rpgammo" },
            { "grenade", "grenade" },
            { "info_player_coop", "player", StockPose::PlayerStart },
            { "info_player_deathmatch", "player", StockPose::PlayerStart },
            { "info_player_start", "player", StockPose::PlayerStart },
            { "item_airtank", "w_oxygen" },
            { "item_antidote", "w_antidote" },
            { "item_battery", "w_battery" },
            { "item_healthkit", "w_medkit" },
            { "item_longjump", "w_longjump" },
            { "item_security", "w_security" },
            { "item_sodacan", "can" },
            { "item_suit", "w_suit" },
            { "monster_alien_controller", "controller", StockPose::Idle },
            { "monster_alien_grunt", "agrunt", StockPose::Idle },
            { "monster_alien_slave", "islave", StockPose::Idle },
            { "monster_apache", "apache", StockPose::FirstSequence },
            { "monster_babycrab", "baby_headcrab", StockPose::Idle },
            { "monster_barnacle", "barnacle", StockPose::Idle },
            { "monster_barney", "barney", StockPose::Idle },
            { "monster_barney_dead", "barney", StockPose::DeadBarney },
            { "monster_bigmomma", "big_mom", StockPose::Idle },
            { "monster_bloater", "floater", StockPose::Idle },
            { "monster_bullchicken", "bullsquid", StockPose::Idle },
            { "monster_cockroach", "roach", StockPose::Idle },
            { "monster_flyer", "boid", StockPose::FirstSequence },
            { "monster_gargantua", "garg", StockPose::Idle },
            { "monster_gman", "gman", StockPose::Idle },
            { "monster_headcrab", "headcrab", StockPose::Idle },
            { "monster_hevsuit_dead", "player", StockPose::DeadHev },
            { "monster_hgrunt_dead", "hgrunt", StockPose::DeadGrunt },
            { "monster_houndeye", "houndeye", StockPose::Idle },
            { "monster_human_assassin", "hassassin", StockPose::Idle },
            { "monster_human_grunt", "hgrunt", StockPose::Grunt },
            { "monster_ichthyosaur", "icky", StockPose::Idle },
            { "monster_leech", "leech", StockPose::FirstSequence },
            { "monster_miniturret", "miniturret", StockPose::Turret },
            { "monster_nihilanth", "nihilanth", StockPose::FirstSequence },
            { "monster_osprey", "osprey", StockPose::FirstSequence },
            { "monster_player", "player", StockPose::Idle },
            { "monster_rat", "bigrat", StockPose::Idle },
            { "monster_satchel", "w_satchel", StockPose::Satchel },
            { "monster_scientist", "scientist", StockPose::Scientist },
            { "monster_scientist_dead", "scientist", StockPose::DeadScientist },
            { "monster_sentry", "sentry", StockPose::FirstSequence },
            { "monster_sitting_scientist", "scientist", StockPose::SittingScientist },
            { "monster_snark", "w_squeak", StockPose::Snark },
            { "monster_tentacle", "tentacle2", StockPose::FirstSequence },
            { "monster_tripmine", "v_tripmine", StockPose::Tripmine },
            { "monster_turret", "turret", StockPose::Turret },
            { "monster_vortigaunt", "islave", StockPose::Idle },
            { "monster_zombie", "zombie", StockPose::Idle },
            { "weapon_357", "w_357" },
            { "weapon_9mmar", "w_9mmar" },
            { "weapon_9mmhandgun", "w_9mmhandgun" },
            { "weapon_crossbow", "w_crossbow" },
            { "weapon_crowbar", "w_crowbar" },
            { "weapon_egon", "w_egon" },
            { "weapon_gauss", "w_gauss" },
            { "weapon_glock", "w_9mmhandgun" },
            { "weapon_handgrenade", "w_grenade" },
            { "weapon_hornetgun", "w_hgun" },
            { "weapon_mp5", "w_9mmar" },
            { "weapon_python", "w_357" },
            { "weapon_rpg", "w_rpg" },
            { "weapon_satchel", "w_satchel" },
            { "weapon_shotgun", "w_shotgun" },
            { "weapon_snark", "w_sqknest", StockPose::SnarkNest },
            { "weapon_tripmine", "v_tripmine", StockPose::TripminePickup },
            { "weaponbox", "w_weaponbox" },
            { "xen_hair", "hair", StockPose::FirstSequence },
            { "xen_plantlight", "light", StockPose::Idle },
            { "xen_spore_large", "fungus(large)", StockPose::FirstSequence },
            { "xen_spore_medium", "fungus", StockPose::FirstSequence },
            { "xen_spore_small", "fungus(small)", StockPose::FirstSequence },
            { "xen_tree", "tree", StockPose::Idle },
        };
        static_assert( std::ranges::is_sorted( MODELS, {}, &StockStudioModel_t::strClassname ) );

        const StockStudioModel_t *StockModel( const MapEntity_t &Entity )
        {
            const auto Folded = QByteArray::fromStdString( Entity.strClassName ).toLower();
            std::string_view strClassname( Folded.constData(), Folded.size() );

            if ( strClassname == "world_items" )
            {
                constexpr std::string_view ITEMS[] = { "item_antidote", "item_security", "item_battery", "item_suit" };
                const auto dblType = NumericProperty( Entity, "type", 0 );

                if ( dblType < 42 || dblType > 45 || dblType != int( dblType ) )
                    return nullptr;

                strClassname = ITEMS[int( dblType ) - 42];
            }

            const auto pFound = std::ranges::lower_bound( MODELS, strClassname, {}, &StockStudioModel_t::strClassname );

            return pFound != std::end( MODELS ) && pFound->strClassname == strClassname ? pFound : nullptr;
        }

        void SelectBodygroup( PointStudioView_t &View, std::size_t iGroup, int iChoice )
        {
            if ( iGroup >= View.pPreview->BodyParts.size() )
                return;

            const auto &Part = View.pPreview->BodyParts[iGroup];

            if ( std::size_t( iChoice ) >= Part.Models.size() )
                return;

            const int iCurrent = ( View.iBody / Part.iBase ) % int( Part.Models.size() );
            const auto iNext = View.iBody + std::int64_t( iChoice - iCurrent ) * Part.iBase;

            if ( iNext <= std::numeric_limits<int>::max() )
                View.iBody = int( iNext );
        }

        void SelectCorpsePose( PointStudioView_t &View, const MapEntity_t &Entity, std::span<const QStringView> Poses )
        {
            const auto dblIndex = NumericProperty( Entity, "pose", 0 );
            const auto iPose = dblIndex >= 0 && dblIndex < double( Poses.size() ) ? std::size_t( dblIndex ) : 0;
            View.iSequence = View.pPreview->SequenceIndex( Poses[iPose] );
            View.dblFrameRate = 0;
        }
    }

    PointEntityAsset_t ResolvePointEntityAsset( const MapEntity_t &Entity, const FGDClass_t *pDefinition )
    {
        PointEntityAsset_t Asset;

        if ( FoldedEntityName( Entity.strClassName ) == "light_spot" )
            return Asset;

        Asset.strPath = QString::fromStdString( PropertyValue( Entity, "model" ) ).trimmed();
        const auto Classname = QByteArray::fromStdString( Entity.strClassName ).toLower();
        Asset.bExpectsSprite = Classname == "env_sprite" || Classname == "env_glow" || Classname == "cycler_sprite";

        if ( pDefinition )
        {
            Asset.Sequence = pDefinition->Sequence;

            if ( pDefinition->SequenceName )
                Asset.strSequenceName = QString::fromStdString( *pDefinition->SequenceName );

            Asset.Body = pDefinition->Body;
            Asset.Skin = pDefinition->Skin;

            if ( pDefinition->VisualHelper )
                Asset.bExpectsSprite = *pDefinition->VisualHelper != FGDVisualHelper::Studio;
            else
                Asset.bExpectsSprite |= pDefinition->Sprite.has_value() || pDefinition->IconSprite.has_value();
        }

        if ( Asset.strPath.isEmpty() && pDefinition )
        {
            const auto fnHasFile = []( const std::optional<std::string> &Hint )
            {
                return Hint && !Hint->empty();
            };

            const auto fnUses = [&]( FGDVisualHelper Hint )
            {
                return !pDefinition->VisualHelper || *pDefinition->VisualHelper == Hint;
            };

            if ( fnUses( FGDVisualHelper::IconSprite ) && fnHasFile( pDefinition->IconSprite ) )
            {
                Asset.strPath = QString::fromStdString( *pDefinition->IconSprite );
                Asset.strHelperSource = QString::fromStdU16String( pDefinition->IconSource.generic_u16string() );
                Asset.bIcon = true;
            }
            else if ( fnUses( FGDVisualHelper::Sprite ) && fnHasFile( pDefinition->Sprite ) )
            {
                Asset.strPath = QString::fromStdString( *pDefinition->Sprite );
                Asset.strHelperSource = QString::fromStdU16String( pDefinition->SpriteSource.generic_u16string() );
            }
            else if ( fnUses( FGDVisualHelper::Studio ) && fnHasFile( pDefinition->Studio ) )
            {
                Asset.strPath = QString::fromStdString( *pDefinition->Studio );
                Asset.strHelperSource = QString::fromStdU16String( pDefinition->StudioSource.generic_u16string() );
            }
            else
            {
                for ( const auto &Field : pDefinition->Properties )
                {
                    const auto strType = QString::fromStdString( Field.strType );

                    if ( QString::fromStdString( Field.strKey ).compare( "model", Qt::CaseInsensitive ) != 0 &&
                         !( Asset.bExpectsSprite && strType.compare( "sprite", Qt::CaseInsensitive ) == 0 ) &&
                         !( pDefinition->Studio && strType.compare( "studio", Qt::CaseInsensitive ) == 0 ) )
                        continue;

                    Asset.bExpectsSprite |= strType.compare( "sprite", Qt::CaseInsensitive ) == 0;
                    Asset.strPath = QString::fromStdString( PropertyValue( Entity, Field.strKey.c_str() ) ).trimmed();

                    if ( Asset.strPath.isEmpty() && Field.DefaultValue )
                        Asset.strPath = QString::fromStdString( *Field.DefaultValue ).trimmed();

                    if ( !Asset.strPath.isEmpty() )
                        break;
                }
            }
        }

        Asset.strPath.replace( '\\', '/' );
        Asset.bExpectsSprite |= Asset.strPath.endsWith( ".spr", Qt::CaseInsensitive );

        if ( pDefinition && pDefinition->VisualHelper == FGDVisualHelper::IconSprite && pDefinition->IconSprite == "" &&
             Asset.strPath.endsWith( ".spr", Qt::CaseInsensitive ) )
        {
            Asset.bIcon = true;
            Asset.strHelperSource = QString::fromStdU16String( pDefinition->IconSource.generic_u16string() );
        }

        const auto pIcon = std::ranges::find( ICONS, std::string_view( Classname.constData(), Classname.size() ), &StockIcon_t::strClassname );

        if ( pIcon != std::end( ICONS ) && ( Asset.bIcon || ( Asset.strPath.isEmpty() && !Asset.bExpectsSprite ) ) )
        {
            const auto fnIconPath = []( const char *pszName )
            {
                return QStringLiteral( "sprites/" ) + QLatin1StringView( pszName ) + ".spr";
            };

            if ( Asset.strPath.isEmpty() )
            {
                Asset.strPath = fnIconPath( pIcon->pszSprite );
                Asset.bIcon = true;
                Asset.bExpectsSprite = true;
            }

            if ( Asset.strPath.compare( fnIconPath( pIcon->pszSprite ), Qt::CaseInsensitive ) == 0 ||
                 ( pIcon->pszClassic && Asset.strPath.compare( fnIconPath( pIcon->pszClassic ), Qt::CaseInsensitive ) == 0 ) )
                Asset.strStockIcon = fnIconPath( pIcon->pszSprite );
        }

        if ( Asset.bIcon )
        {
            Asset.LightIconColor = BulbColor( Entity, pDefinition, Asset.strPath );
        }
        else
        {
            if ( const auto *pStock = StockModel( Entity ) )
            {
                const auto strPath = QStringLiteral( "models/" ) + QLatin1StringView( pStock->pszFilename ) + QStringLiteral( ".mdl" );

                if ( Asset.strPath.isEmpty() && !Asset.bExpectsSprite )
                    Asset.strPath = strPath;

                if ( Asset.strPath.compare( strPath, Qt::CaseInsensitive ) == 0 )
                    Asset.pStock = pStock;
            }
        }

        return Asset;
    }

    static void ApplyStockStudioDefaults( PointStudioView_t &View, const StockStudioModel_t &Stock, const MapEntity_t &Entity )
    {
        constexpr QStringView SCIENTIST_POSES[] = { u"lying_on_back", u"lying_on_stomach", u"dead_sitting", u"dead_hang",
                                                    u"dead_table1", u"dead_table2", u"dead_table3" };
        constexpr QStringView BARNEY_POSES[] = { u"lying_on_back", u"lying_on_side", u"lying_on_stomach" };
        constexpr QStringView GRUNT_POSES[] = { u"deadstomach", u"deadside", u"deadsitting" };
        constexpr QStringView HEV_POSES[] = { u"deadback", u"deadsitting", u"deadstomach", u"deadtable" };
        const auto Pose = Stock.Pose;

        if ( Pose == StockPose::Idle || Pose == StockPose::Scientist || Pose == StockPose::Grunt )
        {
            constexpr int IDLE_ACTIVITY = 1;
            const auto &Sequences = View.pPreview->Sequences;
            const auto Idle = std::ranges::find( Sequences, IDLE_ACTIVITY, &StudioSequence_t::iActivity );

            if ( Idle != Sequences.end() )
                View.iSequence = int( Idle - Sequences.begin() );
        }

        if ( Pose == StockPose::Scientist || Pose == StockPose::SittingScientist || Pose == StockPose::DeadScientist )
        {
            if ( NumericProperty( Entity, "body", 0 ) == -1 )
                View.iBody = int( Entity.ID.nNumber % 4 );

            View.iSkin = View.iBody == 2 ? 1 : 0;
        }

        switch ( Pose )
        {
        case StockPose::PlayerStart:
            View.iSequence = 2;

            break;
        case StockPose::SittingScientist:
            View.iSequence = View.pPreview->SequenceIndex( u"sitlookleft" );

            break;
        case StockPose::DeadScientist:
            SelectCorpsePose( View, Entity, SCIENTIST_POSES );

            break;
        case StockPose::DeadBarney:
            SelectCorpsePose( View, Entity, BARNEY_POSES );

            break;
        case StockPose::DeadHev:
            if ( PropertyValue( Entity, "body" ).empty() )
                View.iBody = 1;

            SelectCorpsePose( View, Entity, HEV_POSES );

            break;
        case StockPose::Grunt:
        {
            const int iEquipment = int( std::clamp( NumericProperty( Entity, "weapons", 0 ), 0.0, double( INT_MAX ) ) );

            if ( iEquipment & 8 )
            {
                SelectBodygroup( View, 1, 2 );
                SelectBodygroup( View, 2, 1 );
            }
            else if ( iEquipment & 4 )
            {
                SelectBodygroup( View, 1, 3 );
                View.iSkin = 1;
            }

            break;
        }
        case StockPose::DeadGrunt:
        {
            const int iBody = View.iBody;

            if ( iBody <= 3 )
            {
                View.iBody = 0;
                SelectBodygroup( View, 1, iBody % 2 );
                SelectBodygroup( View, 2, iBody >= 2 ? 2 : 0 );
            }

            SelectCorpsePose( View, Entity, GRUNT_POSES );

            break;
        }
        case StockPose::Turret:
            if ( NumericProperty( Entity, "orientation", 0 ) == 1 )
            {
                const auto angAngles = PointAngles( Entity );
                View.Rotation = BrushTransform_t::Rotation( { angAngles.dblZ, 180, angAngles.dblY + 180 } );
            }

            break;
        case StockPose::Tripmine:
        case StockPose::TripminePickup:
            if ( PropertyValue( Entity, "body" ).empty() )
                View.iBody = 3;

            View.iSequence = View.pPreview->SequenceIndex( Pose == StockPose::Tripmine ? u"world" : u"ground" );
            View.dblFrameRate = 0;

            break;
        case StockPose::Snark:
            View.iSequence = View.pPreview->SequenceIndex( u"run" );

            break;
        case StockPose::SnarkNest:
            View.iSequence = View.pPreview->SequenceIndex( u"idle" );

            break;
        case StockPose::Satchel:
            View.iSequence = View.pPreview->SequenceIndex( u"onback" );
            View.dblFrameRate = 0;

            break;
        case StockPose::Still:
            View.dblFrameRate = 0;

            break;
        default:
            break;
        }
    }

    PointStudioView_t MakePointStudioView( std::shared_ptr<const StudioPreview_t> pPreview, const MapEntity_t &Entity,
                                           const PointEntityAsset_t &Asset )
    {
        const auto angAngles = PointAngles( Entity );
        const auto fnIndex = [&]( const char *pszKey, int iFallback = 0 )
        {
            return int( std::clamp( NumericProperty( Entity, pszKey, iFallback ), 0.0, double( INT_MAX ) ) );
        };

        PointStudioView_t View{ std::move( pPreview ), BrushTransform_t::Rotation( { angAngles.dblZ, angAngles.dblX, angAngles.dblY } ),
                                fnIndex( "body", Asset.Body.value_or( 0 ) ) };

        if ( !View.pPreview )
            return View;

        if ( Asset.pStock )
            ApplyStockStudioDefaults( View, *Asset.pStock, Entity );

        View.iSkin = fnIndex( "skin", Asset.Skin.value_or( View.iSkin ) );

        if ( Asset.Sequence )
            View.iSequence = *Asset.Sequence;
        else if ( !Asset.strSequenceName.isEmpty() )
            View.iSequence = View.pPreview->SequenceIndex( Asset.strSequenceName, View.iSequence );

        const auto strSequenceName = QString::fromStdString( PropertyValue( Entity, "sequence" ) ).trimmed();

        if ( !strSequenceName.isEmpty() )
            View.iSequence = View.pPreview->SequenceIndex( strSequenceName, fnIndex( "sequence", View.iSequence ) );

        if ( std::size_t( View.iSequence ) >= View.pPreview->Sequences.size() )
            View.iSequence = 0;

        View.dblInitialFrame = std::clamp( NumericProperty( Entity, "frame", 0 ), 0.0, 255.0 );
        View.dblFrameRate = std::clamp( NumericProperty( Entity, "framerate", View.dblFrameRate ), -100.0, 100.0 );
        View.dblScale = EntityScale( Entity );
        View.iRenderMode = fnIndex( "rendermode" );

        if ( View.iRenderMode != 0 )
        {
            if ( View.iRenderMode == 1 )
                View.vecTint = RenderColor( Entity );

            View.dblOpacity = std::clamp( NumericProperty( Entity, "renderamt", 255 ), 0.0, 255.0 ) / 255;
        }

        return View;
    }

    PointSpriteView_t MakePointSpriteView( std::shared_ptr<const SpritePreview_t> pPreview, const MapEntity_t &Entity, const PointEntityAsset_t &Asset )
    {
        PointSpriteView_t View;
        View.pPreview = std::move( pPreview );

        if ( !View.pPreview || View.pPreview->FramesValue.empty() )
            return View;

        if ( Asset.bIcon )
        {
            const auto Size = View.pPreview->FramesValue.front().Image.size();
            View.dblScale = 32.0 / std::max( Size.width(), Size.height() );
            View.dblFrameRate = 0;

            if ( Asset.LightIconColor )
            {
                View.vecColor = *Asset.LightIconColor;
                View.bLightIcon = true;
            }

            return View;
        }

        View.angAngles = PointAngles( Entity );
        View.vecColor = RenderColor( Entity );

        if ( View.vecColor == Vec3{} )
            View.vecColor = { 1, 1, 1 };

        View.dblScale = EntityScale( Entity );
        View.dblFrameRate = std::clamp( NumericProperty( Entity, "framerate", 10 ), 0.0, 240.0 );
        View.iInitialFrame = std::size_t( std::clamp( NumericProperty( Entity, "frame", 0 ), 0.0, double( MAX_SPRITE_FRAMES - 1 ) ) );
        const auto dblMode = NumericProperty( Entity, "rendermode", 0 );

        if ( dblMode == 3 || dblMode == 5 )
            View.Blend = SpriteBlend::Additive;
        else if ( dblMode != 0 )
            View.Blend = SpriteBlend::Alpha;

        if ( dblMode != 0 )
            View.dblOpacity = std::clamp( NumericProperty( Entity, "renderamt", 255 ), 0.0, 255.0 ) / 255;

        return View;
    }

    std::optional<Vec3> ScriptedSequenceDirection( const MapEntity_t &Entity )
    {
        const auto Classname = QByteArray::fromStdString( Entity.strClassName ).toLower();

        if ( Classname != "scripted_sequence" && Classname != "aiscripted_sequence" )
            return {};

        const auto angAngles = PointAngles( Entity ) * ( std::numbers::pi / 180 );

        return Vec3{ std::cos( angAngles.dblX ) * std::cos( angAngles.dblY ), std::cos( angAngles.dblX ) * std::sin( angAngles.dblY ), -std::sin( angAngles.dblX ) };
    }

    namespace
    {
        bool SafeRelative( const QString &strName )
        {
            return !strName.isEmpty() && strName != "." && strName != ".." && QDir::isRelativePath( strName ) &&
                   !strName.contains( ':' ) && !strName.startsWith( "../" );
        }

        QString MountedFile( const QString &strRoot, const QString &strRelative )
        {
            const auto strCanonicalRoot = QFileInfo( strRoot ).canonicalFilePath();

            if ( strCanonicalRoot.isEmpty() )
                return {};

            QDir Directory( strCanonicalRoot );
            QFileInfo File( Directory.filePath( strRelative ) );

            if ( !File.isFile() )
            {
                for ( const auto &strSegment : strRelative.split( '/' ) )
                {
                    const auto Siblings = Directory.entryList( { strSegment }, QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot );
                    const auto Match = std::ranges::find_if( Siblings, [&]( const QString &strName )
                                                             {
                                                                 return strName.compare( strSegment, Qt::CaseInsensitive ) == 0;
                                                             } );

                    if ( Match == Siblings.end() )
                        return {};

                    File.setFile( Directory.filePath( *Match ) );
                    Directory.setPath( File.filePath() );
                }
            }

            const auto strCanonical = File.canonicalFilePath();

            if ( strCanonical.isEmpty() || !File.isFile() || !SafeRelative( QDir( strCanonicalRoot ).relativeFilePath( strCanonical ) ) )
                return {};

            return strCanonical;
        }

        std::optional<PackEntry_t> SpritePackEntry( QFile &File, const QString &strRelative )
        {
            const auto Entry = FindPackEntry( File, strRelative );

            return Entry && std::size_t( Entry->nSize ) <= MAX_SPRITE_BYTES ? Entry : std::nullopt;
        }

        QString FindHelper( const QString &strRoot, const QString &strRelative )
        {
            if ( auto strLoose = MountedFile( strRoot, strRelative ); !strLoose.isEmpty() )
                return strLoose;

            const auto strPack = MountedFile( strRoot, QStringLiteral( "sprites.pak" ) );
            QFile File( strPack );

            if ( !strPack.isEmpty() && SpritePackEntry( File, strRelative ) )
                return strPack + "!/" + strRelative;

            return {};
        }
    }

    QString ResolveEntityAssetFile( const GameProfile_t &Profile, const PointEntityAsset_t &Asset )
    {
        const auto strRelative = QDir::cleanPath( QString( Asset.strPath ).replace( '\\', '/' ) );

        if ( !SafeRelative( strRelative ) )
            return {};

        auto Roots = Profile.ResourceRoots();
        QStringList Names{ strRelative };
        const auto strPrefix = strRelative.endsWith( ".mdl", Qt::CaseInsensitive ) ? QStringLiteral( "models/" ) : strRelative.endsWith( ".spr", Qt::CaseInsensitive ) ? QStringLiteral( "sprites/" )
                                                                                                                                                                       : QString{};

        if ( !strPrefix.isEmpty() && !strRelative.startsWith( strPrefix, Qt::CaseInsensitive ) )
            Names.append( strPrefix + strRelative );

        for ( const auto &strRoot : Roots )
            for ( const auto &strName : Names )
                if ( auto strFile = MountedFile( strRoot, strName ); !strFile.isEmpty() )
                    return strFile;

        if ( !Asset.strHelperSource.isEmpty() )
            Roots.prepend( QFileInfo( Asset.strHelperSource ).absolutePath() );

        for ( const auto &strFGD : Profile.FGDFiles )
            Roots.append( QFileInfo( Profile.ResourcePath( strFGD ) ).absolutePath() );

        Roots.removeDuplicates();

        if ( !Asset.bIcon )
        {
            if ( !Asset.strHelperSource.isEmpty() )
                for ( const auto &strName : Names )
                    if ( auto strFile = MountedFile( Roots.front(), strName ); !strFile.isEmpty() )
                        return strFile;

            return {};
        }

        for ( const auto &strFGDRoot : QStringList( Roots ) )
        {
            QDir Directory( strFGDRoot );

            for ( int iLoopIndex = 0; iLoopIndex < 2; ++iLoopIndex )
            {
                const auto strLeaf = Directory.dirName().toLower();

                if ( ( strLeaf != "fgd" && strLeaf != "halflife" && strLeaf != "half-life" ) || !Directory.cdUp() )
                    break;

                Roots.append( Directory.absolutePath() );
            }
        }

        if ( QCoreApplication::instance() )
            Roots.append( QCoreApplication::applicationDirPath() );

        Roots.removeDuplicates();

        for ( const auto &strRoot : Roots )
            for ( const auto &strName : Names )
                if ( auto strFile = FindHelper( strRoot, strName ); !strFile.isEmpty() )
                    return strFile;

        QStringList Editors;

        if ( !Profile.strGameDirectory.isEmpty() )
            Editors.append( QDir( Profile.strGameDirectory ).absoluteFilePath( "../JACK" ) );
#ifdef Q_OS_WIN
        const auto strSteam = QSettings( QStringLiteral( "HKEY_CURRENT_USER\\Software\\Valve\\Steam" ), QSettings::NativeFormat )
                                  .value( QStringLiteral( "SteamPath" ) )
                                  .toString();

        if ( !strSteam.isEmpty() )
            Editors.append( QDir( strSteam ).filePath( "steamapps/common/JACK" ) );
#endif

        if ( !Asset.strStockIcon.isEmpty() )
            Names.prepend( Asset.strStockIcon );

        Names.removeDuplicates();
        Editors.removeDuplicates();

        for ( const auto &strEditor : Editors )
            for ( const auto &strName : Names )
                if ( auto strFile = FindHelper( strEditor, strName ); !strFile.isEmpty() )
                    return strFile;

        return {};
    }

    std::shared_ptr<const StudioPreview_t> ReadEntityStudioPreview( const GameProfile_t &Profile, const PointEntityAsset_t &Asset )
    {
        const auto strModel = ResolveEntityAssetFile( Profile, Asset );

        return ReadStudioPreviewFile( strModel, [&]( const QString &strName )
                                      {
                                          auto Companion = Asset;
                                          Companion.strPath = strName.startsWith( "models/", Qt::CaseInsensitive ) ? strName : QDir( QFileInfo( Asset.strPath ).path() ).filePath( strName );

                                          return ResolveEntityAssetFile( Profile, Companion );
                                      } );
    }

    PointStudioView_t SpotLightStudio( const SpotLightGuide_t &Light )
    {
        static const std::shared_ptr<const StudioPreview_t> pModel = []
        {
            auto pResult = std::make_shared<StudioPreview_t>();
            pResult->Bounds = { { -7.5, -6, -6 }, { 11, 6, 6 } };

            StudioBone_t Bone;
            Bone.iParent = -1;
            Bone.VertexBounds = pResult->Bounds;
            pResult->Bones.push_back( Bone );

            for ( const auto iColor : { qRgb( 220, 220, 220 ), qRgb( 255, 255, 255 ) } )
            {
                StudioTexture_t Texture;
                Texture.Image = QImage( 2, 2, QImage::Format_RGBA8888 );
                Texture.Image.fill( iColor );
                Texture.bFullbright = pResult->Textures.size() == 1;
                pResult->Textures.push_back( std::move( Texture ) );
            }

            pResult->Skins.push_back( { 0, 1 } );
            std::vector<StudioMesh_t> Meshes{ { 0, {} }, { 1, {} } };
            const auto fnTriangle = [&]( int iMaterial, QVector3D vecA, QVector3D vecB, QVector3D vecC )
            {
                const auto vecNormal = QVector3D::crossProduct( vecB - vecA, vecC - vecA ).normalized();

                for ( const auto vecVertex : { vecA, vecB, vecC } )
                    Meshes[iMaterial].Triangles.push_back( { vecVertex, {}, vecNormal } );
            };

            const auto fnQuad = [&]( int iMaterial, QVector3D vecA, QVector3D vecB, QVector3D vecC, QVector3D vecD )
            {
                fnTriangle( iMaterial, vecA, vecB, vecC );
                fnTriangle( iMaterial, vecA, vecC, vecD );
            };

            const auto fnRim = []( float flX, float flRadius, int iSide )
            {
                const double dblAngle = ( iSide + 0.5 ) * std::numbers::pi / 4;

                return QVector3D( flX, flRadius * float( std::cos( dblAngle ) ), flRadius * float( std::sin( dblAngle ) ) );
            };

            constexpr std::array<std::pair<float, float>, 5> RINGS{ { { -7.5f, 4.1f }, { -7, 4.5f }, { -6.6f, 4.25f }, { -6.3f, 4.5f }, { 1.5f, 4.5f } } };

            for ( int iLoopIndex = 0; iLoopIndex < 8; ++iLoopIndex )
            {
                for ( std::size_t iInnerIndex = 1; iInnerIndex < RINGS.size(); ++iInnerIndex )
                {
                    const auto [flX0, flR0] = RINGS[iInnerIndex - 1];
                    const auto [flX1, flR1] = RINGS[iInnerIndex];
                    const auto vecA = fnRim( flX0, flR0, iLoopIndex );
                    const auto vecB = fnRim( flX0, flR0, iLoopIndex + 1 );
                    const auto vecC = fnRim( flX1, flR1, iLoopIndex + 1 );
                    const auto vecE = fnRim( flX1, flR1, iLoopIndex );
                    fnQuad( 0, vecA, vecB, vecC, vecE );
                }

                fnTriangle( 0, { -7.5f, 0, 0 }, fnRim( -7.5f, 4.1f, iLoopIndex + 1 ), fnRim( -7.5f, 4.1f, iLoopIndex ) );
                const auto vecInner = fnRim( 1.3f, 3.8f, iLoopIndex );
                const auto vecNextInner = fnRim( 1.3f, 3.8f, iLoopIndex + 1 );
                fnQuad( 0, fnRim( 1.5f, 4.5f, iLoopIndex ), fnRim( 1.5f, 4.5f, iLoopIndex + 1 ), vecNextInner, vecInner );
                fnTriangle( 1, { 1.3f, 0, 0 }, vecInner, vecNextInner );
            }

            for ( int iLoopIndex = 0; iLoopIndex < 4; ++iLoopIndex )
            {
                const auto dblAngle = iLoopIndex * std::numbers::pi / 2;
                const QVector3D vecRadial{ 0, float( std::cos( dblAngle ) ), float( std::sin( dblAngle ) ) };
                const QVector3D vecAcross{ 0, -vecRadial.z(), vecRadial.y() };
                const auto vecHinge = QVector3D{ 1.5f, 0, 0 } + vecRadial * 4.15f;
                const auto vecLip = QVector3D{ 6, 0, 0 } + vecRadial * 6;
                const auto vecA = vecHinge - vecAcross * 1.7f;
                const auto vecB = vecHinge + vecAcross * 1.7f;
                const auto vecC = vecLip + vecAcross * 2.2f;
                const auto vecD = vecLip - vecAcross * 2.2f;
                const auto vecInset = vecRadial * 0.13f;
                fnQuad( 0, vecA, vecB, vecC, vecD );
                fnQuad( 0, vecD - vecInset, vecC - vecInset, vecB - vecInset, vecA - vecInset );
                fnQuad( 0, vecD, vecC, vecC - vecInset, vecD - vecInset );
                fnQuad( 0, vecB, vecB - vecInset, vecC - vecInset, vecC );
                fnQuad( 0, vecA, vecD, vecD - vecInset, vecA - vecInset );

                const QVector3D vecShaft{ 1.3f, 0, 0 };
                const QVector3D vecHead{ 6.6f, 0, 0 };
                fnQuad( 1, vecShaft + vecRadial * 0.32f, vecShaft + vecAcross * 0.32f, vecHead + vecAcross * 0.32f, vecHead + vecRadial * 0.32f );
                fnTriangle( 1, vecHead + vecRadial * 1.2f, vecHead + vecAcross * 1.2f, { 11, 0, 0 } );
                fnTriangle( 0, vecHead, vecHead + vecAcross * 1.2f, vecHead + vecRadial * 1.2f );
            }

            pResult->BodyParts.push_back( { 1, { std::move( Meshes ) } } );

            return pResult;
        }();
        PointStudioView_t ResultValue;
        ResultValue.pPreview = pModel;
        ResultValue.Rotation = DirectionFrame( Light.vecDirection );
        ResultValue.vecTint = Light.vecColor;

        return ResultValue;
    }

    std::shared_ptr<const SpritePreview_t> ReadSpritePreviewFile( const QString &strPath, QString *pError, bool bGrayscale )
    {
        QByteArray BytesValue;
        const auto iDelimiter = strPath.lastIndexOf( ".pak!/", -1, Qt::CaseInsensitive );

        if ( iDelimiter >= 0 )
        {
            QFile Pack( strPath.first( iDelimiter + 4 ) );

            if ( const auto Entry = SpritePackEntry( Pack, strPath.sliced( iDelimiter + 6 ) ); Entry && Pack.seek( Entry->iOffset ) )
                BytesValue = Pack.read( Entry->nSize );
        }
        else if ( !strPath.isEmpty() )
        {
            QFile File( strPath );

            if ( File.open( QIODevice::ReadOnly ) && File.size() <= qint64( MAX_SPRITE_BYTES ) )
                BytesValue = File.read( qint64( MAX_SPRITE_BYTES ) );
        }

        auto ResultValue = ReadGoldSrcSprite( { BytesValue.constData(), std::size_t( BytesValue.size() ) } );

        if ( const auto *pSprite = std::get_if<GoldSrcSprite_t>( &ResultValue ) )
            return MakeSpritePreview( *pSprite, bGrayscale );

        if ( pError )
            *pError = BytesValue.isEmpty() ? QStringLiteral( "sprite file unavailable" ) : QString::fromStdString( std::get<SpriteError_t>( ResultValue ).strMessage );

        return {};
    }
}
