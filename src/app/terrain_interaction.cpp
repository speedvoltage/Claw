#include "terrain_interaction.h"
#include "keyboard_shortcuts.h"
#include "terrain_manual_sew.h"

#include "camera_material.h"
#include "map_views.h"
#include "render/brush_viewport.h"

#include <QApplication>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <numbers>

namespace pble
{
    namespace
    {
        Vec3 AxisDirection( BuildAxis AxisValue )
        {
            switch ( AxisValue )
            {
            case BuildAxis::X:
                return { 1, 0, 0 };
            case BuildAxis::Y:
                return { 0, 1, 0 };
            case BuildAxis::Z:
                return { 0, 0, 1 };
            }

            return {};
        }

        QChar AxisLetter( BuildAxis AxisValue )
        {
            return AxisValue == BuildAxis::X ? u'X' : AxisValue == BuildAxis::Y ? u'Y'
                                                                                : u'Z';
        }

        void SetPlanarPosition( TerrainPatch_t &Patch, std::size_t iID, Vec2_t vecPoint )
        {
            if ( Patch.Positions.empty() )
            {
                const auto Vertices = TerrainVertices( Patch );
                Patch.Positions.reserve( Vertices.size() );

                for ( auto vecV : Vertices )
                    Patch.Positions.push_back( { vecV.dblX, vecV.dblY } );
            }

            Patch.Positions[iID] = vecPoint;
        }

        constexpr std::array TERRAIN_FACES{ TerrainFace::Top, TerrainFace::Bottom, TerrainFace::West,
                                            TerrainFace::East, TerrainFace::South, TerrainFace::North };
        constexpr double GRID_LIFT = 0.125;

        Vec3 Unit( Vec3 vecP )
        {
            const auto dblLength = std::sqrt( Dot( vecP, vecP ) );

            return dblLength > 0 ? vecP * ( 1.0 / dblLength ) : Vec3{};
        }

        struct TerrainGrip_t
        {
            TerrainFace Face;
            std::size_t iVertex;
            Vec3 vecNormal;
        };

        std::optional<TerrainGrip_t> GripAtHit( const TerrainBrushLayer_t &Terrain, Vec3 vecPoint, Vec3 vecHitNormal )
        {
            const auto &Vertices = Terrain.Vertices;
            std::optional<TerrainGrip_t> Nearest;
            double dblBest = std::numeric_limits<double>::infinity();

            for ( auto Face : TERRAIN_FACES )
            {
                for ( const auto &TriangleValue : TerrainSurfaceTriangles( Terrain.Target.Patch, Face ) )
                {
                    const Vec3 vecA = Vertices[TriangleValue[0]];
                    const Vec3 vecB = Vertices[TriangleValue[1]];
                    const Vec3 vecC = Vertices[TriangleValue[2]];
                    const auto vecNormal = Unit( Cross( vecB - vecA, vecC - vecA ) );

                    if ( Dot( vecNormal, vecHitNormal ) < 0.999 || std::abs( Dot( vecNormal, vecPoint - vecA ) ) > 0.002 )
                        continue;

                    bool bInside = true;

                    for ( std::size_t iLoopIndex = 0; iLoopIndex < 3; ++iLoopIndex )
                    {
                        const auto vecP = Vertices[TriangleValue[iLoopIndex]];
                        const auto vecEdge = Vertices[TriangleValue[( iLoopIndex + 1 ) % 3]] - vecP;

                        if ( Dot( vecNormal, Cross( vecEdge, vecPoint - vecP ) ) < -0.002 * std::sqrt( Dot( vecEdge, vecEdge ) ) )
                        {
                            bInside = false;

                            break;
                        }
                    }

                    if ( !bInside )
                        continue;

                    for ( const auto iID : TriangleValue )
                    {
                        const auto vecD = Vertices[iID] - vecPoint;
                        const auto dblSquared = Dot( vecD, vecD );

                        if ( dblSquared < dblBest )
                        {
                            dblBest = dblSquared;
                            Nearest = TerrainGrip_t{ Face, iID, vecNormal };
                        }
                    }
                }
            }

            return Nearest;
        }

        std::size_t TopStart( const TerrainPatch_t &Patch, std::size_t nShellSize )
        {
            return nShellSize - std::size_t( ( Patch.iCells + 1 ) * ( Patch.iCells + 1 ) );
        }

        void SetTopVertex( TerrainPatch_t &Patch, std::size_t iID, Vec3 vecFrom, Vec3 vecTo )
        {
            if ( vecFrom.dblX != vecTo.dblX || vecFrom.dblY != vecTo.dblY )
                SetPlanarPosition( Patch, iID, { vecTo.dblX, vecTo.dblY } );

            Patch.Heights[iID] = vecTo.dblZ;
        }

        using HeightfieldDrafts = std::vector<std::optional<TerrainPatch_t>>;

