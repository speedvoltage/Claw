#include "prefab.h"

#include "core/entity_editing.h"
#include "core/map_organization.h"
#include "core/number_token.h"
#include "map_document.h"

#include <algorithm>
#include <array>
#include <bit>

namespace pble
{
    struct WorldcraftLibrarySource_t
    {
        std::string strBytes;
        std::size_t iDirectoryOffset;
        std::size_t nCount;
    };

    struct WorldcraftPrefabSource_t
    {
        std::shared_ptr<const WorldcraftLibrarySource_t> pLibrary;
        std::size_t iDirectoryOffset;
        std::size_t iOffset;
        std::size_t nLength;

        std::string_view Payload() const
        {
            return std::string_view( pLibrary->strBytes ).substr( iOffset, nLength );
        }
    };

    namespace
    {
        constexpr std::string_view SIGNATURE = "Project-W Prefabs\x1a\x01";
        constexpr std::string_view OL_SIGNATURE = "Worldcraft Prefab Library\r\n\x1a";
        constexpr std::size_t OL_RECORD_SIZE = 544;
        constexpr std::size_t OL_NAME_SIZE = 31;
        constexpr std::size_t OL_DESCRIPTION_SIZE = 500;
        constexpr std::size_t ENTRY_LIMIT = 1024;
        constexpr std::size_t NAME_LIMIT = 512;
        constexpr std::size_t DESCRIPTION_LIMIT = 16384;

        std::optional<std::uint32_t> ReadCount( std::string_view &strBytes )
        {
            if ( strBytes.size() < 4 )
                return {};

            std::uint32_t iValue{};

            for ( unsigned iLoopIndex = 0; iLoopIndex < 4; ++iLoopIndex )
                iValue |= std::uint32_t( static_cast<unsigned char>( strBytes[iLoopIndex] ) ) << ( 8 * iLoopIndex );

            strBytes.remove_prefix( 4 );

            return iValue;
        }

        std::optional<std::string_view> ReadField( std::string_view &strBytes, std::size_t nLimit )
        {
            const auto Size = ReadCount( strBytes );

            if ( !Size || *Size > nLimit || *Size > strBytes.size() )
                return {};

            const auto strField = strBytes.substr( 0, *Size );
            strBytes.remove_prefix( *Size );

            return strField;
        }

        void AppendCount( std::string &strBytes, std::size_t iValue )
        {
            for ( unsigned iLoopIndex = 0; iLoopIndex < 4; ++iLoopIndex )
                strBytes.push_back( char( ( iValue >> ( 8 * iLoopIndex ) ) & 255 ) );
        }

        void AppendField( std::string &strBytes, std::string_view strValue )
        {
            AppendCount( strBytes, strValue.size() );
            strBytes.append( strValue );
        }

        std::uint32_t WordAt( std::string_view strBytes, std::size_t iOffset )
        {
            auto strField = strBytes.substr( iOffset, 4 );

            return *ReadCount( strField );
        }

        void SetWord( std::string &strBytes, std::size_t iOffset, std::size_t iValue )
        {
            for ( unsigned iLoopIndex = 0; iLoopIndex < 4; ++iLoopIndex )
                strBytes[iOffset + iLoopIndex] = char( ( iValue >> ( 8 * iLoopIndex ) ) & 255 );
        }

        std::string_view FixedText( std::string_view strField )
        {
            return strField.substr( 0, strField.find( '\0' ) );
        }

        void SetFixedText( std::string &strBytes, std::size_t iOffset, std::size_t nWidth, std::string_view strValue )
        {
            const auto strPrevious = std::string_view( strBytes ).substr( iOffset, nWidth );

            if ( FixedText( strPrevious ) != strValue )
            {
                std::fill_n( strBytes.begin() + iOffset, nWidth, '\0' );
                std::ranges::copy( strValue, strBytes.begin() + iOffset );
            }
        }

        bool ValidDetails( std::string_view strName, std::string_view strDescription )
        {
            return !strName.empty() && strName.size() <= NAME_LIMIT && strDescription.size() <= DESCRIPTION_LIMIT &&
                   strName.find_first_of( "\r\n" ) == std::string_view::npos && strName.find( '\0' ) == std::string_view::npos &&
                   strDescription.find( '\0' ) == std::string_view::npos;
        }

