#include "brush_editing.h"
#include "keyboard_shortcuts.h"
#include "camera_material.h"
#include "face_texture.h"
#include "terrain_edit.h"

#include <QLineF>

#include <algorithm>
#include <array>
#include <cmath>
#include <numeric>
#include <tuple>

namespace pble
{
    namespace
    {
        constexpr Vec3 OUTLINE{ 0.20, 0.83, 1.0 };
        constexpr Vec3 RETAINED{ 0.35, 1.0, 0.55 };
        constexpr Vec3 DISCARDED{ 1.0, 0.40, 0.27 };
        constexpr Vec3 CLIP_ENDPOINT{ 1.0, 0.84, 0.15 };
        constexpr Vec3 SELECTED_HANDLE{ 1, 0, 0 };
        constexpr Vec3 EDGE_HANDLE{ 1, 1, 0 };
        constexpr Vec3 VERTEX_HANDLE{ 1, 1, 1 };
        constexpr std::size_t PREVIEW_BRUSH_LIMIT = 128;

        Vec3 World( QVector3D vecPoint )
        {
            return { vecPoint.x(), vecPoint.y(), vecPoint.z() };
        }

        QPointF Projected( const ViewState_t &View, Vec3 vecPoint, QSize Size )
        {
            return View.ScreenAt( { float( vecPoint.dblX ), float( vecPoint.dblY ), float( vecPoint.dblZ ) }, Size );
        }

        std::optional<Plane_t> ClipPlane( Vec3 vecDepth, Vec3 vecFirst, Vec3 vecSecond, std::optional<Vec3> Third )
        {
            const auto Line = vecSecond - vecFirst;
            const auto Across = Third ? *Third - vecFirst : vecDepth;
            const auto vecNormal = Cross( Line, Across );

            if ( !IsFinite( vecNormal ) || Dot( vecNormal, vecNormal ) <= 1e-20 * Dot( Line, Line ) * Dot( Across, Across ) )
                return {};

            return Plane_t{ vecNormal, Dot( vecNormal, vecFirst ) };
        }

        bool Overlap( const Bounds_t &Left, const Bounds_t &Right )
        {
            for ( auto pAxis : { &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ } )
                if ( Left.vecMins.*pAxis >= Right.vecMaxs.*pAxis || Left.vecMaxs.*pAxis <= Right.vecMins.*pAxis )
                    return false;

            return true;
        }

        void AddOutline( GeometryOverlay_t &Overlay, const CBrush &Brush, Vec3 vecColor )
        {
            for ( const auto &Face : Brush.Faces() )
            {
                for ( std::size_t iLoopIndex = 0; iLoopIndex < Face.Winding.size(); ++iLoopIndex )
                {
                    const auto iFirst = Face.Winding[iLoopIndex];
                    const auto iSecond = Face.Winding[( iLoopIndex + 1 ) % Face.Winding.size()];

                    if ( iFirst < iSecond )
                        Overlay.Lines.push_back( { Brush.Vertices()[iFirst], Brush.Vertices()[iSecond], vecColor } );
                }
            }
        }

        bool MatchesExtrusionCap( const CBrush &Source, const BrushFace_t &Face, Vec3 vecOffset, const CBrush &Result, const BrushFace_t &Cap )
        {
            constexpr double CORNER_TOLERANCE = 1e-5;

            if ( Cap.Winding.size() != Face.Winding.size() )
                return false;

            for ( const auto iVertex : Face.Winding )
            {
                const auto vecExpected = Source.Vertices()[iVertex] + vecOffset;
                const auto fnMatches = [&]( std::size_t iCorner )
                {
                    const auto vecError = Result.Vertices()[iCorner] - vecExpected;

                    return Dot( vecError, vecError ) <= CORNER_TOLERANCE * CORNER_TOLERANCE;
                };

                if ( std::none_of( Cap.Winding.begin(), Cap.Winding.end(), fnMatches ) )
                    return false;
            }

            return true;
        }

        std::optional<CBrush> ExtrudeFace( const CBrush &Source, std::size_t iFace, double dblDepth, bool bFaceAlign )
        {
            if ( !std::isfinite( dblDepth ) || dblDepth <= 0 || iFace >= Source.Faces().size() )
                return {};

            const auto &Face = Source.Faces()[iFace];
            const auto &Vertices = Source.Vertices();
            const auto &Winding = Face.Winding;
            const auto nEdges = Winding.size();

            if ( nEdges < 3 || nEdges > CBrush::MAX_FACES - 2 )
                return {};

            const auto vecNormal = Face.Plane.vecNormal;
            const auto vecOffset = vecNormal * dblDepth;
            auto Cap = Face.Texture;
            Cap.vecOffset = Face.Texture.Texels( vecOffset * -1 );

            std::vector<FacePlane_t> Planes;
            Planes.reserve( nEdges + 2 );
            Planes.push_back( { { vecNormal * -1, -Face.Plane.dblDistance }, Face.Texture } );
            Planes.push_back( { { vecNormal, Face.Plane.dblDistance + dblDepth }, std::move( Cap ) } );

            for ( std::size_t i = 0; i < nEdges; ++i )
            {
                const auto vecStart = Vertices[Winding[i]];
                const auto vecEnd = Vertices[Winding[( i + 1 ) % nEdges]];
                const auto vecSide = Cross( vecEnd - vecStart, vecNormal );
                const auto Side = Plane_t{ vecSide, Dot( vecSide, vecStart ) }.Unit();

                if ( !Side )
                    return {};

                auto Texture = TextureProjection_t::ForNormal( Side->vecNormal );
                Texture.strName = Face.Texture.strName;
                Planes.push_back( { *Side, std::move( Texture ) } );
            }

            auto Prism = CBrush::FromPlanes( Planes );

            if ( !Prism || Prism->Vertices().size() != nEdges * 2 || Prism->Faces().size() != Planes.size() )
                return {};

            if ( !MatchesExtrusionCap( Source, Face, {}, *Prism, Prism->Faces()[0] ) ||
                 !MatchesExtrusionCap( Source, Face, vecOffset, *Prism, Prism->Faces()[1] ) )
                return {};

            std::vector<FaceTextureChange_t> Changes;

            for ( std::size_t i = 0; i < nEdges; ++i )
            {
                const auto &Side = Prism->Faces()[i + 2];
                std::optional<TextureProjection_t> Texture;

                // Peter: The adjacent face traverses the same edge in reverse. Fold its projection about that edge.
                for ( std::size_t j = 0; j < Source.Faces().size(); ++j )
                {
                    const auto &Adjacent = Source.Faces()[j];
                    const auto &Loop = Adjacent.Winding;
                    const auto Start = std::find( Loop.begin(), Loop.end(), Winding[( i + 1 ) % nEdges] );

                    if ( Start == Loop.end() )
                        continue;

                    const auto iNext = ( std::size_t( Start - Loop.begin() ) + 1 ) % Loop.size();

                    if ( Loop[iNext] != Winding[i] )
                        continue;

                    if ( Adjacent.Plane.vecNormal == Side.Plane.vecNormal )
                        Texture = Adjacent.Texture;
                    else
                        Texture = TransferFaceTexture( { Source, j }, { *Prism, i + 2 } );

                    break;
                }

                if ( !Texture && bFaceAlign )
                    Texture = AlignFaceTexture( Side.Texture, Side.Plane.vecNormal, TextureAlignment::Face );

                if ( Texture )
                    Changes.push_back( { i + 2, std::move( *Texture ) } );
            }

            if ( Changes.empty() )
                return Prism;

            return Prism->WithFaceTextures( Changes );
        }

        bool AlignNewFaceTextures( CBrush &Brush, std::span<const std::optional<std::size_t>> SourceFaces = {} )
        {
            if ( !SourceFaces.empty() && SourceFaces.size() != Brush.Faces().size() )
                return false;

            std::vector<FaceTextureChange_t> Changes;

            for ( std::size_t iLoopIndex = 0; iLoopIndex < Brush.Faces().size(); ++iLoopIndex )
            {
                if ( !SourceFaces.empty() && SourceFaces[iLoopIndex] )
                    continue;

                const auto &Face = Brush.Faces()[iLoopIndex];
                auto ProjectionValue = AlignFaceTexture( Face.Texture, Face.Plane.vecNormal, TextureAlignment::Face );

                if ( !ProjectionValue )
                    return false;

                if ( *ProjectionValue != Face.Texture )
                    Changes.push_back( { iLoopIndex, std::move( *ProjectionValue ) } );
            }

            if ( Changes.empty() )
                return true;

            auto Updated = Brush.WithFaceTextures( Changes );

            if ( !Updated )
                return false;

            Brush = std::move( *Updated );

            return true;
        }
    }

    void BrushEditing::SetBlockShape( BlockShape Shape )
    {
        if ( m_BlockShape == Shape )
            return;

        if ( DrawingCameraBlock() || ( ( Shape == BlockShape::Polygon || m_BlockShape == BlockShape::Polygon ) && HasDraft() ) )
            Cancel();

        m_Overlay.BlockSnap.reset();
        m_Overlay.BlockGuide.reset();
        m_BlockFace.reset();
        m_BlockShape = Shape;

        if ( Shape == BlockShape::Rock && m_nPrimitiveSides < 4 )
            m_nPrimitiveSides = 4;

        emit changed();
    }

    void BrushEditing::SetStairParameters( StairParameters_t Settings )
    {
        m_Stairs = Settings;

        emit changed();
    }

    void BrushEditing::SetPrimitiveSides( std::size_t nSides )
    {
        nSides = std::clamp<std::size_t>( nSides, m_BlockShape == BlockShape::Rock ? 4 : 3, 64 );

        if ( m_nPrimitiveSides == nSides )
            return;

        m_nPrimitiveSides = nSides;

        emit changed();
    }

    void BrushEditing::SetArchParameters( ArchParameters_t Parameters )
    {
        m_ArchParameters = Parameters;

        emit changed();
    }

    void BrushEditing::SetSphereSubdivisions( std::size_t nSubdivisions )
    {
        nSubdivisions = std::clamp<std::size_t>( nSubdivisions, 1, 4 );

        if ( nSubdivisions == m_nSphereSubdivisions )
            return;

        m_nSphereSubdivisions = nSubdivisions;

        emit changed();
    }

    void BrushEditing::SetSphereSides( std::size_t nSides )
    {
        nSides = std::clamp<std::size_t>( nSides, 3, 16 );

        if ( m_nSphereSides == nSides )
            return;

        m_nSphereSides = nSides;

        emit changed();
    }

    void BrushEditing::SetSphereDetail( SphereDetail Detail )
    {
        if ( m_SphereDetail == Detail )
            return;

        if ( Detail == SphereDetail::FaceCount )
        {
            const auto nCount = m_SphereDetail == SphereDetail::Sides ? m_nSphereSides * m_nSphereSides
                                                                      : 8 * m_nSphereSubdivisions * m_nSphereSubdivisions;
            m_iSphereSuggestedFaces = std::min( nCount, MAX_EXACT_SPHERE_FACES );
        }

        m_SphereDetail = Detail;

        emit changed();
    }

    void BrushEditing::SetSphereFaceCount( std::size_t iFaces )
    {
        iFaces = std::clamp<std::size_t>( iFaces, 4, MAX_EXACT_SPHERE_FACES );

        if ( m_SphereFaceCount == iFaces )
            return;

        m_SphereFaceCount = iFaces;

        emit changed();
    }

    void BrushEditing::SetTorusParameters( TorusParameters_t Parameters )
    {
        m_TorusParameters = Parameters;

        emit changed();
    }

    void BrushEditing::SetPrimitiveReorientation( bool bEnabled )
    {
        if ( m_bReorientPrimitives == bEnabled )
            return;

        m_bReorientPrimitives = bEnabled;

        emit changed();
    }

    std::optional<std::vector<CBrush>> BrushEditing::PrimitiveBrushes( PrimitiveEdges *pSurfaceEdges, PolygonFit *pFit ) const
    {
        const auto ProjectionValue = m_bReorientPrimitives || m_BlockShape == BlockShape::Polygon ? m_PrimitiveProjection : Projection::Top;
        auto Bounds = m_Overlay.GridBounds ? *m_Overlay.GridBounds : *m_Overlay.Bounds;
        auto Frame = m_Overlay.DraftFrame;

        // Peter: Build asymmetric shapes from the base toward the cap, including negative heights.
        if ( DrawingCameraBlock() && m_BlockShape != BlockShape::Block && Frame && Bounds.vecMins.dblZ < 0 )
        {
            Bounds.vecMaxs.dblZ = -Bounds.vecMins.dblZ;
            Bounds.vecMins.dblZ = 0;
            Frame->vecZAxis = Frame->vecZAxis * -1;
        }

        const auto AxisValue = ProjectionValue == Projection::Front ? BuildAxis::X : ProjectionValue == Projection::Side ? BuildAxis::Y
                                                                                                                         : BuildAxis::Z;
        std::vector<CBrush> ResultValue;

        if ( m_BlockShape == BlockShape::Arch || m_BlockShape == BlockShape::Torus || m_BlockShape == BlockShape::Polygon || m_BlockShape >= BlockShape::Stairs )
        {
            std::optional<std::vector<CBrush>> Parts;

            if ( m_BlockShape >= BlockShape::Stairs )
            {
                const bool bCurved = m_BlockShape == BlockShape::CurvedStairs || m_BlockShape == BlockShape::CurvedRamp;
                const bool bRamp = m_BlockShape == BlockShape::Ramp || m_BlockShape == BlockShape::CurvedRamp;

                Parts = MakeStairs( Bounds, AxisValue, m_Stairs, bCurved, bRamp, m_strCurrentTexture );
            }
            else if ( m_BlockShape == BlockShape::Polygon )
                Parts = MakePolygon( Bounds, AxisValue, m_PolygonNodes, m_strCurrentTexture, pFit );
            else if ( m_BlockShape == BlockShape::Arch )
                Parts = MakeArch( Bounds, AxisValue, m_ArchParameters, m_strCurrentTexture );
            else
                Parts = MakeTorus( Bounds, AxisValue, m_TorusParameters, m_strCurrentTexture, pSurfaceEdges );

            if ( !Parts )
                return {};

            ResultValue = std::move( *Parts );
        }
        else if ( m_BlockShape == BlockShape::Rock )
        {
            auto Rock = MakeRock( Bounds, m_nPrimitiveSides, m_nRockSeed, m_strCurrentTexture );

            if ( !Rock )
                return {};

            ResultValue.push_back( std::move( *Rock ) );
        }
        else
        {
            constexpr std::array KINDS{ PrimitiveKind::Block, PrimitiveKind::Wedge, PrimitiveKind::Cylinder, PrimitiveKind::Spike, PrimitiveKind::Sphere };
            const auto KindValue = KINDS.at( static_cast<std::size_t>( m_BlockShape ) );
            const auto nSides = KindValue == PrimitiveKind::Sphere ? m_nSphereSubdivisions : m_nPrimitiveSides;
            std::optional<CBrush> Brush;

            if ( KindValue == PrimitiveKind::Sphere && m_SphereDetail == SphereDetail::Sides )
                Brush = MakeSphereWithSides( Bounds, m_nSphereSides, m_strCurrentTexture );
            else if ( KindValue == PrimitiveKind::Sphere && m_SphereDetail == SphereDetail::FaceCount )
                Brush = MakeSphereWithFaceCount( Bounds, SphereFaceCount(), m_strCurrentTexture );
            else
                Brush = MakePrimitive( Bounds, KindValue, nSides, AxisValue, m_strCurrentTexture );

            if ( !Brush )
                return {};

            ResultValue.push_back( std::move( *Brush ) );
        }

        if ( !DrawingCameraBlock() && ( m_BlockShape == BlockShape::Cylinder || m_BlockShape == BlockShape::Spike || m_BlockShape == BlockShape::Wedge || m_BlockShape == BlockShape::Arch ) )
            for ( auto &Brush : ResultValue )
            {
                auto Snapped = SnapPrimitiveVertices( Brush );

                if ( !Snapped )
                    return {};

                Brush = std::move( *Snapped );
            }

        if ( m_bFaceAlignedNewTextures )
            for ( auto &Brush : ResultValue )
                if ( !AlignNewFaceTextures( Brush ) )
                    return {};

        if ( Frame )
        {
            for ( auto &Brush : ResultValue )
            {
                auto Placed = Brush.Transformed( *Frame, true );

                if ( !Placed )
                    return {};

                Brush = std::move( *Placed );
            }

            if ( pSurfaceEdges )
                for ( auto &EdgeValue : *pSurfaceEdges )
                    for ( auto &vecPoint : EdgeValue )
                        vecPoint = Frame->Apply( vecPoint );
        }

        return ResultValue;
    }

