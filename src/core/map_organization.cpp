#include "map_organization.h"

#include <algorithm>
#include <iterator>
#include <map>
#include <set>
#include <string_view>
#include <utility>

namespace pble
{
    namespace
    {
        enum class Kind
        {
            Brush,
            Entity,
            Group
        };

        struct Location_t
        {
            Kind KindValue;
            const MapObjectHeader_t *pHeader{};
            std::optional<ObjectID_t> Parent;
            std::optional<EntityId> Owner;
        };

        using Locations = std::map<MapMemberID, Location_t>;
        using Selection = std::set<MapMemberID>;

        void VisitObjects( auto &Objects, std::optional<ObjectID_t> Parent, const auto &fnVisit )
        {
            for ( auto &Object : Objects )
            {
                if ( auto pSolid = std::get_if<MapSolid_t>( &Object.Data ) )
                {
                    fnVisit( std::get<ObjectID_t>( pSolid->Geometry ), pSolid->Header, Kind::Brush, Parent, std::optional<EntityId>{} );
                }
                else if ( auto pEntity = std::get_if<MapEntity_t>( &Object.Data ) )
                {
                    fnVisit( pEntity->ID, pEntity->Header, Kind::Entity, Parent, std::optional<EntityId>{} );

                    for ( auto &Solid : pEntity->Solids )
                        fnVisit( std::get<ObjectID_t>( Solid.Geometry ), Solid.Header, Kind::Brush, Parent, std::optional{ pEntity->ID } );
                }
                else
                {
                    auto &Group = std::get<MapGroup_t>( Object.Data );
                    fnVisit( Group.ID, Group.Header, Kind::Group, Parent, std::optional<EntityId>{} );
                    VisitObjects( Group.Objects, Group.ID, fnVisit );
                }
            }
        }

        Locations Inspect( const CDocument &Document )
        {
            Locations LocationsValue;
            VisitObjects( Document.Metadata().Objects, {}, [&]( MapMemberID Member, const MapObjectHeader_t &Header, Kind KindValue, std::optional<ObjectID_t> Parent, std::optional<EntityId> Owner )
                          {
                              LocationsValue.emplace( Member, Location_t{ KindValue, &Header, Parent, Owner } );
                          } );

            for ( const auto &[ID, Brush] : Document.Brushes() )
            {
                if ( !LocationsValue.contains( ID ) )
                {
                    const auto Group = Document.GroupOf( ID );

                    if ( Group )
                        LocationsValue.try_emplace( *Group, Location_t{ Kind::Group, nullptr, {}, {} } );

                    LocationsValue.emplace( ID, Location_t{ Kind::Brush, nullptr, Group, {} } );
                }
            }

            return LocationsValue;
        }

        const Location_t *LiveLocation( const CDocument &Document, const Locations &LocationsValue, MapMemberID Member )
        {
            const auto Entry = LocationsValue.find( Member );

            if ( Entry == LocationsValue.end() )
                return nullptr;

            const auto &Location = Entry->second;

            if ( Location.KindValue == Kind::Brush && !Document.FindBrush( std::get<ObjectID_t>( Member ) ) )
                return nullptr;

            if ( Location.KindValue == Kind::Entity && !Document.FindEntity( std::get<EntityId>( Member ) ) )
                return nullptr;

            return &Location;
        }

        std::optional<ObjectID_t> Outermost( const Locations &LocationsValue, std::optional<ObjectID_t> Group )
        {
            while ( Group )
            {
                const auto Parent = LocationsValue.at( *Group ).Parent;

                if ( !Parent )
                    break;

                Group = Parent;
            }

            return Group;
        }

        bool Inside( const Locations &LocationsValue, std::optional<ObjectID_t> Group, ObjectID_t Ancestor )
        {
            for ( ; Group; Group = LocationsValue.at( *Group ).Parent )
                if ( *Group == Ancestor )
                    return true;

            return false;
        }

        std::optional<Selection> SelectedMembers( const CDocument &Document, const Locations &LocationsValue,
                                                  std::span<const MapMemberID> SelectionValue )
        {
            Selection ResultValue;

            for ( const auto Member : SelectionValue )
            {
                if ( !LiveLocation( Document, LocationsValue, Member ) )
                    return {};

                ResultValue.insert( Member );
            }

            return ResultValue;
        }

