#include "map_path_camera.h"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <string_view>
#include <utility>

namespace pble
{
    namespace
    {
        constexpr std::size_t RMF_PATH_NAME_LIMIT = 127;
        constexpr float CAMERA_VERSION = 0.2f;
        constexpr std::uint32_t WAIT_FOR_RETRIGGER_FLAG = 1;

        char AsciiLower( char iValue )
        {
            return iValue >= 'A' && iValue <= 'Z' ? static_cast<char>( iValue + ( 'a' - 'A' ) ) : iValue;
        }

        bool MatchesKey( std::string_view strValue, std::string_view strLowerKey )
        {
            return std::ranges::equal( strValue, strLowerKey, []( char iLeft, char iRight )
                                       {
                                           return AsciiLower( iLeft ) == iRight;
                                       } );
        }

        bool ValidName( std::string_view strName )
        {
            return !strName.empty() && strName.size() <= RMF_PATH_NAME_LIMIT &&
                   std::ranges::any_of( strName, []( char iValue )
                                        {
                                            return iValue != ' ';
                                        } ) &&
                   std::ranges::none_of( strName, []( unsigned char iCh )
                                         {
                                             return iCh < 32 || iCh == 127 || iCh == '"';
                                         } );
        }

        bool ValidPathSettings( std::string_view strName, std::string_view strClassName, std::int32_t iTopology )
        {
            return ValidName( strName ) && ValidName( strClassName ) && strClassName.find( ' ' ) == std::string_view::npos &&
                   !MatchesKey( strClassName, "worldspawn" ) && iTopology >= static_cast<std::int32_t>( MapPathTopology::OneWay ) &&
                   iTopology <= static_cast<std::int32_t>( MapPathTopology::PingPong );
        }

        bool ValidPosition( Vec3 vecPosition )
        {
            const auto fnRepresentable = []( double dblCoordinate )
            {
                constexpr double RMF_POSITION_DRIFT = 1.0 / 128;

                if ( std::abs( dblCoordinate ) > std::numeric_limits<float>::max() )
                    return false;

                const auto flStored = static_cast<float>( dblCoordinate );

                return ( dblCoordinate == 0 || flStored != 0 ) && std::abs( dblCoordinate - flStored ) <= RMF_POSITION_DRIFT;
            };

            return IsFinite( vecPosition ) && fnRepresentable( vecPosition.dblX ) && fnRepresentable( vecPosition.dblY ) && fnRepresentable( vecPosition.dblZ );
        }

        bool ValidCamera( const MapCamera_t &Camera )
        {
            if ( !ValidPosition( Camera.vecEye ) || !ValidPosition( Camera.vecTarget ) )
                return false;

            const auto fnDifferent = []( double dblA, double dblB )
            {
                return static_cast<float>( dblA ) != static_cast<float>( dblB );
            };

            return fnDifferent( Camera.vecEye.dblX, Camera.vecTarget.dblX ) || fnDifferent( Camera.vecEye.dblY, Camera.vecTarget.dblY ) ||
                   fnDifferent( Camera.vecEye.dblZ, Camera.vecTarget.dblZ );
        }

        template <typename Change>
        std::optional<EditResult> ChangeRMF( CDocument &Document, Change fnChange )
        {
            auto Edit = Document.BeginEdit();
            auto Metadata = Document.Metadata();

            if ( !fnChange( Metadata.RMF ) )
                return {};

            Edit.SetMetadata( std::move( Metadata ) );

            return Document.Commit( Edit );
        }

        MapPath_t *FindPath( std::optional<MapRMFData_t> &RMF, std::size_t iPath )
        {
            return RMF && iPath < RMF->Paths.size() ? &RMF->Paths[iPath] : nullptr;
        }

        MapCameras_t *FindCameraSet( std::optional<MapRMFData_t> &RMF, std::size_t iIndex )
        {
            return RMF && RMF->Cameras && iIndex < RMF->Cameras->Cameras.size() ? &*RMF->Cameras : nullptr;
        }

        bool RoomForNodes( std::span<const MapPath_t> Paths, std::size_t iAdditional )
        {
            auto iRemaining = MAX_MAP_OBJECTS - iAdditional;

            for ( const auto &Path : Paths )
            {
                if ( Path.Nodes.size() > iRemaining )
                    return false;

                iRemaining -= Path.Nodes.size();
            }

            return true;
        }

