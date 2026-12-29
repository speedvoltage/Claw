#include "recovery_payload.h"
#include "terrain_groups.h"
#include "editor_metadata.h"
#include "source_plane.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <string_view>
#include <vector>

#include <set>

namespace claw
{

using std::array;
using std::string_view;
using std::vector;

namespace
{

static_assert( sizeof( double ) == 8 && std::numeric_limits<double>::is_iec559 );
static_assert( sizeof( float ) == 4 && std::numeric_limits<float>::is_iec559 );
static_assert( 2 * CBrush::MAX_FACES <= std::numeric_limits<std::uint16_t>::max() );
static_assert( MAX_MAP_FILE_BYTES <= std::numeric_limits<std::uint32_t>::max() );

constexpr string_view SIGNATURE{ "PWMAP\x01" };
constexpr string_view SOURCE_SIGNATURE{ "PWMAP\x02" };
constexpr string_view WIDE_SIGNATURE{ "PWMAP\x03" };
constexpr string_view REFERENCE_SIGNATURE{ "PWMAP\x04" };
constexpr string_view PRESERVED_SIGNATURE{ "PWMAP\x05" };
constexpr string_view ADJUSTMENT_SIGNATURE{ "PWMAP\x06" };
constexpr std::size_t MAX_ADJUSTMENT_BYTES = 1024;

constexpr std::size_t POINT_BYTES = 3 * sizeof( double );
constexpr std::size_t MIN_FACE_BYTES = 15 * sizeof( double ) + sizeof( std::uint32_t ) + 4;
constexpr std::size_t MIN_SOLID_BYTES = 7 + 3 + 4 * ( POINT_BYTES + MIN_FACE_BYTES );
constexpr std::size_t MIN_OBJECT_BYTES = 1 + 7 + sizeof( std::uint32_t );
constexpr std::size_t FACE_FIELD_BYTES = 20;

enum class ObjectKind : std::uint8_t
{
    Solid = 1,
    Entity,
    Group
};

struct PayloadFailure_t
{
    MapFileError_t Error;
};

[[noreturn]] void FailAt( std::size_t iOffset, string_view strMessage )
{
    throw PayloadFailure_t{ { "Recovery payload byte " + std::to_string( iOffset ) + ". " + std::string( strMessage ) } };
}

bool TakeBudget( std::size_t &iSupply, std::size_t iAmount )
{
    if ( iAmount > iSupply )
        return false;

    iSupply -= iAmount;

    return true;
}

bool ValidBrushCounts( std::size_t iVertices, std::size_t iFaces )
{
    return iFaces >= 4 && iFaces <= CBrush::MAX_FACES && iVertices >= 4 && iVertices <= 2 * iFaces - 4;
}

bool ValidCameraIndex( std::int32_t iActive, std::size_t nCount )
{
    return iActive >= -1 && ( iActive < 0 || static_cast<std::size_t>( iActive ) < std::max( nCount, std::size_t{ 1 } ) );
}

std::size_t BrushWork( std::size_t iVertices, std::size_t iFaces )
{
    return iFaces * ( iVertices + iFaces );
}

struct PayloadFeatures_t
{
    bool bSource{};
    bool bWide{};
    bool bSamples{};
    bool bPreserved{};
    bool bAdjustments{};
};

void InspectFeatures( const vector<MapObject_t> &Objects, std::size_t iDepth, PayloadFeatures_t &Features )
{
    const auto fnInspect = [&]( const MapSolid_t &Solid )
    {
        Features.bSource |= !Solid.SourcePlanePoints.empty() || !Solid.RedundantPlanes.empty();
        Features.bSamples |= bool( Solid.pJMFSamples );
        Features.bAdjustments |= bool( Solid.pJMFAdjustment );

        if ( const auto *pBrush = std::get_if<CBrush>( &Solid.Geometry ) )
            Features.bWide |= pBrush->Faces().size() > 128;
    };

    for ( const auto &Object : Objects )
    {
        if ( const auto *pSolid = std::get_if<MapSolid_t>( &Object.Data ) )
        {
            fnInspect( *pSolid );
        }
        else if ( const auto *pEntity = std::get_if<MapEntity_t>( &Object.Data ) )
        {
            Features.bSource |= !pEntity->RetainedBrushes.empty();

            Features.bPreserved |= std::ranges::any_of( pEntity->RetainedBrushes, []( const auto &Record )
                                                        {
                                                            return Record.nIdentity != 0;
                                                        } );

            for ( const auto &Solid : pEntity->Solids )
                fnInspect( Solid );
        }
        else if ( iDepth < MAX_MAP_GROUP_DEPTH )
        {
            Features.bPreserved |= !std::get<MapGroup_t>( Object.Data ).RetainedBrushes.empty();
            InspectFeatures( std::get<MapGroup_t>( Object.Data ).Objects, iDepth + 1, Features );
        }
    }
}

bool EmptySourceBrush( const MapRetainedBrush_t &Record, std::size_t &iWork )
{
    const auto nCount = Record.Faces.size();

    if ( Record.iLine == 0 || nCount < 4 || nCount > CBrush::MAX_FACES || !TakeBudget( iWork, nCount * nCount * nCount ) )
        return false;

    vector<FacePlane_t> Planes;

    for ( const auto &Face : Record.Faces )
    {
        const auto Plane = MapFacePlane( Face.Points );

        if ( !Plane )
            return false;

        Planes.push_back( { *Plane, Face.Texture } );
    }

    HalfSpaceIntersection_t Intersection;

    return !CBrush::FromHalfSpaces( Planes, Intersection ) && Intersection.bBoundedWithoutVolume;
}

class CPayloadWriter
{
public:
    std::string Write( const MapFile_t &Snapshot )
    {
        PayloadFeatures_t Features{ !Snapshot.RetainedBrushes.empty() };
        InspectFeatures( Snapshot.Objects, 0, Features );
        m_bWide = Features.bWide;
        m_bAdjustments = Features.bAdjustments;
        m_bPreserved = m_bAdjustments || Snapshot.pSource || Features.bPreserved || std::ranges::any_of( Snapshot.RetainedBrushes, []( const auto &Record )
                                                                                                         {
                                                                                                             return Record.nIdentity != 0;
                                                                                                         } );
        m_bSourceFields = Features.bSource || m_bWide || m_bPreserved;
        const bool bReferences = Snapshot.RMF && ( Snapshot.RMF->Cordon || std::ranges::any_of( Snapshot.RMF->Backgrounds, []( const auto &Image )
                                                                                                {
                                                                                                    return Image != MapBackground_t{};
                                                                                                } ) );

        // Peter: Preserve the previous encodings for maps without imported
        // reference data. Background paths are text only, never opened here.
        m_bSamples = Features.bSamples;

        if ( bReferences || m_bSamples || m_bPreserved )
        {
            Append( m_bAdjustments ? ADJUSTMENT_SIGNATURE : m_bPreserved ? PRESERVED_SIGNATURE
                                                                         : REFERENCE_SIGNATURE );
            Byte( m_bSourceFields );
            Byte( m_bWide );
            Byte( m_bSamples );
            Byte( bReferences );
        }
        else
        {
            Append( m_bWide ? WIDE_SIGNATURE : m_bSourceFields ? SOURCE_SIGNATURE
                                                               : SIGNATURE );
        }

        Header( Snapshot.WorldHeader );
        Properties( TerrainWorldProperties( Snapshot ) );
        Objects( Snapshot.Objects, 0 );
        Byte( Snapshot.RMF.has_value() );

        if ( Snapshot.RMF )
            Native( *Snapshot.RMF );

        if ( m_bSourceFields )
            Retained( Snapshot.RetainedBrushes );

        if ( bReferences )
        {
            const auto &Data = *Snapshot.RMF;
            Byte( Data.Cordon.has_value() );

            if ( Data.Cordon )
            {
                Point( Data.Cordon->vecMins );
                Point( Data.Cordon->vecMaxs );
            }

            for ( const auto &Image : Data.Backgrounds )
            {
                Text( Image.strPath );
                Number( Image.dblScale );
                Integer( Image.iBrightness );
                Integer( Image.iFilter );
                Integer( Image.iInvert );
                Integer( Image.iX );
                Integer( Image.iY );
            }
        }

        if ( m_bPreserved )
        {
            Byte( bool( Snapshot.pSource ) );

            if ( Snapshot.pSource )
            {
                const auto &Source = *Snapshot.pSource;
                Text( Source.strFormat );
                Text( Source.strVersion );
                Text( Source.strPath );
                Text( Source.strFailure );
                Word( Source.nUncompressed );
                Count( Source.iUndecoded, Source.strBytes.size(), "Invalid source offset." );
                Count( Source.strBytes.size(), MAX_SMF_FILE_BYTES, "Source archive exceeds the limit." );
                Append( Source.strBytes );
            }
        }

        return std::move( m_strBytes );
    }

private:
    [[noreturn]] void Fail( string_view strMessage ) const
    {
        FailAt( m_strBytes.size(), strMessage );
    }

