#pragma once

#include "core/entity_links.h"
#include "core/entity_editing.h"

#include <array>
#include <set>

namespace pble
{
    struct FGDClass_t;
    struct FGDCatalog_t;
    std::optional<std::string_view> ManagerTargetName( const MapEntity_t &Entity, std::string_view strKey, const FGDClass_t *pDefinition );

    class CFGDEntityIndex
    {
    public:
        const FGDClass_t *Definition( const std::shared_ptr<const FGDCatalog_t> &pCatalog, std::string_view strName );
        EntityLinkRole Role( const std::shared_ptr<const FGDCatalog_t> &pCatalog, std::string_view strName, std::string_view strKey );

    private:
        void Synchronize( const std::shared_ptr<const FGDCatalog_t> &pCatalog );

        struct Definition_t
        {
            const FGDClass_t *pType{};
            std::map<std::string, EntityLinkRole> Links;
        };

        std::shared_ptr<const FGDCatalog_t> m_pSource;
        std::map<std::string, Definition_t> m_Classes;
    };

    struct EntityGuideLine_t
    {
        Vec3 vecStart;
        Vec3 vecEnd;
        Vec3 vecColor;
        bool bWireOnly{};
        bool bConnection{};
        std::optional<Vec3> EndColor{};
        bool bDashed{};
        bool bModelEdge{};
    };

    struct SpritePreview_t;
    class CEntityMotionSet;

    struct EntityBeam_t
    {
        Vec3 vecStart;
        Vec3 vecEnd;
        Vec3 vecColor;
        double dblWidth;
        double dblOpacity;
        EntityId SourceValue{};
        std::shared_ptr<const SpritePreview_t> pSprite;
        unsigned iFirstFrame{};
        double dblFrameRate{};
        double dblScrollRate{};
        std::optional<ObjectID_t> StartMover{};
        std::optional<ObjectID_t> EndMover{};
        double dblNoiseAmplitude{};
    };

    struct EntityTargets_t
    {
        EntityTargets_t( const CDocument &Document, const EntityLinkSchema &fnSchema, std::shared_ptr<const FGDCatalog_t> pCatalog = {}, std::span<const MapEntity_t> Path = {} );

        EntityTargets_t( const EntityTargets_t & ) = delete;

        EntityTargets_t &operator=( const EntityTargets_t & ) = delete;

        const MapEntity_t *First( std::string_view strName, std::string_view strClassName = {} ) const;
        const MapEntity_t *PreviousTrack( std::string_view strName ) const;
        std::optional<Vec3> Position( const MapEntity_t &Entity ) const;

        enum class LinkKind
        {
            Target,
            Path,
            KillTarget
        };

        struct Link_t
        {
            const MapEntity_t *pSource;
            std::string strDestination;
            LinkKind KindValue;
        };

        DocumentVersion_t Version;
        std::shared_ptr<const FGDCatalog_t> pCatalog;
        std::vector<MapEntity_t> LegacyNodes;
        std::map<std::string, std::vector<const MapEntity_t *>> Named;
        std::map<std::pair<std::string, std::string>, const MapEntity_t *> TypedTargets;
        std::map<std::string, const MapEntity_t *> TrackPredecessors;
        std::map<std::string, const MapEntity_t *> MomentaryControls;
        std::map<EntityId, BrushEntityFrame_t> BrushFrames;
        std::set<EntityId> LightingPositionInputs;
        std::vector<Link_t> Links;
        std::vector<const MapEntity_t *> BeamSources;
    };

    struct RotationGuide_t
    {
        Vec3 vecPivot;
        Vec3 vecAxis;
        Vec3 vecRadial;
        double dblSweep{};
        bool bStartsOpen{};
    };

    struct LightColorBrightness_t
    {
        Vec3 vecColor{ 1, 1, 1 };
        double dblBrightness = 200;
    };

    LightColorBrightness_t ParseLightColorBrightness( std::string_view strValue );

    struct SpotLightGuide_t
    {
        Vec3 vecDirection;
        Vec3 vecColor;
        double dblInnerAngle{};
        double dblOuterAngle{};
        double dblBrightness = 200;

        static constexpr double RANGE = 320;
        std::array<Vec3, 32> RimOffsets( double dblHalfAngle ) const;
    };

    double EntityNumber( const MapEntity_t &Entity, std::string_view strKey, double dblFallback );
    Vec3 EntityDirection( const MapEntity_t &Entity );
    std::optional<RotationGuide_t> EntityRotationGuide( const MapEntity_t &Entity, const BrushEntityFrame_t &Frame );
    SpotLightGuide_t SpotLightGuide( const EntityTargets_t &Targets, const MapEntity_t &Entity, Vec3 vecOrigin,
                                     const std::map<EntityId, Vec3> &PreviewPositions = {} );
    void AppendRotationGuide( std::vector<EntityGuideLine_t> &Lines, const RotationGuide_t &Guide );
    void AppendSpotLightGuide( std::vector<EntityGuideLine_t> &Lines, Vec3 vecOrigin, const SpotLightGuide_t &Guide, bool bSelected );
    void AppendLinkArrow( std::vector<EntityGuideLine_t> &Lines, Vec3 vecFrom, Vec3 vecTo, Vec3 vecColor, bool bDashed = false );
    std::vector<EntityBeam_t> EntityBeams( const EntityTargets_t &Targets, const std::map<const MapEntity_t *, Vec3> &Positions,
                                           const CEntityMotionSet *pMotion = nullptr );
    void AppendEntityLinks( std::vector<EntityGuideLine_t> &Lines, const EntityTargets_t &Targets,
                            const std::map<const MapEntity_t *, Vec3> &Positions, bool bShowPaths, bool bShowConnections,
                            const MapEntity_t *pExtendedPath = nullptr, Vec3 vecExtension = {} );
    BrushTransform_t DirectionFrame( Vec3 vecDirection );
}
