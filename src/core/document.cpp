#include "document.h"
#include "entity_links.h"

#include <algorithm>
#include <atomic>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace claw
{

using std::map;
using std::optional;

namespace
{

// Peter: Ordinary metadata operations may prune empty groups or replace
// an owner. Check source identities before publishing those changes.
auto SourceOwners( const MapFile_t &Map )
{
    map<std::uint64_t, std::pair<optional<EntityId>, optional<ObjectID_t>>> Owners;
    const auto fnCollect = [&]( const auto &Records, optional<EntityId> Entity, optional<ObjectID_t> Group )
    {
        for ( const auto &Record : Records )
            Owners.emplace( Record.nIdentity, std::pair{ Entity, Group } );
    };
    const auto fnVisit = [&]( const auto &fnSelf, const std::vector<MapObject_t> &Objects ) -> void
    {
        for ( const auto &Object : Objects )
        {
            if ( const auto *pGroup = std::get_if<MapGroup_t>( &Object.Data ) )
            {
                fnCollect( pGroup->RetainedBrushes, {}, pGroup->ID );
                fnSelf( fnSelf, pGroup->Objects );
            }
            else if ( const auto *pEntity = std::get_if<MapEntity_t>( &Object.Data ) )
                fnCollect( pEntity->RetainedBrushes, pEntity->ID, {} );
        }
    };

    fnCollect( Map.RetainedBrushes, {}, {} );
    fnVisit( fnVisit, Map.Objects );

    return Owners;
}

std::uint64_t NextNumber( std::uint64_t nNumber )
{
    if ( nNumber == std::numeric_limits<std::uint64_t>::max() )
    {
        throw std::overflow_error( "The document identifier or revision limit was reached." );
    }

    return nNumber + 1;
}

std::uint64_t AllocateDocumentID()
{
    static std::atomic<std::uint64_t> LastID{};
    auto iPrevious = LastID.load( std::memory_order_relaxed );

    for ( ;; )
    {
        const auto iCandidate = NextNumber( iPrevious );

        if ( LastID.compare_exchange_weak( iPrevious, iCandidate, std::memory_order_relaxed ) )
        {
            return iCandidate;
        }
    }
}

map<std::size_t, std::size_t> MapSurvivingFaces( const std::vector<optional<std::size_t>> &Sources )
{
    map<std::size_t, std::size_t> ResultValue;
    std::set<std::size_t> Ambiguous;

    for ( std::size_t iLoopIndex = 0; iLoopIndex < Sources.size(); ++iLoopIndex )
        if ( Sources[iLoopIndex] && !ResultValue.emplace( *Sources[iLoopIndex], iLoopIndex ).second )
            Ambiguous.insert( *Sources[iLoopIndex] );

    for ( const auto iFace : Ambiguous )
        ResultValue.erase( iFace );

    return ResultValue;
}

}

MapObjectHeader_t MapObjectHeader_t::ForNewBrush( std::uint64_t nNumber )
{
    std::minstd_rand Sequence( static_cast<std::minstd_rand::result_type>( nNumber ^ ( nNumber >> 32 ) ) );
    const auto fnChannel = [&Sequence]
    {
        return static_cast<std::uint8_t>( 64 + Sequence() % 192 );
    };

    return { 0, { 0, fnChannel(), fnChannel() } };
}

MapObjectHeader_t MapObjectHeader_t::ForNewGroup( std::uint64_t nNumber )
{
    const auto Color = ForNewBrush( nNumber ).Color;

    return { 0, { Color[1], Color[2], 0 } };
}

MapSolid_t RemapSolidFaces( const MapSolid_t &SourceValue, std::size_t nOldFaceCount, const CBrush &Brush,
                            std::span<const optional<std::size_t>> SourceFaces, ObjectID_t ID )
{
    MapSolid_t ResultValue{ ID, SourceValue.Header, {} };
    ResultValue.nSourceIdentity = SourceValue.nSourceIdentity;
    ResultValue.pJMFAdjustment = SourceValue.pJMFAdjustment;
    ResultValue.RedundantPlanes = SourceValue.RedundantPlanes;

    if ( SourceValue.FaceFields.size() == nOldFaceCount )
    {
        ResultValue.FaceFields.reserve( SourceFaces.size() );

        for ( const auto IndexValue : SourceFaces )
            ResultValue.FaceFields.push_back( IndexValue ? SourceValue.FaceFields[*IndexValue] : MapFaceFields_t{} );
    }

    if ( SourceValue.SourcePlanePoints.size() == nOldFaceCount )
    {
        ResultValue.SourcePlanePoints.reserve( SourceFaces.size() );

        for ( std::size_t iLoopIndex = 0; iLoopIndex < SourceFaces.size(); ++iLoopIndex )
        {
            if ( const auto IndexValue = SourceFaces[iLoopIndex] )
            {
                ResultValue.SourcePlanePoints.push_back( SourceValue.SourcePlanePoints[*IndexValue] );
            }
            else
            {
                const auto &Winding = Brush.Faces()[iLoopIndex].Winding;
                const auto &Points = Brush.Vertices();
                ResultValue.SourcePlanePoints.push_back( { Points[Winding[0]], Points[Winding[2]], Points[Winding[1]] } );
            }
        }
    }

    return ResultValue;
}

CBrushEdit &CBrushEdit::operator=( const CBrushEdit &Other )
{
    if ( this != &Other )
    {
        *this = CBrushEdit( Other );
    }

    return *this;
}

void CBrushEdit::Add( CBrush Brush, optional<std::size_t> BatchGroup )
{
    m_Requests.push_back( { Action::Add, {}, std::move( Brush ), {}, BatchGroup } );
}

bool CBrushEdit::AddWorldSolid( MapSolid_t Solid, optional<std::size_t> BatchGroup )
{
    auto pBrush = std::get_if<CBrush>( &Solid.Geometry );

    if ( !pBrush || Solid.Header.iVISGroupID != 0 ||
         ( !Solid.FaceFields.empty() && Solid.FaceFields.size() != pBrush->Faces().size() ) )
        return false;

    auto Geometry = std::move( *pBrush );
    Solid.Geometry = ObjectID_t{};
    Solid.SourceBrushID.reset();
    auto pFields = std::make_shared<const MapSolid_t>( std::move( Solid ) );
    m_Requests.push_back( { Action::Add, {}, std::move( Geometry ), {}, BatchGroup, {}, std::move( pFields ) } );

    return true;
}

ObjectID_t CBrushEdit::AddFragment( ObjectID_t SourceValue, CBrush Brush, std::vector<optional<std::size_t>> SourceFaces )
{
    m_Requests.push_back( { Action::Add, SourceValue, std::move( Brush ), {}, {}, std::move( SourceFaces ) } );

    return { 0, m_Requests.size() };
}

void CBrushEdit::Duplicate( ObjectID_t SourceValue )
{
    m_Requests.push_back( { Action::Duplicate, SourceValue, {}, {} } );
}

void CBrushEdit::Remove( ObjectID_t ID )
{
    m_Requests.push_back( { Action::Remove, ID, {}, {} } );
}

void CBrushEdit::Replace( ObjectID_t ID, CBrush Brush, std::vector<optional<std::size_t>> SourceFaces,
                          std::shared_ptr<const MapSolid_t> pSolid )
{
    m_Requests.push_back( { Action::Replace, ID, std::move( Brush ), {}, {}, std::move( SourceFaces ), std::move( pSolid ) } );
}

void CBrushEdit::Translate( ObjectID_t ID, Vec3 vecDelta )
{
    m_Requests.push_back( { Action::Translate, ID, {}, vecDelta } );
}

void CBrushEdit::SetMetadata( MapFile_t Metadata )
{
    m_bSourceBrushEdit = false;
    m_pMetadata = std::make_shared<const MapFile_t>( std::move( Metadata ) );
}

void CBrushEdit::SetSourceBrushEdit( MapFile_t Metadata )
{
    SetMetadata( std::move( Metadata ) );
    m_bSourceBrushEdit = true;
}

void CBrushEdit::Cancel()
{
    m_Requests.clear();
    m_pMetadata.reset();
    m_Base = {};
}

CDocument::CDocument()
    : m_Version{ AllocateDocumentID(), 0 }, m_pGeometry( std::make_shared<GeometryState_t>() )
{
}

CDocument::CDocument( const CDocument &SourceValue, SnapshotTag_t )
    : m_Version( SourceValue.m_Version ), m_iCurrentStateID( SourceValue.m_iCurrentStateID ), m_SavedStateID( SourceValue.m_SavedStateID ),
      m_pGeometry( SourceValue.m_pGeometry ), m_pMetadata( SourceValue.m_pMetadata )
{
}

std::unique_ptr<const CDocument> CDocument::ReadSnapshot() const
{
    return std::unique_ptr<const CDocument>( new CDocument( *this, SnapshotTag_t{} ) );
}

const CBrush *CDocument::FindBrush( ObjectID_t ID ) const
{
    const auto Position = m_pGeometry->Brushes.find( ID );

    return Position == m_pGeometry->Brushes.end() ? nullptr : &Position->second;
}

std::map<ObjectID_t, std::string_view> CDocument::ReconstructedBrushes() const
{
    std::map<ObjectID_t, std::string_view> Records;

    if ( m_pMetadata )
    {
        for ( const auto &[ID, Solid] : m_pMetadata->Solids )
            if ( Solid.pRecord->pJMFAdjustment && FindBrush( ID ) )
                Records.emplace( ID, *Solid.pRecord->pJMFAdjustment );
    }

    return Records;
}

MapSolid_t CDocument::BrushRecord( ObjectID_t ID ) const
{
    if ( m_pMetadata )
    {
        const auto Found = m_pMetadata->Solids.find( ID );

        if ( Found != m_pMetadata->Solids.end() )
            return *Found->second.pRecord;
    }

    if ( const auto Item = m_pGeometry->LooseSolids.find( ID ); Item != m_pGeometry->LooseSolids.end() )
    {
        auto Record = *Item->second;
        Record.Geometry = ID;

        return Record;
    }

    return { ID, MapObjectHeader_t::ForNewBrush( ID.nNumber ), {} };
}

MapColor CDocument::BrushOutlineColor( ObjectID_t Brush ) const
{
    if ( m_pMetadata )
    {
        const auto Found = m_pMetadata->Solids.find( Brush );

        if ( Found != m_pMetadata->Solids.end() )
            return Found->second.Outline;
    }

    const auto Group = m_pGeometry->Groups.find( Brush );

    if ( Group != m_pGeometry->Groups.end() )
        return MapObjectHeader_t::ForNewGroup( Group->second.nNumber ).Color;

    const auto Solid = m_pGeometry->LooseSolids.find( Brush );

    return Solid == m_pGeometry->LooseSolids.end() ? MapObjectHeader_t::ForNewBrush( Brush.nNumber ).Color : Solid->second->Header.Color;
}

optional<ObjectID_t> CDocument::GroupOf( ObjectID_t Brush ) const
{
    const bool bAttached = m_pMetadata && m_pMetadata->Solids.contains( Brush );

    if ( bAttached && !m_pGeometry->Brushes.contains( Brush ) )
    {
        return {};
    }

    const auto &Groups = bAttached ? m_pMetadata->GroupsByBrush : m_pGeometry->Groups;
    const auto Member = Groups.find( Brush );

    return Member == Groups.end() ? std::nullopt : optional{ Member->second };
}

optional<ObjectID_t> CDocument::GroupOf( EntityId Entity ) const
{
    if ( !m_pMetadata || !FindEntity( Entity ) )
        return {};

    const auto Member = m_pMetadata->GroupsByEntity.find( Entity );

    return Member == m_pMetadata->GroupsByEntity.end() ? std::nullopt : optional{ Member->second };
}

const MapFile_t &CDocument::Metadata() const
{
    static const MapFile_t Empty;

    return m_pMetadata ? m_pMetadata->Map : Empty;
}

const map<EntityId, const MapEntity_t *> &CDocument::Entities() const
{
    static const map<EntityId, const MapEntity_t *> Empty;

    return m_pMetadata ? m_pMetadata->Entities : Empty;
}

const MapEntity_t *CDocument::FindEntity( EntityId ID ) const
{
    const auto Location = Entities().find( ID );

    if ( Location == Entities().end() )
    {
        return nullptr;
    }

    const auto *pEntity = Location->second;

    if ( pEntity->RetainedBrushes.empty() && !pEntity->Solids.empty() && std::ranges::none_of( pEntity->Solids, [this]( const MapSolid_t &Solid )
                                                                                               {
                                                                                                   return m_pGeometry->Brushes.contains( std::get<ObjectID_t>( Solid.Geometry ) );
                                                                                               } ) )
    {
        return nullptr;
    }

    return pEntity;
}

optional<EntityId> CDocument::OwnerOf( ObjectID_t Brush ) const
{
    if ( !m_pMetadata || !m_pGeometry->Brushes.contains( Brush ) )
    {
        return {};
    }

    const auto Owner = m_pMetadata->Owners.find( Brush );

    return Owner == m_pMetadata->Owners.end() ? std::nullopt : optional{ Owner->second };
}

void CDocument::SetHistoryLimit( std::size_t nSteps )
{
    m_nHistoryLimit = nSteps;

    while ( m_UndoSteps.size() > nSteps )
    {
        m_UndoSteps.pop_front();
    }

    while ( m_RedoSteps.size() > nSteps - m_UndoSteps.size() )
    {
        m_RedoSteps.pop_front();
    }
}

bool CDocument::IsModified() const
{
    return m_iCurrentStateID != m_SavedStateID;
}

bool CDocument::MarkSaved( DocumentVersion_t WrittenVersion )
{
    if ( WrittenVersion != m_Version )
    {
        return false;
    }

    m_SavedStateID = m_iCurrentStateID;

    return true;
}

optional<EditResult> CDocument::Commit( const CBrushEdit &Edit, optional<DocumentVersion_t> ContinueReplacements )
{
    return Commit( Edit, nullptr, ContinueReplacements );
}

optional<EditResult> CDocument::Commit( const CBrushEdit &Edit, MapFile_t *pMetadataCopy,
                                        optional<DocumentVersion_t> ContinueReplacements, bool bImport )
{
    m_strNameError.clear();

    if ( Edit.m_Base != m_Version || ( Edit.m_Requests.empty() && !Edit.m_pMetadata ) )
    {
        return {};
    }

    std::list<HistoryStep_t> PendingValue;
    auto &Step = PendingValue.emplace_back();
    Step.strLabel = Edit.m_strLabel;
    std::set<ObjectID_t> Targets;
    auto nLastNumber = m_nLastObjectNumber;
    using Action = CBrushEdit::Action;
    map<std::size_t, ObjectID_t> BatchGroups;
    map<ObjectID_t, ObjectID_t> DuplicatedGroups;
    map<ObjectID_t, ObjectID_t> FragmentIDs;
    auto fnNewGroupFor = [&]( auto &Groups, auto Key )
    {
        auto [Position, Inserted] = Groups.try_emplace( Key );

        if ( Inserted )
        {
            nLastNumber = NextNumber( nLastNumber );
            Position->second = { m_Version.iDocumentID, nLastNumber };
        }

        return Position->second;
    };

    for ( std::size_t iLoopIndex = 0; iLoopIndex < Edit.m_Requests.size(); ++iLoopIndex )
    {
        const auto &Request = Edit.m_Requests[iLoopIndex];
        auto ID = Request.ID;
        const CBrush *pBefore = nullptr;

        if ( Request.ActionValue != Action::Add )
        {
            pBefore = FindBrush( ID );

            if ( !pBefore )
            {
                return {};
            }
        }

        if ( Request.ActionValue == Action::Add || Request.ActionValue == Action::Duplicate )
        {
            nLastNumber = NextNumber( nLastNumber );
            ID = { m_Version.iDocumentID, nLastNumber };
        }

        if ( !Targets.insert( ID ).second )
        {
            return {};
        }

        optional<CBrush> After;

        switch ( Request.ActionValue )
        {
        case Action::Add:
        case Action::Replace:
            if ( Request.Brush->Vertices().empty() || Request.Brush->Faces().empty() )
            {
                return {};
            }

            After = Request.Brush;

            break;
        case Action::Duplicate:
            After = *pBefore;
            pBefore = nullptr;

            break;
        case Action::Remove:
            break;
        case Action::Translate:
            if ( Request.vecDelta == Vec3{} )
            {
                continue;
            }

            After = pBefore->Translated( Request.vecDelta );

            if ( !After )
            {
                return {};
            }

            break;
        }

        const auto &SourceFaces = Request.SourceFaces;
        const auto *pSourceBrush = pBefore;

        if ( Request.ActionValue == Action::Add && Request.ID != ObjectID_t{} )
        {
            pSourceBrush = FindBrush( Request.ID );

            if ( !pSourceBrush || SourceFaces.empty() )
                return {};

            FragmentIDs.emplace( ObjectID_t{ 0, iLoopIndex + 1 }, ID );
        }

        if ( !SourceFaces.empty() && ( !pSourceBrush || SourceFaces.size() != After->Faces().size() ||
                                       std::ranges::any_of( SourceFaces, [nCount = pSourceBrush->Faces().size()]( auto SourceValue )
                                                            {
                                                                return SourceValue && *SourceValue >= nCount;
                                                            } ) ) )
        {
            return {};
        }

        if ( pBefore && After && *pBefore == *After )
        {
            continue;
        }

        if ( !Step.bMaterialNamesChanged )
        {
            const auto fnName = []( const BrushFace_t &Face ) -> const std::string &
            {
                return Face.Texture.strName;
            };

            Step.bMaterialNamesChanged = !pBefore || !After ||
                                         !std::ranges::equal( pBefore->Faces(), After->Faces(), std::ranges::equal_to{}, fnName, fnName );
        }

        BrushChange_t Change{ ID, {}, {} };

        if ( !SourceFaces.empty() )
            Change.FaceRemap = { Request.ID, ID, MapSurvivingFaces( SourceFaces ) };

        if ( pBefore )
        {
            Change.BeforeBounds = pBefore->Bounds();
        }

        if ( After )
        {
            Change.AfterBounds = After->Bounds();
            const bool bAttached = m_pMetadata && m_pMetadata->Solids.contains( Request.ID );
            auto pRecord = Request.pSolid;

            if ( Request.ActionValue == Action::Duplicate )
            {
                auto Copy = BrushRecord( Request.ID );
                Copy.Header.iVISGroupID = 0;
                Copy.Header.AdditionalVISGroups.clear();
                pRecord = std::make_shared<const MapSolid_t>( std::move( Copy ) );
            }
            else if ( !bAttached && !pRecord )
            {
                const auto Original = m_pGeometry->LooseSolids.find( Request.ID );

                if ( Original != m_pGeometry->LooseSolids.end() )
                {
                    pRecord = Original->second;

                    if ( !SourceFaces.empty() )
                        pRecord = std::make_shared<const MapSolid_t>( RemapSolidFaces( *pRecord, pSourceBrush->Faces().size(),
                                                                                       *After, SourceFaces, ID ) );
                }
            }

            if ( pRecord )
                Step.AlternateSolids.emplace( ID, std::move( pRecord ) );

            Step.AlternateBrushes.emplace( ID, std::move( *After ) );
            auto Group = !bAttached || Request.ActionValue == Action::Duplicate ? GroupOf( Request.ID ) : std::nullopt;

            if ( Request.BatchGroup )
            {
                Group = fnNewGroupFor( BatchGroups, *Request.BatchGroup );
            }
            else if ( Request.ActionValue == Action::Duplicate && Group )
            {
                Group = fnNewGroupFor( DuplicatedGroups, *Group );
            }

            if ( Group )
            {
                Step.AlternateGroups.emplace( ID, *Group );
            }
        }

        Step.Changes.push_back( Change );
    }

    std::vector<EntityId> AddedEntities;
    auto iLastEntity = m_nLastEntityNumber;

    if ( Edit.m_pMetadata && *Edit.m_pMetadata != Metadata() && !PrepareMetadata( *Edit.m_pMetadata, Step, nLastNumber, iLastEntity, AddedEntities, FragmentIDs ) )
    {
        return {};
    }

    // Peter: I preserve imported values for diagnostics and repair. New
    // entities and changed links must be checked before publishing history.
    if ( !bImport && Step.AlternateMetadata && *Step.AlternateMetadata )
    {
        const auto &Next = **Step.AlternateMetadata;

        if ( Metadata().pSource && ( Next.Map.pSource != Metadata().pSource ||
                                     ( !Edit.m_bSourceBrushEdit && SourceOwners( Metadata() ) != SourceOwners( Next.Map ) ) ) )
        {
            m_strNameError = "This operation would lose a retained source brush or change its owner. Inspect it in Check for Problems.";

            return {};
        }

        for ( const auto &[ID, pEntity] : Next.Entities )
        {
            const auto *pPrevious = FindEntity( ID );

            if ( pPrevious && pPrevious->strClassName == pEntity->strClassName && pPrevious->Properties == pEntity->Properties )
                continue;

            m_strNameError = ChangedNameError( *pEntity, pPrevious, m_fnLinkSchema, m_fnManagerKey );

            if ( !m_strNameError.empty() )
                return {};
        }

        if ( Next.Map.RMF )
        {
            const auto &Paths = Next.Map.RMF->Paths;
            const auto &Previous = Metadata().RMF;

            for ( std::size_t iPath = 0; iPath < Paths.size(); ++iPath )
            {
                const auto *pOld = Previous && iPath < Previous->Paths.size() ? &Previous->Paths[iPath] : nullptr;

                if ( pOld && *pOld == Paths[iPath] )
                    continue;

                m_strNameError = PathNameError( Paths[iPath], pOld, m_fnLinkSchema );

                if ( !m_strNameError.empty() )
                    return {};
            }
        }

        if ( Next.Map.WorldProperties != Metadata().WorldProperties )
        {
            MapEntity_t World;
            World.strClassName = "worldspawn";
            World.Properties = Next.Map.WorldProperties;
            MapEntity_t Previous;
            Previous.strClassName = World.strClassName;
            Previous.Properties = Metadata().WorldProperties;
            m_strNameError = ChangedNameError( World, &Previous, m_fnLinkSchema );

            if ( !m_strNameError.empty() )
                return {};
        }
    }

    if ( Step.Changes.empty() && !Step.AlternateMetadata )
    {
        return {};
    }

    MapFile_t Attached;

    if ( pMetadataCopy )
    {
        const auto &pPrepared = Step.AlternateMetadata ? *Step.AlternateMetadata : m_pMetadata;

        if ( pPrepared )
        {
            Attached = pPrepared->Map;
        }
    }

    HistoryStep_t *pPrevious = nullptr;
    map<ObjectID_t, BrushChange_t *> PreviousChanges;

    if ( ContinueReplacements == m_Version && m_iCurrentStateID == m_Version.iRevision && IsModified() && CanUndo() )
    {
        const auto fnReplacementsOnly = []( const HistoryStep_t &Item )
        {
            return !Item.Changes.empty() && std::ranges::all_of( Item.Changes, []( const BrushChange_t &Change )
                                                                 {
                                                                     return Change.BeforeBounds && Change.AfterBounds && Change.FaceRemap.From == Change.FaceRemap.To;
                                                                 } );
        };

        if ( fnReplacementsOnly( Step ) && fnReplacementsOnly( m_UndoSteps.back() ) )
        {
            pPrevious = &m_UndoSteps.back();
            pPrevious->Changes.reserve( pPrevious->Changes.size() + Step.Changes.size() );

            for ( auto &Change : pPrevious->Changes )
                PreviousChanges.emplace( Change.ID, &Change );
        }
    }

    Step.iAlternateStateID = NextNumber( m_Version.iRevision );

    auto ResultValue = ExchangeStep( Step, true );
    ResultValue.AddedEntities = std::move( AddedEntities );

    if ( pPrevious )
    {
        for ( auto &Change : Step.Changes )
        {
            const auto Found = PreviousChanges.find( Change.ID );

            if ( Found == PreviousChanges.end() )
            {
                pPrevious->Changes.push_back( std::move( Change ) );

                continue;
            }

            auto pPrior = Found->second;
            pPrior->AfterBounds = Change.AfterBounds;

            if ( pPrior->FaceRemap.From == ObjectID_t{} )
            {
                pPrior->FaceRemap = std::move( Change.FaceRemap );
            }
            else if ( Change.FaceRemap.From != ObjectID_t{} )
            {
                auto &IndicesValue = pPrior->FaceRemap.IndicesValue;

                for ( auto It = IndicesValue.begin(); It != IndicesValue.end(); )
                {
                    if ( const auto Next = Change.FaceRemap.IndicesValue.find( It->second ); Next != Change.FaceRemap.IndicesValue.end() )
                    {
                        It->second = Next->second;
                        ++It;
                    }
                    else
                    {
                        It = IndicesValue.erase( It );
                    }
                }
            }
        }

        pPrevious->AlternateBrushes.merge( Step.AlternateBrushes );
        pPrevious->AlternateGroups.merge( Step.AlternateGroups );
        std::erase_if( Step.AlternateSolids, [&]( const auto &Entry )
                       {
                           return PreviousChanges.contains( Entry.first );
                       } );

        pPrevious->AlternateSolids.merge( Step.AlternateSolids );

        if ( !pPrevious->AlternateMetadata )
            pPrevious->AlternateMetadata = std::move( Step.AlternateMetadata );

        if ( pPrevious->AlternateMetadata )
        {
            const auto &pOriginal = *pPrevious->AlternateMetadata;

            if ( pOriginal == m_pMetadata || ( pOriginal && pOriginal->Map == Metadata() ) )
                pPrevious->AlternateMetadata.reset();
        }

        pPrevious->bMaterialNamesChanged |= Step.bMaterialNamesChanged;
        std::erase_if( pPrevious->Changes, [&]( const BrushChange_t &Change )
                       {
                           if ( pPrevious->AlternateBrushes.at( Change.ID ) != m_pGeometry->Brushes.at( Change.ID ) )
                               return false;

                           pPrevious->AlternateBrushes.erase( Change.ID );
                           pPrevious->AlternateGroups.erase( Change.ID );
                           pPrevious->AlternateSolids.erase( Change.ID );

                           return true;
                       } );

        if ( pPrevious->Changes.empty() && !pPrevious->AlternateMetadata )
        {
            m_iCurrentStateID = pPrevious->iAlternateStateID;
            m_UndoSteps.pop_back();
        }
    }
    else
    {
        m_UndoSteps.splice( m_UndoSteps.end(), PendingValue );
    }

    m_RedoSteps.clear();

    if ( m_UndoSteps.size() > m_nHistoryLimit )
    {
        m_UndoSteps.pop_front();
    }

    m_nLastObjectNumber = nLastNumber;
    m_nLastEntityNumber = iLastEntity;

    if ( pMetadataCopy )
    {
        static_assert( std::is_nothrow_move_assignable_v<MapFile_t> );
        *pMetadataCopy = std::move( Attached );
    }

    return ResultValue;
}

std::shared_ptr<const EntityTransformKeys_t> CDocument::ClassTransformKeys( std::string_view strClass ) const
{
    if ( m_TransformKeys.empty() )
        return {};

    const auto Found = m_TransformKeys.find( FoldedEntityName( strClass ) );

    return Found != m_TransformKeys.end() ? Found->second : nullptr;
}

void CDocument::SetTransformKeys( TransformKeys Keys )
{
    m_TransformKeys = std::move( Keys );
    RefreshTransformKeys();
}

void CDocument::RefreshTransformKeys()
{
    if ( !m_pMetadata || ( !m_pMetadata->bCustomKeys && m_TransformKeys.empty() ) )
        return;

    // Peter: Rebind an older history entry or a new game profile without
    // touching the properties, revision, or a concurrent read snapshot.
    for ( const auto &[ID, pEntity] : m_pMetadata->Entities )
    {
        if ( pEntity->pTransformKeys == ClassTransformKeys( pEntity->strClassName ) )
            continue;

        HistoryStep_t Step;
        std::vector<EntityId> Added;
        auto iObject = m_nLastObjectNumber;
        auto iEntity = m_nLastEntityNumber;

        if ( PrepareMetadata( Metadata(), Step, iObject, iEntity, Added, {} ) )
            m_pMetadata = std::move( *Step.AlternateMetadata );

        return;
    }
}

bool CDocument::PrepareMetadata( const MapFile_t &SourceValue, HistoryStep_t &Step, std::uint64_t &iLastObject,
                                 std::uint64_t &iLastEntity, std::vector<EntityId> &AddedEntities,
                                 const map<ObjectID_t, ObjectID_t> &FragmentIDs ) const
{
    if ( SourceValue.WorldProperties.size() > MAX_RECORD_PROPERTIES || SourceValue.RetainedBrushes.size() > MAX_MAP_OBJECTS )
    {
        return false;
    }

    auto pPrepared = std::make_shared<Metadata_t>();
    pPrepared->Map = SourceValue;
    std::size_t nObjectCount = SourceValue.RetainedBrushes.size();
    std::size_t nPropertyCount = SourceValue.WorldProperties.size();
    const auto fnKnownGroup = [this]( ObjectID_t ID )
    {
        if ( m_pMetadata && m_pMetadata->GroupColors.contains( ID ) )
        {
            return true;
        }

        return std::ranges::any_of( m_pGeometry->Groups, [this, ID]( const auto &Member )
                                    {
                                        return Member.second == ID && ( !m_pMetadata || !m_pMetadata->Solids.contains( Member.first ) );
                                    } );
    };

    const auto fnAttachSolid = [&]( MapSolid_t &Solid, optional<ObjectID_t> Group, optional<EntityId> Owner )
    {
        if ( ++nObjectCount > MAX_MAP_OBJECTS )
        {
            return false;
        }

        ObjectID_t ID{};

        if ( auto pBrush = std::get_if<CBrush>( &Solid.Geometry ) )
        {
            if ( pBrush->Vertices().empty() || pBrush->Faces().empty() || ( !Solid.FaceFields.empty() && Solid.FaceFields.size() != pBrush->Faces().size() ) )
            {
                return false;
            }

            iLastObject = NextNumber( iLastObject );
            ID = { m_Version.iDocumentID, iLastObject };
            const auto Bounds = pBrush->Bounds();
            Step.AlternateBrushes.emplace( ID, std::move( *pBrush ) );
            Step.Changes.push_back( { ID, {}, Bounds } );
            Step.bMaterialNamesChanged = true;
            Solid.Geometry.emplace<ObjectID_t>( ID );
        }
        else
        {
            auto &Member = std::get<ObjectID_t>( Solid.Geometry );

            if ( const auto Fragment = FragmentIDs.find( Member ); Fragment != FragmentIDs.end() )
                Member = Fragment->second;

            ID = Member;

            if ( ID.iDocumentID != m_Version.iDocumentID || ID.nNumber == 0 || ( !m_pGeometry->Brushes.contains( ID ) && !Step.AlternateBrushes.contains( ID ) && ( !m_pMetadata || !m_pMetadata->Solids.contains( ID ) ) ) )
            {
                return false;
            }
        }

        const auto Color = Group ? pPrepared->GroupColors.at( *Group ) : Solid.Header.Color;

        if ( !pPrepared->Solids.emplace( ID, Metadata_t::Solid_t{ &Solid, Color } ).second )
        {
            return false;
        }

        if ( Owner )
        {
            pPrepared->Owners.emplace( ID, *Owner );
        }

        if ( Group )
        {
            pPrepared->GroupsByBrush.emplace( ID, *Group );
        }

        return true;
    };

    const auto fnAttachTree = [&]( const auto &fnSelf, std::vector<MapObject_t> &Objects, optional<ObjectID_t> Group,
                                   std::size_t iDepth ) -> bool
    {
        for ( auto &Object : Objects )
        {
            if ( auto pSolid = std::get_if<MapSolid_t>( &Object.Data ) )
            {
                if ( !fnAttachSolid( *pSolid, Group, std::nullopt ) )
                {
                    return false;
                }

                continue;
            }

            if ( ++nObjectCount > MAX_MAP_OBJECTS )
            {
                return false;
            }

            if ( auto pEntity = std::get_if<MapEntity_t>( &Object.Data ) )
            {
                const auto nEntityProperties = pEntity->Properties.size() + ( pEntity->strEditorComments.empty() ? 0 : 1 );

                const bool bPartial = SourceValue.pSource && !SourceValue.pSource->strFailure.empty();

                if ( ( !bPartial && ( pEntity->strClassName.empty() || pEntity->strClassName == "worldspawn" ) ) ||
                     ( pEntity->RMFOrigin && !IsFinite( *pEntity->RMFOrigin ) ) ||
                     pEntity->RetainedBrushes.size() > MAX_MAP_OBJECTS - nObjectCount ||
                     nEntityProperties > MAX_RECORD_PROPERTIES || nEntityProperties > MAX_MAP_PROPERTIES - nPropertyCount )
                {
                    return false;
                }

                nPropertyCount += nEntityProperties;
                nObjectCount += pEntity->RetainedBrushes.size();

                if ( pEntity->ID == EntityId{} )
                {
                    iLastEntity = NextNumber( iLastEntity );
                    pEntity->ID = { m_Version.iDocumentID, iLastEntity };
                    AddedEntities.push_back( pEntity->ID );
                }
                else if ( !m_pMetadata || !m_pMetadata->Entities.contains( pEntity->ID ) )
                {
                    return false;
                }

                pEntity->pTransformKeys = ClassTransformKeys( pEntity->strClassName );
                pPrepared->bCustomKeys |= bool( pEntity->pTransformKeys );

                if ( !pPrepared->Entities.emplace( pEntity->ID, pEntity ).second )
                {
                    return false;
                }

                if ( Group )
                    pPrepared->GroupsByEntity.emplace( pEntity->ID, *Group );

                for ( auto &Solid : pEntity->Solids )
                {
                    if ( !fnAttachSolid( Solid, Group, pEntity->ID ) )
                    {
                        return false;
                    }
                }
            }
            else
            {
                auto &Subgroup = std::get<MapGroup_t>( Object.Data );

                if ( Subgroup.RetainedBrushes.size() > MAX_MAP_OBJECTS - nObjectCount )
                    return false;

                nObjectCount += Subgroup.RetainedBrushes.size();

                if ( iDepth == MAX_MAP_GROUP_DEPTH )
                {
                    return false;
                }

                if ( Subgroup.ID == ObjectID_t{} )
                {
                    iLastObject = NextNumber( iLastObject );
                    Subgroup.ID = { m_Version.iDocumentID, iLastObject };
                }
                else if ( !fnKnownGroup( Subgroup.ID ) )
                {
                    return false;
                }

                const auto Color = Group ? pPrepared->GroupColors.at( *Group ) : Subgroup.Header.Color;

                if ( !pPrepared->GroupColors.emplace( Subgroup.ID, Color ).second || !fnSelf( fnSelf, Subgroup.Objects, Subgroup.ID, iDepth + 1 ) )
                {
                    return false;
                }
            }
        }

        return true;
    };

    if ( !fnAttachTree( fnAttachTree, pPrepared->Map.Objects, std::nullopt, 0 ) )
    {
        return false;
    }

    Step.AlternateMetadata = std::move( pPrepared );

    return true;
}

EditResult CDocument::ExchangeStep( HistoryStep_t &Step, bool bForward )
{
    EditResult ResultValue{ { m_Version.iDocumentID, NextNumber( m_Version.iRevision ) }, Step.Changes, Step.AlternateMetadata.has_value(), {}, Step.bMaterialNamesChanged };

    if ( !bForward )
    {
        for ( auto &Change : ResultValue.Changes )
        {
            Change.BeforeBounds.swap( Change.AfterBounds );
            auto &Remap = Change.FaceRemap;

            if ( Remap.From != ObjectID_t{} )
            {
                map<std::size_t, std::size_t> Inverse;

                for ( const auto &[iFrom, iTo] : Remap.IndicesValue )
                    Inverse.emplace( iTo, iFrom );

                Remap.IndicesValue = std::move( Inverse );
                std::swap( Remap.From, Remap.To );
            }
        }
    }

    if ( !Step.Changes.empty() )
    {
        if ( m_pGeometry.use_count() != 1 )
            m_pGeometry = std::make_shared<GeometryState_t>( *m_pGeometry );

        map<ObjectID_t, CBrush> Displaced;
        map<ObjectID_t, ObjectID_t> DisplacedGroups;
        map<ObjectID_t, std::shared_ptr<const MapSolid_t>> DisplacedSolids;

        for ( const auto &Change : Step.Changes )
        {
            auto Node = m_pGeometry->Brushes.extract( Change.ID );

            if ( !Node.empty() )
            {
                Displaced.insert( std::move( Node ) );
            }

            auto Membership = m_pGeometry->Groups.extract( Change.ID );

            if ( !Membership.empty() )
            {
                DisplacedGroups.insert( std::move( Membership ) );
            }

            auto Solid = m_pGeometry->LooseSolids.extract( Change.ID );

            if ( !Solid.empty() )
                DisplacedSolids.insert( std::move( Solid ) );
        }

        m_pGeometry->Brushes.merge( Step.AlternateBrushes );
        Step.AlternateBrushes.swap( Displaced );
        m_pGeometry->Groups.merge( Step.AlternateGroups );
        Step.AlternateGroups.swap( DisplacedGroups );
        m_pGeometry->LooseSolids.merge( Step.AlternateSolids );
        Step.AlternateSolids.swap( DisplacedSolids );
    }

    if ( Step.AlternateMetadata )
    {
        m_pMetadata.swap( *Step.AlternateMetadata );
        RefreshTransformKeys();
    }

    std::swap( Step.iAlternateStateID, m_iCurrentStateID );
    m_Version = ResultValue.Version;

    return ResultValue;
}

optional<EditResult> CDocument::Undo()
{
    if ( !CanUndo() )
    {
        return {};
    }

    auto ResultValue = ExchangeStep( m_UndoSteps.back(), false );
    m_RedoSteps.splice( m_RedoSteps.end(), m_UndoSteps, std::prev( m_UndoSteps.end() ) );

    return ResultValue;
}

optional<EditResult> CDocument::Redo()
{
    if ( !CanRedo() )
    {
        return {};
    }

    auto ResultValue = ExchangeStep( m_RedoSteps.back(), true );
    m_UndoSteps.splice( m_UndoSteps.end(), m_RedoSteps, std::prev( m_RedoSteps.end() ) );

    return ResultValue;
}

}