    void Append( string_view strBytes )
    {
        if ( strBytes.size() > ( m_bPreserved ? MAX_RECOVERY_BYTES : MAX_MAP_FILE_BYTES ) - m_strBytes.size() )
            Fail( "Size limit exceeded." );

        m_strBytes.append( strBytes );
    }

    template <std::size_t nSize>
    void Raw( const array<std::uint8_t, nSize> &BytesValue )
    {
        Append( { reinterpret_cast<const char *>( BytesValue.data() ), nSize } );
    }

    template <typename Number>
    void Word( Number nNumber )
    {
        array<std::uint8_t, sizeof( Number )> BytesValue;

        for ( std::size_t iLoopIndex = 0; iLoopIndex < BytesValue.size(); ++iLoopIndex )
            BytesValue[iLoopIndex] = static_cast<std::uint8_t>( nNumber >> ( 8 * iLoopIndex ) );

        Raw( BytesValue );
    }

    void Byte( std::uint8_t iValue )
    {
        Raw( array{ iValue } );
    }

    void GeometryIndex( std::size_t iValue )
    {
        if ( m_bWide )
            Word( static_cast<std::uint16_t>( iValue ) );
        else
            Byte( static_cast<std::uint8_t>( iValue ) );
    }

    void Integer( std::int32_t iValue )
    {
        Word( std::bit_cast<std::uint32_t>( iValue ) );
    }

    void Count( std::size_t iValue, std::size_t nLimit, string_view strError )
    {
        if ( iValue > nLimit )
            Fail( strError );

        Word( static_cast<std::uint32_t>( iValue ) );
    }

    void Number( double dblValue )
    {
        if ( !std::isfinite( dblValue ) )
            Fail( "A numeric field is not finite." );

        Word( std::bit_cast<std::uint64_t>( dblValue ) );
    }

    void Point( Vec3 vecValue )
    {
        Number( vecValue.dblX );
        Number( vecValue.dblY );
        Number( vecValue.dblZ );
    }

