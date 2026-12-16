#include "entity_editing.h"
#include "entity_links.h"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <string_view>

namespace pble
{
    namespace
    {
        constexpr std::string_view WHITESPACE = " \t\r\n";

        std::string_view Trim( std::string_view strText )
        {
            const auto iFirst = strText.find_first_not_of( WHITESPACE );

            if ( iFirst == std::string_view::npos )
            {
                return {};
            }

            return strText.substr( iFirst, strText.find_last_not_of( WHITESPACE ) - iFirst + 1 );
        }

        template <typename Number>
        std::optional<Number> ParseNumber( std::string_view strText )
        {
            if ( strText.starts_with( '+' ) )
            {
                strText.remove_prefix( 1 );

                if ( strText.starts_with( '-' ) )
                {
                    return {};
                }
            }

            if ( strText.empty() )
            {
                return {};
            }

            Number iValue{};
            const auto pszLast = strText.data() + strText.size();
            const auto Parsed = std::from_chars( strText.data(), pszLast, iValue );

            return Parsed.ec == std::errc{} && Parsed.ptr == pszLast ? std::optional{ iValue } : std::nullopt;
        }

        std::optional<Vec3> ParsePosition( std::string_view strText )
        {
            Vec3 vecPoint{};

            for ( double *pComponent : { &vecPoint.dblX, &vecPoint.dblY, &vecPoint.dblZ } )
            {
                strText = Trim( strText );
                const auto iEnd = strText.find_first_of( WHITESPACE );
                const auto NumberValue = ParseNumber<double>( strText.substr( 0, iEnd ) );

                if ( !NumberValue )
                {
                    return {};
                }

                *pComponent = *NumberValue;
                strText.remove_prefix( iEnd == std::string_view::npos ? strText.size() : iEnd );
            }

            return Trim( strText ).empty() && IsFinite( vecPoint ) ? std::optional{ vecPoint } : std::nullopt;
        }

        constexpr double TOLERANCE = 1e-7;

        std::string AngleText( double dblValue )
        {
            std::array<char, 64> Buffer;
            const auto Result = std::to_chars( Buffer.data(), Buffer.data() + Buffer.size(), dblValue == 0 ? 0 : dblValue, std::chars_format::general, 14 );

            return { Buffer.data(), Result.ptr };
        }

        double AngleValue( const MapEntity_t &Entity, std::string_view strKey )
        {
            const auto Value = ParseNumber<double>( Trim( EntityProperty( Entity, strKey ) ) );

            return Value && std::isfinite( *Value ) ? *Value : 0;
        }

        Vec3 EntityAngles( const MapEntity_t &Entity )
        {
            if ( const auto Angles = ParsePosition( EntityProperty( Entity, "angles" ) ) )
                return *Angles;

            const double dblYaw = AngleValue( Entity, "angle" );

            return dblYaw == -1 ? Vec3{ -90, 0, 0 } : dblYaw == -2 ? Vec3{ 90, 0, 0 }
                                                                   : Vec3{ 0, dblYaw, 0 };
        }

        std::optional<std::int32_t> ParseFlags( std::string_view strText )
        {
            const auto Parsed = ParseNumber<std::int64_t>( Trim( strText ) );

            if ( !Parsed || *Parsed < std::numeric_limits<std::int32_t>::min() || *Parsed > std::numeric_limits<std::uint32_t>::max() )
            {
                return {};
            }

            return std::bit_cast<std::int32_t>( static_cast<std::uint32_t>( *Parsed ) );
        }

        std::string Decimal( double dblValue )
        {
            std::array<char, 64> Buffer;
            const auto ResultValue = std::to_chars( Buffer.data(), Buffer.data() + Buffer.size(), dblValue == 0 ? 0 : dblValue );

            if ( ResultValue.ec != std::errc{} )
            {
                throw std::invalid_argument( "The coordinate cannot be represented in a map property." );
            }

            return { Buffer.data(), ResultValue.ptr };
        }

        std::string OriginText( Vec3 vecOrigin )
        {
            return Decimal( vecOrigin.dblX ) + ' ' + Decimal( vecOrigin.dblY ) + ' ' + Decimal( vecOrigin.dblZ );
        }

        bool MatchesStoredPosition( Vec3 vecPosition, Vec3 vecStored )
        {
            const auto fnMatches = []( double dblCoordinate, double dblSerialized )
            {
                return dblCoordinate == dblSerialized ||
                       ( std::abs( dblCoordinate ) <= std::numeric_limits<float>::max() &&
                         static_cast<double>( static_cast<float>( dblCoordinate ) ) == dblSerialized );
            };

            return fnMatches( vecPosition.dblX, vecStored.dblX ) && fnMatches( vecPosition.dblY, vecStored.dblY ) && fnMatches( vecPosition.dblZ, vecStored.dblZ );
        }

        std::vector<std::string_view> ValuesFor( const MapProperties &Properties, std::string_view strKey )
        {
            std::vector<std::string_view> Values;

            for ( const auto &[strName, strValue] : Properties )
            {
                if ( strName == strKey )
                {
                    Values.push_back( strValue );
                }
            }

            return Values;
        }

