#include "brush_editing.h"
#include "keyboard_shortcuts.h"
#include "core/brush_partition.h"
#include "terrain_edit.h"
#include "entity_editing.h"

#include <algorithm>
#include <cmath>

namespace pble
{
    namespace
    {
        constexpr std::array AXES{ &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ };

        const std::array<Vec3, 26> &HandleSides()
        {
            static const auto Sides = []
            {
                std::array<Vec3, 26> Values;
                std::size_t i = 0;

                for ( double X : { -1., 0., 1. } )
                    for ( double Y : { -1., 0., 1. } )
                        for ( double Z : { -1., 0., 1. } )
                            if ( X || Y || Z )
                                Values[i++] = { X, Y, Z };

                return Values;
            }();

            return Sides;
        }

        Vec3 ResizeHandle( const ModelDraft_t &Draft, Vec3 Sides )
        {
            const auto &Bounds = *Draft.Bounds;
            auto Point = ( Bounds.vecMins + Bounds.vecMaxs ) * 0.5;

            for ( auto pAxis : AXES )
            {
                if ( Sides.*pAxis < 0 )
                    Point.*pAxis = Bounds.vecMins.*pAxis;
                else if ( Sides.*pAxis > 0 )
                    Point.*pAxis = Bounds.vecMaxs.*pAxis;
            }

            return Draft.Frame.Basis.Apply( Point );
        }

        Vec3 FaceCenter( const CBrush &Brush, std::size_t iFace )
        {
            const auto &Loop = Brush.Faces()[iFace].Winding;
            Vec3 vecSum{};

            for ( auto i : Loop )
                vecSum = vecSum + Brush.Vertices()[i];

            return vecSum * ( 1.0 / Loop.size() );
        }

        Vec3 AxisDirection( const ModelDraft_t &Draft )
        {
            const auto &Basis = Draft.Frame.Basis;

            switch ( Draft.Parameters.iAxis )
            {
            case 1:
                return Basis.vecXAxis;
            case 2:
                return Basis.vecYAxis;
            default:
                return Basis.vecZAxis;
            }
        }

        bool ValidParts( const std::vector<BrushGeometryReplacement_t> &Batch, double dblLimit )
        {
            std::size_t nEdges = 0;
            std::size_t nParts = 0;

            for ( const auto &Replacement : Batch )
            {
                for ( const auto &Part : Replacement.Parts )
                {
                    const auto &Brush = Part.Brush;
                    nEdges += Brush.Vertices().size() + Brush.Faces().size() - 2;

                    if ( ++nParts > 4096 || nEdges > 250000 || !ConstructionPointValid( Brush.Bounds().vecMins, dblLimit ) ||
                         !ConstructionPointValid( Brush.Bounds().vecMaxs, dblLimit ) || Brush.Volume() <= 1e-7 )
                        return false;
                }
            }

            return nParts > 0;
        }
    }

    void BrushEditing::BeginModel( ModelMode Mode, std::set<FaceID_t> Faces )
    {
        if ( !m_bWorldBuilding || PointerDown() || HasDraft() || m_Model || m_ClipDraft || m_VertexScale )
            return;

        auto &Draft = m_Model.emplace();
        Draft.Version = m_Document.Version();
        Draft.Faces = std::move( Faces );
        auto &Params = Draft.Parameters;
        Params.Mode = Mode;

        if ( Mode != ModelMode::Face )
            Params.iAxis = Mode == ModelMode::Move || Mode == ModelMode::Resize || Mode == ModelMode::Scale ? 0 : 3;

        if ( Mode == ModelMode::Scale )
            Params.vecAmount = { 1, 1, 1 };

        if ( Mode == ModelMode::Grid )
            Params.vecAmount = { 128, 128, 128 };

        if ( Mode == ModelMode::Radial || Mode == ModelMode::Fill )
            Params.Face.dblDistance = 0;

        if ( Mode == ModelMode::Chamfer )
            Params.Face.dblDistance = 4;

        Params.Face.vecPivot = Pivot().value_or( Vec3{} );

        if ( !Draft.Faces.empty() )
        {
            const auto ID = *Draft.Faces.begin();
            const auto *pBrush = m_Document.FindBrush( ID.Brush );

            if ( pBrush && ID.iFace < pBrush->Faces().size() )
                Params.Face.vecPivot = FaceCenter( *pBrush, ID.iFace );
        }

        PreviewModel( Params );

        if ( Mode == ModelMode::Resize && m_Model && m_Model->Bounds )
        {
            Params.vecAmount = m_Model->Bounds->vecMaxs - m_Model->Bounds->vecMins;
            PreviewModel( Params );
        }
    }

