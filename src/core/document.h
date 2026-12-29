#pragma once

#include "map_metadata.h"
#include "entity_names.h"

#include <cstdint>
#include <list>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace claw
{

struct DocumentVersion_t
{
    std::uint64_t iDocumentID{};
    std::uint64_t iRevision{};

    bool operator==( const DocumentVersion_t & ) const = default;
};

struct FaceRemap_t
{
    ObjectID_t From;
    ObjectID_t To;
    std::map<std::size_t, std::size_t> IndicesValue;
};

struct BrushChange_t
{
    ObjectID_t ID;
    std::optional<Bounds_t> BeforeBounds;
    std::optional<Bounds_t> AfterBounds;
    FaceRemap_t FaceRemap{};
};

struct EditResult
{
    DocumentVersion_t Version;
    std::vector<BrushChange_t> Changes;
    bool bMetadataChanged = false;
    std::vector<EntityId> AddedEntities;
    bool bMaterialNamesChanged = true;
};

class CBrushEdit
{
public:
    CBrushEdit( const CBrushEdit & ) = default;

    CBrushEdit( CBrushEdit && ) noexcept = default;

    CBrushEdit &operator=( const CBrushEdit &Other );

    CBrushEdit &operator=( CBrushEdit && ) noexcept = default;

    void Add( CBrush Brush, std::optional<std::size_t> BatchGroup = {} );
    bool AddWorldSolid( MapSolid_t Solid, std::optional<std::size_t> BatchGroup = {} );
    ObjectID_t AddFragment( ObjectID_t SourceValue, CBrush Brush, std::vector<std::optional<std::size_t>> SourceFaces );
    void Duplicate( ObjectID_t SourceValue );
    void Remove( ObjectID_t ID );
    void Replace( ObjectID_t ID, CBrush Brush, std::vector<std::optional<std::size_t>> SourceFaces = {},
                  std::shared_ptr<const MapSolid_t> pSolid = {} );
    void Translate( ObjectID_t ID, Vec3 vecDelta );
    void SetMetadata( MapFile_t Metadata );
    void SetSourceBrushEdit( MapFile_t Metadata );
    void Cancel();

private:
    friend class CDocument;

    enum class Action
    {
        Add,
        Duplicate,
        Remove,
        Replace,
        Translate
    };

    struct Request_t
    {
        Action ActionValue;
        ObjectID_t ID;
        std::optional<CBrush> Brush;
        Vec3 vecDelta;
        std::optional<std::size_t> BatchGroup{};
        std::vector<std::optional<std::size_t>> SourceFaces{};
        std::shared_ptr<const MapSolid_t> pSolid{};
    };

    CBrushEdit( DocumentVersion_t Base, std::string_view strLabel )
        : m_Base( Base ), m_strLabel( strLabel )
    {
    }

    DocumentVersion_t m_Base;
    std::string m_strLabel;
    std::vector<Request_t> m_Requests;
    std::shared_ptr<const MapFile_t> m_pMetadata;
    bool m_bSourceBrushEdit{};
};

class CDocument
{
public:
    CDocument();

    CDocument( const CDocument & ) = delete;

    CDocument &operator=( const CDocument & ) = delete;

    DocumentVersion_t Version() const
    {
        return m_Version;
    }

    const std::map<ObjectID_t, CBrush> &Brushes() const
    {
        return m_pGeometry->Brushes;
    }

    std::unique_ptr<const CDocument> ReadSnapshot() const;
    const CBrush *FindBrush( ObjectID_t ID ) const;
    std::map<ObjectID_t, std::string_view> ReconstructedBrushes() const;
    MapSolid_t BrushRecord( ObjectID_t ID ) const;
    MapColor BrushOutlineColor( ObjectID_t Brush ) const;
    std::optional<ObjectID_t> GroupOf( ObjectID_t Brush ) const;
    std::optional<ObjectID_t> GroupOf( EntityId Entity ) const;
    const MapFile_t &Metadata() const;
    const std::map<EntityId, const MapEntity_t *> &Entities() const;
    const MapEntity_t *FindEntity( EntityId ID ) const;
    using TransformKeys = std::map<std::string, std::shared_ptr<const EntityTransformKeys_t>>;
    void SetTransformKeys( TransformKeys Keys );
    std::shared_ptr<const EntityTransformKeys_t> ClassTransformKeys( std::string_view strClass ) const;
    std::optional<EntityId> OwnerOf( ObjectID_t Brush ) const;

    std::size_t UndoDepth() const
    {
        return m_UndoSteps.size();
    }

    std::size_t RedoDepth() const
    {
        return m_RedoSteps.size();
    }

    void SetEntityNameRules( EntityLinkSchema fnSchema, ManagerKeyResolver fnManagerKey )
    {
        m_fnLinkSchema = std::move( fnSchema );
        m_fnManagerKey = std::move( fnManagerKey );
    }

    const std::string &LastNameError() const
    {
        return m_strNameError;
    }

    bool CanUndo() const
    {
        return !m_UndoSteps.empty();
    }

    bool CanRedo() const
    {
        return !m_RedoSteps.empty();
    }

    std::uint64_t HistoryState() const
    {
        return m_iCurrentStateID;
    }

    std::size_t HistoryLimit() const
    {
        return m_nHistoryLimit;
    }

    void SetHistoryLimit( std::size_t nSteps );
    bool IsModified() const;
    bool MarkSaved( DocumentVersion_t WrittenVersion );

    void ForgetSavedState()
    {
        m_SavedStateID.reset();
    }

    std::string_view HistoryLabel( bool bRedo ) const
    {
        const auto &Steps = bRedo ? m_RedoSteps : m_UndoSteps;

        return Steps.empty() ? std::string_view{} : std::string_view( Steps.back().strLabel );
    }

    CBrushEdit BeginEdit( std::string_view strLabel = {} ) const
    {
        return CBrushEdit( m_Version, strLabel );
    }

    std::optional<EditResult> Commit( const CBrushEdit &Edit, std::optional<DocumentVersion_t> ContinueReplacements = {} );
    std::optional<EditResult> Undo();
    std::optional<EditResult> Redo();

private:
    friend bool LoadMapGeometry( MapFile_t &Detached, CDocument &Fresh );
    friend bool ImportMap( MapFile_t Detached, CDocument &Fresh );

    EntityLinkSchema m_fnLinkSchema;
    TransformKeys m_TransformKeys;
    void RefreshTransformKeys();
    ManagerKeyResolver m_fnManagerKey;
    std::string m_strNameError;

    struct Metadata_t
    {
        struct Solid_t
        {
            const MapSolid_t *pRecord;
            MapColor Outline;
        };

        MapFile_t Map;
        bool bCustomKeys{};
        std::map<EntityId, const MapEntity_t *> Entities;
        std::map<ObjectID_t, EntityId> Owners;
        std::map<ObjectID_t, ObjectID_t> GroupsByBrush;
        std::map<EntityId, ObjectID_t> GroupsByEntity;
        std::map<ObjectID_t, MapColor> GroupColors;
        std::map<ObjectID_t, Solid_t> Solids;
    };

    struct HistoryStep_t
    {
        std::uint64_t iAlternateStateID{};
        std::string strLabel;
        std::vector<BrushChange_t> Changes;
        std::map<ObjectID_t, CBrush> AlternateBrushes;
        std::map<ObjectID_t, ObjectID_t> AlternateGroups;
        std::map<ObjectID_t, std::shared_ptr<const MapSolid_t>> AlternateSolids;
        std::optional<std::shared_ptr<const Metadata_t>> AlternateMetadata;
        bool bMaterialNamesChanged{};
    };

    struct GeometryState_t
    {
        std::map<ObjectID_t, CBrush> Brushes;
        std::map<ObjectID_t, ObjectID_t> Groups;
        std::map<ObjectID_t, std::shared_ptr<const MapSolid_t>> LooseSolids;
    };

    struct SnapshotTag_t
    {
    };

    CDocument( const CDocument &SourceValue, SnapshotTag_t );

    std::optional<EditResult> Commit( const CBrushEdit &Edit, MapFile_t *pMetadataCopy,
                                      std::optional<DocumentVersion_t> ContinueReplacements, bool bImport = false );
    bool PrepareMetadata( const MapFile_t &SourceValue, HistoryStep_t &Step, std::uint64_t &iLastObject,
                          std::uint64_t &iLastEntity, std::vector<EntityId> &AddedEntities,
                          const std::map<ObjectID_t, ObjectID_t> &FragmentIDs ) const;
    EditResult ExchangeStep( HistoryStep_t &Step, bool bForward );

    DocumentVersion_t m_Version;
    std::uint64_t m_nLastObjectNumber{};
    std::uint64_t m_nLastEntityNumber{};
    std::uint64_t m_iCurrentStateID{};
    std::optional<std::uint64_t> m_SavedStateID{ 0 };
    std::size_t m_nHistoryLimit{ std::numeric_limits<std::size_t>::max() };
    std::shared_ptr<GeometryState_t> m_pGeometry;
    std::shared_ptr<const Metadata_t> m_pMetadata;
    std::list<HistoryStep_t> m_UndoSteps;
    std::list<HistoryStep_t> m_RedoSteps;
};

}