        template <typename Value, typename Parser>
        bool SyncEditedProperty( const MapProperties &Before, const MapProperties &After, std::string_view strKey,
                                 std::optional<Value> &Target, Parser fnParse, bool bAllowRemoval = true )
        {
            const auto Values = ValuesFor( After, strKey );

            if ( Values == ValuesFor( Before, strKey ) )
            {
                return true;
            }

            if ( Values.empty() )
            {
                if ( !bAllowRemoval )
                {
                    return false;
                }

                Target.reset();

                return true;
            }

            auto Parsed = fnParse( Values.front() );

            if ( !Parsed )
            {
                return false;
            }

            for ( std::size_t iLoopIndex = 1; iLoopIndex < Values.size(); ++iLoopIndex )
            {
                if ( fnParse( Values[iLoopIndex] ) != Parsed )
                {
                    return false;
                }
            }

            Target = *Parsed;

            return true;
        }

        void UpdateStoredProperty( MapEntity_t &Entity, std::string_view strKey, const std::string &strValue )
        {
            for ( auto &[strName, strCurrent] : Entity.Properties )
            {
                if ( strName == strKey )
                {
                    strCurrent = strValue;
                }
            }
        }

        void InitializeBrushOrigin( const CDocument &Document, MapEntity_t &Entity, bool bOriginHelper )
        {
            static constexpr std::string_view CLASSES[] = {
                "func_door_rotating", "func_rotating", "func_rot_button", "momentary_rot_button", "func_pendulum",
                "func_platrot", "func_tracktrain", "func_trackchange", "func_trackautochange", "func_vehicle" };

            if ( !bOriginHelper && std::ranges::find( CLASSES, FoldedEntityName( Entity.strClassName ) ) == std::end( CLASSES ) )
                return;

            const auto Frame = BrushEntityFrame( Document, Entity );

            if ( Frame && Frame->OriginSource == BrushOriginSource::Center )
                SetBrushEntityOrigin( Entity, Frame->vecOrigin );
        }

        struct EntityLocation_t
        {
            std::vector<MapObject_t> *pObjects;
            std::size_t iIndex;

            MapEntity_t &Entity() const
            {
                return std::get<MapEntity_t>( ( *pObjects )[iIndex].Data );
            }
        };

        std::optional<EntityLocation_t> LocateEntity( std::vector<MapObject_t> &Objects, EntityId ID )
        {
            for ( std::size_t iLoopIndex = 0; iLoopIndex < Objects.size(); ++iLoopIndex )
            {
                auto &Object = Objects[iLoopIndex].Data;

                if ( const auto *pEntity = std::get_if<MapEntity_t>( &Object ); pEntity && pEntity->ID == ID )
                {
                    return EntityLocation_t{ &Objects, iLoopIndex };
                }

                if ( auto pGroup = std::get_if<MapGroup_t>( &Object ) )
                {
                    if ( auto Location = LocateEntity( pGroup->Objects, ID ) )
                    {
                        return Location;
                    }
                }
            }

            return {};
        }

        std::vector<MapObject_t> *LocateGroup( std::vector<MapObject_t> &Objects, ObjectID_t ID )
        {
            for ( auto &Object : Objects )
            {
                if ( auto pGroup = std::get_if<MapGroup_t>( &Object.Data ) )
                {
                    if ( pGroup->ID == ID )
                    {
                        return &pGroup->Objects;
                    }

                    if ( auto pNested = LocateGroup( pGroup->Objects, ID ) )
                    {
                        return pNested;
                    }
                }
            }

            return nullptr;
        }

        bool AssignTargetNames( MapFile_t &Metadata, const std::map<EntityId, std::string> &Names )
        {
            for ( const auto &[ID, strName] : Names )
            {
                const auto Location = LocateEntity( Metadata.Objects, ID );

                if ( !Location || strName.empty() )
                    return false;

                auto &Entity = Location->Entity();
                const auto strPrevious = EntityProperty( Entity, "targetname" );

                if ( !strPrevious.empty() && strPrevious != strName )
                    return false;

                AssignEntityProperty( Entity, "targetname", strName );
            }

            return true;
        }

        std::optional<EditResult> CommitMetadata( CDocument &Document, MapFile_t Metadata )
        {
            auto Edit = Document.BeginEdit();
            Edit.SetMetadata( std::move( Metadata ) );

            return Document.Commit( Edit );
        }

        std::optional<std::set<ObjectID_t>> SelectedBrushes( const CDocument &Document, std::span<const ObjectID_t> Brushes )
        {
            if ( Brushes.empty() )
            {
                return {};
            }

            std::set<ObjectID_t> Selected;

            for ( const auto ID : Brushes )
            {
                if ( !Document.FindBrush( ID ) || !Selected.insert( ID ).second )
                {
                    return {};
                }
            }

            return Selected;
        }

        bool TakeSolid( MapSolid_t &Solid, std::set<ObjectID_t> &Selected, std::vector<MapSolid_t> &Found )
        {
            if ( Selected.erase( std::get<ObjectID_t>( Solid.Geometry ) ) == 0 )
            {
                return false;
            }

            Found.push_back( std::move( Solid ) );

            return true;
        }

