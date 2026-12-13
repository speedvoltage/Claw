#include "brush_geometry_edit.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <map>
#include <set>
#include <utility>

namespace pble
{
    namespace
    {
        using Pending = std::map<ObjectID_t, std::vector<BrushFragment_t> *>;
        using GroupMembers = std::map<ObjectID_t, std::vector<MapObject_t>>;

        bool ValidFragment( const BrushFragment_t &Part, std::size_t nSourceFaceCount )
        {
            const auto &Brush = Part.Brush;

            return Brush.Vertices().size() >= 4 && Brush.Faces().size() >= 4 &&
                   std::isfinite( Brush.Volume() ) && Brush.Volume() > 0 &&
                   Part.SourceFaces.size() == Brush.Faces().size() &&
                   std::ranges::all_of( Part.SourceFaces, [nSourceFaceCount]( const auto Face )
                                        {
                                            return !Face || *Face < nSourceFaceCount;
                                        } );
        }

        void AppendToKnownGroups( std::vector<MapObject_t> &Objects, GroupMembers &Members )
        {
            for ( auto &Object : Objects )
            {
                auto *pGroup = std::get_if<MapGroup_t>( &Object.Data );

                if ( !pGroup || Members.empty() )
                    continue;

                AppendToKnownGroups( pGroup->Objects, Members );
                const auto Found = Members.find( pGroup->ID );

                if ( Found != Members.end() )
                {
                    std::ranges::move( Found->second, std::back_inserter( pGroup->Objects ) );
                    Members.erase( Found );
                }
            }
        }

        struct GeometryEdit_t
        {
            const CDocument &Document;
            CBrushEdit &Edit;
            Pending PendingValue;
            std::set<ObjectID_t> Attached;
            GeometryEditBaseline_t *pBaseline;

            void Replace( ObjectID_t ID, BrushFragment_t &Part )
            {
                std::shared_ptr<const MapSolid_t> pFields;

                if ( pBaseline )
                {
                    auto &SourceValue = pBaseline->Sources.at( ID );

                    if ( !Attached.contains( ID ) )
                    {
                        if ( !SourceValue.OriginalRecord )
                            SourceValue.OriginalRecord = Document.BrushRecord( ID );

                        pFields = std::make_shared<const MapSolid_t>( RemapSolidFaces( *SourceValue.OriginalRecord, SourceValue.Brush.Faces().size(),
                                                                                       Part.Brush, Part.SourceFaces, ID ) );
                    }

                    const auto &Previous = SourceValue.CurrentFaceSources;

                    if ( !Previous.empty() )
                    {
                        for ( auto &IndexValue : Part.SourceFaces )
                        {
                            if ( !IndexValue )
                                continue;

                            const auto Match = std::ranges::find( Previous, IndexValue );

                            if ( Match == Previous.end() || std::find( std::next( Match ), Previous.end(), IndexValue ) != Previous.end() )
                                IndexValue.reset();
                            else
                                IndexValue = std::size_t( Match - Previous.begin() );
                        }
                    }
                }

                Edit.Replace( ID, std::move( Part.Brush ), std::move( Part.SourceFaces ), std::move( pFields ) );
            }

            bool ReplaceSolid( MapSolid_t &Solid, const auto &fnAppend )
            {
                const auto ID = std::get<ObjectID_t>( Solid.Geometry );
                Attached.insert( ID );
                const auto Found = PendingValue.find( ID );

                if ( Found == PendingValue.end() )
                {
                    fnAppend( std::move( Solid ) );

                    return false;
                }

                auto &Parts = *Found->second;

                if ( Parts.empty() )
                {
                    Edit.Remove( ID );
                }
                else
                {
                    const auto nFaceCount = pBaseline ? pBaseline->Sources.at( ID ).Brush.Faces().size() : Document.FindBrush( ID )->Faces().size();
                    auto &First = Parts.front();
                    auto FirstRecord = RemapSolidFaces( Solid, nFaceCount, First.Brush, First.SourceFaces, ID );
                    Replace( ID, First );
                    fnAppend( std::move( FirstRecord ) );

                    for ( std::size_t iLoopIndex = 1; iLoopIndex < Parts.size(); ++iLoopIndex )
                    {
                        auto &Part = Parts[iLoopIndex];
                        auto Record = RemapSolidFaces( Solid, nFaceCount, Part.Brush, Part.SourceFaces, ID );
                        Record.Geometry = Edit.AddFragment( ID, std::move( Part.Brush ), std::move( Part.SourceFaces ) );
                        fnAppend( std::move( Record ) );
                    }
                }

                PendingValue.erase( Found );

                return true;
            }

            void ReplaceObjects( std::vector<MapObject_t> &Objects )
            {
                std::vector<MapObject_t> ResultValue;
                ResultValue.reserve( Objects.size() );

                for ( auto &Object : Objects )
                {
                    if ( auto *pSolid = std::get_if<MapSolid_t>( &Object.Data ) )
                    {
                        ReplaceSolid( *pSolid, [&]( MapSolid_t Part )
                                      {
                                          ResultValue.push_back( { std::move( Part ) } );
                                      } );

                        continue;
                    }

                    if ( auto *pEntity = std::get_if<MapEntity_t>( &Object.Data ) )
                    {
                        std::vector<MapSolid_t> Solids;
                        Solids.reserve( pEntity->Solids.size() );
                        bool bEdited = false;

                        for ( auto &Solid : pEntity->Solids )
                            bEdited |= ReplaceSolid( Solid, [&]( MapSolid_t Part )
                                                     {
                                                         Solids.push_back( std::move( Part ) );
                                                     } );

                        if ( bEdited && pEntity->RetainedBrushes.empty() && std::ranges::none_of( Solids, [&]( const MapSolid_t &Solid )
                                                                                                  {
                                                                                                      const auto *pID = std::get_if<ObjectID_t>( &Solid.Geometry );

                                                                                                      return !pID || Document.FindBrush( *pID );
                                                                                                  } ) )
                            continue;

                        pEntity->Solids = std::move( Solids );
                    }
                    else
                    {
                        ReplaceObjects( std::get<MapGroup_t>( Object.Data ).Objects );
                    }

                    ResultValue.push_back( std::move( Object ) );
                }

                Objects = std::move( ResultValue );
            }