    void Text( string_view strValue )
    {
        Count( strValue.size(), MAX_MAP_FILE_BYTES, "String length exceeds the size limit." );
        Append( strValue );
    }

    void Header( const MapObjectHeader_t &Value )
    {
        Integer( Value.iVISGroupID );
        Raw( Value.Color );
    }

    void Properties( const MapProperties &Values )
    {
        Count( Values.size(), std::min( MAX_RECORD_PROPERTIES, m_iPropertiesLeft ), "Property count exceeds the limit." );
        m_iPropertiesLeft -= Values.size();

        for ( const auto &[strKey, strValue] : Values )
        {
            Text( strKey );
            Text( strValue );
        }
    }

    void TextureRecord( const TextureProjection_t &Texture )
    {
        Text( Texture.strName );
        Point( Texture.vecUAxis );
        Point( Texture.vecVAxis );
        Number( Texture.vecOffset.dblX );
        Number( Texture.vecOffset.dblY );
        Number( Texture.vecScale.dblX );
        Number( Texture.vecScale.dblY );
        Number( Texture.dblRotation );
    }

    void SourcePoints( const array<Vec3, 3> &Points )
    {
        if ( !MapFacePlane( Points ) )
            Fail( "Invalid source plane points." );

        for ( auto vecV : Points )
            Point( vecV );
    }

    void SourceFaces( const vector<MapSourceFace_t> &Faces, std::size_t nLimit )
    {
        Count( Faces.size(), nLimit, "Too many source planes." );

        for ( const auto &Face : Faces )
        {
            SourcePoints( Face.Points );
            TextureRecord( Face.Texture );
        }
    }

    void Retained( const vector<MapRetainedBrush_t> &Records )
    {
        Count( Records.size(), m_iObjectsLeft, "Too many retained MAP brushes." );
        m_iObjectsLeft -= Records.size();

        for ( const auto &Record : Records )
        {
            if ( m_bPreserved )
            {
                Word( Record.nIdentity );
                Count( Record.iLine, MAX_SMF_FILE_BYTES, "Invalid source line." );
                Count( Record.iStart, MAX_SMF_FILE_BYTES, "Invalid record offset." );
                Count( Record.iEnd, MAX_SMF_FILE_BYTES, "Invalid record end." );
                Count( Record.iOrder, MAX_MAP_OBJECTS, "Invalid record order." );
                Header( Record.Header );
                Count( Record.Header.AdditionalVISGroups.size(), MAX_MAP_OBJECTS, "Too many memberships." );

                for ( auto iID : Record.Header.AdditionalVISGroups )
                    Integer( iID );

                Text( Record.strProblem );
                Byte( Record.bOpaque );
                Byte( Record.bEdited );
                Count( Record.Faces.size(), CBrush::MAX_HALF_SPACES, "Too many retained planes." );

                for ( const auto &Face : Record.Faces )
                {
                    for ( auto vecPoint : Face.Points )
                        Point( vecPoint );

                    TextureRecord( Face.Texture );
                }

                Count( Record.Loops.size(), Record.Faces.size(), "Too many retained loops." );

                for ( const auto &Loop : Record.Loops )
                {
                    Byte( Loop.Plane.has_value() );

                    if ( Loop.Plane )
                    {
                        Point( Loop.Plane->vecNormal );
                        Number( Loop.Plane->dblDistance );
                    }

                    Raw( Loop.Fields.RMFTextureFields );
                    Raw( Loop.Fields.RMFSurfaceFields );

                    for ( const auto *pPoints : { &Loop.Vertices, &Loop.TextureCoordinates } )
                    {
                        Count( pPoints->size(), CBrush::MAX_FACES, "Too many retained corners." );

                        for ( auto vecPoint : *pPoints )
                            Point( vecPoint );
                    }
                }

                continue;
            }

            if ( !EmptySourceBrush( Record, m_iBrushWorkLeft ) )
                Fail( "Invalid retained MAP brush or brush work limit exceeded." );

            Count( Record.iLine, MAX_MAP_FILE_BYTES, "Invalid MAP source line." );
            SourceFaces( Record.Faces, CBrush::MAX_FACES );
        }
    }

    void Face( const BrushFace_t &Value, std::size_t nVertexCount )
    {
        Point( Value.Plane.vecNormal );
        Number( Value.Plane.dblDistance );
        TextureRecord( Value.Texture );

        if ( Value.Winding.size() < 3 || Value.Winding.size() > nVertexCount )
            Fail( "Invalid brush winding size." );

        GeometryIndex( Value.Winding.size() );

        for ( const auto iIndex : Value.Winding )
        {
            if ( iIndex >= nVertexCount )
                Fail( "Brush winding points outside the vertex list." );

            GeometryIndex( iIndex );
        }
    }