        HeightfieldDrafts TopDrafts( const TerrainInteraction_t &Stroke, Vec3 vecAxis, std::vector<double> &Offsets )
        {
            HeightfieldDrafts DraftsValue( Stroke.Layers.size() );

            if ( Stroke.Face != TerrainFace::Top )
                return DraftsValue;

            const auto &Domain = Stroke.Domain;

            for ( std::size_t iThirdIndex = 0; iThirdIndex < Stroke.Layers.size(); ++iThirdIndex )
            {
                const auto &Layer = Stroke.Layers[iThirdIndex];

                if ( !Layer.Target.Patch.Surface.empty() )
                    continue;

                const auto &Nodes = Domain.Nodes[iThirdIndex];
                const auto iFirstTop = TopStart( Layer.Target.Patch, Layer.Vertices.size() );

                for ( std::size_t iLoopIndex = iFirstTop; iLoopIndex < Nodes.size(); ++iLoopIndex )
                {
                    const auto iNode = Nodes[iLoopIndex];

                    if ( Offsets[iNode] == 0 )
                        continue;

                    if ( !DraftsValue[iThirdIndex] )
                        DraftsValue[iThirdIndex] = Layer.Target.Patch;

                    const auto vecP = Layer.Vertices[iLoopIndex];
                    const double dblLevel = Dot( Domain.Points[iNode], vecAxis ) + Offsets[iNode];
                    SetTopVertex( *DraftsValue[iThirdIndex], iLoopIndex - iFirstTop, vecP, vecP + vecAxis * ( dblLevel - Dot( vecP, vecAxis ) ) );
                }
            }

            for ( std::size_t iThirdIndex = 0; iThirdIndex < DraftsValue.size(); ++iThirdIndex )
            {
                if ( !DraftsValue[iThirdIndex] )
                    continue;

                const auto &Layer = Stroke.Layers[iThirdIndex];
                const auto Implicit = TerrainSurfaceVertices( *DraftsValue[iThirdIndex] );

                if ( Implicit.size() != Layer.Vertices.size() )
                    continue;

                const auto iFirstTop = TopStart( *DraftsValue[iThirdIndex], Implicit.size() );

                for ( std::size_t iLoopIndex = 0; iLoopIndex < iFirstTop; ++iLoopIndex )
                {
                    const auto iNode = Domain.Nodes[iThirdIndex][iLoopIndex];

                    if ( Offsets[iNode] != 0 || Implicit[iLoopIndex] == Layer.Vertices[iLoopIndex] )
                        continue;

                    Offsets[iNode] = Dot( Implicit[iLoopIndex] - Domain.Points[iNode], vecAxis );
                }
            }

            return DraftsValue;
        }

        std::optional<TerrainPatch_t> LayerDraft( const TerrainBrushLayer_t &Layer, const std::vector<std::size_t> &Nodes,
                                                  const std::vector<double> &Offsets, Vec3 vecAxis,
                                                  const TerrainBrushDomain_t &Domain, const std::optional<TerrainPatch_t> &Heightfield )
        {
            if ( std::ranges::none_of( Nodes, [&]( auto Node )
                                       {
                                           return Offsets[Node] != 0;
                                       } ) )
                return {};

            auto Points = Layer.Vertices;

            for ( std::size_t iLoopIndex = 0; iLoopIndex < Nodes.size(); ++iLoopIndex )
            {
                const auto iNode = Nodes[iLoopIndex];

                if ( Offsets[iNode] == 0 )
                    continue;

                const double dblCoordinate = Dot( Domain.Points[iNode], vecAxis ) + Offsets[iNode];
                Points[iLoopIndex] = Points[iLoopIndex] + vecAxis * ( dblCoordinate - Dot( Points[iLoopIndex], vecAxis ) );
            }

            if ( Heightfield )
            {
                const auto Implicit = TerrainSurfaceVertices( *Heightfield );

                if ( std::ranges::equal( Implicit, Points, []( Vec3 vecA, Vec3 vecB )
                                         {
                                             return Dot( vecA - vecB, vecA - vecB ) < 1e-12;
                                         } ) )
                    return Heightfield;
            }

            auto Patch = Layer.Target.Patch;
            Patch.Surface = std::move( Points );

            return Patch;
        }

        std::vector<double> StrokeOffsets( const TerrainInteraction_t &Stroke, const TerrainBrushSettings_t &Brush,
                                           Vec3 vecAxis, double dblDistance, double dblSnap )
        {
            const auto &Domain = Stroke.Domain;
            std::vector<double> Offsets( Domain.Points.size() );
            const auto Mode = Stroke.bShiftFlatten ? TerrainBrushMode::Flatten : Brush.Mode;
            const bool bWholeFace = Stroke.bShiftFlatten && Brush.iRadius == 0;
            const auto &Layer = Stroke.Layers.front();
            const auto dblTargetLevel = Dot( bWholeFace ? Layer.Vertices[Stroke.iVertex] : Stroke.vecHit, vecAxis ) + dblDistance;
            auto fnUpdate = [&]( std::size_t iNode, double dblWeight )
            {
                const auto dblOriginal = Dot( Domain.Points[iNode], vecAxis );
                double dblDisplacement = dblDistance;

                if ( Mode == TerrainBrushMode::Flatten )
                {
                    dblDisplacement = dblTargetLevel - dblOriginal;
                }
                else if ( Mode == TerrainBrushMode::Smooth )
                {
                    const auto &Adjacent = Domain.Neighbors[iNode];

                    if ( Adjacent.empty() )
                        return;

                    double dblSum = 0;

                    for ( const auto iOther : Adjacent )
                        dblSum += Dot( Domain.Points[iOther], vecAxis );

                    dblDisplacement = dblSum / Adjacent.size() - dblOriginal;
                }

                dblDisplacement *= dblWeight * ( Brush.iStrength / 100.0 );

                if ( std::abs( dblDisplacement ) <= 1e-8 )
                    return;

                const auto dblAdjusted = dblSnap > 0 ? std::round( ( dblOriginal + dblDisplacement ) / dblSnap ) * dblSnap - dblOriginal : dblDisplacement;

                if ( dblDisplacement * dblAdjusted > 0 )
                    Offsets[iNode] = dblAdjusted;
            };

            if ( bWholeFace )
            {
                for ( const auto &Tri : TerrainSurfaceTriangles( Layer.Target.Patch, Stroke.Face ) )
                    for ( const auto iID : Tri )
                        fnUpdate( Domain.Nodes.front()[iID], 1 );
            }
            else
            {
                for ( auto [iNode, dblWeight] : Stroke.Footprint )
                    fnUpdate( iNode, dblWeight );
            }

            return Offsets;
        }