    bool BrushEditing::HasGeometryDraft() const
    {
        return m_ClipDraft.has_value() || m_VertexScale.has_value() || !m_VerticesSelected.empty() || !m_VerticesInserted.empty();
    }

    void BrushEditing::ResetGeometryDraft( bool bKeepVertexScale )
    {
        m_Model.reset();
        m_PolygonNodes.clear();
        m_PolygonCursor.reset();
        m_Overlay.BlockSnap.reset();
        m_Overlay.BlockGuide.reset();
        m_BlockFace.reset();
        m_ExtrudeFace.reset();
        m_VertexContextFace.reset();
        m_ClipDraft.reset();
        m_ClipDrag.reset();
        SetVertexSelection( {} );
        m_VerticesInserted.clear();
        m_VertexDrag.reset();

        if ( bKeepVertexScale && m_VertexScale && m_VertexScale->Baseline.Version == m_Document.Version() )
            ResetVertexScaleTarget();
        else
            m_VertexScale.reset();

        m_vecVertexDelta = {};
        m_strGeometryIssue.clear();
    }

    void BrushEditing::CycleGeometryMode()
    {
        if ( m_Tool == ViewTool::Clip )
        {
            m_ClipKeep = m_ClipKeep == ClipKeep::Behind ? ClipKeep::Beyond : m_ClipKeep == ClipKeep::Beyond ? ClipKeep::Both
                                                                                                            : ClipKeep::Behind;
            m_strGeometryIssue.clear();
        }
        else if ( m_Tool == ViewTool::Vertex )
        {
            if ( !CheckVertexScaleVersion() )
                return;

            if ( m_VertexDrag || ( m_VertexScale && PointerDown() ) )
                CancelPointerGesture();

            m_VertexMode = m_VertexMode == VertexMode::Both       ? VertexMode::Vertices
                           : m_VertexMode == VertexMode::Vertices ? VertexMode::Edges
                                                                  : VertexMode::Both;
            auto Handles = m_VerticesSelected;
            std::erase_if( Handles, [this]( const VertexHandle_t &Handle )
                           {
                               return ( m_VertexMode == VertexMode::Vertices && Handle.IsEdge() ) ||
                                      ( m_VertexMode == VertexMode::Edges && !Handle.IsEdge() );
                           } );

            SelectVertexHandles( std::move( Handles ) );
        }
        else
        {
            return;
        }

        emit changed();
    }

    bool BrushEditing::CanToggleClipPoints() const
    {
        return m_bWorldBuilding && m_Tool == ViewTool::Clip && !PointerDown() && m_ClipDraft &&
               m_ClipDraft->CameraVersion && m_ClipDraft->vecFirst != m_ClipDraft->vecSecond;
    }

    bool BrushEditing::ThreePointClip() const
    {
        return m_ClipDraft && ( m_ClipDraft->bThreePoint || m_ClipDraft->Third );
    }

    bool BrushEditing::NeedsThirdClipPoint() const
    {
        return ThreePointClip() && !m_ClipDraft->Third;
    }

    void BrushEditing::ToggleCameraClipPoints()
    {
        if ( !CanToggleClipPoints() )
            return;

        m_ClipDraft->bThreePoint = !ThreePointClip();
        m_ClipDraft->Third.reset();
        m_strGeometryIssue.clear();

        emit changed();
    }

    void BrushEditing::RemoveClipPoint()
    {
        if ( !m_ClipDraft || !m_ClipDraft->CameraVersion || PointerDown() )
            return;

        if ( m_ClipDraft->Third )
        {
            m_ClipDraft->Third.reset();
            m_ClipDraft->bThreePoint = true;
        }
        else if ( m_ClipDraft->bHasSecond )
        {
            m_ClipDraft->vecSecond = m_ClipDraft->vecFirst;
            m_ClipDraft->bThreePoint = false;
            m_ClipDraft->bHasSecond = false;
        }
        else
            m_ClipDraft.reset();

        m_strGeometryIssue.clear();

        emit changed();
    }

    bool BrushEditing::CancelClipDrag()
    {
        if ( !m_ClipDrag || !m_ClipDrag->pCamera )
            return false;

        m_ClipDraft = m_ClipDrag->Before;
        m_ClipDrag.reset();
        m_strGeometryIssue.clear();

        emit changed();

        return true;
    }

    void BrushEditing::ToggleClipDimensions()
    {
        m_bClipDimensions = !m_bClipDimensions;

        emit changed();
    }

    void BrushEditing::HoverExtrude( const std::optional<FaceHit> &Hit )
    {
        if ( m_Tool != ViewTool::Extrude || m_Gesture )
            return;

        if ( Hit && Hit->ID == m_ExtrudeFace && !Hit->BrushPose )
            return;

        std::optional<FaceID_t> Target;
        QString strIssue;

        if ( Hit )
        {
            const auto ID = Hit->ID.Brush;
            const auto pBrush = m_Document.FindBrush( ID );

            if ( !pBrush || Hit->ID.iFace >= pBrush->Faces().size() )
                return;

            const auto &Face = pBrush->Faces()[Hit->ID.iFace];

            if ( Hit->BrushPose )
                strIssue = tr( "Stop the entity motion preview before extruding." );
            else if ( IsTerrainBrush( m_Document, ID ) )
                strIssue = tr( "Terrain faces cannot be extruded." );
            else if ( !m_Document.BrushRecord( ID ).RedundantPlanes.empty() )
                strIssue = tr( "This solid contains redundant source planes." );
            else if ( QString::fromStdString( Face.Texture.strName ).compare( "ORIGIN", Qt::CaseInsensitive ) == 0 )
                strIssue = tr( "An origin brush cannot be extruded." );
            else if ( Face.Winding.size() > CBrush::MAX_FACES - 2 || m_Document.Brushes().size() >= MAX_MAP_OBJECTS )
                strIssue = tr( "Extrusion would exceed the face or object limit." );
            else
                Target = Hit->ID;
        }

        if ( Target == m_ExtrudeFace && strIssue == m_strGeometryIssue )
            return;

        m_ExtrudeFace = Target;
        m_strGeometryIssue = strIssue;

        emit changed();
    }

    void BrushEditing::UpdateExtrusion( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers )
    {
        auto &Gesture = *m_Gesture;

        if ( !m_ExtrudeFace || Gesture.pView != &View || View.ProjectionValue != Projection::Camera || Gesture.Version != m_Document.Version() )
        {
            Cancel();

            return;
        }

        if ( !InsideViewport( Pixel, Size ) )
            return;

        double dblDepth = QPointF::dotProduct( Pixel - Gesture.PressPixel, Gesture.HeightPerPixel );

        if ( !std::isfinite( dblDepth ) || dblDepth <= 0 )
            dblDepth = 0;
        else if ( !GestureActive( "drag.snap", Modifiers ) )
            dblDepth = View.SnapCoordinate( dblDepth );

        Gesture.Modifiers = Modifiers;

        if ( dblDepth == Gesture.dblExtrusionDepth )
            return;

        Gesture.Extrusion.reset();
        Gesture.dblExtrusionDepth = dblDepth;
        m_strGeometryIssue.clear();

        if ( dblDepth > 0 )
        {
            const auto pSource = m_Document.FindBrush( m_ExtrudeFace->Brush );
            const auto iFace = m_ExtrudeFace->iFace;
            auto Prism = ExtrudeFace( *pSource, iFace, dblDepth, m_bFaceAlignedNewTextures );

            if ( !Prism )
            {
                m_strGeometryIssue = tr( "Cannot make a valid solid at this depth." );
            }
            else if ( Gesture.bExtendBrush )
            {
                if ( auto Merged = MergeExtrusion( *pSource, iFace, *Prism ) )
                {
                    const auto &Face = pSource->Faces()[iFace];
                    const auto vecOffset = Face.Plane.vecNormal * dblDepth;
                    const auto &Faces = Merged->Brush.Faces();

                    const auto fnIsCap = [&]( const BrushFace_t &Cap )
                    {
                        return Dot( Cap.Plane.vecNormal, Face.Plane.vecNormal ) > 0 && Cap.Texture == Prism->Faces()[1].Texture &&
                               MatchesExtrusionCap( *pSource, Face, vecOffset, Merged->Brush, Cap );
                    };

                    if ( std::any_of( Faces.begin(), Faces.end(), fnIsCap ) )
                        Gesture.Extrusion = std::move( Merged );
                }

                if ( !Gesture.Extrusion )
                    m_strGeometryIssue = tr( "Cannot extend as one convex brush. Drag without %1 to create a separate brush." ).arg( ShortcutLabel( "drag.extend" ) );
            }
            else
            {
                auto &Added = Gesture.Extrusion.emplace( std::move( *Prism ) );
                Added.SourceFaces.resize( Added.Brush.Faces().size() );
            }
        }

        emit changed();
    }

    void BrushEditing::FinishExtrusion( const ViewState_t &View, QSize Size, QPointF Pixel )
    {
        auto &Gesture = *m_Gesture;
        if ( !m_ExtrudeFace || !Gesture.Extrusion || Gesture.pView != &View || Gesture.Version != m_Document.Version() ||
             View.ProjectionValue != Projection::Camera )
        {
            Cancel();

            return;
        }

        // Peter: Outside the camera the prism is frozen. Only an in-view release can retract it to zero.
        if ( InsideViewport( Pixel, Size ) )
        {
            const double dblTravel = QPointF::dotProduct( Pixel - Gesture.PressPixel, Gesture.HeightPerPixel );

            if ( !std::isfinite( dblTravel ) || dblTravel <= 0 || ( !GestureActive( "drag.snap", Gesture.Modifiers ) && View.SnapCoordinate( dblTravel ) <= 0 ) )
            {
                Cancel();

                return;
            }
        }

        const auto ID = m_ExtrudeFace->Brush;
        BrushGeometryReplacement_t Replacement{ ID, {} };

        if ( !Gesture.bExtendBrush )
        {
            // Peter: Keeping the source first makes the separate brush inherit its exact owner and group.
            auto &Original = Replacement.Parts.emplace_back( *m_Document.FindBrush( ID ) );
            Original.SourceFaces.resize( Original.Brush.Faces().size() );
            std::iota( Original.SourceFaces.begin(), Original.SourceFaces.end(), std::size_t{} );
        }

        Replacement.Parts.push_back( std::move( *Gesture.Extrusion ) );

        std::vector<BrushGeometryReplacement_t> Replacements;
        Replacements.push_back( std::move( Replacement ) );
        const auto Result = ReplaceBrushGeometry( m_Document, std::move( Replacements ) );

        if ( Result )
        {
            FinishCommit( *Result, false );

            return;
        }

        Cancel();
        m_strGeometryIssue = tr( "The document rejected the new solid." );

        emit changed();
    }