    void BrushEditing::CancelModel()
    {
        if ( !m_Model )
            return;

        m_Model.reset();

        emit changed();
    }

    void BrushEditing::PreviewModel( ModelingParameters_t Parameters )
    {
        if ( !m_Model )
            return;

        auto &Draft = *m_Model;
        if ( Parameters.Space != Draft.Parameters.Space )
            Draft.vecSides = {};

        Draft.Parameters = Parameters;
        Draft.Transform.reset();
        Draft.Parts.clear();
        Draft.Points.clear();
        Draft.strIssue.clear();

        if ( !Parameters.bValid || !BuildModelParts( Draft ) || ( !Draft.Parts.empty() && !ValidParts( Draft.Parts, m_dblWorldLimit ) ) || !Draft.HasPreview() )
        {
            Draft.Parts.clear();
            Draft.Points.clear();
            Draft.Transform.reset();

            if ( !Parameters.bValid )
                Draft.strIssue = tr( "Complete the numeric fields." );
            else if ( Draft.strIssue.isEmpty() && Parameters.Mode == ModelMode::Resize && Draft.Bounds && Parameters.vecAmount == Draft.Bounds->vecMaxs - Draft.Bounds->vecMins )
                Draft.strIssue = tr( "Drag a grip or enter new dimensions." );
            else if ( Draft.strIssue.isEmpty() )
                Draft.strIssue = tr( "Invalid dimensions, folded surfaces, overlapping parts or world limits." );
        }

        emit changed();
    }

    bool BrushEditing::BuildModelParts( ModelDraft_t &Draft )
    {
        auto &Params = Draft.Parameters;
        Draft.Frame = {};

        if ( Params.Space == TransformSpace::Workplane )
            Draft.Frame = m_Workplane.value_or( SurfaceWorkplane_t{} );
        else if ( Params.Space == TransformSpace::Selection && ( !Draft.Faces.empty() || !m_Selection.empty() ) )
        {
            const auto Face = Draft.Faces.empty() ? FaceID_t{ *m_Selection.begin(), 0 } : *Draft.Faces.begin();
            const auto ID = Face.Brush;
            const auto *pBrush = m_Document.FindBrush( ID );

            if ( !pBrush )
                return false;

            auto Frame = SurfaceWorkplane_t::FromFace( m_Document, { Face, pBrush->Vertices().front() } );

            if ( !Frame )
                return false;

            Draft.Frame = *Frame;
        }

        Draft.Frame.Basis.vecOffset = {};

        if ( Params.Mode != ModelMode::Face )
            return BuildSelectionParts( Draft );

        if ( Draft.Faces.empty() )
        {
            Draft.strIssue = tr( "Pick a face in the camera. %1-click adds or removes faces." ).arg( ShortcutLabel( "drag.model" ) );

            return false;
        }

        Params.Face.bTextureLock = m_bTextureLock;
        Params.Face.Axis = Params.iAxis ? std::optional{ AxisDirection( Draft ) } : std::nullopt;

        if ( Params.Face.Operation == FaceOperation::Rotate && !Params.iAxis )
        {
            const auto Frame = SurfaceWorkplane_t::FromFace( m_Document, { *Draft.Faces.begin(), Params.Face.vecPivot } );

            if ( !Frame )
                return false;

            Params.Face.Axis = Frame->Basis.vecXAxis;
        }

        std::map<ObjectID_t, std::vector<std::size_t>> Selected;

        for ( auto Face : Draft.Faces )
        {
            if ( m_HiddenBrushes.contains( Face.Brush ) || IsTerrainBrush( m_Document, Face.Brush ) )
                return false;

            Selected[Face.Brush].push_back( Face.iFace );
        }

        for ( const auto &[ID, Faces] : Selected )
        {
            const auto *pSource = m_Document.FindBrush( ID );

            if ( !pSource )
                return false;

            auto Parts = ConstructFaces( *pSource, Faces, Params.Face );

            if ( !Parts )
                return false;

            for ( const auto &Previous : Draft.Parts )
                for ( const auto &A : Previous.Parts )
                    for ( const auto &B : *Parts )
                        if ( !partition::Separated( A.Brush, B.Brush ) )
                            return false;

            Draft.Parts.push_back( { ID, std::move( *Parts ) } );
        }

        return true;
    }