        bool RemoveNodeProperty( MapPathNode_t &Node, std::string_view strLowerKey )
        {
            return std::erase_if( Node.Properties, [&]( const auto &Property )
                                  {
                                      return MatchesKey( Property.first, strLowerKey );
                                  } ) != 0;
        }

        bool ReplaceNodeName( MapPathNode_t &Node, std::string strName )
        {
            const auto bClearedLegacyName = RemoveNodeProperty( Node, "targetname" );

            if ( Node.strNameOverride == strName && !bClearedLegacyName )
                return false;

            Node.strNameOverride = std::move( strName );

            return true;
        }

        auto LastNodeProperty( auto &Properties, std::string_view strLowerKey )
        {
            return std::find_if( Properties.rbegin(), Properties.rend(), [&]( const auto &Property )
                                 {
                                     return MatchesKey( Property.first, strLowerKey );
                                 } );
        }

        std::int64_t NodeInteger( const MapPathNode_t &Node, std::string_view strLowerKey,
                                  std::int64_t iMaximum = std::numeric_limits<std::int32_t>::max() )
        {
            const auto Property = LastNodeProperty( Node.Properties, strLowerKey );

            if ( Property == Node.Properties.rend() )
                return 0;

            constexpr std::string_view WHITESPACE = " \t\r\n\v\f";
            std::string_view strValue = Property->second;
            const auto iFirst = strValue.find_first_not_of( WHITESPACE );

            if ( iFirst == std::string_view::npos )
                return 0;

            strValue = strValue.substr( iFirst, strValue.find_last_not_of( WHITESPACE ) - iFirst + 1 );

            if ( strValue.front() == '+' )
            {
                strValue.remove_prefix( 1 );

                if ( strValue.empty() || strValue.front() == '-' )
                    return 0;
            }

            const auto *pszLast = strValue.data() + strValue.size();
            std::int64_t nNumber{};
            const auto Parsed = std::from_chars( strValue.data(), pszLast, nNumber );

            if ( Parsed.ec != std::errc{} || Parsed.ptr != pszLast ||
                 nNumber < std::numeric_limits<std::int32_t>::min() || nNumber > iMaximum )
                return 0;

            return nNumber;
        }

        std::uint32_t NodeSpawnFlags( const MapPathNode_t &Node )
        {
            return static_cast<std::uint32_t>( NodeInteger( Node, "spawnflags", std::numeric_limits<std::uint32_t>::max() ) );
        }

        void SetNodeInteger( MapPathNode_t &Node, std::string_view strLowerKey, std::int32_t nNumber )
        {
            auto Property = LastNodeProperty( Node.Properties, strLowerKey );

            if ( Property == Node.Properties.rend() )
                Node.Properties.emplace_back( strLowerKey, std::to_string( nNumber ) );
            else
                Property->second = std::to_string( nNumber );
        }

        bool PathPropertiesFit( const CDocument &Document, const MapRMFData_t &RMF )
        {
            auto nCount = Document.Metadata().WorldProperties.size();

            for ( const auto &[ID, pEntity] : Document.Entities() )
                nCount += pEntity->Properties.size();

            for ( const auto &Path : RMF.Paths )
                for ( const auto &Node : Path.Nodes )
                {
                    nCount += Node.Properties.size();

                    if ( nCount > MAX_MAP_PROPERTIES )
                        return false;
                }

            return true;
        }

        std::vector<MapPathNode_t>::iterator FindNode( MapPath_t &Path, std::int32_t iNode )
        {
            return std::ranges::find( Path.Nodes, iNode, &MapPathNode_t::iIndex );
        }

        std::string Folded( std::string_view strValue )
        {
            std::string strResult( strValue );
            std::ranges::transform( strResult, strResult.begin(), AsciiLower );

            return strResult;
        }

        class CTargetNames
        {
        public:
            bool Reserve( std::string_view strName )
            {
                return m_Names.insert( Folded( strName ) ).second;
            }

            bool Contains( std::string_view strName ) const
            {
                return m_Names.contains( Folded( strName ) );
            }

            void ReserveProperties( std::span<const MapProperties::value_type> Properties )
            {
                for ( const auto &[strKey, strValue] : Properties )
                    if ( MatchesKey( strKey, "targetname" ) && !strValue.empty() )
                        Reserve( strValue );
            }