        bool PreviewStroke( TerrainInteraction_t &Stroke, const TerrainBrushSettings_t &Brush, Vec3 vecAxis, double dblDelta, double dblStep, bool &bRefresh )
        {
            auto Offsets = StrokeOffsets( Stroke, Brush, vecAxis, dblDelta, dblStep );
            const auto Heightfields = TopDrafts( Stroke, vecAxis, Offsets );
            std::vector<std::optional<TerrainPatch_t>> DraftsValue;
            bool bChanged = false;

            for ( std::size_t iLayer = 0; iLayer < Stroke.Layers.size(); ++iLayer )
            {
                const auto &Layer = Stroke.Layers[iLayer];
                DraftsValue.push_back( LayerDraft( Layer, Stroke.Domain.Nodes[iLayer], Offsets, vecAxis, Stroke.Domain, Heightfields[iLayer] ) );
                bChanged |= DraftsValue.back() ? *DraftsValue.back() != Layer.Draft : bool( Layer.pGenerated );
            }

            if ( !bChanged )
                return true;

            std::vector<std::shared_ptr<const std::vector<CBrush>>> Previews( DraftsValue.size() );

            for ( std::size_t iLayer = 0; iLayer < DraftsValue.size(); ++iLayer )
            {
                const auto &Layer = Stroke.Layers[iLayer];

                if ( !DraftsValue[iLayer] )
                    continue;

                auto Brushes = BuildTerrainBrushes( *DraftsValue[iLayer], Layer.Target.SourceValue );

                if ( !Brushes )
                    return false;

                Previews[iLayer] = std::make_shared<std::vector<CBrush>>( std::move( *Brushes ) );
            }

            Stroke.bEnrollOnClick = false;

            for ( std::size_t iLayer = 0; iLayer < DraftsValue.size(); ++iLayer )
            {
                auto &Layer = Stroke.Layers[iLayer];

                if ( DraftsValue[iLayer] )
                    Layer.Draft = std::move( *DraftsValue[iLayer] );
                else if ( Layer.pGenerated )
                    Layer.Draft = Layer.Target.Patch;

                Layer.pGenerated = std::move( Previews[iLayer] );
            }

            bRefresh = true;

            return true;
        }

        bool Visible( const TerrainTarget_t &Target, const ViewState_t &State, const CDocument &Document )
        {
            return VisibleTerrainMembers( Target.Members, State, Document );
        }

        void AddGridLines( std::vector<GeometryLine_t> &Lines, const TerrainPatch_t &Patch, std::optional<TerrainFace> Active )
        {
            const auto Vertices = TerrainSurfaceVertices( Patch );

            for ( auto Face : TERRAIN_FACES )
            {
                const Vec3 vecTint = Face == Active ? Vec3{ 0.35, 0.82, 0.93 } : Vec3{ 0.25, 0.59, 0.66 };
                std::map<std::pair<std::size_t, std::size_t>, Vec3> Edges;

                for ( const auto &Tri : TerrainSurfaceTriangles( Patch, Face ) )
                {
                    const auto vecNormal = Unit( Cross( Vertices[Tri[1]] - Vertices[Tri[0]], Vertices[Tri[2]] - Vertices[Tri[0]] ) );

                    for ( std::size_t iLoopIndex = 0; iLoopIndex < 3; ++iLoopIndex )
                    {
                        auto &vecN = Edges[std::minmax( Tri[iLoopIndex], Tri[( iLoopIndex + 1 ) % 3] )];
                        vecN = vecN + vecNormal;
                    }
                }

                for ( const auto &[EdgeValue, vecNormal] : Edges )
                {
                    const auto vecLift = Unit( vecNormal ) * GRID_LIFT;
                    Lines.push_back( { Vertices[EdgeValue.first] + vecLift, Vertices[EdgeValue.second] + vecLift, vecTint } );
                }
            }
        }

        struct FootprintPoint_t
        {
            Vec3 vecOriginal;
            Vec3 vecPreview;
        };