    bool BrushEditing::BuildSelectionParts( ModelDraft_t &Draft )
    {
        auto &Params = Draft.Parameters;
        const auto Mode = Params.Mode;
        const auto &Basis = Draft.Frame.Basis;
        const auto vecPivot = Params.Face.vecPivot;
        const auto vecAmount = Params.vecAmount;
        Draft.Bounds.reset();

        const bool bTransform = Mode == ModelMode::Move || Mode == ModelMode::Scale || Mode == ModelMode::Resize || Mode == ModelMode::Rotate;

        if ( !HasObjectSelection() || m_PointSelection.size() + m_Selection.size() > 4096 || ( !bTransform && !m_PointSelection.empty() ) )
        {
            Draft.strIssue = tr( "Select compatible objects before starting this operation." );

            return false;
        }

        for ( auto ID : m_Selection )
            if ( !m_Document.FindBrush( ID ) || m_HiddenBrushes.contains( ID ) || IsTerrainBrush( m_Document, ID ) )
                return false;

        ViewState_t Local;
        Local.ProjectionValue = Projection::Top;
        Local.OrthoWorkplane = Basis;
        const auto Inverse = Local.WorldToGrid();
        Draft.Bounds = SelectedBrushBounds( true, &Inverse );

        for ( auto ID : m_PointSelection )
        {
            const auto *pEntity = m_Document.FindEntity( ID );

            if ( !pEntity || !pEntity->IsPoint() )
                return false;

            const auto Box = Local.GridBounds( PointBounds( *pEntity ) );

            if ( !Draft.Bounds )
                Draft.Bounds = Box;

            for ( auto pAxis : AXES )
            {
                Draft.Bounds->vecMins.*pAxis = std::min( Draft.Bounds->vecMins.*pAxis, Box.vecMins.*pAxis );
                Draft.Bounds->vecMaxs.*pAxis = std::max( Draft.Bounds->vecMaxs.*pAxis, Box.vecMaxs.*pAxis );
            }
        }

        if ( !Draft.Bounds )
            return false;

        const auto vecSpan = Draft.Bounds->vecMaxs - Draft.Bounds->vecMins;

        if ( Mode == ModelMode::Hull )
        {
            for ( auto ID : m_Selection )
                if ( m_Document.OwnerOf( ID ) != m_Document.OwnerOf( *m_Selection.begin() ) )
                    return false;

            return BuildHullParts( Draft.Parts );
        }

        if ( Mode == ModelMode::Chamfer || Mode == ModelMode::Fill )
            return BuildEdgeParts( Draft );

        const bool bScale = Mode == ModelMode::Scale || Mode == ModelMode::Resize;
        std::vector<BrushTransform_t> Copies;

        if ( bScale )
        {
            auto Factors = vecAmount;

            for ( auto pAxis : AXES )
            {
                if ( Mode == ModelMode::Resize )
                    Factors.*pAxis /= vecSpan.*pAxis;

                if ( Factors.*pAxis <= 0 || !std::isfinite( Factors.*pAxis ) )
                    return false;
            }

            Draft.Transform = Inverse.Then( BrushTransform_t::Scaling( Factors ) ).Then( Basis ).Around( vecPivot );

            if ( Mode == ModelMode::Resize && Draft.vecSides != Vec3{} )
            {
                const auto Opposite = ResizeHandle( Draft, Draft.vecSides * -1 );
                Draft.Transform->vecOffset = Draft.Transform->vecOffset + ( vecPivot - Draft.Transform->Apply( Opposite ) );
            }
        }
        else if ( Mode == ModelMode::Rotate )
            Draft.Transform = RotationAboutAxis( AxisDirection( Draft ), Params.Face.dblAngle, vecPivot );
        else if ( Mode == ModelMode::Move )
            Draft.Transform = BrushTransform_t::Translation( Basis.Apply( vecAmount ) );
        else
        {
            const auto &Counts = Params.Counts;
            const bool bGrid = Mode == ModelMode::Grid;
            const int nx = Counts[0], ny = bGrid ? Counts[1] : 1, nz = bGrid ? Counts[2] : 1;

            if ( nx < 1 || ny < 1 || nz < 1 || nx > 512 || ny > 512 || nz > 512 || nx * ny * nz < 2 ||
                 nx * ny * nz > 512 || nx * ny * nz * m_Selection.size() > 4096 )
                return false;

            for ( int z = 0; z < nz; ++z )
            {
                for ( int y = 0; y < ny; ++y )
                {
                    for ( int x = 0; x < nx; ++x )
                    {
                        if ( !x && !y && !z )
                            continue;

                        if ( Mode == ModelMode::Radial )
                        {
                            const auto Axis = AxisDirection( Draft );
                            const double dblAngle = Params.Face.dblAngle * x;

                            if ( Params.Face.dblDistance == 0 && std::abs( std::remainder( dblAngle, 360 ) ) < 1e-8 )
                            {
                                Draft.strIssue = tr( "A radial copy coincides with the original. Reduce the count or change the turn or rise." );

                                return false;
                            }

                            auto Turn = RotationAboutAxis( Axis, dblAngle, vecPivot );

                            if ( !Turn )
                                return false;

                            const auto Center = Basis.Apply( ( Draft.Bounds->vecMins + Draft.Bounds->vecMaxs ) * 0.5 );

                            if ( !Params.bRotateCopies )
                                Turn = BrushTransform_t::Translation( Turn->Apply( Center ) - Center );

                            Turn->vecOffset = Turn->vecOffset + Axis * ( Params.Face.dblDistance * x );
                            Copies.push_back( *Turn );
                        }
                        else
                        {
                            const Vec3 vecDelta = bGrid ? Vec3{ x * vecAmount.dblX, y * vecAmount.dblY, z * vecAmount.dblZ } : vecAmount * x;
                            Copies.push_back( BrushTransform_t::Translation( Basis.Apply( vecDelta ) ) );
                        }

                        if ( Copies.back() == BrushTransform_t{} )
                            return false;
                    }
                }
            }
        }

        if ( Copies.empty() && ( !Draft.Transform || *Draft.Transform == BrushTransform_t{} ) )
            return false;

        for ( auto ID : m_PointSelection )
        {
            const auto *pEntity = m_Document.FindEntity( ID );
            const auto Origin = EntityOrigin( *pEntity );

            if ( !Origin || !Draft.Transform )
                return false;

            const auto Destination = Draft.Transform->Apply( *Origin );

            if ( !ConstructionPointValid( Destination, m_dblWorldLimit ) )
                return false;

            auto Box = PointBounds( *pEntity );
            Box.vecMins = Box.vecMins + ( Destination - *Origin );
            Box.vecMaxs = Box.vecMaxs + ( Destination - *Origin );
            Draft.Points.push_back( Box );
        }

        std::size_t nVertices = 0;

        for ( auto ID : m_Selection )
        {
            const auto &Source = *m_Document.FindBrush( ID );
            nVertices += Source.Vertices().size() * ( Copies.size() + 1 );

            if ( nVertices > 120000 )
                return false;

            BrushGeometryReplacement_t Batch{ ID, {} };

            if ( Draft.Transform )
            {
                auto Brush = Source.Transformed( *Draft.Transform, bScale ? m_bScaleTextureLock : m_bTextureLock, bScale && m_bScaleTextureLock );

                if ( !Brush )
                    return false;

                Batch.Parts.push_back( OriginalFragment( *Brush ) );
            }
            else
            {
                Batch.Parts.push_back( OriginalFragment( Source ) );

                for ( const auto &Transform : Copies )
                {
                    auto Brush = Source.Transformed( Transform, m_bTextureLock );

                    if ( !Brush )
                        return false;

                    Batch.Parts.push_back( OriginalFragment( *Brush ) );
                }
            }

            Draft.Parts.push_back( std::move( Batch ) );
        }

        return true;
    }

