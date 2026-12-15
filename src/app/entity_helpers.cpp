#include "entity_helpers.h"
#include "entity_motion.h"

#include "assets/fgd.h"
#include "core/entity_editing.h"
#include "core/map_path_camera.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <locale>
#include <numbers>
#include <sstream>

namespace pble
{
    namespace
    {
        constexpr double RADIANS = std::numbers::pi / 180;

        Vec3 Unit( Vec3 vecVector, Vec3 vecFallback )
        {
            const double dblLength = std::sqrt( Dot( vecVector, vecVector ) );

            return dblLength > 1e-8 && std::isfinite( dblLength ) ? vecVector * ( 1 / dblLength ) : vecFallback;
        }

        std::optional<Vec3> VectorValue( std::string_view strText )
        {
            std::istringstream Input{ std::string( strText ) };
            Input.imbue( std::locale::classic() );
            Vec3 vecPoint;

            return Input >> vecPoint.dblX >> vecPoint.dblY >> vecPoint.dblZ && IsFinite( vecPoint ) ? std::optional{ vecPoint } : std::nullopt;
        }

        Vec3 Forward( double dblYaw, double dblElevation )
        {
            return { std::cos( dblYaw * RADIANS ) * std::cos( dblElevation * RADIANS ),
                     std::sin( dblYaw * RADIANS ) * std::cos( dblElevation * RADIANS ), std::sin( dblElevation * RADIANS ) };
        }

        template <std::size_t nN>
        std::array<Vec3, nN> RingOffsets( const BrushTransform_t &Frame, double dblDistance, double dblRadius, double dblPhase = 0 )
        {
            std::array<Vec3, nN> Rim;

            for ( std::size_t iLoopIndex = 0; iLoopIndex < nN; ++iLoopIndex )
            {
                const auto dblAngle = 2 * std::numbers::pi * iLoopIndex / nN + dblPhase;
                Rim[iLoopIndex] = Frame.vecXAxis * dblDistance + Frame.vecYAxis * ( dblRadius * std::cos( dblAngle ) ) + Frame.vecZAxis * ( dblRadius * std::sin( dblAngle ) );
            }

            return Rim;
        }
    }

    void CFGDEntityIndex::Synchronize( const std::shared_ptr<const FGDCatalog_t> &pCatalog )
    {
        if ( m_pSource == pCatalog )
            return;

        m_pSource = pCatalog;
        m_Classes.clear();

        if ( !m_pSource )
            return;

        for ( const auto &Definition : m_pSource->Classes )
        {
            auto &Indexed = m_Classes[FoldedEntityName( Definition.strName )];

            if ( Indexed.pType && Indexed.pType->KindValue != FGDClassKind::Base )
                continue;

            Indexed.pType = &Definition;
            Indexed.Links.clear();

            for ( const auto &Property : Definition.Properties )
            {
                const auto strType = FoldedEntityName( Property.strType );

                if ( strType == "target_source" || strType == "target_destination" )
                    Indexed.Links.emplace( FoldedEntityName( Property.strKey ), strType == "target_source" ? EntityLinkRole::Name : EntityLinkRole::Target );
            }
        }
    }

    const FGDClass_t *CFGDEntityIndex::Definition( const std::shared_ptr<const FGDCatalog_t> &pCatalog, std::string_view strName )
    {
        Synchronize( pCatalog );
        const auto Found = m_Classes.find( FoldedEntityName( strName ) );

        return Found == m_Classes.end() ? nullptr : Found->second.pType;
    }

    EntityLinkRole CFGDEntityIndex::Role( const std::shared_ptr<const FGDCatalog_t> &pCatalog, std::string_view strName, std::string_view strKey )
    {
        Synchronize( pCatalog );
        const auto Found = m_Classes.find( FoldedEntityName( strName ) );

        if ( Found != m_Classes.end() )
            if ( const auto Link = Found->second.Links.find( FoldedEntityName( strKey ) ); Link != Found->second.Links.end() )
                return Link->second;

        return EntityLinkRole::None;
    }

