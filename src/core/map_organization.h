#pragma once

#include "document.h"

#include <span>

namespace pble
{
    using MapMemberID = std::variant<ObjectID_t, EntityId>;

    enum class GroupFocus
    {
        WholeGroup,
        Individual
    };
    enum class VISGroupAssignment
    {
        ReplaceDirect,
        KeepExisting,
        ReplaceAll
    };

    MapFile_t MetadataWithLooseBrushes( const CDocument &Document );

    std::optional<ObjectID_t> ContainingGroup( const CDocument &Document, MapMemberID Member,
                                               GroupFocus Focus = GroupFocus::WholeGroup );
    std::map<MapMemberID, std::vector<MapMemberID>> SelectionUnits( const CDocument &Document, std::span<const MapMemberID> Members, GroupFocus Focus );
    std::vector<MapMemberID> OrdinaryGroupMembers( const CDocument &Document, MapMemberID Member );
    std::optional<EditResult> GetGroupMembers( CDocument &Document, DocumentVersion_t Version,
                                               std::span<const MapMemberID> SelectionValue, GroupFocus Focus );
    std::optional<EditResult> UngroupMembers( CDocument &Document, DocumentVersion_t Version,
                                              std::span<const MapMemberID> SelectionValue, GroupFocus Focus );

    struct VISGroupChoice_t
    {
        std::optional<std::int32_t> ID;
        std::optional<MapVISGroup_t> Created;
    };

    std::optional<MapVISGroup_t> MakeVISGroup( const MapFile_t &Map, std::string strName,
                                               std::array<std::uint8_t, 4> Color, bool bVisible = true );
    bool PrepareVISGroupChoice( MapFile_t &Map, const VISGroupChoice_t &Choice );

    struct VISGroupMembership_t
    {
        std::int32_t iOwn{};
        std::vector<std::int32_t> Inherited;
    };

    struct CreatedVISGroup_t
    {
        std::int32_t iID{};
        EditResult Edit;
    };

    struct VISGroupVisibility_t
    {
        std::int32_t iID{};
        bool bVisible{};
    };

    std::optional<std::vector<VISGroupMembership_t>> VISGroupMemberships( const CDocument &Document,
                                                                          std::span<const MapMemberID> Members );
    std::optional<VISGroupMembership_t> VISGroupMembership( const CDocument &Document, MapMemberID Member );
    std::vector<MapMemberID> VISGroupMembers( const CDocument &Document, std::int32_t iID );
    std::optional<CreatedVISGroup_t> CreateVISGroup( CDocument &Document, DocumentVersion_t Version,
                                                     std::span<const MapMemberID> SelectionValue, std::string strName,
                                                     std::array<std::uint8_t, 4> Color, bool bVisible = true,
                                                     VISGroupAssignment Assignment = VISGroupAssignment::ReplaceDirect );
    std::optional<EditResult> AssignVISGroup( CDocument &Document, DocumentVersion_t Version,
                                              std::span<const MapMemberID> SelectionValue, std::int32_t iID,
                                              VISGroupAssignment Assignment = VISGroupAssignment::ReplaceDirect,
                                              bool bHideGroup = false );
    std::optional<EditResult> RenameVISGroup( CDocument &Document, DocumentVersion_t Version, std::int32_t iID, std::string strName );
    std::optional<EditResult> RecolorVISGroup( CDocument &Document, DocumentVersion_t Version, std::int32_t iID,
                                               std::array<std::uint8_t, 4> Color );
    std::optional<EditResult> ApplyVISGroupVisibility( CDocument &Document, DocumentVersion_t Version,
                                                       std::span<const VISGroupVisibility_t> Visibility );
    std::optional<EditResult> MergeVISGroups( CDocument &Document, DocumentVersion_t Version,
                                              std::span<const std::int32_t> Sources, std::int32_t iDestination );
    std::optional<EditResult> RemoveVISGroup( CDocument &Document, DocumentVersion_t Version, std::int32_t iID );
    std::optional<EditResult> PurgeEmptyVISGroups( CDocument &Document, DocumentVersion_t Version );
}