    QString BrushEditing::GeometryStatus() const
    {
        if ( m_Model )
            return m_Model->strIssue.isEmpty() ? tr( "3D modeling. Drag to preview, %1 to apply or %2 to cancel." ).arg( ShortcutLabel( "viewport.confirm" ), ShortcutLabel( "viewport.cancel" ) ) : m_Model->strIssue;

        if ( m_bWorldBuilding && ActiveGizmo() != GizmoHandle::Bounds && m_GizmoMode == GizmoMode::Pivot && m_bPivotEditing && !m_bPickingWorkplane )
        {
            if ( const auto Point = Pivot() )
                return tr( "Pivot   X %1   Y %2   Z %3" ).arg( Point->dblX, 0, 'g', 8 ).arg( Point->dblY, 0, 'g', 8 ).arg( Point->dblZ, 0, 'g', 8 );
        }

        if ( ActiveGizmo() != GizmoHandle::None )
        {
            const auto vecDelta = m_Overlay.Transform ? m_Overlay.Transform->vecOffset : Vec3{};
            const auto fnSigned = []( double dblValue )
            {
                return ( dblValue > 0 ? QStringLiteral( "+" ) : QString() ) + QString::number( dblValue, 'g', 8 );
            };

            if ( m_Gesture->Gizmo == GizmoHandle::Bounds && m_Gesture->ActionValue == Action::Shear )
                return tr( "Shear   Offset %1" ).arg( fnSigned( m_Gesture->dblShearOffset ) );

            if ( m_Gesture->ActionValue == Action::Resize && m_Overlay.Bounds )
            {
                const auto &Basis = m_Gesture->Basis;
                const auto Scale = Basis.Then( m_Overlay.Transform.value_or( BrushTransform_t{} ) ).Then( InverseOrthonormalFrame( Basis ) );
                const auto vecSize = Basis == BrushTransform_t{} ? m_Overlay.Bounds->vecMaxs - m_Overlay.Bounds->vecMins
                                                                 : Scale.Apply( m_Gesture->Bounds.vecMaxs ) - Scale.Apply( m_Gesture->Bounds.vecMins );

                if ( m_Gesture->Gizmo == GizmoHandle::Bounds )
                    return tr( "Resize   Size %1 × %2 × %3" ).arg( vecSize.dblX ).arg( vecSize.dblY ).arg( vecSize.dblZ );

                return tr( "Scale X %1   Y %2   Z %3    Size %4 × %5 × %6" )
                    .arg( Scale.vecXAxis.dblX, 0, 'g', 6 )
                    .arg( Scale.vecYAxis.dblY, 0, 'g', 6 )
                    .arg( Scale.vecZAxis.dblZ, 0, 'g', 6 )
                    .arg( vecSize.dblX, 0, 'g', 7 )
                    .arg( vecSize.dblY, 0, 'g', 7 )
                    .arg( vecSize.dblZ, 0, 'g', 7 );
            }

            if ( m_Gesture->ActionValue == Action::Rotate )
            {
                const auto vecNormal = m_Gesture->Gizmo == GizmoHandle::Bounds ? m_Gesture->DragPlane.vecNormal : m_Gesture->vecAllowed;
                const auto Axis = vecNormal.dblX != 0 ? "X" : vecNormal.dblY != 0 ? "Y"
                                                                                  : "Z";

                return tr( "Rotate %1   %2°" ).arg( Axis, fnSigned( m_Gesture->dblEffectiveAngle ) );
            }

            const auto strAction = GestureActive( "drag.copy", m_Gesture->Modifiers ) ? tr( "Duplicate   X %1   Y %2   Z %3" ) : tr( "Move   X %1   Y %2   Z %3" );

            return strAction.arg( fnSigned( vecDelta.dblX ), fnSigned( vecDelta.dblY ), fnSigned( vecDelta.dblZ ) );
        }

        if ( m_Overlay.BlockGuide )
        {
            const auto vecNormal = m_Overlay.BlockGuide->vecZAxis;
            const auto Plane = vecNormal.dblZ ? "XY" : vecNormal.dblX ? "YZ"
                                                                      : "XZ";
            const auto Label = tr( "Block - %1 plane" ).arg( Plane );

            if ( m_Overlay.BlockSnap )
                return Label + ( m_Overlay.BlockSnap->bCenter ? tr( "   Center" ) : m_Overlay.BlockSnap->bEdge ? tr( "   Edge" )
                                                                                                               : tr( "   Vertex" ) );

            return Label;
        }

        if ( m_Overlay.BlockSnap && !DrawingCameraBlock() )
            return m_Overlay.BlockSnap->bCenter ? tr( "Block - Center" ) : m_Overlay.BlockSnap->bEdge ? tr( "Block - Edge" )
                                                                                                      : tr( "Block - Vertex" );

        if ( DrawingCameraBlock() )
        {
            if ( !m_Overlay.GridBounds )
                return tr( "Block - move the cursor back onto the workplane." );

            const auto &Bounds = *m_Overlay.GridBounds;
            const auto vecSize = Bounds.vecMaxs - Bounds.vecMins;
            const double dblHeight = Bounds.vecMins.dblZ + Bounds.vecMaxs.dblZ;
            const auto strDimensions = tr( "Width %1   Depth %2   Height %3" ).arg( vecSize.dblX ).arg( vecSize.dblY ).arg( dblHeight );

            if ( m_Overlay.BlockSnap )
                return strDimensions + ( m_Overlay.BlockSnap->bCenter ? tr( "   Center" ) : m_Overlay.BlockSnap->bEdge ? tr( "   Edge" )
                                                                                                                       : tr( "   Vertex" ) );

            if ( m_Gesture->ActionValue == Action::BlockFootprint )
                return strDimensions + tr( "   Drag to set the footprint." );

            if ( dblHeight != 0 && !m_strGeometryDetail.isEmpty() )
                return strDimensions + "   " + m_strGeometryDetail;

            return strDimensions + ( dblHeight == 0 ? tr( "   Move the mouse to set height." ) : tr( "   Click or press %1 to create. %2 for exact dimensions." ).arg( ShortcutLabel( "viewport.confirm" ), ShortcutLabel( "viewport.dimensions" ) ) );
        }

        if ( m_Tool == ViewTool::Block && m_BlockShape == BlockShape::Polygon && !m_bPickingWorkplane )
        {
            if ( !m_strGeometryDetail.isEmpty() )
                return m_strGeometryDetail;

            if ( m_Overlay.Bounds && m_Overlay.KindValue == OverlayKind::Block )
                return tr( "Polygon - resize in any 2D view. %1 creates the solid. %2 reopens the outline." ).arg( ShortcutLabel( "viewport.confirm" ), ShortcutLabel( "block.undoCorner" ) );

            return tr( "Polygon - click at least three corners. Click the first point or double-click to close. %1 removes a point. %2 builds." ).arg( ShortcutLabel( "block.undoCorner" ), ShortcutLabel( "viewport.confirm" ) );
        }

        if ( m_bPickingWorkplane )
            return tr( "Click a face in the 3D camera to align the 2D views. %1 cancels." ).arg( ShortcutLabel( "viewport.cancel" ) );

        if ( m_Tool == ViewTool::Extrude )
        {
            if ( m_Gesture )
            {
                const auto strTool = m_Gesture->bExtendBrush ? tr( "Extend brush" ) : tr( "Extrude Face" );
                auto strStatus = tr( "%1   Depth %2 units" ).arg( strTool ).arg( m_Gesture->dblExtrusionDepth, 0, 'g', 8 );

                if ( !m_strGeometryIssue.isEmpty() )
                    strStatus += QStringLiteral( "   " ) + m_strGeometryIssue;

                return strStatus;
            }

            if ( !m_strGeometryIssue.isEmpty() )
                return tr( "Extrude Face - %1" ).arg( m_strGeometryIssue );

            return tr( "Extrude Face - drag outward in the 3D view. Hold %1 at the start to extend the brush." ).arg( ShortcutLabel( "drag.extend" ) );
        }

        if ( m_Tool == ViewTool::Clip )
        {
            const char *pszMode = m_ClipKeep == ClipKeep::Behind ? "Keep first side" : m_ClipKeep == ClipKeep::Beyond ? "Keep second side"
                                                                                                                      : "Keep both sides";
            auto strStatus = QStringLiteral( "Clip   %1%2" ).arg( QString::fromLatin1( pszMode ), m_strGeometryDetail );

            if ( m_bWorldBuilding && ( !m_ClipDraft || m_ClipDraft->CameraVersion ) )
            {
                strStatus += ThreePointClip() ? tr( "   3-point" ) : tr( "   2-point" );
                if ( !m_ClipDraft )
                    strStatus += tr( "   Click to place point 1." );
                else
                {
                    if ( m_ClipDraft->bHasSecond )
                        strStatus += tr( "   %1 toggles 2/3 points." ).arg( ShortcutLabel( "clip.points" ) );

                    strStatus += tr( "   %1 removes the last point." ).arg( ShortcutLabel( "clip.remove" ) );
                }
            }

            if ( m_ClipDraft && m_ClipDraft->vecFirst == m_ClipDraft->vecSecond && !m_ClipDraft->Third )
                strStatus += m_ClipDraft->bHasSecond ? tr( "   Coincident points. Drag a point apart." ) : tr( "   Place the second point" );
            else if ( NeedsThirdClipPoint() )
                strStatus += tr( "   Place the third point on a face or workplane." );
            else if ( m_ClipDraft && m_ClipDraft->Third && !ClipPlane( m_ClipDraft->vecDepth, m_ClipDraft->vecFirst, m_ClipDraft->vecSecond, m_ClipDraft->Third ) )
                strStatus += tr( "   Collinear points. Drag a point off the line." );
            else if ( m_ClipDraft && m_ClipDraft->CameraVersion && !m_ClipDraft->Third )
                strStatus += tr( "   Drag endpoints. %1 clips, %2 cancels." ).arg( ShortcutLabel( "viewport.confirm" ), ShortcutLabel( "viewport.cancel" ) );
            else if ( m_ClipDraft && m_ClipDraft->CameraVersion )
                strStatus += tr( "   Drag points on faces. %1-drag point 3 for depth. %2 clips, %3 cancels." ).arg( ShortcutLabel( "drag.clipDepth" ), ShortcutLabel( "viewport.confirm" ), ShortcutLabel( "viewport.cancel" ) );
            else if ( m_ClipDraft && !m_ClipDraft->Third )
                strStatus += tr( "   Click another view for a third point or press %1 to clip" ).arg( ShortcutLabel( "viewport.confirm" ) );

            if ( !m_strGeometryIssue.isEmpty() )
                strStatus += QStringLiteral( "   %1" ).arg( m_strGeometryIssue );

            return strStatus;
        }

        if ( m_Tool == ViewTool::Vertex )
        {
            const char *pszMode = m_VertexMode == VertexMode::Both ? "Vertices and edges" : m_VertexMode == VertexMode::Vertices ? "Vertices"
                                                                                                                                 : "Edges";
            const auto strDetail = m_strGeometryIssue.isEmpty() ? m_strGeometryDetail : QStringLiteral( "   %1" ).arg( m_strGeometryIssue );
            auto strStatus = QStringLiteral( "%1   %2 selected%3" ).arg( QString::fromLatin1( pszMode ) ).arg( m_VerticesSelected.size() ).arg( strDetail );

            if ( HasDraft() && !PointerDown() )
                strStatus += tr( "   Press %1 to select the enclosed handles" ).arg( ShortcutLabel( "viewport.confirm" ) );

            return strStatus;
        }

        return m_strGeometryDetail;
    }

    std::vector<MappedVertex_t> BrushEditing::MappedPoints( ObjectID_t ID, const VertexScale_t *pScale ) const
    {
        const auto *pBrush = pScale ? &pScale->Baseline.Sources.at( ID ).Brush : m_Document.FindBrush( ID );

        if ( !pBrush )
            return {};

        const auto &Vertices = pBrush->Vertices();
        const auto &Inserted = pScale ? pScale->Inserted : m_VerticesInserted;
        const auto Extra = Inserted.find( ID );
        std::vector<MappedVertex_t> Points;
        Points.reserve( Vertices.size() + ( Extra == Inserted.end() ? 0 : Extra->second.size() ) );

        for ( std::size_t iLoopIndex = 0; iLoopIndex < Vertices.size(); ++iLoopIndex )
            Points.push_back( { Vertices[iLoopIndex], iLoopIndex } );

        if ( Extra != Inserted.end() )
            Points.insert( Points.end(), Extra->second.begin(), Extra->second.end() );

        return Points;
    }

    std::vector<std::pair<BrushEditing::VertexHandle_t, Vec3>> BrushEditing::VertexHandles( const std::map<ObjectID_t, CBrush> *pPreviews ) const
    {
        std::vector<std::pair<VertexHandle_t, Vec3>> Handles;

        for ( const auto ID : m_Selection )
        {
            if ( m_HiddenBrushes.contains( ID ) )
                continue;

            const auto *pCurrent = m_Document.FindBrush( ID );
            const auto *pBrush = pCurrent;

            if ( pPreviews )
            {
                if ( const auto Found = pPreviews->find( ID ); Found != pPreviews->end() )
                    pBrush = &Found->second;
            }

            if ( !pBrush )
                continue;

            if ( m_VertexMode != VertexMode::Edges )
            {
                std::size_t iLoopIndex{};

                for ( const auto &vecPoint : pBrush->Vertices() )
                {
                    Handles.push_back( { { ID, iLoopIndex, iLoopIndex }, vecPoint } );
                    ++iLoopIndex;
                }

                if ( const auto Extra = m_VerticesInserted.find( ID ); pBrush == pCurrent && Extra != m_VerticesInserted.end() )
                    for ( const auto &Point : Extra->second )
                    {
                        Handles.push_back( { { ID, iLoopIndex, iLoopIndex }, Point.vecPosition } );
                        ++iLoopIndex;
                    }
            }

            if ( m_VertexMode != VertexMode::Vertices )
            {
                for ( const auto &Face : pBrush->Faces() )
                {
                    for ( std::size_t iLoopIndex = 0; iLoopIndex < Face.Winding.size(); ++iLoopIndex )
                    {
                        const auto iA = Face.Winding[iLoopIndex];
                        const auto iB = Face.Winding[( iLoopIndex + 1 ) % Face.Winding.size()];

                        if ( iA < iB )
                            Handles.push_back( { { ID, iA, iB }, ( pBrush->Vertices()[iA] + pBrush->Vertices()[iB] ) * 0.5 } );
                    }
                }
            }
        }

        return Handles;
    }

    void BrushEditing::SelectVertexBox( const ViewState_t &View, QSize Size, QRectF Area, bool bToggle, bool bContained )
    {
        const bool bCamera = View.ProjectionValue == Projection::Camera;
        const double dblRatio = View.dblPixelRatio;
        const double dblSize = qRound( VERTEX_GRIP_DIAMETER * dblRatio );
        const auto vecForward = World( View.CameraForward() );
        std::set<VertexHandle_t> Hits;

        for ( const auto &[Handle, vecAt] : VertexHandles() )
        {
            if ( !Hits.empty() && !Hits.begin()->IsEdge() && Handle.IsEdge() )
                continue;

            const auto Center = View.HandleScreenPosition( vecAt, Size );

            if ( !Center )
                continue;

            // Peter: Match the pixel-aligned outside of the grip in overlay.vert, including its outline.
            const auto fnStart = [&]( double dblCenter )
            {
                return std::floor( dblCenter * dblRatio - dblSize * 0.5 + 0.5 ) / dblRatio;
            };
            const QRectF Grip( fnStart( Center->x() ), fnStart( Center->y() ), dblSize / dblRatio, dblSize / dblRatio );

            if ( bContained )
            {
                if ( Grip.left() <= Area.left() || Grip.right() >= Area.right() || Grip.top() <= Area.top() || Grip.bottom() >= Area.bottom() )
                    continue;
            }
            else if ( Grip.left() > Area.right() || Grip.right() < Area.left() || Grip.top() > Area.bottom() || Grip.bottom() < Area.top() )
                continue;

            if ( bCamera )
            {
                if ( Dot( vecAt - World( View.vecCameraPosition ), vecForward ) <= 0 ||
                     !VisibleViewportBrush( View, Handle.Brush, *m_Document.FindBrush( Handle.Brush ) ) )
                    continue;

                if ( !View.Preferences.bSelectThrough )
                {
                    const auto Hit = View.PickFace( m_Document, *Center, Size );

                    if ( Hit && Dot( vecAt - Hit->vecPoint, vecForward ) > 1e-4 )
                        continue;
                }
            }

            if ( !Hits.empty() && !Handle.IsEdge() && Hits.begin()->IsEdge() )
                Hits.clear();

            Hits.insert( Handle );
        }

        if ( bToggle && Hits.empty() )
            return;

        if ( bToggle && !m_VerticesSelected.empty() && Hits.begin()->IsEdge() == m_VerticesSelected.begin()->IsEdge() )
        {
            for ( const auto &Previous : m_VerticesSelected )
                if ( !Hits.erase( Previous ) )
                    Hits.insert( Previous );
        }

        SelectVertexHandles( std::move( Hits ) );
    }

    void BrushEditing::SetVertexSelection( std::set<VertexHandle_t> Handles )
    {
        if ( !Handles.empty() )
        {
            const bool bEdges = Handles.begin()->IsEdge();

            std::erase_if( Handles, [bEdges]( const VertexHandle_t &Handle )
                           {
                               return Handle.IsEdge() != bEdges;
                           } );
        }

        if ( m_VertexAnchor && !Handles.contains( *m_VertexAnchor ) )
            m_VertexAnchor.reset();

        m_VerticesSelected = std::move( Handles );
    }

    void BrushEditing::SelectVertexHandles( std::set<VertexHandle_t> Handles )
    {
        const bool bChanged = Handles != m_VerticesSelected;
        SetVertexSelection( std::move( Handles ) );

        if ( !bChanged && ( !m_VertexScale || m_VerticesSelected == m_VertexScale->Handles ) )
            return;

        if ( m_VertexScale )
            ResetVertexScaleTarget();
    }

