#include "brush_editing.h"

#include "camera_material.h"
#include "core/entity_editing.h"
#include "core/entity_links.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <sstream>

namespace pble
{
    namespace
    {
        constexpr double TOLERANCE = 1e-7;

        struct PlacementRoot_t
        {
            std::vector<ObjectID_t> Solids;
            std::vector<EntityId> Points;
            std::vector<Vec3> Geometry;
            std::vector<Vec3> Samples;
            std::optional<Vec3> ModelUp;
        };

        Vec3 EntityAngles( const MapEntity_t &Entity )
        {
            const auto strText = EntityProperty( Entity, "angles" );
            std::istringstream Input{ std::string( strText ) };
            Input.imbue( std::locale::classic() );
            Vec3 vecResult;

            if ( Input >> vecResult.dblX >> vecResult.dblY >> vecResult.dblZ && IsFinite( vecResult ) )
                return vecResult;

            const double dblYaw = EntityNumber( Entity, "angle", 0 );

            return dblYaw == -1 ? Vec3{ -90, 0, 0 } : dblYaw == -2 ? Vec3{ 90, 0, 0 }
                                                                   : Vec3{ 0, dblYaw, 0 };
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

            return QStringLiteral( "%1 %2 %3" ).arg( dblPitch * dblDegrees, 0, 'g', 14 ).arg( dblYaw * dblDegrees, 0, 'g', 14 ).arg( dblRoll * dblDegrees, 0, 'g', 14 ).toStdString();
        }

        BrushTransform_t AlignUp( Vec3 vecUp, Vec3 vecNormal )
        {
            const auto vecAxis = Cross( vecUp, vecNormal );
            const double dblCosine = std::clamp( Dot( vecUp, vecNormal ), -1.0, 1.0 );

            if ( dblCosine > 1 - 1e-14 )
                return {};

            if ( dblCosine < -1 + 1e-14 )
            {
                const auto vecSide = std::abs( vecUp.dblX ) < 0.8 ? Vec3{ 1, 0, 0 } : Vec3{ 0, 1, 0 };
                const auto vecCrossAxis = Cross( vecUp, vecSide );
                const auto vecAlong = vecCrossAxis * ( 1 / std::sqrt( Dot( vecCrossAxis, vecCrossAxis ) ) );
                const auto fnReverse = [vecAlong]( Vec3 vecV )
                {
                    return vecAlong * ( 2 * Dot( vecAlong, vecV ) ) - vecV;
                };

                return { fnReverse( { 1, 0, 0 } ), fnReverse( { 0, 1, 0 } ), fnReverse( { 0, 0, 1 } ), {} };
            }

            const auto fnRotated = [&]( Vec3 vecVector )
            {
                return vecVector + Cross( vecAxis, vecVector ) + Cross( vecAxis, Cross( vecAxis, vecVector ) ) * ( 1 / ( 1 + dblCosine ) );
            };

            return { fnRotated( { 1, 0, 0 } ), fnRotated( { 0, 1, 0 } ), fnRotated( { 0, 0, 1 } ), {} };
        }