    std::optional<std::string_view> ManagerTargetName( const MapEntity_t &Entity, std::string_view strKey, const FGDClass_t *pDefinition )
    {
        if ( FoldedEntityName( Entity.strClassName ) != "multi_manager" )
            return {};

        const auto strTarget = strKey.substr( 0, strKey.find( '#' ) );

        if ( strTarget.empty() )
            return {};

        const auto strField = FoldedEntityName( strKey );
        static const std::set<std::string> Reserved{ "classname", "origin", "angles", "angle", "targetname", "target",
                                                     "master", "killtarget", "wait", "spawnflags", "model", "rendercolor", "renderamt", "renderfx", "rendermode",
                                                     "message", "health", "speed", "skin", "body", "frame", "scale", "framerate", "effects", "delay", "globalname" };

        if ( Reserved.contains( strField ) || ( pDefinition && std::ranges::any_of( pDefinition->Properties, [&]( const FGDProperty_t &Property )
                                                                                    {
                                                                                        return FoldedEntityName( Property.strKey ) == strField;
                                                                                    } ) ) )
            return {};

        return strTarget;
    }

    EntityTargets_t::EntityTargets_t( const CDocument &Document, const EntityLinkSchema &fnSchema, std::shared_ptr<const FGDCatalog_t> pDefinitions )
        : Version( Document.Version() ), pCatalog( std::move( pDefinitions ) )
    {
        const auto *pManagerDefinition = pCatalog ? pCatalog->Find( "multi_manager" ) : nullptr;
        std::vector<std::string_view> LightTargets;
        const auto fnIndex = [&]( const MapEntity_t &Entity )
        {
            const auto strChain = FoldedEntityName( PathLinkKey( Entity ) );
            const auto strClassName = FoldedEntityName( Entity.strClassName );

            if ( Entity.IsPoint() && ( strClassName == "env_beam" || strClassName == "env_lightning" || strClassName == "env_laser" ) )
                BeamSources.push_back( &Entity );

            if ( Entity.IsPoint() && ( strClassName == "light" || strClassName == "light_spot" || strClassName == "light_environment" ) )
            {
                LightingPositionInputs.insert( Entity.ID );
                const auto strTarget = EntityProperty( Entity, "target" );

                if ( !strTarget.empty() )
                    LightTargets.push_back( strTarget );
            }

            const bool bManager = strClassName == "multi_manager";
            std::set<std::string> Scheduled;

            for ( const auto &[strKey, strValue] : Entity.Properties )
            {
                if ( bManager )
                {
                    if ( const auto Target = ManagerTargetName( Entity, strKey, pManagerDefinition ) )
                    {
                        auto strName = FoldedEntityName( *Target );

                        if ( Scheduled.insert( strName ).second )
                            Links.push_back( { &Entity, std::move( strName ), LinkKind::Target } );

                        continue;
                    }
                }

                if ( strValue.empty() )
                    continue;

                const auto Role = GetEntityLinkRole( Entity, strKey, fnSchema );

                if ( Role == EntityLinkRole::Name )
                {
                    const auto strName = FoldedEntityName( strValue );
                    auto &Matches = Named[strName];

                    if ( Matches.empty() || Matches.back() != &Entity )
                        Matches.push_back( &Entity );

                    TypedTargets.try_emplace( std::pair{ strName, strClassName }, &Entity );
                }
                else if ( Role == EntityLinkRole::Target )
                {
                    const auto strField = FoldedEntityName( strKey );
                    auto KindValue = LinkKind::Target;

                    if ( strField == "killtarget" )
                        KindValue = LinkKind::KillTarget;
                    else if ( !strChain.empty() && ( strField == strChain || strField == "altpath" ) )
                        KindValue = LinkKind::Path;

                    Links.push_back( { &Entity, FoldedEntityName( strValue ), KindValue } );
                }
            }

            if ( strClassName == "path_track" )
            {
                const auto strTarget = EntityProperty( Entity, "target" );

                if ( !strTarget.empty() )
                    TrackPredecessors.try_emplace( FoldedEntityName( strTarget ), &Entity );
            }
            else if ( strClassName == "momentary_rot_button" )
            {
                const auto strTarget = EntityProperty( Entity, "target" );

                if ( !strTarget.empty() )
                    MomentaryControls.try_emplace( FoldedEntityName( strTarget ), &Entity );
            }
        };

        for ( const auto &[ID, pEntity] : Document.Entities() )
        {
            fnIndex( *pEntity );

            if ( !pEntity->IsPoint() )
                if ( const auto Frame = BrushEntityFrame( Document, *pEntity ) )
                    BrushFrames.emplace( ID, *Frame );
        }

        const auto &Map = Document.Metadata();

        if ( Map.RMF && !Map.RMF->Paths.empty() )
        {
            std::vector<const MapEntity_t *> Ordinary;

            for ( const auto &[ID, pEntity] : Document.Entities() )
                Ordinary.push_back( pEntity );

            auto Expanded = ExpandMapPaths( Map.RMF->Paths, Ordinary, Map.WorldProperties );

            if ( auto pNodes = std::get_if<std::vector<MapEntity_t>>( &Expanded ) )
            {
                LegacyNodes = std::move( *pNodes );

                for ( const auto &Node : LegacyNodes )
                    fnIndex( Node );
            }
        }

        for ( const auto strName : LightTargets )
            if ( const auto *pTarget = First( strName ); pTarget && pTarget->IsPoint() )
                LightingPositionInputs.insert( pTarget->ID );

        std::stable_partition( Links.begin(), Links.end(), []( const Link_t &Link )
                               {
                                   return Link.KindValue != LinkKind::KillTarget;
                               } );
    }