    bool BrushEditing::BuildEdgeParts( ModelDraft_t &Draft )
    {
        const bool bFill = Draft.Parameters.Mode == ModelMode::Fill;
        const auto dblDistance = Draft.Parameters.Face.dblDistance;
        const auto Axis = AxisDirection( Draft );

        if ( m_VerticesSelected.empty() || m_VerticesSelected.size() > 128 || ( !bFill && dblDistance <= 0 ) )
        {
            Draft.strIssue = tr( "Use the Vertex tool to select edges or corners first." );

            return false;
        }

        std::vector<Vec3> Points;
        const auto SourceID = m_VerticesSelected.begin()->Brush;
        std::map<ObjectID_t, BrushFragment_t> Trimmed;

        for ( auto Handle : m_VerticesSelected )
        {
            const auto *pSource = m_Document.FindBrush( Handle.Brush );

            if ( !pSource || !m_Selection.contains( Handle.Brush ) || Handle.iFirst >= pSource->Vertices().size() || Handle.iSecond >= pSource->Vertices().size() )
                return false;

            const auto P = pSource->Vertices()[Handle.iFirst];

            if ( bFill )
            {
                if ( m_Document.OwnerOf( SourceID ) != m_Document.OwnerOf( Handle.Brush ) )
                    return false;

                for ( auto Q : { P, pSource->Vertices()[Handle.iSecond] } )
                {
                    Points.push_back( Q );

                    if ( dblDistance != 0 )
                        Points.push_back( Q + Axis * dblDistance );
                }

                continue;
            }

            Vec3 vecSum{};
            int nIncident = 0;

            for ( const auto &Face : pSource->Faces() )
            {
                const auto &Loop = Face.Winding;

                if ( std::find( Loop.begin(), Loop.end(), Handle.iFirst ) != Loop.end() && std::find( Loop.begin(), Loop.end(), Handle.iSecond ) != Loop.end() )
                {
                    vecSum = vecSum + Face.Plane.vecNormal;
                    ++nIncident;
                }
            }

            auto Plane = Plane_t{ vecSum, Dot( vecSum, P ) }.Unit();

            if ( !Plane || nIncident < 2 )
                return false;

            Plane->dblDistance -= dblDistance;
            auto &Current = Trimmed.try_emplace( Handle.Brush, OriginalFragment( *pSource ) ).first->second;
            auto Split = partition::SplitFragment( Current, *Plane, m_strCurrentTexture );

            if ( !Split || !Split->Behind || !Split->Beyond )
                return false;

            Current = std::move( *Split->Behind );
        }

        if ( bFill )
        {
            auto Brush = ConvexBrushFromPoints( Points, m_strCurrentTexture );

            if ( !Brush )
                return false;

            for ( auto ID : m_Selection )
                if ( !partition::Separated( *m_Document.FindBrush( ID ), *Brush ) )
                    return false;

            const auto nFaces = Brush->Faces().size();
            Draft.Parts.push_back( { SourceID, { OriginalFragment( *m_Document.FindBrush( SourceID ) ), { std::move( *Brush ), std::vector<std::optional<std::size_t>>( nFaces ) } } } );
        }

        for ( auto &[ID, Fragment] : Trimmed )
            Draft.Parts.push_back( { ID, { std::move( Fragment ) } } );

        return true;
    }