    void Solid( const MapSolid_t &Value )
    {
        if ( m_bPreserved )
            Word( Value.nSourceIdentity );

        if ( m_bAdjustments )
        {
            Byte( bool( Value.pJMFAdjustment ) );

            if ( Value.pJMFAdjustment )
            {
                if ( Value.pJMFAdjustment->size() > MAX_ADJUSTMENT_BYTES )
                    Fail( "JMF reconstruction detail exceeds the limit." );

                Text( *Value.pJMFAdjustment );
            }
        }

        const auto *pBrush = std::get_if<CBrush>( &Value.Geometry );

        if ( !pBrush )
            Fail( "The brush geometry is not detached from its document." );

        const auto iVertices = pBrush->Vertices().size();
        const auto iFaces = pBrush->Faces().size();

        if ( !ValidBrushCounts( iVertices, iFaces ) )
            Fail( "Invalid brush vertex or face count." );

        if ( !TakeBudget( m_iBrushWorkLeft, BrushWork( iVertices, iFaces ) ) )
            Fail( "Brush geometry work exceeds the limit." );

        if ( !Value.FaceFields.empty() && Value.FaceFields.size() != iFaces )
            Fail( "Brush face fields do not match its face count." );

        Header( Value.Header );
        GeometryIndex( iVertices );
        GeometryIndex( iFaces );

        for ( const auto vecVertex : pBrush->Vertices() )
            Point( vecVertex );

        for ( const auto &Item : pBrush->Faces() )
            Face( Item, iVertices );

        GeometryIndex( Value.FaceFields.size() );

        for ( const auto &Fields : Value.FaceFields )
        {
            Raw( Fields.RMFTextureFields );
            Raw( Fields.RMFSurfaceFields );
        }

        if ( m_bSourceFields )
        {
            if ( !Value.SourcePlanePoints.empty() && Value.SourcePlanePoints.size() != iFaces )
                Fail( "Source plane point count does not match the brush." );

            Count( Value.SourcePlanePoints.size(), iFaces, "Too many source plane point records." );

            for ( const auto &Points : Value.SourcePlanePoints )
                SourcePoints( Points );

            SourceFaces( Value.RedundantPlanes, CBrush::MAX_REDUNDANT_PLANES );
        }

        if ( m_bSamples )
        {
            const auto &pSource = Value.pJMFSamples;
            Byte( bool( pSource ) );

            if ( !pSource )
                return;

            if ( pSource->Vertices.size() != iVertices || pSource->Supports.size() != iFaces )
                Fail( "Invalid JMF sample count." );

            for ( auto vecPoint : pSource->Vertices )
                Point( vecPoint );

            for ( const auto &Support : pSource->Supports )
            {
                if ( Support.iStart >= iVertices )
                    Fail( "Invalid JMF loop start." );

                Point( Support.Plane.vecNormal );
                Number( Support.Plane.dblDistance );
                GeometryIndex( Support.iStart );
            }
        }
    }

    void Entity( const MapEntity_t &Value )
    {
        if ( !m_bPreserved && ( Value.strClassName.empty() || Value.strClassName == "worldspawn" ) )
            Fail( "Invalid entity class." );

        Header( Value.Header );
        Text( Value.strClassName );

        if ( Value.strEditorComments.empty() )
            Properties( Value.Properties );
        else
            Properties( PropertiesWithComments( Value ) );

        Count( Value.Solids.size(), m_iObjectsLeft, "Map object count exceeds the limit." );
        m_iObjectsLeft -= Value.Solids.size();

        for ( const auto &Item : Value.Solids )
            Solid( Item );

        Byte( Value.RMFOrigin.has_value() );

        if ( Value.RMFOrigin )
            Point( *Value.RMFOrigin );

        Byte( Value.RMFSpawnFlags.has_value() );

        if ( Value.RMFSpawnFlags )
            Integer( *Value.RMFSpawnFlags );

        Raw( Value.RMFClassFields );
        Raw( Value.RMFPointFields );
        Raw( Value.RMFTrailingFields );

        if ( m_bSourceFields )
            Retained( Value.RetainedBrushes );
    }

    void Objects( const vector<MapObject_t> &Values, std::size_t iDepth )
    {
        Count( Values.size(), m_iObjectsLeft, "Map object count exceeds the limit." );
        m_iObjectsLeft -= Values.size();

        for ( const auto &Value : Values )
        {
            if ( const auto *pBrush = std::get_if<MapSolid_t>( &Value.Data ) )
            {
                Byte( static_cast<std::uint8_t>( ObjectKind::Solid ) );
                Solid( *pBrush );
            }
            else if ( const auto *pActor = std::get_if<MapEntity_t>( &Value.Data ) )
            {
                Byte( static_cast<std::uint8_t>( ObjectKind::Entity ) );
                Entity( *pActor );
            }
            else
            {
                if ( iDepth == MAX_MAP_GROUP_DEPTH )
                    Fail( "Map group nesting exceeds the limit." );

                const auto &Group = std::get<MapGroup_t>( Value.Data );
                Byte( static_cast<std::uint8_t>( ObjectKind::Group ) );
                Header( Group.Header );
                Objects( Group.Objects, iDepth + 1 );

                if ( m_bPreserved )
                    Retained( Group.RetainedBrushes );
            }
        }
    }

    void Path( const MapPath_t &Value )
    {
        Text( Value.strName );
        Text( Value.strClassName );
        Integer( Value.iType );
        Count( Value.Nodes.size(), m_iPathNodesLeft, "Map path node count exceeds the limit." );
        m_iPathNodesLeft -= Value.Nodes.size();

        for ( const auto &Node : Value.Nodes )
        {
            Point( Node.vecPosition );
            Integer( Node.iIndex );
            Text( Node.strNameOverride );
            Properties( Node.Properties );
        }
    }

    void Cameras( const MapCameras_t &Value )
    {
        if ( !std::isfinite( Value.flVersion ) )
            Fail( "Camera version is not finite." );

        if ( !ValidCameraIndex( Value.iActive, Value.Cameras.size() ) )
            Fail( "Invalid active camera index." );

        Word( std::bit_cast<std::uint32_t>( Value.flVersion ) );
        Integer( Value.iActive );
        Count( Value.Cameras.size(), MAX_MAP_OBJECTS, "Camera count exceeds the limit." );

        for ( const auto &Item : Value.Cameras )
        {
            Point( Item.vecEye );
            Point( Item.vecTarget );
        }
    }

