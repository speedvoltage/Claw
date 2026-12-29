#include "path_editing.h"
#include "entity_helpers.h"
#include "map_window.h"
#include "assets/fgd.h"
#include "core/entity_editing.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <string>
#include <vector>

namespace claw
{

using std::string;
using std::vector;

namespace
{

constexpr int MAX_BEVEL_SEGMENTS = 128;

// Peter: Reserve a slot for worldspawn in the original SDK map budget.
// https://github.com/ValveSoftware/halflife/blob/master/utils/common/bspfile.h#L11-L18
constexpr int MAX_PATH_MAP_ENTITIES = 1024;

double Length( Vec3 vecDelta )
{
    return std::sqrt( Dot( vecDelta, vecDelta ) );
}

Vec3 StoredOrigin( Vec3 P )
{
    return { float( P.dblX ), float( P.dblY ), float( P.dblZ ) };
}

bool NeutralField( const OpenMap_t &Map, const MapEntity_t &Entity, const string &strKey, const string &strValue )
{
    const auto Key = FoldedEntityName( strKey );

    if ( Key == "origin" || Key == "classname" || Key == "targetname" || Key == "target" || strValue.empty() )
        return true;

    if ( Key == "speed" || Key == "wait" || Key == "delay" || Key == "spawnflags" || Key == "angle" )
    {
        bool bValid = false;
        const auto dblValue = QString::fromStdString( strValue ).toDouble( &bValid );

        return bValid && dblValue == 0;
    }

    if ( Key == "angles" && strValue == "0 0 0" )
        return true;

    if ( Key == "message" || Key == "netname" || Key == "altpath" || Key == "killtarget" || Key == "master" )
        return false;

    const auto pClass = Map.pClassCatalog ? Map.pClassCatalog->Find( Entity.strClassName ) : nullptr;

    if ( pClass )
        for ( const auto &Field : pClass->Properties )
            if ( FoldedEntityName( Field.strKey ) == Key )
                return Field.DefaultValue == strValue;

    return false;
}

bool InsertPath( vector<MapObject_t> &Objects, EntityId Middle, vector<MapObject_t> &Interior )
{
    for ( auto It = Objects.begin(); It != Objects.end(); ++It )
    {
        if ( auto pGroup = std::get_if<MapGroup_t>( &It->Data ) )
        {
            if ( InsertPath( pGroup->Objects, Middle, Interior ) )
                return true;
        }
        else if ( auto pEntity = std::get_if<MapEntity_t>( &It->Data ); pEntity && pEntity->ID == Middle )
        {
            It = Objects.erase( It );
            Objects.insert( It, std::make_move_iterator( Interior.begin() ), std::make_move_iterator( Interior.end() ) );

            return true;
        }
    }

    return false;
}

}

QString PlanPathChange( OpenMap_t &Map, PathCommand Command, PathChange_t &Change )
{
    Change = {};
    const auto &Selected = Map.PointSelection;
    const auto &Doc = Map.Document;
    const bool bMerge = Command == PathCommand::Merge;

    if ( !Map.Editing.GetSelection().empty() || Selected.size() != ( bMerge ? 2u : 1u ) )
        return bMerge ? "Select two endpoints." : "Select one path node.";

    const auto pStart = Doc.FindEntity( *Selected.begin() );

    if ( !pStart || ( pStart->strClassName != "path_corner" && pStart->strClassName != "path_track" && !Map.Annotations.PathClasses.contains( FoldedEntityName( pStart->strClassName ) ) ) )
        return "Select a path_corner, path_track or an FGD path node.";

    const auto &Index = Map.CurrentEntityTargets();
    std::map<EntityId, vector<EntityId>> Neighbors;
    std::map<EntityId, EntityId> Next;
    std::map<EntityId, EntityId> Previous;
    std::set<EntityId> Unsafe;

    for ( const auto &[ID, pNode] : Doc.Entities() )
    {
        if ( !pNode || pNode->strClassName != pStart->strClassName )
            continue;

        for ( const auto &[Key, Value] : pNode->Properties )
        {
            const auto Field = FoldedEntityName( Key );

            if ( Value.empty() || ( Field != "target" && Field != "altpath" ) )
                continue;

            const auto Found = Index.Named.find( FoldedEntityName( Value ) );

            if ( Found == Index.Named.end() || Found->second.size() != 1 )
            {
                Unsafe.insert( ID );
                continue;
            }

            const auto pOther = Found->second.front();

            if ( !pOther || pOther == pNode || pOther->strClassName != pNode->strClassName || Doc.FindEntity( pOther->ID ) != pOther )
            {
                Unsafe.insert( ID );
                continue;
            }

            Neighbors[ID].push_back( pOther->ID );
            Neighbors[pOther->ID].push_back( ID );

            if ( Field != "target" || !Next.emplace( ID, pOther->ID ).second || !Previous.emplace( pOther->ID, ID ).second )
                Unsafe.insert( ID );
        }
    }

    const auto fnCollect = [&]( EntityId Start )
    {
        vector<EntityId> Pending{ Start };

        while ( !Pending.empty() )
        {
            const auto ID = Pending.back();
            Pending.pop_back();

            if ( !Change.Nodes.insert( ID ).second )
                continue;

            const auto &Links = Neighbors[ID];
            Pending.insert( Pending.end(), Links.begin(), Links.end() );
        }
    };

    fnCollect( pStart->ID );

    if ( Command == PathCommand::Select )
    {
        std::erase_if( Change.Nodes, [&]( EntityId ID )
                       {
                           return Map.HiddenPoints.contains( ID );
                       } );

        return {};
    }

    if ( bMerge )
    {
        if ( Change.Nodes.contains( *Selected.rbegin() ) )
            return "These nodes already belong to the same path.";

        fnCollect( *Selected.rbegin() );
    }

    std::set<string> Names;

    for ( auto ID : Change.Nodes )
    {
        const auto pNode = Doc.FindEntity( ID );

        if ( !pNode || !pNode->IsPoint() || pNode->strClassName != pStart->strClassName || Map.HiddenPoints.contains( ID ) )
            return "The entire path must consist of visible points of the same class.";

        const auto strName = FoldedEntityName( EntityProperty( *pNode, "targetname" ) );
        const auto Found = Index.Named.find( strName );

        if ( !IsLiteralEntityName( strName ) || Found == Index.Named.end() || Found->second.size() != 1 )
            return "Every path node needs a unique literal targetname.";

        Names.insert( strName );

        if ( Unsafe.contains( ID ) )
            return "This path has a branch, alternate track, missing target or ambiguous link.";

        if ( pNode->RMFSpawnFlags.value_or( 0 ) )
            return "This path uses gameplay flags.";

        std::set<string> Keys;

        for ( const auto &[Key, Value] : pNode->Properties )
            if ( !Keys.insert( FoldedEntityName( Key ) ).second || !NeutralField( Map, *pNode, Key, Value ) )
                return QString( "Check '%1' on %2 before changing the path." ).arg( QString::fromStdString( Key ), QString::fromStdString( strName ) );
    }

    for ( const auto &Link : Index.Links )
    {
        if ( Names.contains( Link.strDestination ) &&
             ( !Link.pSource || !Change.Nodes.contains( Link.pSource->ID ) || Link.KindValue != EntityTargets_t::LinkKind::Path ) )
            return "An external entity references this path. Check its connections first.";
    }

    for ( const auto &[ID, pEntity] : Doc.Entities() )
        if ( pEntity && !Map.Annotations.PathKey( *pEntity ).empty() && Names.contains( FoldedEntityName( EntityProperty( *pEntity, "message" ) ) ) )
            return "A pass event targets this path.";

    for ( const auto &[Key, Value] : Doc.Metadata().WorldProperties )
        if ( Names.contains( FoldedEntityName( Value ) ) )
            return "Worldspawn references this path.";

    const auto fnName = [&]( EntityId ID )
    {
        return string( EntityProperty( *Doc.FindEntity( ID ), "targetname" ) );
    };
    const auto fnLink = [&]( EntityId From, EntityId To )
    {
        return QString::fromStdString( fnName( From ) + " -> " + fnName( To ) );
    };

    if ( Command == PathCommand::Reverse )
    {
        if ( Change.Nodes.size() < 2 )
            return "This node has no links.";

        if ( Change.Nodes.size() == 2 && Next.contains( pStart->ID ) && Previous.contains( pStart->ID ) )
            return "A loop with two nodes already connects in both directions.";

        for ( auto ID : Change.Nodes )
            Change.Targets[ID] = Previous.contains( ID ) ? fnName( Previous.at( ID ) ) : string{};

        const auto From = Next.contains( pStart->ID ) ? pStart->ID : Previous.at( pStart->ID );
        Change.strLink = fnLink( Next.at( From ), From );
    }
    else if ( Command == PathCommand::Split )
    {
        if ( !Next.contains( pStart->ID ) )
            return "Select the node just before the connection to remove.";

        Change.strLink = fnLink( pStart->ID, Next.at( pStart->ID ) );
        Change.Targets[pStart->ID] = {};
    }
    else
    {
        auto From = pStart->ID;
        auto To = *Selected.rbegin();

        if ( Next.contains( From ) || Previous.contains( To ) )
            std::swap( From, To );

        if ( Next.contains( From ) || Previous.contains( To ) )
            return "Select the free end of one path and the start of another.";

        Change.strLink = fnLink( From, To );
        Change.Targets[From] = fnName( To );

        if ( !Next.contains( To ) && !Previous.contains( From ) )
            Change.strOtherDirection = fnLink( To, From );
    }

    return {};
}

QString ResolvePathCorner( OpenMap_t &Map, PathCorner_t &Corner )
{
    if ( !Map.Editing.GetSelection().empty() || Map.PointSelection.size() != 1 )
        return "Select one middle path_track or path_corner.";

    const auto pB = Map.Document.FindEntity( *Map.PointSelection.begin() );

    if ( !pB || ( pB->strClassName != "path_corner" && pB->strClassName != "path_track" ) )
        return "Select a path_track or path_corner.";

    const auto &Targets = Map.CurrentEntityTargets();
    const auto strName = FoldedEntityName( EntityProperty( *pB, "targetname" ) );
    const auto strNext = FoldedEntityName( EntityProperty( *pB, "target" ) );
    const MapEntity_t *pA = nullptr;

    for ( const auto &Link : Targets.Links )
    {
        if ( Link.strDestination != strName )
            continue;

        if ( pA || Link.KindValue != EntityTargets_t::LinkKind::Path || FoldedEntityName( EntityProperty( *Link.pSource, "target" ) ) != strName )
            return "This corner is referenced by another path, switch or gameplay entity.";

        pA = Link.pSource;
    }

    const auto pC = Targets.First( strNext );

    if ( !pA || !pC || pA == pB || pB == pC || pA == pC )
        return "The corner needs a distinct predecessor and successor.";

    Corner = { pA->ID, pB->ID, pC->ID, {}, pB->strClassName, string( EntityProperty( *pB, "targetname" ) ) };

    for ( const auto pNode : { pA, pB, pC } )
    {
        if ( !pNode->IsPoint() || pNode->strClassName != Corner.strClass || Map.Document.FindEntity( pNode->ID ) != pNode || Map.HiddenPoints.contains( pNode->ID ) )
            return "All three nodes must be visible ordinary points of the same path class.";

        const auto Name = FoldedEntityName( EntityProperty( *pNode, "targetname" ) );
        const auto Found = Targets.Named.find( Name );

        if ( !IsLiteralEntityName( Name ) || Found == Targets.Named.end() || Found->second.size() != 1 ||
             ( pNode == pC && Name != strNext ) )
            return "Every node needs a unique literal targetname.";

        std::set<string> Keys;

        for ( const auto &[Key, Value] : pNode->Properties )
        {
            const auto Field = FoldedEntityName( Key );

            if ( ( Field == "target" || Field == "targetname" || Field == "origin" ) && !Keys.insert( Field ).second )
                return "Duplicate path properties make this corner ambiguous.";

            if ( ( Field == "altpath" && !Value.empty() ) || ( pNode == pB && !NeutralField( Map, *pNode, Key, Value ) ) )
                return QStringLiteral( "Cannot move this corner safely. Check '%1'." ).arg( QString::fromStdString( Key ) );
        }

        const auto Origin = EntityOrigin( *pNode );

        if ( !Origin || !IsFinite( *Origin ) )
            return "A path origin is invalid.";

        Corner.Controls.push_back( *Origin );
    }

    if ( const auto pClass = Map.pClassCatalog ? Map.pClassCatalog->Find( pB->strClassName ) : nullptr )
    {
        for ( const auto &Field : pClass->Properties )
        {
            if ( Field.DefaultValue && !Field.DefaultValue->empty() && EntityProperty( *pB, Field.strKey ).empty() &&
                 !NeutralField( Map, *pB, Field.strKey, *Field.DefaultValue ) )
                return QStringLiteral( "Check the gameplay default for '%1'." ).arg( QString::fromStdString( Field.strKey ) );
        }
    }

    if ( pB->RMFSpawnFlags.value_or( 0 ) != 0 )
        return "The middle node has gameplay flags.";

    // Peter: Path pass events can target the corner even without a loaded FGD.
    for ( const auto &[ID, pEntity] : Map.Document.Entities() )
    {
        if ( !Map.Annotations.PathKey( *pEntity ).empty() && FoldedEntityName( EntityProperty( *pEntity, "message" ) ) == strName )
            return "A path pass event references the middle node.";
    }

    for ( const auto &[Key, Value] : Map.Document.Metadata().WorldProperties )
        if ( FoldedEntityName( Value ) == strName )
            return "The world references the middle node.";

    return {};
}

PathDraft_t BevelPath( const vector<Vec3> &Controls, double dblRadius, int nSegments, double dblTolerance )
{
    PathDraft_t Draft;
    Draft.strIssue = "Choose a finite radius and three distinct points.";

    if ( Controls.size() != 3 || !std::isfinite( dblRadius ) || dblRadius <= 0 || !std::isfinite( dblTolerance ) || dblTolerance < 0 )
        return Draft;

    const auto A = Controls[0];
    const auto B = Controls[1];
    const auto C = Controls[2];
    const double dblIn = Length( B - A );
    const double dblOut = Length( C - B );

    if ( !std::isfinite( dblIn + dblOut ) || std::min( dblIn, dblOut ) < 1e-6 )
        return Draft;

    const auto U = ( B - A ) * ( 1 / dblIn );
    const auto V = ( C - B ) * ( 1 / dblOut );
    const double dblCos = std::clamp( Dot( U, V ), -1.0, 1.0 );

    if ( std::abs( dblCos ) >= 1 - 1e-10 )
    {
        Draft.strIssue = "A straight line or reversal has no stable bevel plane.";

        return Draft;
    }

    const double dblAngle = std::acos( dblCos );
    const double dblSlope = std::tan( dblAngle * 0.5 );
    const double R = std::min( dblRadius, std::min( dblIn, dblOut ) / dblSlope );
    const double dblDistance = R * dblSlope;
    const double dblEpsilon = 1e-10 * std::max( dblIn, dblOut );
    const auto S = dblIn - dblDistance <= dblEpsilon ? A : B - U * dblDistance;
    const auto E = dblOut - dblDistance <= dblEpsilon ? C : B + V * dblDistance;
    const auto W = ( V - U * dblCos ) * ( 1 / std::sin( dblAngle ) );
    Draft.dblRadius = R;
    Draft.vecHandle = S;

    if ( dblTolerance > 0 )
    {
        const double dblStep = std::min( std::numbers::pi / 12, 4 * std::asin( std::sqrt( std::min( 1.0, dblTolerance / ( 2 * R ) ) ) ) );
        const double dblCount = std::ceil( dblAngle / dblStep - 1e-12 );

        if ( dblCount > MAX_BEVEL_SEGMENTS )
        {
            Draft.strIssue = QStringLiteral( "%1 nodes exceed the 128-segment limit. Increase deviation." ).arg( dblCount + 1 + ( S != A ) + ( E != C ) );

            return Draft;
        }

        nSegments = std::max( 2, int( dblCount ) );
    }

    if ( nSegments < 2 || nSegments > MAX_BEVEL_SEGMENTS )
    {
        Draft.strIssue = "Use 2 to 128 arc segments.";

        return Draft;
    }

    const auto fnSample = [&]( int i, int n )
    {
        if ( !i )
            return S;

        if ( i == n )
            return E;

        const double a = dblAngle * i / n;

        return S + U * ( R * std::sin( a ) ) + W * ( R * ( 1 - std::cos( a ) ) );
    };

    for ( ; nSegments <= MAX_BEVEL_SEGMENTS; ++nSegments )
    {
        Draft.Nodes.clear();
        Draft.nSegments = nSegments;
        Draft.dblDeviation = 2 * R * std::pow( std::sin( dblAngle / ( 4 * nSegments ) ), 2 );

        if ( S != A )
            Draft.Nodes.push_back( A );

        Draft.iMiddle = Draft.Nodes.size() + nSegments / 2;

        for ( int i = 0; i <= nSegments; ++i )
            Draft.Nodes.push_back( fnSample( i, nSegments ) );

        if ( E != C )
            Draft.Nodes.push_back( C );

        if ( !dblTolerance )
            break;

        // Peter: At the tolerance boundary, allow for endpoint drift at RMF precision.
        double dblDrift = 0;

        for ( const auto P : Draft.Nodes )
            dblDrift = std::max( dblDrift, Length( P - StoredOrigin( P ) ) );

        if ( Draft.dblDeviation + dblDrift <= dblTolerance + 1e-10 )
            break;
    }

    if ( nSegments > MAX_BEVEL_SEGMENTS )
    {
        Draft.strIssue = "The requested deviation cannot be guaranteed at RMF precision within 128 segments.";

        return Draft;
    }

    Draft.strIssue.clear();

    for ( int i = 0; i <= 128; ++i )
        Draft.Guide.push_back( fnSample( i, 128 ) );

    return Draft;
}

namespace
{

double ChordDistance( Vec3 P, Vec3 A, Vec3 B )
{
    const auto Axis = B - A;
    const double dblSquared = Dot( Axis, Axis );
    const double t = dblSquared > 0 ? std::clamp( Dot( P - A, Axis ) / dblSquared, 0.0, 1.0 ) : 0;

    return Length( P - ( A + Axis * t ) );
}

struct Cubic_t
{
    Vec3 A, B, C, D;