        MapResult<PrefabLibrary_t> ReadWorldcraftLibrary( std::string_view strBytes )
        {
            if ( strBytes.size() < OL_RECORD_SIZE || WordAt( strBytes, 28 ) != std::bit_cast<std::uint32_t>( 0.1f ) )
                return MapFileError_t{ "Invalid or unsupported Worldcraft prefab library header." };

            const auto iTable = WordAt( strBytes, 32 );
            const auto nCount = WordAt( strBytes, 36 );

            if ( iTable < OL_RECORD_SIZE || iTable > strBytes.size() || nCount > ENTRY_LIMIT ||
                 nCount * OL_RECORD_SIZE != strBytes.size() - iTable )
                return MapFileError_t{ "Invalid Worldcraft prefab directory offset or size." };

            PrefabLibrary_t Library;
            Library.Format = PrefabLibraryFormat::Worldcraft;
            Library.strDescription = FixedText( strBytes.substr( 40, OL_DESCRIPTION_SIZE ) );
            Library.pOriginalLibrary = std::make_shared<const WorldcraftLibrarySource_t>(
                WorldcraftLibrarySource_t{ std::string( strBytes ), iTable, nCount } );
            std::set<std::string_view> Names;
            std::vector<std::pair<std::size_t, std::size_t>> Ranges;

            for ( std::size_t iLoopIndex = 0; iLoopIndex < nCount; ++iLoopIndex )
            {
                const auto iDirectoryOffset = iTable + iLoopIndex * OL_RECORD_SIZE;
                const auto strRecord = strBytes.substr( iDirectoryOffset, OL_RECORD_SIZE );
                const auto iOffset = WordAt( strRecord, 0 );
                const auto nLength = WordAt( strRecord, 4 );

                if ( iOffset < OL_RECORD_SIZE || iOffset > iTable || nLength == 0 || nLength > iTable - iOffset )
                    return MapFileError_t{ "Invalid Worldcraft prefab payload offset or length." };

                const auto strName = FixedText( strRecord.substr( 8, OL_NAME_SIZE ) );
                const auto strDescription = FixedText( strRecord.substr( 39, OL_DESCRIPTION_SIZE ) );

                if ( !ValidDetails( strName, strDescription ) || !Names.insert( strName ).second )
                    return MapFileError_t{ "Invalid or repeated Worldcraft prefab name." };

                const auto pSource = std::make_shared<const WorldcraftPrefabSource_t>(
                    WorldcraftPrefabSource_t{ Library.pOriginalLibrary, iDirectoryOffset, iOffset, nLength } );
                Library.Entries.push_back( { std::string( strName ), std::string( strDescription ), {}, pSource } );
                Ranges.emplace_back( iOffset, iOffset + nLength );
            }

            std::ranges::sort( Ranges );

            for ( std::size_t iLoopIndex = 1; iLoopIndex < Ranges.size(); ++iLoopIndex )
                if ( Ranges[iLoopIndex].first < Ranges[iLoopIndex - 1].second )
                    return MapFileError_t{ "Worldcraft prefab payloads overlap." };

            for ( auto &Entry : Library.Entries )
            {
                const auto strPayload = Entry.pSource->Payload();

                if ( strPayload.size() < 7 || strPayload.substr( 4, 3 ) != "RMF" )
                {
                    Entry.LoadError = MapFileError_t{ "Expected an RMF prefab payload." };

                    continue;
                }

                auto Map = ReadRMF( strPayload );

                if ( auto pError = std::get_if<MapFileError_t>( &Map ) )
                    Entry.LoadError = std::move( *pError );
                else
                    Entry.Map = std::move( std::get<MapFile_t>( Map ) );
            }

            return Library;
        }

        MapWriteResult WorldcraftPayload( const PrefabEntry_t &Entry )
        {
            if ( Entry.LoadError )
            {
                if ( !Entry.pSource )
                    return *Entry.LoadError;

                return std::string( Entry.pSource->Payload() );
            }

            if ( Entry.pSource )
            {
                const auto Original = ReadRMF( Entry.pSource->Payload() );

                if ( const auto *pMap = std::get_if<MapFile_t>( &Original ); pMap && *pMap == Entry.Map )
                    return std::string( Entry.pSource->Payload() );
            }

            return WriteRMF( Entry.Map );
        }

        MapWriteResult WriteWorldcraftLibrary( const PrefabLibrary_t &Library )
        {
            if ( Library.strDescription.size() > OL_DESCRIPTION_SIZE || Library.strDescription.find( '\0' ) != std::string::npos )
                return MapFileError_t{ "Worldcraft library descriptions must fit in 500 bytes." };

            const auto nTableSize = Library.Entries.size() * OL_RECORD_SIZE;
            std::string strDirectory;
            strDirectory.reserve( nTableSize );
            std::string strBytes( OL_RECORD_SIZE, '\0' );
            bool bSameLayout = Library.pOriginalLibrary && Library.pOriginalLibrary->nCount == Library.Entries.size();

            if ( Library.pOriginalLibrary )
                strBytes.assign( Library.pOriginalLibrary->strBytes, 0, OL_RECORD_SIZE );

            strBytes.replace( 0, OL_SIGNATURE.size(), OL_SIGNATURE );
            SetWord( strBytes, 28, std::bit_cast<std::uint32_t>( 0.1f ) );
            SetWord( strBytes, 36, Library.Entries.size() );
            SetFixedText( strBytes, 40, OL_DESCRIPTION_SIZE, Library.strDescription );
            std::set<std::string_view> Names;

            for ( const auto &Entry : Library.Entries )
            {
                if ( !ValidDetails( Entry.strName, Entry.strDescription ) || !Names.insert( Entry.strName ).second ||
                     Entry.strName.size() > OL_NAME_SIZE || Entry.strDescription.size() > OL_DESCRIPTION_SIZE )
                    return MapFileError_t{ "Worldcraft prefabs require unique names of 1-31 bytes and descriptions of up to 500 bytes." };

                auto Encoded = WorldcraftPayload( Entry );

                if ( const auto *pError = std::get_if<MapFileError_t>( &Encoded ) )
                    return MapFileError_t{ Entry.strName + " · " + pError->strMessage };

                const auto &strPayload = std::get<std::string>( Encoded );

                if ( strPayload.size() > MAX_MAP_FILE_BYTES - nTableSize - strBytes.size() )
                    return MapFileError_t{ "The prefab library exceeds the file size limit." };

                const auto iRecord = strDirectory.size();

                if ( Entry.pSource )
                    strDirectory.append( Entry.pSource->pLibrary->strBytes, Entry.pSource->iDirectoryOffset, OL_RECORD_SIZE );
                else
                    strDirectory.append( OL_RECORD_SIZE, '\0' );

                SetWord( strDirectory, iRecord, strBytes.size() );
                SetWord( strDirectory, iRecord + 4, strPayload.size() );
                SetFixedText( strDirectory, iRecord + 8, OL_NAME_SIZE, Entry.strName );
                SetFixedText( strDirectory, iRecord + 39, OL_DESCRIPTION_SIZE, Entry.strDescription );
                bSameLayout = bSameLayout && Entry.pSource && Entry.pSource->pLibrary == Library.pOriginalLibrary &&
                              Entry.pSource->iDirectoryOffset == Library.pOriginalLibrary->iDirectoryOffset + iRecord &&
                              Entry.pSource->nLength == strPayload.size();
                strBytes.append( strPayload );
            }

            if ( bSameLayout )
            {
                std::string strResult( Library.pOriginalLibrary->strBytes );
                strResult.replace( 0, OL_RECORD_SIZE, strBytes, 0, OL_RECORD_SIZE );

                for ( std::size_t iLoopIndex = 0; iLoopIndex < Library.Entries.size(); ++iLoopIndex )
                {
                    const auto &SourceValue = *Library.Entries[iLoopIndex].pSource;
                    const auto iRecord = iLoopIndex * OL_RECORD_SIZE;
                    strResult.replace( SourceValue.iOffset, SourceValue.nLength, strBytes, WordAt( strDirectory, iRecord ), SourceValue.nLength );
                    SetWord( strDirectory, iRecord, SourceValue.iOffset );
                }

                strResult.replace( Library.pOriginalLibrary->iDirectoryOffset, nTableSize, strDirectory );

                return strResult;
            }

            SetWord( strBytes, 32, strBytes.size() );
            strBytes.append( strDirectory );

            return strBytes;
        }