    const MapEntity_t *EntityTargets_t::First( std::string_view strName, std::string_view strClassName ) const
    {
        if ( strName.empty() )
            return nullptr;

        const auto strKey = FoldedEntityName( strName );

        if ( !strClassName.empty() )
        {
            const auto Found = TypedTargets.find( { strKey, FoldedEntityName( strClassName ) } );

            return Found == TypedTargets.end() ? nullptr : Found->second;
        }

        const auto Found = Named.find( strKey );

        return Found == Named.end() ? nullptr : Found->second.front();
    }

    const MapEntity_t *EntityTargets_t::PreviousTrack( std::string_view strName ) const
    {
        const auto Found = TrackPredecessors.find( FoldedEntityName( strName ) );

        return Found == TrackPredecessors.end() ? nullptr : Found->second;
    }

    double EntityNumber( const MapEntity_t &Entity, std::string_view strKey, double dblFallback )
    {
        auto strText = EntityProperty( Entity, strKey );
        const auto iFirst = strText.find_first_not_of( " \t\r\n" );

        if ( iFirst == std::string_view::npos )
            return dblFallback;

        strText = strText.substr( iFirst, strText.find_last_not_of( " \t\r\n" ) - iFirst + 1 );

        if ( strText.starts_with( '+' ) )
            strText.remove_prefix( 1 );

        double dblValue{};
        const auto pszEnd = strText.data() + strText.size();
        const auto ResultValue = std::from_chars( strText.data(), pszEnd, dblValue );

        return ResultValue.ec == std::errc{} && ResultValue.ptr == pszEnd && std::isfinite( dblValue ) ? dblValue : dblFallback;
    }