        MapMemberID SelectionRoot( const Locations &LocationsValue, MapMemberID Member, GroupFocus Focus )
        {
            if ( const auto Owner = LocationsValue.at( Member ).Owner )
                Member = *Owner;

            if ( Focus == GroupFocus::WholeGroup )
            {
                const auto &Location = LocationsValue.at( Member );
                const auto Group = Location.KindValue == Kind::Group ? std::optional{ std::get<ObjectID_t>( Member ) } : Location.Parent;

                if ( const auto Root = Outermost( LocationsValue, Group ) )
                    return *Root;
            }

            return Member;
        }

        std::optional<Selection> OrdinaryUnits( const CDocument &Document, const Locations &LocationsValue,
                                                std::span<const MapMemberID> SelectionValue, GroupFocus Focus )
        {
            const auto Selected = SelectedMembers( Document, LocationsValue, SelectionValue );

            if ( !Selected )
                return {};

            Selection Units;

            for ( const auto Member : *Selected )
                Units.insert( SelectionRoot( LocationsValue, Member, Focus ) );

            Selection ResultValue;

            for ( const auto Member : Units )
            {
                auto Parent = LocationsValue.at( Member ).Parent;

                while ( Parent && !Units.contains( *Parent ) )
                    Parent = LocationsValue.at( *Parent ).Parent;

                if ( !Parent )
                    ResultValue.insert( Member );
            }

            return ResultValue;
        }

        std::vector<MapObject_t> *Children( std::vector<MapObject_t> &Objects, ObjectID_t Wanted )
        {
            for ( auto &Object : Objects )
                if ( auto pGroup = std::get_if<MapGroup_t>( &Object.Data ) )
                {
                    if ( pGroup->ID == Wanted )
                        return &pGroup->Objects;

                    if ( auto pFound = Children( pGroup->Objects, Wanted ) )
                        return pFound;
                }

            return nullptr;
        }

        std::vector<MapObject_t> *Destination( MapFile_t &Map, std::optional<ObjectID_t> Parent )
        {
            return Parent ? Children( Map.Objects, *Parent ) : &Map.Objects;
        }

        void Materialize( MapFile_t &Map, const CDocument &Document, const Locations &LocationsValue, const Selection &Targets )
        {
            std::set<ObjectID_t> Related;

            for ( const auto Member : Targets )
            {
                const auto &Location = LocationsValue.at( Member );

                if ( Location.Parent )
                    Related.insert( *Location.Parent );

                if ( Location.KindValue == Kind::Group )
                    Related.insert( std::get<ObjectID_t>( Member ) );
            }

            std::map<ObjectID_t, std::size_t> LooseGroups;

            for ( const auto &[Member, Location] : LocationsValue )
            {
                if ( Location.KindValue != Kind::Brush || Location.pHeader )
                    continue;

                auto Group = Location.Parent;

                while ( Group && !Related.contains( *Group ) )
                    Group = LocationsValue.at( *Group ).Parent;

                if ( !Group && !Targets.contains( Member ) )
                    continue;

                const auto ID = std::get<ObjectID_t>( Member );
                MapObject_t Brush{ Document.BrushRecord( ID ) };

                if ( !Location.Parent )
                {
                    Map.Objects.push_back( std::move( Brush ) );
                }
                else if ( LocationsValue.at( *Location.Parent ).pHeader )
                {
                    Children( Map.Objects, *Location.Parent )->push_back( std::move( Brush ) );
                }
                else
                {
                    const auto GroupID = *Location.Parent;
                    const auto [Slot, bInserted] = LooseGroups.try_emplace( GroupID, Map.Objects.size() );

                    if ( bInserted )
                        Map.Objects.push_back( { MapGroup_t{ MapObjectHeader_t::ForNewGroup( GroupID.nNumber ), {}, GroupID } } );

                    std::get<MapGroup_t>( Map.Objects[Slot->second].Data ).Objects.push_back( std::move( Brush ) );
                }
            }
        }

        MapMemberID ObjectID( const MapObject_t &Object )
        {
            if ( const auto *pSolid = std::get_if<MapSolid_t>( &Object.Data ) )
                return std::get<ObjectID_t>( pSolid->Geometry );

            if ( const auto *pEntity = std::get_if<MapEntity_t>( &Object.Data ) )
                return pEntity->ID;

            return std::get<MapGroup_t>( Object.Data ).ID;
        }

        using MovedObjects = std::vector<std::pair<MapMemberID, MapObject_t>>;