        void ClearEditorFields( std::vector<MapObject_t> &Objects )
        {
            for ( auto &Object : Objects )
            {
                if ( auto pSolid = std::get_if<MapSolid_t>( &Object.Data ) )
                {
                    pSolid->Header.iVISGroupID = 0;
                    pSolid->Header.AdditionalVISGroups.clear();
                }
                else if ( auto pEntity = std::get_if<MapEntity_t>( &Object.Data ) )
                {
                    pEntity->ID = {};
                    pEntity->Header.iVISGroupID = 0;
                    pEntity->Header.AdditionalVISGroups.clear();

                    for ( auto &Solid : pEntity->Solids )
                    {
                        Solid.Header.iVISGroupID = 0;
                        Solid.Header.AdditionalVISGroups.clear();
                    }
                }
                else
                {
                    auto &Group = std::get<MapGroup_t>( Object.Data );
                    Group.ID = {};
                    Group.Header.iVISGroupID = 0;
                    Group.Header.AdditionalVISGroups.clear();
                    ClearEditorFields( Group.Objects );
                }
            }
        }

        void RemoveOtherPoints( std::vector<MapObject_t> &Objects, const std::set<EntityId> &Selected )
        {
            std::erase_if( Objects, [&]( const MapObject_t &Object )
                           {
                               const auto *pEntity = std::get_if<MapEntity_t>( &Object.Data );

                               return pEntity && pEntity->Solids.empty() && ( !pEntity->IsPoint() || !Selected.contains( pEntity->ID ) );
                           } );

            for ( auto &Object : Objects )
            {
                if ( auto pGroup = std::get_if<MapGroup_t>( &Object.Data ) )
                    RemoveOtherPoints( pGroup->Objects, Selected );
                else if ( auto pEntity = std::get_if<MapEntity_t>( &Object.Data ) )
                    pEntity->RetainedBrushes.clear();
            }
        }

        template <typename SolidEdit, typename EntityEdit>
        bool EditPrefabGeometry( std::span<MapObject_t> Objects, const SolidEdit &fnEditSolid, const EntityEdit &fnEditEntity )
        {
            for ( auto &Object : Objects )
            {
                if ( auto pSolid = std::get_if<MapSolid_t>( &Object.Data ) )
                {
                    if ( !fnEditSolid( *pSolid ) )
                        return false;
                }
                else if ( auto pEntity = std::get_if<MapEntity_t>( &Object.Data ) )
                {
                    if ( !std::ranges::all_of( pEntity->Solids, fnEditSolid ) || !fnEditEntity( *pEntity ) )
                        return false;
                }
                else if ( !EditPrefabGeometry( std::get<MapGroup_t>( Object.Data ).Objects, fnEditSolid, fnEditEntity ) )
                {
                    return false;
                }
            }

            return true;
        }