        bool TakeOwnedSolids( MapEntity_t &Entity, std::set<ObjectID_t> &Selected, std::vector<MapSolid_t> &Found )
        {
            const auto iRemoved = std::erase_if( Entity.Solids, [&]( MapSolid_t &Solid )
                                                 {
                                                     return TakeSolid( Solid, Selected, Found );
                                                 } );

            return iRemoved != 0 && Entity.IsPoint();
        }

        void TakeFromTree( std::vector<MapObject_t> &Objects, std::set<ObjectID_t> &Selected, std::vector<MapSolid_t> &Found )
        {
            std::erase_if( Objects, [&]( MapObject_t &Object )
                           {
                               if ( auto pSolid = std::get_if<MapSolid_t>( &Object.Data ) )
                               {
                                   return TakeSolid( *pSolid, Selected, Found );
                               }

                               if ( auto pEntity = std::get_if<MapEntity_t>( &Object.Data ) )
                               {
                                   return TakeOwnedSolids( *pEntity, Selected, Found );
                               }

                               TakeFromTree( std::get<MapGroup_t>( Object.Data ).Objects, Selected, Found );

                               return false;
                           } );
        }

        void AppendOwnedSolids( std::vector<MapSolid_t> &Owned, const CDocument &Document,
                                std::vector<MapSolid_t> Moved, const std::set<ObjectID_t> &Loose )
        {
            Owned.reserve( Owned.size() + Moved.size() + Loose.size() );

            for ( auto &Solid : Moved )
            {
                Owned.push_back( std::move( Solid ) );
            }

            for ( const auto ID : Loose )
            {
                Owned.push_back( Document.BrushRecord( ID ) );
            }
        }

        void EraseEntities( std::vector<MapObject_t> &Objects, const std::set<EntityId> &Owners )
        {
            for ( auto &Object : Objects )
                if ( auto pGroup = std::get_if<MapGroup_t>( &Object.Data ) )
                    EraseEntities( pGroup->Objects, Owners );

            std::erase_if( Objects, [&]( const MapObject_t &Object )
                           {
                               const auto *pEntity = std::get_if<MapEntity_t>( &Object.Data );

                               return pEntity && Owners.contains( pEntity->ID );
                           } );
        }

        void ReturnToParent( std::vector<MapObject_t> &Objects, std::set<ObjectID_t> &Selected )
        {
            std::vector<MapSolid_t> Returned;
            std::erase_if( Objects, [&]( MapObject_t &Object )
                           {
                               if ( auto pEntity = std::get_if<MapEntity_t>( &Object.Data ) )
                               {
                                   return TakeOwnedSolids( *pEntity, Selected, Returned );
                               }

                               if ( auto pGroup = std::get_if<MapGroup_t>( &Object.Data ) )
                               {
                                   ReturnToParent( pGroup->Objects, Selected );
                               }

                               return false;
                           } );

            for ( auto &Solid : Returned )
            {
                Objects.push_back( { std::move( Solid ) } );
            }
        }
    }

    BrushTransform_t EntityBasis( const MapEntity_t &Entity )
    {
        const auto angAngles = EntityAngles( Entity );

        return BrushTransform_t::Rotation( { angAngles.dblZ, angAngles.dblX, angAngles.dblY } );
    }

    std::string AnglesFor( const BrushTransform_t &Basis )
    {
        const auto dblHorizontal = std::hypot( Basis.vecXAxis.dblX, Basis.vecXAxis.dblY );
        const double dblPitch = std::atan2( -Basis.vecXAxis.dblZ, dblHorizontal );
        const double dblYaw = dblHorizontal > TOLERANCE ? std::atan2( Basis.vecXAxis.dblY, Basis.vecXAxis.dblX ) : std::atan2( -Basis.vecYAxis.dblX, Basis.vecYAxis.dblY );
        const double dblRoll = dblHorizontal > TOLERANCE ? std::atan2( Basis.vecYAxis.dblZ, Basis.vecZAxis.dblZ ) : 0;
        const auto dblDegrees = 180.0 / std::numbers::pi;

        return AngleText( dblPitch * dblDegrees ) + ' ' + AngleText( dblYaw * dblDegrees ) + ' ' + AngleText( dblRoll * dblDegrees );
    }