        void Extract( std::vector<MapObject_t> &Objects, const Selection &SelectionValue, MovedObjects &Moved )
        {
            std::vector<MapObject_t> Retained;
            Retained.reserve( Objects.size() );

            for ( auto &Object : Objects )
            {
                const auto ID = ObjectID( Object );

                if ( SelectionValue.contains( ID ) )
                {
                    Moved.emplace_back( ID, std::move( Object ) );

                    continue;
                }

                if ( auto pGroup = std::get_if<MapGroup_t>( &Object.Data ) )
                    Extract( pGroup->Objects, SelectionValue, Moved );

                Retained.push_back( std::move( Object ) );
            }

            Objects = std::move( Retained );
        }

        void Dissolve( std::vector<MapObject_t> &Objects, const Selection &Groups )
        {
            std::vector<MapObject_t> Unpacked;
            Unpacked.reserve( Objects.size() );

            for ( auto &Object : Objects )
            {
                if ( auto pGroup = std::get_if<MapGroup_t>( &Object.Data ); pGroup && Groups.contains( pGroup->ID ) )
                    std::ranges::move( pGroup->Objects, std::back_inserter( Unpacked ) );
                else
                    Unpacked.push_back( std::move( Object ) );
            }

            Objects = std::move( Unpacked );
        }

        void PruneVacated( std::vector<MapObject_t> &Objects, const std::set<ObjectID_t> &Parents )
        {
            for ( auto &Object : Objects )
                if ( auto pGroup = std::get_if<MapGroup_t>( &Object.Data ) )
                    PruneVacated( pGroup->Objects, Parents );

            std::erase_if( Objects, [&]( const MapObject_t &Object )
                           {
                               const auto *pGroup = std::get_if<MapGroup_t>( &Object.Data );

                               return pGroup && pGroup->Objects.empty() && Parents.contains( pGroup->ID );
                           } );
        }

        bool AlreadyGrouped( const CDocument &Document, const Locations &LocationsValue, const Selection &Units, ObjectID_t Group )
        {
            return std::ranges::all_of( LocationsValue, [&]( const auto &Item )
                                        {
                                            const auto &[ID, Location] = Item;

                                            return Location.Parent != Group || Location.Owner || !LiveLocation( Document, LocationsValue, ID ) || Units.contains( ID );
                                        } );
        }

        std::optional<EditResult> SaveMetadata( CDocument &Document, DocumentVersion_t Version, MapFile_t Map )
        {
            if ( Document.Version() != Version || Map == Document.Metadata() )
                return {};

            auto Edit = Document.BeginEdit();
            Edit.SetMetadata( std::move( Map ) );

            return Document.Commit( Edit );
        }

        std::vector<MapMemberID> CollectLeaves( const CDocument &Document, const Locations &LocationsValue, const auto &fnMatches )
        {
            std::vector<MapMemberID> ResultValue;

            for ( const auto &[ID, Location] : LocationsValue )
            {
                if ( !LiveLocation( Document, LocationsValue, ID ) || Location.KindValue == Kind::Group )
                    continue;

                if ( Location.KindValue == Kind::Entity && !Document.FindEntity( std::get<EntityId>( ID ) )->IsPoint() )
                    continue;

                if ( fnMatches( Location ) )
                    ResultValue.push_back( ID );
            }

            return ResultValue;
        }

        std::int32_t OwnID( const Location_t &Location )
        {
            return Location.pHeader ? Location.pHeader->iVISGroupID : 0;
        }

        VISGroupMembership_t VisibilityOf( const MapFile_t &Map, const Locations &LocationsValue, const Location_t &Location )
        {
            VISGroupMembership_t ResultValue{ OwnID( Location ), {} };
            const auto fnInherit = [&]( std::int32_t iID )
            {
                if ( iID != 0 && std::ranges::find( ResultValue.Inherited, iID ) == ResultValue.Inherited.end() )
                    ResultValue.Inherited.push_back( iID );
            };

            const auto fnIncludeHeader = [&]( const MapObjectHeader_t *pHeader, bool bPrimary )
            {
                if ( pHeader )
                {
                    if ( bPrimary )
                        fnInherit( pHeader->iVISGroupID );

                    for ( const auto iID : pHeader->AdditionalVISGroups )
                        fnInherit( iID );
                }
            };

            fnIncludeHeader( Location.pHeader, false );

            if ( Location.Owner )
                fnIncludeHeader( LocationsValue.at( *Location.Owner ).pHeader, true );

            for ( auto Ancestor = Location.Parent; Ancestor; Ancestor = LocationsValue.at( *Ancestor ).Parent )
                fnIncludeHeader( LocationsValue.at( *Ancestor ).pHeader, true );

            fnIncludeHeader( &Map.WorldHeader, false );
            fnInherit( Map.WorldHeader.iVISGroupID );

            return ResultValue;
        }