        bool TransformPrefab( std::span<MapObject_t> Objects, const BrushTransform_t &Transform, bool bTextureLock, bool bRotateFacing = false )
        {
            const auto fnMoveSolid = [&]( MapSolid_t &Solid )
            {
                const auto *pBrush = std::get_if<CBrush>( &Solid.Geometry );

                if ( !pBrush )
                    return false;

                if ( Transform == BrushTransform_t{} )
                    return true;

                auto Edited = pBrush->Transformed( Transform, bTextureLock );

                if ( !Edited )
                    return false;

                Solid.Geometry = std::move( *Edited );

                return true;
            };

            const auto fnMoveEntity = [&]( MapEntity_t &Entity )
            {
                if ( Transform == BrushTransform_t{} )
                    return true;

                if ( !Entity.IsPoint() )
                {
                    const auto Frame = BrushEntityFrame( Entity );

                    return !Frame || Frame->OriginSource != BrushOriginSource::Property ||
                           SetBrushEntityOrigin( Entity, Transform.Apply( Frame->vecOrigin ) );
                }

                if ( bRotateFacing )
                {
                    const auto strClass = FoldedEntityName( Entity.strClassName );
                    const bool bPitch = ( strClass == "light_spot" || strClass == "light_environment" ) && !EntityProperty( Entity, "pitch" ).empty();

                    if ( bPitch || !EntityProperty( Entity, "angles" ).empty() || !EntityProperty( Entity, "angle" ).empty() )
                        RotatePointHandle( Entity, Transform );
                }

                const auto Origin = EntityOrigin( Entity );

                return Origin && SetEntityOrigin( Entity, Transform.Apply( *Origin ) );
            };

            return EditPrefabGeometry( Objects, fnMoveSolid, fnMoveEntity );
        }

        bool UseClipboardTextureOrigin( MapFile_t &Map, Vec3 vecOrigin )
        {
            if ( vecOrigin == Vec3{} )
                return true;

            const auto fnRebase = [&]( MapSolid_t &Solid )
            {
                const auto *pBrush = std::get_if<CBrush>( &Solid.Geometry );

                if ( !pBrush )
                    return false;

                std::vector<FaceTextureChange_t> Changes;
                Changes.reserve( pBrush->Faces().size() );

                for ( const auto &Face : pBrush->Faces() )
                {
                    auto Texture = Face.Texture;
                    Texture.vecOffset.dblX -= Dot( Texture.vecUAxis, vecOrigin ) / Texture.vecScale.dblX;
                    Texture.vecOffset.dblY -= Dot( Texture.vecVAxis, vecOrigin ) / Texture.vecScale.dblY;
                    Changes.push_back( { Changes.size(), std::move( Texture ) } );
                }

                auto Rebased = pBrush->WithFaceTextures( Changes );

                if ( !Rebased )
                    return false;

                Solid.Geometry = std::move( *Rebased );

                return true;
            };

            return EditPrefabGeometry( Map.Objects, fnRebase, []( const MapEntity_t & )
                                       {
                                           return true;
                                       } );
        }
    }

    std::variant<PrefabLibrary_t, MapFileError_t> ReadPrefabLibrary( std::string_view strBytes )
    {
        if ( strBytes.size() > MAX_MAP_FILE_BYTES )
            return MapFileError_t{ "The prefab library exceeds the file size limit." };

        if ( strBytes.starts_with( OL_SIGNATURE ) )
            return ReadWorldcraftLibrary( strBytes );

        if ( !strBytes.starts_with( SIGNATURE ) )
            return MapFileError_t{ "The file is not a supported prefab library." };

        strBytes.remove_prefix( SIGNATURE.size() );
        const auto Count = ReadCount( strBytes );

        if ( !Count || *Count > ENTRY_LIMIT )
            return MapFileError_t{ "The prefab library has an invalid entry count." };

        PrefabLibrary_t ResultValue;
        ResultValue.Entries.reserve( *Count );
        std::set<std::string_view> Names;

        for ( std::size_t iLoopIndex = 0; iLoopIndex < *Count; ++iLoopIndex )
        {
            const auto Name = ReadField( strBytes, NAME_LIMIT );
            const auto Description = ReadField( strBytes, DESCRIPTION_LIMIT );
            const auto Payload = ReadField( strBytes, MAX_MAP_FILE_BYTES );

            if ( !Name || !Description || !Payload || !ValidDetails( *Name, *Description ) || !Names.insert( *Name ).second )
                return MapFileError_t{ "A prefab entry is truncated or contains an invalid or repeated name." };

            auto Map = ReadRMF( *Payload );

            if ( const auto *pError = std::get_if<MapFileError_t>( &Map ) )
                return MapFileError_t{ std::string( *Name ) + " · " + pError->strMessage };

            ResultValue.Entries.push_back( { std::string( *Name ), std::string( *Description ), std::move( std::get<MapFile_t>( Map ) ) } );
        }

        if ( !strBytes.empty() )
            return MapFileError_t{ "The prefab library has trailing data." };

        return ResultValue;
    }

    MapWriteResult WritePrefabLibrary( const PrefabLibrary_t &Library )
    {
        return WritePrefabLibrary( Library, Library.Format );
    }

    MapWriteResult WritePrefabLibrary( const PrefabLibrary_t &Library, PrefabLibraryFormat Format )
    {
        if ( Library.Entries.size() > ENTRY_LIMIT )
            return MapFileError_t{ "The prefab library exceeds the entry limit." };

        if ( Format == PrefabLibraryFormat::Worldcraft )
            return WriteWorldcraftLibrary( Library );

        std::string strBytes( SIGNATURE );
        AppendCount( strBytes, Library.Entries.size() );
        std::set<std::string_view> Names;

        for ( const auto &Entry : Library.Entries )
        {
            if ( Entry.LoadError )
                return MapFileError_t{ Entry.strName + " · " + Entry.LoadError->strMessage +
                                       " Save as a Worldcraft .ol library to preserve this entry." };

            if ( !ValidDetails( Entry.strName, Entry.strDescription ) || !Names.insert( Entry.strName ).second )
                return MapFileError_t{ "Prefab names must be distinct, nonempty lines of text." };

            const auto Map = WriteRMF( Entry.Map );

            if ( const auto *pError = std::get_if<MapFileError_t>( &Map ) )
                return MapFileError_t{ Entry.strName + " · " + pError->strMessage };

            const auto &strPayload = std::get<std::string>( Map );
            const std::size_t nSize = 12 + Entry.strName.size() + Entry.strDescription.size() + strPayload.size();

            if ( nSize > MAX_MAP_FILE_BYTES - strBytes.size() )
                return MapFileError_t{ "The prefab library exceeds the file size limit." };

            AppendField( strBytes, Entry.strName );
            AppendField( strBytes, Entry.strDescription );
            AppendField( strBytes, strPayload );
        }

        return strBytes;
    }