    void RotatePointHandle( MapEntity_t &Entity, const BrushTransform_t &Transform )
    {
        const auto strType = FoldedEntityName( Entity.strClassName );
        auto angAngles = EntityAngles( Entity );
        const bool bSpotlightPitch = ( strType == "light_spot" || strType == "light_environment" ) && !EntityProperty( Entity, "pitch" ).empty();

        if ( bSpotlightPitch )
            angAngles.dblX = -AngleValue( Entity, "pitch" );

        const auto Rotated = BrushTransform_t::Rotation( { angAngles.dblZ, angAngles.dblX, angAngles.dblY } ).Then( Transform );
        const bool bLegacy = !EntityProperty( Entity, "angle" ).empty() && EntityProperty( Entity, "angles" ).empty();

        const bool bYawOnly = Transform.vecZAxis == Vec3{ 0, 0, 1 };
        const bool bHorizontal = std::abs( Rotated.vecXAxis.dblZ ) < TOLERANCE && std::abs( Rotated.vecYAxis.dblZ ) < TOLERANCE && Rotated.vecZAxis.dblZ > 0;

        if ( bLegacy && !bSpotlightPitch && bYawOnly && ( angAngles.dblX == -90 || angAngles.dblX == 90 ) )
            return;

        if ( bLegacy && ( bYawOnly || bHorizontal ) )
        {
            const double dblYaw = bYawOnly ? angAngles.dblY + std::atan2( Transform.vecXAxis.dblY, Transform.vecXAxis.dblX ) * 180.0 / std::numbers::pi
                                           : std::atan2( Rotated.vecXAxis.dblY, Rotated.vecXAxis.dblX ) * 180.0 / std::numbers::pi;
            const auto dblWrapped = std::fmod( dblYaw, 360.0 );

            // Peter: Negative scalar yaw can collide with GoldSrc's up and down sentinels.
            AssignEntityProperty( Entity, "angle", AngleText( dblWrapped < 0 ? dblWrapped + 360 : dblWrapped ) );
        }
        else
        {
            std::erase_if( Entity.Properties, []( const auto &Pair )
                           {
                               return FoldedEntityName( Pair.first ) == "angle";
                           } );

            AssignEntityProperty( Entity, "angles", AnglesFor( Rotated ) );
        }

        if ( bSpotlightPitch )
            AssignEntityProperty( Entity, "pitch", AngleText( std::asin( std::clamp( Rotated.vecXAxis.dblZ, -1.0, 1.0 ) ) * 180.0 / std::numbers::pi ) );
    }

    std::optional<Vec3> EntityOrigin( const MapEntity_t &Entity )
    {
        if ( Entity.RMFOrigin )
        {
            return IsFinite( *Entity.RMFOrigin ) ? Entity.RMFOrigin : std::nullopt;
        }

        for ( const auto &[strKey, strValue] : Entity.Properties )
        {
            if ( strKey == "origin" )
            {
                return ParsePosition( strValue );
            }
        }

        return Vec3{};
    }

    bool SetEntityOrigin( MapEntity_t &Entity, Vec3 vecOrigin )
    {
        if ( !IsFinite( vecOrigin ) )
        {
            return false;
        }

        UpdateStoredProperty( Entity, "origin", OriginText( vecOrigin ) );
        Entity.RMFOrigin = vecOrigin;

        return true;
    }

    std::optional<BrushEntityFrame_t> BrushEntityFrame( const MapEntity_t &Entity, const CDocument *pDocument )
    {
        std::optional<Bounds_t> Bounds;
        std::optional<Vec3> Hinge;
        const auto fnOriginFace = []( const auto &Face )
        {
            return FoldedEntityName( Face.Texture.strName ) == "origin";
        };

        for ( const auto &Solid : Entity.Solids )
        {
            const auto *pID = std::get_if<ObjectID_t>( &Solid.Geometry );
            const auto *pBrush = pID && pDocument ? pDocument->FindBrush( *pID ) : std::get_if<CBrush>( &Solid.Geometry );

            if ( !pBrush )
                continue;

            const auto &Part = pBrush->Bounds();

            if ( !Bounds )
                Bounds = Part;
            else
                for ( auto pComponent : { &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ } )
                {
                    Bounds->vecMins.*pComponent = std::min( Bounds->vecMins.*pComponent, Part.vecMins.*pComponent );
                    Bounds->vecMaxs.*pComponent = std::max( Bounds->vecMaxs.*pComponent, Part.vecMaxs.*pComponent );
                }

            if ( !Hinge && std::ranges::all_of( pBrush->Faces(), fnOriginFace ) )
                Hinge = ( Part.vecMins + Part.vecMaxs ) * 0.5;
        }

        if ( !Bounds )
            return {};

        const auto vecCenter = ( Bounds->vecMins + Bounds->vecMaxs ) * 0.5;

        if ( Hinge || std::ranges::any_of( Entity.RetainedBrushes, [&]( const auto &Brush )
                                           {
                                               return !Brush.Faces.empty() && std::ranges::all_of( Brush.Faces, fnOriginFace );
                                           } ) )
            return BrushEntityFrame_t{ *Bounds, Hinge.value_or( vecCenter ), BrushOriginSource::Brush };

        auto Origin = ParsePosition( EntityProperty( Entity, "origin" ) );

        if ( !Origin && Entity.RMFOrigin && *Entity.RMFOrigin != Vec3{} )
            Origin = Entity.RMFOrigin;

        return BrushEntityFrame_t{ *Bounds, Origin.value_or( vecCenter ), Origin ? BrushOriginSource::Property : BrushOriginSource::Center };
    }

    bool SetBrushEntityOrigin( MapEntity_t &Entity, Vec3 vecOrigin )
    {
        if ( Entity.IsPoint() || !IsFinite( vecOrigin ) )
            return false;

        AssignEntityProperty( Entity, "origin", OriginText( vecOrigin ) );
        Entity.RMFOrigin = vecOrigin;

        return true;
    }