        auto FindVISGroup( auto &Map, std::int32_t iID ) -> decltype( &Map.RMF->VISGroupsValue.front() )
        {
            if ( !Map.RMF || iID == 0 )
                return nullptr;

            auto &Entries = Map.RMF->VISGroupsValue;
            decltype( &Entries.front() ) pMatch = nullptr;

            for ( auto &Group : Entries )
            {
                if ( Group.iID != iID )
                    continue;

                if ( pMatch )
                    return nullptr;

                pMatch = &Group;
            }

            return pMatch;
        }

        char Folded( char iCh )
        {
            return iCh >= 'A' && iCh <= 'Z' ? char( iCh - 'A' + 'a' ) : iCh;
        }

        bool ValidName( const MapFile_t &Map, std::string_view strName, std::optional<std::int32_t> Ignored = {} )
        {
            if ( strName.size() >= 128 || strName.find( '\0' ) != std::string_view::npos ||
                 strName.find_first_not_of( " \t\r\n" ) == std::string_view::npos )
                return false;

            return !Map.RMF || std::ranges::none_of( Map.RMF->VISGroupsValue, [&]( const MapVISGroup_t &Group )
                                                     {
                                                         return Ignored != Group.iID &&
                                                                std::ranges::equal( strName, Group.strName, []( char iA, char iB )
                                                                                    {
                                                                                        return Folded( iA ) == Folded( iB );
                                                                                    } );
                                                     } );
        }

        void AddMembership( MapObjectHeader_t &Header, std::int32_t iID )
        {
            if ( !iID || iID == Header.iVISGroupID )
                return;

            if ( !Header.iVISGroupID )
                Header.iVISGroupID = iID;
            else if ( std::ranges::find( Header.AdditionalVISGroups, iID ) == Header.AdditionalVISGroups.end() )
                Header.AdditionalVISGroups.push_back( iID );
        }

        void SetAssignments( MapFile_t &Map, const Locations &LocationsValue, const Selection &Members, std::int32_t iID,
                             VISGroupAssignment Assignment )
        {
            if ( Assignment == VISGroupAssignment::ReplaceAll && !Members.empty() )
            {
                Selection Ancestors;

                for ( const auto &Member : Members )
                {
                    const auto &Location = LocationsValue.at( Member );

                    if ( Location.Owner )
                        Ancestors.insert( *Location.Owner );

                    for ( auto Parent = Location.Parent; Parent; Parent = LocationsValue.at( *Parent ).Parent )
                        Ancestors.insert( *Parent );
                }

                std::map<MapMemberID, MapObjectHeader_t> Transferred;
                const auto World = Map.WorldHeader;
                Map.WorldHeader.iVISGroupID = 0;
                Map.WorldHeader.AdditionalVISGroups.clear();
                VisitObjects( Map.Objects, {}, [&]( MapMemberID Member, MapObjectHeader_t &Header, Kind, auto Parent, auto Owner )
                              {
                                  const MapObjectHeader_t *pFrom = nullptr;

                                  if ( Owner || Parent )
                                  {
                                      auto It = Transferred.find( Owner ? MapMemberID{ *Owner } : MapMemberID{ *Parent } );

                                      if ( It != Transferred.end() )
                                          pFrom = &It->second;
                                  }
                                  else
                                  {
                                      pFrom = &World;
                                  }

                                  if ( pFrom && !Members.contains( Member ) )
                                  {
                                      AddMembership( Header, pFrom->iVISGroupID );

                                      for ( auto iGroup : pFrom->AdditionalVISGroups )
                                          AddMembership( Header, iGroup );
                                  }

                                  if ( Ancestors.contains( Member ) && !Members.contains( Member ) )
                                  {
                                      Transferred.emplace( Member, Header );
                                      Header.iVISGroupID = 0;
                                      Header.AdditionalVISGroups.clear();
                                  }
                              } );
            }

            VisitObjects( Map.Objects, {}, [&]( MapMemberID Member, MapObjectHeader_t &Header, Kind, auto, auto )
                          {
                              if ( Members.contains( Member ) )
                              {
                                  if ( Assignment != VISGroupAssignment::KeepExisting )
                                      Header.AdditionalVISGroups.clear();
                                  else if ( Header.iVISGroupID && Header.iVISGroupID != iID &&
                                            std::ranges::find( Header.AdditionalVISGroups, Header.iVISGroupID ) == Header.AdditionalVISGroups.end() )
                                      Header.AdditionalVISGroups.push_back( Header.iVISGroupID );

                                  std::erase( Header.AdditionalVISGroups, iID );
                                  Header.iVISGroupID = iID;
                              }
                          } );
        }