    void Native( const MapRMFData_t &Value )
    {
        Raw( Value.WorldClassFields );
        Integer( Value.iWorldSpawnFlags );
        Raw( Value.WorldTrailingFields );
        Count( Value.VISGroupsValue.size(), MAX_MAP_OBJECTS, "VisGroup count exceeds the limit." );

        for ( const auto &Group : Value.VISGroupsValue )
        {
            Text( Group.strName );
            Raw( Group.Color );
            Integer( Group.iID );
            Byte( Group.bVisible );
            Raw( Group.Reserved );
        }

        Count( Value.Paths.size(), MAX_MAP_OBJECTS, "Map path count exceeds the limit." );

        for ( const auto &Item : Value.Paths )
            Path( Item );

        Byte( Value.Cameras.has_value() );

        if ( Value.Cameras )
            Cameras( *Value.Cameras );
    }

    bool m_bPreserved{};
    bool m_bSourceFields{};
    bool m_bWide{};
    bool m_bSamples{};
    bool m_bAdjustments{};
    std::string m_strBytes;
    std::size_t m_iObjectsLeft = MAX_MAP_OBJECTS;
    std::size_t m_iPropertiesLeft = MAX_MAP_PROPERTIES;
    std::size_t m_iPathNodesLeft = MAX_MAP_OBJECTS;
    std::size_t m_iBrushWorkLeft = MAX_MAP_PLANE_WORK;
};

template <typename ReadItem>
auto Items( std::size_t nCount, ReadItem fnReadItem )
{
    vector<decltype( fnReadItem() )> ResultValue;
    ResultValue.reserve( nCount );

    for ( std::size_t iLoopIndex = 0; iLoopIndex < nCount; ++iLoopIndex )
        ResultValue.push_back( fnReadItem() );

    return ResultValue;
}

class CPayloadReader
{
public:
    explicit CPayloadReader( string_view strBytes )
        : m_strBytes( strBytes )
    {
    }

    MapFile_t Read()
    {
        m_bAdjustments = m_strBytes.starts_with( ADJUSTMENT_SIGNATURE );
        m_bPreserved = m_bAdjustments || m_strBytes.starts_with( PRESERVED_SIGNATURE );

        if ( m_strBytes.size() > ( m_bPreserved ? MAX_RECOVERY_BYTES : MAX_MAP_FILE_BYTES ) )
            Fail( "Size limit exceeded." );

        bool bReferences = false;

        if ( m_bPreserved || m_strBytes.starts_with( REFERENCE_SIGNATURE ) )
        {
            m_iOffset = REFERENCE_SIGNATURE.size();
            m_bSourceFields = Flag();
            m_bWide = Flag();
            m_bSamples = Flag();
            bReferences = Flag();

            if ( m_bWide && !m_bSourceFields )
                Fail( "Invalid recovery geometry encoding." );
        }
        else
        {
            m_bWide = m_strBytes.starts_with( WIDE_SIGNATURE );
            m_bSourceFields = m_bWide || m_strBytes.starts_with( SOURCE_SIGNATURE );

            if ( !m_bSourceFields && !m_strBytes.starts_with( SIGNATURE ) )
                Fail( "Invalid map payload signature." );

            m_iOffset = SIGNATURE.size();
        }

        MapFile_t ResultValue;
        ResultValue.WorldHeader = Header();
        ResultValue.WorldProperties = Properties();
        ResultValue.Objects = Objects( 0 );

        if ( Flag() )
            ResultValue.RMF = Native();

        if ( m_bSourceFields )
            ResultValue.RetainedBrushes = Retained();

        if ( bReferences )
        {
            if ( !ResultValue.RMF )
                Fail( "Missing editor data for the reference images." );

            if ( Flag() )
            {
                const auto vecMin = Point();
                const auto vecMax = Point();

                if ( vecMin.dblX >= vecMax.dblX || vecMin.dblY >= vecMax.dblY || vecMin.dblZ >= vecMax.dblZ )
                    Fail( "Invalid cordon bounds." );

                ResultValue.RMF->Cordon = Bounds_t{ vecMin, vecMax };
            }

            for ( auto &Image : ResultValue.RMF->Backgrounds )
                Image = { Text(), Number(), Integer(), Integer(), Integer(), Integer(), Integer() };
        }

        if ( m_bPreserved && Flag() )
        {
            auto pSource = std::make_shared<MapSource_t>();
            pSource->strFormat = Text();
            pSource->strVersion = Text();
            pSource->strPath = Text();
            pSource->strFailure = Text();
            pSource->nUncompressed = Word<std::uint32_t>();
            pSource->iUndecoded = Word<std::uint32_t>();
            const auto nSize = Count( MAX_SMF_FILE_BYTES, 1, "Invalid source archive length." );

            if ( pSource->iUndecoded > nSize || m_iLastEnd > nSize || ( pSource->nUncompressed && ( m_iLastEnd || !nSize || pSource->strFailure.empty() || pSource->nUncompressed > 1024u * 1024 * 1024 ) ) )
                Fail( "Record extends beyond the source archive." );

            pSource->strBytes = Take( nSize );
            ResultValue.pSource = std::move( pSource );
        }

        if ( Available() != 0 )
            Fail( "Unexpected trailing fields." );

        ReadTerrainWorldProperties( ResultValue );

        return ResultValue;
    }

private:
    [[noreturn]] void Fail( string_view strMessage ) const
    {
        FailAt( m_iOffset, strMessage );
    }