        std::optional<Plane_t> SupportBelow( const CDocument &Document, const PlacementRoot_t &Root, const std::set<ObjectID_t> &Selected,
                                             const ViewState_t &View )
        {
            std::optional<Plane_t> Nearest;
            double dblBest = std::numeric_limits<double>::infinity();

            for ( const auto &[ID, Brush] : Document.Brushes() )
            {
                if ( Selected.contains( ID ) || View.HiddenBrushes.contains( ID ) || !VisibleMaterialBrush( Brush, View.Preferences ) )
                    continue;

                const auto &Bounds = Brush.Bounds();

                for ( const auto vecSample : Root.Samples )
                {
                    if ( vecSample.dblX < Bounds.vecMins.dblX - TOLERANCE || vecSample.dblX > Bounds.vecMaxs.dblX + TOLERANCE ||
                         vecSample.dblY < Bounds.vecMins.dblY - TOLERANCE || vecSample.dblY > Bounds.vecMaxs.dblY + TOLERANCE )
                        continue;

                    for ( const auto &Face : Brush.Faces() )
                    {
                        const auto &Plane = Face.Plane;

                        if ( Plane.vecNormal.dblZ <= TOLERANCE )
                            continue;

                        if ( !VisibleMaterialFace( Face, View.Preferences ) )
                            continue;

                        const double dblDistance = ( Dot( Plane.vecNormal, vecSample ) - Plane.dblDistance ) / Plane.vecNormal.dblZ;

                        if ( dblDistance < -TOLERANCE || dblDistance >= dblBest )
                            continue;

                        const Vec3 vecAt{ vecSample.dblX, vecSample.dblY, vecSample.dblZ - dblDistance };

                        if ( std::ranges::any_of( Brush.Faces(), [&]( const BrushFace_t &SideValue )
                                                  {
                                                      return Dot( SideValue.Plane.vecNormal, vecAt ) > SideValue.Plane.dblDistance + TOLERANCE;
                                                  } ) )
                            continue;

                        dblBest = dblDistance;
                        Nearest = Plane;
                    }
                }
            }

            return Nearest;
        }

        void AddPointGeometry( PlacementRoot_t &Root, const PointEntityView_t *pDisplay, const MapEntity_t &Entity, Bounds_t Box, Vec3 vecOrigin )
        {
            if ( pDisplay && pDisplay->Studio )
            {
                const auto &Studio = *pDisplay->Studio;
                const auto Pose = Studio.Pose( 0 );
                const auto iBefore = Root.Geometry.size();
                Studio.VisitMeshes( [&]( const StudioMesh_t &Mesh, const StudioTexture_t * )
                                    {
                                        for ( const auto &Vertex : Mesh.Triangles )
                                        {
                                            const auto vecP = Vertex.vecPosition;

                                            if ( Vertex.iBone < Pose.size() )
                                                Root.Geometry.push_back( vecOrigin + Pose[Vertex.iBone].Apply( { vecP.x(), vecP.y(), vecP.z() } ) );
                                        }
                                    } );

                if ( Root.Geometry.size() != iBefore )
                    return;
            }

            const auto Basis = EntityBasis( Entity );

            for ( const auto dblX : { Box.vecMins.dblX, Box.vecMaxs.dblX } )
                for ( const auto dblY : { Box.vecMins.dblY, Box.vecMaxs.dblY } )
                    for ( const auto dblZ : { Box.vecMins.dblZ, Box.vecMaxs.dblZ } )
                        Root.Geometry.push_back( vecOrigin + Basis.Apply( Vec3{ dblX, dblY, dblZ } - vecOrigin ) );
        }
    }

    void BrushEditing::TransformPointHandle( MapEntity_t &Entity, const BrushTransform_t &Transform, HandleMode Handle ) const
    {
        const auto strType = FoldedEntityName( Entity.strClassName );

        if ( Handle == HandleMode::Resize )
        {
            if ( EntityProperty( Entity, "scale" ).empty() && strType != "env_sprite" && strType != "env_glow" &&
                 !( m_fnPointScalable && m_fnPointScalable( Entity ) ) )
                return;

            const std::array Factors{ std::abs( Transform.vecXAxis.dblX ), std::abs( Transform.vecYAxis.dblY ), std::abs( Transform.vecZAxis.dblZ ) };
            const double dblFactor = *std::ranges::max_element( Factors, {}, []( double dblValue )
                                                                {
                                                                    return std::abs( dblValue - 1 );
                                                                } );

            const double dblOriginal = EntityNumber( Entity, "scale", 1 );
            const double dblScale = ( dblOriginal > 0 ? dblOriginal : 1 ) * dblFactor;

            if ( dblFactor != 1 && dblScale > TOLERANCE )
                AssignEntityProperty( Entity, "scale", QString::number( dblScale, 'g', 14 ).toStdString() );
        }
        else if ( Handle == HandleMode::Rotate )
        {
            RotatePointHandle( Entity, Transform );
        }
    }