    void BrushEditing::PickModelPivot()
    {
        if ( !m_Model )
            return;

        m_Model->bPickPivot = true;
        m_Model->strIssue = tr( "Click a point on the desired pivot plane." );

        emit changed();
    }

    void BrushEditing::ModelPress( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers )
    {
        if ( !m_Model )
            return;

        auto &Draft = *m_Model;
        auto &Params = Draft.Parameters;
        if ( Draft.bPickPivot && Params.bValid )
        {
            auto Target = ConstructionTarget( View, Size, Pixel, Modifiers );

            if ( !Target )
            {
                std::optional<FaceID_t> Face;
                const auto Frame = BlockFrame( View, Size, Pixel, Modifiers, Face );

                if ( const auto Hit = View.BlockPlaneHit( Pixel, Size, Frame ) )
                {
                    const auto P = ViewState_t::WorldToGrid( Frame ).Apply( *Hit );
                    Target = Frame.Apply( { ConstructionCoordinate( P.dblX, View, Modifiers ), ConstructionCoordinate( P.dblY, View, Modifiers ), 0 } );
                }
            }

            if ( !Target )
                return;

            Draft.vecSides = {};
            Draft.bPickPivot = false;
            Params.Face.vecPivot = *Target;
            PreviewModel( Params );

            return;
        }

        const auto Hit = View.PickFace( m_Document, Pixel, Size );

        if ( Params.Mode != ModelMode::Face )
        {
            if ( !Draft.Bounds || !Params.bValid || Params.Mode == ModelMode::Hull || Draft.bPickPivot )
                return;

            Draft.vecSides = {};
            Draft.vecStart = Hit ? Hit->vecPoint : Params.Face.vecPivot;
            Draft.vecHandle = AxisDirection( Draft );

            if ( Params.Mode == ModelMode::Resize )
            {
                double dblBest = 100;
                const auto Center = Draft.Frame.Basis.Apply( ( Draft.Bounds->vecMins + Draft.Bounds->vecMaxs ) * 0.5 );

                for ( auto Sides : HandleSides() )
                {
                    const auto Original = ResizeHandle( Draft, Sides );
                    const auto P = Draft.Transform ? Draft.Transform->Apply( Original ) : Original;
                    const auto Screen = View.HandleScreenPosition( P, Size );

                    if ( !Screen )
                        continue;

                    const auto Delta = *Screen - Pixel;
                    const double dblDistance = QPointF::dotProduct( Delta, Delta );

                    if ( dblDistance >= dblBest )
                        continue;

                    dblBest = dblDistance;
                    Draft.vecStart = P;
                    Draft.vecSides = Sides;
                    const auto Opposite = Center * 2 - Original;
                    Params.Face.vecPivot = Draft.Transform ? Draft.Transform->Apply( Opposite ) : Opposite;
                }

                if ( Draft.vecSides == Vec3{} )
                    return;
            }

            Draft.bDragging = true;
            Draft.bRebase = false;
            Draft.Press = Pixel;
            Draft.Initial = Params;

            // Peter: The dialog suggests a distance and angle. Only the first drag starts from the original selection.
            if ( !Draft.bHasDragged )
            {
                if ( Params.Mode == ModelMode::Move )
                    Draft.Initial.vecAmount = {};
                else if ( Params.Mode == ModelMode::Rotate )
                    Draft.Initial.Face.dblAngle = 0;
            }

            return;
        }

        if ( !Hit || Hit->BrushPose || !Params.bValid )
            return;

        if ( GestureActive( "drag.model", Modifiers ) )
        {
            if ( !Draft.Faces.erase( Hit->ID ) )
                Draft.Faces.insert( Hit->ID );

            PreviewModel( Params );

            return;
        }

        if ( !Draft.Faces.contains( Hit->ID ) )
        {
            Draft.Faces = { Hit->ID };

            if ( Params.Face.Operation != FaceOperation::Rotate )
                Params.Face.vecPivot = Hit->vecPoint;
        }

        Draft.vecStart = Hit->vecPoint;
        Draft.vecHandle = m_Document.FindBrush( Hit->ID.Brush )->Faces()[Hit->ID.iFace].Plane.vecNormal;
        Draft.Press = Pixel;
        Draft.bDragging = true;
        Draft.bRebase = false;
        Draft.Initial = Params;
        Draft.Initial.Face.dblDistance = 0;
        Draft.Initial.Face.dblAngle = 0;

        PreviewModel( Params );
    }