        std::int32_t NextVISGroupID( const MapFile_t &Map )
        {
            std::set<std::int32_t> Used{ Map.WorldHeader.iVISGroupID };

            if ( Map.RMF )
                for ( const auto &Group : Map.RMF->VISGroupsValue )
                    Used.insert( Group.iID );

            VisitObjects( Map.Objects, {}, [&]( MapMemberID, const MapObjectHeader_t &Header, Kind, auto, auto )
                          {
                              Used.insert( Header.iVISGroupID );
                              Used.insert( Header.AdditionalVISGroups.begin(), Header.AdditionalVISGroups.end() );
                          } );

            std::int32_t iID = 1;

            while ( Used.contains( iID ) )
                ++iID;

            return iID;
        }

        void RedirectVISGroups( MapFile_t &Map, const std::set<std::int32_t> &Removed, std::int32_t iReplacement )
        {
            const auto fnRedirect = [&]( MapObjectHeader_t &Header )
            {
                if ( Removed.contains( Header.iVISGroupID ) )
                    Header.iVISGroupID = iReplacement;

                bool bReplaced = std::erase_if( Header.AdditionalVISGroups, [&]( auto ID )
                                                {
                                                    return Removed.contains( ID );
                                                } ) != 0;

                if ( bReplaced && iReplacement && iReplacement != Header.iVISGroupID &&
                     std::ranges::find( Header.AdditionalVISGroups, iReplacement ) == Header.AdditionalVISGroups.end() )
                    Header.AdditionalVISGroups.push_back( iReplacement );

                std::erase( Header.AdditionalVISGroups, Header.iVISGroupID );

                if ( !Header.iVISGroupID && !Header.AdditionalVISGroups.empty() )
                {
                    Header.iVISGroupID = Header.AdditionalVISGroups.back();
                    Header.AdditionalVISGroups.pop_back();
                }
            };

            fnRedirect( Map.WorldHeader );
            VisitObjects( Map.Objects, {}, [&]( MapMemberID, MapObjectHeader_t &Header, Kind, auto, auto )
                          {
                              fnRedirect( Header );
                          } );

            std::erase_if( Map.RMF->VISGroupsValue, [&]( const MapVISGroup_t &Group )
                           {
                               return Removed.contains( Group.iID );
                           } );
        }
    }

    MapFile_t MetadataWithLooseBrushes( const CDocument &Document )
    {
        auto Map = Document.Metadata();
        const auto LocationsValue = Inspect( Document );
        Selection Loose;

        for ( const auto &[ID, Location] : LocationsValue )
            if ( Location.KindValue == Kind::Brush && !Location.pHeader )
                Loose.insert( ID );

        Materialize( Map, Document, LocationsValue, Loose );

        return Map;
    }

    std::optional<ObjectID_t> ContainingGroup( const CDocument &Document, MapMemberID Member, GroupFocus Focus )
    {
        const auto LocationsValue = Inspect( Document );
        const auto *pLocation = LiveLocation( Document, LocationsValue, Member );

        if ( !pLocation )
            return {};

        return Focus == GroupFocus::WholeGroup ? Outermost( LocationsValue, pLocation->Parent ) : pLocation->Parent;
    }

    std::map<MapMemberID, std::vector<MapMemberID>> SelectionUnits( const CDocument &Document, std::span<const MapMemberID> Members, GroupFocus Focus )
    {
        const auto LocationsValue = Inspect( Document );
        const auto Units = OrdinaryUnits( Document, LocationsValue, Members, Focus );

        if ( !Units )
            return {};

        std::map<MapMemberID, std::vector<MapMemberID>> Result;
        const auto Leaves = CollectLeaves( Document, LocationsValue, []( const Location_t & )
                                           {
                                               return true;
                                           } );

        for ( const auto Member : Leaves )
        {
            const auto Root = SelectionRoot( LocationsValue, Member, Focus );

            if ( Units->contains( Root ) )
                Result[Root].push_back( Member );
        }

        return Result;
    }

    std::vector<MapMemberID> OrdinaryGroupMembers( const CDocument &Document, MapMemberID Member )
    {
        const auto LocationsValue = Inspect( Document );
        const auto *pLocation = LiveLocation( Document, LocationsValue, Member );

        if ( !pLocation )
            return {};

        const auto Group = Outermost( LocationsValue, pLocation->KindValue == Kind::Group
                                                          ? std::optional{ std::get<ObjectID_t>( Member ) }
                                                          : pLocation->Parent );

        if ( !Group )
            return { Member };

        return CollectLeaves( Document, LocationsValue, [&]( const Location_t &Candidate )
                              {
                                  return Inside( LocationsValue, Candidate.Parent, *Group );
                              } );
    }