    void BrushEditing::RetainVertexHandles( const std::set<VertexHandle_t> &Handles )
    {
        std::set<VertexHandle_t> ValidHandles;

        for ( const auto &[Handle, vecCenter] : VertexHandles() )
            if ( Handles.contains( Handle ) )
                ValidHandles.insert( Handle );

        SetVertexSelection( std::move( ValidHandles ) );
    }

    std::optional<Vec3> BrushEditing::ClipPoint( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers,
                                                 const BrushTransform_t &Frame ) const
    {
        const auto Hit = View.BlockPlaneHit( Pixel, Size, Frame );

        if ( !Hit )
            return {};

        const Plane_t Plane{ Frame.vecZAxis, Dot( Frame.vecOffset, Frame.vecZAxis ) };

        if ( const auto Target = CameraPlaneSnap( View, Size, Pixel, Modifiers, Plane ) )
            return Target->vecPosition;

        if ( !View.bSnapEnabled || GestureActive( "drag.snap", Modifiers ) )
            return Hit;

        const auto Local = InverseOrthonormalFrame( Frame ).Apply( *Hit );

        return Frame.Apply( { ConstructionCoordinate( Local.dblX, View, Modifiers ), ConstructionCoordinate( Local.dblY, View, Modifiers ), 0 } );
    }

    std::optional<Vec3> BrushEditing::PathControlPoint( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers,
                                                        Vec3 vecAnchor, std::optional<BrushTransform_t> &Frame, bool bDrag ) const
    {
        if ( !InsideViewport( Pixel, Size ) )
            return {};

        if ( View.ProjectionValue != Projection::Camera )
        {
            auto Target = SnapTarget( View, Size, Pixel, Modifiers );

            if ( !Target )
                Target = SnapTarget( View, Size, Pixel, Modifiers, nullptr, nullptr, true );

            const bool bSnap = !Target && View.bSnapEnabled && !GestureActive( "drag.snap", Modifiers );
            const auto WorldPoint = Target.value_or( World( View.WorldAt( Pixel, Size ) ) );

            return vecAnchor + View.PlanarTranslation( WorldPoint - vecAnchor, vecAnchor, bSnap );
        }

        if ( !m_bWorldBuilding || !View.Preferences.bWorldBuilding )
            return {};

        if ( !Frame )
        {
            std::optional<FaceID_t> Face;
            Frame = BlockFrame( View, Size, Pixel, Modifiers, Face );

            if ( bDrag )
                Frame->vecOffset = Frame->vecOffset + Frame->vecZAxis * Dot( vecAnchor - Frame->vecOffset, Frame->vecZAxis );
        }

        return ClipPoint( View, Size, Pixel, Modifiers, *Frame );
    }

    bool BrushEditing::SetClipPlane( const SurfaceWorkplane_t &Frame )
    {
        if ( !m_bWorldBuilding || m_Tool != ViewTool::Clip || m_Selection.empty() || PointerDown() )
            return false;

        const auto &Basis = Frame.Basis;
        const auto O = Basis.vecOffset;
        m_ClipDraft = ClipDraft_t{ Basis.vecYAxis, O, O + Basis.vecXAxis * 64, O + Basis.vecYAxis * 64 };
        m_ClipDraft->Frame = Basis;
        m_ClipDraft->bHasSecond = true;
        m_ClipDraft->CameraVersion = m_Document.Version();
        m_strGeometryIssue.clear();

        emit changed();

        return true;
    }

    std::optional<BrushEditing::ClipPlacement_t> BrushEditing::CameraClipPlacement( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers ) const
    {
        if ( m_Selection.empty() || !InsideViewport( Pixel, Size ) || !View.Preferences.bWorldBuilding )
            return {};

        const bool bContinue = m_ClipDraft && !GestureActive( "drag.clipRestart", Modifiers );
        const bool bSecond = bContinue && !m_ClipDraft->bHasSecond && m_ClipDraft->vecFirst == m_ClipDraft->vecSecond;

        if ( bContinue )
        {
            double dblBest = 8;
            std::optional<ClipPlacement_t> Grip;
            const auto fnTest = [&]( Vec3 vecAt, ClipHandle Kind )
            {
                const auto Screen = View.HandleScreenPosition( vecAt, Size );

                if ( !Screen )
                    return;

                const double dblDistance = QLineF( Pixel, *Screen ).length();

                if ( dblDistance < dblBest )
                {
                    dblBest = dblDistance;
                    Grip = ClipPlacement_t{ Kind, vecAt, m_ClipDraft->Frame, true };
                }
            };

            fnTest( m_ClipDraft->vecFirst, ClipHandle::First );

            if ( !bSecond )
                fnTest( m_ClipDraft->vecSecond, ClipHandle::Second );

            if ( m_ClipDraft->Third )
                fnTest( *m_ClipDraft->Third, ClipHandle::Third );

            if ( Grip || ( !bSecond && !NeedsThirdClipPoint() ) )
                return Grip;
        }

        BrushTransform_t Frame;

        if ( bSecond )
            Frame = m_ClipDraft->Frame;
        else if ( m_Workplane && !bContinue && !GestureActive( "drag.clipDepth", Modifiers ) )
            Frame = m_Workplane->Basis;
        else
        {
            const auto Hit = View.PickFace( m_Document, Pixel, Size );
            const auto Surface = Hit && !Hit->BrushPose ? SurfaceWorkplane_t::FromFace( m_Document, *Hit ) : std::nullopt;

            if ( Surface )
            {
                Frame = Surface->Basis;
                Frame.vecOffset = Frame.vecZAxis * Dot( Frame.vecOffset, Frame.vecZAxis );
            }
            else if ( bContinue && m_Workplane )
                Frame = m_Workplane->Basis;
            else
                return {};
        }

        const auto Point = ClipPoint( View, Size, Pixel, Modifiers, Frame );

        if ( !Point )
            return {};

        return ClipPlacement_t{ bContinue && !bSecond ? ClipHandle::Third : ClipHandle::Second, *Point, Frame };
    }

    std::optional<Vec3> BrushEditing::CameraClipMarker( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers ) const
    {
        const auto Placement = CameraClipPlacement( View, Size, Pixel, Modifiers );

        return Placement ? std::optional( Placement->vecPoint ) : std::nullopt;
    }

    bool BrushEditing::PressCameraClip( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers )
    {
        const auto Placement = CameraClipPlacement( View, Size, Pixel, Modifiers );

        if ( !Placement )
            return false;

        const auto Before = m_ClipDraft;
        const auto &[Handle, vecPoint, Frame, bGrip] = *Placement;
        const bool bControl = GestureActive( "drag.clipDepth", Modifiers );
        m_strGeometryIssue.clear();

        if ( !bGrip )
        {
            if ( !m_ClipDraft || GestureActive( "drag.clipRestart", Modifiers ) )
            {
                if ( bControl )
                {
                    const auto Hit = View.PickFace( m_Document, Pixel, Size );
                    const auto Surface = Hit ? SurfaceWorkplane_t::FromFace( m_Document, *Hit ) : std::nullopt;

                    return Surface && SetClipPlane( *Surface );
                }

                m_ClipDraft = ClipDraft_t{ Frame.vecZAxis, vecPoint, vecPoint };
                m_ClipDraft->Frame = Frame;
            }
            else if ( Handle == ClipHandle::Second )
            {
                m_ClipDraft->vecSecond = vecPoint;
                m_ClipDraft->bHasSecond = vecPoint != m_ClipDraft->vecFirst;
            }
            else
            {
                if ( !ClipPlane( m_ClipDraft->vecDepth, m_ClipDraft->vecFirst, m_ClipDraft->vecSecond, vecPoint ) )
                {
                    m_strGeometryIssue = tr( "Place point 3 away from the line." );
                    emit changed();

                    return false;
                }

                m_ClipDraft->Third = vecPoint;
            }
        }

        m_ClipDraft->CameraVersion = m_Document.Version();
        m_ClipDrag = ClipDrag_t{ Handle, {}, *m_ClipDraft, false, &View, Pixel, bControl && Handle == ClipHandle::Third, Before };
        emit changed();

        return true;
    }

    void BrushEditing::MoveCameraClip( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers )
    {
        const auto &Drag = *m_ClipDrag;

        if ( Drag.pCamera != &View || Drag.Initial.CameraVersion != m_Document.Version() || !View.Preferences.bWorldBuilding )
        {
            Cancel();

            return;
        }

        // Peter: Release also sends a final move. Keep the last placed points while the cursor is outside or the ray misses the plane.
        if ( !std::isfinite( Pixel.x() ) || !std::isfinite( Pixel.y() ) || Pixel.x() < 0 || Pixel.y() < 0 ||
             Pixel.x() >= Size.width() || Pixel.y() >= Size.height() || QLineF( Drag.Press, Pixel ).length() < 3 )
            return;

        auto Draft = Drag.Initial;
        auto Frame = Draft.Frame;

        if ( Drag.bAdjustDepth )
        {
            const auto Units = View.BlockHeightPerPixel( Drag.Press, Size, *Draft.Third, Draft.vecDepth, true );
            double dblDepth = QPointF::dotProduct( Pixel - Drag.Press, Units );

            if ( View.bSnapEnabled && !GestureActive( "drag.snap", Modifiers ) )
                dblDepth = View.SnapCoordinate( dblDepth );

            Draft.Third = *Draft.Third + Draft.vecDepth * dblDepth;

            if ( !IsFinite( *Draft.Third ) )
                return;
        }
        else
        {
            if ( Drag.Handle == ClipHandle::Third )
            {
                const auto Hit = View.PickFace( m_Document, Pixel, Size );
                const auto Surface = Hit && !Hit->BrushPose ? SurfaceWorkplane_t::FromFace( m_Document, *Hit ) : std::nullopt;

                if ( Surface )
                    Frame = Surface->Basis;

                Frame.vecOffset = Frame.vecZAxis * Dot( Frame.vecZAxis, Surface ? Frame.vecOffset : *Draft.Third );
            }

            const auto Point = ClipPoint( View, Size, Pixel, Modifiers, Frame );

            if ( !Point )
                return;

            if ( Drag.Handle == ClipHandle::First )
                Draft.vecFirst = *Point;
            else if ( Drag.Handle == ClipHandle::Second )
                Draft.vecSecond = *Point;
            else
                Draft.Third = *Point;
        }

        if ( Drag.Handle == ClipHandle::First && !Draft.bHasSecond )
            Draft.vecSecond = Draft.vecFirst;

        Draft.bHasSecond |= Draft.vecFirst != Draft.vecSecond;
        m_ClipDraft = Draft;
        m_strGeometryIssue.clear();

        emit changed();
    }

    bool BrushEditing::GeometryPress( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers )
    {
        if ( m_Tool == ViewTool::Vertex )
            return PressVertexHandle( View, Size, Pixel, Modifiers );

        if ( m_Selection.empty() )
            return false;

        if ( View.ProjectionValue == Projection::Camera )
            return m_Tool == ViewTool::Clip && View.Preferences.bWorldBuilding && PressCameraClip( View, Size, Pixel, Modifiers );

        if ( m_Tool == ViewTool::Clip )
        {
            m_strGeometryIssue.clear();

            if ( m_ClipDraft && !GestureActive( "drag.clipRestart", Modifiers ) )
            {
                const double dblA = ( Projected( View, m_ClipDraft->vecFirst, Size ) - Pixel ).manhattanLength();
                const double dblB = ( Projected( View, m_ClipDraft->vecSecond, Size ) - Pixel ).manhattanLength();
                const double dblC = m_ClipDraft->Third ? ( Projected( View, *m_ClipDraft->Third, Size ) - Pixel ).manhattanLength() : 1e30;

                if ( std::min( { dblA, dblB, dblC } ) <= 10 )
                {
                    ClipHandle Handle;

                    if ( dblC < dblA && dblC < dblB )
                        Handle = ClipHandle::Third;
                    else
                        Handle = dblA <= dblB ? ClipHandle::First : ClipHandle::Second;

                    m_ClipDrag = ClipDrag_t{ Handle, World( View.WorldAt( Pixel, Size ) ), *m_ClipDraft, GestureActive( "drag.clipDepth", Modifiers ) };

                    emit changed();

                    return true;
                }
            }

            auto vecPoint = View.WorldAt( Pixel, Size );

            if ( !GestureActive( "drag.snap", Modifiers ) )
                vecPoint = View.Snap( vecPoint );

            const auto vecDepth = World( QVector3D::crossProduct( View.RightAxis(), View.UpAxis() ) );
            const auto Bounds = SelectionBounds();
            const auto vecStart = SnapTarget( View, Size, Pixel, Modifiers ).value_or( World( vecPoint ) );
            const auto vecAt = vecStart + vecDepth * Dot( vecDepth, ( Bounds->vecMins + Bounds->vecMaxs ) * 0.5 - vecStart );

            if ( m_ClipDraft && !GestureActive( "drag.clipRestart", Modifiers ) )
            {
                const bool bSecond = m_ClipDraft->vecFirst == m_ClipDraft->vecSecond;

                if ( bSecond )
                    m_ClipDraft->vecSecond = vecAt;
                else
                {
                    m_ClipDraft->Third = vecAt;
                }

                m_ClipDraft->bHasSecond = m_ClipDraft->vecFirst != m_ClipDraft->vecSecond;
                m_ClipDrag = ClipDrag_t{ bSecond ? ClipHandle::Second : ClipHandle::Third, vecAt, *m_ClipDraft };

                emit changed();

                return true;
            }

            m_ClipDraft = ClipDraft_t{ vecDepth, vecAt, vecAt };
            m_ClipDraft->Frame = { World( View.RightAxis() ), World( View.UpAxis() ), vecDepth, vecDepth * Dot( vecDepth, vecAt ) };
            m_ClipDrag = ClipDrag_t{ ClipHandle::Second, vecAt, *m_ClipDraft };
        }

        emit changed();

        return true;
    }