    std::vector<EntityBeam_t> EntityBeams( const EntityTargets_t &Targets, const std::map<const MapEntity_t *, Vec3> &Positions,
                                           const CEntityMotionSet *pMotion )
    {
        std::vector<EntityBeam_t> Beams;
        const auto fnEndpoint = [&]( const MapEntity_t &SourceValue, std::string_view strKey, std::string_view strAlias = {} ) -> const MapEntity_t *
        {
            auto strValue = EntityProperty( SourceValue, strKey );

            if ( strValue.empty() && !strAlias.empty() )
                strValue = EntityProperty( SourceValue, strAlias );

            const auto strName = FoldedEntityName( strValue );

            if ( strName.empty() )
                return {};

            const auto Matches = Targets.Named.find( strName );

            if ( Matches == Targets.Named.end() )
                return {};

            for ( const auto *pEntity : Matches->second )
                if ( Positions.contains( pEntity ) )
                    return pEntity;

            return {};
        };

        std::map<const MapEntity_t *, std::optional<ObjectID_t>> Movers;
        const auto fnMoverFor = [&]( const MapEntity_t *pEntity ) -> std::optional<ObjectID_t>
        {
            if ( !pMotion )
                return {};

            std::set<const MapEntity_t *> Chain;
            std::optional<ObjectID_t> Mover;

            while ( pEntity )
            {
                if ( const auto Found = Movers.find( pEntity ); Found != Movers.end() )
                {
                    Mover = Found->second;

                    break;
                }

                if ( !Chain.insert( pEntity ).second )
                    break;

                for ( const auto &Solid : pEntity->Solids )
                {
                    const auto *pBrush = std::get_if<ObjectID_t>( &Solid.Geometry );

                    if ( pBrush && pMotion->Contains( *pBrush ) )
                    {
                        Mover = *pBrush;

                        break;
                    }
                }

                if ( Mover )
                    break;

                auto strParent = EntityProperty( *pEntity, "movewith" );

                if ( strParent.empty() )
                    strParent = EntityProperty( *pEntity, "parentname" );

                pEntity = Targets.First( strParent );
            }

            for ( const auto *pMember : Chain )
                Movers.emplace( pMember, Mover );

            return Mover;
        };

        for ( const auto *pSource : Targets.BeamSources )
        {
            const auto Location = Positions.find( pSource );

            if ( Location == Positions.end() )
                continue;

            const bool bLaser = FoldedEntityName( pSource->strClassName ) == "env_laser";
            const auto *pStart = bLaser ? pSource : fnEndpoint( *pSource, "LightningStart", "BeamStart" );
            const auto *pEnd = bLaser ? fnEndpoint( *pSource, "LaserTarget" ) : fnEndpoint( *pSource, "LightningEnd", "BeamEnd" );

            if ( !pStart || !pEnd || pStart == pEnd )
                continue;

            const auto StartMover = fnMoverFor( pStart );
            const auto EndMover = fnMoverFor( pEnd );
            const auto vecFrom = Positions.at( pStart );
            const auto vecTo = Positions.at( pEnd );

            if ( vecFrom == vecTo && StartMover == EndMover )
                continue;

            const auto vecRGB = VectorValue( EntityProperty( *pSource, "rendercolor" ) ).value_or( Vec3{ 255, 255, 255 } );
            const auto fnUnitColor = []( double dblValue )
            {
                return std::clamp( dblValue, 0.0, 255.0 ) / 255;
            };

            const double dblOpacity = fnUnitColor( EntityNumber( *pSource, "renderamt", 100 ) );
            const double dblWidth = std::clamp( EntityNumber( *pSource, bLaser ? "width" : "BoltWidth", 20 ), 0.0, 255.0 ) / 10;
            const double dblNoise = std::clamp( EntityNumber( *pSource, "NoiseAmplitude", 12 ), 0.0, 255.0 ) / 10;

            if ( dblWidth > 0 && dblOpacity > 0 )
                Beams.push_back( { vecFrom, vecTo, { fnUnitColor( vecRGB.dblX ), fnUnitColor( vecRGB.dblY ), fnUnitColor( vecRGB.dblZ ) }, dblWidth, dblOpacity, pSource->ID, {}, unsigned( std::clamp( EntityNumber( *pSource, "framestart", 0 ), 0.0, 255.0 ) ), std::clamp( EntityNumber( *pSource, "framerate", 0 ), 0.0, 255.0 ) / 10, std::clamp( EntityNumber( *pSource, "TextureScroll", 35 ), -255.0, 255.0 ) / 10, StartMover, EndMover, dblNoise } );
        }

        return Beams;
    }