    bool StageEntityTransforms( const CDocument &Document, CBrushEdit &Edit,
                                const std::map<ObjectID_t, BrushTransform_t> &BrushTransforms,
                                std::map<EntityId, MapEntity_t> ChangedEntities )
    {
        for ( const auto &[ID, Transform] : BrushTransforms )
        {
            const auto Owner = Document.OwnerOf( ID );
            const auto *pEntity = Owner ? Document.FindEntity( *Owner ) : nullptr;

            if ( !pEntity || pEntity->Solids.empty() || !pEntity->RetainedBrushes.empty() )
                continue;

            const auto *pFirst = std::get_if<ObjectID_t>( &pEntity->Solids.front().Geometry );

            if ( !pFirst || *pFirst != ID )
                continue;

            const bool bCommonTransform = std::ranges::all_of( pEntity->Solids, [&]( const MapSolid_t &Solid )
                                                               {
                                                                   const auto *pMember = std::get_if<ObjectID_t>( &Solid.Geometry );

                                                                   if ( !pMember )
                                                                       return false;

                                                                   const auto Changed = BrushTransforms.find( *pMember );

                                                                   return Changed != BrushTransforms.end() && Changed->second == Transform;
                                                               } );

            if ( !bCommonTransform )
                continue;

            const auto Frame = BrushEntityFrame( Document, *pEntity );

            if ( !Frame || Frame->OriginSource != BrushOriginSource::Property )
                continue;

            const auto vecOrigin = Transform.Apply( Frame->vecOrigin );

            if ( vecOrigin != Frame->vecOrigin )
            {
                auto &Changed = ChangedEntities.emplace( *Owner, *pEntity ).first->second;

                if ( !SetBrushEntityOrigin( Changed, vecOrigin ) )
                    return false;
            }
        }

        if ( !ChangedEntities.empty() )
        {
            auto Metadata = Document.Metadata();

            VisitMapEntities( Metadata.Objects, [&]( MapEntity_t &Entity )
                              {
                                  auto Changed = ChangedEntities.find( Entity.ID );

                                  if ( Changed != ChangedEntities.end() )
                                      Entity = std::move( Changed->second );

                                  return true;
                              } );

            Edit.SetMetadata( std::move( Metadata ) );
        }

        return true;
    }

    std::optional<EditResult> MoveBrushEntityOrigin( CDocument &Document, EntityId ID, Vec3 vecOrigin )
    {
        const auto *pEntity = Document.FindEntity( ID );
        const auto Frame = pEntity ? BrushEntityFrame( Document, *pEntity ) : std::nullopt;

        if ( !Frame || Frame->OriginSource != BrushOriginSource::Property || !IsFinite( vecOrigin ) || vecOrigin == Frame->vecOrigin )
            return {};

        auto Replacement = *pEntity;
        SetBrushEntityOrigin( Replacement, vecOrigin );

        return ReplaceEntity( Document, ID, std::move( Replacement ) );
    }

    bool MatchesRMFOrigin( std::string_view strValue, Vec3 vecStored )
    {
        const auto Origin = ParsePosition( strValue );

        return Origin && MatchesStoredPosition( *Origin, vecStored );
    }

    std::optional<PointOriginProblem_t> PointOriginProblem( const MapEntity_t &Entity )
    {
        if ( !Entity.IsPoint() )
            return {};

        PointOriginProblem_t Problem;
        bool bConflict = Entity.RMFOrigin && !IsFinite( *Entity.RMFOrigin );
        std::optional<Vec3> RawPosition;
        const std::string *pRawText = nullptr;

        for ( std::size_t iLoopIndex = 0; iLoopIndex < Entity.Properties.size(); ++iLoopIndex )
        {
            const auto &[strKey, strValue] = Entity.Properties[iLoopIndex];

            if ( strKey != "origin" )
                continue;

            const auto Origin = ParsePosition( strValue );

            if ( !Origin )
            {
                if ( !Problem.Property )
                    Problem.Property = iLoopIndex;
            }
            else
            {
                if ( ( RawPosition && *RawPosition != *Origin ) ||
                     ( Entity.RMFOrigin && !MatchesStoredPosition( *Origin, *Entity.RMFOrigin ) ) )
                {
                    bConflict = true;

                    if ( !Problem.Property )
                        Problem.Property = iLoopIndex;
                }

                RawPosition = Origin;
                pRawText = &strValue;
            }
        }

        if ( bConflict )
            return Problem;

        if ( !Problem.Property )
            return {};

        if ( pRawText )
            Problem.RepairValue = *pRawText;
        else if ( Entity.RMFOrigin )
            Problem.RepairValue = OriginText( *Entity.RMFOrigin );

        return Problem;
    }