    bool BrushEditing::PressVertexHandle( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers )
    {
        const bool bCamera = View.ProjectionValue == Projection::Camera;
        const bool bSingle = bCamera || GestureActive( "drag.single", Modifiers );
        const auto vecNormal = World( bCamera ? View.CameraForward() : QVector3D::crossProduct( View.UpAxis(), View.RightAxis() ) );
        const auto Handles = VertexHandles();
        const std::pair<VertexHandle_t, Vec3> *pHit = nullptr;
        QPointF HitPixel;
        const auto fnPriority = [&]( const auto &Entry )
        {
            const auto &[Handle, Center] = Entry;
            const auto Depth = Dot( Center, vecNormal );

            return std::tuple{ !m_VerticesSelected.contains( Handle ), Depth, Handle };
        };

        double dblBest = 49;

        for ( const auto &Entry : Handles )
        {
            const auto Screen = View.HandleScreenPosition( Entry.second, Size );

            if ( !Screen )
                continue;

            const auto Offset = *Screen - Pixel;
            const auto dblDistance = QPointF::dotProduct( Offset, Offset );

            if ( dblDistance < dblBest || ( pHit && dblDistance == dblBest && fnPriority( Entry ) < fnPriority( *pHit ) ) )
            {
                dblBest = dblDistance;
                pHit = &Entry;
                HitPixel = *Screen;
            }
        }

        std::set<VertexHandle_t> Stack;

        if ( pHit )
        {
            Stack.insert( pHit->first );

            if ( !bSingle )
            {
                for ( const auto &[Handle, vecCenter] : Handles )
                {
                    if ( Handle.IsEdge() != pHit->first.IsEdge() )
                        continue;

                    if ( ( Projected( View, vecCenter, Size ) - HitPixel ).manhattanLength() <= 0.001 )
                        Stack.insert( Handle );
                }
            }
        }

        const bool bControl = GestureActive( "drag.toggle", Modifiers );
        // Peter: The scale origin can project onto edge midpoints even when the box selected only vertices.
        const bool bDragSelection = !bControl && !bSingle && pHit && !std::ranges::includes( Stack, m_VerticesSelected ) &&
                                    ( m_VerticesSelected.contains( pHit->first ) || Stack.size() > 1 );

        if ( !bCamera && m_VertexScale && !m_VertexScale->Handles.empty() )
        {
            const auto vecOrigin = m_VertexScale->vecOrigin;

            if ( const auto Center = View.HandleScreenPosition( vecOrigin, Size ) )
            {
                const auto dblDistance = QLineF( *Center, Pixel ).length();
                const auto dblHandleDistance = std::sqrt( dblBest );
                const bool bProjectedGroup = bDragSelection && dblDistance <= dblHandleDistance + 0.001 &&
                                             std::ranges::none_of( Handles, [&]( const auto &Entry )
                                                                   {
                                                                       const auto Separation = Entry.second - vecOrigin;

                                                                       return Dot( Separation, Separation ) <= 1e-10 && Stack.contains( Entry.first );
                                                                   } );

                if ( dblDistance <= VERTEX_SCALE_ORIGIN_RADIUS + 2 &&
                     ( !pHit || bProjectedGroup || std::abs( dblDistance - VERTEX_SCALE_ORIGIN_RADIUS ) < dblHandleDistance ) )
                {
                    if ( HasDraft() )
                        RestoreSelectionOverlay();

                    m_VertexDrag = VertexDrag_t{ View.PointOnHandlePlane( Pixel, Size, vecOrigin ), vecOrigin, {}, true };

                    emit changed( false );

                    return true;
                }
            }
        }

        if ( !pHit )
            return false;

        m_VertexAnchor = pHit->first;
        m_VertexContextFace.reset();

        if ( HasDraft() )
            RestoreSelectionOverlay();

        const bool bAlreadySelected = m_VerticesSelected.contains( pHit->first );
        auto SelectionValue = m_VerticesSelected;

        if ( bControl && bAlreadySelected )
            SelectionValue.erase( pHit->first );
        else
        {
            if ( !SelectionValue.empty() && SelectionValue.begin()->IsEdge() != pHit->first.IsEdge() )
                SelectionValue = { pHit->first };
            else if ( bControl )
                SelectionValue.insert( pHit->first );
            else if ( !bAlreadySelected )
                SelectionValue = std::move( Stack );

            m_VertexDrag = VertexDrag_t{ View.PointOnHandlePlane( Pixel, Size, pHit->second ), pHit->second, {} };
            m_VertexDrag->ClickPixel = Pixel;

            // Peter: Keep a selected group or a projected stack intact until the pointer distinguishes a click from a drag.
            if ( !bControl )
                m_VertexDrag->IsolateOnClick = pHit->first;
        }

        SelectVertexHandles( std::move( SelectionValue ) );

        emit changed();

        return true;
    }

    std::optional<Vec3> BrushEditing::ConstructionTarget( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers ) const
    {
        if ( const auto Target = SnapTarget( View, Size, Pixel, Modifiers ) )
            return Target;

        if ( const auto Center = SnapTarget( View, Size, Pixel, Modifiers, nullptr, nullptr, false, true ) )
            return Center;

        return SnapTarget( View, Size, Pixel, Modifiers, nullptr, nullptr, true );
    }

    std::optional<Vec3> BrushEditing::SnapTarget( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers,
                                                  const Plane_t *pPlane, const Bounds_t *pSearch, bool bEdges, bool bCenters ) const
    {
        const bool bEnabled = bCenters ? m_ConstructionSettings.bMidpoints || m_ConstructionSettings.bFaces
                              : bEdges ? View.Preferences.bSnapToEdge
                                       : View.Preferences.bSnapToVertex;

        if ( !bEnabled || GestureActive( "drag.snap", Modifiers ) )
            return {};

        const bool bCamera = View.ProjectionValue == Projection::Camera;
        const bool bBounds = ActiveGizmo() == GizmoHandle::Bounds;
        const bool bPlaneSnap = bCamera && pPlane && ( bBounds || m_Tool == ViewTool::Clip || UsesCameraFootprint() );
        const auto vecForward = World( View.CameraForward() );
        std::map<ObjectID_t, std::set<std::size_t>> Moving;

        if ( m_VertexDrag && !m_VertexDrag->bScaleOrigin )
            Moving = SelectedVertexIndices( m_VerticesSelected );

        constexpr double PLANE_TOLERANCE = 1e-5;
        double dblBest = SNAP_RADIUS * SNAP_RADIUS;
        std::optional<Vec3> Target;

        double dblBestCrossing = std::numeric_limits<double>::infinity();
        const bool bGridEdge = bEdges && View.bSnapEnabled && m_Tool == ViewTool::Block;
        const double dblStep = m_ConstructionSettings.bSurfaceGrid ? m_ConstructionSettings.dblSurfaceStep : View.nGridSize;
        const auto fnConsider = [&]( Vec3 vecPoint, double dblEdgeDistance = -1 )
        {
            const auto Screen = View.HandleScreenPosition( vecPoint, Size );

            if ( !Screen || ( bPlaneSnap && !QRectF( QPointF{}, Size ).contains( *Screen ) ) )
                return;

            const auto Offset = *Screen - Pixel;
            const double dblCrossing = QPointF::dotProduct( Offset, Offset );
            const double dblDistance = dblEdgeDistance >= 0 ? dblEdgeDistance : dblCrossing;

            if ( !std::isfinite( dblDistance ) || dblDistance > dblBest )
                return;

            // Peter: Brushes are visited in ID order. Keep the first match when screen distance and depth tie.
            if ( dblDistance == dblBest )
            {
                if ( !Target && !bPlaneSnap )
                    return;

                if ( Target && ( dblCrossing > dblBestCrossing || ( dblCrossing == dblBestCrossing &&
                                                                    ( !bCamera || Dot( vecPoint - *Target, vecForward ) >= 0 ) ) ) )
                    return;
            }

            if ( View.FilledCamera() )
            {
                const auto Obstruction = View.PickFace( m_Document, *Screen, Size, bBounds || m_VertexDrag.has_value() );

                if ( Obstruction && Dot( vecPoint - Obstruction->vecPoint, vecForward ) > 1e-4 )
                    return;
            }

            dblBest = dblDistance;
            dblBestCrossing = dblCrossing;
            Target = vecPoint;
        };

        for ( const auto &[ID, Brush] : m_Document.Brushes() )
        {
            if ( ( bBounds || ( m_Model && m_Model->bDragging ) || ( m_VertexDrag && ( bEdges || bCenters ) ) ) && m_Selection.contains( ID ) )
                continue;

            if ( pSearch && !Overlap( *pSearch, Brush.Bounds() ) )
                continue;

            if ( !bCamera && !View.GridRect( View.GridBounds( Brush.Bounds() ), Size ).adjusted( -SNAP_RADIUS, -SNAP_RADIUS, SNAP_RADIUS, SNAP_RADIUS ).contains( Pixel ) )
                continue;

            if ( !VisibleViewportBrush( View, ID, Brush ) )
                continue;

            const auto &Vertices = Brush.Vertices();

            if ( !bEdges && !bCenters )
            {
                const auto Skip = Moving.find( ID );

                for ( std::size_t i = 0; i < Vertices.size(); ++i )
                {
                    if ( Skip != Moving.end() && Skip->second.contains( i ) )
                        continue;

                    if ( pPlane && std::abs( Dot( Vertices[i], pPlane->vecNormal ) - pPlane->dblDistance ) > PLANE_TOLERANCE )
                        continue;

                    if ( pSearch && !Overlap( *pSearch, { Vertices[i], Vertices[i] } ) )
                        continue;

                    fnConsider( Vertices[i] );
                }

                continue;
            }

            for ( const auto &Face : Brush.Faces() )
            {
                const auto &Loop = Face.Winding;

                if ( bCenters && m_ConstructionSettings.bFaces )
                {
                    Vec3 vecCenter{};

                    for ( auto i : Loop )
                        vecCenter = vecCenter + Vertices[i];

                    vecCenter = vecCenter * ( 1.0 / Loop.size() );

                    if ( !pPlane || std::abs( Dot( vecCenter, pPlane->vecNormal ) - pPlane->dblDistance ) <= PLANE_TOLERANCE )
                        fnConsider( vecCenter );
                }

                if ( bCenters && !m_ConstructionSettings.bMidpoints )
                    continue;

                for ( std::size_t i = 0; i < Loop.size(); ++i )
                {
                    const auto iStart = Loop[i];
                    const auto iEnd = Loop[( i + 1 ) % Loop.size()];

                    // Peter: The adjacent winding traverses the same edge in reverse.
                    if ( iStart >= iEnd )
                        continue;

                    const auto vecA = Vertices[iStart];
                    const auto vecB = Vertices[iEnd];
                    if ( bCenters )
                    {
                        const auto vecMiddle = ( vecA + vecB ) * 0.5;

                        if ( !pPlane || std::abs( Dot( vecMiddle, pPlane->vecNormal ) - pPlane->dblDistance ) <= PLANE_TOLERANCE )
                            fnConsider( vecMiddle );

                        continue;
                    }

                    if ( !pPlane )
                    {
                        if ( const auto Point = View.NearestEdgePoint( vecA, vecB, Pixel, Size ) )
                            fnConsider( *Point );

                        continue;
                    }

                    const double dblA = Dot( vecA, pPlane->vecNormal ) - pPlane->dblDistance;
                    const double dblB = Dot( vecB, pPlane->vecNormal ) - pPlane->dblDistance;

                    if ( std::abs( dblA ) <= PLANE_TOLERANCE && std::abs( dblB ) <= PLANE_TOLERANCE )
                    {
                        const auto Point = View.NearestEdgePoint( vecA, vecB, Pixel, Size );

                        if ( !Point )
                            continue;

                        if ( !bGridEdge )
                        {
                            fnConsider( *Point );

                            continue;
                        }

                        const auto Screen = View.HandleScreenPosition( *Point, Size );

                        if ( !Screen )
                            continue;

                        const auto Offset = *Screen - Pixel;
                        const double dblDistance = QPointF::dotProduct( Offset, Offset );

                        if ( dblDistance > dblBest )
                            continue;

                        // Peter: Measure proximity to the finite edge, then compare the crossings bracketing that point.
                        const auto vecSpan = vecB - vecA;

                        for ( auto pAxis : { &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ } )
                        {
                            if ( std::abs( vecSpan.*pAxis ) <= PLANE_TOLERANCE )
                                continue;

                            const double dblIndex = ( *Point ).*pAxis / dblStep;

                            for ( double dblLine : { std::floor( dblIndex ), std::ceil( dblIndex ) } )
                            {
                                const double dblT = ( dblLine * dblStep - vecA.*pAxis ) / ( vecSpan.*pAxis );

                                if ( dblT >= -1e-10 && dblT <= 1 + 1e-10 )
                                    fnConsider( vecA + vecSpan * std::clamp( dblT, 0.0, 1.0 ), dblDistance );
                            }
                        }
                    }
                    else if ( ( dblA <= 0 && dblB >= 0 ) || ( dblA >= 0 && dblB <= 0 ) )
                    {
                        // Peter: A touching endpoint must not turn a short off-grid edge into a grid crossing.
                        if ( bGridEdge && ( std::abs( dblA ) <= PLANE_TOLERANCE || std::abs( dblB ) <= PLANE_TOLERANCE ) )
                            continue;

                        const auto vecCrossing = vecA + ( vecB - vecA ) * ( dblA / ( dblA - dblB ) );

                        if ( !bGridEdge )
                        {
                            fnConsider( vecCrossing );

                            continue;
                        }

                        for ( auto pAxis : { &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ } )
                        {
                            if ( std::abs( vecA.*pAxis - vecB.*pAxis ) > PLANE_TOLERANCE &&
                                 std::abs( View.SnapCoordinate( vecCrossing.*pAxis ) - vecCrossing.*pAxis ) <= PLANE_TOLERANCE )
                            {
                                fnConsider( vecCrossing );

                                break;
                            }
                        }
                    }
                }
            }
        }

        return Target;
    }

    void BrushEditing::GeometryMove( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers )
    {
        if ( m_ClipDrag )
        {
            if ( m_ClipDrag->pCamera )
            {
                MoveCameraClip( View, Size, Pixel, Modifiers );

                return;
            }

            const auto &[Handle, vecPressWorld, Initial, bMoveAll, pCamera, Press, bAdjustDepth, Before] = *m_ClipDrag;
            const auto vecAnchor = Handle == ClipHandle::Third ? *Initial.Third : Handle == ClipHandle::Second ? Initial.vecSecond
                                                                                                               : Initial.vecFirst;
            const auto vecMotion = World( View.WorldAt( Pixel, Size ) ) - vecPressWorld;
            m_ClipDraft = Initial;

            if ( vecMotion == Vec3{} )
            {
                emit changed();
                return;
            }

            const auto Target = SnapTarget( View, Size, Pixel, Modifiers );
            const auto vecDelta = Target ? View.PlanarTranslation( *Target - vecAnchor, vecAnchor, false ) : View.PlanarTranslation( vecMotion, vecAnchor, !GestureActive( "drag.snap", Modifiers ) );

            if ( Handle == ClipHandle::First || bMoveAll )
                m_ClipDraft->vecFirst = Initial.vecFirst + vecDelta;

            if ( Handle == ClipHandle::Second || bMoveAll )
                m_ClipDraft->vecSecond = Initial.vecSecond + vecDelta;

            if ( Initial.Third && ( Handle == ClipHandle::Third || bMoveAll ) )
                m_ClipDraft->Third = *Initial.Third + vecDelta;

            m_ClipDraft->bHasSecond = m_ClipDraft->vecFirst != m_ClipDraft->vecSecond;
        }
        else if ( m_VertexDrag )
        {
            if ( View.ProjectionValue == Projection::Camera && !InsideViewport( Pixel, Size ) )
                return;

            const bool bDragging = ( Pixel - m_VertexDrag->ClickPixel ).manhattanLength() >= 3;

            if ( bDragging )
                m_VertexDrag->IsolateOnClick.reset();
            else if ( m_VertexDrag->IsolateOnClick )
                return;

            const auto vecAnchor = m_VertexDrag->vecAnchor;
            auto vecDelta = View.PointOnHandlePlane( Pixel, Size, vecAnchor ) - m_VertexDrag->vecStart;
            m_VertexDrag->vecRawDelta = vecDelta;

            const bool bCamera = View.ProjectionValue == Projection::Camera && m_bWorldBuilding;
            const auto Target = !bDragging ? std::nullopt : bCamera ? ConstructionTarget( View, Size, Pixel, Modifiers )
                                                                    : SnapTarget( View, Size, Pixel, Modifiers );

            if ( Target )
                vecDelta = View.ProjectionValue == Projection::Camera ? *Target - vecAnchor : View.PlanarTranslation( *Target - vecAnchor, vecAnchor, false );
            else if ( View.OrthoWorkplane )
                vecDelta = View.PlanarTranslation( vecDelta, vecAnchor, !GestureActive( "drag.snap", Modifiers ) );
            else if ( !GestureActive( "drag.snap", Modifiers ) )
            {
                for ( auto pAxis : { &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ } )
                {
                    if ( std::abs( vecDelta.*pAxis ) < 1e-5 )
                        vecDelta.*pAxis = 0;
                    else
                        vecDelta.*pAxis = View.SnapCoordinate( vecAnchor.*pAxis + vecDelta.*pAxis ) - vecAnchor.*pAxis;
                }
            }

            if ( m_VertexDrag->bScaleOrigin )
            {
                if ( m_VertexScale->vecOrigin == vecAnchor + vecDelta )
                    return;

                m_VertexScale->vecOrigin = vecAnchor + vecDelta;
                m_VertexScale->bOriginMoved = true;
                ApplyVertexScale();

                return;
            }
            else
            {
                if ( m_vecVertexDelta == vecDelta )
                    return;

                m_vecVertexDelta = vecDelta;
            }
        }

        emit changed();
    }