    Vec3 EntityDirection( const MapEntity_t &Entity )
    {
        if ( const auto Move = VectorValue( EntityProperty( Entity, "movedir" ) ) )
            return Unit( *Move, { 1, 0, 0 } );

        if ( const auto Angles = VectorValue( EntityProperty( Entity, "angles" ) ) )
            return Forward( Angles->dblY, -Angles->dblX );

        const auto dblYaw = EntityNumber( Entity, "angle", 0 );

        return dblYaw == -1 ? Vec3{ 0, 0, 1 } : dblYaw == -2 ? Vec3{ 0, 0, -1 }
                                                             : Forward( dblYaw, 0 );
    }

    BrushTransform_t DirectionFrame( Vec3 vecDirection )
    {
        const auto vecAxis = Unit( vecDirection, { 1, 0, 0 } );
        const auto vecSide = Unit( Cross( std::abs( vecAxis.dblZ ) < 0.999 ? Vec3{ 0, 0, 1 } : Vec3{ 0, 1, 0 }, vecAxis ), { 0, 1, 0 } );

        return { vecAxis, vecSide, Cross( vecAxis, vecSide ), {} };
    }

    std::optional<Vec3> EntityTargets_t::Position( const MapEntity_t &Entity ) const
    {
        if ( Entity.IsPoint() )
            return EntityOrigin( Entity );

        if ( const auto Frame = BrushFrames.find( Entity.ID ); Frame != BrushFrames.end() )
            return Frame->second.vecOrigin;

        return {};
    }

    std::optional<RotationGuide_t> EntityRotationGuide( const MapEntity_t &Entity, const BrushEntityFrame_t &Frame )
    {
        const auto strName = FoldedEntityName( Entity.strClassName );
        const bool bDoor = strName == "func_door_rotating";
        const bool bFan = strName == "func_rotating";

        if ( !bFan && !bDoor && strName != "func_rot_button" && strName != "momentary_rot_button" && strName != "func_pendulum" )
            return {};

        const auto iFlags = EntitySpawnFlags( Entity ).value_or( 0 );
        const auto iXAxisFlag = bFan ? 4u : 64u;
        const auto iYAxisFlag = bFan ? 8u : 128u;
        Vec3 vecAxis{ 0, 0, 1 };

        if ( iFlags & iXAxisFlag )
            vecAxis = { 1, 0, 0 };
        else if ( iFlags & iYAxisFlag )
            vecAxis = { 0, 1, 0 };

        const auto vecMiddle = ( Frame.Bounds.vecMins + Frame.Bounds.vecMaxs ) * 0.5;
        auto vecRadial = vecMiddle - Frame.vecOrigin;
        vecRadial = vecRadial - vecAxis * Dot( vecRadial, vecAxis );

        if ( Dot( vecRadial, vecRadial ) < 1 )
        {
            const auto vecExtent = Frame.Bounds.vecMaxs - vecMiddle;
            const auto SideValue = DirectionFrame( vecAxis );
            vecRadial = std::abs( Dot( vecExtent, SideValue.vecYAxis ) ) >= std::abs( Dot( vecExtent, SideValue.vecZAxis ) ) ? SideValue.vecYAxis : SideValue.vecZAxis;
            vecRadial = vecRadial * std::max( 12.0, std::abs( Dot( vecExtent, vecRadial ) ) );
        }

        auto dblSweep = bFan ? 300.0 : EntityNumber( Entity, "distance", 90 );

        if ( ( iFlags & 2 ) && strName != "momentary_rot_button" )
            dblSweep = -dblSweep;

        return RotationGuide_t{ Frame.vecOrigin, vecAxis, vecRadial, dblSweep, bDoor && ( iFlags & 1 ) };
    }