    namespace
    {
        MapFile_t CaptureSelection( const CDocument &Document, const std::set<ObjectID_t> &SelectedBrushes,
                                    const std::set<EntityId> &SelectedPoints )
        {
            if ( SelectedBrushes.size() == 1 && SelectedPoints.empty() )
            {
                const auto ID = *SelectedBrushes.begin();

                if ( !Document.GroupOf( ID ) && !Document.OwnerOf( ID ) )
                {
                    MapFile_t ResultValue;

                    for ( const auto &Property : Document.Metadata().WorldProperties )
                        if ( Property.first == "wad" )
                            ResultValue.WorldProperties.push_back( Property );

                    if ( auto Solid = SnapshotSolid( Document, ID ) )
                        ResultValue.Objects.push_back( { std::move( *Solid ) } );

                    return ResultValue;
                }
            }

            std::set<ObjectID_t> Excluded;

            for ( const auto &[ID, Brush] : Document.Brushes() )
                if ( !SelectedBrushes.contains( ID ) )
                    Excluded.insert( ID );

            auto Metadata = Document.Metadata();
            RemoveOtherPoints( Metadata.Objects, SelectedPoints );
            Metadata.RetainedBrushes.clear();
            Metadata.RMF.reset();
            Metadata.WorldHeader = {};
            std::erase_if( Metadata.WorldProperties, []( const auto &Property )
                           {
                               return Property.first != "wad";
                           } );

            return SnapshotMap( Metadata, Document, &Excluded );
        }

        void FlattenGroups( std::vector<MapObject_t> &Destination, std::vector<MapObject_t> &Objects, std::int32_t iInheritedVISGroup )
        {
            for ( auto &Object : Objects )
            {
                auto &iMembership = std::visit( []( auto &Item ) -> std::int32_t &
                                                {
                                                    return Item.Header.iVISGroupID;
                                                },
                                                Object.Data );

                if ( iMembership == 0 )
                    iMembership = iInheritedVISGroup;

                if ( auto pGroup = std::get_if<MapGroup_t>( &Object.Data ) )
                    FlattenGroups( Destination, pGroup->Objects, iMembership );
                else
                    Destination.push_back( std::move( Object ) );
            }
        }

        void CollectEntities( std::vector<MapObject_t> &Objects, std::vector<MapEntity_t *> &Entities )
        {
            for ( auto &Object : Objects )
            {
                if ( auto pEntity = std::get_if<MapEntity_t>( &Object.Data ) )
                    Entities.push_back( pEntity );
                else if ( auto pGroup = std::get_if<MapGroup_t>( &Object.Data ) )
                    CollectEntities( pGroup->Objects, Entities );
            }
        }

        bool RemapEntityLinks( const std::vector<MapEntity_t *> &Copies, CEntityNameAllocator &Names, const EntityLinkSchema &fnSchema,
                               const std::set<MapEntity_t *> *pNetwork, const ManagerKeyResolver &fnManagerKey = {} )
        {
            std::map<std::string, std::string> Renamed;

            for ( auto pEntity : Copies )
            {
                if ( pNetwork && !pNetwork->contains( pEntity ) )
                    continue;

                for ( auto &[strKey, strValue] : pEntity->Properties )
                {
                    if ( !IsLiteralEntityName( strValue ) || GetEntityLinkRole( *pEntity, strKey, fnSchema ) != EntityLinkRole::Name )
                        continue;

                    auto [Entry, bAdded] = Renamed.try_emplace( FoldedEntityName( strValue ) );

                    if ( bAdded )
                        Entry->second = Names.Next( strValue );

                    if ( Entry->second.size() > 254 )
                        return false;

                    strValue = Entry->second;
                }
            }

            for ( auto pEntity : Copies )
            {
                for ( auto &[strKey, strValue] : pEntity->Properties )
                {
                    if ( GetEntityLinkRole( *pEntity, strKey, fnSchema ) == EntityLinkRole::Target )
                    {
                        if ( const auto Found = Renamed.find( FoldedEntityName( strValue ) ); Found != Renamed.end() )
                            strValue = Found->second;
                    }

                    const auto Target = fnManagerKey ? fnManagerKey( *pEntity, strKey ) : ManagerTargetName( *pEntity, strKey );

                    if ( !Target )
                        continue;

                    const auto Found = Renamed.find( FoldedEntityName( *Target ) );

                    if ( Found == Renamed.end() )
                        continue;

                    // Peter: Both stock and portable multi_manager read the target into 128 bytes.
                    if ( Found->second.size() >= 128 || !ParseFiniteNumber<double>( strValue ) )
                        return false;

                    auto strNewKey = Found->second + strKey.substr( Target->size() );
                    const auto NewTarget = fnManagerKey ? fnManagerKey( *pEntity, strNewKey ) : ManagerTargetName( *pEntity, strNewKey );

                    if ( !NewTarget || *NewTarget != Found->second || strNewKey.size() > 254 )
                        return false;

                    strKey = std::move( strNewKey );
                }
            }

            return true;
        }