            std::string Assign( std::string strBase )
            {
                if ( Reserve( strBase ) )
                    return strBase;

                auto &iNext = m_Suffixes.try_emplace( Folded( strBase ), 2 ).first->second;

                for ( ;; )
                {
                    auto strCandidate = strBase + '_' + std::to_string( iNext++ );

                    if ( Reserve( strCandidate ) )
                        return strCandidate;
                }
            }

        private:
            std::set<std::string> m_Names;
            std::map<std::string, std::size_t> m_Suffixes;
        };

        CTargetNames ReservedTargetNames( std::span<const MapEntity_t *const> OrdinaryEntities,
                                          std::span<const MapProperties::value_type> WorldProperties )
        {
            CTargetNames Names;
            Names.ReserveProperties( WorldProperties );

            for ( const auto *pEntity : OrdinaryEntities )
                if ( pEntity )
                    Names.ReserveProperties( pEntity->Properties );

            return Names;
        }

        std::set<std::string> DanglingTargetReferences( const CTargetNames &Names, std::span<const MapEntity_t> PathEntities,
                                                        std::span<const MapEntity_t *const> OrdinaryEntities,
                                                        std::span<const MapProperties::value_type> WorldProperties )
        {
            std::set<std::string> Targets;
            const auto fnCollect = [&]( std::span<const MapProperties::value_type> Properties )
            {
                for ( const auto &[strKey, strValue] : Properties )
                {
                    const bool bRefersToTarget = MatchesKey( strKey, "target" ) || MatchesKey( strKey, "killtarget" ) ||
                                                 MatchesKey( strKey, "altpath" ) || MatchesKey( strKey, "master" );

                    if ( bRefersToTarget && !strValue.empty() && !Names.Contains( strValue ) )
                        Targets.insert( Folded( strValue ) );
                }
            };

            fnCollect( WorldProperties );

            for ( const auto *pEntity : OrdinaryEntities )
                if ( pEntity )
                    fnCollect( pEntity->Properties );

            for ( const auto &Entity : PathEntities )
                fnCollect( Entity.Properties );

            return Targets;
        }

        std::optional<std::string_view> RequestedName( const MapPathNode_t &Node )
        {
            std::string_view strName = Node.strNameOverride;

            for ( const auto &[strKey, strValue] : Node.Properties )
            {
                if ( MatchesKey( strKey, "targetname" ) && !strValue.empty() )
                {
                    if ( !strName.empty() && strName != strValue )
                        return {};

                    strName = strValue;
                }
            }

            if ( !strName.empty() && !ValidName( strName ) )
                return {};

            return strName;
        }

        std::string BaseTargetName( const MapPath_t &Path, std::size_t nNumber )
        {
            if ( nNumber == 0 )
                return Path.strName;

            return Path.strName + ( nNumber < 10 ? "0" : "" ) + std::to_string( nNumber );
        }

        struct RouteNode_t
        {
            const MapPathNode_t *pSource;
            std::string strName;
            bool bReturning;
        };

        std::size_t ReturnNodeCount( const MapPath_t &Path )
        {
            const auto nCount = Path.Nodes.size();

            return Path.iType == static_cast<std::int32_t>( MapPathTopology::PingPong ) && nCount > 2 ? nCount - 2 : 0;
        }

        enum class RouteNaming
        {
            UnnamedOrder,
            NodeIndex
        };

        std::vector<RouteNode_t> MakeRoute( const MapPath_t &Path, std::span<const std::string_view> Overrides,
                                            CTargetNames &Names, RouteNaming Naming )
        {
            std::vector<RouteNode_t> Route;
            const auto iReturning = ReturnNodeCount( Path );
            Route.reserve( Path.Nodes.size() + iReturning );
            std::size_t iNextUnnamed{};

            for ( std::size_t iPosition = 0; iPosition < Path.Nodes.size(); ++iPosition )
            {
                const auto &SourceValue = Path.Nodes[iPosition];
                auto strName = std::string( Overrides[iPosition] );

                if ( strName.empty() )
                {
                    const auto nNumber = Naming == RouteNaming::UnnamedOrder ? iNextUnnamed++ : static_cast<std::size_t>( SourceValue.iIndex );
                    strName = Names.Assign( BaseTargetName( Path, nNumber ) );
                }

                Route.push_back( { &SourceValue, std::move( strName ), false } );
            }

            for ( auto iPosition = iReturning; iPosition > 0; --iPosition )
            {
                auto strName = Names.Assign( Route[iPosition].strName + "_return" );
                Route.push_back( { &Path.Nodes[iPosition], std::move( strName ), true } );
            }

            return Route;
        }