        void AddFootprint( TerrainOverlay_t &Overlay, const TerrainInteraction_t &Stroke, const TerrainBrushSettings_t &Brush )
        {
            if ( Brush.iRadius == 0 )
                return;

            const auto vecNormal = Stroke.Domain.vecNormal;
            const auto vecReference = std::abs( vecNormal.dblZ ) < 0.9 ? Vec3{ 0, 0, 1 } : Vec3{ 1, 0, 0 };
            const auto vecU = Unit( vecReference - vecNormal * Dot( vecReference, vecNormal ) );
            const auto vecV = Cross( vecNormal, vecU );
            const auto vecCenter = Stroke.Layers.front().Vertices[Stroke.iVertex];
            const auto Mode = Stroke.bShiftFlatten ? TerrainBrushMode::Flatten : Brush.Mode;
            Overlay.vecBrushColor = Mode == TerrainBrushMode::Flatten  ? Vec3{ 0.98, 0.68, 0.25 }
                                    : Mode == TerrainBrushMode::Smooth ? Vec3{ 0.44, 0.93, 0.55 }
                                                                       : Vec3{ 0.28, 0.73, 1 };
            constexpr int SIDES = 48;
            const double dblLimit = Brush.iRadius * std::cos( std::numbers::pi / SIDES );
            std::array<Vec3, SIDES> ClipNormals;

            for ( int iLoopIndex = 0; iLoopIndex < SIDES; ++iLoopIndex )
            {
                const double dblAngle = 2 * std::numbers::pi * iLoopIndex / SIDES;
                ClipNormals[iLoopIndex] = vecU * std::cos( dblAngle ) + vecV * std::sin( dblAngle );
            }

            const auto &Domain = Stroke.Domain;

            for ( std::size_t iThirdIndex = 0; iThirdIndex < Stroke.Layers.size(); ++iThirdIndex )
            {
                const auto &Layer = Stroke.Layers[iThirdIndex];

                if ( std::ranges::none_of( Domain.Nodes[iThirdIndex], [&]( auto Node )
                                           {
                                               return !Domain.Neighbors[Node].empty();
                                           } ) )
                    continue;

                const auto Display = TerrainSurfaceVertices( Layer.Draft );
                std::vector<FootprintPoint_t> PolygonValue;
                std::vector<FootprintPoint_t> Next;

                for ( const auto &Tri : TerrainSurfaceTriangles( Layer.Target.Patch, Stroke.Face ) )
                {
                    if ( std::ranges::any_of( Tri, [&]( auto I )
                                              {
                                                  return Domain.Neighbors[Domain.Nodes[iThirdIndex][I]].empty();
                                              } ) )
                        continue;

                    const auto fnEntirelyOutside = [&]( Vec3 vecDir )
                    {
                        return std::ranges::all_of( Tri, [&]( auto I )
                                                    {
                                                        return Dot( Layer.Vertices[I] - vecCenter, vecDir ) > Brush.iRadius;
                                                    } );
                    };

                    if ( fnEntirelyOutside( vecU ) || fnEntirelyOutside( vecU * -1 ) || fnEntirelyOutside( vecV ) || fnEntirelyOutside( vecV * -1 ) )
                        continue;

                    PolygonValue.clear();

                    for ( auto iLoopIndex : Tri )
                        PolygonValue.push_back( { Layer.Vertices[iLoopIndex] - vecCenter, Display[iLoopIndex] } );

                    for ( auto vecDirection : ClipNormals )
                    {
                        if ( PolygonValue.empty() )
                            break;

                        Next.clear();
                        auto A = PolygonValue.back();
                        double dblDa = Dot( A.vecOriginal, vecDirection ) - dblLimit;

                        for ( auto B : PolygonValue )
                        {
                            const double dblDb = Dot( B.vecOriginal, vecDirection ) - dblLimit;

                            if ( ( dblDa > 0 ) != ( dblDb > 0 ) )
                            {
                                const double dblT = dblDa / ( dblDa - dblDb );
                                Next.push_back( { A.vecOriginal + ( B.vecOriginal - A.vecOriginal ) * dblT, A.vecPreview + ( B.vecPreview - A.vecPreview ) * dblT } );
                            }

                            if ( dblDb <= 0 )
                                Next.push_back( B );

                            A = B;
                            dblDa = dblDb;
                        }

                        Next.swap( PolygonValue );
                    }

                    if ( PolygonValue.size() < 3 )
                        continue;

                    const auto vecLift = Unit( Cross( Display[Tri[1]] - Display[Tri[0]], Display[Tri[2]] - Display[Tri[0]] ) ) * GRID_LIFT;

                    for ( std::size_t iLoopIndex = 2; iLoopIndex < PolygonValue.size(); ++iLoopIndex )
                        for ( auto P : { PolygonValue[0], PolygonValue[iLoopIndex - 1], PolygonValue[iLoopIndex] } )
                            Overlay.BrushTriangles.push_back( P.vecPreview + vecLift * 0.55 );

                    for ( std::size_t iLoopIndex = 0; iLoopIndex < PolygonValue.size(); ++iLoopIndex )
                    {
                        auto A = PolygonValue[iLoopIndex];
                        auto B = PolygonValue[( iLoopIndex + 1 ) % PolygonValue.size()];
                        const auto vecMidpoint = ( A.vecOriginal + B.vecOriginal ) * 0.5;

                        if ( std::ranges::any_of( ClipNormals, [&]( Vec3 vecN )
                                                  {
                                                      return Dot( vecMidpoint, vecN ) >= dblLimit - 1e-6;
                                                  } ) )
                            Overlay.Lines.push_back( { A.vecPreview + vecLift * 2, B.vecPreview + vecLift * 2, Overlay.vecBrushColor } );
                    }
                }
            }
        }
    }

