#pragma once

#include "core/document.h"

#include <tuple>

namespace claw
{

struct EntityTargets_t;
struct BrushEntityFrame_t;

class CEntityMotionSet
{
public:
    void Add( const MapEntity_t &Entity, const BrushEntityFrame_t &Frame, const EntityTargets_t &Targets, bool bFocused = false );
    void AddTrackCamera( const MapEntity_t &Node, const EntityTargets_t &Targets, double dblSpeed );
    double TrainDuration() const;
    std::optional<double> TrainLoop() const;
    std::vector<Vec3> TrainPath() const;
    std::optional<BrushTransform_t> Pose( ObjectID_t Brush, double dblElapsed ) const;

    bool Contains( ObjectID_t Brush ) const
    {
        return m_Brushes.contains( Brush );
    }

private:
    enum class Kind
    {
        Slide,
        Swing,
        Spin,
        Pendulum,
        TrackChange,
        Train
    };

    struct Leg_t
    {
        Vec3 vecFrom;
        Vec3 vecTo;
        double dblDeparture{};
        double dblArrival{};
        double dblEnd{};
    };

    struct Route_t
    {
        std::vector<Leg_t> Legs;
        std::optional<double> Loop;
    };

    struct Mover_t
    {
        Kind KindValue{};
        Vec3 vecOrigin;
        Vec3 vecAxis;
        double dblDistance{};
        double dblSpeed{};
        double dblWait{};
        double dblTravelTime{};
        double dblReturnTime{};
        bool bStartsOpen{};
        bool bOrientTrack{};
        bool bNoPitch{};
        bool bReverse{};
        double dblTrackHeight{};
        double dblWheels{};
        std::shared_ptr<const Route_t> pRoute;
    };

    static void FollowRoute( Mover_t &Mover, const MapEntity_t *pNode, const EntityTargets_t &Targets, bool bTrack );
    static Vec3 TrackDirection( const Mover_t &Mover, std::size_t iLeg, Vec3 vecPosition );
    bool BuildRoute( Mover_t &Mover, const MapEntity_t &Entity, const EntityTargets_t &Targets, bool bTrack );
    std::vector<Mover_t> m_Movers;
    std::map<ObjectID_t, std::size_t> m_Brushes;
    std::map<std::tuple<std::string, bool, double>, std::shared_ptr<const Route_t>> m_Routes;
};

double EntityMotionSeconds();

}