    std::size_t Available() const
    {
        return m_strBytes.size() - m_iOffset;
    }

    string_view Take( std::size_t nSize )
    {
        if ( nSize > Available() )
            Fail( "Truncated field." );

        const auto strValue = m_strBytes.substr( m_iOffset, nSize );
        m_iOffset += nSize;

        return strValue;
    }

    template <std::size_t nSize>
    array<std::uint8_t, nSize> Raw()
    {
        const auto strBytes = Take( nSize );
        array<std::uint8_t, nSize> Value;

        for ( std::size_t iLoopIndex = 0; iLoopIndex < nSize; ++iLoopIndex )
            Value[iLoopIndex] = static_cast<std::uint8_t>( strBytes[iLoopIndex] );

        return Value;
    }

    template <typename Number>
    Number Word()
    {
        const auto BytesValue = Raw<sizeof( Number )>();
        Number Value{};

        for ( std::size_t iLoopIndex = 0; iLoopIndex < BytesValue.size(); ++iLoopIndex )
            Value |= static_cast<Number>( BytesValue[iLoopIndex] ) << ( 8 * iLoopIndex );

        return Value;
    }

    std::uint8_t Byte()
    {
        return Raw<1>().front();
    }

    std::size_t GeometryIndex()
    {
        return m_bWide ? Word<std::uint16_t>() : Byte();
    }

    std::int32_t Integer()
    {
        return std::bit_cast<std::int32_t>( Word<std::uint32_t>() );
    }

    bool Flag()
    {
        const auto iValue = Byte();

        if ( iValue > 1 )
            Fail( "Invalid presence or visibility flag." );

        return iValue != 0;
    }

    std::size_t Count( std::size_t nLimit, std::size_t nMinBytes, string_view strError )
    {
        const auto iValue = Word<std::uint32_t>();

        if ( iValue > nLimit || iValue > Available() / nMinBytes )
            Fail( strError );

        return iValue;
    }

    double Number()
    {
        const auto dblValue = std::bit_cast<double>( Word<std::uint64_t>() );

        if ( !std::isfinite( dblValue ) )
            Fail( "A numeric field is not finite." );

        return dblValue;
    }

    Vec3 Point()
    {
        return { Number(), Number(), Number() };
    }

    std::string Text()
    {
        const auto nLength = Count( MAX_MAP_FILE_BYTES, 1, "Invalid or truncated string length." );

        return std::string( Take( nLength ) );
    }

    MapObjectHeader_t Header()
    {
        return { Integer(), Raw<3>() };
    }

    MapProperties Properties()
    {
        const auto nSize = Count( std::min( MAX_RECORD_PROPERTIES, m_iPropertiesLeft ), 8, "Invalid or truncated property count." );
        m_iPropertiesLeft -= nSize;

        return Items( nSize, [&]
                      {
                          return MapProperties::value_type{ Text(), Text() };
                      } );
    }

    TextureProjection_t TextureRecord()
    {
        return { Text(), Point(), Point(), { Number(), Number() }, { Number(), Number() }, Number() };
    }

    array<Vec3, 3> SourcePoints()
    {
        array<Vec3, 3> Points{ Point(), Point(), Point() };

        if ( !MapFacePlane( Points ) )
            Fail( "Invalid source plane points." );

        return Points;
    }

    vector<MapSourceFace_t> SourceFaces( std::size_t nLimit )
    {
        const auto nSize = Count( nLimit, 3 * POINT_BYTES + 11 * sizeof( double ) + 4, "Invalid source plane count." );

        return Items( nSize, [&]
                      {
                          const auto Points = SourcePoints();
                          auto Texture = TextureRecord();

                          if ( !Texture.ProjectionNormal() )
                              Fail( "Invalid source texture projection." );

                          return MapSourceFace_t{ Points, std::move( Texture ) };
                      } );
    }

    MapRetainedBrush_t PreservedBrush()
    {
        MapRetainedBrush_t Record;
        Record.nIdentity = Word<std::uint64_t>();
        Record.iLine = Word<std::uint32_t>();
        Record.iStart = Word<std::uint32_t>();
        Record.iEnd = Word<std::uint32_t>();
        Record.iOrder = Word<std::uint32_t>();

        if ( Record.iStart > Record.iEnd || Record.iEnd > MAX_SMF_FILE_BYTES || Record.iOrder > MAX_MAP_OBJECTS ||
             Record.iLine > MAX_SMF_FILE_BYTES || ( Record.nIdentity && !m_Identities.insert( Record.nIdentity ).second ) )
            Fail( "Invalid retained record identity or range." );

        m_iLastEnd = std::max( m_iLastEnd, Record.iEnd );
        Record.Header = Header();
        Record.Header.AdditionalVISGroups = Items( Count( MAX_MAP_OBJECTS, 4, "Invalid memberships." ), [&]
                                                   {
                                                       return Integer();
                                                   } );
        Record.strProblem = Text();
        Record.bOpaque = Flag();
        Record.bEdited = Flag();
        Record.Faces = Items( Count( CBrush::MAX_HALF_SPACES, 3 * POINT_BYTES + 11 * 8 + 4, "Invalid retained plane count." ), [&]
                              {
                                  return MapSourceFace_t{ { Point(), Point(), Point() }, TextureRecord() };
                              } );

        const auto nLoops = Count( Record.Faces.size(), 29, "Invalid loop count." );

        if ( nLoops && nLoops != Record.Faces.size() )
            Fail( "Mismatched retained loops." );

        Record.Loops = Items( nLoops, [&]
                              {
                                  MapSourceLoop_t Loop;

                                  if ( Flag() )
                                      Loop.Plane = Plane_t{ Point(), Number() };

                                  Loop.Fields = { Raw<4>(), Raw<16>() };

                                  for ( auto *pPoints : { &Loop.Vertices, &Loop.TextureCoordinates } )
                                      *pPoints = Items( Count( CBrush::MAX_FACES, POINT_BYTES, "Invalid retained winding." ), [&]
                                                        {
                                                            return Point();
                                                        } );

                                  return Loop;
                              } );

        return Record;
    }

