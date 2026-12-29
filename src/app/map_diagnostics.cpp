#include "entity_class_search.h"
#include "map_diagnostics.h"
#include "map_annotations.h"
#include "application_identity.h"
#include "entity_helpers.h"
#include "game_profiles.h"
#include "skybox_preview.h"
#include "stock_entity_visuals.h"
#include "studio_preview.h"

#include "assets/fgd.h"
#include "core/entity_editing.h"
#include "core/map_path_camera.h"
#include "io/map_document.h"
#include "io/source_plane.h"
#include "texture_catalog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QClipboard>
#include <QGuiApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QPushButton>
#include <QSet>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSettings>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <string_view>
#include <utility>
#include <vector>

namespace claw
{

using std::set;
using std::string_view;
using std::vector;

namespace
{

constexpr std::size_t ROW_LIMIT = 4096;

QString Text( string_view strBytes )
{
    return QString::fromUtf8( strBytes.data(), static_cast<qsizetype>( strBytes.size() ) );
}

std::optional<std::size_t> PropertyIndex( const MapEntity_t &Entity, QByteArrayView Key )
{
    for ( std::size_t iLoopIndex = Entity.Properties.size(); iLoopIndex > 0; --iLoopIndex )
        if ( QByteArrayView( Entity.Properties[iLoopIndex - 1].first ).compare( Key, Qt::CaseInsensitive ) == 0 )
            return iLoopIndex - 1;

    return {};
}

string_view PropertyValue( const MapEntity_t &Entity, QByteArrayView Key )
{
    const auto IndexValue = PropertyIndex( Entity, Key );

    return IndexValue ? string_view( Entity.Properties[*IndexValue].second ) : string_view{};
}

QByteArray FoldedMapName( string_view strName )
{
    return QByteArrayView( strName ).toByteArray().toLower();
}

QString MaterialLabel( string_view strValue )
{
    const QByteArrayView BytesValue( strValue );

    return BytesValue.isValidUtf8() ? QString::fromUtf8( BytesValue ) : QString::fromLatin1( BytesValue );
}

QSet<QByteArray> MapTargetNames( const CDocument &Document )
{
    QSet<QByteArray> Names;
    const auto &Metadata = Document.Metadata();
    const bool bHasPaths = Metadata.RMF && !Metadata.RMF->Paths.empty();
    vector<const MapEntity_t *> Entities;

    for ( const auto &[ID, pIndexed] : Document.Entities() )
    {
        const auto *pEntity = Document.FindEntity( ID );

        if ( !pEntity )
            continue;

        const auto strName = PropertyValue( *pEntity, "targetname" );

        if ( !strName.empty() )
            Names.insert( FoldedMapName( strName ) );

        if ( bHasPaths )
            Entities.push_back( pEntity );
    }

    if ( bHasPaths )
    {
        for ( const auto &Path : Metadata.RMF->Paths )
            Names.insert( FoldedMapName( Path.strName ) );

        const auto Assigned = MapPathNodeNames( Metadata.RMF->Paths, Entities, Metadata.WorldProperties );

        if ( const auto *pNodes = std::get_if<vector<std::string>>( &Assigned ) )
            for ( const auto &strName : *pNodes )
                Names.insert( FoldedMapName( strName ) );
    }

    return Names;
}

bool Matches( QStringView strCandidate, QStringView strQuery, bool bExact )
{
    if ( strQuery.isEmpty() )
        return true;

    return bExact ? strCandidate.compare( strQuery, Qt::CaseInsensitive ) == 0 : strCandidate.contains( strQuery, Qt::CaseInsensitive );
}

bool MatchesProperties( const MapEntity_t &Entity, const EntityReportFilter_t &Filter )
{
    if ( Filter.strKey.isEmpty() && Filter.strValue.isEmpty() )
        return true;

    const auto fnValueMatches = [&]( QStringView strCandidate )
    {
        return Matches( strCandidate, Filter.strValue, Filter.bExact );
    };

    if ( std::ranges::any_of( Entity.Properties, [&]( const auto &Property )
                              {
                                  return Matches( Text( Property.first ), Filter.strKey, Filter.bExact ) && fnValueMatches( Text( Property.second ) );
                              } ) )
        return true;

    if ( Matches( u"classname", Filter.strKey, Filter.bExact ) && fnValueMatches( Text( Entity.strClassName ) ) )
        return true;

    const auto fnHasRaw = [&]( string_view strKey )
    {
        return std::ranges::any_of( Entity.Properties, [&]( const auto &Entry )
                                    {
                                        return Entry.first == strKey;
                                    } );
    };

    if ( Entity.RMFOrigin && ( Entity.IsPoint() || *Entity.RMFOrigin != Vec3{} ) &&
         Matches( u"origin", Filter.strKey, Filter.bExact ) && !fnHasRaw( "origin" ) )
    {
        const auto &vecOrigin = *Entity.RMFOrigin;

        if ( fnValueMatches( QStringLiteral( "%1 %2 %3" ).arg( vecOrigin.dblX, 0, 'g', 17 ).arg( vecOrigin.dblY, 0, 'g', 17 ).arg( vecOrigin.dblZ, 0, 'g', 17 ) ) )
            return true;
    }

    return Entity.RMFSpawnFlags && *Entity.RMFSpawnFlags != 0 && Matches( u"spawnflags", Filter.strKey, Filter.bExact ) &&
           !fnHasRaw( "spawnflags" ) && fnValueMatches( QString::number( *Entity.RMFSpawnFlags ) );
}

bool IsHidden( const CDocument &Document, const MapEntity_t &Entity, const set<ObjectID_t> &HiddenBrushes,
               const set<EntityId> &HiddenPoints )
{
    if ( Entity.IsPoint() )
        return HiddenPoints.contains( Entity.ID );

    return std::ranges::all_of( Entity.Solids, [&]( const MapSolid_t &Solid )
                                {
                                    const auto ID = std::get<ObjectID_t>( Solid.Geometry );

                                    return !Document.FindBrush( ID ) || HiddenBrushes.contains( ID );
                                } );
}

QString RowCountText( std::size_t nSize, std::size_t nTotal, const QString &strNoun )
{
    if ( nSize == nTotal )
        return QObject::tr( "%1 %2" ).arg( nTotal ).arg( strNoun );

    return QObject::tr( "Showing %1 of %2 %3" ).arg( nSize ).arg( nTotal ).arg( strNoun );
}

QLabel *PlainLabel( const QString &strValue, QWidget &Parent )
{
    auto pLabel = new QLabel( &Parent );
    pLabel->setTextFormat( Qt::PlainText );
    pLabel->setText( strValue );

    return pLabel;
}

QPushButton *AddAction( QDialogButtonBox &Buttons, const QString &strLabel, const char *pszName )
{
    auto pButton = Buttons.addButton( strLabel, QDialogButtonBox::ActionRole );
    pButton->setObjectName( pszName );
    pButton->setAutoDefault( false );

    return pButton;
}

// Peter: Use signed areas in the face plane. Count only proper crossings
// outside the uncertainty of the two products. Bound work per inspection.
QString WindingProblem( const std::vector<Vec3> &Points, Vec3 vecNormal, std::size_t &nTests )
{
    const auto n = Points.size();

    if ( n > 128 || n * n > nTests )
        return {};

    nTests -= n * n;

    const auto fnSide = [&]( Vec3 a, Vec3 b, Vec3 c )
    {
        const auto u = b - a;
        const auto v = c - a;
        const auto dblArea = Dot( Cross( u, v ), vecNormal );
        const auto dblNoise = 32 * std::numeric_limits<double>::epsilon() * std::hypot( u.dblX, u.dblY, u.dblZ ) * std::hypot( v.dblX, v.dblY, v.dblZ );

        return dblArea > dblNoise ? 1 : dblArea < -dblNoise ? -1
                                                            : 0;
    };

    bool bPositive = false;
    bool bNegative = false;

    for ( std::size_t i = 0; i < n; ++i )
    {
        const auto a = Points[i];
        const auto b = Points[( i + 1 ) % n];
        const auto iTurn = fnSide( a, b, Points[( i + 2 ) % n] );
        bPositive |= iTurn > 0;
        bNegative |= iTurn < 0;

        for ( std::size_t j = i + 2; j < n; ++j )
        {
            const auto c = Points[j];
            const auto d = Points[( j + 1 ) % n];

            if ( fnSide( a, b, c ) * fnSide( a, b, d ) < 0 && fnSide( c, d, a ) * fnSide( c, d, b ) < 0 )
                return QObject::tr( "Self-intersecting winding. Edges %1 and %2 cross. Correct the vertex order. " ).arg( i + 1 ).arg( j + 1 );
        }
    }

    if ( bPositive && bNegative )
        return QObject::tr( "Non-convex winding. Check the corner positions and order. " );

    return {};
}

QString SourceProblem( const MapRetainedBrush_t &Record, std::size_t &nTests )
{
    const auto strDetail = Text( Record.strProblem );

    if ( Record.bOpaque || Record.strProblem.empty() )
        return strDetail.isEmpty() ? QObject::tr( "These brush planes enclose no volume. The original faces are retained." ) : strDetail;

    if ( Record.Faces.size() < 4 )
        return QObject::tr( "Open solid with only %1 faces. " ).arg( Record.Faces.size() ) + strDetail;

    std::map<std::array<double, 4>, std::size_t> Supports;
    std::optional<std::size_t> FirstLoop;
    bool bPositive = false;

    for ( std::size_t i = 0; i < Record.Faces.size(); ++i )
    {
        const auto &Face = Record.Faces[i];
        const auto *pLoop = i < Record.Loops.size() ? &Record.Loops[i] : nullptr;
        const auto Plane = pLoop && pLoop->Plane ? pLoop->Plane : MapFacePlane( Face.Points );
        const auto Unit = Plane ? Plane->Unit() : std::nullopt;
        const auto strFace = QObject::tr( "Face %1. " ).arg( i + 1 );

        if ( !Unit )
            return strFace + QObject::tr( "Invalid plane. Check for coincident or collinear points. " ) + strDetail;

        if ( !Face.Texture.ValidForNormal( Unit->vecNormal ) )
            return strFace + QObject::tr( "Invalid texture projection. Check axes and nonzero scales. " ) + strDetail;

        const auto vecN = Unit->vecNormal;
        const auto [It, bUnique] = Supports.emplace( std::array{ vecN.dblX, vecN.dblY, vecN.dblZ, Unit->dblDistance }, i );

        if ( !bUnique )
            return strFace + QObject::tr( "Coplanar with face %1. Check for a duplicate or redundant support. " ).arg( It->second + 1 ) + strDetail;

        if ( !pLoop || pLoop->Vertices.empty() )
            continue;

        const auto &Points = pLoop->Vertices;

        if ( Points.size() < 3 )
            return strFace + QObject::tr( "Incomplete face winding. " ) + strDetail;

        std::set<std::array<double, 3>> Seen;
        double dblArea{};

        for ( std::size_t j = 0; j < Points.size(); ++j )
        {
            const auto v = Points[j];
            const auto w = Points[( j + 1 ) % Points.size()];

            if ( !IsFinite( v ) || !IsFinite( w ) )
                return strFace + QObject::tr( "Non-finite corner coordinates. " ) + strDetail;

            if ( v == w )
                return strFace + QObject::tr( "Degenerate edge at vertex %1. " ).arg( j + 1 ) + strDetail;

            if ( !Seen.insert( { v.dblX, v.dblY, v.dblZ } ).second )
                return strFace + QObject::tr( "Duplicate vertex %1. " ).arg( j + 1 ) + strDetail;

            const auto dblResidual = std::abs( Dot( v, Unit->vecNormal ) - Unit->dblDistance );
            const auto dblNoise = 16 * std::numeric_limits<float>::epsilon() * std::max( { 1.0, std::abs( v.dblX ), std::abs( v.dblY ), std::abs( v.dblZ ), std::abs( Unit->dblDistance ) } );

            if ( dblResidual > dblNoise )
                return strFace + QObject::tr( "Vertex %1 is %2 units off the plane. Check non-planarity or inconsistent samples. " ).arg( j + 1 ).arg( dblResidual, 0, 'g', 8 ) + strDetail;

            dblArea += Dot( Cross( v - Points[0], w - Points[0] ), Unit->vecNormal );
        }

        const auto strWinding = WindingProblem( Points, vecN, nTests );

        if ( !strWinding.isEmpty() )
            return strFace + strWinding + strDetail;

        if ( !dblArea )
            return strFace + QObject::tr( "Zero signed area. Check for crossed edges or a degenerate winding. " ) + strDetail;

        // Peter: Winding conventions vary by format. Compare signed areas
        // within this brush rather than guessing an absolute orientation.
        if ( !FirstLoop )
        {
            FirstLoop = i;
            bPositive = dblArea > 0;
        }
        else if ( bPositive != ( dblArea > 0 ) )
            return strFace + QObject::tr( "Winding direction relative to the plane differs from face %1. Check for a reversed plane or vertex order. " ).arg( *FirstLoop + 1 ) + strDetail;
    }

    return strDetail;
}

QString TargetLabel( const MapIssueTarget &Target )
{
    if ( const auto *pBrush = std::get_if<ObjectID_t>( &Target ) )
        return QObject::tr( "Solid %1" ).arg( pBrush->nNumber );

    if ( const auto *pEntity = std::get_if<EntityId>( &Target ) )
        return QObject::tr( "Entity %1" ).arg( pEntity->nNumber );

    if ( const auto *pFace = std::get_if<FaceID_t>( &Target ) )
        return QObject::tr( "Solid %1, face %2" ).arg( pFace->Brush.nNumber ).arg( pFace->iFace + 1 );

    if ( const auto *pSource = std::get_if<RetainedMapBrushLocation_t>( &Target ) )
    {
        const auto strOwner = pSource->Owner ? QObject::tr( "Entity %1" ).arg( pSource->Owner->nNumber ) : QStringLiteral( "worldspawn" );

        return pSource->iLine ? QObject::tr( "%1, source line %2" ).arg( strOwner ).arg( pSource->iLine )
                              : QObject::tr( "%1, retained brush %2" ).arg( strOwner ).arg( pSource->iIndex + 1 );
    }

    return {};
}

bool IsPlayerStart( const MapEntity_t &Entity )
{
    if ( !Entity.IsPoint() || !EntityOrigin( Entity ) )
        return false;

    const auto strName = Text( Entity.strClassName ).toCaseFolded();

    return strName == "info_player_start" || strName == "info_player_deathmatch" || strName == "info_player_coop" ||
           strName == "info_player_teamspawn" || strName == "info_player_ct" || strName == "info_player_t";
}

bool ReservedKey( const QString &strKey, bool bWorld )
{
    if ( strKey == "classname" || strKey == "origin" || strKey == "spawnflags" )
        return true;

    return bWorld && ( strKey == "mapversion" || strKey == "wad" );
}

void AddIssue( MapCheckResults_t &Results, MapIssueKind KindValue, QString strMessage, MapIssueTarget Target = {},
               std::optional<std::size_t> PropertyRow = {} )
{
    ++Results.nTotal;

    if ( Results.nTotal > Results.iFirst && Results.Issues.size() < ROW_LIMIT )
        Results.Issues.push_back( { KindValue, std::move( strMessage ), Target, PropertyRow } );
}

void CheckKeys( MapCheckResults_t &Results, const FGDClass_t &Definition, const MapProperties &Properties,
                MapIssueTarget Target = {} )
{
    QHash<QString, const FGDProperty_t *> Declared;

    for ( const auto &Field : Definition.Properties )
        Declared.insert( Text( Field.strKey ).toCaseFolded(), &Field );

    QSet<QString> Reported;
    const bool bWorld = std::holds_alternative<std::monostate>( Target );
    const bool bManager = Text( Definition.strName ).compare( "multi_manager", Qt::CaseInsensitive ) == 0;

    for ( std::size_t iLoopIndex = 0; iLoopIndex < Properties.size(); ++iLoopIndex )
    {
        const auto &[strKey, strValue] = Properties[iLoopIndex];
        const auto strOriginal = Text( strKey );
        const auto strFolded = strOriginal.toCaseFolded();

        if ( const auto pField = Declared.value( strFolded ) )
        {
            if ( Definition.bStrict )
            {
                const auto strProblem = FGDValueError( *pField, strValue );

                if ( !strProblem.empty() )
                    AddIssue( Results, MapIssueKind::InvalidProperty,
                              QObject::tr( "%1 (%2). %3" ).arg( strOriginal, Text( pField->strType ), Text( strProblem ) ), Target, iLoopIndex );
            }

            continue;
        }

        if ( ReservedKey( strFolded, bWorld ) || Reported.contains( strFolded ) )
            continue;

        if ( bManager )
        {
            bool bParsed{};
            const auto dblDelay = Text( strValue ).toDouble( &bParsed );

            if ( bParsed && std::isfinite( dblDelay ) )
                continue;
        }

        Reported.insert( strFolded );
        AddIssue( Results, MapIssueKind::UnknownKey,
                  QObject::tr( "The active FGD omits key %2 on %1." ).arg( Text( Definition.strName ), strOriginal ), Target, iLoopIndex );
    }
}

QString IssueLevel( MapIssueKind Kind )
{
    switch ( Kind )
    {
    case MapIssueKind::Geometry:
    case MapIssueKind::EmptySourceBrush:
    case MapIssueKind::PartialSource:
    case MapIssueKind::Serialization:
    case MapIssueKind::Projection:
    case MapIssueKind::InvalidProperty:
    case MapIssueKind::PointPosition:
        return QObject::tr( "Error" );
    case MapIssueKind::ReconstructedBrush:
    case MapIssueKind::UnknownClass:
    case MapIssueKind::UnknownKey:
    case MapIssueKind::DuplicateKey:
    case MapIssueKind::CompileLimit:
        return QObject::tr( "Information" );
    default:
        return QObject::tr( "Warning" );
    }
}

void CheckProperties( MapCheckResults_t &Results, const MapProperties &Properties, MapIssueTarget Target,
                      const MapEntity_t *pEntity = nullptr, const FGDClass_t *pClass = nullptr )
{
    QSet<QByteArray> Keys;
    const bool bManager = pEntity && FoldedMapName( pEntity->strClassName ) == "multi_manager";
    const EntityLinkSchema fnSchema = [pClass]( const MapEntity_t &, std::string_view strKey )
    {
        if ( pClass )
            for ( const auto &Field : pClass->Properties )
                if ( FoldedMapName( Field.strKey ) == FoldedMapName( strKey ) )
                    return FieldLinkRole( Field.strType );

        return EntityLinkRole::None;
    };
    const ManagerKeyResolver fnManager = [pClass]( const MapEntity_t &Entity, std::string_view strKey )
    {
        return ManagerTargetName( Entity, strKey, pClass );
    };

    for ( std::size_t i = 0; i < Properties.size(); ++i )
    {
        const auto &[strKey, strValue] = Properties[i];
        const auto Key = FoldedMapName( strKey );

        const auto strError = pEntity ? EntityPropertyError( *pEntity, strKey, strValue, fnSchema, fnManager ) : std::string{};

        if ( !strError.empty() )
            AddIssue( Results, MapIssueKind::InvalidProperty, Text( strError ), Target, i );
        else if ( strKey.empty() || EntityNameError( strKey ) || EntityNameError( strValue ) )
            AddIssue( Results, MapIssueKind::InvalidProperty, QObject::tr( "Empty key or unsupported quote, line break or null in '%1'." ).arg( Text( strKey ) ), Target, i );

        if ( !bManager && Keys.contains( Key ) && Key != "origin" && Key != "wad" )
            AddIssue( Results, MapIssueKind::DuplicateKey, QObject::tr( "Repeated key '%1'. Check whether the mod accepts multiple values." ).arg( Text( strKey ) ), Target, i );

        if ( Key == "targetname" && !strValue.empty() && strValue.find_first_of( "+-<>" ) == 0 )
            AddIssue( Results, MapIssueKind::BrokenConnection, QObject::tr( "Targetname '%1' begins with a possible use prefix. Check the mod's target rules." ).arg( Text( strValue ) ), Target, i );

        Keys.insert( Key );
    }
}

void CheckBrush( MapCheckResults_t &Results, const CDocument &Document, ObjectID_t ID, const CBrush &Brush, std::set<EntityId> &Origins )
{
    const auto &Vertices = Brush.Vertices();
    const auto &Faces = Brush.Faces();
    const FaceID_t First{ ID, 0 };

    if ( Faces.size() < 4 || Vertices.size() < 4 )
        AddIssue( Results, MapIssueKind::Geometry, QObject::tr( "Too few faces or corners for a closed solid." ), First );

    if ( !Document.BrushRecord( ID ).RedundantPlanes.empty() )
        AddIssue( Results, MapIssueKind::Contents, QObject::tr( "The source contains redundant planes. They have been retained." ), First );

    QSet<QByteArray> Contents;
    std::size_t nOrigin = 0;

    for ( std::size_t i = 0; i < Faces.size(); ++i )
    {
        const auto &Face = Faces[i];
        const FaceID_t Target{ ID, i };
        const auto &Plane = Face.Plane;
        const auto &Texture = Face.Texture;
        const auto &Loop = Face.Winding;
        Vec3 vecArea{};
        bool bPlanar = true;

        for ( std::size_t j = 0; j < Loop.size(); ++j )
        {
            const auto &Point = Vertices[Loop[j]];
            const auto &Next = Vertices[Loop[( j + 1 ) % Loop.size()]];
            vecArea = vecArea + Cross( Point - Vertices[Loop.front()], Next - Vertices[Loop.front()] );
            bPlanar &= std::abs( Dot( Point, Plane.vecNormal ) - Plane.dblDistance ) <= 1.0 / 128;
        }

        if ( Loop.size() < 3 || !IsFinite( vecArea ) || Dot( vecArea, vecArea ) == 0 || !Plane.Unit() )
            AddIssue( Results, MapIssueKind::Geometry, QObject::tr( "Degenerate face or invalid plane." ), Target );
        else if ( !bPlanar )
            AddIssue( Results, MapIssueKind::Geometry, QObject::tr( "Face corners do not lie on the same plane." ), Target );

        if ( Texture.vecScale.dblX == 0 || Texture.vecScale.dblY == 0 || !std::isfinite( Texture.vecScale.dblX ) || !std::isfinite( Texture.vecScale.dblY ) )
            AddIssue( Results, MapIssueKind::Projection, QObject::tr( "Invalid texture scale." ), Target );
        else if ( !Texture.ValidForNormal( Plane.vecNormal ) )
            AddIssue( Results, MapIssueKind::Projection, QObject::tr( "Invalid texture projection. Check for perpendicular texture axes." ), Target );

        const auto Name = FoldedMapName( Texture.strName );

        if ( Name == "origin" )
            ++nOrigin;
        else if ( Name.startsWith( '!' ) )
            Contents.insert( Name.contains( "lava" ) ? "lava" : Name.contains( "slime" ) ? "slime"
                                                                                         : "water" );
        else if ( Name.startsWith( "sky" ) )
            Contents.insert( "sky" );
        else if ( !Name.isEmpty() && Name != "null" && Name != "nodraw" && Name != "skip" && Name != "bevel" && !Name.startsWith( "content" ) )
            Contents.insert( "solid" );
    }

    if ( Contents.size() > 1 )
        AddIssue( Results, MapIssueKind::Contents, QObject::tr( "The solid mixes face contents. Check liquid, sky and solid faces." ), First );

    if ( nOrigin )
    {
        const auto Owner = Document.OwnerOf( ID );

        if ( !Owner || nOrigin != Faces.size() || !Origins.insert( *Owner ).second )
            AddIssue( Results, MapIssueKind::OriginBrush, QObject::tr( "Use one all-ORIGIN pivot brush per brush entity, outside worldspawn." ), First );
    }
}

void CheckAnimation( MapCheckResults_t &Results, const CTextureCatalog &Textures, const QByteArray &Name, FaceID_t Face, QSet<QByteArray> &Checked )
{
    if ( Name.size() < 3 || Name[0] != '+' )
        return;

    const auto Base = Name.mid( 2 );

    if ( Checked.contains( Base ) )
        return;

    Checked.insert( Base );

    for ( const auto First : { '0', 'a' } )
    {
        QString strMissing;

        for ( int i = 9; i >= 0; --i )
        {
            const auto Frame = "+" + QByteArray( 1, char( First + i ) ) + Base;

            if ( !Textures.Find( MaterialLabel( Frame.toStdString() ) ) && Frame != Name )
                continue;

            for ( int j = 0; j < i; ++j )
            {
                const auto strFrame = MaterialLabel( ( "+" + QByteArray( 1, char( First + j ) ) + Base ).toStdString() );

                if ( !Textures.Find( strFrame ) )
                {
                    strMissing = strFrame;
                    break;
                }
            }

            break;
        }

        if ( !strMissing.isEmpty() )
            AddIssue( Results, MapIssueKind::AnimatedTexture, QObject::tr( "Animated texture is missing frame %1." ).arg( strMissing ), Face );
    }
}

void CheckResource( MapCheckResults_t &Results, const GameProfile_t &Profile, const MapEntity_t &Entity, std::size_t i,
                    QMap<QString, std::pair<int, int>> &Models )
{
    const auto &[strKey, strValue] = Entity.Properties[i];
    auto strPath = Text( strValue ).replace( '\\', '/' );
    const auto strSuffix = QFileInfo( strPath ).suffix().toLower();
    const bool bModel = strSuffix == "mdl";
    const bool bSound = strSuffix == "wav" || strSuffix == "mp3" || strSuffix == "ogg";

    if ( !IsLiteralEntityName( strValue ) || ( !bModel && !bSound && strSuffix != "spr" ) )
        return;

    if ( bSound && !strPath.startsWith( "sound/", Qt::CaseInsensitive ) )
        strPath.prepend( "sound/" );

    PointEntityAsset_t Asset;
    Asset.strPath = strPath;

    if ( ResolveEntityAssetFile( Profile, Asset ).isEmpty() )
    {
        AddIssue( Results, MapIssueKind::MissingResource, QObject::tr( "Cannot resolve %1 in the active game profile." ).arg( strPath ), Entity.ID, i );

        return;
    }

    if ( !bModel || FoldedMapName( strKey ) != "model" )
        return;

    auto Found = Models.constFind( strPath );

    if ( Found == Models.cend() )
    {
        const auto Preview = ReadEntityStudioPreview( Profile, Asset );

        if ( !Preview )
        {
            AddIssue( Results, MapIssueKind::InvalidModel, QObject::tr( "Cannot read %1 or its companions." ).arg( strPath ), Entity.ID, i );

            return;
        }

        Found = Models.insert( strPath, { int( Preview->Sequences.size() ), int( Preview->Skins.size() ) } );
    }

    for ( const auto &[Key, nCount] : { std::pair{ "sequence", Found->first }, std::pair{ "skin", Found->second } } )
    {
        const auto Index = PropertyIndex( Entity, Key );

        if ( !Index )
            continue;

        bool bNumeric = false;
        const int iValue = Text( Entity.Properties[*Index].second ).toInt( &bNumeric );

        if ( bNumeric && ( iValue < 0 || iValue >= std::max( 1, nCount ) ) )
            AddIssue( Results, MapIssueKind::InvalidModel, QObject::tr( "Model %1 has no %2 %3." ).arg( strPath, Key ).arg( iValue ), Entity.ID, Index );
    }
}

void CheckLinks( MapCheckResults_t &Results, const MapEntity_t &Entity, const FGDClass_t *pClass, const QSet<QByteArray> &Names,
                 const QMap<QByteArray, QSet<QByteArray>> &Classes )
{
    const auto Source = FoldedMapName( Entity.strClassName );
    const bool bPath = Source == "path_track" || Source == "path_corner";

    if ( Source == "trigger_changelevel" )
    {
        const auto Landmark = FoldedMapName( PropertyValue( Entity, "landmark" ) );

        if ( Landmark.isEmpty() || !Classes.value( Landmark ).contains( "info_landmark" ) )
            AddIssue( Results, MapIssueKind::BrokenConnection, QObject::tr( "Set landmark to the name of an info_landmark in this map." ), Entity.ID, PropertyIndex( Entity, "landmark" ) );
    }

    for ( std::size_t i = 0; i < Entity.Properties.size(); ++i )
    {
        const auto &[strKey, strValue] = Entity.Properties[i];
        const auto Key = FoldedMapName( strKey );
        const auto Manager = ManagerTargetName( Entity, strKey, pClass );
        const auto strDestination = Manager.value_or( strValue );

        if ( !IsLiteralEntityName( strDestination ) || strDestination.find_first_of( "*?" ) != string_view::npos )
            continue;

        if ( !Manager && Key == "target" && ( Source == "trigger_changelevel" || Source == "info_landmark" ) )
            continue;

        auto Role = GetEntityLinkRole( Entity, strKey );

        if ( pClass )
        {
            for ( const auto &Field : pClass->Properties )
            {
                if ( FoldedMapName( Field.strKey ) != Key )
                    continue;

                const auto Type = FoldedMapName( Field.strType );

                if ( Type == "target_generic" )
                    Role = EntityLinkRole::None;
                else if ( Type == "target_destination" )
                    Role = EntityLinkRole::Target;

                break;
            }
        }

        if ( !Manager && Role != EntityLinkRole::Target )
            continue;

        const auto Destination = FoldedMapName( strDestination );

        if ( !Names.contains( Destination ) )
        {
            if ( !Manager && Key == "target" )
                AddIssue( Results, MapIssueKind::UnmatchedTarget, QObject::tr( "Unmatched 'target' field (%1)" ).arg( Text( strValue ) ), Entity.ID, i );
            else
                AddIssue( Results, MapIssueKind::BrokenConnection, QObject::tr( "%1 references missing target '%2'." ).arg( Text( strKey ), Text( strDestination ) ), Entity.ID, i );
        }
        else if ( bPath && ( Key == "target" || Key == "altpath" ) && Classes.contains( Destination ) && !Classes.value( Destination ).contains( Source ) )
        {
            AddIssue( Results, MapIssueKind::BrokenConnection, QObject::tr( "%1 does not point to another %2." ).arg( Text( strKey ), Text( Entity.strClassName ) ), Entity.ID, i );
        }
    }
}

struct CompilerOrder_t
{
    const CDocument &Document;
    const set<ObjectID_t> *pExcluded;
    const set<EntityId> HiddenPoints;
    set<ObjectID_t> Attached;
    vector<ObjectID_t> World;
    vector<vector<ObjectID_t>> Entities;

