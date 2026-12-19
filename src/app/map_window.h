#pragma once

#include "view_state.h"
#include "brush_editing.h"
#include "face_inspector.h"
#include "map_annotations.h"
#include "point_entity_view.h"
#include "texture_catalog.h"

#include <QMdiSubWindow>
#include <QFileSystemWatcher>
#include <QString>
#include <QUuid>

#include <algorithm>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <vector>

namespace pble
{
    struct FGDCatalog_t;
    class CMainWindow;
    class MapViews;

    struct PreviousAutosave_t
    {
        QString strDirectory;
        QUuid ID;
        std::uint64_t iRevision;
        bool bRetain;
    };

    class CFaceSelection
    {
    public:
        void Select( FaceID_t Face )
        {
            if ( m_Faces.insert( Face ).second )
                m_Order.push_back( Face );
        }

        void Deselect( FaceID_t Face )
        {
            m_Faces.erase( Face );
            std::erase( m_Order, Face );
        }

        void Clear()
        {
            m_Faces.clear();
            m_Order.clear();
        }

        const std::set<FaceID_t> &Faces() const
        {
            return m_Faces;
        }

        const std::vector<FaceID_t> &Order() const
        {
            return m_Order;
        }

        std::optional<FaceID_t> Latest( const auto &fnEligible ) const
        {
            // Peter: Keep chronological order for remapping, but use the newest surviving pick as the donor.
            for ( auto It = m_Order.rbegin(); It != m_Order.rend(); ++It )
                if ( fnEligible( *It ) )
                    return *It;

            return {};
        }

        void Prune( const auto &fnUnavailable )
        {
            std::erase_if( m_Order, [&]( FaceID_t Face )
                           {
                               if ( !fnUnavailable( Face ) )
                                   return false;

                               m_Faces.erase( Face );
                               return true;
                           } );
        }

        void Remap( const auto &fnRemap )
        {
            CFaceSelection Updated;

            for ( const auto Face : m_Order )
                if ( const auto Replacement = fnRemap( Face ) )
                    Updated.Select( *Replacement );

            *this = std::move( Updated );
        }

    private:
        std::set<FaceID_t> m_Faces;
        std::vector<FaceID_t> m_Order;
    };

    struct OpenMap_t
    {
        CDocument Document;
        Bounds_t PointEntityBounds( const MapEntity_t &Entity ) const;
        bool PointEntityScalable( const MapEntity_t &Entity ) const;
        EntityLinkRole FGDLinkRole( const MapEntity_t &Entity, std::string_view strKey ) const;
        std::optional<std::string_view> ManagerTarget( const MapEntity_t &Entity, std::string_view strKey ) const;
        const EntityTargets_t &CurrentEntityTargets();
        BrushEditing Editing{ Document, [this]( const MapEntity_t &Entity )
                              {
                                  return PointEntityBounds( Entity );
                              },
                              [this]( const MapEntity_t &Entity, std::string_view strKey )
                              {
                                  return FGDLinkRole( Entity, strKey );
                              },
                              [this]( const MapEntity_t &Entity )
                              {
                                  return PointEntityScalable( Entity );
                              },
                              [this]( const MapEntity_t &Entity, std::string_view strKey )
                              {
                                  return ManagerTarget( Entity, strKey );
                              } };
        bool bHistoryDisabled{};
        QString strTitle;
        QString strFilePath;
        std::optional<CameraView> LastCameraView;
        QUuid RecoveryID;
        QString strRecoveryDirectory;
        std::vector<PreviousAutosave_t> PreviousAutosaves;
        QString strRecoverySourcePath;
        std::uint64_t iRecoveryOrdinal{};
        std::optional<DocumentVersion_t> LastAutosave;
        QString strMapExportPath;
        bool bExportVisibleOnly{};
        QString strProfileID;
        QStringList ProfileDiagnostics;
        std::shared_ptr<const FGDCatalog_t> pClassCatalog;
        mutable CFGDEntityIndex EntityClasses;
        std::unique_ptr<EntityTargets_t> pEntityTargets;
        std::shared_ptr<const CEntityMotionSet> pEntityMotion;
        std::shared_ptr<const BrushEntityColors> pBrushEntityColors;
        QString strPointClass;
        bool bPointClassEntered = false;
        std::optional<EntityId> SelectedEntity;
        std::optional<EntityId> FirstConnectionEntity;
        std::set<EntityId> ConnectionPair( const std::set<ObjectID_t> &Brushes, const std::set<EntityId> &Points ) const;
        std::set<EntityId> PointSelection;
        std::set<ObjectID_t> LastBrushSelection;
        bool bUpdatingSelection{};
        bool bIgnoreGroups{};
        std::shared_ptr<CEntityPreviewClock> pPreviewClock = std::make_shared<CEntityPreviewClock>();
        std::optional<Vec3> EntityDraft;
        std::shared_ptr<const PointEntityDisplay_t> pPointDisplay;
        std::vector<Vec3> DecalOrigins;
        QMap<QString, std::shared_ptr<const SpritePreview_t>> SpritePreviews;
        std::size_t nSpriteBytes{};
        QMap<QString, std::shared_ptr<const StudioPreview_t>> StudioPreviews;
        std::size_t nStudioBytes{};
        QString strCurrentTexture;
        QString strTextureGroup;
        QString strSelectedPrefab;
        QStringList RecentTextures;
        std::optional<QStringList> TextureMounts;
        CTextureCatalog TextureCatalog;
        std::optional<QString> FaceTextureOverride;
        CFaceSelection FaceSelection;
        bool bNeedsFaceSeed{};
        std::optional<FaceID_t> LiftedFace;
        FaceClickMode FaceClickModeValue = FaceClickMode::LiftAndSelect;
        bool bFaceHighlight = true;
        ViewTool Tool = ViewTool::Selection;
        std::set<ObjectID_t> FilterMembers;
        std::set<ObjectID_t> Hidden;
        std::set<EntityId> HiddenPoints;
        std::set<ObjectID_t> QuickHidden;
        std::set<EntityId> QuickHiddenPoints;
        std::set<QString> HiddenAutoGroups;
        QStringList CollapsedAutoGroups;
        std::optional<DocumentVersion_t> AutoGroupVersion;
        QStringList PopulatedAutoGroups;
        std::set<std::int32_t> RevealedVISGroups;
        QString strSkyName;
        QStringList SkyRoots;
        std::shared_ptr<const TextureLights_t> pTextureLights;
        std::unique_ptr<QFileSystemWatcher> pRADWatcher;
        QStringList RADPaths;
        QStringList LightingConfigs;
        QStringList ChangedWads;
        quint64 iArchiveRevision{};
        bool bReloadingWads{};
        std::shared_ptr<const SkyboxPreview_t> pSkybox;
        std::shared_ptr<const std::map<ObjectID_t, Vec3>> pFilterColors;
        std::int32_t iSelectedVISGroup{};
        MapAnnotations_t Annotations;