        std::optional<std::size_t> AppendNodeProperties( MapProperties &ResultValue, const RouteNode_t &Node, std::string_view strClassName,
                                                         std::string_view strNext )
        {
            std::optional<std::string_view> Origin;

            for ( const auto &Entry : Node.pSource->Properties )
            {
                const auto &[strKey, strValue] = Entry;

                if ( MatchesKey( strKey, "classname" ) )
                {
                    if ( strValue != strClassName )
                        return {};
                }
                else if ( MatchesKey( strKey, "target" ) )
                {
                    if ( Node.bReturning || strValue.empty() )
                        continue;

                    if ( !strNext.empty() && strValue != strNext )
                        return {};

                    strNext = strValue;
                }
                else if ( MatchesKey( strKey, "origin" ) )
                {
                    if ( Origin && *Origin != strValue )
                        return {};

                    Origin = strValue;
                }
                else if ( !MatchesKey( strKey, "targetname" ) )
                {
                    ResultValue.push_back( Entry );
                }
            }

            if ( Origin )
                ResultValue.emplace_back( "origin", *Origin );

            ResultValue.emplace_back( "targetname", Node.strName );

            if ( !strNext.empty() )
                ResultValue.emplace_back( "target", strNext );

            return ResultValue.size() + ( Origin ? 1 : 2 );
        }

        MapPathExportError_t PathError( const MapPath_t &Path, std::string_view strDescription )
        {
            return { "RMF path objects include '" + Path.strName + "', which " + std::string( strDescription ) + "." };
        }
    }

    std::optional<EditResult> AddMapPath( CDocument &Document, MapPathSettings_t Settings, Vec3 vecStart, Vec3 vecEnd )
    {
        const auto iTopology = static_cast<std::int32_t>( Settings.Topology );

        if ( !ValidPathSettings( Settings.strName, Settings.strClassName, iTopology ) || !ValidPosition( vecStart ) || !ValidPosition( vecEnd ) )
            return {};

        return ChangeRMF( Document, [&]( std::optional<MapRMFData_t> &RMF )
                          {
                              if ( !RMF )
                                  RMF.emplace();

                              if ( RMF->Paths.size() >= MAX_MAP_OBJECTS || !RoomForNodes( RMF->Paths, 2 ) )
                                  return false;

                              RMF->Paths.push_back( { std::move( Settings.strName ), std::move( Settings.strClassName ), iTopology, { { vecStart, 1, {}, {} }, { vecEnd, 2, {}, {} } } } );

                              return true;
                          } );
    }

    std::optional<EditResult> SetMapPathSettings( CDocument &Document, std::size_t iPath, MapPathSettings_t Settings )
    {
        const auto iTopology = static_cast<std::int32_t>( Settings.Topology );

        if ( !ValidPathSettings( Settings.strName, Settings.strClassName, iTopology ) )
            return {};

        return ChangeRMF( Document, [&]( std::optional<MapRMFData_t> &RMF )
                          {
                              auto *pCurrent = FindPath( RMF, iPath );

                              if ( !pCurrent )
                                  return false;

                              if ( pCurrent->strClassName != Settings.strClassName )
                                  for ( auto &Node : pCurrent->Nodes )
                                      RemoveNodeProperty( Node, "classname" );

                              pCurrent->strName = std::move( Settings.strName );
                              pCurrent->strClassName = std::move( Settings.strClassName );
                              pCurrent->iType = iTopology;

                              return true;
                          } );
    }