    void BrushEditing::ModelMove( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers )
    {
        if ( !m_Model || !m_Model->bDragging || !InsideViewport( Pixel, Size ) )
            return;

        auto &Draft = *m_Model;

        if ( Draft.bRebase )
        {
            Draft.Press = Pixel;
            Draft.Initial = Draft.Parameters;
            Draft.bRebase = false;

            return;
        }

        const auto Delta = Pixel - Draft.Press;

        if ( Delta.manhattanLength() < 2 )
        {
            if ( Draft.bMoved )
            {
                Draft.bMoved = false;
                PreviewModel( Draft.Initial );
            }

            return;
        }

        auto Params = Draft.Initial;
        const bool bBypass = GestureActive( "drag.snap", Modifiers );
        auto Axis = Params.iAxis ? AxisDirection( Draft ) : Draft.vecHandle;
        const auto fnDistance = [&]() -> std::optional<double>
        {
            const auto Screen = View.HandleScreenPosition( Draft.vecStart, Size );

            if ( !Screen )
                return {};

            const double dblDistance = QPointF::dotProduct( Delta, View.BlockHeightPerPixel( *Screen, Size, Draft.vecStart, Axis, true ) );

            if ( !std::isfinite( dblDistance ) )
                return {};

            return dblDistance;
        };

        std::optional<Vec3> Target;

        const auto Mode = Params.Mode;
        const auto &Basis = Draft.Frame.Basis;

        if ( Mode == ModelMode::Move || Mode == ModelMode::Resize || Mode == ModelMode::Linear || Mode == ModelMode::Grid )
        {
            auto Delta3D = View.PointOnHandlePlane( Pixel, Size, Draft.vecStart ) - View.PointOnHandlePlane( Draft.Press, Size, Draft.vecStart );
            const auto Sides = Draft.vecSides;
            const bool bSingle = Mode == ModelMode::Resize && Dot( Sides, Sides ) == 1;

            if ( bSingle || ( Mode == ModelMode::Move && Params.iAxis ) )
            {
                if ( bSingle )
                    Axis = Basis.Apply( Sides );

                auto Distance = fnDistance();

                if ( !Distance )
                    return;

                Delta3D = Axis * *Distance;
            }

            if ( !bBypass )
                Target = ConstructionTarget( View, Size, Pixel, Modifiers );

            auto Local = Draft.Frame.Local( Target ? *Target - Draft.vecStart : Delta3D );

            if ( Mode == ModelMode::Move && Params.iAxis )
            {
                const auto Direction = Draft.Frame.Local( Axis );
                Local = Direction * Dot( Direction, Local );
            }

            for ( auto pAxis : AXES )
            {
                if ( Mode == ModelMode::Resize )
                {
                    if ( !( Sides.*pAxis ) )
                        continue;

                    Local.*pAxis *= Sides.*pAxis;
                }

                if ( Mode == ModelMode::Move && Params.iAxis && pAxis != AXES[Params.iAxis - 1] )
                    continue;

                double dblStart = Draft.Initial.vecAmount.*pAxis;

                if ( Target && Mode != ModelMode::Resize )
                    dblStart = 0;

                const double dblSize = dblStart + Local.*pAxis;
                Params.vecAmount.*pAxis = bBypass || Target || !View.bSnapEnabled ? dblSize : View.SnapCoordinate( dblSize );
            }
        }
        else if ( Mode == ModelMode::Scale )
        {
            const double dblFactor = 1 + ( Delta.x() - Delta.y() ) * 0.01;

            if ( Params.iAxis )
                Params.vecAmount.*AXES[Params.iAxis - 1] *= dblFactor;
            else
                Params.vecAmount = Params.vecAmount * dblFactor;
        }
        else if ( Mode == ModelMode::Rotate || Mode == ModelMode::Radial || Params.Face.Operation == FaceOperation::Rotate )
        {
            const double dblAngle = Params.Face.dblAngle + Delta.x() * 0.5;
            Params.Face.dblAngle = bBypass ? dblAngle : std::round( dblAngle / 15 ) * 15;
        }
        else
        {
            const auto Distance = fnDistance();

            if ( !Distance )
                return;

            if ( !bBypass )
                Target = ConstructionTarget( View, Size, Pixel, Modifiers );

            Params.Face.dblDistance += *Distance;

            if ( Target )
                Params.Face.dblDistance = Dot( *Target - Draft.vecStart, Axis );
            else if ( !bBypass && View.bSnapEnabled )
                Params.Face.dblDistance = View.SnapCoordinate( Params.Face.dblDistance );
        }

        Draft.bMoved = true;
        Draft.bHasDragged = true;
        PreviewModel( Params );
    }