    LightColorBrightness_t ParseLightColorBrightness( std::string_view strValue )
    {
        LightColorBrightness_t ResultValue;
        std::istringstream Input{ std::string( strValue ) };
        Input.imbue( std::locale::classic() );
        Vec3 vecRGB;

        if ( !( Input >> vecRGB.dblX ) || !std::isfinite( vecRGB.dblX ) )
            return ResultValue;

        if ( !( Input >> vecRGB.dblY >> vecRGB.dblZ ) || !IsFinite( vecRGB ) )
        {
            ResultValue.dblBrightness = std::max( 0.0, vecRGB.dblX );

            return ResultValue;
        }

        for ( auto pChannel : { &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ } )
            ResultValue.vecColor.*pChannel = std::clamp( vecRGB.*pChannel / 255, 0.0, 1.0 );

        double dblBrightness;

        if ( Input >> dblBrightness && std::isfinite( dblBrightness ) )
            ResultValue.dblBrightness = std::max( 0.0, dblBrightness );

        return ResultValue;
    }

    SpotLightGuide_t SpotLightGuide( const EntityTargets_t &Targets, const MapEntity_t &Entity, Vec3 vecOrigin,
                                     const std::map<EntityId, Vec3> &PreviewPositions )
    {
        auto vecDirection = EntityDirection( Entity );

        if ( !EntityProperty( Entity, "pitch" ).empty() )
        {
            const auto Angles = VectorValue( EntityProperty( Entity, "angles" ) );
            const double dblYaw = Angles ? Angles->dblY : EntityNumber( Entity, "angle", 0 );
            vecDirection = Forward( dblYaw, EntityNumber( Entity, "pitch", 0 ) );
        }

        if ( const auto *pTarget = Targets.First( EntityProperty( Entity, "target" ) ) )
        {
            const auto Moved = PreviewPositions.find( pTarget->ID );

            if ( Moved != PreviewPositions.end() )
                vecDirection = Unit( Moved->second - vecOrigin, vecDirection );
            else if ( const auto Destination = Targets.Position( *pTarget ) )
                vecDirection = Unit( *Destination - vecOrigin, vecDirection );
        }

        const auto Light = ParseLightColorBrightness( EntityProperty( Entity, "_light" ) );
        const double dblInner = std::clamp( EntityNumber( Entity, "_cone", 10 ), 0.0, 89.0 );
        const double dblOuter = std::clamp( EntityNumber( Entity, "_cone2", dblInner ), dblInner, 89.0 );

        return { vecDirection, Light.vecColor, dblInner, dblOuter, Light.dblBrightness };
    }

    std::array<Vec3, 32> SpotLightGuide_t::RimOffsets( double dblHalfAngle ) const
    {
        const auto dblAngle = dblHalfAngle * RADIANS;

        return RingOffsets<32>( DirectionFrame( vecDirection ), RANGE, RANGE * std::tan( dblAngle ) );
    }

    void AppendLinkArrow( std::vector<EntityGuideLine_t> &Lines, Vec3 vecFrom, Vec3 vecTo, Vec3 vecColor, bool bDashed )
    {
        const auto vecDelta = vecTo - vecFrom;

        if ( Dot( vecDelta, vecDelta ) > 1e-10 )
            Lines.push_back( { vecFrom, vecTo, vecColor, false, true, {}, bDashed } );
    }