    bool Visible( ObjectID_t ID ) const
    {
        return !pExcluded || !pExcluded->contains( ID );
    }

    void AppendAttached( const MapSolid_t &Solid, vector<ObjectID_t> &BrushIDs )
    {
        const auto ID = std::get<ObjectID_t>( Solid.Geometry );
        Attached.insert( ID );

        if ( Visible( ID ) && Document.FindBrush( ID ) )
            BrushIDs.push_back( ID );
    }

    void Collect( const vector<MapObject_t> &Objects )
    {
        for ( const auto &Object : Objects )
        {
            if ( const auto *pSolid = std::get_if<MapSolid_t>( &Object.Data ) )
            {
                AppendAttached( *pSolid, World );
            }
            else if ( const auto *pGroup = std::get_if<MapGroup_t>( &Object.Data ) )
            {
                Collect( pGroup->Objects );
            }
            else
            {
                const auto &Entity = std::get<MapEntity_t>( Object.Data );
                vector<ObjectID_t> BrushIDs;

                for ( const auto &Solid : Entity.Solids )
                    AppendAttached( Solid, BrushIDs );

                if ( !BrushIDs.empty() || ( Entity.IsPoint() && !HiddenPoints.contains( Entity.ID ) ) )
                    Entities.push_back( std::move( BrushIDs ) );
            }
        }
    }