    QString MapViews::TerrainStatus() const
    {
        if ( m_Tool != ViewTool::Terrain )
            return {};

        const auto strAxis = m_bTerrainNormalAxis ? tr( "Face axis" ) : QString( AxisLetter( m_TerrainAxis ) );

        if ( !m_pTerrain )
            return tr( "Terrain · %1 · Select six-face brushes or complete terrain patches, then point at a face." ).arg( strAxis );

        if ( !m_pTerrain->strIssue.isEmpty() )
            return m_pTerrain->strIssue;

        if ( m_TerrainBrush.Mode == TerrainBrushMode::Smooth )
            return tr( "Terrain · %1 · Click to smooth the vertices inside the brush." ).arg( strAxis );

        if ( m_TerrainBrush.Mode == TerrainBrushMode::Flatten )
            return tr( "Terrain · %1 · Click to level toward the surface under the cursor. Drag to move the plane." ).arg( strAxis );

        if ( !m_pTerrain->Layers.front().Target.Enrolled() && m_iTerrainDragPane < 0 )
            return tr( "Terrain · %1 · Click to create a patch, or drag a grid vertex." ).arg( strAxis );

        std::size_t nCount = 0;

        for ( const auto &Layer : m_pTerrain->Layers )
            if ( &Layer == &m_pTerrain->Layers.front() || Layer.pGenerated )
                nCount += Layer.pGenerated ? Layer.pGenerated->size() : Layer.Target.Members.size();

        return tr( "Terrain · %1 · %2 %3. Drag to sculpt. %4 levels the surface." )
            .arg( strAxis )
            .arg( nCount )
            .arg( nCount == 1 ? tr( "brush" ) : tr( "brushes" ) )
            .arg( ShortcutLabel( "drag.flatten" ) );
    }

    void MapViews::SetTerrainAxis( BuildAxis AxisValue )
    {
        if ( m_TerrainAxis == AxisValue && !m_bTerrainNormalAxis )
            return;

        m_bTerrainNormalAxis = false;
        m_TerrainAxis = AxisValue;
        UpdateTerrainAxis();
    }

    void MapViews::SetTerrainNormalAxis( bool bEnabled )
    {
        if ( m_bTerrainNormalAxis == bEnabled )
            return;

        m_bTerrainNormalAxis = bEnabled;
        UpdateTerrainAxis();
    }

    void MapViews::UpdateTerrainAxis()
    {
        if ( m_iTerrainDragPane >= 0 )
            ClearTerrain();

        if ( m_pTerrain )
            UpdateTerrainOverlay();
        else
            emit statusChanged();

        emit terrainAxisChanged( m_TerrainAxis );
    }

    void MapViews::ClearTerrain()
    {
        m_iTerrainDragPane = -1;

        if ( !m_pTerrain )
            return;

        m_pTerrain.reset();

        for ( int iLoopIndex = 0; iLoopIndex < m_nCount; ++iLoopIndex )
        {
            m_Panes[iLoopIndex].State.pTerrainOverlay.reset();
            m_Panes[iLoopIndex].pViewport->RequestFrame();
        }

        emit statusChanged();
    }

    void MapViews::UpdateTerrainGrid()
    {
        const auto &Boxes = m_Editing.GetSelection();
        std::shared_ptr<std::vector<TerrainGridPatch_t>> pGrids;

        if ( m_bTerrainPanelOpen && m_Tool == ViewTool::Terrain && m_TerrainBrush.bAlwaysGrid )
        {
            if ( m_TerrainGridVersion == m_Document.Version() && m_TerrainGridSelection == Boxes )
                return;

            m_TerrainGridVersion = m_Document.Version();
            m_TerrainGridSelection = Boxes;
            auto Targets = TerrainGridTargets( m_Document, Boxes );

            if ( !Targets.empty() )
            {
                pGrids = std::make_shared<std::vector<TerrainGridPatch_t>>();
                pGrids->reserve( Targets.size() );

                for ( auto &Target : Targets )
                {
                    auto &Grid = pGrids->emplace_back();
                    Grid.Members = std::move( Target.Members );
                    AddGridLines( Grid.Lines, Target.Patch, std::nullopt );
                }
            }
        }
        else
        {
            if ( !m_TerrainGridVersion )
                return;

            m_TerrainGridVersion.reset();
            m_TerrainGridSelection.clear();
        }

        for ( int iLoopIndex = 0; iLoopIndex < m_nCount; ++iLoopIndex )
        {
            if ( m_Panes[iLoopIndex].State.pTerrainGrid == pGrids )
                continue;

            m_Panes[iLoopIndex].State.pTerrainGrid = pGrids;
            m_Panes[iLoopIndex].pViewport->RequestFrame();
        }
    }

    QString MapViews::SewTerrain()
    {
        ClearTerrain();
        auto Targets = TerrainSelectedTargets( m_Document, m_Editing.GetSelection() );
        std::erase_if( Targets, [&]( const auto &Target )
                       {
                           return !Visible( Target, ActiveState(), m_Document );
                       } );

        auto ResultValue = SewSelectedTerrain( m_Document, Targets );

        if ( ResultValue.Edit )
            emit terrainCommitted( *ResultValue.Edit );

        return ResultValue.strMessage;
    }