    void BrushEditing::RotatePointHandle( MapEntity_t &Entity, const BrushTransform_t &Transform )
    {
        const auto strType = FoldedEntityName( Entity.strClassName );
        auto angAngles = EntityAngles( Entity );
        const bool bSpotlightPitch = ( strType == "light_spot" || strType == "light_environment" ) && !EntityProperty( Entity, "pitch" ).empty();

        if ( bSpotlightPitch )
            angAngles.dblX = -EntityNumber( Entity, "pitch", 0 );

        const auto Rotated = BrushTransform_t::Rotation( { angAngles.dblZ, angAngles.dblX, angAngles.dblY } ).Then( Transform );
        const bool bLegacy = !EntityProperty( Entity, "angle" ).empty() && EntityProperty( Entity, "angles" ).empty();

        if ( bLegacy && std::abs( Rotated.vecXAxis.dblZ ) < TOLERANCE && std::abs( Rotated.vecYAxis.dblZ ) < TOLERANCE && Rotated.vecZAxis.dblZ > 0 )
        {
            const double dblYaw = std::atan2( Rotated.vecXAxis.dblY, Rotated.vecXAxis.dblX ) * 180.0 / std::numbers::pi;
            AssignEntityProperty( Entity, "angle", QString::number( dblYaw, 'g', 14 ).toStdString() );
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
            AssignEntityProperty( Entity, "pitch", QString::number( std::asin( std::clamp( Rotated.vecXAxis.dblZ, -1.0, 1.0 ) ) * 180.0 / std::numbers::pi, 'g', 14 ).toStdString() );
    }

    bool BrushEditing::DropSelection( const ViewState_t &View, bool bAlign )
    {
        std::map<MapMemberID, PlacementRoot_t> Roots;

        for ( const auto ID : m_Selection )
        {
            const auto *pBrush = m_Document.FindBrush( ID );

            if ( !pBrush )
                continue;

            MapMemberID Key = ID;

            if ( m_SelectionLevel == SelectionLevel::Groups )
            {
                if ( const auto Group = m_Document.GroupOf( ID ) )
                    Key = *Group;
                else if ( const auto Owner = m_Document.OwnerOf( ID ) )
                    Key = *Owner;
            }

            auto &Root = Roots[Key];
            Root.Solids.push_back( ID );
            Root.Geometry.insert( Root.Geometry.end(), pBrush->Vertices().begin(), pBrush->Vertices().end() );
            const auto vecCenter = ( pBrush->Bounds().vecMins + pBrush->Bounds().vecMaxs ) * 0.5;
            Root.Samples.push_back( vecCenter );

            for ( const auto vecVertex : pBrush->Vertices() )
                Root.Samples.push_back( { vecVertex.dblX, vecVertex.dblY, vecCenter.dblZ } );
        }

        for ( const auto ID : m_PointSelection )
        {
            const auto *pEntity = m_Document.FindEntity( ID );
            const auto Origin = pEntity ? EntityOrigin( *pEntity ) : std::nullopt;

            if ( !Origin )
                continue;

            MapMemberID Key = ID;

            if ( m_SelectionLevel == SelectionLevel::Groups )
                if ( const auto Group = m_Document.GroupOf( ID ) )
                    Key = *Group;

            auto &Root = Roots[Key];
            Root.Points.push_back( ID );
            Root.Samples.push_back( *Origin );
            const PointEntityView_t *pDisplay = nullptr;

            if ( View.pPointEntities )
            {
                const auto It = std::ranges::find( View.pPointEntities->Points, ID, &PointEntityView_t::ID );

                if ( It != View.pPointEntities->Points.end() )
                    pDisplay = &*It;
            }

            if ( Root.Points.size() == 1 && pDisplay && pDisplay->Studio )
                Root.ModelUp = pDisplay->Studio->Rotation.vecZAxis;

            const auto Box = m_fnPointBounds ? m_fnPointBounds( *pEntity )
                                             : Bounds_t{ *Origin + DEFAULT_POINT_ENTITY_BOUNDS.vecMins, *Origin + DEFAULT_POINT_ENTITY_BOUNDS.vecMaxs };
            AddPointGeometry( Root, pDisplay, *pEntity, Box, *Origin );
        }

        auto Edit = m_Document.BeginEdit();
        std::map<ObjectID_t, BrushTransform_t> BrushTransforms;
        std::map<EntityId, MapEntity_t> Entities;
        bool bMoved = false;

        for ( auto &[Key, Root] : Roots )
        {
            if ( Root.Geometry.empty() )
                continue;

            Bounds_t Box{ Root.Geometry.front(), Root.Geometry.front() };

            for ( const auto vecP : Root.Geometry )
                for ( auto pAxis : { &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ } )
                {
                    Box.vecMins.*pAxis = std::min( Box.vecMins.*pAxis, vecP.*pAxis );
                    Box.vecMaxs.*pAxis = std::max( Box.vecMaxs.*pAxis, vecP.*pAxis );
                }

            const auto vecCenter = ( Box.vecMins + Box.vecMaxs ) * 0.5;
            const auto Floor = SupportBelow( m_Document, Root, m_Selection, View );

            if ( !Floor )
                continue;

            Vec3 vecUp{ 0, 0, 1 };

            if ( bAlign && !Root.Solids.empty() )
            {
                const auto *pBrush = m_Document.FindBrush( Root.Solids.front() );
                const auto Bottom = std::ranges::min_element( pBrush->Faces(), {}, []( const BrushFace_t &F )
                                                              {
                                                                  return F.Plane.vecNormal.dblZ;
                                                              } );

                vecUp = Bottom->Plane.vecNormal * -1;
            }
            else if ( bAlign && !Root.Points.empty() )
            {
                vecUp = Root.ModelUp.value_or( EntityBasis( *m_Document.FindEntity( Root.Points.front() ) ).vecZAxis );
            }

            const auto Rotation = bAlign ? AlignUp( vecUp, Floor->vecNormal ) : BrushTransform_t{};
            auto Transform = Rotation.Around( vecCenter );
            double dblGap = std::numeric_limits<double>::infinity();

            for ( const auto vecPoint : Root.Geometry )
                dblGap = std::min( dblGap, ( Dot( Floor->vecNormal, Transform.Apply( vecPoint ) ) - Floor->dblDistance ) / Floor->vecNormal.dblZ );

            if ( !std::isfinite( dblGap ) || ( std::abs( dblGap ) <= TOLERANCE && Rotation == BrushTransform_t{} ) )
                continue;

            Transform.vecOffset.dblZ -= dblGap;

            for ( const auto ID : Root.Solids )
            {
                auto Brush = m_Document.FindBrush( ID )->Transformed( Transform, m_bTextureLock );

                if ( !Brush )
                    return false;

                Edit.Replace( ID, std::move( *Brush ) );

                if ( m_Document.OwnerOf( ID ) )
                    BrushTransforms.emplace( ID, Transform );
            }

            for ( const auto ID : Root.Points )
            {
                auto Entity = *m_Document.FindEntity( ID );

                if ( !SetEntityOrigin( Entity, Transform.Apply( *EntityOrigin( Entity ) ) ) )
                    return false;

                if ( Rotation != BrushTransform_t{} )
                    AssignEntityProperty( Entity, "angles", AnglesFor( EntityBasis( Entity ).Then( Rotation ) ) );

                Entities.emplace( ID, std::move( Entity ) );
            }

            bMoved = true;
        }

        if ( !bMoved || !StageEntityTransforms( m_Document, Edit, BrushTransforms, std::move( Entities ) ) )
            return false;

        const auto ResultValue = m_Document.Commit( Edit );

        if ( !ResultValue )
            return false;

        m_CustomPivot.reset();
        FinishCommit( *ResultValue, false );

        return true;
    }
}