    vector<MapRetainedBrush_t> Retained()
    {
        const auto nSize = Count( m_iObjectsLeft, 8, "Invalid retained MAP brush count." );
        m_iObjectsLeft -= nSize;

        return Items( nSize, [&]
                      {
                          if ( m_bPreserved )
                              return PreservedBrush();

                          const auto iLine = Word<std::uint32_t>();
                          MapRetainedBrush_t Record{ iLine, SourceFaces( CBrush::MAX_FACES ) };

                          if ( iLine > MAX_MAP_FILE_BYTES || !EmptySourceBrush( Record, m_iBrushWorkLeft ) )
                              Fail( "Invalid retained MAP brush or brush work limit exceeded." );

                          return Record;
                      } );
    }

    BrushFace_t Face( std::size_t nVertexCount )
    {
        const Plane_t Plane{ Point(), Number() };
        auto Texture = TextureRecord();
        const auto nCount = GeometryIndex();

        if ( nCount < 3 || nCount > nVertexCount || nCount > Available() / ( m_bWide ? 2 : 1 ) )
            Fail( "Invalid or truncated brush winding size." );

        auto Winding = Items( nCount, [&]
                              {
                                  const auto iIndex = GeometryIndex();

                                  if ( iIndex >= nVertexCount )
                                      Fail( "Brush winding points outside the vertex list." );

                                  return std::size_t( iIndex );
                              } );

        return { Plane, std::move( Texture ), std::move( Winding ) };
    }

    MapSolid_t Solid()
    {
        const auto nSourceIdentity = m_bPreserved ? Word<std::uint64_t>() : 0;
        std::shared_ptr<const std::string> pAdjustment;

        if ( m_bAdjustments && Flag() )
        {
            const auto nBytes = Count( MAX_ADJUSTMENT_BYTES, 1, "Invalid JMF reconstruction detail." );
            pAdjustment = std::make_shared<const std::string>( Take( nBytes ) );
        }

        const auto Fields = Header();
        const auto nVertexCount = GeometryIndex();
        const auto nFaceCount = GeometryIndex();

        if ( !ValidBrushCounts( nVertexCount, nFaceCount ) ||
             nVertexCount * POINT_BYTES + nFaceCount * MIN_FACE_BYTES + 1 > Available() )
            Fail( "Invalid or truncated brush vertex or face count." );

        if ( !TakeBudget( m_iBrushWorkLeft, BrushWork( nVertexCount, nFaceCount ) ) )
            Fail( "Brush geometry work exceeds the limit." );

        const auto Vertices = Items( nVertexCount, [&]
                                     {
                                         return Point();
                                     } );

        const auto Faces = Items( nFaceCount, [&]
                                  {
                                      return Face( nVertexCount );
                                  } );

        const auto nFieldCount = GeometryIndex();

        if ( ( nFieldCount != 0 && nFieldCount != nFaceCount ) || nFieldCount > Available() / FACE_FIELD_BYTES )
            Fail( "Invalid or truncated brush face fields." );

        auto FaceFields = Items( nFieldCount, [&]
                                 {
                                     return MapFaceFields_t{ Raw<4>(), Raw<16>() };
                                 } );

        auto Brush = CBrush::FromStoredHull( Vertices, Faces );

        if ( !Brush )
            Fail( "Invalid brush hull." );

        MapSolid_t ResultValue{ std::move( *Brush ), Fields, std::move( FaceFields ) };

        if ( m_bSourceFields )
        {
            const auto nSize = Count( nFaceCount, 3 * POINT_BYTES, "Invalid source plane point count." );

            if ( nSize != 0 && nSize != nFaceCount )
                Fail( "Source plane point count does not match the brush." );

            ResultValue.SourcePlanePoints = Items( nSize, [&]
                                                   {
                                                       return SourcePoints();
                                                   } );

            ResultValue.RedundantPlanes = SourceFaces( CBrush::MAX_REDUNDANT_PLANES );
            const auto &Geometry = std::get<CBrush>( ResultValue.Geometry );

            for ( const auto &Plane : ResultValue.RedundantPlanes )
                if ( !ContainsBrush( Plane, Geometry ) )
                    Fail( "A redundant source plane cuts through the brush." );
        }

        if ( m_bSamples && Flag() )
        {
            MapJMFSamples_t Samples;
            Samples.Vertices = Items( nVertexCount, [&]
                                      {
                                          return Point();
                                      } );

            Samples.Supports = Items( nFaceCount, [&]
                                      {
                                          const Plane_t Plane{ Point(), Number() };
                                          const auto iStart = GeometryIndex();

                                          if ( iStart >= nVertexCount )
                                              Fail( "Invalid JMF loop start." );

                                          return MapJMFSamples_t::Support_t{ Plane, iStart };
                                      } );
            ResultValue.pJMFSamples = std::make_shared<const MapJMFSamples_t>( std::move( Samples ) );
        }

        ResultValue.nSourceIdentity = nSourceIdentity;
        ResultValue.pJMFAdjustment = std::move( pAdjustment );

        return ResultValue;
    }