    void MapViews::UpdateTerrainOverlay()
    {
        const auto &Terrain = *m_pTerrain;
        const auto &Primary = Terrain.Layers.front();
        const auto Vertices = TerrainSurfaceVertices( Primary.Draft );
        auto pOverlay = std::make_shared<TerrainOverlay_t>();
        pOverlay->vecHandle = Vertices[Terrain.iVertex];
        pOverlay->vecHandleNormal = Terrain.vecNormal;
        const auto vecNormalAxis = Terrain.Domain.vecNormal;
        const auto fnBrushEdges = [&]( const CBrush &Brush )
        {
            std::map<std::pair<std::size_t, std::size_t>, Vec3> Rim;

            for ( const auto &Face : Brush.Faces() )
            {
                if ( Dot( Face.Plane.vecNormal, vecNormalAxis ) <= 0.00001 )
                    continue;

                for ( std::size_t iLoopIndex = 0; iLoopIndex < Face.Winding.size(); ++iLoopIndex )
                {
                    const auto iA = Face.Winding[iLoopIndex];
                    const auto iB = Face.Winding[( iLoopIndex + 1 ) % Face.Winding.size()];
                    const auto [It, bInserted] = Rim.emplace( std::minmax( iA, iB ), Face.Plane.vecNormal );

                    if ( !bInserted )
                        Rim.erase( It );
                }
            }

            for ( const auto &[EdgeValue, vecNormal] : Rim )
            {
                const auto vecLift = vecNormal * ( GRID_LIFT * 1.5 );
                pOverlay->Lines.push_back( { Brush.Vertices()[EdgeValue.first] + vecLift, Brush.Vertices()[EdgeValue.second] + vecLift, { 1, 0.72, 0.22 } } );
            }
        };

        for ( const auto &Layer : Terrain.Layers )
        {
            if ( Layer.pGenerated )
            {
                if ( !pOverlay->pGenerated )
                    pOverlay->pGenerated = Layer.pGenerated;
                else
                    pOverlay->Adjoining.push_back( Layer.pGenerated );

                pOverlay->Members.insert( Layer.Target.Members.begin(), Layer.Target.Members.end() );

                for ( const auto &Brush : *Layer.pGenerated )
                    fnBrushEdges( Brush );
            }
            else if ( &Layer == &Primary )
            {
                for ( auto ID : Layer.Target.Members )
                    if ( const auto *pBrush = m_Document.FindBrush( ID ) )
                        fnBrushEdges( *pBrush );
            }

            if ( &Layer == &Primary || Layer.pGenerated )
            {
                pOverlay->GridSources.insert( Layer.Target.Members.front() );
                AddGridLines( pOverlay->Lines, Layer.Draft, Terrain.Face );
            }
        }

        AddFootprint( *pOverlay, Terrain, m_TerrainBrush );
        const auto vecSpan = Primary.Draft.Bounds.vecMaxs - Primary.Draft.Bounds.vecMins;
        const auto vecDirection = m_bTerrainNormalAxis ? vecNormalAxis : AxisDirection( m_TerrainAxis );
        const auto vecGuide = vecDirection * ( 0.32 * std::min( vecSpan.dblX, vecSpan.dblY ) / Primary.Draft.iCells );
        const Vec3 vecTint = vecDirection.dblX != 0 ? Vec3{ 1, 0.32, 0.28 } : vecDirection.dblY != 0 ? Vec3{ 0.35, 1, 0.38 }
                                                                                                     : Vec3{ 0.38, 0.63, 1 };
        const auto vecGrip = pOverlay->vecHandle + Terrain.vecNormal * GRID_LIFT;
        pOverlay->Lines.push_back( { vecGrip - vecGuide, vecGrip + vecGuide, vecTint } );

        for ( int iLoopIndex = 0; iLoopIndex < m_nCount; ++iLoopIndex )
        {
            m_Panes[iLoopIndex].State.pTerrainOverlay = pOverlay;
            m_Panes[iLoopIndex].pViewport->RequestFrame();
        }

        emit statusChanged();
    }