            void ReplaceLegacyGroups( std::vector<MapObject_t> &Objects )
            {
                GroupMembers Groups;

                for ( const auto &[ID, pParts] : PendingValue )
                    if ( pParts->size() > 1 )
                        if ( const auto Group = Document.GroupOf( ID ) )
                            Groups.try_emplace( *Group );

                if ( Groups.empty() )
                    return;

                for ( const auto &[ID, Brush] : Document.Brushes() )
                {
                    if ( Attached.contains( ID ) )
                        continue;

                    const auto Group = Document.GroupOf( ID );
                    const auto Entry = Group ? Groups.find( *Group ) : Groups.end();

                    if ( Entry == Groups.end() )
                        continue;

                    auto Member = Document.BrushRecord( ID );
                    ReplaceSolid( Member, [&]( MapSolid_t Part )
                                  {
                                      Entry->second.push_back( { std::move( Part ) } );
                                  } );
                }

                AppendToKnownGroups( Objects, Groups );

                for ( auto &[ID, Members] : Groups )
                    Objects.emplace_back( MapGroup_t{ MapObjectHeader_t::ForNewGroup( ID.nNumber ), std::move( Members ), ID } );
            }

            void ReplaceLooseBrushes()
            {
                for ( const auto &[ID, pParts] : PendingValue )
                {
                    if ( pParts->empty() )
                    {
                        Edit.Remove( ID );
                    }
                    else
                    {
                        auto &First = pParts->front();
                        Replace( ID, First );

                        for ( std::size_t iLoopIndex = 1; iLoopIndex < pParts->size(); ++iLoopIndex )
                        {
                            auto &Part = ( *pParts )[iLoopIndex];
                            Edit.AddFragment( ID, std::move( Part.Brush ), std::move( Part.SourceFaces ) );
                        }
                    }
                }
            }
        };
    }

    std::optional<EditResult> ReplaceBrushGeometry( CDocument &Document, std::vector<BrushGeometryReplacement_t> Replacements,
                                                    GeometryEditBaseline_t *pBaseline )
    {
        if ( Replacements.empty() || Replacements.size() > MAX_MAP_OBJECTS || ( pBaseline && pBaseline->Version != Document.Version() ) )
            return {};

        auto Edit = Document.BeginEdit();
        GeometryEdit_t Staged{ Document, Edit, {}, {}, pBaseline };
        std::map<ObjectID_t, std::vector<std::optional<std::size_t>>> NextFaces;
        std::size_t nOutputCount{};
        std::size_t iAdded{};
        std::size_t iRemoved{};

        for ( auto &[ID, Parts] : Replacements )
        {
            const auto *pSource = Document.FindBrush( ID );

            if ( pBaseline )
            {
                if ( !pSource || !pBaseline->Sources.contains( ID ) || Parts.size() != 1 )
                    return {};

                pSource = &pBaseline->Sources.at( ID ).Brush;
                NextFaces.emplace( ID, Parts.front().SourceFaces );
            }

            if ( !pSource || !Staged.PendingValue.emplace( ID, &Parts ).second ||
                 Parts.size() > MAX_MAP_OBJECTS - nOutputCount ||
                 !std::ranges::all_of( Parts, [pSource]( const BrushFragment_t &Part )
                                       {
                                           return ValidFragment( Part, pSource->Faces().size() );
                                       } ) )
                return {};

            nOutputCount += Parts.size();

            if ( Parts.empty() )
                ++iRemoved;
            else
                iAdded += Parts.size() - 1;
        }

        const auto iSurvivors = Document.Brushes().size() - iRemoved;

        if ( iSurvivors > MAX_MAP_OBJECTS || iAdded > MAX_MAP_OBJECTS - iSurvivors )
            return {};

        if ( !pBaseline )
        {
            std::erase_if( Staged.PendingValue, [&]( const auto &Replacement )
                           {
                               const auto &[ID, Parts] = Replacement;

                               return Parts->size() == 1 && Parts->front().Brush == *Document.FindBrush( ID );
                           } );
        }

        if ( Staged.PendingValue.empty() )
            return {};

        auto Metadata = pBaseline ? pBaseline->Metadata : Document.Metadata();
        Staged.ReplaceObjects( Metadata.Objects );
        Staged.ReplaceLegacyGroups( Metadata.Objects );
        Staged.ReplaceLooseBrushes();

        if ( Metadata != Document.Metadata() )
            Edit.SetMetadata( std::move( Metadata ) );

        auto ResultValue = Document.Commit( Edit, pBaseline && pBaseline->bStarted ? std::optional{ pBaseline->Version } : std::nullopt );

        if ( ResultValue && pBaseline )
        {
            pBaseline->Version = ResultValue->Version;
            pBaseline->bStarted = true;

            for ( auto &[ID, Faces] : NextFaces )
                pBaseline->Sources.at( ID ).CurrentFaceSources = std::move( Faces );
        }

        return ResultValue;
    }
}