    std::optional<EditResult> RepairPointOrigins( CDocument &Document, EntityId Selected, bool bAll )
    {
        const auto *pEntity = Document.FindEntity( Selected );
        const auto Problem = pEntity ? PointOriginProblem( *pEntity ) : std::nullopt;

        if ( !Problem || !Problem->RepairValue )
            return {};

        auto Metadata = Document.Metadata();

        VisitMapEntities( Metadata.Objects, [&]( MapEntity_t &Point )
                          {
                              if ( !bAll && Point.ID != Selected )
                                  return true;

                              const auto Issue = PointOriginProblem( Point );

                              if ( !Issue || !Issue->RepairValue )
                                  return true;

                              for ( auto &[strKey, strValue] : Point.Properties )
                              {
                                  if ( strKey == "origin" && !ParsePosition( strValue ) )
                                      strValue = *Issue->RepairValue;
                              }

                              return true;
                          } );

        return CommitMetadata( Document, std::move( Metadata ) );
    }

    std::optional<std::uint32_t> EntitySpawnFlags( const MapEntity_t &Entity )
    {
        if ( Entity.RMFSpawnFlags )
        {
            return static_cast<std::uint32_t>( *Entity.RMFSpawnFlags );
        }

        for ( const auto &[strKey, strValue] : Entity.Properties )
        {
            if ( strKey == "spawnflags" )
            {
                const auto Flags = ParseFlags( strValue );

                return Flags ? std::optional{ static_cast<std::uint32_t>( *Flags ) } : std::nullopt;
            }
        }

        return 0;
    }

    void SetEntitySpawnFlags( MapEntity_t &Entity, std::uint32_t iFlags )
    {
        const auto iStored = std::bit_cast<std::int32_t>( iFlags );
        UpdateStoredProperty( Entity, "spawnflags", std::to_string( iStored ) );
        Entity.RMFSpawnFlags = iStored;
    }

    std::string_view MissingLightBrightness( const MapEntity_t &Entity )
    {
        const auto strName = FoldedEntityName( Entity.strClassName );

        if ( !Entity.IsPoint() || ( strName != "light" && strName != "light_spot" && strName != "light_environment" ) ||
             ( strName == "light" && !EntityProperty( Entity, "_surface" ).empty() ) ||
             std::ranges::any_of( Entity.Properties, []( const auto &Field )
                                  {
                                      return FoldedEntityName( Field.first ) == "_light";
                                  } ) )
            return {};

        const auto dblSky = ParseNumber<double>( Trim( EntityProperty( Entity, "_sky" ) ) ).value_or( 0 );

        return strName == "light" && dblSky == 0 && EntityProperty( Entity, "target" ).empty()
                   ? "255 255 255 300"
                   : "255 255 255 500";
    }

    std::optional<EditResult> CreatePointEntity( CDocument &Document, MapEntity_t Entity, Vec3 vecPosition )
    {
        if ( Entity.ID != EntityId{} || !Entity.IsPoint() || !SetEntityOrigin( Entity, vecPosition ) )
        {
            return {};
        }

        if ( const auto strBrightness = MissingLightBrightness( Entity ); !strBrightness.empty() )
            Entity.Properties.emplace_back( "_light", strBrightness );

        auto Metadata = Document.Metadata();
        Metadata.Objects.push_back( { std::move( Entity ) } );

        return CommitMetadata( Document, std::move( Metadata ) );
    }

    std::optional<EditResult> MovePointEntity( CDocument &Document, EntityId ID, Vec3 vecPosition )
    {
        const auto *pEntity = Document.FindEntity( ID );

        if ( !pEntity || !pEntity->IsPoint() || EntityOrigin( *pEntity ) == vecPosition )
        {
            return {};
        }

        auto Replacement = *pEntity;

        if ( !SetEntityOrigin( Replacement, vecPosition ) )
        {
            return {};
        }

        return ReplaceEntity( Document, ID, std::move( Replacement ) );
    }

    std::optional<EditResult> ReplaceEntity( CDocument &Document, EntityId ID, MapEntity_t Replacement, const VISGroupChoice_t &Group,
                                             const std::map<EntityId, std::string> &NameTargets, bool bOriginHelper )
    {
        const auto *pEntity = Document.FindEntity( ID );

        if ( !pEntity || ( Replacement.ID != EntityId{} && Replacement.ID != ID ) || !SyncEditedProperty( pEntity->Properties, Replacement.Properties, "origin", Replacement.RMFOrigin, ParsePosition, !pEntity->IsPoint() ) || !SyncEditedProperty( pEntity->Properties, Replacement.Properties, "spawnflags", Replacement.RMFSpawnFlags, ParseFlags ) )
        {
            return {};
        }

        Replacement.ID = ID;
        Replacement.Solids = pEntity->Solids;
        Replacement.RetainedBrushes = pEntity->RetainedBrushes;

        if ( Replacement.strClassName != pEntity->strClassName && !pEntity->IsPoint() )
            InitializeBrushOrigin( Document, Replacement, bOriginHelper );

        Replacement.RMFClassFields = pEntity->RMFClassFields;
        Replacement.RMFPointFields = pEntity->RMFPointFields;
        Replacement.RMFTrailingFields = pEntity->RMFTrailingFields;
        auto Metadata = Document.Metadata();

        if ( !PrepareVISGroupChoice( Metadata, Group ) )
            return {};

        if ( Group.ID )
        {
            Replacement.Header.iVISGroupID = *Group.ID;
            Replacement.Header.AdditionalVISGroups.clear();
        }

        auto Location = LocateEntity( Metadata.Objects, ID );

        if ( !Location )
        {
            return {};
        }

        Location->Entity() = std::move( Replacement );

        if ( !AssignTargetNames( Metadata, NameTargets ) )
            return {};

        return CommitMetadata( Document, std::move( Metadata ) );
    }