    std::optional<EditResult> GetGroupMembers( CDocument &Document, DocumentVersion_t Version,
                                               std::span<const MapMemberID> SelectionValue, GroupFocus Focus )
    {
        if ( Document.Version() != Version )
            return {};

        const auto LocationsValue = Inspect( Document );
        const auto Units = OrdinaryUnits( Document, LocationsValue, SelectionValue, Focus );

        if ( !Units || Units->size() < 2 )
            return {};

        auto CommonParent = LocationsValue.at( *Units->begin() ).Parent;
        std::set<ObjectID_t> PreviousParents;

        for ( const auto ID : *Units )
        {
            const auto Parent = LocationsValue.at( ID ).Parent;

            if ( Parent )
                PreviousParents.insert( *Parent );

            while ( CommonParent && !Inside( LocationsValue, Parent, *CommonParent ) )
                CommonParent = LocationsValue.at( *CommonParent ).Parent;
        }

        if ( CommonParent && PreviousParents.size() == 1 && AlreadyGrouped( Document, LocationsValue, *Units, *CommonParent ) )
            return {};

        auto Map = Document.Metadata();
        Materialize( Map, Document, LocationsValue, *Units );
        MovedObjects Moved;
        Extract( Map.Objects, *Units, Moved );

        if ( Moved.size() != Units->size() )
            return {};

        auto pTarget = Destination( Map, CommonParent );

        if ( !pTarget )
            return {};

        MapGroup_t Group{ MapObjectHeader_t::ForNewGroup( Version.iRevision + 1 ), {} };

        for ( auto &[ID, Object] : Moved )
            Group.Objects.push_back( std::move( Object ) );

        pTarget->push_back( { std::move( Group ) } );
        PruneVacated( Map.Objects, PreviousParents );

        return SaveMetadata( Document, Version, std::move( Map ) );
    }

    std::optional<EditResult> UngroupMembers( CDocument &Document, DocumentVersion_t Version,
                                              std::span<const MapMemberID> SelectionValue, GroupFocus Focus )
    {
        if ( Document.Version() != Version )
            return {};

        const auto LocationsValue = Inspect( Document );
        const auto Units = OrdinaryUnits( Document, LocationsValue, SelectionValue, Focus );

        if ( !Units || Units->empty() )
            return {};

        if ( Focus == GroupFocus::WholeGroup )
        {
            Selection Groups;

            for ( const auto ID : *Units )
                if ( LocationsValue.at( ID ).KindValue == Kind::Group )
                    Groups.insert( ID );

            if ( Groups.empty() )
                return {};

            auto Map = Document.Metadata();
            Materialize( Map, Document, LocationsValue, Groups );
            Dissolve( Map.Objects, Groups );

            return SaveMetadata( Document, Version, std::move( Map ) );
        }

        Selection Moving;
        std::set<ObjectID_t> PreviousParents;

        for ( const auto ID : *Units )
            if ( const auto Parent = LocationsValue.at( ID ).Parent )
            {
                Moving.insert( ID );
                PreviousParents.insert( *Parent );
            }

        if ( Moving.empty() )
            return {};

        auto Map = Document.Metadata();
        Materialize( Map, Document, LocationsValue, Moving );
        MovedObjects Moved;
        Extract( Map.Objects, Moving, Moved );

        if ( Moved.size() != Moving.size() )
            return {};

        for ( auto &[ID, Object] : Moved )
        {
            const auto Parent = LocationsValue.at( *LocationsValue.at( ID ).Parent ).Parent;
            auto pTarget = Destination( Map, Parent );

            if ( !pTarget )
                return {};

            pTarget->push_back( std::move( Object ) );
        }

        PruneVacated( Map.Objects, PreviousParents );

        return SaveMetadata( Document, Version, std::move( Map ) );
    }

    std::optional<std::vector<VISGroupMembership_t>> VISGroupMemberships( const CDocument &Document,
                                                                          std::span<const MapMemberID> Members )
    {
        std::vector<VISGroupMembership_t> Memberships;
        Memberships.reserve( Members.size() );

        if ( Members.empty() )
            return Memberships;

        const auto LocationsValue = Inspect( Document );

        for ( const auto &Member : Members )
        {
            const auto *pLocation = LiveLocation( Document, LocationsValue, Member );

            if ( !pLocation )
                return {};

            Memberships.push_back( VisibilityOf( Document.Metadata(), LocationsValue, *pLocation ) );
        }

        return Memberships;
    }