        std::optional<EditResult> InsertObjects( CDocument &Document, std::vector<MapObject_t> Objects, bool bGroupObjects,
                                                 const MapEntity_t *pChangedSource = nullptr )
        {
            if ( std::ranges::all_of( Objects, []( const MapObject_t &Object )
                                      {
                                          const auto *pSolid = std::get_if<MapSolid_t>( &Object.Data );

                                          return pSolid && pSolid->Header.iVISGroupID == 0;
                                      } ) )
            {
                if ( Document.Brushes().size() > MAX_MAP_OBJECTS || Objects.size() > MAX_MAP_OBJECTS - Document.Brushes().size() )
                    return {};

                auto Edit = Document.BeginEdit();
                const auto Batch = bGroupObjects && Objects.size() > 1 ? std::optional<std::size_t>{ 0 } : std::nullopt;

                for ( auto &Object : Objects )
                    if ( !Edit.AddWorldSolid( std::get<MapSolid_t>( std::move( Object.Data ) ), Batch ) )
                        return {};

                return Document.Commit( Edit );
            }

            auto Metadata = MetadataWithLooseBrushes( Document );

            if ( pChangedSource )
            {
                std::vector<MapEntity_t *> Entities;
                CollectEntities( Metadata.Objects, Entities );
                const auto SourceValue = std::ranges::find( Entities, pChangedSource->ID, &MapEntity_t::ID );

                if ( SourceValue == Entities.end() )
                    return {};

                ( *SourceValue )->Properties = pChangedSource->Properties;
            }

            if ( bGroupObjects && Objects.size() > 1 )
            {
                Metadata.Objects.emplace_back( MapGroup_t{ MapObjectHeader_t::ForNewGroup( Document.Version().iRevision + 1 ),
                                                           std::move( Objects ) } );
            }
            else
            {
                Metadata.Objects.insert( Metadata.Objects.end(), std::make_move_iterator( Objects.begin() ),
                                         std::make_move_iterator( Objects.end() ) );
            }

            auto Edit = Document.BeginEdit();
            Edit.SetMetadata( std::move( Metadata ) );

            return Document.Commit( Edit );
        }
    }

    MapFile_t CapturePrefab( const CDocument &Document, const std::set<ObjectID_t> &SelectedBrushes,
                             const std::set<EntityId> &SelectedPoints )
    {
        auto ResultValue = CaptureSelection( Document, SelectedBrushes, SelectedPoints );
        ClearEditorFields( ResultValue.Objects );

        return ResultValue;
    }

    std::optional<EditResult> DuplicateSelection( CDocument &Document, const std::set<ObjectID_t> &Brushes,
                                                  const std::set<EntityId> &Points, const BrushTransform_t &Transform,
                                                  bool bTextureLock, bool bKeepGroups, const EntityLinkSchema &fnSchema, const ManagerKeyResolver &fnManagerKey )
    {
        auto SelectionValue = CaptureSelection( Document, Brushes, Points );

        if ( SelectionValue.Objects.empty() || !TransformPrefab( SelectionValue.Objects, Transform, bTextureLock ) )
            return {};

        if ( !bKeepGroups )
        {
            std::vector<MapObject_t> Detached;
            FlattenGroups( Detached, SelectionValue.Objects, 0 );
            SelectionValue.Objects = std::move( Detached );
        }

        std::vector<MapEntity_t *> Copies;
        CollectEntities( SelectionValue.Objects, Copies );

        if ( Copies.empty() )
            return InsertObjects( Document, std::move( SelectionValue.Objects ), false );

        if ( Brushes.empty() && Points.size() == 1 && Copies.size() == 1 && !PathLinkKey( *Copies.front() ).empty() )
        {
            CEntityNameAllocator Names( ReservedEntityNames( Document, fnSchema ) );
            auto SourceValue = *Document.FindEntity( *Points.begin() );
            std::string strSourceName( EntityProperty( SourceValue, "targetname" ) );

            if ( strSourceName.empty() )
            {
                strSourceName = Names.Next( SourceValue.strClassName + "00" );
                AssignEntityProperty( SourceValue, "targetname", strSourceName );
            }

            const auto strName = Names.Next( std::move( strSourceName ) );
            AssignEntityProperty( *Copies.front(), "targetname", strName );
            AssignEntityProperty( SourceValue, PathLinkKey( SourceValue ), strName );

            return InsertObjects( Document, std::move( SelectionValue.Objects ), false, &SourceValue );
        }

        std::map<std::string, std::vector<MapEntity_t *>> Destinations;
        std::set<MapEntity_t *> Network;

        for ( auto pEntity : Copies )
            for ( const auto &[strKey, strValue] : pEntity->Properties )
                if ( !strValue.empty() && GetEntityLinkRole( *pEntity, strKey, fnSchema ) == EntityLinkRole::Name )
                    Destinations[FoldedEntityName( strValue )].push_back( pEntity );

        for ( auto pEntity : Copies )
        {
            if ( !PathLinkKey( *pEntity ).empty() )
                Network.insert( pEntity );

            for ( const auto &[strKey, strValue] : pEntity->Properties )
            {
                auto Target = fnManagerKey ? fnManagerKey( *pEntity, strKey ) : ManagerTargetName( *pEntity, strKey );

                if ( !Target && GetEntityLinkRole( *pEntity, strKey, fnSchema ) == EntityLinkRole::Target )
                    Target = strValue;

                if ( !Target || !IsLiteralEntityName( *Target ) )
                    continue;

                if ( const auto Found = Destinations.find( FoldedEntityName( *Target ) ); Found != Destinations.end() )
                {
                    Network.insert( pEntity );
                    Network.insert( Found->second.begin(), Found->second.end() );
                }
            }
        }

        if ( Network.empty() )
            return InsertObjects( Document, std::move( SelectionValue.Objects ), false );

        CEntityNameAllocator Names( ReservedLinkNames( Document, fnSchema, fnManagerKey ) );

        if ( !RemapEntityLinks( Copies, Names, fnSchema, &Network, fnManagerKey ) )
            return {};

        return InsertObjects( Document, std::move( SelectionValue.Objects ), false );
    }

