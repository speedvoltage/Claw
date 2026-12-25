#include "entity_motion.h"

#include "entity_helpers.h"
#include "core/entity_editing.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <numbers>

namespace claw
{

double EntityMotionSeconds()
{
    using Clock = std::chrono::steady_clock;
    static const auto Epoch = Clock::now();

    return std::chrono::duration<double>( Clock::now() - Epoch ).count();
}

bool CEntityMotionSet::BuildRoute( Mover_t &Mover, const MapEntity_t &Entity, const EntityTargets_t &Targets, bool bTrack )
{
    const auto pszNodeClass = bTrack ? "path_track" : "path_corner";
    const auto strName = FoldedEntityName( EntityProperty( Entity, "target" ) );
    const auto iFlags = EntitySpawnFlags( Entity ).value_or( 0 );
    const double dblSpeed = EntityNumber( Entity, "speed", 100 );
    const double dblInitial = bTrack ? EntityNumber( Entity, "startspeed", dblSpeed ) : dblSpeed;
    Mover.dblSpeed = std::abs( dblInitial );
    Mover.bReverse = dblInitial < 0;
    Mover.bOrientTrack = bTrack;
    Mover.bNoPitch = iFlags & 1;
    Mover.dblWheels = EntityNumber( Entity, "wheels", 0 );
    Mover.dblTrackHeight = bTrack ? EntityNumber( Entity, "height", 0 ) : 0;
    const auto RouteKey = std::make_tuple( strName, bTrack, dblInitial );

    if ( const auto Cached = m_Routes.find( RouteKey ); Cached != m_Routes.end() )
    {
        Mover.pRoute = Cached->second;

        return bool( Mover.pRoute );
    }

    FollowRoute( Mover, Targets.First( strName, pszNodeClass ), Targets, bTrack );
    m_Routes.emplace( RouteKey, Mover.pRoute );

    return bool( Mover.pRoute );
}

void CEntityMotionSet::AddTrackCamera( const MapEntity_t &Node, const EntityTargets_t &Targets, double dblSpeed )
{
    // Peter: Start at the selected node even if it has no name or shares one with another track.
    Mover_t Mover;
    Mover.KindValue = Kind::Train;
    Mover.dblSpeed = std::abs( dblSpeed );
    Mover.bReverse = dblSpeed < 0;
    FollowRoute( Mover, &Node, Targets, true );

    if ( !Mover.pRoute )
        return;

    m_Brushes.emplace( ObjectID_t{}, m_Movers.size() );
    m_Movers.push_back( std::move( Mover ) );
}

void CEntityMotionSet::FollowRoute( Mover_t &Mover, const MapEntity_t *pNode, const EntityTargets_t &Targets, bool bTrack )
{
    const auto pszNodeClass = bTrack ? "path_track" : "path_corner";
    auto pRoute = std::make_shared<Route_t>();
    double dblSegmentSpeed = Mover.dblSpeed;
    double dblTime{};
    std::map<const MapEntity_t *, double> Visited;

    while ( pNode && Visited.size() < MAX_MAP_OBJECTS )
    {
        const auto [Entry, bAdded] = Visited.emplace( pNode, dblTime );

        if ( !bAdded )
        {
            if ( dblTime > Entry->second )
                pRoute->Loop = Entry->second;

            break;
        }

        const auto iNodeFlags = EntitySpawnFlags( *pNode ).value_or( 0 );
        const MapEntity_t *pNext;
        const auto strAlternate = EntityProperty( *pNode, "altpath" );

        if ( bTrack && ( iNodeFlags & 0x8000 ) && !strAlternate.empty() && Mover.bReverse == bool( iNodeFlags & 4 ) )
            pNext = Targets.First( strAlternate, pszNodeClass );
        else if ( bTrack && Mover.bReverse )
            pNext = Targets.PreviousTrack( EntityProperty( *pNode, "targetname" ) );
        else
            pNext = Targets.First( EntityProperty( *pNode, "target" ), pszNodeClass );

        if ( !pNext )
            break;

        const auto From = EntityOrigin( *pNode );
        const auto To = EntityOrigin( *pNext );

        if ( !From || !To )
            break;

        const double dblOverrideSpeed = EntityNumber( *pNode, "speed", 0 );

        if ( dblOverrideSpeed > 0 )
            dblSegmentSpeed = dblOverrideSpeed;

        if ( dblSegmentSpeed <= 0 )
            break;

        const auto vecDelta = *To - *From;
        const auto iNextFlags = EntitySpawnFlags( *pNext ).value_or( 0 );

        if ( bTrack && ( iNextFlags & 1 ) )
            break;

        const double dblTravel = ( !bTrack && ( iNextFlags & 2 ) ) ? 0 : std::sqrt( Dot( vecDelta, vecDelta ) ) / dblSegmentSpeed;
        const double dblWait = bTrack ? 0 : EntityNumber( *pNext, "wait", 0 );
        const double dblArrival = dblTime + dblTravel;
        const double dblEnd = dblArrival + std::max( 0.0, dblWait );

        if ( !std::isfinite( dblEnd ) )
            break;

        pRoute->Legs.push_back( { *From, *To, dblTime, dblArrival, dblEnd } );
        dblTime = dblEnd;

        if ( !bTrack && ( ( iNextFlags & 1 ) || dblWait < 0 ) )
            break;

        pNode = pNext;
    }

    if ( !pRoute->Legs.empty() )
        Mover.pRoute = std::move( pRoute );
}

void CEntityMotionSet::Add( const MapEntity_t &Entity, const BrushEntityFrame_t &Frame, const EntityTargets_t &Targets, bool bFocused )
{
    const auto strName = FoldedEntityName( Entity.strClassName );
    const bool bMomentaryDoor = strName == "momentary_door";
    const bool bMomentaryControl = strName == "momentary_rot_button";
    const bool bRotatingDoor = strName == "func_door_rotating";
    const bool bTrackChange = strName == "func_trackautochange";
    const bool bPendulum = strName == "func_pendulum";
    const auto strTargetName = EntityProperty( Entity, "targetname" );

    if ( !bFocused && !bTrackChange && !bPendulum && !bMomentaryDoor && !bMomentaryControl && !bRotatingDoor &&
         strTargetName.find_first_not_of( " \t\r\n" ) == std::string_view::npos )
        return;

    Mover_t Mover;
    Mover.vecOrigin = Frame.vecOrigin;
    const auto iFlags = EntitySpawnFlags( Entity ).value_or( 0 );

    if ( strName == "func_train" || strName == "func_tracktrain" )
    {
        Mover.KindValue = Kind::Train;

        if ( !BuildRoute( Mover, Entity, Targets, strName == "func_tracktrain" ) )
            return;
    }
    else
    {
        Mover.dblSpeed = std::abs( EntityNumber( Entity, "speed", bTrackChange ? 150 : 100 ) );

        if ( bTrackChange && Mover.dblSpeed == 0 )
            Mover.dblSpeed = 150;

        if ( Mover.dblSpeed == 0 && ( bMomentaryDoor || bMomentaryControl || bRotatingDoor || bPendulum ) )
            Mover.dblSpeed = 100;

        if ( Mover.dblSpeed <= 0 )
            return;

        Mover.dblWait = EntityNumber( Entity, "wait", 3 );

        if ( bTrackChange )
        {
            // Peter: The platform turns as it descends. Only the top position has the full rotation.
            // https://github.com/ValveSoftware/halflife/blob/master/dlls/plats.cpp#L1572-L1594
            Mover.KindValue = Kind::TrackChange;
            Mover.bStartsOpen = iFlags & 8;
            Mover.dblDistance = EntityNumber( Entity, "rotation", 0 );
            Mover.vecAxis = { 0, 0, 1 };

            if ( iFlags & 64 )
                Mover.vecAxis = { 1, 0, 0 };
            else if ( iFlags & 128 )
                Mover.vecAxis = { 0, 1, 0 };

            if ( !( iFlags & 16 ) )
            {
                Mover.dblTrackHeight = EntityNumber( Entity, "height", 0 );

                if ( Mover.dblTrackHeight == 0 )
                    Mover.dblTrackHeight = Frame.Bounds.vecMaxs.dblZ - Frame.Bounds.vecMins.dblZ - 8;
            }
        }
        else if ( strName == "func_door" || strName == "func_water" || bMomentaryDoor )
        {
            Mover.KindValue = Kind::Slide;
            Mover.vecAxis = EntityDirection( Entity );
            Mover.bStartsOpen = iFlags & 1;
            const auto vecSize = Frame.Bounds.vecMaxs - Frame.Bounds.vecMins;
            double dblTravel = 0;

            for ( auto pComponent : { &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ } )
                dblTravel += std::abs( Mover.vecAxis.*pComponent ) * std::max( 0.0, vecSize.*pComponent - ( bMomentaryDoor ? 0 : 2 ) );

            Mover.dblDistance = std::max( 0.0, dblTravel - EntityNumber( Entity, "lip", 0 ) );
        }
        else if ( const auto Rotation = EntityRotationGuide( Entity, Frame ) )
        {
            Mover.KindValue = strName == "func_rotating" ? Kind::Spin : Kind::Swing;
            Mover.vecAxis = Rotation->vecAxis;
            Mover.dblDistance = Rotation->dblSweep;
            Mover.bStartsOpen = Rotation->bStartsOpen;

            if ( bPendulum )
            {
                Mover.KindValue = Kind::Pendulum;
                Mover.dblDistance = EntityNumber( Entity, "distance", 0 );
            }

            if ( Mover.KindValue == Kind::Spin && ( iFlags & 2 ) )
                Mover.dblSpeed *= -1;
        }
        else
        {
            return;
        }

        const double dblTravel = bTrackChange && Mover.dblTrackHeight != 0 ? Mover.dblTrackHeight : Mover.dblDistance;

        if ( dblTravel == 0 )
            return;

        Mover.dblTravelTime = Mover.dblReturnTime = std::abs( dblTravel ) / Mover.dblSpeed;
        const MapEntity_t *pController = bMomentaryControl ? &Entity : nullptr;

        if ( bMomentaryDoor )
        {
            const auto Found = Targets.MomentaryControls.find( FoldedEntityName( strTargetName ) );

            if ( Found != Targets.MomentaryControls.end() )
                pController = Found->second;
        }

        if ( pController )
        {
            const double dblDegrees = EntityNumber( *pController, "distance", 90 );

            if ( dblDegrees == 0 )
                return;

            const double dblSpeed = std::abs( EntityNumber( *pController, "speed", 100 ) );
            Mover.dblTravelTime = std::abs( dblDegrees ) / ( dblSpeed > 0 ? dblSpeed : 100 );
            const double dblReturnSpeed = EntityNumber( *pController, "returnspeed", 0 );
            const bool bAutoReturn = EntitySpawnFlags( *pController ).value_or( 0 ) & 16;
            Mover.dblReturnTime = bAutoReturn && dblReturnSpeed > 0 ? std::abs( dblDegrees ) / dblReturnSpeed : Mover.dblTravelTime;
            Mover.dblWait = 0;

            if ( bMomentaryDoor && dblDegrees < 0 )
                Mover.bStartsOpen = !Mover.bStartsOpen;
        }
    }

    const auto iIndex = m_Movers.size();

    for ( const auto &Solid : Entity.Solids )
        if ( const auto *pID = std::get_if<ObjectID_t>( &Solid.Geometry ) )
            m_Brushes.emplace( *pID, iIndex );

    if ( bFocused && Entity.Solids.empty() )
        m_Brushes.emplace( ObjectID_t{}, iIndex );

    m_Movers.push_back( std::move( Mover ) );
}

std::optional<double> CEntityMotionSet::TrainLoop() const
{
    if ( TrainDuration() <= 0 )
        return {};

    return m_Movers.front().pRoute->Loop;
}

double CEntityMotionSet::TrainDuration() const
{
    if ( m_Movers.size() != 1 || !m_Movers.front().pRoute )
        return 0;

    return m_Movers.front().pRoute->Legs.back().dblEnd;
}

std::vector<Vec3> CEntityMotionSet::TrainPath() const
{
    std::vector<Vec3> Points;

    if ( TrainDuration() > 0 )
    {
        const auto &Legs = m_Movers.front().pRoute->Legs;
        Points.push_back( Legs.front().vecFrom );

        for ( const auto &Leg : Legs )
            Points.push_back( Leg.vecTo );
    }

    return Points;
}

Vec3 CEntityMotionSet::TrackDirection( const Mover_t &Mover, std::size_t iLeg, Vec3 vecPosition )
{
    // Peter: The front follows positive track distance even when backing up.
    // The model faces west. Apply the half-turn once, after sampling across short links.
    // https://github.com/ValveSoftware/halflife/blob/master/dlls/plats.cpp#L1110-L1134
    // https://github.com/ValveSoftware/halflife/blob/master/dlls/pathcorner.cpp#L266-L352
    const auto &Route = *Mover.pRoute;
    const auto &Legs = Route.Legs;
    double dblAhead = Mover.dblWheels > 0 ? Mover.dblWheels : 100;
    auto Current = vecPosition;
    auto i = iLeg;
    const auto iLoop = Route.Loop ? std::size_t( std::ranges::lower_bound( Legs, *Route.Loop, {}, &Leg_t::dblDeparture ) - Legs.begin() ) : Legs.size();

    for ( std::size_t n = 0; n <= Legs.size() * 2; ++n )
    {
        const auto End = Mover.bReverse ? Legs[i].vecFrom : Legs[i].vecTo;
        const auto Delta = End - Current;
        const double dblLength = std::sqrt( Dot( Delta, Delta ) );

        if ( dblLength >= dblAhead )
        {
            const auto Direction = vecPosition - ( Current + Delta * ( dblAhead / dblLength ) );

            if ( std::hypot( Direction.dblX, Direction.dblY ) > 1e-6 )
                return Direction;

            break;
        }

        dblAhead -= dblLength;
        Current = End;

        const bool bTerminal = Mover.bReverse ? i == 0 : i + 1 == Legs.size();

        if ( bTerminal && iLoop == Legs.size() )
        {
            const auto Bearing = ( Legs[i].vecTo - Legs[i].vecFrom ) * ( Mover.bReverse ? -1 : 1 );

            if ( std::hypot( Bearing.dblX, Bearing.dblY ) > 1e-6 )
                return vecPosition - ( Current + Bearing * ( dblAhead / std::sqrt( Dot( Bearing, Bearing ) ) ) );

            break;
        }

        if ( Mover.bReverse )
        {
            if ( i == iLoop )
                i = Legs.size();
            else if ( i == 0 )
                break;

            --i;
        }
        else if ( ++i == Legs.size() )
            i = iLoop;
    }

    // Peter: A terminal or vertical track has no new heading. Keep the last horizontal bearing.
    for ( std::size_t j = iLeg + 1; j > 0; --j )
    {
        const auto Delta = Legs[j - 1].vecTo - Legs[j - 1].vecFrom;

        if ( std::hypot( Delta.dblX, Delta.dblY ) > 1e-6 )
            return Delta * ( Mover.bReverse ? 1 : -1 );
    }

    return { 1, 0, 0 };
}

std::optional<BrushTransform_t> CEntityMotionSet::Pose( ObjectID_t Brush, double dblElapsed ) const
{
    const auto Found = m_Brushes.find( Brush );

    if ( Found == m_Brushes.end() || !std::isfinite( dblElapsed ) )
        return {};

    const auto &Mover = m_Movers[Found->second];
    dblElapsed = std::max( 0.0, dblElapsed );

    if ( Mover.KindValue == Kind::Train )
    {
        const auto &Route = *Mover.pRoute;
        const auto dblDuration = Route.Legs.back().dblEnd;

        if ( dblElapsed >= dblDuration && Route.Loop && dblDuration > *Route.Loop )
            dblElapsed = *Route.Loop + std::fmod( dblElapsed - *Route.Loop, dblDuration - *Route.Loop );

        auto Leg = std::ranges::upper_bound( Route.Legs, dblElapsed, {}, &Leg_t::dblEnd );

        if ( Leg == Route.Legs.end() )
            Leg = std::prev( Leg );

        const auto dblTravel = Leg->dblArrival - Leg->dblDeparture;
        const double dblFraction = dblTravel > 0 ? std::clamp( ( dblElapsed - Leg->dblDeparture ) / dblTravel, 0.0, 1.0 ) : 1;
        const auto vecVector = Leg->vecTo - Leg->vecFrom;
        const auto vecPosition = Leg->vecFrom + vecVector * dblFraction + Vec3{ 0, 0, Mover.dblTrackHeight };
        BrushTransform_t Orientation;

        if ( Mover.bOrientTrack && Dot( vecVector, vecVector ) > 1e-8 )
        {
            const auto vecForward = TrackDirection( Mover, Leg - Route.Legs.begin(), vecPosition - Vec3{ 0, 0, Mover.dblTrackHeight } );
            constexpr double DEGREES = 180 / std::numbers::pi;
            const double dblYaw = std::atan2( vecForward.dblY, vecForward.dblX ) * DEGREES;
            const double dblPitch = Mover.bNoPitch ? 0 : -std::atan2( vecForward.dblZ, std::hypot( vecForward.dblX, vecForward.dblY ) ) * DEGREES;
            Orientation = BrushTransform_t::Rotation( { 0, dblPitch, dblYaw }, Mover.vecOrigin );
        }

        return Orientation.Then( BrushTransform_t::Translation( vecPosition - Mover.vecOrigin ) );
    }

    if ( Mover.KindValue == Kind::Spin )
        return BrushTransform_t::Rotation( Mover.vecAxis * std::fmod( dblElapsed * Mover.dblSpeed, 360.0 ), Mover.vecOrigin );

    if ( Mover.KindValue == Kind::Pendulum )
    {
        // Peter: The SDK accelerates toward the midpoint at speed squared / (2 * distance).
        // Preview the continuous swing without server ticks, use events or collisions.
        // https://github.com/ValveSoftware/halflife/blob/master/dlls/bmodels.cpp
        const double dblTravel = 2 * std::sqrt( 2.0 ) * Mover.dblTravelTime;
        const double dblPhase = 1 - std::abs( 1 - std::fmod( dblElapsed / dblTravel, 2.0 ) );
        const double dblEnd = 1 - dblPhase;
        const double dblSwing = dblPhase < 0.5 ? 2 * dblPhase * dblPhase : 1 - 2 * dblEnd * dblEnd;

        return BrushTransform_t::Rotation( Mover.vecAxis * ( Mover.dblDistance * dblSwing ), Mover.vecOrigin );
    }

    const auto dblTravel = Mover.dblTravelTime;
    double dblFraction = std::min( dblElapsed / dblTravel, 1.0 );

    if ( Mover.dblWait >= 0 )
    {
        const auto dblPeriod = dblTravel + Mover.dblReturnTime + 2 * Mover.dblWait;
        const auto dblPhase = std::fmod( dblElapsed, dblPeriod );

        if ( dblPhase <= dblTravel )
            dblFraction = dblPhase / dblTravel;
        else
            dblFraction = std::clamp( 1.0 - ( dblPhase - dblTravel - Mover.dblWait ) / Mover.dblReturnTime, 0.0, 1.0 );
    }

    if ( Mover.bStartsOpen )
        dblFraction = 1 - dblFraction;

    if ( Mover.KindValue == Kind::TrackChange )
    {
        const auto Rotation = BrushTransform_t::Rotation( Mover.vecAxis * ( Mover.dblDistance * ( 1 - dblFraction ) ), Mover.vecOrigin );

        return Rotation.Then( BrushTransform_t::Translation( { 0, 0, -Mover.dblTrackHeight * dblFraction } ) );
    }

    const auto dblAmount = Mover.dblDistance * dblFraction;

    return Mover.KindValue == Kind::Slide ? BrushTransform_t::Translation( Mover.vecAxis * dblAmount ) : BrushTransform_t::Rotation( Mover.vecAxis * dblAmount, Mover.vecOrigin );
}

}