    void MapViews::HoverTerrain( int iIndex, QPointF Pixel )
    {
        if ( !m_bTerrainPanelOpen )
            return;

        const auto &Pane = m_Panes[iIndex];
        const auto HitValue = Pane.State.PickFace( m_Document, Pixel, Pane.pViewport->size() );
        const auto *pBrush = HitValue ? m_Document.FindBrush( HitValue->ID.Brush ) : nullptr;
        const auto &SelectionValue = m_Editing.GetSelection();

        if ( !pBrush || HitValue->ID.iFace >= pBrush->Faces().size() || !SelectionValue.contains( HitValue->ID.Brush ) )
        {
            ClearTerrain();

            return;
        }

        const auto fnContainsHit = [&]( const TerrainTarget_t &T )
        {
            return std::ranges::find( T.Members, HitValue->ID.Brush ) != T.Members.end();
        };

        const bool bReuse = m_pTerrain && m_pTerrain->Layers.front().Target.Version == m_Document.Version() &&
                            m_pTerrain->SelectionValue == SelectionValue && fnContainsHit( m_pTerrain->Layers.front().Target );

        if ( !bReuse )
        {
            auto Targets = TerrainSelectedTargets( m_Document, SelectionValue );
            std::erase_if( Targets, [&]( const TerrainTarget_t &T )
                           {
                               return !Visible( T, Pane.State, m_Document );
                           } );

            auto Picked = std::ranges::find_if( Targets, fnContainsHit );

            if ( Picked == Targets.end() )
            {
                ClearTerrain();

                return;
            }

            auto pStroke = std::make_unique<TerrainInteraction_t>();
            pStroke->SelectionValue = SelectionValue;
            std::iter_swap( Targets.begin(), Picked );

            for ( auto &Target : Targets )
            {
                pStroke->Layers.emplace_back( std::move( Target ) );

                if ( !m_TerrainBrush.bSew )
                    break;
            }

            m_pTerrain = std::move( pStroke );
        }

        const auto Grip = GripAtHit( m_pTerrain->Layers.front(), HitValue->vecPoint, pBrush->Faces()[HitValue->ID.iFace].Plane.vecNormal );

        if ( !Grip )
        {
            ClearTerrain();

            return;
        }

        m_pTerrain->vecHit = HitValue->vecPoint;

        if ( bReuse && m_pTerrain->Face == Grip->Face && m_pTerrain->iVertex == Grip->iVertex && m_pTerrain->vecNormal == Grip->vecNormal )
            return;

        if ( !bReuse || m_pTerrain->Face != Grip->Face )
        {
            std::vector<TerrainSewPatch_t> Inputs;

            for ( const auto &Layer : m_pTerrain->Layers )
            {
                auto &Input = Inputs.emplace_back();
                Input.pPatch = &Layer.Target.Patch;

                for ( auto Member : Layer.Target.Members )
                    Input.Solids.push_back( m_Document.FindBrush( Member ) );
            }

            m_pTerrain->Domain = BuildTerrainBrushDomain( Inputs, Grip->Face, m_TerrainBrush.bSew );

            if ( m_pTerrain->Domain.Nodes.empty() )
            {
                ClearTerrain();

                return;
            }
        }

        m_pTerrain->iVertex = Grip->iVertex;
        m_pTerrain->vecNormal = Grip->vecNormal;
        m_pTerrain->Face = Grip->Face;
        const auto iCenter = m_pTerrain->Domain.Nodes.front()[Grip->iVertex];
        m_pTerrain->Footprint = TerrainBrushFootprint( m_pTerrain->Domain, iCenter, m_TerrainBrush.iRadius );
        UpdateTerrainOverlay();
    }

    void MapViews::BeginTerrainStroke( int iIndex, QPointF Pixel, Qt::KeyboardModifiers Modifiers )
    {
        if ( m_iTerrainDragPane >= 0 )
            return;

        HoverTerrain( iIndex, Pixel );

        if ( !m_pTerrain )
            return;

        const auto &Pane = m_Panes[iIndex];
        const auto &Vertices = m_pTerrain->Layers.front().Vertices;
        const auto vecVertex = Vertices[m_pTerrain->iVertex];
        const auto vecA = Pane.State.PointOnHandlePlane( Pixel, Pane.pViewport->size(), vecVertex );
        const auto vecB = Pane.State.PointOnHandlePlane( Pixel + QPointF{ 0, 1 }, Pane.pViewport->size(), vecVertex );
        m_pTerrain->dblUnitsPerPixel = std::sqrt( Dot( vecB - vecA, vecB - vecA ) );
        m_pTerrain->Press = Pixel;
        const auto vecDirection = m_bTerrainNormalAxis ? m_pTerrain->Domain.vecNormal : AxisDirection( m_TerrainAxis );

        if ( vecDirection.dblZ != 1 )
        {
            const auto vecCamera = Pane.State.OrthoCamera() ? Pane.State.CameraForward() : Pane.State.vecCameraPosition;
            Vec3 vecSight{ vecCamera.x(), vecCamera.y(), vecCamera.z() };

            if ( !Pane.State.OrthoCamera() )
                vecSight = vecSight - vecVertex;

            const auto vecNormal = vecSight - vecDirection * Dot( vecDirection, vecSight );
            const auto Screen = Pane.State.HandleScreenPosition( vecVertex, Pane.pViewport->size() );

            if ( Screen && Dot( vecNormal, vecNormal ) > 0.02 * Dot( vecSight, vecSight ) )
            {
                const auto vecUnit = vecNormal * ( 1.0 / std::sqrt( Dot( vecNormal, vecNormal ) ) );
                m_pTerrain->AxisPlane = Plane_t{ vecUnit, Dot( vecUnit, vecVertex ) };
                m_pTerrain->GripPixel = *Screen;
            }
        }

        m_iTerrainDragPane = iIndex;
        m_pTerrain->bShiftFlatten = GestureActive( "drag.flatten", Modifiers );
        m_pTerrain->bEnrollOnClick = !m_pTerrain->Layers.front().Target.Enrolled() && Modifiers == Qt::NoModifier &&
                                     m_TerrainBrush.Mode == TerrainBrushMode::Sculpt;

        if ( m_pTerrain->bShiftFlatten || m_TerrainBrush.Mode != TerrainBrushMode::Sculpt )
            MoveTerrainStroke( iIndex, Pixel, Modifiers );
    }