    bool SharedEntityKeyEditable( std::string_view strKey )
    {
        const auto fnMatches = [strKey]( std::string_view strReserved )
        {
            return std::ranges::equal( strKey, strReserved, []( char iLeft, char iRight )
                                       {
                                           return ( iLeft >= 'A' && iLeft <= 'Z' ? iLeft + ( 'a' - 'A' ) : iLeft ) == iRight;
                                       } );
        };

        return !strKey.empty() && !fnMatches( "classname" ) && !fnMatches( "origin" ) && !fnMatches( "spawnflags" ) &&
               !fnMatches( "angle" ) && !fnMatches( "angles" );
    }

    std::optional<EditResult> ApplySharedEntityProperties( CDocument &Document, const std::set<EntityId> &Entities,
                                                           const MapProperties &Changes, const VISGroupChoice_t &Group,
                                                           const std::map<EntityId, std::string> &NameTargets, std::uint32_t iClearFlags,
                                                           const std::map<EntityId, std::pair<std::string, std::string>> &Angles )
    {
        if ( Entities.empty() || ( Changes.empty() && !Group.ID && NameTargets.empty() && !iClearFlags && Angles.empty() ) )
            return {};

        for ( const auto &Entry : Changes )
            if ( !SharedEntityKeyEditable( Entry.first ) )
                return {};

        auto Metadata = Document.Metadata();

        if ( !PrepareVISGroupChoice( Metadata, Group ) )
            return {};

        auto nPropertyCount = Metadata.WorldProperties.size();

        for ( const auto &[ID, pEntity] : Document.Entities() )
            nPropertyCount += pEntity->Properties.size();

        std::size_t nVisited = 0;
        const auto fnUpdate = [&]( MapEntity_t &Entity )
        {
            if ( !Entities.contains( Entity.ID ) )
                return true;

            if ( Group.ID )
            {
                Entity.Header.iVISGroupID = *Group.ID;
                Entity.Header.AdditionalVISGroups.clear();
            }

            auto &Properties = Entity.Properties;
            const auto nBefore = Properties.size();

            if ( iClearFlags )
            {
                const auto Flags = EntitySpawnFlags( Entity );

                if ( !Flags )
                    return false;

                if ( *Flags & iClearFlags )
                    SetEntitySpawnFlags( Entity, *Flags & ~iClearFlags );
            }

            const auto Angle = Angles.find( Entity.ID );

            if ( Angle != Angles.end() )
            {
                const auto &[strKey, strValue] = Angle->second;
                const auto strName = FoldedEntityName( strKey );

                if ( strName != "angle" && strName != "angles" )
                    return false;

                const auto Property = std::find_if( Properties.rbegin(), Properties.rend(), [&]( const auto &Entry )
                                                    {
                                                        return Entry.first == strKey;
                                                    } );

                if ( Property == Properties.rend() )
                    Properties.emplace_back( strKey, strValue );
                else
                    Property->second = strValue;
            }

            nPropertyCount += Properties.size() - nBefore;

            if ( nPropertyCount > MAX_MAP_PROPERTIES )
                return false;

            for ( const auto &[strKey, strValue] : Changes )
            {
                const auto Match = std::find_if( Properties.rbegin(), Properties.rend(), [&]( const auto &Property )
                                                 {
                                                     return Property.first == strKey;
                                                 } );

                if ( Match != Properties.rend() )
                {
                    Match->second = strValue;

                    continue;
                }

                if ( nPropertyCount >= MAX_MAP_PROPERTIES )
                    return false;

                Properties.emplace_back( strKey, strValue );
                ++nPropertyCount;
            }

            ++nVisited;

            return true;
        };

        if ( !VisitMapEntities( Metadata.Objects, fnUpdate ) || nVisited != Entities.size() )
            return {};

        if ( !AssignTargetNames( Metadata, NameTargets ) )
            return {};

        return CommitMetadata( Document, std::move( Metadata ) );
    }

    std::optional<EditResult> RemovePointEntity( CDocument &Document, EntityId ID )
    {
        const auto *pEntity = Document.FindEntity( ID );

        if ( !pEntity || !pEntity->IsPoint() )
        {
            return {};
        }

        auto Metadata = Document.Metadata();
        auto Location = LocateEntity( Metadata.Objects, ID );

        if ( !Location )
        {
            return {};
        }

        Location->pObjects->erase( Location->pObjects->begin() + static_cast<std::ptrdiff_t>( Location->iIndex ) );

        return CommitMetadata( Document, std::move( Metadata ) );
    }