        QString FaceMaterial() const;

        void ResetFaceSelection()
        {
            FaceSelection.Clear();
            bNeedsFaceSeed = false;
            LiftedFace.reset();
            FaceTextureOverride.reset();
        }

        void PruneFaceSelection( bool bDiscardHidden = false )
        {
            const auto fnUnavailable = [&]( FaceID_t Face )
            {
                const auto *pBrush = Document.FindBrush( Face.Brush );

                return !pBrush || Face.iFace >= pBrush->Faces().size() || ( bDiscardHidden && Hidden.contains( Face.Brush ) );
            };

            FaceSelection.Prune( fnUnavailable );

            if ( LiftedFace && fnUnavailable( *LiftedFace ) )
                LiftedFace.reset();
        }

        void ReconcileFaceSelection( const EditResult &Edit )
        {
            if ( FaceSelection.Faces().empty() && !LiftedFace )
                return;

            std::map<ObjectID_t, std::vector<const FaceRemap_t *>> Remapped;

            for ( const auto &Change : Edit.Changes )
                if ( Change.FaceRemap.From != ObjectID_t{} )
                    Remapped[Change.FaceRemap.From].push_back( &Change.FaceRemap );

            if ( !Remapped.empty() )
            {
                const auto fnRemap = [&]( FaceID_t Face ) -> std::optional<FaceID_t>
                {
                    const auto Found = Remapped.find( Face.Brush );

                    if ( Found == Remapped.end() )
                        return Face;

                    for ( const auto *pPart : Found->second )
                        if ( const auto IndexValue = pPart->IndicesValue.find( Face.iFace ); IndexValue != pPart->IndicesValue.end() )
                            return FaceID_t{ pPart->To, IndexValue->second };

                    return {};
                };

                FaceSelection.Remap( fnRemap );

                if ( LiftedFace )
                    LiftedFace = fnRemap( *LiftedFace );
            }

            PruneFaceSelection();
        }
    };

    std::optional<Bounds_t> TransformSelectionBounds( const OpenMap_t &Map );
    Bounds_t MapRenderBounds( const OpenMap_t &Map );
    Vec3 TransformSelectionPivot( const OpenMap_t &Map, Bounds_t Bounds );
    const DecalView_t *SelectedDecal( const OpenMap_t &Map );

    class CMapWindow final : public QMdiSubWindow
    {
    public:
        CMapWindow( CMainWindow &Editor, std::shared_ptr<OpenMap_t> pMap,
                    std::optional<Projection> Independent );
        ~CMapWindow() override;

        const std::shared_ptr<OpenMap_t> &Map() const
        {
            return m_pMap;
        }

        MapViews *Views() const
        {
            return m_pViews;
        }

        bool Independent() const
        {
            return m_bIndependent;
        }

        bool Closing() const
        {
            return m_bClosing;
        }

        QRect LayoutGeometry() const;

    protected:
        void closeEvent( QCloseEvent *pEvent ) override;
        void resizeEvent( QResizeEvent *pEvent ) override;
        void moveEvent( QMoveEvent *pEvent ) override;

    private:
        CMainWindow &m_Editor;
        std::shared_ptr<OpenMap_t> m_pMap;
        MapViews *m_pViews;
        bool m_bIndependent;
        bool m_bClosing = false;
        QRect m_NormalBounds;
    };
}