    void BrushEditing::ReanchorVertexDrag( const ViewState_t &View, QSize Size, QPointF Pixel )
    {
        if ( m_VertexDrag )
            m_VertexDrag->vecStart = View.PointOnHandlePlane( Pixel, Size, m_VertexDrag->vecAnchor ) - m_VertexDrag->vecRawDelta;
    }

    void BrushEditing::GeometryRelease( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers )
    {
        if ( m_VertexDrag && View.ProjectionValue == Projection::Camera )
        {
            if ( !InsideViewport( Pixel, Size ) )
                m_VertexDrag->IsolateOnClick.reset();

            // Peter: Use the displayed vertex displacement, including the last valid position at a convexity limit.
            if ( Pixel == m_VertexDrag->ClickPixel )
                m_vecVertexDelta = {};
        }
        else
        {
            GeometryMove( View, Size, Pixel, Modifiers );
        }

        if ( m_ClipDrag )
        {
            m_ClipDrag.reset();
        }
        else if ( m_VertexDrag )
        {
            const auto Isolate = m_VertexDrag->IsolateOnClick;
            m_VertexDrag.reset();
            const auto vecDelta = std::exchange( m_vecVertexDelta, Vec3{} );

            if ( Isolate )
            {
                SelectVertexHandles( { *Isolate } );

                emit changed();

                return;
            }

            if ( vecDelta != Vec3{} && EditVertices( BrushTransform_t::Translation( vecDelta ) ) )
                return;
        }

        emit changed();
    }

    bool BrushEditing::PrepareGeometryTextures( std::vector<BrushGeometryReplacement_t> &Replacements ) const
    {
        if ( m_bFaceAlignedNewTextures )
            for ( auto &Replacement : Replacements )
                for ( auto &Part : Replacement.Parts )
                    if ( !AlignNewFaceTextures( Part.Brush, Part.SourceFaces ) )
                        return false;

        return true;
    }

    bool BrushEditing::ApplyGeometry( std::vector<BrushGeometryReplacement_t> Replacements, bool bSelectAdded )
    {
        if ( !PrepareGeometryTextures( Replacements ) )
            return false;

        const auto ResultValue = ReplaceBrushGeometry( m_Document, std::move( Replacements ) );

        if ( !ResultValue )
            return false;

        if ( bSelectAdded )
            for ( const auto &Change : ResultValue->Changes )
                if ( !Change.BeforeBounds && Change.AfterBounds )
                    m_Selection.insert( Change.ID );

        FinishCommit( *ResultValue, false );

        return true;
    }

    std::optional<std::vector<BrushGeometryReplacement_t>> BrushEditing::ClipReplacements() const
    {
        if ( !m_ClipDraft )
            return {};

        const auto Plane = ClipPlane( m_ClipDraft->vecDepth, m_ClipDraft->vecFirst, m_ClipDraft->vecSecond, m_ClipDraft->Third );

        if ( !Plane )
            return {};

        bool bSplit = false;
        std::vector<BrushGeometryReplacement_t> Replacements;

        for ( const auto ID : m_Selection )
        {
            auto Parts = ClipBrush( *m_Document.FindBrush( ID ), *Plane );

            if ( !Parts )
                return {};

            bSplit |= Parts->Contact == PlaneContact::Crossing;

            auto &Changed = Replacements.emplace_back( BrushGeometryReplacement_t{ ID, {} } );

            if ( m_ClipKeep != ClipKeep::Beyond && Parts->Behind )
                Changed.Parts.push_back( std::move( *Parts->Behind ) );

            if ( m_ClipKeep != ClipKeep::Behind && Parts->Beyond )
                Changed.Parts.push_back( std::move( *Parts->Beyond ) );
        }

        if ( m_ClipDraft->CameraVersion && !bSplit )
            return {};

        return Replacements;
    }

    bool BrushEditing::ConfirmClip()
    {
        if ( m_Tool != ViewTool::Clip || m_ClipDrag )
            return false;

        if ( m_ClipDraft && m_ClipDraft->CameraVersion && ( !m_bWorldBuilding || m_ClipDraft->CameraVersion != m_Document.Version() ) )
        {
            Cancel();

            return false;
        }

        if ( NeedsThirdClipPoint() || ( m_ClipDraft && m_ClipDraft->CameraVersion &&
                                        !ClipPlane( m_ClipDraft->vecDepth, m_ClipDraft->vecFirst, m_ClipDraft->vecSecond, m_ClipDraft->Third ) ) )
            return false;

        auto Replacements = ClipReplacements();

        if ( !Replacements )
        {
            m_strGeometryIssue = tr( "A selected solid cannot be clipped into supported convex parts" );
        }
        else if ( std::ranges::all_of( *Replacements, [this]( const BrushGeometryReplacement_t &Replacement )
                                       {
                                           return Replacement.Parts.size() == 1 &&
                                                  Replacement.Parts.front().Brush == *m_Document.FindBrush( Replacement.SourceValue );
                                       } ) )
        {
            m_strGeometryIssue = tr( "The selected side leaves these solids unchanged" );
        }
        else if ( ApplyGeometry( std::move( *Replacements ), true ) )
        {
            return true;
        }
        else
        {
            m_strGeometryIssue = tr( "The clipping result could not be applied to this map" );
        }

        emit changed();

        return false;
    }

    bool BrushEditing::CarveSelection( const std::set<ObjectID_t> &Hidden )
    {
        if ( m_Selection.empty() )
            return false;

        std::vector<const CBrush *> CuttersValue;

        for ( const auto ID : m_Selection )
            if ( !Hidden.contains( ID ) )
                CuttersValue.push_back( m_Document.FindBrush( ID ) );

        std::vector<BrushGeometryReplacement_t> Replacements;
        std::size_t iFragments{};

        for ( const auto &[ID, Brush] : m_Document.Brushes() )
        {
            if ( m_Selection.contains( ID ) || Hidden.contains( ID ) || std::ranges::none_of( CuttersValue, [&]( const CBrush *pCutter )
                                                                                              {
                                                                                                  return Overlap( Brush.Bounds(), pCutter->Bounds() );
                                                                                              } ) )
                continue;

            auto Parts = CarveBrush( Brush, CuttersValue, m_strCurrentTexture, MAX_MAP_OBJECTS - iFragments );

            if ( !Parts || Parts->size() > MAX_MAP_OBJECTS - iFragments )
                return false;

            if ( Parts->size() != 1 || Parts->front().Brush != Brush )
            {
                iFragments += Parts->size();
                Replacements.push_back( { ID, std::move( *Parts ) } );
            }
        }

        return ApplyGeometry( std::move( Replacements ), false );
    }

    bool BrushEditing::HollowSelection( double dblThickness )
    {
        std::vector<BrushGeometryReplacement_t> Replacements;
        std::size_t iFragments{};

        for ( const auto ID : m_Selection )
        {
            auto Parts = HollowBrush( *m_Document.FindBrush( ID ), dblThickness, m_strCurrentTexture );

            if ( !Parts || Parts->size() > MAX_MAP_OBJECTS - iFragments )
                return false;

            iFragments += Parts->size();
            Replacements.push_back( { ID, std::move( *Parts ) } );
        }

        return ApplyGeometry( std::move( Replacements ), true );
    }

    bool BrushEditing::BuildHullParts( std::vector<BrushGeometryReplacement_t> &Replacements ) const
    {
        std::vector<const CBrush *> Brushes;

        for ( const auto ID : m_Selection )
        {
            Brushes.push_back( m_Document.FindBrush( ID ) );
            Replacements.push_back( { ID, {} } );
        }

        auto Merged = MergeBrushes( Brushes );

        if ( !Merged )
            return false;

        Replacements.front().Parts.push_back( std::move( *Merged ) );

        return true;
    }

    bool BrushEditing::MergeSelection()
    {
        std::vector<BrushGeometryReplacement_t> Replacements;

        if ( !BuildHullParts( Replacements ) )
            return false;

        const auto ResultValue = ReplaceBrushGeometry( m_Document, std::move( Replacements ) );

        if ( !ResultValue )
            return false;

        FinishCommit( *ResultValue, false );

        return true;
    }

    bool BrushEditing::SplitSelectedEdges()
    {
        if ( !CheckVertexScaleVersion() || m_Tool != ViewTool::Vertex || PointerDown() || HasDraft() || m_VerticesSelected.size() != 2 )
            return false;

        const auto First = *m_VerticesSelected.begin();
        const auto Second = *m_VerticesSelected.rbegin();

        if ( First.Brush != Second.Brush || !First.IsEdge() || !Second.IsEdge() ||
             First.iFirst == Second.iFirst || First.iFirst == Second.iSecond || First.iSecond == Second.iFirst || First.iSecond == Second.iSecond )
            return false;

        const auto &Brush = *m_Document.FindBrush( First.Brush );
        const auto bSharesFace = std::ranges::any_of( Brush.Faces(), [&]( const BrushFace_t &Face )
                                                      {
                                                          return std::ranges::all_of( std::array{ First.iFirst, First.iSecond, Second.iFirst, Second.iSecond }, [&]( std::size_t iVertex )
                                                                                      {
                                                                                          return std::ranges::find( Face.Winding, iVertex ) != Face.Winding.end();
                                                                                      } );
                                                      } );

        if ( !bSharesFace )
            return false;

        auto &Inserted = m_VerticesInserted[First.Brush];

        if ( Brush.Vertices().size() + Inserted.size() + 2 > 512 )
            return false;

        std::set<VertexHandle_t> Handles;

        for ( const auto &EdgeValue : { First, Second } )
        {
            const auto vecCenter = ( Brush.Vertices()[EdgeValue.iFirst] + Brush.Vertices()[EdgeValue.iSecond] ) * 0.5;
            const auto Existing = std::ranges::find( Inserted, vecCenter, &MappedVertex_t::vecPosition );
            const auto iIndex = Brush.Vertices().size() + std::size_t( Existing - Inserted.begin() );

            if ( Existing == Inserted.end() )
                Inserted.push_back( { vecCenter, {} } );

            Handles.insert( { EdgeValue.Brush, iIndex, iIndex } );
        }

        m_VertexMode = VertexMode::Vertices;
        SelectVertexHandles( std::move( Handles ) );

        emit changed();

        return true;
    }

    void BrushEditing::ClearVertexSelection()
    {
        if ( m_Tool != ViewTool::Vertex )
            return;

        SelectVertexHandles( {} );
        m_VertexContextFace.reset();

        emit changed();
    }

    void BrushEditing::SetVertexContext( const ViewState_t &View, QSize Size, QPointF Pixel )
    {
        m_VertexContextFace.reset();

        if ( View.ProjectionValue == Projection::Camera )
        {
            if ( const auto HitValue = View.PickFace( m_Document, Pixel, Size ); HitValue && m_Selection.contains( HitValue->ID.Brush ) )
                m_VertexContextFace = HitValue->ID;
        }
    }

    bool BrushEditing::WeldSelectedVertices()
    {
        if ( !CheckVertexScaleVersion() || m_VerticesSelected.size() < 2 )
            return false;

        Vec3 vecCenter;
        std::size_t nCount{};

        for ( const auto &[ID, IndicesValue] : SelectedVertexIndices( m_VerticesSelected ) )
        {
            const auto Points = MappedPoints( ID );

            for ( const auto iIndex : IndicesValue )
            {
                if ( iIndex >= Points.size() )
                    return false;

                vecCenter = vecCenter + Points[iIndex].vecPosition;
                ++nCount;
            }
        }

        return nCount > 1 && EditVertices( BrushTransform_t{ {}, {}, {}, vecCenter * ( 1.0 / nCount ) } );
    }

    bool BrushEditing::SnapByVertex( int iGrid )
    {
        if ( !CheckVertexScaleVersion() || m_VerticesSelected.empty() || iGrid < 1 )
            return false;

        const auto Anchor = m_VertexAnchor.value_or( *m_VerticesSelected.begin() );
        const auto Points = MappedPoints( Anchor.Brush );

        if ( Anchor.iSecond >= Points.size() )
            return false;

        const auto vecFrom = ( Points[Anchor.iFirst].vecPosition + Points[Anchor.iSecond].vecPosition ) * 0.5;
        const auto fnSnap = [iGrid]( double dblV )
        {
            return std::round( dblV / iGrid ) * iGrid;
        };

        const auto vecDelta = Vec3{ fnSnap( vecFrom.dblX ), fnSnap( vecFrom.dblY ), fnSnap( vecFrom.dblZ ) } - vecFrom;

        return vecDelta == Vec3{} || EditVertices( BrushTransform_t::Translation( vecDelta ) );
    }