    MapEntity_t Entity()
    {
        MapEntity_t ResultValue;
        ResultValue.Header = Header();
        ResultValue.strClassName = Text();

        if ( !m_bPreserved && ( ResultValue.strClassName.empty() || ResultValue.strClassName == "worldspawn" ) )
            Fail( "Invalid entity class." );

        ResultValue.Properties = Properties();
        ReadEntityComments( ResultValue );
        const auto nSize = Count( m_iObjectsLeft, MIN_SOLID_BYTES, "Invalid or truncated entity brush count." );
        m_iObjectsLeft -= nSize;
        ResultValue.Solids = Items( nSize, [&]
                                    {
                                        return Solid();
                                    } );

        if ( Flag() )
            ResultValue.RMFOrigin = Point();

        if ( Flag() )
            ResultValue.RMFSpawnFlags = Integer();

        ResultValue.RMFClassFields = Raw<4>();
        ResultValue.RMFPointFields = Raw<14>();
        ResultValue.RMFTrailingFields = Raw<4>();

        if ( m_bSourceFields )
            ResultValue.RetainedBrushes = Retained();

        return ResultValue;
    }

    vector<MapObject_t> Objects( std::size_t iDepth )
    {
        const auto nSize = Count( m_iObjectsLeft, MIN_OBJECT_BYTES, "Invalid or truncated map object count." );
        m_iObjectsLeft -= nSize;

        return Items( nSize, [&]() -> MapObject_t
                      {
                          switch ( static_cast<ObjectKind>( Byte() ) )
                          {
                          case ObjectKind::Solid:
                              return { Solid() };
                          case ObjectKind::Entity:
                              return { Entity() };
                          case ObjectKind::Group:
                              if ( iDepth == MAX_MAP_GROUP_DEPTH )
                                  Fail( "Map group nesting exceeds the limit." );

                              MapGroup_t Group{ Header(), Objects( iDepth + 1 ) };

                              if ( m_bPreserved )
                                  Group.RetainedBrushes = Retained();

                              return { std::move( Group ) };
                          }

                          Fail( "Unknown map object type." );
                      } );
    }

    MapPath_t Path()
    {
        MapPath_t ResultValue{ Text(), Text(), Integer(), {} };
        const auto nSize = Count( m_iPathNodesLeft, POINT_BYTES + 12, "Invalid or truncated map path node count." );
        m_iPathNodesLeft -= nSize;
        ResultValue.Nodes = Items( nSize, [&]
                                   {
                                       return MapPathNode_t{ Point(), Integer(), Text(), Properties() };
                                   } );

        return ResultValue;
    }

    MapCameras_t Cameras()
    {
        const auto flVersion = std::bit_cast<float>( Word<std::uint32_t>() );

        if ( !std::isfinite( flVersion ) )
            Fail( "Camera version is not finite." );

        const auto iActive = Integer();
        const auto nSize = Count( MAX_MAP_OBJECTS, 2 * POINT_BYTES, "Invalid or truncated camera count." );

        if ( !ValidCameraIndex( iActive, nSize ) )
            Fail( "Invalid active camera index." );

        return { flVersion, iActive, Items( nSize, [&]
                                            {
                                                return MapCamera_t{ Point(), Point() };
                                            } ) };
    }

    MapRMFData_t Native()
    {
        MapRMFData_t ResultValue;
        ResultValue.WorldClassFields = Raw<4>();
        ResultValue.iWorldSpawnFlags = Integer();
        ResultValue.WorldTrailingFields = Raw<12>();
        const auto iGroups = Count( MAX_MAP_OBJECTS, 16, "Invalid or truncated VisGroup count." );
        ResultValue.VISGroupsValue = Items( iGroups, [&]
                                            {
                                                return MapVISGroup_t{ Text(), Raw<4>(), Integer(), Flag(), Raw<3>() };
                                            } );

        const auto iPaths = Count( MAX_MAP_OBJECTS, 16, "Invalid or truncated map path count." );
        ResultValue.Paths = Items( iPaths, [&]
                                   {
                                       return Path();
                                   } );

        if ( Flag() )
            ResultValue.Cameras = Cameras();

        return ResultValue;
    }

    bool m_bPreserved{};
    bool m_bSourceFields{};
    bool m_bWide{};
    bool m_bSamples{};
    bool m_bAdjustments{};
    std::set<std::uint64_t> m_Identities;
    std::size_t m_iLastEnd{};
    string_view m_strBytes;
    std::size_t m_iOffset{};
    std::size_t m_iObjectsLeft = MAX_MAP_OBJECTS;
    std::size_t m_iPropertiesLeft = MAX_MAP_PROPERTIES;
    std::size_t m_iPathNodesLeft = MAX_MAP_OBJECTS;
    std::size_t m_iBrushWorkLeft = MAX_MAP_PLANE_WORK;
};

}

MapWriteResult WriteRecoveryPayload( const MapFile_t &Snapshot )
{
    try
    {
        const auto Encoded = EncodeEditorMetadata( Snapshot );

        return CPayloadWriter().Write( Encoded ? *Encoded : Snapshot );
    }
    catch ( PayloadFailure_t &Failure )
    {
        return std::move( Failure.Error );
    }
}

MapReadResult ReadRecoveryPayload( string_view strBytes )
{
    try
    {
        auto Map = CPayloadReader( strBytes ).Read();
        DecodeEditorMetadata( Map );

        return Map;
    }
    catch ( PayloadFailure_t &Failure )
    {
        return std::move( Failure.Error );
    }
}

}