    void AppendEntityLinks( std::vector<EntityGuideLine_t> &Lines, const EntityTargets_t &Targets,
                            const std::map<const MapEntity_t *, Vec3> &Positions, bool bShowPaths, bool bShowConnections,
                            const MapEntity_t *pExtendedPath, Vec3 vecExtension )
    {
        constexpr Vec3 PATH_COLOR{ 1, 0.69, 0.22 };

        if ( bShowPaths && pExtendedPath && Positions.contains( pExtendedPath ) )
            AppendLinkArrow( Lines, Positions.at( pExtendedPath ), vecExtension, PATH_COLOR );

        using Endpoint = std::pair<const MapEntity_t *, Vec3>;
        std::map<std::string_view, std::vector<Endpoint>> VisibleTargets;
        std::size_t nCount{};

        for ( const auto &Link : Targets.Links )
        {
            const bool bPath = Link.KindValue == EntityTargets_t::LinkKind::Path;
            const bool bKill = Link.KindValue == EntityTargets_t::LinkKind::KillTarget;

            if ( bPath ? !bShowPaths : !bShowConnections )
                continue;

            const auto From = Positions.find( Link.pSource );

            if ( From == Positions.end() )
                continue;

            auto [Visible, bFirstUse] = VisibleTargets.try_emplace( Link.strDestination );

            if ( bFirstUse )
            {
                const auto Group = Targets.Named.find( Link.strDestination );

                if ( Group != Targets.Named.end() )
                    for ( const auto *pEntity : Group->second )
                        if ( const auto To = Positions.find( pEntity ); To != Positions.end() )
                            Visible->second.emplace_back( pEntity, To->second );
            }

            for ( const auto &[pEntity, vecPoint] : Visible->second )
            {
                if ( pEntity == Link.pSource )
                    continue;

                const auto vecSource = bPath && Link.pSource == pExtendedPath ? vecExtension : From->second;
                const Vec3 vecColor = bKill ? Vec3{ 1, 0.34, 0.25 } : bPath ? PATH_COLOR
                                                                            : Vec3{ 0.52, 0.73, 0.9 };
                AppendLinkArrow( Lines, vecSource, vecPoint, vecColor, bKill );

                if ( ++nCount == 8192 )
                    return;
            }
        }
    }

    void AppendRotationGuide( std::vector<EntityGuideLine_t> &Lines, const RotationGuide_t &Guide )
    {
        constexpr Vec3 START_COLOR{ 0.20, 0.79, 0.21 };
        constexpr Vec3 vecEndColor{ 1, 0.82, 0.10 };
        const double dblRadius = std::sqrt( Dot( Guide.vecRadial, Guide.vecRadial ) );
        const auto vecTangent = Cross( Guide.vecAxis, Guide.vecRadial );
        const auto fnPosition = [&]( double dblAngle )
        {
            return Guide.vecPivot + Guide.vecRadial * std::cos( dblAngle * RADIANS ) + vecTangent * std::sin( dblAngle * RADIANS );
        };

        const auto vecAxisMark = Guide.vecAxis * std::clamp( dblRadius / 3, 5.0, 24.0 );
        Lines.push_back( { Guide.vecPivot - vecAxisMark, Guide.vecPivot + vecAxisMark, START_COLOR } );
        const double dblSweep = std::clamp( Guide.dblSweep, -360.0, 360.0 );
        const auto nCount = std::max( 2, int( std::ceil( std::abs( dblSweep ) / 9 ) ) );
        auto vecLast = fnPosition( 0 );
        Lines.push_back( { Guide.vecPivot, vecLast, START_COLOR } );
        auto vecColor = START_COLOR;

        for ( int iLoopIndex = 1; iLoopIndex <= nCount; ++iLoopIndex )
        {
            const auto vecNext = fnPosition( dblSweep * iLoopIndex / nCount );
            const auto vecNextColor = START_COLOR + ( vecEndColor - START_COLOR ) * ( double( iLoopIndex ) / nCount );
            Lines.push_back( { vecLast, vecNext, vecColor, false, false, vecNextColor } );

            if ( iLoopIndex == nCount && std::abs( dblSweep ) > 1e-6 )
            {
                const auto vecAlong = Unit( vecNext - vecLast, {} );
                const auto dblLength = std::clamp( dblRadius / 4, 3.0, 12.0 );
                const auto vecBase = vecNext - vecAlong * dblLength;
                const auto vecWing = Cross( Guide.vecAxis, vecAlong ) * ( 0.52 * dblLength );
                Lines.push_back( { vecBase + vecWing, vecNext, vecEndColor } );
                Lines.push_back( { vecBase - vecWing, vecNext, vecEndColor } );
            }

            vecLast = vecNext;
            vecColor = vecNextColor;
        }
    }