    bool BrushEditing::SplitSelectedFace()
    {
        if ( SplitSelectedEdges() )
            return true;

        if ( m_Tool != ViewTool::Vertex || m_VerticesSelected.size() != 2 || PointerDown() || HasDraft() || m_VertexScale )
            return false;

        const auto A = *m_VerticesSelected.begin();
        const auto B = *m_VerticesSelected.rbegin();
        const auto *pBrush = m_Document.FindBrush( A.Brush );

        if ( A.Brush != B.Brush || A.IsEdge() || B.IsEdge() || !pBrush )
            return false;

        for ( const auto &Face : pBrush->Faces() )
        {
            const auto First = std::ranges::find( Face.Winding, A.iFirst );
            const auto Last = std::ranges::find( Face.Winding, B.iFirst );

            if ( First == Face.Winding.end() || Last == Face.Winding.end() )
                continue;

            const auto iApart = std::size_t( std::abs( First - Last ) );

            if ( iApart < 2 || iApart + 1 == Face.Winding.size() )
                continue;

            const auto [Low, High] = std::minmax( First, Last );
            auto Faces = pBrush->Faces();
            const auto iIndex = std::size_t( &Face - pBrush->Faces().data() );
            Faces[iIndex].Winding.assign( Low, std::next( High ) );
            auto &Other = Faces.emplace_back( Face ).Winding;
            Other.assign( High, Face.Winding.end() );
            Other.insert( Other.end(), Face.Winding.begin(), std::next( Low ) );

            if ( auto Mesh = CBrush::FromStoredHull( pBrush->Vertices(), Faces ) )
            {
                std::vector<std::optional<std::size_t>> Sources;

                for ( std::size_t iLoopIndex = 0; iLoopIndex < pBrush->Faces().size(); ++iLoopIndex )
                    Sources.push_back( iLoopIndex );

                Sources.push_back( iIndex );

                return ApplyGeometry( { { A.Brush, { { std::move( *Mesh ), std::move( Sources ) } } } }, false );
            }
        }

        return false;
    }

    bool BrushEditing::TriangulateFace()
    {
        if ( m_Tool != ViewTool::Vertex || m_Selection.empty() || PointerDown() || HasDraft() || m_VertexScale )
            return false;

        const auto Marked = SelectedVertexIndices( m_VerticesSelected );
        std::vector<BrushGeometryReplacement_t> Replacements;

        for ( const auto ID : m_Selection )
        {
            if ( m_VertexContextFace && m_VertexContextFace->Brush != ID )
                continue;

            const auto Marks = Marked.find( ID );

            if ( !m_VertexContextFace && !Marked.empty() && Marks == Marked.end() )
                continue;

            const auto &Brush = *m_Document.FindBrush( ID );
            std::vector<BrushFace_t> Faces;
            std::vector<std::optional<std::size_t>> Sources;

            for ( std::size_t iLoopIndex = 0; iLoopIndex < Brush.Faces().size(); ++iLoopIndex )
            {
                const auto &Face = Brush.Faces()[iLoopIndex];
                auto Winding = Face.Winding;
                bool bSelected = !m_VertexContextFace || m_VertexContextFace->iFace == iLoopIndex;

                if ( bSelected && !m_VertexContextFace && Marks != Marked.end() )
                {
                    const auto &Chosen = Marks->second;
                    const auto iIncluded = std::ranges::count_if( Winding, [&]( auto Corner )
                                                                  {
                                                                      return Chosen.contains( Corner );
                                                                  } );

                    bSelected = iIncluded >= int( std::min<std::size_t>( 3, Chosen.size() ) );

                    if ( bSelected )
                        std::rotate( Winding.begin(), std::ranges::find_if( Winding, [&]( auto Corner )
                                                                            {
                                                                                return Chosen.contains( Corner );
                                                                            } ),
                                     Winding.end() );
                }

                if ( !bSelected || Winding.size() <= 3 )
                {
                    Faces.push_back( Face );
                    Sources.push_back( iLoopIndex );

                    continue;
                }

                for ( std::size_t iInnerIndex = 2; iInnerIndex < Winding.size(); ++iInnerIndex )
                {
                    Faces.push_back( { Face.Plane, Face.Texture, { Winding[0], Winding[iInnerIndex - 1], Winding[iInnerIndex] } } );
                    Sources.push_back( iLoopIndex );
                }
            }

            if ( Faces.size() == Brush.Faces().size() )
                continue;

            auto Mesh = CBrush::FromStoredHull( Brush.Vertices(), Faces );

            if ( !Mesh )
                return false;

            Replacements.push_back( { ID, { { std::move( *Mesh ), std::move( Sources ) } } } );
        }

        return !Replacements.empty() && ApplyGeometry( std::move( Replacements ), false );
    }

    std::map<ObjectID_t, std::set<std::size_t>> BrushEditing::SelectedVertexIndices( const std::set<VertexHandle_t> &Handles ) const
    {
        std::map<ObjectID_t, std::set<std::size_t>> Selected;

        for ( const auto &Handle : Handles )
        {
            Selected[Handle.Brush].insert( Handle.iFirst );
            Selected[Handle.Brush].insert( Handle.iSecond );
        }

        return Selected;
    }

    std::optional<std::vector<BrushGeometryReplacement_t>> BrushEditing::VertexReplacements( const BrushTransform_t &Transform,
                                                                                             bool *pMerges, const VertexScale_t *pScale ) const
    {
        std::vector<BrushGeometryReplacement_t> ResultValue;

        for ( const auto &[ID, IndicesValue] : SelectedVertexIndices( pScale ? pScale->Handles : m_VerticesSelected ) )
        {
            auto Points = MappedPoints( ID, pScale );

            if ( *IndicesValue.rbegin() >= Points.size() )
                return {};

            for ( const auto iIndex : IndicesValue )
            {
                const auto vecMoved = Transform.Apply( Points[iIndex].vecPosition );
                Points[iIndex].vecPosition = vecMoved;

                for ( std::size_t iLoopIndex = 0; iLoopIndex < Points.size(); ++iLoopIndex )
                {
                    if ( IndicesValue.contains( iLoopIndex ) )
                        continue;

                    const auto vecSeparation = Points[iLoopIndex].vecPosition - vecMoved;

                    if ( Dot( vecSeparation, vecSeparation ) <= 1e-12 )
                    {
                        Points[iIndex].vecPosition = Points[iLoopIndex].vecPosition;

                        if ( pMerges )
                            *pMerges = true;

                        break;
                    }
                }
            }

            const auto &Brush = pScale ? pScale->Baseline.Sources.at( ID ).Brush : *m_Document.FindBrush( ID );
            auto Edited = ReshapeBrush( Brush, Points, m_bVertexUVLock );

            if ( !Edited )
                return {};

            ResultValue.push_back( { ID, { std::move( *Edited ) } } );
        }

        return ResultValue;
    }

    std::set<BrushEditing::VertexHandle_t> BrushEditing::RemappedVertexSelection(
        const std::vector<BrushGeometryReplacement_t> &Replacements, const BrushTransform_t &Transform, const VertexScale_t *pScale ) const
    {
        std::set<VertexHandle_t> RetainedSelection;

        for ( const auto &Replacement : Replacements )
        {
            const auto ID = Replacement.SourceValue;
            const auto Points = MappedPoints( ID, pScale );
            const auto &Brush = Replacement.Parts.front().Brush;
            const auto fnRemap = [&]( std::size_t iIndex )
            {
                const auto vecPosition = Transform.Apply( Points[iIndex].vecPosition );

                return std::ranges::find_if( Brush.Vertices(), [&]( Vec3 vecVertex )
                                             {
                                                 const auto vecDistance = vecVertex - vecPosition;

                                                 return Dot( vecDistance, vecDistance ) <= 1e-10;
                                             } );
            };

            const auto &Handles = pScale ? pScale->Handles : m_VerticesSelected;

            for ( auto It = Handles.lower_bound( { ID, 0, 0 } ); It != Handles.end() && It->Brush == ID; ++It )
            {
                const auto &Old = *It;
                const auto First = fnRemap( Old.iFirst );
                const auto Second = fnRemap( Old.iSecond );

                if ( First != Brush.Vertices().end() && Second != Brush.Vertices().end() )
                {
                    const auto iA = std::size_t( First - Brush.Vertices().begin() );
                    const auto iB = std::size_t( Second - Brush.Vertices().begin() );
                    if ( Old.IsEdge() == ( iA != iB ) )
                        RetainedSelection.insert( { ID, std::min( iA, iB ), std::max( iA, iB ) } );
                }
            }
        }

        return RetainedSelection;
    }

    bool BrushEditing::EditVertices( const BrushTransform_t &Transform )
    {
        if ( m_Tool != ViewTool::Vertex || PointerDown() || HasDraft() || m_VerticesSelected.empty() || Transform == BrushTransform_t{} )
            return false;

        bool bMerges = false;
        auto Replacements = VertexReplacements( Transform, &bMerges );

        if ( !Replacements || !PrepareGeometryTextures( *Replacements ) )
            return false;

        if ( bMerges )
        {
            bool bAccepted = false;
            const auto Version = m_Document.Version();
            const auto Handles = m_VerticesSelected;

            emit confirmVertexMerge( bAccepted );

            if ( !bAccepted || m_Document.Version() != Version || m_Tool != ViewTool::Vertex || m_VerticesSelected != Handles )
                return false;
        }

        const auto RetainedSelection = RemappedVertexSelection( *Replacements, Transform );
        const auto ResultValue = ReplaceBrushGeometry( m_Document, std::move( *Replacements ) );

        if ( !ResultValue )
            return false;

        if ( m_VertexScale )
        {
            for ( const auto &Change : ResultValue->Changes )
                m_VerticesInserted.erase( Change.ID );
        }
        else
        {
            m_VerticesInserted.clear();
        }

        m_strGeometryIssue.clear();
        RetainVertexHandles( RetainedSelection );

        if ( m_VertexScale )
            ResetVertexScaleTarget();

        PublishGeometryCommit( *ResultValue );

        return true;
    }

    bool BrushEditing::BeginVertexScale()
    {
        if ( !CheckVertexScaleVersion() )
            return false;

        if ( m_VertexScale )
            return true;

        if ( m_Tool != ViewTool::Vertex || PointerDown() || HasDraft() || m_VerticesSelected.empty() )
            return false;

        RetainVertexHandles( m_VerticesSelected );

        if ( m_VerticesSelected.empty() )
            return false;

        m_VertexScale.emplace( VertexScale_t{} );
        ResetVertexScaleTarget();

        emit changed();

        return true;
    }

    void BrushEditing::ResetVertexScaleTarget()
    {
        auto &Scale = *m_VertexScale;
        Scale.Handles = m_VerticesSelected;
        Scale.Inserted = m_VerticesInserted;
        Scale.vecFactors = { 1, 1, 1 };
        Scale.Baseline = { {}, {}, m_Document.Version() };
        Vec3 vecCenter{};
        std::size_t nCount{};

        for ( const auto &[ID, IndicesValue] : SelectedVertexIndices( Scale.Handles ) )
        {
            const auto Points = MappedPoints( ID );
            Scale.Baseline.Sources.emplace( ID, GeometryEditBaseline_t::Source_t{ *m_Document.FindBrush( ID ), {} } );

            for ( const auto iIndex : IndicesValue )
                vecCenter = vecCenter + Points[iIndex].vecPosition;

            nCount += IndicesValue.size();
        }

        if ( nCount && !Scale.bOriginMoved )
            Scale.vecOrigin = vecCenter * ( 1.0 / nCount );

        m_strGeometryIssue.clear();

        emit vertexScaleTargetChanged();
    }

    bool BrushEditing::CheckVertexScaleVersion()
    {
        if ( m_VertexScale && m_VertexScale->Baseline.Version != m_Document.Version() )
        {
            ReconcileDocumentVersion();

            return false;
        }

        return true;
    }

    void BrushEditing::SetVertexScale( double dblFactor, std::array<bool, 3> Locked )
    {
        if ( !CheckVertexScaleVersion() || !m_VertexScale || m_VertexScale->Handles.empty() || !std::isfinite( dblFactor ) )
            return;

        const Vec3 vecFactors{ Locked[0] ? 1 : dblFactor, Locked[1] ? 1 : dblFactor, Locked[2] ? 1 : dblFactor };

        if ( m_VertexScale->vecFactors != vecFactors )
        {
            if ( m_VertexDrag && !m_VertexDrag->bScaleOrigin )
            {
                m_VertexDrag.reset();
                m_vecVertexDelta = {};
            }

            m_VertexScale->vecFactors = vecFactors;
            ApplyVertexScale();
        }
    }

    void BrushEditing::ApplyVertexScale()
    {
        m_strGeometryIssue.clear();
        const auto vecFactors = m_VertexScale->vecFactors;
        const auto Transform = BrushTransform_t::Scaling( vecFactors, m_VertexScale->vecOrigin );
        bool bMerges = false;
        const bool bNonsingular = vecFactors.dblX != 0 && vecFactors.dblY != 0 && vecFactors.dblZ != 0;
        auto Replacements = bNonsingular ? VertexReplacements( Transform, &bMerges, &*m_VertexScale ) : std::nullopt;

        if ( !Replacements || !PrepareGeometryTextures( *Replacements ) )
        {
            m_strGeometryIssue = tr( "The scale cannot form a valid solid. Adjust the factor, locks or origin." );

            emit changed();

            return;
        }

        if ( std::ranges::all_of( *Replacements, [&]( const BrushGeometryReplacement_t &Part )
                                  {
                                      return Part.Parts.front().Brush == *m_Document.FindBrush( Part.SourceValue );
                                  } ) )
        {
            emit changed();

            return;
        }

        if ( bMerges )
        {
            bool bAccepted = false;
            const auto Version = m_Document.Version();
            const auto Handles = m_VertexScale->Handles;
            const auto vecOrigin = m_VertexScale->vecOrigin;

            emit confirmVertexMerge( bAccepted );

            if ( !CheckVertexScaleVersion() || !m_VertexScale || m_Document.Version() != Version ||
                 m_VertexScale->Handles != Handles || m_VertexScale->vecOrigin != vecOrigin || m_VertexScale->vecFactors != vecFactors )
                return;

            if ( !bAccepted )
            {
                m_strGeometryIssue = tr( "The vertex merge was declined." );

                emit changed();

                return;
            }
        }

        auto Handles = RemappedVertexSelection( *Replacements, Transform, &*m_VertexScale );
        auto &Baseline = m_VertexScale->Baseline;

        if ( !Baseline.bStarted )
            Baseline.Metadata = m_Document.Metadata();

        const auto ResultValue = ReplaceBrushGeometry( m_Document, std::move( *Replacements ), &Baseline );

        if ( !ResultValue )
        {
            m_strGeometryIssue = tr( "The scale could not be applied." );

            emit changed();

            return;
        }

        m_VerticesInserted = m_VertexScale->Inserted;

        for ( const auto &[ID, SourceValue] : m_VertexScale->Baseline.Sources )
        {
            if ( *m_Document.FindBrush( ID ) != SourceValue.Brush )
            {
                m_VerticesInserted.erase( ID );
            }
            else
            {
                const auto &OriginalHandles = m_VertexScale->Handles;

                for ( auto It = OriginalHandles.lower_bound( { ID, 0, 0 } ); It != OriginalHandles.end() && It->Brush == ID; ++It )
                    Handles.insert( *It );
            }
        }

        RetainVertexHandles( Handles );
        PublishGeometryCommit( *ResultValue );
    }

    void BrushEditing::EndVertexScale()
    {
        if ( !CheckVertexScaleVersion() )
            return;

        if ( m_VertexScale )
        {
            m_VertexScale.reset();
            m_VertexDrag.reset();
            m_vecVertexDelta = {};

            if ( m_Gesture || HasDraft() )
            {
                m_Gesture.reset();
                RestoreSelectionOverlay( m_Overlay.Handles );
            }

            m_strGeometryIssue.clear();

            emit changed();
        }
    }