    void Split( double t, Cubic_t &Left, Cubic_t &Right ) const
    {
        const auto fnMix = [t]( Vec3 P, Vec3 Q )
        {
            return P + ( Q - P ) * t;
        };
        const auto AB = fnMix( A, B );
        const auto BC = fnMix( B, C );
        const auto CD = fnMix( C, D );
        const auto ABC = fnMix( AB, BC );
        const auto BCD = fnMix( BC, CD );
        const auto Point = fnMix( ABC, BCD );
        Left = { A, AB, ABC, Point };
        Right = { Point, BCD, CD, D };
    }

    bool Append( PathDraft_t &Draft, double dblTolerance, int nDepth = 0 ) const
    {
        if ( Draft.Nodes.size() >= MAX_PATH_MAP_ENTITIES || nDepth > 18 )
            return false;

        double dblError = 0;

        // Peter: The whole span is in the convex hull of these controls. A midpoint test misses inflections.
        for ( auto P : { A, B, C, D } )
        {
            dblError = std::max( dblError, ChordDistance( P, A, D ) );
            dblError = std::max( dblError, ChordDistance( P, StoredOrigin( A ), StoredOrigin( D ) ) );
        }

        if ( dblTolerance > 0 && dblError > dblTolerance )
        {
            Cubic_t Left;
            Cubic_t Right;
            Split( 0.5, Left, Right );

            return Left.Append( Draft, dblTolerance, nDepth + 1 ) && Right.Append( Draft, dblTolerance, nDepth + 1 );
        }

        if ( !IsFinite( D ) || Length( StoredOrigin( D ) - StoredOrigin( A ) ) < 1e-5 )
            return false;

        Draft.dblDeviation = std::max( Draft.dblDeviation, dblError );
        Draft.Nodes.push_back( D );

        return true;
    }
};

}

PathDraft_t DrawPathCurve( const vector<Vec3> &Points, int nSegments, double dblTolerance )
{
    PathDraft_t Draft;
    Draft.strIssue = "Click to place two controls. Shift-click to extend. Drag a control to adjust it.";

    if ( Points.size() < 2 )
        return Draft;

    Draft.strIssue = "Subdivision exceeds the node or precision limit. Reduce segments or increase deviation.";

    if ( Points.size() >= MAX_PATH_MAP_ENTITIES || !std::isfinite( dblTolerance ) || dblTolerance < 0 ||
         nSegments < 1 || nSegments > 128 || ( !dblTolerance && nSegments * ( Points.size() - 1 ) >= MAX_PATH_MAP_ENTITIES ) )
        return Draft;

    for ( std::size_t i = 0; i < Points.size(); ++i )
    {
        if ( !IsFinite( Points[i] ) || ( i && Length( StoredOrigin( Points[i] ) - StoredOrigin( Points[i - 1] ) ) < 1e-5 ) )
        {
            Draft.strIssue = "Separate coincident control points.";
            return Draft;
        }
    }

    Draft.Nodes.push_back( Points.front() );
    Draft.Guide.push_back( Points.front() );

    for ( std::size_t i = 1; i < Points.size(); ++i )
    {
        const auto B = Points[i - 1];
        const auto C = Points[i];
        const auto A = i >= 2 ? Points[i - 2] : B * 2 - C;
        const auto D = i + 1 < Points.size() ? Points[i + 1] : C * 2 - B;
        const double h0 = std::sqrt( Length( B - A ) );
        const double h1 = std::sqrt( Length( C - B ) );
        const double h2 = std::sqrt( Length( D - C ) );
        const auto Slope = ( C - B ) * ( 1 / h1 );
        const auto In = ( B - A ) * ( 1 / h0 ) + Slope - ( C - A ) * ( 1 / ( h0 + h1 ) );
        const auto Out = Slope + ( D - C ) * ( 1 / h2 ) - ( D - B ) * ( 1 / ( h1 + h2 ) );
        Cubic_t Span{ B, B + In * ( h1 / 3 ), C - Out * ( h1 / 3 ), C };

        for ( int j = 1; j < 32; ++j )
        {
            Cubic_t Left;
            Cubic_t Right;
            Span.Split( j / 32.0, Left, Right );
            Draft.Guide.push_back( Left.D );
        }

        Draft.Guide.push_back( C );

        if ( !dblTolerance )
        {
            for ( int n = nSegments; n > 1; --n )
            {
                Cubic_t Left;
                Cubic_t Right;
                Span.Split( 1.0 / n, Left, Right );

                if ( !Left.Append( Draft, 0 ) )
                    return Draft;

                Span = Right;
            }
        }

        if ( !Span.Append( Draft, dblTolerance ) )
            return Draft;
    }

    Draft.nSegments = int( Draft.Nodes.size() ) - 1;
    Draft.strIssue.clear();

    return Draft;
}

QString ValidatePath( OpenMap_t &Map, const PathDraft_t &Draft, int nExisting, int nExtent )
{
    if ( !Draft.strIssue.isEmpty() )
        return Draft.strIssue;

    const auto nTotal = Map.Document.Entities().size() + Map.CurrentEntityTargets().LegacyNodes.size() + 1 + Draft.Nodes.size() - nExisting;

    if ( nTotal > MAX_PATH_MAP_ENTITIES )
        return QStringLiteral( "%1 map entities exceed the SDK limit of 1024. Reduce subdivision." ).arg( nTotal );

    std::optional<Vec3> Previous;

    for ( auto P : Draft.Nodes )
    {
        if ( !IsFinite( P ) || std::max( { std::abs( P.dblX ), std::abs( P.dblY ), std::abs( P.dblZ ) } ) > nExtent )
            return "Generated path exceeds the map boundaries.";

        // Peter: RMF point origins use floats. Reject links that would collapse on reload.
        const Vec3 Stored = StoredOrigin( P );

        if ( Previous && Length( Stored - *Previous ) < 1e-5 )
            return "Two path nodes would coincide at map precision.";

        Previous = Stored;
    }

    return {};
}

vector<MapEntity_t> PathEntities( OpenMap_t &Map, const PathDraft_t &Draft, const PathCorner_t *pCorner, string strClass, string strBase )
{
    const auto fnSchema = [&Map]( const MapEntity_t &Entity, std::string_view Key )
    {
        return Map.FGDLinkRole( Entity, Key );
    };
    const auto fnManager = [&Map]( const MapEntity_t &Entity, std::string_view Key )
    {
        return Map.ManagerTarget( Entity, Key );
    };
    auto Reserved = ReservedLinkNames( Map.Document, fnSchema, fnManager );
    MapEntity_t World;
    World.strClassName = "worldspawn";
    World.Properties = Map.Document.Metadata().WorldProperties;
    ReserveEntityLinks( Reserved, World, fnSchema, fnManager );
    for ( const auto &[ID, pEntity] : Map.Document.Entities() )
    {
        if ( !Map.Annotations.PathKey( *pEntity ).empty() )
            Reserved.insert( FoldedEntityName( EntityProperty( *pEntity, "message" ) ) );
    }

    CEntityNameAllocator Names( std::move( Reserved ) );
    vector<MapEntity_t> Nodes( Draft.Nodes.size() );

    for ( std::size_t i = 0; i < Nodes.size(); ++i )
    {
        auto &Node = Nodes[i];

        if ( pCorner && ( !i || i == Draft.iMiddle || i + 1 == Nodes.size() ) )
        {
            const auto ID = !i ? pCorner->First : i == Draft.iMiddle ? pCorner->Middle
                                                                     : pCorner->Last;
            Node = *Map.Document.FindEntity( ID );

            if ( ID != pCorner->Middle )
                continue;
        }
        else
        {
            Node.strClassName = strClass;

            if ( pCorner )
                Node.Header = Map.Document.FindEntity( pCorner->Middle )->Header;

            const auto Name = Names.Next( strBase );

            if ( Name.size() > 254 || !IsLiteralEntityName( Name ) )
                return {};

            AssignEntityProperty( Node, "targetname", Name );
        }

        if ( !SetEntityOrigin( Node, Draft.Nodes[i] ) )
            return {};
    }

    for ( std::size_t i = 1; i < Nodes.size(); ++i )
        AssignEntityProperty( Nodes[i - 1], "target", string( EntityProperty( Nodes[i], "targetname" ) ) );

    return Nodes;
}

std::optional<EditResult> CommitPath( CDocument &Document, const PathCorner_t *pCorner, vector<MapEntity_t> Nodes )
{
    if ( Nodes.size() < ( pCorner ? 3u : 2u ) )
        return {};

    auto Metadata = Document.Metadata();
    vector<MapObject_t> Interior;

    if ( pCorner )
    {
        VisitMapEntities( Metadata.Objects, [&]( MapEntity_t &Entity )
                          {
                              if ( Entity.ID == pCorner->First )
                                  Entity = Nodes.front();

                              return true;
                          } );

        for ( std::size_t i = 1; i + 1 < Nodes.size(); ++i )
            Interior.push_back( { std::move( Nodes[i] ) } );

        if ( !InsertPath( Metadata.Objects, pCorner->Middle, Interior ) )
            return {};
    }
    else
    {
        for ( auto &Node : Nodes )
            Metadata.Objects.push_back( { std::move( Node ) } );
    }

    auto Edit = Document.BeginEdit();
    Edit.SetMetadata( std::move( Metadata ) );

    return Document.Commit( Edit );
}

}