    std::optional<EditResult> RemoveMapObjects( CDocument &Document, std::span<const ObjectID_t> Brushes,
                                                std::span<const EntityId> Entities )
    {
        std::set<ObjectID_t> Removing( Brushes.begin(), Brushes.end() );
        std::set<EntityId> Owners( Entities.begin(), Entities.end() );

        if ( Removing.empty() && Owners.empty() )
            return {};

        if ( std::ranges::any_of( Removing, [&]( ObjectID_t ID )
                                  {
                                      return !Document.FindBrush( ID );
                                  } ) )
            return {};

        for ( const auto ID : Owners )
        {
            const auto *pEntity = Document.FindEntity( ID );

            if ( !pEntity )
                return {};

            for ( const auto &Solid : pEntity->Solids )
            {
                const auto Brush = std::get<ObjectID_t>( Solid.Geometry );

                if ( Document.FindBrush( Brush ) )
                    Removing.insert( Brush );
            }
        }

        auto Edit = Document.BeginEdit();

        for ( const auto ID : Removing )
            Edit.Remove( ID );

        if ( !Owners.empty() )
        {
            auto Metadata = Document.Metadata();
            EraseEntities( Metadata.Objects, Owners );
            Edit.SetMetadata( std::move( Metadata ) );
        }

        return Document.Commit( Edit );
    }

    std::optional<EditResult> TieBrushes( CDocument &Document, std::span<const ObjectID_t> Brushes, MapEntity_t Entity,
                                          const VISGroupChoice_t &VISGroup, bool bOriginHelper )
    {
        auto Selected = SelectedBrushes( Document, Brushes );

        if ( !Selected || Entity.ID != EntityId{} || !Entity.IsPoint() )
        {
            return {};
        }

        auto Metadata = Document.Metadata();

        if ( !PrepareVISGroupChoice( Metadata, VISGroup ) )
            return {};

        if ( VISGroup.ID )
        {
            Entity.Header.iVISGroupID = *VISGroup.ID;
            Entity.Header.AdditionalVISGroups.clear();
        }

        auto Group = Document.GroupOf( Brushes.front() );

        if ( Group && !std::ranges::all_of( Brushes, [&]( ObjectID_t ID )
                                            {
                                                return Document.GroupOf( ID ) == Group;
                                            } ) )
        {
            Group.reset();
        }

        if ( Group && !LocateGroup( Metadata.Objects, *Group ) )
        {
            MapGroup_t AttachedGroup{ MapObjectHeader_t::ForNewGroup( Group->nNumber ), {}, *Group };

            for ( const auto &[ID, Brush] : Document.Brushes() )
            {
                if ( Document.GroupOf( ID ) == Group )
                {
                    AttachedGroup.Objects.push_back( { Document.BrushRecord( ID ) } );
                }
            }

            Metadata.Objects.push_back( { std::move( AttachedGroup ) } );
        }

        TakeFromTree( Metadata.Objects, *Selected, Entity.Solids );
        AppendOwnedSolids( Entity.Solids, Document, {}, *Selected );
        InitializeBrushOrigin( Document, Entity, bOriginHelper );

        auto pDestination = Group ? LocateGroup( Metadata.Objects, *Group ) : &Metadata.Objects;
        pDestination->push_back( { std::move( Entity ) } );

        return CommitMetadata( Document, std::move( Metadata ) );
    }

    std::optional<EditResult> TieBrushes( CDocument &Document, std::span<const ObjectID_t> Brushes, EntityId Entity )
    {
        auto Selected = SelectedBrushes( Document, Brushes );
        const auto *pOwner = Document.FindEntity( Entity );

        if ( !Selected || !pOwner || pOwner->IsPoint() )
        {
            return {};
        }

        std::erase_if( *Selected, [&]( ObjectID_t ID )
                       {
                           return Document.OwnerOf( ID ) == Entity;
                       } );

        if ( Selected->empty() )
        {
            return {};
        }

        auto Metadata = Document.Metadata();
        std::vector<MapSolid_t> Moved;
        TakeFromTree( Metadata.Objects, *Selected, Moved );
        const auto Location = LocateEntity( Metadata.Objects, Entity );

        if ( !Location )
        {
            return {};
        }

        AppendOwnedSolids( Location->Entity().Solids, Document, std::move( Moved ), *Selected );
        const auto Before = BrushEntityFrame( Document, *pOwner );
        const auto After = BrushEntityFrame( Document, Location->Entity() );

        if ( Before && Before->OriginSource == BrushOriginSource::Property && After && After->OriginSource == BrushOriginSource::Brush )
        {
            auto &Changed = Location->Entity();
            std::erase_if( Changed.Properties, []( const auto &Field )
                           {
                               return FoldedEntityName( Field.first ) == "origin";
                           } );

            Changed.RMFOrigin.reset();
        }

        return CommitMetadata( Document, std::move( Metadata ) );
    }

    std::optional<EditResult> ReturnBrushesToWorld( CDocument &Document, std::span<const ObjectID_t> Brushes )
    {
        auto Selected = SelectedBrushes( Document, Brushes );

        if ( !Selected )
        {
            return {};
        }

        std::erase_if( *Selected, [&]( ObjectID_t ID )
                       {
                           return !Document.OwnerOf( ID );
                       } );

        if ( Selected->empty() )
        {
            return {};
        }

        auto Metadata = Document.Metadata();
        ReturnToParent( Metadata.Objects, *Selected );

        return CommitMetadata( Document, std::move( Metadata ) );
    }
}