    void BrushEditing::CancelPointerGesture()
    {
        if ( m_Gesture && m_Gesture->Target == OverlayKind::Block )
        {
            if ( DrawingCameraBlock() && m_BlockShape == BlockShape::Polygon )
            {
                m_PolygonNodes.clear();
                m_PolygonCursor.reset();
            }

            m_Overlay = std::move( m_Gesture->PreviousOverlay );
            m_PrimitiveProjection = m_Gesture->PreviousPrimitiveProjection;
            m_nRockSeed = m_Gesture->nPreviousRockSeed;
            m_BlockReference = m_Gesture->PreviousBlockReference;
            m_Gesture.reset();

            emit changed();
        }
        else if ( m_VertexScale && m_VertexDrag )
        {
            m_VertexDrag.reset();
            const auto vecDelta = std::exchange( m_vecVertexDelta, Vec3{} );

            emit changed( vecDelta != Vec3{} );
        }
        else if ( m_VertexScale && m_Gesture && m_Gesture->ActionValue == Action::CameraPick )
        {
            m_Gesture.reset();

            emit changed( false );
        }
        else
        {
            Cancel();
        }
    }

    bool BrushEditing::NudgeVertices( const ViewState_t &View, int iHorizontal, int iVertical )
    {
        if ( m_VertexScale )
            return false;

        const auto vecDelta = ( World( View.RightAxis() ) * iHorizontal + World( View.UpAxis() ) * iVertical ) *
                              View.SnapStep();

        return EditVertices( BrushTransform_t::Translation( vecDelta ) );
    }

    void BrushEditing::RebuildGeometryOverlay( bool bGeometryOverlayChanged )
    {
        if ( !bGeometryOverlayChanged )
            return;

        m_strGeometryDetail.clear();
        auto pPrevious = std::move( m_pGeometryOverlay );
        const bool bPrimitive = m_Tool == ViewTool::Block && m_BlockShape != BlockShape::Block && m_BlockShape != BlockShape::Prefab &&
                                m_Overlay.KindValue == OverlayKind::Block && m_Overlay.Bounds;
        const bool bClipping = m_Tool == ViewTool::Clip && m_ClipDraft;
        const bool bEditingVertices = m_Tool == ViewTool::Vertex && !m_Selection.empty();
        const auto PivotPoint = m_Tool == ViewTool::Selection && m_bPivotEditing ? Pivot() : std::nullopt;

        if ( !m_Model && !bPrimitive && !DrawingPolygon() && !bClipping && !bEditingVertices && !PivotPoint && !m_ExtrudeFace )
            return;

        auto pOverlay = std::make_shared<GeometryOverlay_t>();

        if ( m_Model )
        {
            pOverlay->bModelPreview = true;
            DrawModel( *pOverlay );

            for ( const auto &Bounds : m_Model->Points )
                if ( const auto Brush = CBrush::FromBox( Bounds.vecMins, Bounds.vecMaxs ) )
                    AddOutline( *pOverlay, *Brush, OUTLINE );

            for ( const auto &Replacement : m_Model->Parts )
                for ( const auto &Part : Replacement.Parts )
                    AddOutline( *pOverlay, Part.Brush, OUTLINE );
        }

        if ( m_ExtrudeFace && m_Gesture && m_Gesture->Extrusion )
        {
            const auto &Brush = m_Gesture->Extrusion->Brush;
            AddOutline( *pOverlay, Brush, RETAINED );

            if ( m_Gesture->bExtendBrush )
                pOverlay->VertexPreviews.emplace( m_ExtrudeFace->Brush, Brush );
        }
        else if ( m_ExtrudeFace )
        {
            const auto pBrush = m_Document.FindBrush( m_ExtrudeFace->Brush );

            if ( !pBrush || m_ExtrudeFace->iFace >= pBrush->Faces().size() )
                return;

            const auto &Winding = pBrush->Faces()[m_ExtrudeFace->iFace].Winding;
            const auto &Vertices = pBrush->Vertices();

            for ( std::size_t i = 0; i < Winding.size(); ++i )
                pOverlay->Lines.push_back( { Vertices[Winding[i]], Vertices[Winding[( i + 1 ) % Winding.size()]], CLIP_ENDPOINT } );
        }

        if ( PivotPoint )
        {
            pOverlay->Handles.push_back( { *PivotPoint, CLIP_ENDPOINT } );

            for ( auto pAxis : { &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ } )
            {
                Vec3 vecArm{};
                vecArm.*pAxis = 8;
                pOverlay->Lines.push_back( { *PivotPoint - vecArm, *PivotPoint + vecArm, CLIP_ENDPOINT } );
            }
        }

        if ( DrawingPolygon() )
        {
            const auto fnWorld = [this]( Vec3 vecPoint )
            {
                return m_Overlay.DraftFrame ? m_Overlay.DraftFrame->Apply( vecPoint ) : vecPoint;
            };

            for ( std::size_t i = 0; i < m_PolygonNodes.size(); ++i )
            {
                const auto vecPoint = fnWorld( m_PolygonNodes[i] );
                pOverlay->Handles.push_back( { vecPoint, i ? CLIP_ENDPOINT : RETAINED } );

                if ( i )
                    pOverlay->Lines.push_back( { fnWorld( m_PolygonNodes[i - 1] ), vecPoint, OUTLINE } );
            }

            if ( m_PolygonCursor )
                pOverlay->Lines.push_back( { fnWorld( m_PolygonNodes.back() ), fnWorld( *m_PolygonCursor ), CLIP_ENDPOINT } );
        }

        if ( bPrimitive )
        {
            PrimitiveEdges Surface;
            PolygonFit Fit = PolygonFit::Outline;

            if ( const auto Brushes = PrimitiveBrushes( &Surface, &Fit ) )
            {
                if ( Fit == PolygonFit::ConvexHull )
                    m_strGeometryDetail = tr( "Polygon - using the convex hull of the outer corners." );
                else if ( Fit == PolygonFit::Box )
                    m_strGeometryDetail = tr( "Polygon - the outline could not form a solid. Using a block fitted to its bounds." );

                if ( Surface.empty() )
                {
                    for ( const auto &Brush : *Brushes )
                        AddOutline( *pOverlay, Brush, OUTLINE );
                }
                else
                {
                    for ( const auto &EdgeValue : Surface )
                        pOverlay->Lines.push_back( { EdgeValue[0], EdgeValue[1], OUTLINE } );
                }
            }
            else
            {
                if ( m_BlockShape == BlockShape::Polygon )
                    m_strGeometryDetail = tr( "Polygon - cannot build a solid at this size. Resize it or press %1 to edit the corners." ).arg( ShortcutLabel( "block.undoCorner" ) );
                else if ( m_BlockShape == BlockShape::Rock )
                    m_strGeometryDetail = tr( "Increase the rock dimensions or reduce the face count." );
                else
                    m_strGeometryDetail = m_BlockShape == BlockShape::Sphere && m_SphereDetail == SphereDetail::FaceCount
                                              ? tr( "Increase the sphere dimensions or reduce the face count to fit whole Hammer units." )
                                              : tr( "The draft cannot form a solid with these dimensions and settings" );
            }
        }

        if ( bClipping )
        {
            pOverlay->bClipping = true;
            const auto &[vecDepth, vecFirst, vecSecond, Third, CameraVersion, Frame, bThreePoint, bHasSecond] = *m_ClipDraft;
            const auto fnColor = [&]( ClipHandle Handle )
            {
                return m_ClipDrag && m_ClipDrag->Handle == Handle ? RETAINED : CLIP_ENDPOINT;
            };

            pOverlay->Handles.push_back( { vecFirst, fnColor( ClipHandle::First ) } );

            if ( bHasSecond || !CameraVersion )
            {
                pOverlay->Handles.push_back( { vecSecond, fnColor( ClipHandle::Second ) } );
                pOverlay->Lines.push_back( { vecFirst, vecSecond, OUTLINE } );
            }

            if ( Third )
            {
                pOverlay->Handles.push_back( { *Third, fnColor( ClipHandle::Third ) } );
                pOverlay->Lines.push_back( { vecFirst, *Third, OUTLINE } );
                pOverlay->Lines.push_back( { vecSecond, *Third, OUTLINE } );
            }

            const auto Plane = NeedsThirdClipPoint() ? std::nullopt : ClipPlane( vecDepth, vecFirst, vecSecond, Third );

            if ( Plane )
            {
                auto ID = m_Selection.begin();
                int iCoincident{};
                int iTouching{};
                int iCrossings{};
                int iFirstWhole{};
                int iSecondWhole{};

                for ( std::size_t iLoopIndex = 0; ID != m_Selection.end() && iLoopIndex < PREVIEW_BRUSH_LIMIT; ++iLoopIndex, ++ID )
                {
                    const auto Parts = ClipBrush( *m_Document.FindBrush( *ID ), *Plane );

                    if ( !Parts )
                        continue;

                    if ( Parts->Contact == PlaneContact::Crossing )
                    {
                        ++iCrossings;
                    }
                    else
                    {
                        ++( Parts->Behind ? iFirstWhole : iSecondWhole );
                        iCoincident += Parts->Contact == PlaneContact::CoincidentFace;
                        iTouching += Parts->Contact == PlaneContact::Touching;
                    }

                    const auto fnShow = [&]( const std::optional<BrushFragment_t> &Part, bool bKept, Vec3 vecSide )
                    {
                        if ( !Part )
                            return;

                        AddOutline( *pOverlay, Part->Brush, bKept ? RETAINED : DISCARDED );

                        if ( !m_bClipDimensions || !bKept )
                            return;

                        const auto Bounds = Part->Brush.Bounds();
                        pOverlay->ClipBounds.push_back( { Bounds, vecSide } );

                        if ( iLoopIndex < 4 )
                        {
                            const auto vecExtents = Bounds.vecMaxs - Bounds.vecMins;
                            m_strGeometryDetail += QStringLiteral( "   %1 × %2 × %3" ).arg( vecExtents.dblX, 0, 'g', 6 ).arg( vecExtents.dblY, 0, 'g', 6 ).arg( vecExtents.dblZ, 0, 'g', 6 );
                        }
                    };

                    // Peter: Opposite triangular halves can have identical bounds. Label each away from the cut.
                    const auto vecNormal = Parts->Contact == PlaneContact::Crossing ? Plane->vecNormal : Vec3{};
                    fnShow( Parts->Behind, m_ClipKeep != ClipKeep::Beyond, vecNormal * -1 );
                    fnShow( Parts->Beyond, m_ClipKeep != ClipKeep::Behind, vecNormal );
                }

                if ( iCoincident )
                    m_strGeometryDetail += iCoincident == 1 ? tr( "   Line coincides with a face" ) : tr( "   Coincident faces %1" ).arg( iCoincident );

                if ( iTouching )
                    m_strGeometryDetail += iTouching == 1 ? tr( "   Line touches an edge or corner" ) : tr( "   Edge or corner contacts %1" ).arg( iTouching );

                if ( iCrossings && ( iFirstWhole || iSecondWhole ) )
                    m_strGeometryDetail += tr( "   Solids split %1" ).arg( iCrossings );

                if ( iFirstWhole )
                    m_strGeometryDetail += ( m_ClipKeep == ClipKeep::Beyond ? tr( "   %1 on first side discarded" ) : tr( "   %1 on first side kept whole" ) ).arg( iFirstWhole );

                if ( iSecondWhole )
                    m_strGeometryDetail += ( m_ClipKeep == ClipKeep::Behind ? tr( "   %1 on second side discarded" ) : tr( "   %1 on second side kept whole" ) ).arg( iSecondWhole );

                if ( m_Selection.size() > PREVIEW_BRUSH_LIMIT )
                    m_strGeometryDetail += tr( "   Preview shows the first %1 solids" ).arg( PREVIEW_BRUSH_LIMIT );
            }
        }

        if ( bEditingVertices )
        {
            if ( m_VertexScale && !m_VertexScale->Handles.empty() )
            {
                pOverlay->VertexScaleOrigin = m_VertexScale->vecOrigin;

                for ( const auto &[ID, SourceValue] : m_VertexScale->Baseline.Sources )
                    if ( const auto *pBrush = m_Document.FindBrush( ID ); pBrush && SourceValue.Brush != *pBrush )
                        AddOutline( *pOverlay, SourceValue.Brush, OUTLINE );
            }

            const auto Transform = BrushTransform_t::Translation( m_vecVertexDelta );
            const bool bChanged = Transform != BrushTransform_t{};
            auto Replacements = bChanged ? VertexReplacements( Transform ) : std::nullopt;

            if ( Replacements && !PrepareGeometryTextures( *Replacements ) )
                Replacements.reset();

            if ( bChanged && !Replacements )
            {
                if ( m_VertexDrag && m_VertexDrag->vecLastValid != Vec3{} && pPrevious && !pPrevious->VertexPreviews.empty() )
                {
                    m_vecVertexDelta = m_VertexDrag->vecLastValid;
                    m_pGeometryOverlay = std::move( pPrevious );
                    m_strGeometryDetail = tr( "   Vertex limit reached. Release to keep the preview or press %1 to cancel." ).arg( ShortcutLabel( "viewport.cancel" ) );

                    return;
                }

                m_strGeometryDetail = tr( "   The drag cannot form a valid solid" );
            }
            else if ( m_VertexDrag )
            {
                m_VertexDrag->vecLastValid = m_vecVertexDelta;
            }

            std::set<VertexHandle_t> Remapped;

            if ( Replacements )
            {
                Remapped = RemappedVertexSelection( *Replacements, Transform );

                for ( auto &Replacement : *Replacements )
                {
                    auto &Brush = Replacement.Parts.front().Brush;
                    AddOutline( *pOverlay, Brush, RETAINED );
                    pOverlay->VertexPreviews.emplace( Replacement.SourceValue, std::move( Brush ) );
                }
            }

            std::vector<GeometryHandle_t> SelectedHandles;
            SelectedHandles.reserve( m_VerticesSelected.size() );
            const auto Handles = VertexHandles( Replacements ? &pOverlay->VertexPreviews : nullptr );
            const auto &SelectionValue = Replacements ? Remapped : m_VerticesSelected;
            pOverlay->Handles.reserve( Handles.size() );

            for ( const auto &[Handle, vecCenter] : Handles )
            {
                const bool bEdge = Handle.IsEdge();

                if ( SelectionValue.contains( Handle ) )
                    SelectedHandles.push_back( { Replacements ? vecCenter : Transform.Apply( vecCenter ), SELECTED_HANDLE, bEdge } );
                else
                    pOverlay->Handles.push_back( { vecCenter, bEdge ? EDGE_HANDLE : VERTEX_HANDLE, bEdge } );
            }

            if ( m_VertexMode == VertexMode::Both )
                std::ranges::partition( pOverlay->Handles, &GeometryHandle_t::bEdge );

            pOverlay->Handles.insert( pOverlay->Handles.end(), SelectedHandles.begin(), SelectedHandles.end() );
        }

        if ( !pOverlay->Lines.empty() || !pOverlay->Handles.empty() )
            m_pGeometryOverlay = std::move( pOverlay );
    }
}