    std::optional<VISGroupMembership_t> VISGroupMembership( const CDocument &Document, MapMemberID Member )
    {
        auto Memberships = VISGroupMemberships( Document, std::span( &Member, 1 ) );

        return Memberships ? std::optional{ std::move( Memberships->front() ) } : std::nullopt;
    }

    std::vector<MapMemberID> VISGroupMembers( const CDocument &Document, std::int32_t iID )
    {
        const auto &Map = Document.Metadata();

        if ( !FindVISGroup( Map, iID ) )
            return {};

        const auto LocationsValue = Inspect( Document );

        return CollectLeaves( Document, LocationsValue, [&]( const Location_t &Location )
                              {
                                  const auto Membership = VisibilityOf( Map, LocationsValue, Location );

                                  return Membership.iOwn == iID || std::ranges::find( Membership.Inherited, iID ) != Membership.Inherited.end();
                              } );
    }

    std::optional<MapVISGroup_t> MakeVISGroup( const MapFile_t &Map, std::string strName,
                                               std::array<std::uint8_t, 4> Color, bool bVisible )
    {
        if ( !ValidName( Map, strName ) || ( Map.RMF && Map.RMF->VISGroupsValue.size() >= MAX_MAP_OBJECTS ) )
            return {};

        return MapVISGroup_t{ std::move( strName ), Color, NextVISGroupID( Map ), bVisible, {} };
    }

    bool PrepareVISGroupChoice( MapFile_t &Map, const VISGroupChoice_t &Choice )
    {
        if ( !Choice.Created )
            return !Choice.ID || *Choice.ID == 0 || FindVISGroup( Map, *Choice.ID );

        const auto &Group = *Choice.Created;
        const auto Expected = MakeVISGroup( Map, Group.strName, Group.Color, Group.bVisible );

        if ( !Expected || Expected->iID != Group.iID || Choice.ID != Group.iID )
            return false;

        if ( !Map.RMF )
            Map.RMF.emplace();

        Map.RMF->VISGroupsValue.push_back( Group );

        return true;
    }

    std::optional<CreatedVISGroup_t> CreateVISGroup( CDocument &Document, DocumentVersion_t Version,
                                                     std::span<const MapMemberID> SelectionValue, std::string strName,
                                                     std::array<std::uint8_t, 4> Color, bool bVisible, VISGroupAssignment Assignment )
    {
        const auto &Original = Document.Metadata();
        auto Group = MakeVISGroup( Original, std::move( strName ), Color, bVisible );

        if ( Document.Version() != Version || !Group )
            return {};

        const auto LocationsValue = Inspect( Document );
        const auto Members = SelectedMembers( Document, LocationsValue, SelectionValue );

        if ( !Members )
            return {};

        const auto iID = Group->iID;
        auto Map = Assignment == VISGroupAssignment::ReplaceAll && Original.WorldHeader.iVISGroupID ? MetadataWithLooseBrushes( Document ) : Original;

        if ( !Map.RMF )
            Map.RMF.emplace();

        Map.RMF->VISGroupsValue.push_back( std::move( *Group ) );
        Materialize( Map, Document, LocationsValue, *Members );
        SetAssignments( Map, LocationsValue, *Members, iID, Assignment );
        auto ResultValue = SaveMetadata( Document, Version, std::move( Map ) );

        if ( !ResultValue )
            return {};

        return CreatedVISGroup_t{ iID, std::move( *ResultValue ) };
    }

    std::optional<EditResult> AssignVISGroup( CDocument &Document, DocumentVersion_t Version,
                                              std::span<const MapMemberID> SelectionValue, std::int32_t iID, VISGroupAssignment Assignment, bool bHideGroup )
    {
        if ( Document.Version() != Version )
            return {};

        const auto *pGroup = FindVISGroup( Document.Metadata(), iID );

        if ( iID && !pGroup )
            return {};

        const auto LocationsValue = Inspect( Document );
        auto Members = SelectedMembers( Document, LocationsValue, SelectionValue );

        if ( !Members )
            return {};

        std::erase_if( *Members, [&]( MapMemberID Member )
                       {
                           const auto &Location = LocationsValue.at( Member );

                           return OwnID( Location ) == iID && Assignment != VISGroupAssignment::ReplaceAll &&
                                  ( Assignment == VISGroupAssignment::KeepExisting || !Location.pHeader || Location.pHeader->AdditionalVISGroups.empty() );
                       } );

        const bool bVisibilityChanges = bHideGroup && pGroup && pGroup->bVisible;

        if ( Members->empty() && !bVisibilityChanges )
            return {};

        auto Map = Assignment == VISGroupAssignment::ReplaceAll && Document.Metadata().WorldHeader.iVISGroupID ? MetadataWithLooseBrushes( Document ) : Document.Metadata();

        if ( bHideGroup && iID )
            FindVISGroup( Map, iID )->bVisible = false;

        Materialize( Map, Document, LocationsValue, *Members );
        SetAssignments( Map, LocationsValue, *Members, iID, Assignment );

        return SaveMetadata( Document, Version, std::move( Map ) );
    }