    void AppendLoose()
    {
        vector<vector<ObjectID_t>> Batches;
        std::map<ObjectID_t, std::size_t> Grouped;

        for ( const auto &[ID, Brush] : Document.Brushes() )
        {
            if ( Attached.contains( ID ) || !Visible( ID ) )
                continue;

            if ( const auto Group = Document.GroupOf( ID ) )
            {
                const auto [Row, bInserted] = Grouped.try_emplace( *Group, Batches.size() );

                if ( bInserted )
                    Batches.emplace_back();

                Batches[Row->second].push_back( ID );
            }
            else
            {
                Batches.push_back( { ID } );
            }
        }

        for ( const auto &Batch : Batches )
            World.insert( World.end(), Batch.begin(), Batch.end() );
    }
};

}

EntityReportResults_t ReportEntities( const CDocument &Document, const set<ObjectID_t> &HiddenBrushes,
                                      const set<EntityId> &HiddenPoints, const EntityReportFilter_t &Filter, const MapAnnotations_t *pAnnotations )
{
    EntityReportResults_t Results;
    Results.Rows.reserve( std::min( ROW_LIMIT, Document.Entities().size() ) );

    const auto fnBefore = [&]( const EntityReportRow_t &A, const EntityReportRow_t &B )
    {
        int iOrder = 0;

        switch ( Filter.iSortColumn )
        {
        case 0:
            iOrder = A.strClassName.compare( B.strClassName, Qt::CaseInsensitive );
            break;
        case 1:
            iOrder = A.strTargetName.compare( B.strTargetName, Qt::CaseInsensitive );
            break;
        case 2:
            iOrder = A.strTarget.compare( B.strTarget, Qt::CaseInsensitive );
            break;
        case 3:
            iOrder = int( B.Type ) - int( A.Type );
            break;
        case 4:
            iOrder = int( B.bHidden ) - int( A.bHidden );
            break;
        }

        if ( !iOrder )
            return A.ID < B.ID;

        return Filter.Order == Qt::AscendingOrder ? iOrder < 0 : iOrder > 0;
    };

    for ( const auto &[ID, pIndexed] : Document.Entities() )
    {
        const auto *pEntity = Document.FindEntity( ID );

        if ( !pEntity )
            continue;

        const auto Type = pEntity->IsPoint() ? EntityReportType::Point : EntityReportType::Brush;

        if ( Filter.Type != EntityReportType::Any && Filter.Type != Type )
            continue;

        const auto bHidden = ( pAnnotations && pEntity->IsPoint() && !pAnnotations->ShowsPoint( *pEntity ) ) || IsHidden( Document, *pEntity, HiddenBrushes, HiddenPoints );

        if ( ( Filter.Visibility == EntityReportVisibility::Visible && bHidden ) ||
             ( Filter.Visibility == EntityReportVisibility::Hidden && !bHidden ) )
            continue;

        auto strClassName = Text( pEntity->strClassName );

        if ( !Matches( strClassName, Filter.strClassName, false ) || !MatchesProperties( *pEntity, Filter ) )
            continue;

        ++Results.nTotal;

        if ( Filter.iSortColumn < 0 && Results.Rows.size() >= ROW_LIMIT )
            continue;

        // Peter: Sort across the whole map, even when the report only displays the first 4096 matches.
        EntityReportRow_t Row{ ID, std::move( strClassName ), Text( PropertyValue( *pEntity, "targetname" ) ),
                               Text( PropertyValue( *pEntity, "target" ) ), Type, bHidden };

        if ( Results.Rows.size() == ROW_LIMIT )
        {
            if ( !fnBefore( Row, Results.Rows.front() ) )
                continue;

            std::pop_heap( Results.Rows.begin(), Results.Rows.end(), fnBefore );
            Results.Rows.pop_back();
        }

        Results.Rows.push_back( std::move( Row ) );

        if ( Filter.iSortColumn >= 0 )
            std::push_heap( Results.Rows.begin(), Results.Rows.end(), fnBefore );
    }

    if ( Filter.iSortColumn >= 0 )
        std::sort_heap( Results.Rows.begin(), Results.Rows.end(), fnBefore );

    return Results;
}

MapCheckResults_t CheckMap( const CDocument &Document, const FGDCatalog_t *pClasses, const CTextureCatalog &Textures,
                            const GameProfile_t *pProfile, int nEntityLimit, int nModelLimit,
                            std::size_t iFirst, const QString &strSerializationProblem )
{
    MapCheckResults_t Results;
    Results.iFirst = iFirst;

    if ( !strSerializationProblem.isEmpty() )
        AddIssue( Results, MapIssueKind::Serialization, strSerializationProblem );

    const auto &Map = Document.Metadata();

    if ( Map.pSource && !Map.pSource->strFailure.empty() )
        AddIssue( Results, MapIssueKind::PartialSource,
                  QObject::tr( "%1 %2, byte %3. %4 Original source preserved. Save a Claw recovery copy to keep all changes." )
                      .arg( Text( Map.pSource->strFormat ), Text( Map.pSource->strVersion ) )
                      .arg( Map.pSource->iUndecoded )
                      .arg( Text( Map.pSource->strFailure ) ) );

    std::size_t nWindingTests = 1000000;

    for ( const auto &Item : RetainedMapRecords( Map ) )
    {
        if ( Results.nTotal < iFirst || Results.Issues.size() >= ROW_LIMIT )
        {
            ++Results.nTotal;
            continue;
        }

        const auto &Record = *Item.pRecord;
        const auto *pEntity = Item.Location.Owner ? Document.FindEntity( *Item.Location.Owner ) : nullptr;
        const auto strOwner = pEntity ? Text( pEntity->strClassName ) : QString{};
        const auto strReason = SourceProblem( Record, nWindingTests );
        AddIssue( Results, MapIssueKind::EmptySourceBrush, QObject::tr( "%1brush %2. %3%4" ).arg( strOwner.isEmpty() ? QString{} : strOwner + ", " ).arg( Record.iOrder + 1 ).arg( strReason, Item.bHidden ? QObject::tr( " Hidden by VisGroup." ) : QString{} ), Item.Location );
    }

    for ( const auto &[ID, Detail] : Document.ReconstructedBrushes() )
        AddIssue( Results, MapIssueKind::ReconstructedBrush, QObject::tr( "Reconstructed on import. %1" ).arg( Text( Detail ) ), ID );

    const bool bHasStart = std::ranges::any_of( Document.Entities(), [&]( const auto &Entry )
                                                {
                                                    const auto *pEntity = Document.FindEntity( Entry.first );

                                                    return pEntity && IsPlayerStart( *pEntity );
                                                } );

    if ( !bHasStart )
        AddIssue( Results, MapIssueKind::MissingPlayerStart, QObject::tr( "The map has no player start with a valid position." ) );

    QSet<QByteArray> Missing;
    QSet<QByteArray> Animations;
    std::set<EntityId> Origins;

    for ( const auto &[ID, Brush] : Document.Brushes() )
    {
        CheckBrush( Results, Document, ID, Brush, Origins );

        for ( std::size_t iIndex = 0; iIndex < Brush.Faces().size(); ++iIndex )
        {
            const FaceID_t Face{ ID, iIndex };
            const auto &strMaterial = Brush.Faces()[iIndex].Texture.strName;

            if ( strMaterial.empty() )
            {
                AddIssue( Results, MapIssueKind::EmptyMaterial, QObject::tr( "The face has no material assigned." ), Face );

                continue;
            }

            const auto strName = MaterialLabel( strMaterial );
            const auto Folded = FoldedMapName( strMaterial );

            CheckAnimation( Results, Textures, Folded, Face, Animations );

            if ( !Missing.contains( Folded ) && !Textures.Find( strName ) )
            {
                Missing.insert( Folded );
                AddIssue( Results, MapIssueKind::MissingMaterial,
                          QObject::tr( "Material %1 is unavailable in the active texture archives." ).arg( strName ), Face );
            }
        }
    }

    auto Names = MapTargetNames( Document );
    QMap<QByteArray, QSet<QByteArray>> NamedClasses;
    QMap<QString, std::pair<int, int>> Models;
    int nEntities = 1;
    int nModels = 1;

    for ( const auto &[ID, pIndexed] : Document.Entities() )
    {
        const auto pEntity = Document.FindEntity( ID );

        if ( !pEntity )
            continue;

        ++nEntities;
        const auto Name = FoldedMapName( PropertyValue( *pEntity, "targetname" ) );

        if ( !Name.isEmpty() )
            NamedClasses[Name].insert( FoldedMapName( pEntity->strClassName ) );

        if ( !pEntity->IsPoint() )
        {
            ++nModels;

            if ( pEntity->Solids.empty() )
                AddIssue( Results, MapIssueKind::Geometry, QObject::tr( "This entity contains only retained source planes and has no editable solids." ), ID );
        }

        if ( const auto pClass = pClasses ? pClasses->Find( pEntity->strClassName ) : nullptr )
            for ( const auto &Field : pClass->Properties )
                if ( FoldedMapName( Field.strType ) == "target_source" )
                    Names.insert( FoldedMapName( EntityProperty( *pEntity, Field.strKey ) ) );
    }

    if ( nEntityLimit > 0 && nEntities > nEntityLimit )
        AddIssue( Results, MapIssueKind::CompileLimit, QObject::tr( "%1 source entities exceed the configured budget of %2. Verify compiled counts." ).arg( nEntities ).arg( nEntityLimit ) );

    if ( nModelLimit > 0 && nModels > nModelLimit )
        AddIssue( Results, MapIssueKind::CompileLimit, QObject::tr( "%1 potential brush models exceed the configured budget of %2. The compiler may merge some." ).arg( nModels ).arg( nModelLimit ) );

    const auto &World = Document.Metadata().WorldProperties;
    CheckProperties( Results, World, {} );

    if ( const auto &RMF = Document.Metadata().RMF )
        for ( const auto &Path : RMF->Paths )
            if ( const auto strError = PathNameError( Path, nullptr ); !strError.empty() )
                AddIssue( Results, MapIssueKind::InvalidProperty, Text( Path.strName ) + " - " + Text( strError ), {} );
    QSet<QString> Archives;

    for ( const auto &strPath : Textures.ArchivePaths() )
        Archives.insert( QFileInfo( strPath ).fileName().toCaseFolded() );

    for ( std::size_t i = 0; i < World.size(); ++i )
    {
        const auto Key = FoldedMapName( World[i].first );
        const auto strValue = Text( World[i].second );

        if ( Key == "wad" )
        {
            for ( auto strPath : strValue.split( ';', Qt::SkipEmptyParts ) )
            {
                const auto strName = strPath.trimmed().replace( '\\', '/' ).section( '/', -1 );

                if ( !strName.isEmpty() && !Archives.contains( strName.toCaseFolded() ) )
                    AddIssue( Results, MapIssueKind::MissingResource, QObject::tr( "Referenced WAD %1 is not mounted." ).arg( strName ), {}, i );
            }
        }

        if ( pProfile && Key == "skyname" && !strValue.isEmpty() && !LoadSkyboxPreview( pProfile->ResourceRoots(), strValue ) )
            AddIssue( Results, MapIssueKind::MissingResource, QObject::tr( "Skybox %1 is missing or incomplete. Check all six sides." ).arg( strValue ), {}, i );
    }

    for ( const auto &[ID, pIndexed] : Document.Entities() )
    {
        const auto *pEntity = Document.FindEntity( ID );

        if ( !pEntity )
            continue;

        if ( const auto Problem = PointOriginProblem( *pEntity ) )
            AddIssue( Results, MapIssueKind::PointPosition,
                      QObject::tr( "%1 has invalid or conflicting origin coordinates." ).arg( Text( pEntity->strClassName ) ), ID, Problem->Property );

        const auto pClass = pClasses ? pClasses->Find( pEntity->strClassName ) : nullptr;
        CheckProperties( Results, pEntity->Properties, ID, pEntity, pClass );
        CheckLinks( Results, *pEntity, pClass, Names, NamedClasses );

        if ( pProfile )
            for ( std::size_t i = 0; i < pEntity->Properties.size(); ++i )
                CheckResource( Results, *pProfile, *pEntity, i, Models );

        if ( !pClasses || pClasses->Classes.empty() )
            continue;

        if ( !pClass )
        {
            AddIssue( Results, MapIssueKind::UnknownClass,
                      QObject::tr( "Class %1 is missing from the active FGD definitions." ).arg( Text( pEntity->strClassName ) ), ID );

            continue;
        }

        const auto Type = pEntity->IsPoint() ? FGDClassKind::Point : FGDClassKind::Solid;

        if ( pClass->KindValue != Type )
            AddIssue( Results, MapIssueKind::WrongClassType,
                      ( pEntity->IsPoint() ? QObject::tr( "Brush entity %1 has no solids." ) : QObject::tr( "Point class %1 owns solids." ) ).arg( Text( pEntity->strClassName ) ), ID );

        CheckKeys( Results, *pClass, pEntity->Properties, ID );

        if ( pClass->bStrict && pEntity->RMFSpawnFlags && !PropertyIndex( *pEntity, "spawnflags" ) )
        {
            for ( const auto &Field : pClass->Properties )
            {
                if ( FoldedMapName( Field.strKey ) != "spawnflags" )
                    continue;

                const auto strProblem = FGDValueError( Field, std::to_string( *pEntity->RMFSpawnFlags ) );

                if ( !strProblem.empty() )
                    AddIssue( Results, MapIssueKind::InvalidProperty, QObject::tr( "spawnflags. %1" ).arg( Text( strProblem ) ), ID );
            }
        }
    }

    if ( const auto *pWorld = pClasses ? pClasses->Find( "worldspawn" ) : nullptr )
        CheckKeys( Results, *pWorld, Document.Metadata().WorldProperties );

    return Results;
}

MapInformation_t MapInformation( const CDocument &Document, const CTextureCatalog &Textures )
{
    MapInformation_t Info;
    Info.iSolids = Document.Brushes().size();

    for ( const auto &[ID, pIndexed] : Document.Entities() )
    {
        if ( const auto *pEntity = Document.FindEntity( ID ) )
        {
            if ( pEntity->IsPoint() )
                ++Info.iPointEntities;
            else
                ++Info.iBrushEntities;
        }
    }

    for ( const auto &Texture : Textures.Textures() )
        Info.nCatalogDecodedBytes += static_cast<std::size_t>( Texture.Image.sizeInBytes() );

    QMap<QString, std::size_t> ArchiveRows;

    for ( const auto &strPath : Textures.ArchivePaths() )
    {
        ArchiveRows.insert( strPath, Info.Archives.size() );
        Info.Archives.push_back( { strPath } );
    }

    QSet<QByteArray> Referenced;

    for ( const auto &[ID, Brush] : Document.Brushes() )
    {
        Info.iFaces += Brush.Faces().size();

        for ( const auto &Face : Brush.Faces() )
        {
            const auto Folded = FoldedMapName( Face.Texture.strName );

            if ( Folded.isEmpty() || Referenced.contains( Folded ) )
                continue;

            Referenced.insert( Folded );
            const auto *pTexture = Textures.Find( MaterialLabel( Face.Texture.strName ) );

            if ( !pTexture )
            {
                ++Info.iUnresolvedTextures;

                continue;
            }

            const auto nBytes = static_cast<std::size_t>( pTexture->Image.sizeInBytes() );
            Info.nReferencedDecodedBytes += nBytes;
            const auto Position = ArchiveRows.constFind( pTexture->strArchivePath );

            if ( Position != ArchiveRows.constEnd() )
            {
                auto &Archive = Info.Archives[*Position];
                ++Archive.iReferencedTextures;
                Archive.nReferencedDecodedBytes += nBytes;
            }
        }
    }

    Info.iReferencedTextures = static_cast<std::size_t>( Referenced.size() );

    return Info;
}

std::optional<ObjectID_t> CompilerBrushAt( const CDocument &Document, std::size_t nZeroBasedEntityNumber,
                                           std::size_t nZeroBasedBrushNumber, const set<ObjectID_t> *pExcluded )
{
    CompilerOrder_t Order{ Document, pExcluded, pExcluded ? HiddenPointEntities( Document ) : set<EntityId>{}, {}, {}, {} };
    Order.Collect( Document.Metadata().Objects );

    if ( nZeroBasedEntityNumber == 0 )
        Order.AppendLoose();
    else if ( nZeroBasedEntityNumber > Order.Entities.size() )
        return {};

    const auto &Brushes = nZeroBasedEntityNumber == 0 ? Order.World : Order.Entities[nZeroBasedEntityNumber - 1];

    return nZeroBasedBrushNumber < Brushes.size() ? std::optional{ Brushes[nZeroBasedBrushNumber] } : std::nullopt;
}

CEntityReport::CEntityReport( QWidget &Parent, std::function<void()> fnRefresh,
                              std::function<void( const EntityReportAction_t & )> fnRun )
    : QDialog( &Parent )
{
    setAttribute( Qt::WA_DeleteOnClose );
    setObjectName( "EntityReport" );
    setWindowTitle( tr( "Entity Report" ) );
    resize( 780, 530 );

    auto pLayout = new QVBoxLayout( this );
    auto pFilters = new QFormLayout;
    pLayout->addLayout( pFilters );

    m_pType = new QComboBox( this );
    m_pType->setObjectName( "EntityReportType" );
    m_pType->addItems( { tr( "All entities" ), tr( "Point entities" ), tr( "Brush entities" ) } );
    pFilters->addRow( tr( "Type" ), m_pType );

    m_pVisibility = new QComboBox( this );
    m_pVisibility->setObjectName( "EntityReportVisibility" );
    m_pVisibility->addItems( { tr( "Any visibility" ), tr( "Visible" ), tr( "Hidden" ) } );
    pFilters->addRow( tr( "Visibility" ), m_pVisibility );

    m_pClasses = new QComboBox( this );
    m_pClasses->setEditable( true );
    auto pClassName = m_pClasses->lineEdit();
    pClassName->setObjectName( "EntityReportClass" );
    pFilters->addRow( tr( "Class contains" ), m_pClasses );

    m_pKey = new QLineEdit( this );
    m_pKey->setObjectName( "EntityReportKey" );
    pFilters->addRow( tr( "Key" ), m_pKey );

    m_pValue = new QLineEdit( this );
    m_pValue->setObjectName( "EntityReportValue" );
    pFilters->addRow( tr( "Value" ), m_pValue );

    m_pExact = new QCheckBox( tr( "Exact key and value match" ), this );
    m_pExact->setObjectName( "EntityReportExact" );
    pFilters->addRow( m_pExact );

    m_pTable = new QTableWidget( this );
    m_pTable->setObjectName( "EntityReportRows" );
    m_pTable->setAccessibleName( tr( "Matching entities" ) );
    m_pTable->setColumnCount( 5 );
    m_pTable->setHorizontalHeaderLabels( { tr( "Class" ), tr( "Targetname" ), tr( "Target" ),
                                           tr( "Type" ), tr( "Visibility" ) } );
    m_pTable->setSelectionBehavior( QAbstractItemView::SelectRows );
    m_pTable->setSelectionMode( QAbstractItemView::ExtendedSelection );
    m_pTable->setEditTriggers( QAbstractItemView::NoEditTriggers );
    m_pTable->setAlternatingRowColors( true );
    m_pTable->verticalHeader()->hide();

    for ( const int iColumn : { 0, 1, 2 } )
        m_pTable->horizontalHeader()->setSectionResizeMode( iColumn, QHeaderView::Stretch );

    for ( const int iColumn : { 3, 4 } )
        m_pTable->horizontalHeader()->setSectionResizeMode( iColumn, QHeaderView::ResizeToContents );

    pLayout->addWidget( m_pTable, 1 );

    m_pSummary = PlainLabel( {}, *this );
    m_pSummary->setObjectName( "EntityReportSummary" );
    pLayout->addWidget( m_pSummary );

    auto pButtons = new QDialogButtonBox( QDialogButtonBox::Close, this );
    auto pMark = AddAction( *pButtons, tr( "Mark" ), "EntityReportMark" );
    auto pCenter = AddAction( *pButtons, tr( "Mark + Go To" ), "EntityReportMarkGoTo" );
    auto pProperties = AddAction( *pButtons, tr( "Properties…" ), "EntityReportProperties" );
    auto pHide = AddAction( *pButtons, tr( "Hide" ), "EntityReportHide" );
    auto pRestore = AddAction( *pButtons, tr( "Restore" ), "EntityReportRestore" );
    pRestore->setToolTip( tr( "Remove temporary hides only. VisGroups, filters and the cordon still apply." ) );
    auto pRemove = AddAction( *pButtons, tr( "Delete" ), "EntityReportDelete" );
    pLayout->addWidget( pButtons );
    QObject::connect( pButtons, &QDialogButtonBox::rejected, this, &QDialog::reject );

    m_TypingDelay.setSingleShot( true );
    m_TypingDelay.setInterval( 110 );
    m_fnUpdateButtons = [this, pMark, pCenter, pProperties, pHide, pRestore, pRemove]
    {
        const auto nCount = m_TypingDelay.isActive() ? 0 : m_pTable->selectionModel()->selectedRows().size();
        pMark->setEnabled( nCount > 0 );
        pCenter->setEnabled( nCount > 0 );
        pProperties->setEnabled( nCount == 1 );
        pHide->setEnabled( nCount > 0 );
        pRestore->setEnabled( nCount > 0 );
        pRemove->setEnabled( nCount > 0 );
    };

    const auto fnChoose = [this, fnRun, pRestore]( EntityReportCommand Command )
    {
        const auto Selected = m_pTable->selectionModel()->selectedRows();

        if ( m_TypingDelay.isActive() || Selected.isEmpty() || ( Command == EntityReportCommand::Properties && Selected.size() != 1 ) )
            return;

        EntityReportAction_t ActionValue{ Command, {}, m_Version };

        for ( const auto &Row : Selected )
            ActionValue.Entities.push_back( m_Matches.Rows[Row.row()].ID );

        fnRun( ActionValue );

        if ( Command == EntityReportCommand::Restore )
            m_pSummary->setText( m_pSummary->text() + " - " + pRestore->toolTip() );
    };

    const auto fnBind = [this, fnChoose]( QPushButton *pButton, EntityReportCommand Command )
    {
        connect( pButton, &QPushButton::clicked, this, [fnChoose, Command]
                 {
                     fnChoose( Command );
                 } );
    };

    fnBind( pMark, EntityReportCommand::Mark );
    fnBind( pCenter, EntityReportCommand::MarkAndGoTo );
    fnBind( pProperties, EntityReportCommand::Properties );
    fnBind( pRemove, EntityReportCommand::Delete );
    fnBind( pHide, EntityReportCommand::Hide );
    fnBind( pRestore, EntityReportCommand::Restore );
    connect( m_pTable, &QTableWidget::cellDoubleClicked, pProperties, &QPushButton::click );
    connect( m_pTable->selectionModel(), &QItemSelectionModel::selectionChanged, this, m_fnUpdateButtons );
    connect( &m_TypingDelay, &QTimer::timeout, this, fnRefresh );

    for ( auto pField : { pClassName, m_pKey, m_pValue } )
        connect( pField, &QLineEdit::textChanged, this, [this]
                 {
                     m_TypingDelay.start();
                     m_fnUpdateButtons();
                 } );

    connect( m_pType, &QComboBox::currentIndexChanged, this, fnRefresh );
    connect( m_pVisibility, &QComboBox::currentIndexChanged, this, fnRefresh );
    connect( m_pExact, &QCheckBox::toggled, this, fnRefresh );

    auto pHeader = m_pTable->horizontalHeader();
    pHeader->setSectionsClickable( true );
    pHeader->setSortIndicator( -1, Qt::AscendingOrder );
    pHeader->setSortIndicatorShown( true );
    connect( pHeader, &QHeaderView::sortIndicatorChanged, this, fnRefresh );
}

void CEntityReport::Refresh( const CDocument &Document, const set<ObjectID_t> &HiddenBrushes, const set<EntityId> &HiddenPoints,
                             const MapAnnotations_t *pAnnotations, bool bForce )
{
    if ( !bForce && m_Version == Document.Version() )
        return;

    m_TypingDelay.stop();
    set<EntityId> Selected;

    if ( Document.Version().iDocumentID == m_Version.iDocumentID )
        for ( const auto &Row : m_pTable->selectionModel()->selectedRows() )
            Selected.insert( m_Matches.Rows[Row.row()].ID );

    const auto strClass = m_pClasses->currentText();

    if ( m_Version != Document.Version() )
    {
        m_Version = Document.Version();
        QSet<QString> MapClasses;

        for ( const auto &[ID, pEntity] : Document.Entities() )
            MapClasses.insert( Text( pEntity->strClassName ) );

        auto Classes = MapClasses.values();
        Classes.sort( Qt::CaseInsensitive );
        const QSignalBlocker Quiet( m_pClasses->lineEdit() );
        m_pClasses->clear();
        m_pClasses->addItems( Classes );
        m_pClasses->setCurrentIndex( -1 );
        m_pClasses->setEditText( strClass );
        EnableEntityClassSearch( *m_pClasses );
    }

    const auto pHeader = m_pTable->horizontalHeader();
    const EntityReportFilter_t Filter{ static_cast<EntityReportType>( m_pType->currentIndex() ),
                                       static_cast<EntityReportVisibility>( m_pVisibility->currentIndex() ), strClass,
                                       m_pKey->text(), m_pValue->text(), m_pExact->isChecked(),
                                       pHeader->sortIndicatorSection(), pHeader->sortIndicatorOrder() };
    m_Matches = ReportEntities( Document, HiddenBrushes, HiddenPoints, Filter, pAnnotations );

    const QSignalBlocker Quiet( m_pTable->selectionModel() );
    const int iScroll = m_pTable->verticalScrollBar()->value();
    m_pTable->clearSelection();
    m_pTable->setRowCount( static_cast<int>( m_Matches.Rows.size() ) );
    QItemSelection Selection;

    for ( int iRow = 0; iRow < m_pTable->rowCount(); ++iRow )
    {
        const auto &Row = m_Matches.Rows[iRow];
        const std::array Cells{ Row.strClassName, Row.strTargetName, Row.strTarget,
                                Row.Type == EntityReportType::Point ? tr( "Point" ) : tr( "Brush" ),
                                Row.bHidden ? tr( "Hidden" ) : tr( "Visible" ) };

        for ( int iColumn = 0; iColumn < m_pTable->columnCount(); ++iColumn )
        {
            if ( auto pItem = m_pTable->item( iRow, iColumn ) )
                pItem->setText( Cells[iColumn] );
            else
                m_pTable->setItem( iRow, iColumn, new QTableWidgetItem( Cells[iColumn] ) );
        }

        if ( Selected.contains( Row.ID ) )
            Selection.select( m_pTable->model()->index( iRow, 0 ), m_pTable->model()->index( iRow, m_pTable->columnCount() - 1 ) );
    }

    m_pTable->selectionModel()->select( Selection, QItemSelectionModel::Select );
    m_pTable->verticalScrollBar()->setValue( iScroll );
    const auto strNoun = m_Matches.nTotal == 1 ? tr( "matching entity" ) : tr( "matching entities" );
    m_pSummary->setText( RowCountText( m_Matches.Rows.size(), m_Matches.nTotal, strNoun ) );
    m_fnUpdateButtons();
}

bool CanRepairMaterial( MapIssueKind KindValue, const QString &strCurrentMaterial, const CTextureCatalog &Textures )
{
    if ( strCurrentMaterial.isEmpty() || std::ranges::any_of( strCurrentMaterial, []( QChar Character )
                                                              {
                                                                  return Character == '"' || Character.unicode() < 32 || Character.unicode() == 127;
                                                              } ) )
        return false;

    return KindValue == MapIssueKind::EmptyMaterial || ( KindValue == MapIssueKind::MissingMaterial && Textures.Find( strCurrentMaterial ) );
}

vector<std::pair<FaceID_t, TextureProjection_t>> MaterialRepairs( const CDocument &Document, const CTextureCatalog &Textures,
                                                                  const QString &strCurrentMaterial, MapIssueKind KindValue, FaceID_t Face, bool bAll )
{
    const auto *pBrush = Document.FindBrush( Face.Brush );

    if ( !pBrush || Face.iFace >= pBrush->Faces().size() || !CanRepairMaterial( KindValue, strCurrentMaterial, Textures ) )
        return {};

    const bool bMissing = KindValue == MapIssueKind::MissingMaterial;
    const auto &Original = pBrush->Faces()[Face.iFace].Texture;
    const auto Selected = FoldedMapName( Original.strName );

    if ( bMissing ? Selected.isEmpty() || Textures.Find( MaterialLabel( Original.strName ) ) : !Selected.isEmpty() )
        return {};

    const auto strReplacement = ( bMissing ? Textures.Find( strCurrentMaterial )->strName : strCurrentMaterial ).toStdString();
    vector<std::pair<FaceID_t, TextureProjection_t>> Fixes;
    const auto fnAdd = [&]( FaceID_t ID, const TextureProjection_t &ProjectionValue )
    {
        auto Edited = ProjectionValue;
        Edited.strName = strReplacement;
        Fixes.emplace_back( ID, std::move( Edited ) );
    };

    if ( !bMissing && !bAll )
    {
        fnAdd( Face, Original );

        return Fixes;
    }

    for ( const auto &[ID, Solid] : Document.Brushes() )
    {
        for ( std::size_t iLoopIndex = 0; iLoopIndex < Solid.Faces().size(); ++iLoopIndex )
        {
            const auto &Texture = Solid.Faces()[iLoopIndex].Texture;

            if ( FoldedMapName( Texture.strName ) == Selected ||
                 ( bMissing && bAll && !Texture.strName.empty() && !Textures.Find( MaterialLabel( Texture.strName ) ) ) )
                fnAdd( { ID, iLoopIndex }, Texture );
        }
    }

    return Fixes;
}

void ShowMapDiagnostics( QWidget &Parent, const CDocument &Document, const FGDCatalog_t *pClasses,
                         const CTextureCatalog &Textures, const QString &strCurrentMaterial,
                         const std::function<void( const MapDiagnosticAction_t & )> &fnHandle, const GameProfile_t *pProfile, const QString &strSerializationProblem )
{
    QDialog Dialog( &Parent );
    Dialog.setObjectName( "MapDiagnostics" );
    Dialog.setWindowTitle( QObject::tr( "Check map for problems" ) );
    Dialog.resize( 790, 480 );

    auto pLayout = new QVBoxLayout( &Dialog );
    auto pLimits = new QHBoxLayout;
    pLayout->addLayout( pLimits );
    auto Settings = OpenEditorSettings();
    const auto strKey = "Diagnostics/" + ( pProfile ? StoredProfileID( Settings, pProfile->strID ) : QStringLiteral( "default" ) ) + "/";
    const bool bXash = pProfile && pProfile->Engine == GameEngine::Xash3D;
    const auto fnLimit = [&]( const QString &strName, const QString &strLabel, int nDefault )
    {
        auto pField = new QSpinBox;
        pField->setRange( 0, int( MAX_MAP_OBJECTS ) );
        pField->setSpecialValueText( QObject::tr( "Off" ) );
        pField->setValue( Settings.value( strKey + strName, nDefault ).toInt() );
        pField->setToolTip( QObject::tr( "Advisory source counts. Adjust for this profile's compiler or use zero to disable." ) );
        pLimits->addWidget( new QLabel( strLabel ) );
        pLimits->addWidget( pField );

        return pField;
    };

    // Peter: These are reference budgets. Compilers can strip or combine source objects.
    // https://github.com/ValveSoftware/halflife/blob/master/utils/common/bspfile.h#L11-L19
    // https://github.com/FWGS/xash3d-fwgs/blob/master/common/bspfile.h#L61-L70
    pLimits->addWidget( new QLabel( bXash ? "Xash3D" : "GoldSrc" ) );
    auto pEntities = fnLimit( "entities", QObject::tr( "Entities" ), bXash ? 8192 : 1024 );
    auto pModels = fnLimit( "models", QObject::tr( "Brush models" ), bXash ? 2048 : 400 );
    auto pCopy = new QPushButton( QObject::tr( "Copy Details" ) );
    pLimits->addWidget( pCopy );
    auto pRecheck = new QPushButton( QObject::tr( "Recheck" ) );
    pLimits->addWidget( pRecheck );
    auto pIssues = new QListWidget( &Dialog );
    pIssues->setObjectName( "MapDiagnosticsRows" );
    pIssues->setAccessibleName( QObject::tr( "Map issues" ) );
    pIssues->setWordWrap( true );
    pIssues->setAlternatingRowColors( true );
    pLayout->addWidget( pIssues, 1 );

    auto pDetails = PlainLabel( {}, Dialog );
    pDetails->setObjectName( "MapDiagnosticsDetails" );
    pDetails->setWordWrap( true );
    pLayout->addWidget( pDetails );

    auto pSummary = PlainLabel( {}, Dialog );
    pSummary->setObjectName( "MapDiagnosticsSummary" );
    auto pPages = new QHBoxLayout;
    auto pPrevious = new QPushButton( QObject::tr( "Previous page" ) );
    auto pNext = new QPushButton( QObject::tr( "Next page" ) );
    pPages->addWidget( pSummary, 1 );
    pPages->addWidget( pPrevious );
    pPages->addWidget( pNext );
    pLayout->addLayout( pPages );

    auto pButtons = new QDialogButtonBox( QDialogButtonBox::Close, &Dialog );
    auto pNavigate = AddAction( *pButtons, QObject::tr( "Go to error" ), "MapDiagnosticsNavigate" );
    auto pProperties = AddAction( *pButtons, QObject::tr( "Properties..." ), "MapDiagnosticsProperties" );
    auto pFix = AddAction( *pButtons, QObject::tr( "Fix" ), "MapDiagnosticsFix" );
    auto pFixAll = AddAction( *pButtons, QObject::tr( "Fix all (of type)" ), "MapDiagnosticsFixAll" );
    pLayout->addWidget( pButtons );
    QObject::connect( pButtons, &QDialogButtonBox::rejected, &Dialog, &QDialog::reject );

    MapCheckResults_t Results;
    DocumentVersion_t Version;
    QString strSwatch;
    const auto fnSelected = [&]() -> const MapIssue_t *
    {
        const auto iRow = pIssues->currentRow();

        return iRow < 0 ? nullptr : &Results.Issues[static_cast<std::size_t>( iRow )];
    };

    QObject::connect( pCopy, &QPushButton::clicked, &Dialog, [&]
                      {
                          if ( const auto *pIssue = fnSelected() )
                              QGuiApplication::clipboard()->setText( TargetLabel( pIssue->Target ) + "\n" + pIssue->strMessage + "\n" + pDetails->text() );
                      } );

    const auto fnUpdateButtons = [&]
    {
        const auto *pIssue = fnSelected();
        const auto *pID = pIssue ? std::get_if<EntityId>( &pIssue->Target ) : nullptr;
        const bool bRetained = pIssue && std::holds_alternative<RetainedMapBrushLocation_t>( pIssue->Target );
        const bool bPartial = pIssue && pIssue->KindValue == MapIssueKind::PartialSource;
        const bool bReconstructed = pIssue && pIssue->KindValue == MapIssueKind::ReconstructedBrush;
        pProperties->setText( bRetained ? QObject::tr( "Inspect / Repair..." ) : bPartial ? QObject::tr( "Show Original..." )
                                                                                          : QObject::tr( "Properties..." ) );
        pNavigate->setText( bRetained || bReconstructed ? QObject::tr( "Select and Centre" ) : QObject::tr( "Go to error" ) );
        pNavigate->setEnabled( bRetained || bReconstructed || pID || ( pIssue && std::holds_alternative<FaceID_t>( pIssue->Target ) ) );
        pProperties->setEnabled( bRetained || bPartial || pID || ( pIssue && ( pIssue->PropertyRow || std::holds_alternative<FaceID_t>( pIssue->Target ) ) ) );
        bool bFixable = false;
        QString strHelp;

        if ( pIssue )
        {
            switch ( pIssue->KindValue )
            {
            case MapIssueKind::EmptyMaterial:
            case MapIssueKind::MissingMaterial:
                bFixable = CanRepairMaterial( pIssue->KindValue, strSwatch, Textures );

                if ( pIssue->KindValue == MapIssueKind::EmptyMaterial )
                    strHelp = bFixable ? QObject::tr( "Fix assigns %1 to this face. Fix all fills every empty face." ).arg( strSwatch )
                                       : QObject::tr( "Choose a current material to fill the empty face." );
                else
                    strHelp = bFixable ? QObject::tr( "Fix replaces every use of this missing material with %1. Fix all replaces every missing material." ).arg( strSwatch )
                                       : QObject::tr( "Mount the missing texture archive or choose an available material for replacement." );

                break;
            case MapIssueKind::Serialization:
                strHelp = QObject::tr( "Keep full precision with Save Recovery Copy. Inspect the reported surfaces before retrying this format." );
                break;
            case MapIssueKind::PartialSource:
                strHelp = QObject::tr( "Some records could not be decoded. Inspect the preserved source at the failure location." );
                break;
            case MapIssueKind::ReconstructedBrush:
                strHelp = QObject::tr( "This editable solid was fitted to the JMF face boundaries. Double-click to inspect it. The shifts describe the original import." );

                break;
            case MapIssueKind::EmptySourceBrush:
                strHelp = QObject::tr( "The original brush is preserved. Inspect the vertices, planes and texture projection. Preview a repair before applying it." );

                break;
            case MapIssueKind::PointPosition:
            {
                const auto *pPoint = pID ? Document.FindEntity( *pID ) : nullptr;
                const auto Problem = pPoint ? PointOriginProblem( *pPoint ) : std::nullopt;
                bFixable = Problem && Problem->RepairValue;
                strHelp = bFixable ? QObject::tr( "Fix restores damaged origin fields from the saved coordinates %1. Fix all repairs points with a single known position." ).arg( Text( *Problem->RepairValue ) )
                                   : QObject::tr( "Choose the intended coordinates in Properties." );

                break;
            }
            case MapIssueKind::UnknownKey:
                strHelp = QObject::tr( "FGD advisory. The game may use this field. Open Properties to inspect its stored key and value." );

                break;
            case MapIssueKind::UnknownClass:
            case MapIssueKind::WrongClassType:
                strHelp = QObject::tr( "FGD advisory. Check the game configuration and inspect the entity class in Properties." );

                break;
            case MapIssueKind::UnmatchedTarget:
                strHelp = QObject::tr( "Open Properties to check the destination against the intended entity or path name." );

                break;
            case MapIssueKind::MissingPlayerStart:
                strHelp = QObject::tr( "Place a player start at the intended spawn position." );

                break;
            default:
                strHelp = pIssue->strMessage;

                break;
            }
        }

        pDetails->setVisible( !strHelp.isEmpty() );
        pDetails->setText( strHelp );
        pFix->setEnabled( bFixable );
        pFixAll->setEnabled( bFixable );
    };

    const auto OpenedVersion = Document.Version();
    const auto fnRefresh = [&]
    {
        const int iRow = pIssues->currentRow();
        const QSignalBlocker Quiet( pIssues );
        const auto strProblem = Document.Version() == OpenedVersion ? strSerializationProblem : QString{};
        Results = CheckMap( Document, pClasses, Textures, pProfile, pEntities->value(), pModels->value(), Results.iFirst, strProblem );

        if ( Results.iFirst && Results.Issues.empty() )
            Results = CheckMap( Document, pClasses, Textures, pProfile, pEntities->value(), pModels->value(), 0, strProblem );

        pPrevious->setVisible( Results.nTotal > ROW_LIMIT );
        pNext->setVisible( Results.nTotal > ROW_LIMIT );
        pPrevious->setEnabled( Results.iFirst > 0 );
        pNext->setEnabled( Results.nTotal > Results.iFirst + ROW_LIMIT );
        Version = Document.Version();
        strSwatch = strCurrentMaterial;
        pIssues->clear();

        for ( const auto &Issue : Results.Issues )
        {
            const auto strTarget = TargetLabel( Issue.Target );
            const auto strDetail = strTarget.isEmpty() ? Issue.strMessage : QObject::tr( "%1 · %2" ).arg( strTarget, Issue.strMessage );
            pIssues->addItem( IssueLevel( Issue.KindValue ) + " - " + strDetail );
        }

        if ( pIssues->count() )
            pIssues->setCurrentRow( std::clamp( iRow, 0, pIssues->count() - 1 ) );

        const auto strNoun = Results.nTotal == 1 ? QObject::tr( "issue" ) : QObject::tr( "issues" );
        if ( Results.nTotal > ROW_LIMIT )
            pSummary->setText( QObject::tr( "Showing issues %1-%2 of %3" ).arg( Results.iFirst + 1 ).arg( Results.iFirst + Results.Issues.size() ).arg( Results.nTotal ) );
        else
            pSummary->setText( Results.nTotal == 0 ? QObject::tr( "No map issues found." ) : RowCountText( Results.Issues.size(), Results.nTotal, strNoun ) );

        fnUpdateButtons();
    };

    const auto fnChoose = [&]( MapDiagnosticCommand Command )
    {
        if ( Document.Version() != Version || strSwatch != strCurrentMaterial )
        {
            fnRefresh();

            return;
        }

        const auto *pIssue = fnSelected();

        if ( !pIssue || ( Command == MapDiagnosticCommand::Navigate && !pNavigate->isEnabled() ) )
            return;

        const MapDiagnosticAction_t ActionValue{ Command, *pIssue };
        const bool bInspect = Command == MapDiagnosticCommand::Navigate || Command == MapDiagnosticCommand::Properties;

        if ( bInspect )
            Dialog.accept();

        fnHandle( ActionValue );

        if ( !bInspect )
            fnRefresh();
    };

    QObject::connect( pPrevious, &QPushButton::clicked, &Dialog, [&]
                      {
                          Results.iFirst -= std::min( ROW_LIMIT, Results.iFirst );
                          fnRefresh();
                          pIssues->setCurrentRow( 0 );
                      } );
    QObject::connect( pNext, &QPushButton::clicked, &Dialog, [&]
                      {
                          Results.iFirst += ROW_LIMIT;
                          fnRefresh();
                          pIssues->setCurrentRow( 0 );
                      } );
    QObject::connect( pRecheck, &QPushButton::clicked, &Dialog, [&]
                      {
                          Settings.setValue( strKey + "entities", pEntities->value() );
                          Settings.setValue( strKey + "models", pModels->value() );
                          fnRefresh();
                      } );
    QObject::connect( pIssues, &QListWidget::currentRowChanged, &Dialog, fnUpdateButtons );
    QObject::connect( pIssues, &QListWidget::itemDoubleClicked, &Dialog, [&]
                      {
                          fnChoose( MapDiagnosticCommand::Navigate );
                      } );

    QObject::connect( pNavigate, &QPushButton::clicked, &Dialog, [&]
                      {
                          fnChoose( MapDiagnosticCommand::Navigate );
                      } );

    QObject::connect( pProperties, &QPushButton::clicked, &Dialog, [&]
                      {
                          fnChoose( MapDiagnosticCommand::Properties );
                      } );

    QObject::connect( pFix, &QPushButton::clicked, &Dialog, [&]
                      {
                          fnChoose( MapDiagnosticCommand::Fix );
                      } );

    QObject::connect( pFixAll, &QPushButton::clicked, &Dialog, [&]
                      {
                          fnChoose( MapDiagnosticCommand::FixAll );
                      } );

    fnRefresh();
    Dialog.exec();
}

void ShowMapInformation( QWidget &Parent, const MapInformation_t &Info )
{
    QDialog Dialog( &Parent );
    Dialog.setObjectName( "MapInformation" );
    Dialog.setWindowTitle( QObject::tr( "Map Information" ) );
    Dialog.resize( 720, 470 );

    auto pLayout = new QVBoxLayout( &Dialog );
    auto pSummary = new QFormLayout;
    pLayout->addLayout( pSummary );
    const QLocale Locale;
    const auto fnCount = [&]( std::size_t iValue )
    {
        return Locale.toString( static_cast<qulonglong>( iValue ) );
    };

    const auto fnBytes = [&]( std::size_t iValue )
    {
        return Locale.formattedDataSize( static_cast<qint64>( iValue ), 2, QLocale::DataSizeIecFormat );
    };

    pSummary->addRow( QObject::tr( "Solids" ), PlainLabel( fnCount( Info.iSolids ), Dialog ) );
    pSummary->addRow( QObject::tr( "Faces" ), PlainLabel( fnCount( Info.iFaces ), Dialog ) );
    pSummary->addRow( QObject::tr( "Point entities" ), PlainLabel( fnCount( Info.iPointEntities ), Dialog ) );
    pSummary->addRow( QObject::tr( "Brush entities" ), PlainLabel( fnCount( Info.iBrushEntities ), Dialog ) );
    pSummary->addRow( QObject::tr( "Referenced textures" ), PlainLabel( fnCount( Info.iReferencedTextures ), Dialog ) );
    pSummary->addRow( QObject::tr( "Unresolved textures" ), PlainLabel( fnCount( Info.iUnresolvedTextures ), Dialog ) );
    pSummary->addRow( QObject::tr( "Decoded referenced images" ), PlainLabel( fnBytes( Info.nReferencedDecodedBytes ), Dialog ) );
    pSummary->addRow( QObject::tr( "Decoded image data in active catalog" ), PlainLabel( fnBytes( Info.nCatalogDecodedBytes ), Dialog ) );

    if ( Info.Archives.empty() )
    {
        pLayout->addWidget( PlainLabel( QObject::tr( "No texture archives are mounted." ), Dialog ) );
        pLayout->addStretch( 1 );
    }
    else
    {
        auto pArchives = new QTableWidget( static_cast<int>( Info.Archives.size() ), 3, &Dialog );
        pArchives->setObjectName( "MapInformationArchives" );
        pArchives->setAccessibleName( QObject::tr( "Mounted texture archives" ) );
        pArchives->setHorizontalHeaderLabels( { QObject::tr( "Mounted texture archive" ), QObject::tr( "Referenced textures" ),
                                                QObject::tr( "Decoded referenced data" ) } );
        pArchives->setEditTriggers( QAbstractItemView::NoEditTriggers );
        pArchives->verticalHeader()->hide();
        pArchives->horizontalHeader()->setSectionResizeMode( 0, QHeaderView::Stretch );
        pArchives->horizontalHeader()->setSectionResizeMode( 1, QHeaderView::ResizeToContents );
        pArchives->horizontalHeader()->setSectionResizeMode( 2, QHeaderView::ResizeToContents );

        for ( int iLoopIndex = 0; iLoopIndex < pArchives->rowCount(); ++iLoopIndex )
        {
            const auto &Archive = Info.Archives[static_cast<std::size_t>( iLoopIndex )];
            auto pArchiveName = new QTableWidgetItem( QFileInfo( Archive.strPath ).fileName() );
            pArchiveName->setToolTip( QStringLiteral( "<qt>%1</qt>" ).arg( Archive.strPath.toHtmlEscaped() ) );
            pArchives->setItem( iLoopIndex, 0, pArchiveName );
            pArchives->setItem( iLoopIndex, 1, new QTableWidgetItem( fnCount( Archive.iReferencedTextures ) ) );
            pArchives->setItem( iLoopIndex, 2, new QTableWidgetItem( fnBytes( Archive.nReferencedDecodedBytes ) ) );
        }

        pLayout->addWidget( pArchives, 1 );
    }

    auto pButtons = new QDialogButtonBox( QDialogButtonBox::Close, &Dialog );
    QObject::connect( pButtons, &QDialogButtonBox::rejected, &Dialog, &QDialog::reject );
    pLayout->addWidget( pButtons );
    Dialog.exec();
}

}