    std::optional<EditResult> InsertMapPathNode( CDocument &Document, std::size_t iPath, std::int32_t iAfterNode, Vec3 vecPosition )
    {
        if ( iAfterNode < 0 || !ValidPosition( vecPosition ) )
            return {};

        return ChangeRMF( Document, [&]( std::optional<MapRMFData_t> &RMF )
                          {
                              auto *pCurrent = FindPath( RMF, iPath );

                              if ( !pCurrent || !RoomForNodes( RMF->Paths, 1 ) )
                                  return false;

                              auto &Nodes = pCurrent->Nodes;
                              auto Where = Nodes.begin();

                              if ( iAfterNode != 0 )
                              {
                                  const auto Previous = FindNode( *pCurrent, iAfterNode );

                                  if ( Previous == Nodes.end() )
                                      return false;

                                  Where = std::next( Previous );
                              }

                              std::int32_t iLastIndex{};

                              for ( const auto &Node : Nodes )
                                  iLastIndex = std::max( iLastIndex, Node.iIndex );

                              if ( iLastIndex == std::numeric_limits<std::int32_t>::max() )
                                  return false;

                              Nodes.insert( Where, { vecPosition, iLastIndex + 1, {}, {} } );

                              return true;
                          } );
    }

    std::optional<EditResult> MoveMapPathNode( CDocument &Document, std::size_t iPath, std::int32_t iNode, Vec3 vecPosition )
    {
        if ( iNode <= 0 || !ValidPosition( vecPosition ) )
            return {};

        return ChangeRMF( Document, [&]( std::optional<MapRMFData_t> &RMF )
                          {
                              auto *pCurrent = FindPath( RMF, iPath );

                              if ( !pCurrent )
                                  return false;

                              const auto Selected = FindNode( *pCurrent, iNode );

                              if ( Selected == pCurrent->Nodes.end() || Selected->vecPosition == vecPosition )
                                  return false;

                              Selected->vecPosition = vecPosition;
                              RemoveNodeProperty( *Selected, "origin" );

                              return true;
                          } );
    }

    std::optional<EditResult> SetMapPathNodeName( CDocument &Document, std::size_t iPath, std::int32_t iNode, std::string strName )
    {
        if ( iNode <= 0 || ( !strName.empty() && !ValidName( strName ) ) )
            return {};

        return ChangeRMF( Document, [&]( std::optional<MapRMFData_t> &RMF )
                          {
                              auto *pCurrent = FindPath( RMF, iPath );

                              if ( !pCurrent )
                                  return false;

                              const auto Selected = FindNode( *pCurrent, iNode );

                              if ( Selected == pCurrent->Nodes.end() )
                                  return false;

                              return ReplaceNodeName( *Selected, std::move( strName ) );
                          } );
    }

    MapPathNodeSettings_t MapPathNodeSettings( const MapPathNode_t &Node )
    {
        auto strName = Node.strNameOverride;

        if ( strName.empty() )
        {
            const auto LegacyName = std::ranges::find_if( Node.Properties, []( const auto &Property )
                                                          {
                                                              return MatchesKey( Property.first, "targetname" ) && !Property.second.empty();
                                                          } );

            if ( LegacyName != Node.Properties.end() )
                strName = LegacyName->second;
        }

        return { std::move( strName ), static_cast<std::int32_t>( NodeInteger( Node, "speed" ) ),
                 static_cast<std::int32_t>( NodeInteger( Node, "yawspeed" ) ),
                 static_cast<std::int32_t>( NodeInteger( Node, "wait" ) ), ( NodeSpawnFlags( Node ) & WAIT_FOR_RETRIGGER_FLAG ) != 0 };
    }

    std::optional<EditResult> SetMapPathNodeSettings( CDocument &Document, std::size_t iPath, std::int32_t iNode,
                                                      MapPathNodeSettings_t Settings )
    {
        if ( iNode <= 0 )
            return {};

        return ChangeRMF( Document, [&]( std::optional<MapRMFData_t> &RMF )
                          {
                              auto *pCurrent = FindPath( RMF, iPath );

                              if ( !pCurrent )
                                  return false;

                              const auto Selected = FindNode( *pCurrent, iNode );

                              if ( Selected == pCurrent->Nodes.end() )
                                  return false;

                              const auto Previous = MapPathNodeSettings( *Selected );

                              if ( Settings == Previous || ( Settings.strName != Previous.strName && !Settings.strName.empty() && !ValidName( Settings.strName ) ) )
                                  return false;

                              const auto nPropertyCount = Selected->Properties.size();

                              if ( Settings.strName != Previous.strName )
                                  ReplaceNodeName( *Selected, std::move( Settings.strName ) );

                              if ( Settings.iSpeed != Previous.iSpeed )
                                  SetNodeInteger( *Selected, "speed", Settings.iSpeed );

                              if ( Settings.iYawSpeed != Previous.iYawSpeed )
                                  SetNodeInteger( *Selected, "yawspeed", Settings.iYawSpeed );

                              if ( Settings.iWait != Previous.iWait )
                                  SetNodeInteger( *Selected, "wait", Settings.iWait );

                              if ( Settings.bWaitForRetrigger != Previous.bWaitForRetrigger )
                              {
                                  const auto iFlags = NodeSpawnFlags( *Selected );
                                  const auto iUpdated = Settings.bWaitForRetrigger ? iFlags | WAIT_FOR_RETRIGGER_FLAG : iFlags & ~WAIT_FOR_RETRIGGER_FLAG;
                                  SetNodeInteger( *Selected, "spawnflags", std::bit_cast<std::int32_t>( iUpdated ) );
                              }

                              return Selected->Properties.size() <= nPropertyCount || PathPropertiesFit( Document, *RMF );
                          } );
    }