    namespace
    {
        void IncludeBounds( std::optional<Bounds_t> &Bounds, const Bounds_t &Part )
        {
            if ( !IsFinite( Part.vecMins ) || !IsFinite( Part.vecMaxs ) )
                return;

            if ( !Bounds )
            {
                Bounds = Part;

                return;
            }

            for ( auto pAxis : { &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ } )
            {
                Bounds->vecMins.*pAxis = std::min( Bounds->vecMins.*pAxis, Part.vecMins.*pAxis );
                Bounds->vecMaxs.*pAxis = std::max( Bounds->vecMaxs.*pAxis, Part.vecMaxs.*pAxis );
            }
        }

        void IncludeSolid( std::optional<Bounds_t> &Bounds, const MapSolid_t &Solid )
        {
            if ( const auto *pBrush = std::get_if<CBrush>( &Solid.Geometry ) )
                IncludeBounds( Bounds, pBrush->Bounds() );
        }

        void IncludeObjects( std::optional<Bounds_t> &Bounds, std::span<const MapObject_t> Objects, const PrefabPointBounds &fnPointBounds )
        {
            for ( const auto &Object : Objects )
            {
                if ( const auto *pSolid = std::get_if<MapSolid_t>( &Object.Data ) )
                {
                    IncludeSolid( Bounds, *pSolid );

                    continue;
                }

                if ( const auto *pGroup = std::get_if<MapGroup_t>( &Object.Data ) )
                {
                    IncludeObjects( Bounds, pGroup->Objects, fnPointBounds );

                    continue;
                }

                const auto &Entity = std::get<MapEntity_t>( Object.Data );

                if ( Entity.IsPoint() )
                {
                    if ( const auto Origin = EntityOrigin( Entity ) )
                        IncludeBounds( Bounds, fnPointBounds ? fnPointBounds( Entity ) : Bounds_t{ *Origin, *Origin } );
                }
                else
                {
                    for ( const auto &Solid : Entity.Solids )
                        IncludeSolid( Bounds, Solid );
                }
            }
        }

        bool CountPasteObjects( const std::vector<MapObject_t> &Objects, std::size_t &nObjects, std::size_t &nProperties, std::size_t iDepth )
        {
            if ( iDepth > MAX_MAP_GROUP_DEPTH || Objects.size() > MAX_MAP_OBJECTS - nObjects )
                return false;

            nObjects += Objects.size();

            for ( const auto &Object : Objects )
            {
                if ( const auto pGroup = std::get_if<MapGroup_t>( &Object.Data ) )
                {
                    if ( !CountPasteObjects( pGroup->Objects, nObjects, nProperties, iDepth + 1 ) )
                        return false;
                }
                else if ( const auto pEntity = std::get_if<MapEntity_t>( &Object.Data ) )
                {
                    if ( pEntity->Solids.size() > MAX_MAP_OBJECTS - nObjects || pEntity->Properties.size() > MAX_MAP_PROPERTIES - nProperties )
                        return false;

                    nObjects += pEntity->Solids.size();
                    nProperties += pEntity->Properties.size();
                }
            }

            return true;
        }
    }

    std::optional<Bounds_t> PrefabBounds( const MapFile_t &Map, const PrefabPointBounds &fnPointBounds )
    {
        std::optional<Bounds_t> Bounds;
        IncludeObjects( Bounds, Map.Objects, fnPointBounds );

        return Bounds;
    }

    std::optional<Vec3> FirstPasteCenter( const Bounds_t &Bounds, const PasteSettings_t &Settings, Vec3 vecViewportCenter )
    {
        const auto vecCenter = ( Bounds.vecMins + Bounds.vecMaxs ) * 0.5;

        switch ( Settings.Placement )
        {
        case PastePlacement::Original:
            return vecCenter + Settings.vecOffset;

        case PastePlacement::Viewport:
            // Peter: The legacy viewport placement anchors the maximum corner on the first step.
            return vecViewportCenter - ( Bounds.vecMaxs - vecCenter );

        case PastePlacement::WorldOrigin:
            return Settings.vecOffset;

        case PastePlacement::SelectionCenter:
            if ( Settings.SelectionCenter )
                return *Settings.SelectionCenter + Settings.vecOffset;

            break;
        }

        return {};
    }