    void BrushEditing::EndModelDrag()
    {
        if ( m_Model )
        {
            m_Model->bDragging = false;
            m_Model->bMoved = false;
        }
    }

    void BrushEditing::DrawModel( GeometryOverlay_t &Overlay ) const
    {
        const auto &Draft = *m_Model;
        const Vec3 vecColor = !Draft.HasPreview() ? Vec3{ 1, 0.18, 0.05 } : Vec3{ 1, 0.76, 0 };
        const auto vecPivot = Draft.Parameters.Face.vecPivot;

        for ( auto vecAxis : { Draft.Frame.Basis.vecXAxis, Draft.Frame.Basis.vecYAxis, Draft.Frame.Basis.vecZAxis } )
            Overlay.Lines.push_back( { vecPivot - vecAxis * 6, vecPivot + vecAxis * 6, vecColor } );

        if ( Draft.Parameters.Mode == ModelMode::Resize && Draft.Bounds )
        {
            for ( auto Sides : HandleSides() )
            {
                auto Q = ResizeHandle( Draft, Sides );

                if ( Draft.Transform )
                    Q = Draft.Transform->Apply( Q );

                const auto colorGrip = Sides == Draft.vecSides ? Vec3{ 0.2, 1, 0.6 } : Vec3{ 1, 0.93, 0.55 };
                Overlay.Handles.push_back( { Q, colorGrip } );
            }
        }

        for ( auto ID : Draft.Faces )
        {
            const auto *pBrush = m_Document.FindBrush( ID.Brush );

            if ( !pBrush || ID.iFace >= pBrush->Faces().size() )
                continue;

            const auto &Face = pBrush->Faces()[ID.iFace];
            const auto &Loop = Face.Winding;
            const auto vecCenter = FaceCenter( *pBrush, ID.iFace );
            Overlay.Lines.push_back( { vecCenter, vecCenter + Draft.Parameters.Face.Axis.value_or( Face.Plane.vecNormal ) * 20, vecColor } );

            for ( std::size_t i = 0; i < Loop.size(); ++i )
                Overlay.Lines.push_back( { pBrush->Vertices()[Loop[i]], pBrush->Vertices()[Loop[( i + 1 ) % Loop.size()]], vecColor } );
        }
    }