    std::optional<EditResult> RemoveMapPathNode( CDocument &Document, std::size_t iPath, std::int32_t iNode )
    {
        if ( iNode <= 0 )
            return {};

        return ChangeRMF( Document, [&]( std::optional<MapRMFData_t> &RMF )
                          {
                              auto *pCurrent = FindPath( RMF, iPath );

                              if ( !pCurrent )
                                  return false;

                              const auto Selected = FindNode( *pCurrent, iNode );

                              if ( Selected == pCurrent->Nodes.end() )
                                  return false;

                              pCurrent->Nodes.erase( Selected );

                              if ( pCurrent->Nodes.empty() )
                                  RMF->Paths.erase( RMF->Paths.begin() + static_cast<std::ptrdiff_t>( iPath ) );

                              return true;
                          } );
    }

    std::optional<EditResult> RemoveMapPath( CDocument &Document, std::size_t iPath )
    {
        return ChangeRMF( Document, [&]( std::optional<MapRMFData_t> &RMF )
                          {
                              if ( !FindPath( RMF, iPath ) )
                                  return false;

                              RMF->Paths.erase( RMF->Paths.begin() + static_cast<std::ptrdiff_t>( iPath ) );

                              return true;
                          } );
    }

    std::optional<EditResult> AddMapCamera( CDocument &Document, Vec3 vecEye, Vec3 vecTarget )
    {
        if ( !ValidCamera( { vecEye, vecTarget } ) )
            return {};

        return ChangeRMF( Document, [&]( std::optional<MapRMFData_t> &RMF )
                          {
                              if ( !RMF )
                                  RMF.emplace();

                              if ( !RMF->Cameras )
                                  RMF->Cameras = MapCameras_t{ CAMERA_VERSION, -1, {} };

                              auto &Current = *RMF->Cameras;

                              if ( Current.Cameras.size() >= MAX_MAP_OBJECTS )
                                  return false;

                              Current.iActive = static_cast<std::int32_t>( Current.Cameras.size() );
                              Current.Cameras.push_back( { vecEye, vecTarget } );

                              return true;
                          } );
    }

    std::optional<EditResult> MoveMapCameraEndpoint( CDocument &Document, std::size_t iCamera, MapCameraEndpoint EndpointValue,
                                                     Vec3 vecPosition )
    {
        return ChangeRMF( Document, [&]( std::optional<MapRMFData_t> &RMF )
                          {
                              auto *pCurrent = FindCameraSet( RMF, iCamera );

                              if ( !pCurrent )
                                  return false;

                              auto &Target = pCurrent->Cameras[iCamera];

                              switch ( EndpointValue )
                              {
                              case MapCameraEndpoint::Eye:
                                  Target.vecEye = vecPosition;

                                  break;
                              case MapCameraEndpoint::Target:
                                  Target.vecTarget = vecPosition;

                                  break;
                              default:
                                  return false;
                              }

                              return ValidCamera( Target );
                          } );
    }