    std::optional<EditResult> PastePrefabCopies( CDocument &Document, MapFile_t SourceValue, const PasteSettings_t &Settings,
                                                 Vec3 vecViewportCenter, const PrefabPointBounds &fnPointBounds, bool bGeometryOnly )
    {
        if ( Settings.iCopies <= 0 || !IsFinite( vecViewportCenter ) || !IsFinite( Settings.vecOffset ) || !IsFinite( Settings.angRotation ) )
            return {};

        const auto nCopies = std::size_t( Settings.iCopies );
        const bool bEach = Settings.Grouping == PasteGrouping::Each && SourceValue.Objects.size() > 1;
        const bool bAll = Settings.Grouping == PasteGrouping::All && ( nCopies > 1 || SourceValue.Objects.size() > 1 );
        std::size_t nObjects = bEach ? 1 : 0;
        std::size_t nProperties = 0;

        if ( !CountPasteObjects( SourceValue.Objects, nObjects, nProperties, bEach || bAll ? 1 : 0 ) ||
             nObjects > ( MAX_MAP_OBJECTS - ( bAll ? 1 : 0 ) ) / nCopies || nProperties > MAX_MAP_PROPERTIES / nCopies )
            return {};

        const auto Bounds = PrefabBounds( SourceValue, fnPointBounds );

        if ( !Bounds )
            return {};

        const auto vecPivot = ( Bounds->vecMins + Bounds->vecMaxs ) * 0.5;
        const auto FirstCenter = FirstPasteCenter( *Bounds, Settings, vecViewportCenter );

        if ( !FirstCenter || !IsFinite( *FirstCenter ) || !IsFinite( vecPivot ) || !UseClipboardTextureOrigin( SourceValue, vecPivot ) )
            return {};

        ClearEditorFields( SourceValue.Objects );
        std::optional<CEntityNameAllocator> Names;

        if ( Settings.bKeepInternalConnections )
        {
            auto Reserved = ReservedLinkNames( Document, Settings.fnSchema, Settings.fnManagerKey );

            VisitMapEntities( SourceValue.Objects, [&]( const MapEntity_t &Entity )
                              {
                                  ReserveEntityLinks( Reserved, Entity, Settings.fnSchema, Settings.fnManagerKey );

                                  return true;
                              } );

            Names.emplace( std::move( Reserved ) );
        }

        const Vec3 angAngles{ Settings.angRotation.dblX, -Settings.angRotation.dblY, Settings.angRotation.dblZ };
        std::vector<MapObject_t> Placed;
        Placed.reserve( ( bEach ? 1 : SourceValue.Objects.size() ) * nCopies );

        for ( std::size_t iCopy = 0; iCopy < nCopies; ++iCopy )
        {
            const auto angStep = angAngles * double( iCopy + 1 );
            const auto vecDelta = *FirstCenter - vecPivot + Settings.vecOffset * double( iCopy );

            if ( !IsFinite( angStep ) || !IsFinite( vecDelta ) )
                return {};

            const auto Rotation = BrushTransform_t::Rotation( angStep, vecPivot );
            const auto Transform = Rotation.Then( BrushTransform_t::Translation( vecDelta ) );
            auto Objects = SourceValue.Objects;

            const bool bTurn = Rotation.vecXAxis != Vec3{ 1, 0, 0 } || Rotation.vecYAxis != Vec3{ 0, 1, 0 };

            if ( !TransformPrefab( Objects, Transform, true, bTurn ) )
                return {};

            if ( Names )
            {
                std::vector<MapEntity_t *> Copies;
                CollectEntities( Objects, Copies );

                if ( !RemapEntityLinks( Copies, *Names, Settings.fnSchema, nullptr, Settings.fnManagerKey ) )
                    return {};
            }

            if ( bEach )
                Placed.emplace_back( MapGroup_t{ MapObjectHeader_t::ForNewGroup( Document.Version().iRevision + iCopy + 1 ), std::move( Objects ) } );
            else
                Placed.insert( Placed.end(), std::make_move_iterator( Objects.begin() ), std::make_move_iterator( Objects.end() ) );
        }

        if ( bGeometryOnly && std::ranges::all_of( Placed, []( const MapObject_t &Object )
                                                   {
                                                       return std::holds_alternative<MapSolid_t>( Object.Data );
                                                   } ) )
        {
            auto Edit = Document.BeginEdit();
            const auto Group = bAll ? std::optional<std::size_t>{ 0 } : std::nullopt;

            for ( auto &Object : Placed )
                Edit.Add( std::move( std::get<CBrush>( std::get<MapSolid_t>( Object.Data ).Geometry ) ), Group );

            return Document.Commit( Edit );
        }

        return InsertObjects( Document, std::move( Placed ), bAll );
    }

    std::optional<MapFile_t> TransformPrefabMap( MapFile_t Prefab, const BrushTransform_t &Transform, bool bTextureLock )
    {
        if ( !PrefabBounds( Prefab ) || !TransformPrefab( Prefab.Objects, Transform, bTextureLock ) )
            return {};

        ClearEditorFields( Prefab.Objects );

        return Prefab;
    }

    std::optional<EditResult> InsertPrefab( CDocument &Document, MapFile_t Prefab, const BrushTransform_t &Transform,
                                            bool bTextureLock, bool bGroupObjects )
    {
        auto Placed = TransformPrefabMap( std::move( Prefab ), Transform, bTextureLock );

        if ( !Placed )
            return {};

        return InsertObjects( Document, std::move( Placed->Objects ), bGroupObjects );
    }
}