    bool BrushEditing::ConfirmModel()
    {
        if ( !m_Model || !m_Model->HasPreview() || !m_Model->Parameters.bValid )
            return false;

        if ( !m_bWorldBuilding || m_Model->bPickPivot || m_Model->bDragging || m_Model->Version != m_Document.Version() )
            return false;

        if ( m_Model->Transform )
        {
            const auto Transform = *m_Model->Transform;

            const auto Mode = m_Model->Parameters.Mode;
            std::optional<HandleMode> PointHandle;

            if ( Mode == ModelMode::Rotate )
                PointHandle = HandleMode::Rotate;
            else if ( Mode == ModelMode::Scale || Mode == ModelMode::Resize )
            {
                const auto X = Dot( Transform.vecXAxis, Transform.vecXAxis );

                if ( std::abs( X - Dot( Transform.vecYAxis, Transform.vecYAxis ) ) < 1e-8 &&
                     std::abs( X - Dot( Transform.vecZAxis, Transform.vecZAxis ) ) < 1e-8 )
                    PointHandle = HandleMode::Resize;
            }

            return TransformSelection( Transform, false, true, PointHandle ).has_value();
        }

        const auto Params = m_Model->Parameters;
        const auto Faces = m_Model->Faces;
        const auto Result = ReplaceBrushGeometry( m_Document, m_Model->Parts );

        if ( !Result )
            return false;

        if ( Params.Mode == ModelMode::Face )
        {
            m_LastFaceEdit = Params;
            m_EndFaces.clear();
            m_EndVersion = Result->Version;

            for ( const auto &Batch : m_Model->Parts )
            {
                std::vector<std::size_t> SourceFaces;

                for ( const auto ID : Faces )
                    if ( ID.Brush == Batch.SourceValue )
                        SourceFaces.push_back( ID.iFace );

                const bool bSweep = Params.Face.Operation == FaceOperation::Add || Params.Face.Operation == FaceOperation::Rotate;

                for ( std::size_t i = bSweep ? 1 : 0; i < Batch.Parts.size(); ++i )
                {
                    const auto &Part = Batch.Parts[i];
                    ObjectID_t ID = Batch.SourceValue;

                    if ( i )
                    {
                        const auto It = std::find_if( Result->Changes.begin(), Result->Changes.end(), [&]( const auto &Change )
                                                      {
                                                          if ( !Change.AfterBounds || Change.BeforeBounds || *Change.AfterBounds != Part.Brush.Bounds() )
                                                              return false;

                                                          const auto *pBrush = m_Document.FindBrush( Change.ID );

                                                          return pBrush && *pBrush == Part.Brush;
                                                      } );

                        if ( It == Result->Changes.end() )
                            continue;

                        ID = It->ID;
                    }

                    for ( std::size_t j = 0; j < Part.SourceFaces.size(); ++j )
                    {
                        if ( !Part.SourceFaces[j] )
                            continue;

                        const auto iSource = *Part.SourceFaces[j];

                        if ( bSweep ? ( i <= SourceFaces.size() && iSource == SourceFaces[i - 1] ) : Faces.contains( { Batch.SourceValue, iSource } ) )
                            m_EndFaces.insert( { ID, j } );
                    }

                    if ( !bSweep )
                        break;
                }
            }
        }

        FinishCommit( *Result, false );

        return true;
    }

    bool BrushEditing::RepeatFaces( const std::set<FaceID_t> &Faces )
    {
        if ( !m_LastFaceEdit || HasDraft() || PointerDown() || m_Model )
            return false;

        const auto &Targets = Faces.empty() && m_Document.Version() == m_EndVersion ? m_EndFaces : Faces;

        if ( Targets.empty() )
            return false;

        BeginModel( ModelMode::Face, Targets );

        if ( !m_Model )
            return false;

        PreviewModel( *m_LastFaceEdit );

        if ( ConfirmModel() )
            return true;

        CancelModel();

        return false;
    }
}