    std::optional<EditResult> RenameVISGroup( CDocument &Document, DocumentVersion_t Version, std::int32_t iID, std::string strName )
    {
        if ( Document.Version() != Version || !ValidName( Document.Metadata(), strName, iID ) )
            return {};

        auto Map = Document.Metadata();
        auto pGroup = FindVISGroup( Map, iID );

        if ( !pGroup )
            return {};

        pGroup->strName = std::move( strName );

        return SaveMetadata( Document, Version, std::move( Map ) );
    }

    std::optional<EditResult> RecolorVISGroup( CDocument &Document, DocumentVersion_t Version, std::int32_t iID,
                                               std::array<std::uint8_t, 4> Color )
    {
        if ( Document.Version() != Version )
            return {};

        auto Map = Document.Metadata();
        auto pGroup = FindVISGroup( Map, iID );

        if ( !pGroup )
            return {};

        pGroup->Color = Color;

        return SaveMetadata( Document, Version, std::move( Map ) );
    }

    std::optional<EditResult> ApplyVISGroupVisibility( CDocument &Document, DocumentVersion_t Version,
                                                       std::span<const VISGroupVisibility_t> Visibility )
    {
        if ( Document.Version() != Version || Visibility.empty() )
            return {};

        auto Map = Document.Metadata();
        std::set<std::int32_t> Seen;

        for ( const auto [iID, bVisible] : Visibility )
        {
            auto pGroup = FindVISGroup( Map, iID );

            if ( !pGroup || !Seen.insert( iID ).second )
                return {};

            pGroup->bVisible = bVisible;
        }

        return SaveMetadata( Document, Version, std::move( Map ) );
    }

    std::optional<EditResult> MergeVISGroups( CDocument &Document, DocumentVersion_t Version,
                                              std::span<const std::int32_t> Sources, std::int32_t iDestinationID )
    {
        const auto &Original = Document.Metadata();

        if ( Document.Version() != Version || Sources.empty() || !FindVISGroup( Original, iDestinationID ) )
            return {};

        std::set<std::int32_t> Removed;

        for ( const auto iID : Sources )
            if ( iID == iDestinationID || !FindVISGroup( Original, iID ) || !Removed.insert( iID ).second )
                return {};

        auto Map = Original;
        RedirectVISGroups( Map, Removed, iDestinationID );

        return SaveMetadata( Document, Version, std::move( Map ) );
    }

    std::optional<EditResult> RemoveVISGroup( CDocument &Document, DocumentVersion_t Version, std::int32_t iID )
    {
        const auto &Original = Document.Metadata();

        if ( Document.Version() != Version || !FindVISGroup( Original, iID ) )
            return {};

        auto Map = Original;
        RedirectVISGroups( Map, { iID }, 0 );

        return SaveMetadata( Document, Version, std::move( Map ) );
    }

    std::optional<EditResult> PurgeEmptyVISGroups( CDocument &Document, DocumentVersion_t Version )
    {
        const auto &Original = Document.Metadata();

        if ( Document.Version() != Version || !Original.RMF )
            return {};

        const auto LocationsValue = Inspect( Document );
        std::set<std::int32_t> Used{ 0, Original.WorldHeader.iVISGroupID };

        for ( const auto &[ID, Location] : LocationsValue )
            if ( LiveLocation( Document, LocationsValue, ID ) )
            {
                Used.insert( OwnID( Location ) );

                if ( Location.pHeader )
                    Used.insert( Location.pHeader->AdditionalVISGroups.begin(), Location.pHeader->AdditionalVISGroups.end() );
            }

        std::set<std::int32_t> Removed;

        for ( const auto &Group : Original.RMF->VISGroupsValue )
            if ( !Used.contains( Group.iID ) )
                Removed.insert( Group.iID );

        if ( Removed.empty() )
            return {};

        auto Map = Original;
        RedirectVISGroups( Map, Removed, 0 );

        return SaveMetadata( Document, Version, std::move( Map ) );
    }
}