    std::optional<EditResult> RemoveMapCamera( CDocument &Document, std::size_t iCamera )
    {
        return ChangeRMF( Document, [&]( std::optional<MapRMFData_t> &RMF )
                          {
                              auto *pCurrent = FindCameraSet( RMF, iCamera );

                              if ( !pCurrent )
                                  return false;

                              pCurrent->Cameras.erase( pCurrent->Cameras.begin() + static_cast<std::ptrdiff_t>( iCamera ) );

                              if ( pCurrent->Cameras.empty() )
                              {
                                  pCurrent->iActive = -1;
                              }
                              else if ( pCurrent->iActive >= 0 )
                              {
                                  if ( iCamera < static_cast<std::size_t>( pCurrent->iActive ) )
                                      --pCurrent->iActive;

                                  pCurrent->iActive = std::min( pCurrent->iActive, static_cast<std::int32_t>( pCurrent->Cameras.size() - 1 ) );
                              }

                              return true;
                          } );
    }

    std::optional<EditResult> ActivateMapCamera( CDocument &Document, std::size_t iCamera )
    {
        return ChangeRMF( Document, [&]( std::optional<MapRMFData_t> &RMF )
                          {
                              auto *pCurrent = FindCameraSet( RMF, iCamera );

                              if ( !pCurrent || !ValidCamera( pCurrent->Cameras[iCamera] ) )
                                  return false;

                              pCurrent->iActive = static_cast<std::int32_t>( iCamera );

                              return true;
                          } );
    }

    namespace
    {
        struct PathNameAssignments_t
        {
            CTargetNames Names;
            std::vector<std::vector<std::string_view>> Overrides;
            std::size_t nEntityCount{};
            std::optional<MapPathExportError_t> ExportError;

            void RecordError( MapPathExportError_t Error )
            {
                if ( !ExportError )
                    ExportError = std::move( Error );
            }
        };

        std::variant<PathNameAssignments_t, MapPathExportError_t> PreparePathNames( std::span<const MapPath_t> Paths,
                                                                                    std::span<const MapEntity_t *const> OrdinaryEntities, std::span<const MapProperties::value_type> WorldProperties )
        {
            if ( Paths.size() > MAX_MAP_OBJECTS )
                return MapPathExportError_t{ "RMF path objects exceed the map object limit." };

            PathNameAssignments_t ResultValue{ ReservedTargetNames( OrdinaryEntities, WorldProperties ), {}, 0, {} };
            ResultValue.Overrides.resize( Paths.size() );

            for ( std::size_t iLoopIndex = 0; iLoopIndex < Paths.size(); ++iLoopIndex )
            {
                const auto &Path = Paths[iLoopIndex];

                if ( !ValidPathSettings( Path.strName, Path.strClassName, Path.iType ) )
                {
                    ResultValue.RecordError( { "RMF path objects need valid names, classes and topologies for MAP export." } );

                    continue;
                }

                const auto nCount = Path.Nodes.size();

                if ( nCount > MAX_MAP_OBJECTS - ResultValue.nEntityCount )
                {
                    ResultValue.RecordError( PathError( Path, "exceeds the map object limit" ) );

                    continue;
                }

                const auto iReturning = ReturnNodeCount( Path );

                if ( iReturning > MAX_MAP_OBJECTS - ResultValue.nEntityCount - nCount )
                {
                    ResultValue.RecordError( PathError( Path, "exceeds the map object limit with its return route" ) );

                    continue;
                }

                ResultValue.nEntityCount += nCount + iReturning;

                auto &PathOverrides = ResultValue.Overrides[iLoopIndex];
                PathOverrides.reserve( nCount );

                for ( const auto &Node : Path.Nodes )
                {
                    auto OverrideName = RequestedName( Node );

                    if ( !OverrideName )
                    {
                        ResultValue.RecordError( PathError( Path, "has an invalid or conflicting node name override" ) );
                        OverrideName = ValidName( Node.strNameOverride ) ? std::string_view( Node.strNameOverride ) : std::string_view{};
                    }

                    if ( !OverrideName->empty() && !ResultValue.Names.Reserve( *OverrideName ) )
                        ResultValue.RecordError( PathError( Path, "uses a node name override already assigned in the map" ) );

                    PathOverrides.push_back( *OverrideName );
                }
            }

            return ResultValue;
        }
    }