    void MapViews::MoveTerrainStroke( int iIndex, QPointF Pixel, Qt::KeyboardModifiers Modifiers )
    {
        if ( !m_pTerrain || m_iTerrainDragPane != iIndex )
            return;

        const auto &View = m_Panes[iIndex].State;
        const auto &Primary = m_pTerrain->Layers.front();

        if ( Primary.Target.Version != m_Document.Version() || m_Editing.GetSelection() != m_pTerrain->SelectionValue ||
             std::ranges::any_of( m_pTerrain->Layers, [&]( const auto &Layer )
                                  {
                                      return !Visible( Layer.Target, View, m_Document );
                                  } ) )
        {
            ClearTerrain();

            return;
        }

        if ( !InsideViewport( Pixel, m_Panes[iIndex].pViewport->size() ) )
        {
            m_pTerrain->bEnrollOnClick = false;

            return;
        }

        if ( ( Pixel - m_pTerrain->Press ).manhattanLength() >= QApplication::startDragDistance() )
            m_pTerrain->bEnrollOnClick = false;

        const double dblStep = GestureActive( "drag.fine", Modifiers ) ? 1 : m_TerrainBrush.bSnap ? View.nGridSize
                                                                                                  : 0;
        const auto vecStart = Primary.Vertices[m_pTerrain->iVertex];
        const bool bWholeFace = m_pTerrain->bShiftFlatten && m_TerrainBrush.iRadius == 0;
        const auto vecAxis = m_bTerrainNormalAxis || bWholeFace ? m_pTerrain->Domain.vecNormal : AxisDirection( m_TerrainAxis );
        double dblDelta = ( m_pTerrain->Press.y() - Pixel.y() ) * m_pTerrain->dblUnitsPerPixel;

        if ( bWholeFace || Pixel == m_pTerrain->Press )
        {
            dblDelta = 0;
        }
        else if ( m_pTerrain->AxisPlane )
        {
            const auto Cursor = m_pTerrain->GripPixel + ( Pixel - m_pTerrain->Press );
            const auto HitValue = View.IntersectPlane( Cursor, m_Panes[iIndex].pViewport->size(), *m_pTerrain->AxisPlane );

            if ( !HitValue )
            {
                m_pTerrain->bEnrollOnClick = false;
                m_pTerrain->strIssue = tr( "Outside the camera view. Release to keep the preview or press %1 to cancel." ).arg( ShortcutLabel( "viewport.cancel" ) );

                emit statusChanged();

                return;
            }

            dblDelta = Dot( *HitValue - vecStart, vecAxis );
        }

        bool bRefresh = false;
        const bool bBlocked = !PreviewStroke( *m_pTerrain, m_TerrainBrush, vecAxis, dblDelta, dblStep, bRefresh );

        if ( bBlocked )
        {
            m_pTerrain->bEnrollOnClick = false;

            // Peter: A fast first motion can skip all valid samples. Search along that same snapped gesture before giving up.
            if ( !Primary.pGenerated && m_TerrainBrush.Mode == TerrainBrushMode::Sculpt && !m_pTerrain->bShiftFlatten )
            {
                double dblValid = 0;
                double dblInvalid = dblDelta;

                for ( int i = 0; i < 10 && std::abs( dblInvalid - dblValid ) > 0.01; ++i )
                {
                    const double dblMiddle = ( dblValid + dblInvalid ) * 0.5;

                    if ( PreviewStroke( *m_pTerrain, m_TerrainBrush, vecAxis, dblMiddle, dblStep, bRefresh ) )
                        dblValid = dblMiddle;
                    else
                        dblInvalid = dblMiddle;
                }
            }

            m_pTerrain->strIssue = tr( "Terrain limit reached. Release to keep the preview or press %1 to cancel." ).arg( ShortcutLabel( "viewport.cancel" ) );
        }
        else
        {
            m_pTerrain->strIssue.clear();
        }

        if ( bRefresh )
            UpdateTerrainOverlay();
        else
            emit statusChanged();
    }

    void MapViews::FinishTerrainStroke( int iIndex, QPointF Pixel, Qt::KeyboardModifiers Modifiers )
    {
        MoveTerrainStroke( iIndex, Pixel, Modifiers );
        std::optional<EditResult> ResultValue;

        if ( m_pTerrain && m_iTerrainDragPane == iIndex )
        {
            std::vector<TerrainStrokePart_t> Parts;

            for ( const auto &Layer : m_pTerrain->Layers )
                if ( Layer.pGenerated )
                    Parts.push_back( { Layer.Target, Layer.Draft, *Layer.pGenerated } );

            if ( !Parts.empty() )
                ResultValue = ApplyTerrainStrokes( m_Document, Parts );
            else if ( m_pTerrain->bEnrollOnClick && m_pTerrain->strIssue.isEmpty() )
                ResultValue = CreateTerrainPatch( m_Document, m_pTerrain->Layers.front().Target );
        }

        ClearTerrain();

        if ( ResultValue )
            emit terrainCommitted( *ResultValue );

        if ( m_Tool == ViewTool::Terrain )
            HoverTerrain( iIndex, Pixel );
    }
}