    void AppendSpotLightGuide( std::vector<EntityGuideLine_t> &Lines, Vec3 vecOrigin, const SpotLightGuide_t &Guide, bool bSelected )
    {
        const auto Frame = DirectionFrame( Guide.vecDirection );
        bool bModelEdge = true;
        const auto fnLine = [&]( Vec3 vecFrom, Vec3 vecTo )
        {
            Lines.push_back( { .vecStart = vecOrigin + vecFrom, .vecEnd = vecOrigin + vecTo, .vecColor = Guide.vecColor, .bWireOnly = true, .bModelEdge = bModelEdge } );
        };

        constexpr double PHASE = std::numbers::pi / 8;
        const auto Back = RingOffsets<8>( Frame, -7.5, 4.1, PHASE );
        const auto Ridge = RingOffsets<8>( Frame, -7, 4.5, PHASE );
        const auto Lens = RingOffsets<8>( Frame, 1.5, 4.5, PHASE );

        for ( std::size_t iLoopIndex = 0; iLoopIndex < Back.size(); ++iLoopIndex )
        {
            const auto iNext = ( iLoopIndex + 1 ) % Back.size();
            fnLine( Back[iLoopIndex], Back[iNext] );
            fnLine( Ridge[iLoopIndex], Ridge[iNext] );
            fnLine( Lens[iLoopIndex], Lens[iNext] );
            fnLine( Back[iLoopIndex], Ridge[iLoopIndex] );
            fnLine( Ridge[iLoopIndex], Lens[iLoopIndex] );
        }

        for ( const Vec3 vecRadial : { Frame.vecYAxis, Frame.vecZAxis, Frame.vecYAxis * -1, Frame.vecZAxis * -1 } )
        {
            const Vec3 vecWidth = Cross( Frame.vecXAxis, vecRadial );
            const auto vecHinge = Frame.vecXAxis * 1.5 + vecRadial * 4.15;
            const auto vecTip = Frame.vecXAxis * 6 + vecRadial * 6;
            fnLine( vecHinge - vecWidth * 1.7, vecTip - vecWidth * 2.2 );
            fnLine( vecTip - vecWidth * 2.2, vecTip + vecWidth * 2.2 );
            fnLine( vecTip + vecWidth * 2.2, vecHinge + vecWidth * 1.7 );
        }

        const auto vecArrow = Frame.vecXAxis * 11;
        fnLine( Frame.vecXAxis * 1.3, vecArrow );

        for ( const Vec3 vecRadial : { Frame.vecYAxis, Frame.vecZAxis, Frame.vecYAxis * -1, Frame.vecZAxis * -1 } )
            fnLine( Frame.vecXAxis * 6.6 + vecRadial * 1.2, vecArrow );

        if ( !bSelected )
            return;

        bModelEdge = false;

        for ( const double dblAngle : { Guide.dblInnerAngle, Guide.dblOuterAngle } )
        {
            const auto Rim = Guide.RimOffsets( dblAngle );

            for ( std::size_t iLoopIndex = 0; iLoopIndex < Rim.size(); ++iLoopIndex )
            {
                fnLine( Rim[iLoopIndex], Rim[( iLoopIndex + 1 ) % Rim.size()] );

                if ( iLoopIndex % ( Rim.size() / 4 ) == 0 )
                    fnLine( {}, Rim[iLoopIndex] );
            }

            if ( Guide.dblInnerAngle == Guide.dblOuterAngle )
                break;
        }
    }
}