    MapPathNamesResult MapPathNodeNames( std::span<const MapPath_t> Paths, std::span<const MapEntity_t *const> OrdinaryEntities,
                                         std::span<const MapProperties::value_type> WorldProperties )
    {
        auto Prepared = PreparePathNames( Paths, OrdinaryEntities, WorldProperties );

        if ( const auto *pError = std::get_if<MapPathExportError_t>( &Prepared ) )
            return *pError;

        auto &Assignments = std::get<PathNameAssignments_t>( Prepared );
        std::vector<std::string> ResultValue;
        ResultValue.reserve( Assignments.nEntityCount );

        for ( std::size_t iLoopIndex = 0; iLoopIndex < Paths.size(); ++iLoopIndex )
        {
            const auto &Overrides = Assignments.Overrides[iLoopIndex];

            if ( Overrides.empty() )
                continue;

            for ( auto &Node : MakeRoute( Paths[iLoopIndex], Overrides, Assignments.Names, RouteNaming::UnnamedOrder ) )
                ResultValue.push_back( std::move( Node.strName ) );
        }

        return ResultValue;
    }

    MapPathExportResult ExpandMapPaths( std::span<const MapPath_t> Paths, std::span<const MapEntity_t *const> OrdinaryEntities,
                                        std::span<const MapProperties::value_type> WorldProperties )
    {
        auto Prepared = PreparePathNames( Paths, OrdinaryEntities, WorldProperties );

        if ( const auto *pError = std::get_if<MapPathExportError_t>( &Prepared ) )
            return *pError;

        auto &[Names, Overrides, nEntityCount, ExportError] = std::get<PathNameAssignments_t>( Prepared );

        if ( ExportError )
            return *ExportError;

        std::vector<MapEntity_t> Entities;
        Entities.reserve( nEntityCount );
        std::size_t iProperties{};

        for ( std::size_t iLoopIndex = 0; iLoopIndex < Paths.size(); ++iLoopIndex )
        {
            const auto &Path = Paths[iLoopIndex];
            std::set<std::int32_t> IndicesValue;

            for ( const auto &Node : Path.Nodes )
                if ( Node.iIndex <= 0 || !IndicesValue.insert( Node.iIndex ).second || !ValidPosition( Node.vecPosition ) )
                    return PathError( Path, "has invalid or duplicate node indices or invalid coordinates" );

            const auto Route = MakeRoute( Path, Overrides[iLoopIndex], Names, RouteNaming::UnnamedOrder );
            const bool bClosesLoop = Path.iType != static_cast<std::int32_t>( MapPathTopology::OneWay ) && Route.size() > 1;

            for ( std::size_t iNode = 0; iNode < Route.size(); ++iNode )
            {
                const auto &Entry = Route[iNode];
                std::string_view strNext;

                if ( iNode + 1 < Route.size() )
                    strNext = Route[iNode + 1].strName;
                else if ( bClosesLoop )
                    strNext = Route.front().strName;

                MapEntity_t Entity;
                Entity.strClassName = Path.strClassName;
                Entity.RMFOrigin = Entry.pSource->vecPosition;

                if ( Entry.pSource->Properties.size() > MAX_MAP_PROPERTIES )
                    return PathError( Path, "exceeds the map property limit" );

                const auto Count = AppendNodeProperties( Entity.Properties, Entry, Path.strClassName, strNext );

                if ( !Count )
                    return PathError( Path, "has node properties that conflict with its generated route" );

                if ( *Count > MAX_MAP_PROPERTIES - iProperties )
                    return PathError( Path, "exceeds the map property limit" );

                iProperties += *Count;
                Entities.push_back( std::move( Entity ) );
            }
        }

        const auto Dangling = DanglingTargetReferences( Names, Entities, OrdinaryEntities, WorldProperties );

        if ( !Dangling.empty() )
        {
            auto LegacyNames = ReservedTargetNames( OrdinaryEntities, WorldProperties );

            for ( const auto &PathOverrides : Overrides )
                for ( const auto strName : PathOverrides )
                    if ( !strName.empty() )
                        LegacyNames.Reserve( strName );

            for ( std::size_t iLoopIndex = 0; iLoopIndex < Paths.size(); ++iLoopIndex )
            {
                for ( const auto &Node : MakeRoute( Paths[iLoopIndex], Overrides[iLoopIndex], LegacyNames, RouteNaming::NodeIndex ) )
                {
                    if ( Dangling.contains( Folded( Node.strName ) ) )
                        return PathError( Paths[iLoopIndex], "no longer exports the former generated name '" + Node.strName +
                                                                 "' used by an authored target. Give its waypoint an explicit name or update the target" );
                }
            }
        }

        return Entities;
    }
}
