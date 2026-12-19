#include "brush_editing.h"
#include "keyboard_shortcuts.h"

#include "camera_material.h"
#include "map_organization.h"
#include "entity_editing.h"
#include "io/prefab.h"

#include <QPainter>
#include <QPainterPath>
#include <QRandomGenerator>

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <numbers>

namespace pble
{
    namespace
    {
        using Component = double Vec3::*;

        struct Axes_t
        {
            Component pRight;
            Component pUp;
            Component pDepth;
        };

        Axes_t Axes( Projection ProjectionValue )
        {
            switch ( ProjectionValue )
            {
            case Projection::Front:
                return { &Vec3::dblY, &Vec3::dblZ, &Vec3::dblX };
            case Projection::Side:
                return { &Vec3::dblX, &Vec3::dblZ, &Vec3::dblY };
            default:
                return { &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ };
            }
        }

        Vec3 PointAt( const ViewState_t &View, QSize Size, QPointF Pixel )
        {
            const auto vecWorld = View.WorldAt( Pixel, Size );

            return { vecWorld.x(), vecWorld.y(), vecWorld.z() };
        }

        Bounds_t Between( Vec3 vecA, Vec3 vecB )
        {
            return { { std::min( vecA.dblX, vecB.dblX ), std::min( vecA.dblY, vecB.dblY ), std::min( vecA.dblZ, vecB.dblZ ) },
                     { std::max( vecA.dblX, vecB.dblX ), std::max( vecA.dblY, vecB.dblY ), std::max( vecA.dblZ, vecB.dblZ ) } };
        }

        void Include( std::optional<Bounds_t> &Bounds, Vec3 vecPoint )
        {
            if ( !Bounds )
            {
                Bounds = Bounds_t{ vecPoint, vecPoint };
            }
            else
            {
                Bounds->vecMins = Between( Bounds->vecMins, vecPoint ).vecMins;
                Bounds->vecMaxs = Between( Bounds->vecMaxs, vecPoint ).vecMaxs;
            }
        }

        bool ProjectedInside( Vec3 vecP, const Bounds_t &Box, Axes_t Frame )
        {
            return vecP.*Frame.pRight >= Box.vecMins.*Frame.pRight && vecP.*Frame.pRight <= Box.vecMaxs.*Frame.pRight && vecP.*Frame.pUp >= Box.vecMins.*Frame.pUp && vecP.*Frame.pUp <= Box.vecMaxs.*Frame.pUp;
        }

        bool ProjectedOverlap( const Bounds_t &A, const Bounds_t &B, Axes_t Frame )
        {
            for ( auto pAxis : { Frame.pRight, Frame.pUp } )
                if ( A.vecMaxs.*pAxis < B.vecMins.*pAxis || A.vecMins.*pAxis > B.vecMaxs.*pAxis )
                    return false;

            return true;
        }

        bool Intersects( const CBrush &Brush, const Bounds_t &Box, Axes_t Frame )
        {
            if ( !ProjectedOverlap( Brush.Bounds(), Box, Frame ) )
                return false;

            const auto &Vertices = Brush.Vertices();

            if ( std::ranges::any_of( Vertices, [&]( Vec3 vecP )
                                      {
                                          return ProjectedInside( vecP, Box, Frame );
                                      } ) )
                return true;

            const Vec3 vecCenter = ( Box.vecMins + Box.vecMaxs ) * 0.5;
            const Vec3 vecHalf = ( Box.vecMaxs - Box.vecMins ) * 0.5;

            for ( const auto &Face : Brush.Faces() )
            {
                for ( std::size_t iLoopIndex = 0; iLoopIndex < Face.Winding.size(); ++iLoopIndex )
                {
                    const auto vecEdge = Vertices[Face.Winding[( iLoopIndex + 1 ) % Face.Winding.size()]] - Vertices[Face.Winding[iLoopIndex]];
                    const double dblX = -( vecEdge.*Frame.pUp );
                    const double dblY = vecEdge.*Frame.pRight;
                    const double dblRadius = std::abs( dblX ) * vecHalf.*Frame.pRight + std::abs( dblY ) * vecHalf.*Frame.pUp;
                    const auto fnDistance = [&]( Vec3 vecP )
                    {
                        return dblX * ( vecP.*Frame.pRight - vecCenter.*Frame.pRight ) + dblY * ( vecP.*Frame.pUp - vecCenter.*Frame.pUp );
                    };

                    if ( std::ranges::all_of( Vertices, [&]( Vec3 vecP )
                                              {
                                                  return fnDistance( vecP ) > dblRadius;
                                              } ) ||
                         std::ranges::all_of( Vertices, [&]( Vec3 vecP )
                                              {
                                                  return fnDistance( vecP ) < -dblRadius;
                                              } ) )
                        return false;
                }
            }

            return true;
        }

        double Aligned( double dblValue, const ViewState_t &View, Qt::KeyboardModifiers Modifiers )
        {
            return GestureActive( "drag.snap", Modifiers ) ? dblValue : View.SnapCoordinate( dblValue );
        }

        Qt::CursorShape ResizeDirection( double dblRight, double dblUp )
        {
            if ( dblRight == 0 )
                return Qt::SizeVerCursor;

            if ( dblUp == 0 )
                return Qt::SizeHorCursor;

            return ( dblRight > 0 ) == ( dblUp > 0 ) ? Qt::SizeBDiagCursor : Qt::SizeFDiagCursor;
        }

        QCursor MakeRotationCursor( int iRight, int iUp )
        {
            QPixmap Image( 64, 64 );
            Image.setDevicePixelRatio( 2 );
            Image.fill( Qt::transparent );

            QPainter Painter( &Image );
            Painter.setRenderHint( QPainter::Antialiasing );
            Painter.translate( 16, 16 );
            Painter.scale( iRight, iUp );

            QPainterPath Arrow;
            Arrow.moveTo( -11, -5 );
            Arrow.cubicTo( -1, -5, 6, 2, 6, 12 );
            Arrow.moveTo( -7, -9 );
            Arrow.lineTo( -11, -5 );
            Arrow.lineTo( -7, -1 );
            Arrow.moveTo( 2, 8 );
            Arrow.lineTo( 6, 12 );
            Arrow.lineTo( 10, 8 );

            for ( const auto &Pen : { QPen( Qt::white, 4.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin ),
                                      QPen( Qt::black, 2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin ) } )
            {
                Painter.setPen( Pen );
                Painter.drawPath( Arrow );
            }

            Painter.end();

            return QCursor( Image, 16, 16 );
        }

        QCursor HandleCursor( HandleMode Mode, const EditHandle_t &Handle )
        {
            if ( Mode == HandleMode::Resize )
                return QCursor( ResizeDirection( Handle.iHorizontal, Handle.iVertical ) );

            if ( Mode == HandleMode::Shear )
                return QCursor( Handle.iHorizontal ? Qt::SizeVerCursor : Qt::SizeHorCursor );

            static const std::array Cursors{ MakeRotationCursor( -1, -1 ), MakeRotationCursor( 1, -1 ),
                                             MakeRotationCursor( -1, 1 ), MakeRotationCursor( 1, 1 ) };

            return Cursors[( Handle.iVertical > 0 ? 2 : 0 ) + ( Handle.iHorizontal > 0 ? 1 : 0 )];
        }

        Vec3 &Basis( BrushTransform_t &Transform, Component pComponent )
        {
            if ( pComponent == &Vec3::dblX )
                return Transform.vecXAxis;

            return pComponent == &Vec3::dblY ? Transform.vecYAxis : Transform.vecZAxis;
        }
    }

    QCursor SelectionMoveCursor( qreal dblDevicePixelRatio )
    {
        const int iPixels = std::max( 1, qRound( 32 * dblDevicePixelRatio ) );
        static std::map<int, QCursor> Cursors;

        if ( const auto It = Cursors.find( iPixels ); It != Cursors.end() )
            return It->second;

        QPixmap Image( iPixels, iPixels );
        Image.setDevicePixelRatio( iPixels / 32.0 );
        Image.fill( Qt::transparent );
        QPainter Painter( &Image );
        const auto fnCross = [&]( int iArm, int nWidth, QColor Color )
        {
            Painter.fillRect( 16 - iArm, 16 - nWidth, 2 * iArm + 1, 2 * nWidth + 1, Color );
            Painter.fillRect( 16 - nWidth, 16 - iArm, 2 * nWidth + 1, 2 * iArm + 1, Color );
        };

        fnCross( 6, 2, Qt::black );
        fnCross( 5, 1, Qt::white );
        Painter.end();

        return Cursors.emplace( iPixels, QCursor( Image, 16, 16 ) ).first->second;
    }

    BrushEditing::BrushEditing( CDocument &Document, std::function<Bounds_t( const MapEntity_t & )> fnPointBounds, EntityLinkSchema fnLinkSchema,
                                std::function<bool( const MapEntity_t & )> fnPointScalable, ManagerKeyResolver fnManagerKey )
        : m_Document( Document ), m_fnPointBounds( std::move( fnPointBounds ) ), m_fnLinkSchema( std::move( fnLinkSchema ) ),
          m_fnManagerKey( std::move( fnManagerKey ) ), m_fnPointScalable( std::move( fnPointScalable ) ), m_SeenVersion( Document.Version() )
    {
        connect( this, &BrushEditing::changed, this, &BrushEditing::RebuildGeometryOverlay );
    }

    std::optional<Bounds_t> BrushEditing::SelectedBrushBounds( bool bVisibleOnly, const BrushTransform_t *pTransform ) const
    {
        std::optional<Bounds_t> ResultValue;

        for ( auto ID : m_Selection )
        {
            if ( bVisibleOnly && m_HiddenBrushes.contains( ID ) )
                continue;

            if ( const auto *pBrush = m_Document.FindBrush( ID ) )
            {
                if ( pTransform )
                {
                    for ( auto vecPoint : pBrush->Vertices() )
                        Include( ResultValue, pTransform->Apply( vecPoint ) );
                }
                else
                {
                    Include( ResultValue, pBrush->Bounds().vecMins );
                    Include( ResultValue, pBrush->Bounds().vecMaxs );
                }
            }
        }

        return ResultValue;
    }

    std::optional<BrushTransform_t> BrushEditing::PointRotationPreview() const
    {
        if ( m_PointSelection.empty() || !m_Gesture || m_Gesture->ActionValue != Action::Rotate ||
             m_Gesture->Target != OverlayKind::Selection || !m_Overlay.bDragging )
            return {};

        return m_Overlay.Transform;
    }

    std::optional<BrushTransform_t> BrushEditing::PointScalePreview() const
    {
        if ( m_PointSelection.empty() || ActiveGizmo() == GizmoHandle::None || m_Gesture->ActionValue != Action::Resize )
            return {};

        return m_Overlay.Transform;
    }

    std::optional<Bounds_t> BrushEditing::SelectionBounds() const
    {
        return ObjectBounds( false );
    }

    std::optional<Bounds_t> BrushEditing::SelectionGridBounds( const ViewState_t &View ) const
    {
        const auto ToGrid = View.WorldToGrid();
        const auto Transform = m_Overlay.Transform && m_Overlay.bDragging ? m_Overlay.Transform->Then( ToGrid ) : ToGrid;
        auto Box = SelectedBrushBounds( true, &Transform );

        if ( View.pPointEntities )
            for ( const auto &Point : View.pPointEntities->Points )
                if ( Point.bSelected )
                {
                    const auto vecP = m_Overlay.Transform && m_Overlay.bDragging ? m_Overlay.Transform->Apply( Point.vecOrigin ) : Point.vecOrigin;
                    const auto Bounds = View.GridBounds( Point.BoundsAt( vecP ) );
                    Include( Box, Bounds.vecMins );
                    Include( Box, Bounds.vecMaxs );
                }

        return Box;
    }

    Bounds_t BrushEditing::PointBounds( const MapEntity_t &Entity ) const
    {
        if ( m_fnPointBounds )
            return m_fnPointBounds( Entity );

        const auto vecOrigin = EntityOrigin( Entity ).value_or( Vec3{} );

        return { vecOrigin + DEFAULT_POINT_ENTITY_BOUNDS.vecMins, vecOrigin + DEFAULT_POINT_ENTITY_BOUNDS.vecMaxs };
    }

    std::optional<Bounds_t> BrushEditing::ObjectBounds( bool bVisibleOnly, const BrushTransform_t *pTransform ) const
    {
        auto ResultValue = SelectedBrushBounds( bVisibleOnly, pTransform );

        if ( m_Tool == ViewTool::Selection )
            for ( const auto ID : m_PointSelection )
                if ( const auto *pEntity = m_Document.FindEntity( ID ) )
                {
                    const auto Box = PointBounds( *pEntity );
                    const auto vecOrigin = EntityOrigin( *pEntity ).value_or( Vec3{} );
                    const auto vecDelta = pTransform ? pTransform->Apply( vecOrigin ) - vecOrigin : Vec3{};
                    Include( ResultValue, Box.vecMins + vecDelta );
                    Include( ResultValue, Box.vecMaxs + vecDelta );
                }

        return ResultValue;
    }

    void BrushEditing::RestoreSelectionOverlay( HandleMode Mode )
    {
        m_Overlay = {};
        m_Overlay.Bounds = ObjectBounds( true );

        if ( m_Overlay.Bounds )
            m_Overlay.KindValue = OverlayKind::Selection;

        m_Overlay.Handles = Mode;
    }

    void BrushEditing::RememberBlockReference( MapMemberID Member )
    {
        m_BlockReference.Member = Member;
        RefreshBlockReference();
    }

    std::optional<Bounds_t> BrushEditing::BlockReferenceGridBounds( const ViewState_t &View ) const
    {
        if ( !View.OrthoWorkplane || !m_BlockReference.Bounds )
            return m_BlockReference.Bounds;

        if ( m_BlockReference.Member )
        {
            if ( const auto *pID = std::get_if<ObjectID_t>( &*m_BlockReference.Member ) )
                if ( const auto *pBrush = m_Document.FindBrush( *pID ); pBrush && pBrush->Bounds() == *m_BlockReference.Bounds )
                {
                    std::optional<Bounds_t> Bounds;

                    for ( const auto vecVertex : pBrush->Vertices() )
                        Include( Bounds, View.GridCoordinates( vecVertex ) );

                    return Bounds;
                }
        }
        else if ( const auto Selected = SelectionGridBounds( View ) )
        {
            return Selected;
        }

        return View.GridBounds( *m_BlockReference.Bounds );
    }

    void BrushEditing::RefreshBlockReference()
    {
        if ( m_BlockReference.Member )
        {
            if ( const auto *pID = std::get_if<ObjectID_t>( &*m_BlockReference.Member ) )
            {
                if ( const auto *pBrush = m_Document.FindBrush( *pID ); pBrush && m_Selection.contains( *pID ) )
                {
                    m_BlockReference.Bounds = pBrush->Bounds();

                    return;
                }
            }
            else
            {
                const auto Point = std::get<EntityId>( *m_BlockReference.Member );

                if ( const auto *pEntity = m_Document.FindEntity( Point ); pEntity && m_PointSelection.contains( Point ) )
                {
                    m_BlockReference.Bounds = PointBounds( *pEntity );

                    return;
                }
            }

            return;
        }

        auto Bounds = SelectedBrushBounds( false );

        for ( const auto ID : m_PointSelection )
            if ( const auto *pEntity = m_Document.FindEntity( ID ) )
            {
                const auto Box = PointBounds( *pEntity );
                Include( Bounds, Box.vecMins );
                Include( Bounds, Box.vecMaxs );
            }

        if ( Bounds )
            m_BlockReference.Bounds = Bounds;
    }

    void BrushEditing::SetSelection( std::set<ObjectID_t> SelectionValue, bool bAdditive, std::optional<std::set<EntityId>> Points )
    {
        std::erase_if( SelectionValue, [this]( ObjectID_t ID )
                       {
                           return !m_Document.FindBrush( ID );
                       } );

        if ( SelectionValue == m_Selection && ( !Points || *Points == m_PointSelection ) && !PointerDown() && !HasDraft() && !HasGeometryDraft() )
            return;

        if ( !std::ranges::includes( m_Selection, SelectionValue ) ||
             ( m_Overlay.KindValue == OverlayKind::Marquee && ( !SelectionValue.empty() || ( Points && !Points->empty() ) ) ) )
            m_BlockReference.Member.reset();

        if ( m_Selection != SelectionValue || ( Points && *Points != m_PointSelection ) )
            m_CustomPivot.reset();

        m_Selection = std::move( SelectionValue );

        if ( Points )
            m_PointSelection = std::move( *Points );

        RefreshBlockReference();
        m_bSelectionWasAdditive = bAdditive;
        m_Gesture.reset();
        ResetGeometryDraft( m_Tool == ViewTool::Vertex );
        ClearHitCycle();
        RestoreSelectionOverlay();

        if ( Points )
            emit objectSelectionChanged();

        emit changed();
    }

    std::optional<Vec3> BrushEditing::Pivot() const
    {
        if ( ActiveGizmo() != GizmoHandle::None )
        {
            if ( m_Gesture->ActionValue == Action::Move && m_Overlay.Transform )
                return m_Overlay.Transform->Apply( m_Gesture->vecDragPivot );

            return m_Gesture->PreviewPivot.value_or( m_Gesture->vecDragPivot );
        }

        if ( !HasObjectSelection() )
            return {};

        if ( m_bPivotEditing && m_CustomPivot )
            return m_CustomPivot;

        if ( m_Selection.empty() && m_PointSelection.size() == 1 )
            if ( const auto *pEntity = m_Document.FindEntity( *m_PointSelection.begin() ) )
                return EntityOrigin( *pEntity );

        auto Bounds = SelectedBrushBounds( false );

        for ( const auto ID : m_PointSelection )
            if ( const auto *pEntity = m_Document.FindEntity( ID ) )
            {
                if ( m_fnPointBounds )
                {
                    const auto Point = m_fnPointBounds( *pEntity );
                    Include( Bounds, Point.vecMins );
                    Include( Bounds, Point.vecMaxs );
                }
                else if ( const auto Origin = EntityOrigin( *pEntity ) )
                {
                    Include( Bounds, *Origin );
                }
            }

        return Bounds ? std::optional{ ( Bounds->vecMins + Bounds->vecMaxs ) * 0.5 } : std::nullopt;
    }

    void BrushEditing::SetPivotEditing( bool bEnabled )
    {
        if ( ActiveGizmo() != GizmoHandle::None )
            CancelPointerGesture();

        m_bPivotEditing = bEnabled && HasObjectSelection();

        if ( !m_bPivotEditing && m_GizmoMode == GizmoMode::Pivot )
            m_GizmoMode = GizmoMode::Move;

        emit changed();
    }

    void BrushEditing::SetPivot( std::optional<Vec3> Point )
    {
        if ( Point && ( !IsFinite( *Point ) || !HasObjectSelection() ) )
            return;

        if ( ActiveGizmo() != GizmoHandle::None )
            CancelPointerGesture();

        m_CustomPivot = Point;

        emit changed();
    }

    bool BrushEditing::PlacePivot( const ViewState_t &View, QSize Size, QPointF Pixel, bool bSnap )
    {
        const auto Current = Pivot();

        if ( !m_bPivotEditing || !Current )
            return false;

        if ( View.ProjectionValue == Projection::Camera )
            return false;

        const auto Frame = Axes( View.ProjectionValue );
        auto vecPosition = View.GridCoordinates( PointAt( View, Size, Pixel ) );

        if ( bSnap )
        {
            vecPosition.*Frame.pRight = View.SnapCoordinate( vecPosition.*Frame.pRight );
            vecPosition.*Frame.pUp = View.SnapCoordinate( vecPosition.*Frame.pUp );
            double dblNearest = 6;
            const auto fnCandidate = [&]( Vec3 vecVertex )
            {
                const auto Displacement = View.ScreenAt( { float( vecVertex.dblX ), float( vecVertex.dblY ), float( vecVertex.dblZ ) }, Size ) - Pixel;
                const double dblDistance = std::hypot( Displacement.x(), Displacement.y() );

                if ( dblDistance < dblNearest )
                {
                    dblNearest = dblDistance;
                    vecPosition = View.GridCoordinates( vecVertex );
                }
            };

            for ( const auto &[ID, Brush] : m_Document.Brushes() )
                if ( !View.HiddenBrushes.contains( ID ) && View.InOrthoPickBounds( Brush.Bounds(), Pixel, Size ) )
                    for ( const auto vecVertex : Brush.Vertices() )
                        fnCandidate( vecVertex );

            if ( View.pPointEntities )
                for ( const auto &Entity : View.pPointEntities->Points )
                    fnCandidate( Entity.vecOrigin );
        }

        vecPosition.*Frame.pDepth = View.GridCoordinates( *Current ).*Frame.pDepth;
        SetPivot( View.GridPosition( vecPosition ) );

        return true;
    }

    void BrushEditing::SetIgnoreGroups( bool bEnabled )
    {
        SetSelectionLevel( bEnabled ? SelectionLevel::Solids : SelectionLevel::Groups );
    }

    void BrushEditing::SetSelectionLevel( SelectionLevel Level )
    {
        if ( m_SelectionLevel != Level )
        {
            Cancel();
            m_SelectionLevel = Level;

            emit changed( false );
        }
    }

    void BrushEditing::SetObjectSelection( std::set<ObjectID_t> Brushes, const std::set<EntityId> &Points )
    {
        if ( Brushes != m_Selection || Points != m_PointSelection )
        {
            if ( ActiveGizmo() != GizmoHandle::None )
                Cancel();

            m_CustomPivot.reset();
        }

        if ( !std::ranges::includes( m_PointSelection, Points ) )
        {
            const auto *pPicked = m_BlockReference.Member ? std::get_if<ObjectID_t>( &*m_BlockReference.Member ) : nullptr;
            const auto Group = pPicked && Brushes.contains( *pPicked ) ? m_Document.GroupOf( *pPicked ) : std::nullopt;

            if ( !Group || !std::ranges::all_of( Points, [&]( EntityId ID )
                                                 {
                                                     return m_PointSelection.contains( ID ) || m_Document.GroupOf( ID ) == Group;
                                                 } ) )
                m_BlockReference.Member.reset();
        }

        if ( m_Selection != Brushes )
        {
            m_PointSelection = Points;
            SetSelection( std::move( Brushes ) );

            return;
        }

        if ( m_PointSelection == Points )
            return;

        m_PointSelection = Points;
        RefreshBlockReference();

        if ( ( m_Overlay.KindValue == OverlayKind::Selection || m_Overlay.KindValue == OverlayKind::None ) && !m_Overlay.bDragging )
            RestoreSelectionOverlay( m_Overlay.Handles );

        emit changed();
    }

    void BrushEditing::PreviewGroupTranslation( std::optional<Vec3> Delta )
    {
        RestoreSelectionOverlay( m_Overlay.Handles );

        if ( Delta && HasObjectSelection() )
        {
            m_Overlay.bDuplicate = m_Gesture && m_Gesture->Gizmo != GizmoHandle::None && GestureActive( "drag.copy", m_Gesture->Modifiers ) && *Delta != Vec3{};
            m_Overlay.Transform = BrushTransform_t::Translation( *Delta );
            m_Overlay.Bounds = ObjectBounds( true, &*m_Overlay.Transform );
            m_Overlay.bDragging = true;
        }

        emit changed();
    }

    void BrushEditing::FinishCommit( const EditResult &ResultValue, bool bSelectAdded )
    {
        if ( bSelectAdded )
        {
            m_CustomPivot.reset();
            m_BlockReference.Member.reset();
            m_bSelectionWasAdditive = false;
            m_Selection.clear();

            for ( const auto &Change : ResultValue.Changes )
                if ( !Change.BeforeBounds && Change.AfterBounds )
                    m_Selection.insert( Change.ID );
        }

        m_Gesture.reset();
        ResetGeometryDraft();

        if ( std::erase_if( m_Selection, [this]( ObjectID_t ID )
                            {
                                return !m_Document.FindBrush( ID );
                            } ) )
            m_CustomPivot.reset();

        PublishGeometryCommit( ResultValue );
    }

    void BrushEditing::PublishGeometryCommit( const EditResult &ResultValue )
    {
        m_SeenVersion = ResultValue.Version;
        RefreshBlockReference();
        ClearHitCycle();

        if ( !m_VertexScale || m_Overlay.KindValue != OverlayKind::Marquee )
            RestoreSelectionOverlay( m_Overlay.Handles );

        emit committed( ResultValue );
        emit changed();
    }

    std::optional<EditResult> BrushEditing::TransformSelection( const BrushTransform_t &Transform, bool bCopy, bool bKeepGroup,
                                                                std::optional<HandleMode> PointHandle )
    {
        if ( !bCopy && Transform == BrushTransform_t{} )
            return {};

        const bool bResizing = std::abs( Dot( Transform.vecXAxis, Transform.vecXAxis ) - 1 ) > 1e-10 ||
                               std::abs( Dot( Transform.vecYAxis, Transform.vecYAxis ) - 1 ) > 1e-10 ||
                               std::abs( Dot( Transform.vecZAxis, Transform.vecZAxis ) - 1 ) > 1e-10;
        const bool bLockProjection = bResizing ? m_bScaleTextureLock : m_bTextureLock;

        if ( bCopy )
        {
            const auto PivotValue = m_Overlay.bDuplicate ? CustomPivot() : std::nullopt;
            auto ResultValue = DuplicateSelection( m_Document, m_Selection, m_PointSelection, Transform, bLockProjection, bKeepGroup, m_fnLinkSchema, m_fnManagerKey );

            if ( ResultValue )
            {
                FinishCommit( *ResultValue, true );

                emit selectedPointCopies( ResultValue->AddedEntities );

                if ( PivotValue )
                    SetPivot( Transform.Apply( *PivotValue ) );
            }

            return ResultValue;
        }

        auto Edit = m_Document.BeginEdit();

        if ( !StageSelectionTransform( Edit, Transform, bLockProjection, bResizing && m_bScaleTextureLock, PointHandle ) )
            return {};

        auto ResultValue = m_Document.Commit( Edit );

        if ( ResultValue )
        {
            if ( m_CustomPivot )
                m_CustomPivot = Transform.Apply( *m_CustomPivot );

            FinishCommit( *ResultValue, false );
        }

        return ResultValue;
    }

    bool BrushEditing::StageSelectionTransform( CBrushEdit &Edit, const BrushTransform_t &Transform, bool bLockProjection,
                                                bool bAdjustTextureScale, std::optional<HandleMode> PointHandle ) const
    {
        std::map<ObjectID_t, BrushTransform_t> BrushTransforms;

        for ( auto ID : m_Selection )
        {
            const auto *pBrush = m_Document.FindBrush( ID );

            if ( !pBrush )
                return false;

            auto ResultValue = pBrush->Transformed( Transform, bLockProjection, bAdjustTextureScale );

            if ( !ResultValue )
                return false;

            Edit.Replace( ID, std::move( *ResultValue ) );

            if ( m_Document.OwnerOf( ID ) )
                BrushTransforms.emplace( ID, Transform );
        }

        std::map<EntityId, MapEntity_t> Entities;

        for ( const auto ID : m_PointSelection )
        {
            const auto *pEntity = m_Document.FindEntity( ID );
            const auto Origin = pEntity ? EntityOrigin( *pEntity ) : std::nullopt;

            if ( !Origin || !pEntity->IsPoint() )
                return false;

            auto &Changed = Entities.emplace( ID, *pEntity ).first->second;
            const auto vecDestination = Transform.Apply( *Origin );

            if ( vecDestination != *Origin && !SetEntityOrigin( Changed, vecDestination ) )
                return false;

            if ( PointHandle && !TransformPointHandle( Changed, Transform, *PointHandle ) )
                return false;
        }

        return StageEntityTransforms( m_Document, Edit, BrushTransforms, std::move( Entities ) );
    }

    void BrushEditing::Reconcile( const EditResult &ResultValue )
    {
        if ( m_SeenVersion == m_Document.Version() || ResultValue.Version.iDocumentID != m_SeenVersion.iDocumentID )
            return;

        ReconcileDocumentVersion();
    }

    void BrushEditing::ReconcileDocumentVersion()
    {
        m_SeenVersion = m_Document.Version();
        m_Gesture.reset();
        ResetGeometryDraft();
        ClearHitCycle();
        std::erase_if( m_Selection, [this]( ObjectID_t ID )
                       {
                           return !m_Document.FindBrush( ID );
                       } );

        RefreshBlockReference();
        RestoreSelectionOverlay( m_Overlay.Handles );

        emit changed();
    }

    void BrushEditing::ReconcileVisibility( const std::set<ObjectID_t> &Hidden )
    {
        if ( m_HiddenBrushes == Hidden )
            return;

        CancelModel();
        m_HiddenBrushes = Hidden;
        ClearHitCycle();

        SetBlockHover( {} );

        const auto fnIsHidden = [&]( ObjectID_t ID )
        {
            return Hidden.contains( ID );
        };

        if ( m_Gesture )
        {
            if ( std::erase_if( m_Gesture->PreviousSelection, fnIsHidden ) )
                ResetGeometryDraft();

            Cancel();
        }
        else if ( std::erase_if( m_Selection, fnIsHidden ) )
        {
            RefreshBlockReference();
            ResetGeometryDraft();
            RestoreSelectionOverlay( m_Overlay.Handles );

            emit changed();
        }
        else if ( !m_Selection.empty() && m_Tool == ViewTool::Selection && !HasDraft() )
        {
            RestoreSelectionOverlay( m_Overlay.Handles );

            emit changed();
        }
        else if ( m_Tool == ViewTool::Vertex && !m_Selection.empty() )
        {
            emit changed();
        }
    }

    bool BrushEditing::HasDraft() const
    {
        return m_Overlay.KindValue == OverlayKind::Block || m_Overlay.KindValue == OverlayKind::Marquee;
    }

    void BrushEditing::SetWorldBuilding( bool bEnabled )
    {
        m_bWorldBuilding = bEnabled;

        if ( bEnabled )
            return;

        CancelModel();

        if ( ( m_ClipDraft && m_ClipDraft->CameraVersion ) || DrawingCameraBox() || DrawingCameraBlock() || ActiveGizmo() != GizmoHandle::None || ( m_bCameraPolygon && !m_PolygonNodes.empty() ) )
            Cancel();

        SetBlockHover( {} );

        if ( m_Tool == ViewTool::Extrude )
            SetTool( ViewTool::Selection );
    }

    void BrushEditing::SetTool( ViewTool Tool )
    {
        if ( Tool == m_Tool || ( Tool == ViewTool::Extrude && !m_bWorldBuilding ) )
            return;

        m_bPivotEditing = false;

        if ( m_GizmoMode == GizmoMode::Pivot )
            m_GizmoMode = GizmoMode::Move;

        if ( m_Tool == ViewTool::Extrude )
        {
            m_ExtrudeFace.reset();
            m_strGeometryIssue.clear();
        }

        if ( m_Tool == ViewTool::Block )
        {
            Deactivate();

            if ( m_Overlay.KindValue == OverlayKind::Block && m_PolygonNodes.empty() )
                m_SuspendedBlock = m_Overlay;
        }

        m_bPickingWorkplane = false;
        m_Tool = Tool;
        Cancel();

        if ( Tool == ViewTool::Block && m_SuspendedBlock )
            m_Overlay = *std::exchange( m_SuspendedBlock, std::nullopt );

        emit changed();
    }

    void BrushEditing::Deactivate()
    {
        if ( m_VertexScale )
            EndVertexScale();

        if ( m_Tool != ViewTool::Block )
            Cancel();
        else if ( m_Gesture )
            CancelPointerGesture();
        else
            SetBlockHover( {} );
    }

    void BrushEditing::Cancel()
    {
        CancelModel();
        ClearHitCycle();

        if ( DrawingCameraBlock() )
        {
            CancelPointerGesture();

            return;
        }

        if ( !PointerDown() && !HasDraft() && !HasGeometryDraft() )
        {
            SetBlockHover( {} );

            return;
        }

        auto Mode = m_Overlay.Handles;
        const bool bVertexMarquee = m_Tool == ViewTool::Vertex &&
                                    ( m_Overlay.KindValue == OverlayKind::Marquee || ( m_Gesture && m_Gesture->Target == OverlayKind::Marquee ) );

        if ( m_Gesture )
        {
            m_Selection = std::move( m_Gesture->PreviousSelection );
            m_BlockReference = m_Gesture->PreviousBlockReference;
            Mode = m_Gesture->PreviousOverlay.Handles;
            m_Gesture.reset();
        }

        if ( !bVertexMarquee )
            ResetGeometryDraft();

        RestoreSelectionOverlay( Mode );

        emit changed();
    }

    void BrushEditing::ClearHitCycle()
    {
        m_pHitView = nullptr;
        m_Hits.clear();
    }

    void BrushEditing::InvalidateHitCycle( const ViewState_t &View )
    {
        if ( m_pHitView != &View )
            return;

        if ( m_Gesture && m_Gesture->ActionValue == Action::CameraPick )
            Cancel();
        else
            ClearHitCycle();
    }

    void BrushEditing::HoverView( const ViewState_t &View )
    {
        if ( View.ProjectionValue != Projection::Camera )
            m_pLastHoveredOrtho = &View;
    }

    void BrushEditing::ForgetView( const ViewState_t &View )
    {
        InvalidateHitCycle( View );

        if ( m_pLastHoveredOrtho == &View )
            m_pLastHoveredOrtho = nullptr;
    }

    std::set<ObjectID_t> BrushEditing::VisibleGroup( ObjectID_t ID, const std::set<ObjectID_t> &Hidden ) const
    {
        std::set<ObjectID_t> Group{ ID };

        if ( m_SelectionLevel != SelectionLevel::Groups )
            return Group;

        if ( m_Document.GroupOf( ID ) )
            for ( const auto Member : OrdinaryGroupMembers( m_Document, ID ) )
                if ( const auto *pBrush = std::get_if<ObjectID_t>( &Member ); pBrush && !Hidden.contains( *pBrush ) )
                    Group.insert( *pBrush );

        if ( const auto Owner = m_Document.OwnerOf( ID ) )
            if ( const auto *pEntity = m_Document.FindEntity( *Owner ) )
                for ( const auto &Solid : pEntity->Solids )
                    if ( const auto *pPeer = std::get_if<ObjectID_t>( &Solid.Geometry ); pPeer && !Hidden.contains( *pPeer ) )
                        Group.insert( *pPeer );

        return Group;
    }

    void BrushEditing::ChooseHit( ObjectID_t ID )
    {
        const auto Previous = m_Selection;
        auto Group = VisibleGroup( ID, m_HiddenBrushes );
        m_bSelectionWasAdditive = m_bToggleHit;

        if ( m_bToggleHit )
        {
            m_Selection = m_HitBase;

            for ( auto Member : Group )
            {
                if ( m_HitBase.contains( ID ) )
                    m_Selection.erase( Member );
                else
                    m_Selection.insert( Member );
            }
        }
        else
        {
            m_Selection = std::move( Group );
        }

        if ( Previous != m_Selection )
            m_CustomPivot.reset();

        if ( m_Selection.contains( ID ) )
            RememberBlockReference( ID );

        RestoreSelectionOverlay();
    }

    bool BrushEditing::CycleHit( const ViewState_t &View, int iStep )
    {
        if ( m_pHitView != &View || m_Hits.size() < 2 )
            return false;

        m_iHitIndex = iStep < 0 ? ( m_iHitIndex + m_Hits.size() - 1 ) % m_Hits.size() : ( m_iHitIndex + 1 ) % m_Hits.size();
        ChooseHit( m_Hits[m_iHitIndex] );

        if ( m_Gesture && View.ProjectionValue == Projection::Camera )
            m_Gesture->bCycleHandles = false;

        emit changed();

        return true;
    }

    bool BrushEditing::CyclingHits() const
    {
        return m_Gesture && !m_Gesture->PressedMember && m_Gesture->ActionValue == Action::CameraPick && m_Hits.size() > 1;
    }

    bool BrushEditing::ContextPick( const ViewState_t &View, QSize Size, QPointF Pixel )
    {
        return HasObjectSelection() || PickBrushForProperties( View, Size, Pixel );
    }

    bool BrushEditing::PickBrushForProperties( const ViewState_t &View, QSize Size, QPointF Pixel )
    {
        std::optional<ObjectID_t> HitValue;

        if ( View.ProjectionValue == Projection::Camera )
        {
            if ( const auto Surface = View.PickFace( m_Document, Pixel, Size ) )
                HitValue = Surface->ID.Brush;
        }
        else
        {
            const auto Hits = SelectionHits( View, Size, Pixel, true );

            if ( !Hits.empty() )
                HitValue = Hits.front();
        }

        if ( !HitValue )
            return false;

        if ( !m_Selection.contains( *HitValue ) )
            SetSelection( VisibleGroup( *HitValue, View.HiddenBrushes ) );

        RememberBlockReference( *HitValue );

        return true;
    }

    void BrushEditing::PaintSelectionStroke( const ViewState_t &View, QSize Size, QPointF Start, QPointF End, double dblSpriteSeconds )
    {
        // Peter: Don't paint a line across the scene between the exit and re-entry points.
        if ( View.ProjectionValue == Projection::Camera && ( !InsideViewport( Start, Size ) || !InsideViewport( End, Size ) ) )
            return;

        std::set<MapMemberID> Hits;
        const auto Travel = End - Start;
        const int nSteps = std::max( 1, int( std::ceil( std::hypot( Travel.x(), Travel.y() ) / 3 ) ) );

        for ( int iStep = 0; iStep <= nSteps; ++iStep )
        {
            const auto Pixel = Start + Travel * ( double( iStep ) / nSteps );

            if ( const auto Point = View.PickPointEntity( m_Document, Pixel, Size, dblSpriteSeconds ) )
                Hits.emplace( *Point );
            else if ( const auto Brushes = SelectionHits( View, Size, Pixel, true ); !Brushes.empty() )
                Hits.emplace( Brushes.front() );
        }

        SelectMembers( View, Hits, true );
    }

    void BrushEditing::SelectCameraBox( const ViewState_t &View, QSize Size, QRectF Box, bool bToggle, bool bContained )
    {
        const bool bThrough = View.Preferences.bSelectThrough;
        const QRectF Area = Box.normalized().intersected( QRectF( QPointF{}, Size ) );
        const auto Forward = View.CameraForward();
        const Vec3 vecForward{ Forward.x(), Forward.y(), Forward.z() };
        const Vec3 vecEye{ View.vecCameraPosition.x(), View.vecCameraPosition.y(), View.vecCameraPosition.z() };

        if ( m_Tool == ViewTool::Vertex )
        {
            SelectVertexBox( View, Size, Box.normalized(), bToggle, bContained );
            return;
        }

        // Peter: Test enclosure on the whole visible unit and toggle it only once.
        struct Unit_t
        {
            std::vector<MapMemberID> Members;
            bool bEnclosed = true;
            bool bHit = false;
        };

        std::map<MapMemberID, Unit_t> Units;
        const QPolygonF Rectangle( Area );
        const auto fnTest = [&]( MapMemberID Member, const CBrush &Brush )
        {
            MapMemberID Key = Member;
            const auto *pID = std::get_if<ObjectID_t>( &Member );

            if ( pID && m_SelectionLevel != SelectionLevel::Solids )
            {
                if ( const auto Owner = m_Document.OwnerOf( *pID ) )
                    Key = *Owner;
            }

            if ( m_SelectionLevel == SelectionLevel::Groups )
            {
                const auto Group = pID ? m_Document.GroupOf( *pID ) : m_Document.GroupOf( std::get<EntityId>( Member ) );

                if ( Group )
                    Key = *Group;
            }

            std::vector<std::optional<QPointF>> Pixels;
            bool bInside = true;
            QRectF Extent;
            bool bAny = false;

            for ( const auto vecVertex : Brush.Vertices() )
            {
                const auto Pixel = Dot( vecVertex - vecEye, vecForward ) > 0 ? View.HandleScreenPosition( vecVertex, Size ) : std::nullopt;
                Pixels.push_back( Pixel );
                bInside &= Pixel && Area.contains( *Pixel );

                if ( Pixel )
                {
                    const QRectF Point( *Pixel, QSizeF( 0.001, 0.001 ) );
                    Extent = bAny ? Extent.united( Point ) : Point;
                    bAny = true;
                }
            }

            if ( !bAny )
                return;

            auto &Unit = Units[Key];
            Unit.Members.push_back( Member );
            Unit.bEnclosed &= bInside;

            if ( Unit.bHit || ( bContained && !Unit.bEnclosed ) || !Area.intersects( Extent ) )
                return;

            const auto fnVisible = [&]( QPointF Pixel )
            {
                if ( bThrough )
                    return true;

                if ( !pID )
                    return View.PickPointEntity( m_Document, Pixel, Size, View.pPreviewClock->Seconds() ) == std::get<EntityId>( Member );

                const auto Hit = View.PickFace( m_Document, Pixel, Size );

                return Hit && Hit->ID.Brush == *pID;
            };

            if ( !pID && fnVisible( Extent.center() ) && Area.contains( Extent.center() ) )
            {
                Unit.bHit = true;

                return;
            }

            for ( const auto &Face : Brush.Faces() )
            {
                QPolygonF Surface;

                for ( auto i : Face.Winding )
                {
                    if ( Pixels[i] )
                        Surface.append( *Pixels[i] );
                }

                if ( Surface.size() < 3 )
                    continue;

                if ( !bInside )
                    Surface = Surface.intersected( Rectangle );

                if ( Surface.size() < 3 )
                    continue;

                QPointF Center;

                for ( const auto Point : Surface )
                    Center += Point;

                Center /= Surface.size();
                Unit.bHit = fnVisible( Center );

                for ( const auto Point : Surface )
                {
                    if ( Unit.bHit )
                        return;

                    Unit.bHit = fnVisible( Point * 0.995 + Center * 0.005 );
                }

                if ( Unit.bHit )
                    return;
            }
        };

        for ( const auto &[ID, Brush] : m_Document.Brushes() )
        {
            if ( VisibleViewportBrush( View, ID, Brush ) )
                fnTest( ID, Brush );
        }

        if ( View.pPointEntities )
        {
            for ( const auto &Point : View.pPointEntities->Points )
            {
                if ( const auto Brush = CBrush::FromBox( Point.Bounds.vecMins, Point.Bounds.vecMaxs ) )
                    fnTest( Point.ID, *Brush );
            }
        }

        auto Brushes = bToggle ? m_Selection : std::set<ObjectID_t>{};
        auto Points = bToggle ? m_PointSelection : std::set<EntityId>{};

        for ( const auto &[Key, Unit] : Units )
        {
            if ( !Unit.bHit || ( bContained && !Unit.bEnclosed ) )
                continue;

            for ( const auto &Member : Unit.Members )
            {
                if ( const auto *pID = std::get_if<ObjectID_t>( &Member ) )
                {
                    if ( !Brushes.erase( *pID ) )
                        Brushes.insert( *pID );
                }
                else
                {
                    const auto ID = std::get<EntityId>( Member );

                    if ( !Points.erase( ID ) )
                        Points.insert( ID );
                }
            }
        }

        SetSelection( std::move( Brushes ), bToggle, std::move( Points ) );
    }

    void BrushEditing::SelectMembers( const ViewState_t &View, const std::set<MapMemberID> &Hits, bool bAdditive )
    {
        auto Selected = bAdditive ? m_Selection : std::set<ObjectID_t>{};
        auto Entities = bAdditive ? m_PointSelection : std::set<EntityId>{};

        for ( const auto &HitValue : Hits )
        {
            const auto *pBrushID = std::get_if<ObjectID_t>( &HitValue );

            if ( pBrushID )
                Selected.merge( VisibleGroup( *pBrushID, View.HiddenBrushes ) );
            else
                Entities.insert( std::get<EntityId>( HitValue ) );

            if ( m_SelectionLevel != SelectionLevel::Groups || !View.pPointEntities )
                continue;

            const auto Group = pBrushID ? m_Document.GroupOf( *pBrushID ) : m_Document.GroupOf( std::get<EntityId>( HitValue ) );

            if ( !Group )
                continue;

            const auto &Points = View.pPointEntities->Points;

            for ( const auto &Member : OrdinaryGroupMembers( m_Document, HitValue ) )
            {
                if ( const auto *pBrush = std::get_if<ObjectID_t>( &Member ) )
                {
                    if ( !View.HiddenBrushes.contains( *pBrush ) )
                        Selected.insert( *pBrush );
                }
                else
                {
                    const auto Point = std::get<EntityId>( Member );

                    if ( std::ranges::find( Points, Point, &PointEntityView_t::ID ) != Points.end() )
                        Entities.insert( Point );
                }
            }
        }

        SetSelection( std::move( Selected ), bAdditive, std::move( Entities ) );
    }

    std::vector<ObjectID_t> BrushEditing::SelectionHits( const ViewState_t &View, QSize Size, QPointF Pixel, bool bIncludeInteriors ) const
    {
        auto Hits = View.Hits( m_Document, Pixel, Size, bIncludeInteriors );

        if ( View.Preferences.bReverseSelection )
            std::reverse( Hits.begin(), Hits.end() );

        return Hits;
    }

    bool BrushEditing::PickVertexBrush( const ViewState_t &View, QSize Size, QPointF Pixel, bool bAdditive )
    {
        const auto Hits = SelectionHits( View, Size, Pixel );

        if ( Hits.empty() )
            return false;

        const auto ID = Hits.front();
        const auto Group = VisibleGroup( ID, View.HiddenBrushes );
        auto Brushes = bAdditive ? m_Selection : std::set<ObjectID_t>{};

        if ( bAdditive && m_Selection.contains( ID ) )
        {
            for ( const auto Member : Group )
                Brushes.erase( Member );
        }
        else
        {
            Brushes.insert( Group.begin(), Group.end() );
        }

        SetSelection( std::move( Brushes ), bAdditive );

        if ( m_Selection.contains( ID ) )
            RememberBlockReference( ID );

        return true;
    }

    std::optional<QCursor> BrushEditing::EditCursor( const ViewState_t &View, QSize Size, std::optional<QPointF> Pixel,
                                                     Qt::KeyboardModifiers Modifiers, qreal dblDevicePixelRatio ) const
    {
        if ( m_Gesture )
        {
            if ( m_Gesture->pView != &View )
                return {};

            if ( m_Gesture->Gizmo != GizmoHandle::None && m_Gesture->ActionValue != Action::Move )
                return m_Gesture->Gizmo == GizmoHandle::Uniform ? Qt::SizeVerCursor : Qt::CrossCursor;

            if ( m_Gesture->ActionValue == Action::Rotate || m_Gesture->ActionValue == Action::Shear )
                return HandleCursor( m_Gesture->PreviousOverlay.Handles, m_Gesture->Handle );

            if ( m_Gesture->ResizeCursor )
                return QCursor( *m_Gesture->ResizeCursor );

            if ( m_Gesture->ActionValue == Action::Move && m_Gesture->Target == OverlayKind::Selection &&
                 m_Gesture->Modifiers == Qt::NoModifier )
                return SelectionMoveCursor( dblDevicePixelRatio );

            return {};
        }

        if ( !Pixel )
            return {};

        if ( View.ProjectionValue == Projection::Camera )
        {
            if ( !GestureActive( "drag.toggle", Modifiers ) && View.EditHandleAt( *Pixel, Size ) )
                return QCursor( Qt::CrossCursor );

            return {};
        }

        const bool bSelection = m_Tool == ViewTool::Selection && View.Overlay.KindValue == OverlayKind::Selection;

        if ( ( bSelection && !GestureActive( "drag.toggle", Modifiers ) ) ||
             ( m_Tool == ViewTool::Block && View.Overlay.KindValue == OverlayKind::Block ) )
        {
            if ( const auto Handle = View.EditHandleAt( *Pixel, Size ) )
                return HandleCursor( View.Overlay.Handles, *Handle );
        }

        if ( !bSelection || Modifiers != Qt::NoModifier || !View.Overlay.Bounds ||
             !View.InOrthoPickBounds( *View.Overlay.Bounds, *Pixel, Size ) )
            return {};

        const bool bInside = InsideSelectionBounds( View, Size, *Pixel );

        if ( bInside && GroupBoundsHavePriority() )
            return SelectionMoveCursor( dblDevicePixelRatio );

        if ( const auto Point = View.PickPointEntity( m_Document, *Pixel, Size, 0, true ) )
        {
            if ( m_PointSelection.contains( *Point ) )
                return SelectionMoveCursor( dblDevicePixelRatio );

            return {};
        }

        const auto Hits = SelectionHits( View, Size, *Pixel );

        if ( Hits.empty() ? bInside : m_Selection.contains( Hits.front() ) )
            return SelectionMoveCursor( dblDevicePixelRatio );

        return {};
    }

    bool BrushEditing::InsideSelectionBounds( const ViewState_t &View, QSize Size, QPointF Pixel ) const
    {
        return View.ProjectionValue != Projection::Camera && HasObjectSelection() && View.Overlay.KindValue == OverlayKind::Selection &&
               View.Overlay.Bounds && View.GridRect( View.Overlay.GridBounds.value_or( View.GridBounds( *View.Overlay.Bounds ) ), Size ).contains( Pixel );
    }

    bool BrushEditing::GroupBoundsHavePriority() const
    {
        return m_SelectionLevel == SelectionLevel::Groups && m_Selection.size() + m_PointSelection.size() > 1;
    }

    bool BrushEditing::PreservingSelection() const
    {
        return DrawingCameraBox() || ( m_Gesture && m_Gesture->Target == OverlayKind::Selection &&
                                       ( m_Gesture->bCycleHandles || m_Gesture->PressedMember || m_Gesture->ActionValue == Action::Resize ||
                                         m_Gesture->ActionValue == Action::Rotate || m_Gesture->ActionValue == Action::Shear ) );
    }

    bool BrushEditing::SelectionHasPriorityAt( const ViewState_t &View, QSize Size, QPointF Pixel ) const
    {
        return View.EditHandleAt( Pixel, Size ) || ( GroupBoundsHavePriority() && InsideSelectionBounds( View, Size, Pixel ) );
    }

    Bounds_t BrushEditing::BlockDepth( const ViewState_t &View, Vec3 vecPress, Qt::KeyboardModifiers Modifiers )
    {
        RefreshBlockReference();
        const auto Reference = BlockReferenceGridBounds( View );
        const auto pDepth = Axes( View.ProjectionValue ).pDepth;
        const double dblBase = Reference ? Reference->vecMins.*pDepth : Aligned( View.GridCoordinates( vecPress ).*pDepth, View, Modifiers );
        Bounds_t Bounds{};
        Bounds.vecMins.*pDepth = dblBase;
        Bounds.vecMaxs.*pDepth = Reference && Reference->vecMaxs.*pDepth > dblBase ? Reference->vecMaxs.*pDepth : dblBase + 64;

        return Bounds;
    }

    bool BrushEditing::DrawingCameraBlock() const
    {
        return m_Gesture && ( m_Gesture->ActionValue == Action::BlockFootprint || m_Gesture->ActionValue == Action::BlockHeight );
    }

    std::optional<BlockSnap_t> BrushEditing::CameraPlaneSnap( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers, Plane_t Plane, bool bFirst ) const
    {
        if ( ( !View.Preferences.bSnapToVertex && !View.Preferences.bSnapToEdge && !m_ConstructionSettings.bMidpoints && !m_ConstructionSettings.bFaces ) || GestureActive( "drag.snap", Modifiers ) )
            return {};

        std::optional<Bounds_t> Search;

        // Peter: Bound the cursor square on the workplane. Fall back to the full search if it straddles a clipping plane.
        const QRectF Area( Pixel - QPointF( SNAP_RADIUS, SNAP_RADIUS ), Pixel + QPointF( SNAP_RADIUS, SNAP_RADIUS ) );

        for ( auto Corner : { Area.topLeft(), Area.topRight(), Area.bottomLeft(), Area.bottomRight() } )
        {
            const auto Hit = View.IntersectPlane( Corner, Size, Plane );

            if ( !Hit || !IsFinite( *Hit ) )
            {
                Search.reset();

                break;
            }

            Include( Search, *Hit );
        }

        if ( Search )
        {
            constexpr Vec3 PADDING{ 0.001, 0.001, 0.001 };
            Search->vecMins = Search->vecMins - PADDING;
            Search->vecMaxs = Search->vecMaxs + PADDING;
        }

        const auto *pPlane = m_ConstructionSettings.Space == SnapSpace::InPlane ? &Plane : nullptr;
        const auto *pSearch = pPlane && Search ? &*Search : nullptr;

        const auto fnTarget = [&]( Vec3 vecTarget )
        {
            if ( bFirst && m_ConstructionSettings.Space == SnapSpace::Spatial && !m_ConstructionSettings.bLocked && !m_ConstructionSettings.bLimitFace )
                return vecTarget;

            return vecTarget - Plane.vecNormal * ( Dot( vecTarget, Plane.vecNormal ) - Plane.dblDistance );
        };

        if ( auto Vertex = SnapTarget( View, Size, Pixel, Modifiers, pPlane, pSearch ) )
            return BlockSnap_t{ fnTarget( *Vertex ), false };

        if ( auto Center = SnapTarget( View, Size, Pixel, Modifiers, pPlane, pSearch, false, true ) )
            return BlockSnap_t{ fnTarget( *Center ), false, true };

        if ( auto Edge = SnapTarget( View, Size, Pixel, Modifiers, pPlane, pSearch, true ) )
            return BlockSnap_t{ fnTarget( *Edge ), true };

        if ( m_ConstructionSettings.bFaces )
        {
            const auto Hit = View.PickFace( m_Document, Pixel, Size );

            if ( Hit && !Hit->BrushPose && ( !pPlane || std::abs( Dot( Hit->vecPoint, Plane.vecNormal ) - Plane.dblDistance ) <= 1e-5 ) )
                return BlockSnap_t{ fnTarget( Hit->vecPoint ), false, true };
        }

        return {};
    }

    BrushTransform_t BrushEditing::BlockFrame( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers, std::optional<FaceID_t> &Face ) const
    {
        const auto vecAllowed = View.Preferences.AllowedAxes();
        const bool bConstrained = vecAllowed != Vec3{ 1, 1, 1 };

        if ( m_ConstructionSettings.bLocked )
            return m_Workplane ? m_Workplane->Basis : BrushTransform_t{};

        if ( !bConstrained && m_Workplane )
            return m_Workplane->Basis;

        const auto Hit = View.PickFace( m_Document, Pixel, Size );
        const bool bSurface = Hit && !Hit->BrushPose;

        if ( bConstrained )
        {
            // Peter: The unchecked axis is the normal. For a single axis use the better projected of its two planes.
            const auto Forward = View.CameraForward();
            const Vec3 vecAnchor = SnapTarget( View, Size, Pixel, Modifiers ).value_or( bSurface ? Hit->vecPoint : Vec3{} );
            const double dblX = vecAllowed.dblX ? -1 : std::abs( Forward.x() );
            const double dblY = vecAllowed.dblY ? -1 : std::abs( Forward.y() );
            const double dblZ = vecAllowed.dblZ ? -1 : std::abs( Forward.z() );

            if ( dblZ >= dblX && dblZ >= dblY )
                return { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 0, 0, vecAnchor.dblZ } };

            if ( dblY >= dblX )
                return { { 1, 0, 0 }, { 0, 0, 1 }, { 0, -1, 0 }, { 0, vecAnchor.dblY, 0 } };

            return { { 0, 1, 0 }, { 0, 0, 1 }, { 1, 0, 0 }, { vecAnchor.dblX, 0, 0 } };
        }

        if ( !m_ConstructionSettings.bAutoGrid )
            return {};

        if ( bSurface )
        {
            if ( auto Surface = SurfaceWorkplane_t::FromFace( m_Document, *Hit ) )
            {
                Face = Surface->Face;
                auto Frame = Surface->Basis;
                Frame.vecOffset = Frame.vecZAxis * Dot( Frame.vecOffset, Frame.vecZAxis );

                return Frame;
            }
        }

        // Peter: Just outside a silhouette the ray misses the face but the visible corner is still a valid anchor.
        if ( const auto Vertex = SnapTarget( View, Size, Pixel, Modifiers ) )
        {
            BrushTransform_t Frame;
            Frame.vecOffset.dblZ = Vertex->dblZ;

            return Frame;
        }

        return {};
    }

    void BrushEditing::HoverCameraBlock( const ViewState_t &View, QSize Size, std::optional<QPointF> Pixel, Qt::KeyboardModifiers Modifiers )
    {
        if ( m_Tool != ViewTool::Block || !UsesCameraFootprint() || m_Gesture || View.ProjectionValue != Projection::Camera )
            return;

        std::optional<BlockSnap_t> Snap;
        std::optional<FaceID_t> Face;
        std::optional<BrushTransform_t> Guide;

        if ( m_bWorldBuilding && View.Preferences.bWorldBuilding && Pixel && !m_bPickingWorkplane )
        {
            const auto Frame = BlockFrame( View, Size, *Pixel, Modifiers, Face );

            if ( const auto Hit = View.BlockPlaneHit( *Pixel, Size, Frame ) )
            {
                Snap = CameraPlaneSnap( View, Size, *Pixel, Modifiers, { Frame.vecZAxis, Dot( Frame.vecZAxis, Frame.vecOffset ) }, true );

                if ( View.Preferences.AllowedAxes() != Vec3{ 1, 1, 1 } )
                {
                    const auto vecLocal = ViewState_t::WorldToGrid( Frame ).Apply( *Hit );
                    Guide = Frame;
                    Guide->vecOffset = Snap ? Snap->vecPosition : Frame.Apply( { ConstructionCoordinate( vecLocal.dblX, View, Modifiers ), ConstructionCoordinate( vecLocal.dblY, View, Modifiers ), 0 } );
                }
            }
        }

        SetBlockHover( Snap, Face, Guide );
    }

    void BrushEditing::SetBlockHover( std::optional<BlockSnap_t> Snap, std::optional<FaceID_t> Face, std::optional<BrushTransform_t> Guide )
    {
        if ( Snap == m_Overlay.BlockSnap && Face == m_BlockFace && Guide == m_Overlay.BlockGuide )
            return;

        m_BlockFace = Face;
        m_Overlay.BlockSnap = Snap;
        m_Overlay.BlockGuide = Guide;
        emit changed( false );
    }

    bool BrushEditing::SetDimensions( Vec3 vecBase, Vec3 vecSize )
    {
        if ( !DrawingCameraBlock() || PointerDown() || !m_Overlay.DraftFrame || !m_Overlay.GridBounds ||
             !IsFinite( vecSize ) || !IsFinite( vecBase ) || vecSize.dblX <= 0 || vecSize.dblY <= 0 || vecSize.dblZ == 0 )
            return false;

        auto Frame = *m_Overlay.DraftFrame;
        auto Local = *m_Overlay.GridBounds;
        Local.vecMins.dblZ = 0;
        Frame.vecOffset = Frame.vecOffset + ( vecBase - Frame.Apply( Local.vecMins ) );
        Local = Between( Local.vecMins, Local.vecMins + vecSize );

        const auto Bounds = ViewState_t::TransformBounds( Local, Frame );

        if ( !ConstructionPointValid( Bounds.vecMins, m_dblWorldLimit ) || !ConstructionPointValid( Bounds.vecMaxs, m_dblWorldLimit ) ||
             !FitsConstructionFace( Local, Frame ) )
            return false;

        const auto Previous = m_Overlay;
        m_Overlay.DraftFrame = Frame;
        m_Overlay.GridBounds = Local;
        m_Overlay.Bounds = Bounds;

        if ( !PrimitiveBrushes() )
        {
            m_Overlay = Previous;

            return false;
        }

        m_Gesture->Bounds = Local;
        m_Gesture->vecPressWorld = vecBase;
        m_Gesture->dblStartHeight = vecSize.dblZ;
        m_Overlay.BlockSnap.reset();

        emit changed();

        return true;
    }

    bool BrushEditing::ConfirmDimensions()
    {
        return DrawingCameraBlock() && !PointerDown() && AcceptDraft( *m_Gesture->pView, false );
    }

    void BrushEditing::PauseCameraDraft()
    {
        if ( DrawingCameraBlock() )
            m_Gesture->bRebaseBlock = true;

        if ( m_Model && m_Model->bDragging )
            m_Model->bRebase = true;
    }

    void BrushEditing::ReanchorBlockHeight( const ViewState_t &View, QSize Size, QPointF Pixel )
    {
        if ( !DrawingCameraBlock() || m_Gesture->pView != &View || m_Gesture->ActionValue != Action::BlockHeight || !m_Overlay.GridBounds )
            return;

        auto &Gesture = *m_Gesture;
        const auto &Frame = *m_Overlay.DraftFrame;
        Gesture.dblStartHeight = m_Overlay.GridBounds->vecMins.dblZ + m_Overlay.GridBounds->vecMaxs.dblZ;
        Gesture.bRebaseBlock = false;
        Gesture.PressPixel = Pixel;
        Gesture.HeightPerPixel = View.BlockHeightPerPixel( Pixel, Size, Gesture.vecPressWorld, Frame.vecZAxis );
    }

    void BrushEditing::SnapAdjacentCorners( const ViewState_t &View, QSize Size, Vec3 vecRaw, Vec3 &vecCorner, Qt::KeyboardModifiers Modifiers )
    {
        if ( !View.Preferences.bSnapToVertex || GestureActive( "drag.snap", Modifiers ) )
            return;

        const auto &Frame = *m_Overlay.DraftFrame;
        const auto Inverse = ViewState_t::WorldToGrid( Frame );
        const Plane_t Plane{ Frame.vecZAxis, Dot( Frame.vecZAxis, Frame.vecOffset ) };
        const auto vecStart = m_Gesture->Bounds.vecMins;

        for ( auto pAxis : { &Vec3::dblX, &Vec3::dblY } )
        {
            auto vecAdjacent = vecStart;
            vecAdjacent.*pAxis = vecRaw.*pAxis;
            const auto Pixel = View.HandleScreenPosition( Frame.Apply( vecAdjacent ), Size );

            if ( !Pixel || !QRectF( QPointF{}, Size ).contains( *Pixel ) )
                continue;

            const auto Target = CameraPlaneSnap( View, Size, *Pixel, Modifiers, Plane );

            if ( !Target || Target->bEdge )
                continue;

            const auto vecVertex = Inverse.Apply( Target->vecPosition );
            vecAdjacent.*pAxis = vecVertex.*pAxis;

            if ( Dot( vecAdjacent - vecVertex, vecAdjacent - vecVertex ) > 1e-10 || std::abs( vecAdjacent.*pAxis - vecStart.*pAxis ) < 1e-6 )
                continue;

            vecCorner.*pAxis = vecAdjacent.*pAxis;
            m_Overlay.BlockSnap = Target;
        }
    }

    double BrushEditing::ConstructionCoordinate( double dblValue, const ViewState_t &View, Qt::KeyboardModifiers Modifiers ) const
    {
        if ( !m_ConstructionSettings.bSurfaceGrid || !View.bSnapEnabled || GestureActive( "drag.snap", Modifiers ) )
            return Aligned( dblValue, View, Modifiers );

        const double dblStep = m_ConstructionSettings.dblSurfaceStep;

        return std::round( dblValue / dblStep ) * dblStep;
    }

    bool BrushEditing::FitsConstructionFace( const Bounds_t &Local, const BrushTransform_t &Frame ) const
    {
        if ( !m_ConstructionSettings.bLimitFace || !m_ConstructionFace )
            return true;

        const auto *pBrush = m_Document.FindBrush( m_ConstructionFace->Brush );

        if ( !pBrush )
            return false;

        for ( double X : { Local.vecMins.dblX, Local.vecMaxs.dblX } )
        {
            for ( double Y : { Local.vecMins.dblY, Local.vecMaxs.dblY } )
            {
                const auto vecCorner = Frame.Apply( { X, Y, 0 } );

                for ( const auto &Face : pBrush->Faces() )
                {
                    if ( Dot( vecCorner, Face.Plane.vecNormal ) > Face.Plane.dblDistance + 0.001 )
                        return false;
                }
            }
        }

        return true;
    }

    double BrushEditing::BlockHeight( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers )
    {
        const auto &Gesture = *m_Gesture;

        if ( Pixel == Gesture.PressPixel )
            return Gesture.dblStartHeight;

        const double dblRaw = Gesture.dblStartHeight + QPointF::dotProduct( Pixel - Gesture.PressPixel, Gesture.HeightPerPixel );
        double dblHeight = ConstructionCoordinate( dblRaw, View, Modifiers );

        if ( !std::isfinite( dblRaw ) || ( !View.Preferences.bSnapToVertex && !View.Preferences.bSnapToEdge && !m_ConstructionSettings.bMidpoints && !m_ConstructionSettings.bFaces ) || GestureActive( "drag.snap", Modifiers ) )
            return dblHeight;

        // Peter: Bound attraction along the normal too, so looking down an edge cannot snap to a distant vertex.
        const auto &Frame = *m_Overlay.DraftFrame;
        const auto &Bounds = Gesture.Bounds;
        double dblBest = SNAP_RADIUS * std::hypot( Gesture.HeightPerPixel.x(), Gesture.HeightPerPixel.y() );

        for ( double dblX : { Bounds.vecMins.dblX, Bounds.vecMaxs.dblX } )
        {
            for ( double dblY : { Bounds.vecMins.dblY, Bounds.vecMaxs.dblY } )
            {
                const auto vecEnd = Frame.Apply( { dblX, dblY, dblRaw } );
                const auto Screen = View.HandleScreenPosition( vecEnd, Size );

                if ( !Screen || !QRectF( QPointF{}, Size ).contains( *Screen ) )
                    continue;

                const auto vecRange = Frame.vecZAxis * dblBest;
                auto Search = Between( vecEnd - vecRange, vecEnd + vecRange );
                constexpr Vec3 PADDING{ 1e-5, 1e-5, 1e-5 };
                Search.vecMins = Search.vecMins - PADDING;
                Search.vecMaxs = Search.vecMaxs + PADDING;
                auto Target = SnapTarget( View, Size, *Screen, Modifiers, nullptr, &Search );
                bool bCenter = false;
                bool bEdge = false;

                if ( !Target )
                {
                    Target = SnapTarget( View, Size, *Screen, Modifiers, nullptr, &Search, false, true );
                    bCenter = Target.has_value();
                }

                if ( !Target )
                {
                    Target = SnapTarget( View, Size, *Screen, Modifiers, nullptr, &Search, true );
                    bEdge = Target.has_value();
                }

                if ( !Target )
                    continue;

                const auto vecDelta = *Target - vecEnd;
                const double dblAdjust = Dot( vecDelta, Frame.vecZAxis );
                const auto vecSideways = vecDelta - Frame.vecZAxis * dblAdjust;

                if ( Dot( vecSideways, vecSideways ) > 1e-10 || std::abs( dblAdjust ) >= dblBest || ( dblRaw + dblAdjust ) * dblRaw <= 0 )
                    continue;

                dblBest = std::abs( dblAdjust );
                dblHeight = dblRaw + dblAdjust;
                m_Overlay.BlockSnap = BlockSnap_t{ *Target, bEdge, bCenter };
            }
        }

        return dblHeight;
    }

    void BrushEditing::UpdateCameraBlock( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers, bool bLockFootprint )
    {
        auto &Gesture = *m_Gesture;

        if ( Gesture.pView != &View || View.ProjectionValue != Projection::Camera || m_Document.Version() != Gesture.Version )
        {
            CancelPointerGesture();

            return;
        }

        const bool bFirst = !m_Overlay.DraftFrame;
        const bool bInside = InsideViewport( Pixel, Size );

        if ( !bInside && !bLockFootprint )
        {
            if ( bFirst )
                CancelPointerGesture();
            else if ( Gesture.ActionValue == Action::BlockHeight )
                Gesture.bRebaseBlock = true;

            return;
        }

        if ( bFirst )
        {
            std::optional<FaceID_t> Face;
            m_Overlay.DraftFrame = BlockFrame( View, Size, Pixel, Modifiers, Face );
            m_ConstructionFace = Face;

            if ( !Face && m_Workplane && m_Document.FindBrush( m_Workplane->Face.Brush ) && m_Workplane->Basis == *m_Overlay.DraftFrame )
                m_ConstructionFace = m_Workplane->Face;
            m_BlockFace.reset();
        }

        auto &Basis = *m_Overlay.DraftFrame;
        auto Local = Gesture.Bounds;
        bool bValid = true;

        // Peter: Keep the last world corner under a virtual cursor when resuming from camera navigation.
        if ( Gesture.bRebaseBlock && !bLockFootprint )
        {
            if ( Gesture.ActionValue == Action::BlockHeight )
                ReanchorBlockHeight( View, Size, Pixel );
            else if ( const auto Screen = View.HandleScreenPosition( Gesture.vecPressWorld, Size ) )
                Gesture.BlockGrabOffset = *Screen - Pixel;
            else
                return;

            Gesture.bRebaseBlock = false;
            Gesture.PressPixel = Pixel;
            Gesture.Modifiers = Modifiers;

            return;
        }

        if ( Gesture.ActionValue == Action::BlockFootprint )
        {
            const bool bKeep = bLockFootprint && ( !bInside || Gesture.bRebaseBlock ||
                                                   ( Pixel.toPoint() == Gesture.PressPixel.toPoint() && Modifiers == Gesture.Modifiers ) );
            const auto Cursor = Pixel + Gesture.BlockGrabOffset;
            const auto Hit = bKeep ? std::nullopt : View.BlockPlaneHit( Cursor, Size, Basis );

            // Peter: A missing ray cannot replace a drawn corner. A projected zero-area footprint still replaces it.
            if ( !Hit )
            {
                if ( !bFirst && !bLockFootprint )
                    return;

                bValid = m_Overlay.GridBounds.has_value();

                if ( bValid )
                    Local = *m_Overlay.GridBounds;
            }
            else
            {
                m_Overlay.BlockSnap.reset();
                const auto Snap = CameraPlaneSnap( View, Size, Cursor, Modifiers, { Basis.vecZAxis, Dot( Basis.vecZAxis, Basis.vecOffset ) }, bFirst );

                if ( bFirst && Snap && m_ConstructionSettings.Space == SnapSpace::Spatial )
                    Basis.vecOffset = Basis.vecOffset + Basis.vecZAxis * Dot( Snap->vecPosition - Basis.vecOffset, Basis.vecZAxis );

                const auto vecPoint = ViewState_t::WorldToGrid( Basis ).Apply( Snap ? Snap->vecPosition : *Hit );
                Vec3 vecCorner{ vecPoint.dblX, vecPoint.dblY, 0 };

                if ( !Snap )
                {
                    vecCorner.dblX = ConstructionCoordinate( vecPoint.dblX, View, Modifiers );
                    vecCorner.dblY = ConstructionCoordinate( vecPoint.dblY, View, Modifiers );

                    if ( !bFirst )
                        SnapAdjacentCorners( View, Size, vecPoint, vecCorner, Modifiers );
                }
                else if ( !bLockFootprint )
                {
                    m_Overlay.BlockSnap = Snap;
                }

                if ( bFirst )
                    Gesture.Bounds.vecMins = vecCorner;

                if ( !bFirst && GestureActive( "drag.square", Modifiers ) )
                {
                    const auto vecDelta = vecCorner - Gesture.Bounds.vecMins;
                    const double dblSide = std::max( std::abs( vecDelta.dblX ), std::abs( vecDelta.dblY ) );
                    vecCorner = Gesture.Bounds.vecMins + Vec3{ std::copysign( dblSide, vecDelta.dblX ), std::copysign( dblSide, vecDelta.dblY ), 0 };
                    m_Overlay.BlockSnap.reset();
                }

                Local = Between( Gesture.Bounds.vecMins, vecCorner );

                Gesture.vecPressWorld = Basis.Apply( vecCorner );
                Gesture.PressPixel = Pixel;
                Gesture.Modifiers = Modifiers;
            }
        }
        else
        {
            m_Overlay.BlockSnap.reset();
            const double dblHeight = BlockHeight( View, Size, Pixel, Modifiers );
            bValid = std::isfinite( dblHeight );
            Local.vecMins.dblZ = std::min( 0.0, dblHeight );
            Local.vecMaxs.dblZ = std::max( 0.0, dblHeight );
        }

        if ( bValid && !FitsConstructionFace( Local, Basis ) )
            bValid = false;

        if ( bLockFootprint )
            bValid = bValid && Local.vecMins.dblX < Local.vecMaxs.dblX && Local.vecMins.dblY < Local.vecMaxs.dblY;

        if ( !bValid && ( bFirst || bLockFootprint ) )
        {
            CancelPointerGesture();

            return;
        }

        if ( bLockFootprint )
        {
            m_Overlay.BlockSnap.reset();
            Gesture.Bounds = Local;
            Gesture.ActionValue = Action::BlockHeight;
            Gesture.bRebaseBlock = !bInside;

            if ( bInside )
            {
                Gesture.HeightPerPixel = View.BlockHeightPerPixel( Pixel, Size, Gesture.vecPressWorld, Basis.vecZAxis );
                Gesture.PressPixel = Pixel;
            }
        }

        m_Overlay.GridBounds = bValid ? std::optional( Local ) : std::nullopt;
        m_Overlay.Bounds = bValid ? std::optional( ViewState_t::TransformBounds( Local, Basis ) ) : std::nullopt;
        m_Overlay.bDragging = Gesture.ActionValue == Action::BlockFootprint;

        emit changed( m_BlockShape != BlockShape::Block );
    }

    bool BrushEditing::DrawingPolygon() const
    {
        return !m_PolygonNodes.empty() && !m_Overlay.Bounds;
    }

    void BrushEditing::PlacePolygonNode( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers, bool bPreview )
    {
        if ( View.ProjectionValue == Projection::Camera && ( !m_bWorldBuilding || !View.Preferences.bWorldBuilding || !InsideViewport( Pixel, Size ) ) )
            return;

        const bool bFirst = m_PolygonNodes.empty();
        const bool bCamera = View.ProjectionValue == Projection::Camera;
        ViewState_t Plane;
        Plane.ProjectionValue = bFirst ? ( bCamera ? Projection::Top : View.ProjectionValue ) : m_PrimitiveProjection;
        Plane.OrthoWorkplane = bFirst ? View.OrthoWorkplane : m_Overlay.DraftFrame;
        const auto Frame = Axes( Plane.ProjectionValue );
        double dblDepth = 0;
        double dblTop = 64;

        if ( bFirst && bCamera )
        {
            if ( m_Workplane )
                Plane.OrthoWorkplane = m_Workplane->Basis;
            else if ( !m_ConstructionSettings.bLocked && m_ConstructionSettings.bAutoGrid )
            {
                const auto Hit = View.PickFace( m_Document, Pixel, Size );

                if ( Hit && !Hit->BrushPose )
                {
                    const auto Surface = SurfaceWorkplane_t::FromFace( m_Document, *Hit );

                    if ( !Surface )
                    {
                        emit polygonNotice( tr( "Polygon - choose another face or start in a 2D view." ) );

                        return;
                    }

                    Plane.OrthoWorkplane = Surface->Basis;
                }
            }

            if ( !Plane.OrthoWorkplane )
                Plane.OrthoWorkplane = BrushTransform_t{};
        }
        else if ( bFirst )
        {
            const auto Bounds = BlockDepth( View, PointAt( View, Size, Pixel ), Modifiers );
            dblDepth = Bounds.vecMins.*Frame.pDepth;
            dblTop = Bounds.vecMaxs.*Frame.pDepth;
        }
        else
        {
            dblDepth = m_PolygonNodes.front().*Frame.pDepth;
        }

        Vec3 vecBase{};
        vecBase.*Frame.pDepth = dblDepth;
        Vec3 vecNormal{};
        vecNormal.*Frame.pDepth = 1;
        vecNormal = Plane.GridPosition( vecNormal ) - Plane.GridPosition( {} );
        const Plane_t Footprint{ vecNormal, Dot( vecNormal, Plane.GridPosition( vecBase ) ) };
        const auto Hit = View.IntersectPlane( Pixel, Size, Footprint );

        if ( !Hit )
        {
            if ( !bPreview )
                emit polygonNotice( tr( "Polygon - the cursor misses the drawing plane. Change the camera angle or use a 2D view facing the plane." ) );

            return;
        }

        std::optional<Vec3> Target;

        if ( bCamera )
        {
            if ( const auto Snap = CameraPlaneSnap( View, Size, Pixel, Modifiers, Footprint, bFirst ) )
            {
                Target = Snap->vecPosition;

                if ( bFirst && m_ConstructionSettings.Space == SnapSpace::Spatial )
                    Plane.OrthoWorkplane->vecOffset = Plane.OrthoWorkplane->vecOffset + vecNormal * ( Dot( *Target, vecNormal ) - Footprint.dblDistance );
            }
        }
        else
            Target = SnapTarget( View, Size, Pixel, Modifiers );

        auto vecPoint = Plane.GridCoordinates( Target.value_or( *Hit ) );
        vecPoint.*Frame.pDepth = dblDepth;

        if ( !Target )
            for ( auto pAxis : { Frame.pRight, Frame.pUp } )
                vecPoint.*pAxis = bCamera ? ConstructionCoordinate( vecPoint.*pAxis, View, Modifiers ) : Aligned( vecPoint.*pAxis, View, Modifiers );

        if ( m_PolygonNodes.size() >= 3 )
        {
            const auto Start = View.HandleScreenPosition( Plane.GridPosition( m_PolygonNodes.front() ), Size );

            if ( Start && ( *Start - Pixel ).manhattanLength() <= 7 )
                vecPoint = m_PolygonNodes.front();
        }

        if ( bPreview )
        {
            if ( m_PolygonCursor != vecPoint )
            {
                m_PolygonCursor = vecPoint;
                emit changed();
            }

            return;
        }

        if ( bFirst )
        {
            m_Overlay = {};
            m_Overlay.KindValue = OverlayKind::Block;
            m_Overlay.DraftFrame = Plane.OrthoWorkplane;
            m_PrimitiveProjection = Plane.ProjectionValue;
            m_bCameraPolygon = bCamera;
            m_dblPolygonTop = dblTop;
        }
        else if ( vecPoint == m_PolygonNodes.front() )
        {
            ClosePolygon( View, Size, Pixel );

            return;
        }

        if ( m_PolygonNodes.size() >= CBrush::MAX_FACES - 2 )
        {
            emit polygonNotice( tr( "Polygon - corner limit reached. Press %1 to build or %2 to remove a corner." ).arg( ShortcutLabel( "viewport.confirm" ), ShortcutLabel( "block.undoCorner" ) ) );

            return;
        }

        if ( std::find( m_PolygonNodes.begin(), m_PolygonNodes.end(), vecPoint ) != m_PolygonNodes.end() )
        {
            emit polygonNotice( tr( "Polygon - that corner already exists. Choose a different point or hold %1 to bypass snapping." ).arg( ShortcutLabel( "drag.snap" ) ) );

            return;
        }

        m_PolygonNodes.push_back( vecPoint );
        m_PolygonCursor.reset();
        emit changed();
    }

    bool BrushEditing::ClosePolygon( const ViewState_t &View, QSize Size, QPointF Pixel )
    {
        if ( !DrawingPolygon() )
            return false;

        if ( m_PolygonNodes.size() < 3 )
        {
            emit polygonNotice( tr( "Polygon - click at least three different corners, then press %1." ).arg( ShortcutLabel( "viewport.confirm" ) ) );

            return false;
        }

        std::optional<Bounds_t> Bounds;

        for ( auto vecPoint : m_PolygonNodes )
            Include( Bounds, vecPoint );

        const auto Frame = Axes( m_PrimitiveProjection );
        Bounds->vecMaxs.*Frame.pDepth = m_dblPolygonTop;

        for ( auto pAxis : { Frame.pRight, Frame.pUp } )
            if ( Bounds->vecMins.*pAxis == Bounds->vecMaxs.*pAxis )
                Bounds->vecMaxs.*pAxis += View.SnapStep();

        ViewState_t Plane;
        Plane.OrthoWorkplane = m_Overlay.DraftFrame;
        m_Overlay.Bounds = Plane.WorldBounds( *Bounds );

        if ( m_Overlay.DraftFrame )
            m_Overlay.GridBounds = Bounds;

        if ( m_bCameraPolygon && View.ProjectionValue == Projection::Camera && !Size.isEmpty() && m_Overlay.DraftFrame )
        {
            Gesture_t Gesture;
            Gesture.pView = &View;
            Gesture.Target = OverlayKind::Block;
            Gesture.ActionValue = Action::BlockHeight;
            Gesture.Version = m_Document.Version();
            Gesture.Bounds = *Bounds;
            Gesture.vecPressWorld = Plane.GridPosition( m_PolygonNodes.front() );
            Gesture.PreviousBlockReference = m_BlockReference;
            Gesture.PreviousPrimitiveProjection = m_PrimitiveProjection;
            Gesture.nPreviousRockSeed = m_nRockSeed;
            m_Gesture = std::move( Gesture );
            m_ConstructionFace.reset();
            ReanchorBlockHeight( View, Size, Pixel );
        }

        m_PolygonCursor.reset();
        emit changed();

        if ( !m_strGeometryDetail.isEmpty() )
            emit polygonNotice( m_strGeometryDetail );

        return true;
    }

    void BrushEditing::RemovePolygonNode()
    {
        if ( m_PolygonNodes.empty() || PointerDown() )
            return;

        if ( DrawingCameraBlock() )
            m_Gesture.reset();

        if ( DrawingPolygon() )
            m_PolygonNodes.pop_back();

        if ( m_PolygonNodes.empty() )
        {
            Cancel();

            return;
        }

        m_Overlay.Bounds.reset();
        m_Overlay.GridBounds.reset();
        m_PolygonCursor.reset();
        emit changed();
    }

    void BrushEditing::SetGizmoMode( GizmoMode Mode )
    {
        if ( !m_bWorldBuilding || Mode == m_GizmoMode || ( Mode == GizmoMode::Pivot && !HasObjectSelection() ) )
            return;

        if ( ActiveGizmo() != GizmoHandle::None )
            CancelPointerGesture();

        m_GizmoMode = Mode;

        if ( Mode == GizmoMode::Pivot )
            SetPivotEditing( true );
        else
            emit changed( false );
    }

    GizmoHandle BrushEditing::ActiveGizmo() const
    {
        return m_Gesture ? m_Gesture->Gizmo : GizmoHandle::None;
    }

    std::optional<Bounds_t> BrushEditing::LocalSelectionBounds( const BrushTransform_t &Basis ) const
    {
        const auto Inverse = ViewState_t::WorldToGrid( Basis );
        auto Local = SelectedBrushBounds( true, &Inverse );

        for ( auto ID : m_PointSelection )
        {
            if ( const auto *pEntity = m_Document.FindEntity( ID ) )
            {
                const auto Box = ViewState_t::TransformBounds( PointBounds( *pEntity ), Inverse );
                Include( Local, Box.vecMins );
                Include( Local, Box.vecMaxs );
            }
        }

        return Local;
    }

    BrushTransform_t BrushEditing::GizmoBasis() const
    {
        if ( ActiveGizmo() != GizmoHandle::None )
            return m_Gesture->Basis;

        const auto Active = m_BlockReference.Member;
        const auto pPoint = Active ? std::get_if<EntityId>( &*Active ) : nullptr;
        const auto pID = Active ? std::get_if<ObjectID_t>( &*Active ) : nullptr;

        if ( !m_PointSelection.empty() && ( m_Selection.empty() || ( pPoint && m_PointSelection.contains( *pPoint ) ) ) )
        {
            const auto ID = pPoint && m_PointSelection.contains( *pPoint ) ? *pPoint : *m_PointSelection.begin();

            if ( const auto *pEntity = m_Document.FindEntity( ID ) )
                return EntityBasis( *pEntity );
        }

        if ( m_Selection.empty() )
            return {};

        const auto ID = pID && m_Selection.contains( *pID ) ? *pID : *m_Selection.begin();
        const auto *pBrush = m_Document.FindBrush( ID );

        if ( !pBrush )
            return {};

        // Peter: Face order survives transforms. The first independent normals follow the original box axes.
        const auto vecX = pBrush->Faces().front().Plane.vecNormal * -1;

        for ( const auto &Face : pBrush->Faces() )
        {
            const auto vecCross = Cross( Face.Plane.vecNormal, vecX );
            const double dblLength = std::sqrt( Dot( vecCross, vecCross ) );

            if ( dblLength > 1e-5 )
            {
                const auto vecZ = vecCross * ( 1.0 / dblLength );

                return { vecX, Cross( vecZ, vecX ), vecZ, {} };
            }
        }

        return {};
    }

    std::array<bool, 4> BrushEditing::ScaleHandles( Vec3 vecPivot, const BrushTransform_t &Basis ) const
    {
        if ( !m_Selection.empty() )
            return { true, true, true, true };

        // Peter: Axis handles can move point origins but cannot stretch a scalar model or sprite.
        std::array<bool, 4> Handles{};

        for ( auto ID : m_PointSelection )
        {
            const auto *pEntity = m_Document.FindEntity( ID );
            const auto Origin = pEntity ? EntityOrigin( *pEntity ) : std::nullopt;

            if ( !Origin )
                continue;

            const auto vecOffset = *Origin - vecPivot;
            Handles[0] |= std::abs( Dot( vecOffset, Basis.vecXAxis ) ) > 1e-7;
            Handles[1] |= std::abs( Dot( vecOffset, Basis.vecYAxis ) ) > 1e-7;
            Handles[2] |= std::abs( Dot( vecOffset, Basis.vecZAxis ) ) > 1e-7;
            Handles[3] |= *Origin != vecPivot || CanScalePoint( *pEntity );
        }

        return Handles;
    }

    bool BrushEditing::BeginGizmo( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers )
    {
        if ( !m_bWorldBuilding || !View.Preferences.bWorldBuilding || m_Tool != ViewTool::Selection || PointerDown() || m_bPickingWorkplane || !View.Overlay.GizmoPivot )
            return false;

        Gesture_t Gesture;
        if ( GestureActive( "drag.toggle", Modifiers ) && View.ShowBounds() )
            return false;

        const auto Grip = View.EditHandleAt( Pixel, Size );

        if ( Grip )
        {
            Gesture.Bounds = View.Overlay.GridBounds.value_or( *View.Overlay.Bounds );
            Gesture.Handle = *Grip;
            Gesture.Gizmo = GizmoHandle::Bounds;
            Gesture.DragPlane = Grip->Face->Plane;
            Gesture.ActionValue = m_CameraHandles == HandleMode::Rotate  ? Action::Rotate
                                  : m_CameraHandles == HandleMode::Shear ? Action::Shear
                                                                         : Action::Resize;
        }
        else
        {
            const auto Handle = View.GizmoHandleAt( m_Document, Pixel, Size );

            if ( !Handle )
                return false;

            Gesture.Gizmo = Handle->Kind;
            Gesture.DragPlane = Handle->DragPlane;
            Gesture.vecAllowed = Handle->vecAllowed;
            Gesture.RotationPerPixel = Handle->RotationPerPixel;
            Gesture.ActionValue = m_GizmoMode == GizmoMode::Rotate ? Action::Rotate : Action::Move;
        }

        auto Hit = Gesture.RotationPerPixel.isNull() ? View.GizmoHit( Pixel, Size, Gesture.DragPlane ) : View.Overlay.GizmoPivot;

        if ( !Hit && Grip && Gesture.ActionValue != Action::Rotate )
        {
            // Peter: An end-on grip still has a useful screen drag when its editing plane is edge-on.
            const auto Forward = View.CameraForward();
            const Vec3 vecNormal{ Forward.x(), Forward.y(), Forward.z() };
            Gesture.DragPlane = { vecNormal, Dot( vecNormal, Grip->vecPosition ) };
            Hit = View.GizmoHit( Pixel, Size, Gesture.DragPlane );
        }

        if ( !Hit )
            return false;

        ClearHitCycle();
        Gesture.pView = &View;
        Gesture.Version = m_Document.Version();
        Gesture.Target = OverlayKind::Selection;
        Gesture.Modifiers = Modifiers;
        Gesture.vecDragPivot = *View.Overlay.GizmoPivot;

        if ( !Grip || View.Overlay.GridBounds )
            Gesture.Basis = View.Overlay.GizmoBasis;

        if ( Gesture.Gizmo != GizmoHandle::Bounds && m_GizmoMode == GizmoMode::Pivot )
        {
            Gesture.ActionValue = Action::Pivot;
            Gesture.PreviewPivot = m_CustomPivot;
        }
        else if ( Gesture.Gizmo != GizmoHandle::Bounds && m_GizmoMode == GizmoMode::Scale )
        {
            const auto Bounds = Gesture.Basis == BrushTransform_t{} ? SelectionBounds() : LocalSelectionBounds( Gesture.Basis );

            if ( !Bounds )
                return false;

            Gesture.ActionValue = Action::Resize;
            const auto Inverse = ViewState_t::WorldToGrid( Gesture.Basis );
            Gesture.Bounds = *Bounds;

            for ( auto pAxis : { &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ } )
            {
                if ( Gesture.vecAllowed.*pAxis == 0 )
                    continue;

                const double dblPivot = Inverse.Apply( Gesture.vecDragPivot ).*pAxis;
                Gesture.dblReferenceSpan = std::max( { Gesture.dblReferenceSpan, std::abs( dblPivot - Gesture.Bounds.vecMins.*pAxis ),
                                                       std::abs( Gesture.Bounds.vecMaxs.*pAxis - dblPivot ) } );
            }

            if ( !std::isfinite( Gesture.dblReferenceSpan ) || Gesture.dblReferenceSpan <= 1e-7 )
                return false;
        }
        else if ( Gesture.ActionValue == Action::Rotate && Gesture.RotationPerPixel.isNull() )
        {
            const auto vecRadius = *Hit - Gesture.vecDragPivot;
            const auto vecNormal = Gesture.DragPlane.vecNormal;
            Gesture.PreviousRadius = vecRadius - vecNormal * Dot( vecNormal, vecRadius );

            if ( Dot( *Gesture.PreviousRadius, *Gesture.PreviousRadius ) < 1e-10 )
                return false;
        }

        Gesture.PressPixel = Pixel;
        Gesture.vecPressWorld = *Hit;
        Gesture.PreviousOverlay = m_Overlay;
        Gesture.PreviousSelection = m_Selection;
        Gesture.PreviousBlockReference = m_BlockReference;
        m_Overlay.Grip = Grip;
        m_Overlay.DragFace = Gesture.Handle.Face;
        m_Gesture = std::move( Gesture );

        emit changed( false );

        return true;
    }

    void BrushEditing::ReanchorGizmo( const ViewState_t &View, QSize Size, QPointF Pixel )
    {
        if ( ActiveGizmo() == GizmoHandle::None || m_Gesture->pView != &View || m_Gesture->Gizmo == GizmoHandle::Uniform || !m_Gesture->RotationPerPixel.isNull() )
            return;

        auto &Gesture = *m_Gesture;
        const auto Hit = InsideViewport( Pixel, Size ) ? View.GizmoHit( Pixel, Size, Gesture.DragPlane ) : std::nullopt;
        Gesture.bReanchorGizmo = !Hit;

        if ( !Hit )
            return;

        // Peter: Camera travel changes the ray at a stationary cursor. Keep the unsnapped drag distance or turn.
        if ( Gesture.ActionValue == Action::Rotate )
        {
            Gesture.PreviousRadius.reset();
            UpdateRingRotation( View, Size, Pixel, *Hit, false );
        }
        else
        {
            Gesture.vecPressWorld = *Hit - Gesture.vecGizmoMotion;
        }
    }

    void BrushEditing::UpdateGizmoScale( const ViewState_t &View, QPointF Pixel, Vec3 vecHit, Qt::KeyboardModifiers Modifiers )
    {
        auto &Gesture = *m_Gesture;
        constexpr double PIXELS_PER_DOUBLING = 90;
        constexpr double MAX_FACTOR = 1024;

        const double dblSpan = Gesture.dblReferenceSpan;
        double dblChange = Dot( vecHit - Gesture.vecPressWorld, Gesture.Basis.Apply( Gesture.vecAllowed ) );

        if ( Gesture.Gizmo == GizmoHandle::Uniform )
        {
            const double dblSteps = ( Gesture.PressPixel.y() - Pixel.y() ) / PIXELS_PER_DOUBLING;

            if ( !std::isfinite( dblSteps ) || dblSteps > std::log2( MAX_FACTOR ) )
            {
                Gesture.bGizmoSampleValid = false;

                return;
            }

            dblChange = dblSpan * ( std::exp2( dblSteps ) - 1 );
        }

        if ( View.bSnapEnabled )
            dblChange = Aligned( dblChange, View, Modifiers );

        const double dblFactor = 1 + dblChange / dblSpan;

        if ( !std::isfinite( dblFactor ) || dblFactor <= 1e-7 || dblFactor > MAX_FACTOR )
        {
            Gesture.bGizmoSampleValid = false;

            return;
        }

        const auto vecFactors = Vec3{ 1, 1, 1 } + Gesture.vecAllowed * ( dblFactor - 1 );
        const auto Scale = dblFactor == 1 ? BrushTransform_t{} : ViewState_t::WorldToGrid( Gesture.Basis ).Then( BrushTransform_t::Scaling( vecFactors ) ).Then( Gesture.Basis ).Around( Gesture.vecDragPivot );

        const auto PointHandle = Gesture.Gizmo == GizmoHandle::Uniform ? std::optional{ HandleMode::Resize } : std::nullopt;
        PreviewGizmoTransform( Scale, true, PointHandle );
    }

    void BrushEditing::PreviewGizmoTransform( const BrushTransform_t &Transform, bool bScaling, std::optional<HandleMode> PointHandle )
    {
        auto &Gesture = *m_Gesture;

        if ( m_Overlay.Transform == Transform && ( Gesture.PendingEdit || Transform == BrushTransform_t{} ) )
            return;

        const bool bLock = bScaling ? m_bScaleTextureLock : m_bTextureLock;

        // Peter: Stage the whole selection before publishing a preview. Release consumes this exact edit.
        if ( Transform == BrushTransform_t{} )
            Gesture.PendingEdit.reset();
        else
        {
            auto Edit = m_Document.BeginEdit();

            if ( !StageSelectionTransform( Edit, Transform, bLock, bScaling && bLock, PointHandle ) )
            {
                // Peter: Keep the outline visible, but don't leave a previous edit available for release.
                Gesture.PendingEdit.reset();
                Gesture.bGizmoSampleValid = false;

                return;
            }

            Gesture.PendingEdit = std::move( Edit );
        }

        m_Overlay.bScaleTextureLock = m_bScaleTextureLock;
        m_Overlay.Transform = Transform;
        m_Overlay.Bounds = ObjectBounds( true, &Transform );
        m_Overlay.bDragging = true;

        emit changed();
    }

    void BrushEditing::UpdateRingRotation( const ViewState_t &View, QSize Size, QPointF Pixel, Vec3 vecHit, bool bSnap )
    {
        auto &Gesture = *m_Gesture;
        const auto vecNormal = Gesture.DragPlane.vecNormal;
        const auto vecPivot = Gesture.vecDragPivot + vecNormal * ( Gesture.DragPlane.dblDistance - Dot( Gesture.vecDragPivot, vecNormal ) );
        const auto Center = View.HandleScreenPosition( vecPivot, Size );

        // Peter: Crossing the centre has no well-defined direction. Resume from the next usable radius.
        if ( !Center || QLineF( *Center, Pixel ).length() < 8 )
        {
            Gesture.PreviousRadius.reset();

            return;
        }

        const auto vecRadius = vecHit - vecPivot;

        if ( !Gesture.PreviousRadius )
        {
            Gesture.PreviousRadius = vecRadius;

            return;
        }

        // Peter: The signed angle between samples unwraps the turn without rotating a previously transformed solid.
        const auto vecPrevious = *Gesture.PreviousRadius;
        const double dblSine = Dot( vecNormal, Cross( vecPrevious, vecRadius ) );
        const double dblCosine = Dot( vecPrevious, vecRadius );
        Gesture.PreviousRadius = vecRadius;
        Gesture.dblTotalAngle += std::atan2( dblSine, dblCosine ) * 180.0 / std::numbers::pi;

        PreviewRotation( bSnap );
    }

    void BrushEditing::PreviewRotation( bool bSnap )
    {
        auto &Gesture = *m_Gesture;

        if ( !std::isfinite( Gesture.dblTotalAngle ) )
        {
            Cancel();

            return;
        }

        double dblAngle = Gesture.dblTotalAngle;

        // Peter: Remove projection roundoff at exact steps before applying the editor's truncation rule.
        const double dblNearest = std::round( dblAngle / 15.0 ) * 15.0;

        if ( std::abs( dblAngle - dblNearest ) < 0.0001 )
            dblAngle = dblNearest;
        else if ( bSnap )
            dblAngle = std::trunc( dblAngle / 15.0 ) * 15.0;

        if ( Gesture.dblEffectiveAngle == dblAngle )
            return;

        Gesture.dblEffectiveAngle = dblAngle;
        const double dblTurn = std::remainder( dblAngle, 360.0 );
        const auto Rotation = Gesture.Gizmo == GizmoHandle::Bounds ? BrushTransform_t::Rotation( Gesture.DragPlane.vecNormal * dblTurn, Gesture.vecDragPivot )
                              : dblTurn == 0                       ? BrushTransform_t{}
                                                                   : ViewState_t::WorldToGrid( Gesture.Basis ).Then( BrushTransform_t::Rotation( Gesture.vecAllowed * dblTurn ) ).Then( Gesture.Basis ).Around( Gesture.vecDragPivot );
        if ( Gesture.Gizmo == GizmoHandle::Bounds )
        {
            PreviewGizmoTransform( Rotation, false, HandleMode::Rotate );

            return;
        }

        m_Overlay.Transform = Rotation;
        m_Overlay.Bounds = ObjectBounds( true, &Rotation );
        m_Overlay.bDragging = true;

        emit changed();
    }

    void BrushEditing::BeginPointDrag( EntityId ID, const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers, bool bSelected )
    {
        if ( m_PointSelection.empty() || PointerDown() )
            return;

        ClearHitCycle();
        Gesture_t Gesture;
        Gesture.pView = &View;
        Gesture.Version = m_Document.Version();
        Gesture.PressPixel = Pixel;
        Gesture.PreviousOverlay = m_Overlay;
        Gesture.PreviousSelection = m_Selection;
        Gesture.PreviousBlockReference = m_BlockReference;
        Gesture.Modifiers = Modifiers;
        if ( bSelected && View.ProjectionValue == Projection::Camera && View.Preferences.bLocalAxes && m_bWorldBuilding )
            RememberBlockReference( ID );

        Gesture.ActionValue = View.ProjectionValue == Projection::Camera ? Action::CameraPick : Action::Move;
        Gesture.Target = OverlayKind::Selection;

        Gesture.bCycleHandles = bSelected && View.ProjectionValue == Projection::Camera && View.Preferences.bWorldBuilding && View.Preferences.bShowHandles && Modifiers == Qt::NoModifier;

        if ( !Gesture.bCycleHandles && m_Selection.size() + m_PointSelection.size() > 1 )
            Gesture.PressedMember = ID;

        if ( Gesture.ActionValue == Action::Move )
        {
            Gesture.vecPressWorld = PointAt( View, Size, Pixel );
            Gesture.Bounds = SelectionGridBounds( View ).value_or( Bounds_t{} );
        }

        m_Gesture = std::move( Gesture );
    }

    bool BrushEditing::Press( ViewTool Tool, const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers )
    {
        const bool bCamera = View.ProjectionValue == Projection::Camera;

        if ( bCamera && ( !m_bWorldBuilding || !View.Preferences.bWorldBuilding ) &&
             ( Tool == ViewTool::Block || Tool == ViewTool::Extrude || Tool == ViewTool::Clip ) )
            return false;

        if ( !CheckVertexScaleVersion() || ( m_VertexScale && PointerDown() ) )
            return false;

        if ( Tool == ViewTool::Clip )
            return GeometryPress( View, Size, Pixel, Modifiers );

        if ( Tool != ViewTool::Selection && Tool != ViewTool::Block && Tool != ViewTool::Vertex && !( bCamera && Tool == ViewTool::Extrude ) )
            return false;

        // Peter: A closed polygon can also be resized by its existing orthographic grips.
        if ( !bCamera && DrawingCameraBlock() && m_BlockShape == BlockShape::Polygon )
            m_Gesture.reset();

        if ( Tool == ViewTool::Block && m_BlockShape == BlockShape::Polygon && ( m_PolygonNodes.empty() || DrawingPolygon() ) )
        {
            PlacePolygonNode( View, Size, Pixel, Modifiers, false );

            return true;
        }

        if ( DrawingCameraBlock() )
        {
            if ( m_Gesture->pView != &View || Tool != ViewTool::Block || Size.isEmpty() || !std::isfinite( Pixel.x() ) || !std::isfinite( Pixel.y() ) )
                CancelPointerGesture();
            else if ( m_Gesture->ActionValue == Action::BlockHeight )
                AcceptDraft( View, false );
            else if ( m_Gesture->bRebaseBlock )
                UpdateCameraBlock( View, Size, Pixel, Modifiers, false );

            return true;
        }

        if ( Tool == ViewTool::Block && bCamera && !UsesCameraFootprint() )
            return false;

        if ( PointerDown() )
            Cancel();

        Gesture_t Gesture;
        Gesture.pView = &View;
        Gesture.Version = m_Document.Version();
        Gesture.PressPixel = Pixel;
        Gesture.PreviousOverlay = m_Overlay;
        Gesture.PreviousOverlay.BlockSnap.reset();
        Gesture.PreviousOverlay.BlockGuide.reset();
        Gesture.PreviousPrimitiveProjection = m_PrimitiveProjection;
        Gesture.nPreviousRockSeed = m_nRockSeed;
        Gesture.PreviousSelection = m_Selection;
        Gesture.PreviousBlockReference = m_BlockReference;
        Gesture.Modifiers = Modifiers;

        if ( Tool == ViewTool::Extrude )
        {
            const auto Hit = View.PickFace( m_Document, Pixel, Size );
            HoverExtrude( Hit );

            if ( !Hit || !m_ExtrudeFace )
                return true;

            const auto &Face = m_Document.FindBrush( Hit->ID.Brush )->Faces()[Hit->ID.iFace];
            Gesture.ActionValue = Action::Extrude;
            Gesture.bExtendBrush = GestureActive( "drag.extend", Modifiers );
            Gesture.DragPlane = Face.Plane;
            Gesture.vecPressWorld = Hit->vecPoint;
            const auto vecNormal = Gesture.DragPlane.vecNormal;
            Gesture.HeightPerPixel = View.BlockHeightPerPixel( Pixel, Size, Gesture.vecPressWorld, vecNormal, vecNormal.dblZ < 0 );
            m_Gesture = std::move( Gesture );

            emit changed( false );

            return true;
        }

        if ( Tool == ViewTool::Block && bCamera )
        {
            ClearHitCycle();
            Gesture.Target = OverlayKind::Block;
            m_PrimitiveProjection = Projection::Top;

            if ( m_BlockShape == BlockShape::Rock )
                m_nRockSeed = QRandomGenerator::global()->generate();

            Gesture.ActionValue = Action::BlockFootprint;
            m_Gesture = std::move( Gesture );
            m_Overlay = {};
            m_Overlay.KindValue = OverlayKind::Block;
            UpdateCameraBlock( View, Size, Pixel, Modifiers, false );

            return true;
        }

        Gesture.vecPressWorld = PointAt( View, Size, Pixel );
        const bool bControl = GestureActive( "drag.toggle", Modifiers );
        const auto Frame = Axes( View.ProjectionValue );
        const bool bEditDraft = ( Tool == ViewTool::Block && m_Overlay.KindValue == OverlayKind::Block ) || ( m_Overlay.KindValue == OverlayKind::Marquee && m_MarqueeProjection == View.ProjectionValue );
        const bool bEditSelection = Tool == ViewTool::Selection && m_Overlay.KindValue == OverlayKind::Selection && !bControl;
        ClearHitCycle();

        if ( !bCamera && ( bEditDraft || bEditSelection ) && m_Overlay.Bounds )
        {
            Gesture.Target = m_Overlay.KindValue;
            Gesture.Bounds = *m_Overlay.Bounds;

            if ( const auto Handle = View.EditHandleAt( Pixel, Size ) )
            {
                if ( bEditSelection && !m_PointSelection.empty() )
                {
                    if ( auto Solids = SelectedBrushBounds( true ) )
                    {
                        for ( const auto ID : m_PointSelection )
                            if ( const auto *pEntity = m_Document.FindEntity( ID ) )
                                if ( const auto Origin = EntityOrigin( *pEntity ) )
                                    Include( Solids, *Origin );

                        Gesture.Bounds = *Solids;
                    }
                    else if ( View.Overlay.Bounds )
                    {
                        Gesture.Bounds = *View.Overlay.Bounds;
                    }
                }

                if ( View.OrthoWorkplane )
                    Gesture.Bounds = View.Overlay.GridBounds.value_or( View.GridBounds( Gesture.Bounds ) );

                Gesture.Handle = *Handle;
                Gesture.ActionValue = m_Overlay.Handles == HandleMode::Rotate  ? Action::Rotate
                                      : m_Overlay.Handles == HandleMode::Shear ? Action::Shear
                                                                               : Action::Resize;

                if ( Gesture.ActionValue == Action::Resize && Gesture.Target != OverlayKind::Marquee )
                    Gesture.ResizeCursor = ResizeDirection( Handle->iHorizontal, Handle->iVertical );

                m_Gesture = std::move( Gesture );

                return true;
            }
        }

        if ( Tool == ViewTool::Vertex && GeometryPress( View, Size, Pixel, Modifiers ) )
            return PointerDown();

        if ( Tool == ViewTool::Vertex && bCamera )
        {
            Gesture.ActionValue = m_bWorldBuilding && View.Preferences.bWorldBuilding ? Action::CameraBox : Action::CameraPick;
            Gesture.Target = OverlayKind::Marquee;
            m_Gesture = std::move( Gesture );

            return true;
        }

        if ( !bCamera && bEditDraft && m_Overlay.Bounds &&
             View.GridRect( View.Overlay.GridBounds.value_or( View.GridBounds( *m_Overlay.Bounds ) ), Size ).contains( Pixel ) )
        {
            if ( View.OrthoWorkplane )
                Gesture.Bounds = View.Overlay.GridBounds.value_or( View.GridBounds( Gesture.Bounds ) );

            Gesture.ActionValue = Action::Move;
            m_Gesture = std::move( Gesture );

            return true;
        }

        Gesture.Target = Tool == ViewTool::Block ? OverlayKind::Block : OverlayKind::Marquee;

        if ( Tool == ViewTool::Selection )
        {
            const bool bInsideSelection = bEditSelection && InsideSelectionBounds( View, Size, Pixel );
            m_Hits = SelectionHits( View, Size, Pixel );
            m_pHitView = &View;
            m_iHitIndex = 0;
            m_bToggleHit = bControl;
            m_HitBase = m_Selection;
            m_HiddenBrushes = View.HiddenBrushes;

            if ( bCamera && m_bWorldBuilding && View.Preferences.bWorldBuilding && m_Hits.empty() )
            {
                Gesture.ActionValue = Action::CameraBox;
                m_Gesture = std::move( Gesture );

                return true;
            }

            if ( bCamera || !m_Hits.empty() || bInsideSelection )
            {
                Gesture.Target = OverlayKind::Selection;
                Gesture.ActionValue = bCamera ? Action::CameraPick : bControl ? Action::Toggle
                                                                              : Action::Move;
                const bool bHitMember = !m_Hits.empty() && m_Selection.contains( m_Hits.front() );

                if ( bHitMember && !bControl && !HasDraft() )
                {
                    RememberBlockReference( m_Hits.front() );
                    Gesture.bCycleHandles = !bCamera || ( View.Preferences.bWorldBuilding && View.Preferences.bShowHandles && Modifiers == Qt::NoModifier );

                    if ( ( !bCamera || !Gesture.bCycleHandles ) && m_Selection.size() + m_PointSelection.size() > 1 )
                        Gesture.PressedMember = m_Hits.front();
                }
                else if ( bInsideSelection && ( GroupBoundsHavePriority() || m_Hits.empty() ) )
                {
                    Gesture.bCycleHandles = true;
                }
                else if ( !m_Hits.empty() )
                {
                    ChooseHit( m_Hits.front() );
                }
                else if ( !bControl )
                {
                    m_Selection.clear();
                    m_bSelectionWasAdditive = false;
                    RestoreSelectionOverlay();
                }
            }

            if ( Gesture.ActionValue == Action::Move )
            {
                Gesture.Bounds = SelectionBounds().value_or( Bounds_t{} );

                if ( View.OrthoWorkplane )
                    Gesture.Bounds = SelectionGridBounds( View ).value_or( View.GridBounds( Gesture.Bounds ) );
            }
        }

        if ( Gesture.Target == OverlayKind::Block && Gesture.ActionValue == Action::Draw )
        {
            Gesture.ResizeCursor = Qt::SizeFDiagCursor;
            if ( m_BlockShape == BlockShape::Polygon )
                return false;

            Gesture.Bounds = BlockDepth( View, Gesture.vecPressWorld, Modifiers );

            if ( const auto Target = SnapTarget( View, Size, Pixel, Modifiers ) )
            {
                Gesture.vecPressWorld = *Target;
                Gesture.bSnappedStart = true;
            }
        }

        if ( Gesture.Target == OverlayKind::Marquee )
        {
            m_MarqueeProjection = View.ProjectionValue;
            m_bMarqueeAdd = bControl;
        }

        m_Gesture = std::move( Gesture );

        emit changed( m_Tool != ViewTool::Vertex );

        return true;
    }

    void BrushEditing::Move( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers )
    {
        if ( !CheckVertexScaleVersion() )
            return;

        if ( m_ClipDrag || m_VertexDrag )
        {
            GeometryMove( View, Size, Pixel, Modifiers );

            return;
        }

        if ( m_Gesture && m_Gesture->ActionValue == Action::Extrude )
        {
            UpdateExtrusion( View, Size, Pixel, Modifiers );

            return;
        }

        if ( DrawingCameraBlock() )
        {
            UpdateCameraBlock( View, Size, Pixel, Modifiers, false );

            return;
        }

        if ( DrawingPolygon() )
        {
            PlacePolygonNode( View, Size, Pixel, Modifiers, true );

            return;
        }

        if ( !m_Gesture || m_Gesture->ActionValue == Action::Toggle )
            return;

        auto &Gesture = *m_Gesture;

        const bool bCamera = View.ProjectionValue == Projection::Camera;

        if ( ( bCamera && ( Gesture.pView != &View || Gesture.Version != m_Document.Version() ) ) ||
             ( Gesture.Gizmo != GizmoHandle::None && ( !bCamera || !m_bWorldBuilding || !View.Preferences.bWorldBuilding ) ) )
        {
            CancelPointerGesture();

            return;
        }

        if ( bCamera && !InsideViewport( Pixel, Size ) )
        {
            if ( Gesture.ActionValue == Action::Rotate )
                Gesture.bReanchorGizmo = true;

            return;
        }

        std::optional<Vec3> GizmoHit;

        if ( Gesture.Gizmo != GizmoHandle::None )
        {
            // Peter: Don't infer an angular change across a gap in the cursor samples.
            if ( Gesture.bReanchorGizmo )
            {
                if ( Gesture.RotationPerPixel.isNull() )
                    ReanchorGizmo( View, Size, Pixel );
                else
                {
                    Gesture.PressPixel = Pixel;
                    Gesture.bReanchorGizmo = false;
                }

                return;
            }

            if ( Gesture.RotationPerPixel.isNull() && Gesture.Gizmo != GizmoHandle::Uniform )
            {
                GizmoHit = View.GizmoHit( Pixel, Size, Gesture.DragPlane );

                if ( !GizmoHit )
                {
                    if ( Gesture.ActionValue == Action::Rotate )
                        Gesture.bReanchorGizmo = true;

                    return;
                }
            }

            if ( GizmoHit )
                Gesture.vecGizmoMotion = *GizmoHit - Gesture.vecPressWorld;

            Gesture.bGizmoSampleValid = true;
        }

        if ( !Gesture.bMoved && ( Pixel - Gesture.PressPixel ).manhattanLength() < 3 )
            return;

        if ( Gesture.ActionValue == Action::CameraBox )
        {
            Gesture.bMoved = true;
            m_Overlay.CameraBox = QRectF( Gesture.PressPixel, Pixel ).normalized();
            m_Overlay.bEnclose = GestureActive( "drag.inside", Modifiers );
            emit changed( false );

            return;
        }

        if ( Gesture.ActionValue == Action::CameraPick )
        {
            if ( !m_bWorldBuilding || !View.Preferences.bWorldBuilding || Gesture.Target != OverlayKind::Selection || GestureActive( "drag.toggle", Gesture.Modifiers ) )
                return;

            const auto Bounds = SelectionBounds();

            if ( !Bounds )
                return;

            ClearHitCycle();
            Gesture.Bounds = *Bounds;
            Gesture.vecAllowed = View.Preferences.AllowedAxes();

            if ( View.Preferences.bLocalAxes && Gesture.vecAllowed != Vec3{ 1, 1, 1 } )
                Gesture.Basis = GizmoBasis();

            Gesture.ActionValue = Action::Move;
        }

        if ( !Gesture.bMoved && Gesture.Target == OverlayKind::Block && Gesture.ActionValue == Action::Draw )
            m_nRockSeed = QRandomGenerator::global()->generate();

        Gesture.bMoved = true;

        const bool bBounds = Gesture.Gizmo == GizmoHandle::Bounds;
        const bool bEditSide = bBounds && Gesture.ActionValue != Action::Rotate;

        if ( View.ProjectionValue == Projection::Camera && !bEditSide && ( Gesture.ActionValue == Action::Move || Gesture.Gizmo != GizmoHandle::None ) )
        {
            Vec3 vecDelta;

            if ( Gesture.Gizmo != GizmoHandle::None )
            {
                if ( !Gesture.RotationPerPixel.isNull() )
                {
                    Gesture.dblTotalAngle += QPointF::dotProduct( Pixel - Gesture.PressPixel, Gesture.RotationPerPixel );
                    Gesture.PressPixel = Pixel;
                    PreviewRotation( View.Preferences.bSnapRotation != GestureActive( "drag.rotate", Modifiers ) );

                    return;
                }

                if ( Gesture.ActionValue == Action::Resize )
                {
                    UpdateGizmoScale( View, Pixel, GizmoHit.value_or( Gesture.vecPressWorld ), Modifiers );

                    return;
                }

                if ( Gesture.ActionValue == Action::Rotate )
                {
                    UpdateRingRotation( View, Size, Pixel, *GizmoHit, View.Preferences.bSnapRotation != GestureActive( "drag.rotate", Modifiers ) );

                    return;
                }

                vecDelta = *GizmoHit - Gesture.vecPressWorld;
            }
            else
            {
                const auto vecAnchor = ( Gesture.Bounds.vecMins + Gesture.Bounds.vecMaxs ) * 0.5;
                vecDelta = View.PointOnHandlePlane( Pixel, Size, vecAnchor ) - View.PointOnHandlePlane( Gesture.PressPixel, Size, vecAnchor );
                if ( GestureActive( "drag.copy", Modifiers ) )
                    Gesture.Modifiers |= Modifiers;
            }

            const bool bPivot = Gesture.ActionValue == Action::Pivot;
            const bool bLocal = Gesture.Basis != BrushTransform_t{} && !bPivot;

            if ( bLocal )
                vecDelta = ViewState_t::WorldToGrid( Gesture.Basis ).Apply( vecDelta );

            auto vecPivot = Gesture.vecDragPivot;

            for ( auto pAxis : { &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ } )
            {
                if ( Gesture.vecAllowed.*pAxis == 0 )
                {
                    vecDelta.*pAxis = 0;

                    continue;
                }

                if ( !bPivot )
                    vecDelta.*pAxis = Aligned( vecDelta.*pAxis, View, Modifiers );

                vecPivot.*pAxis += vecDelta.*pAxis;

                if ( bPivot && View.bSnapEnabled )
                    vecPivot.*pAxis = Aligned( vecPivot.*pAxis, View, Modifiers );
            }

            if ( bLocal )
            {
                vecDelta = Gesture.Basis.Apply( vecDelta );
                vecPivot = Gesture.vecDragPivot + vecDelta;
            }

            if ( Gesture.Gizmo != GizmoHandle::None )
            {
                const auto vecEye = View.vecCameraPosition;
                const auto vecForward = View.CameraForward();

                if ( !IsFinite( vecDelta ) || !View.HandleScreenPosition( vecPivot, Size ) ||
                     Dot( vecPivot - Vec3{ vecEye.x(), vecEye.y(), vecEye.z() }, { vecForward.x(), vecForward.y(), vecForward.z() } ) <= 0 )
                {
                    Gesture.bGizmoSampleValid = false;

                    return;
                }
            }

            if ( bPivot )
            {
                // Peter: Keep the original optional pivot intact until release, including a return to the press point.
                const bool bAtStart = ( Pixel - Gesture.PressPixel ).manhattanLength() < 3 || vecDelta == Vec3{} || vecPivot == Gesture.vecDragPivot;
                Gesture.PreviewPivot = bAtStart ? m_CustomPivot : std::optional{ vecPivot };

                emit changed();

                return;
            }

            PreviewGroupTranslation( vecDelta );

            return;
        }

        const auto Frame = Axes( bEditSide ? m_Overlay.DragFace->View : View.ProjectionValue );
        auto vecStart = View.GridCoordinates( Gesture.vecPressWorld );
        std::optional<Vec3> Target;
        Vec3 vecEnd;

        if ( bEditSide )
        {
            const auto Inverse = ViewState_t::WorldToGrid( Gesture.Basis );
            vecStart = Inverse.Apply( Gesture.Handle.vecPosition );
            vecEnd = vecStart + Inverse.Apply( *GizmoHit - Gesture.vecPressWorld );

            if ( Gesture.DragPlane != Gesture.Handle.Face->Plane )
            {
                // Peter: Follow the visible axis. Perpendicular motion controls the foreshortened one.
                const auto Right = View.RightAxis();
                const auto Up = View.UpAxis();
                const auto vecRight = Inverse.Apply( { Right.x(), Right.y(), Right.z() } );
                const auto vecUp = Inverse.Apply( { Up.x(), Up.y(), Up.z() } );
                auto pVisible = Frame.pRight;
                auto pHidden = Frame.pUp;
                const auto vecNormal = Inverse.Apply( Gesture.DragPlane.vecNormal );

                if ( std::abs( vecNormal.*pVisible ) > std::abs( vecNormal.*pHidden ) )
                    std::swap( pVisible, pHidden );

                const auto vecMotion = Inverse.Apply( *GizmoHit - Gesture.vecPressWorld );
                const auto vecAcross = vecRight * ( -( vecUp.*pVisible ) ) + vecUp * ( vecRight.*pVisible );
                vecEnd.*pHidden = vecStart.*pHidden + Dot( vecMotion, vecAcross );
            }
            else if ( const auto Snap = CameraPlaneSnap( View, Size, Pixel, Modifiers, Gesture.DragPlane ) )
            {
                Target = Inverse.Apply( Snap->vecPosition );
                vecEnd = *Target;
            }
        }
        else
        {
            if ( Gesture.Target == OverlayKind::Block && ( Gesture.ActionValue == Action::Draw || Gesture.ActionValue == Action::Resize ) )
                Target = SnapTarget( View, Size, Pixel, Modifiers );

            vecEnd = View.GridCoordinates( Target.value_or( PointAt( View, Size, Pixel ) ) );
        }

        const auto fnAlign = [&]( double dblValue )
        {
            return Aligned( dblValue, View, Modifiers );
        };

        const auto fnSetDraftBounds = [&]( Bounds_t Local )
        {
            m_Overlay.Bounds = View.WorldBounds( Local );
            m_Overlay.DraftFrame = View.OrthoWorkplane;
            m_Overlay.GridBounds = View.OrthoWorkplane ? std::optional( Local ) : std::nullopt;
        };

        m_Overlay.KindValue = Gesture.Target;
        m_Overlay.bDragging = true;

        if ( Gesture.ActionValue == Action::Draw )
        {
            if ( Gesture.Target == OverlayKind::Block )
            {
                m_PrimitiveProjection = View.ProjectionValue;
                const auto vecDelta = vecEnd - vecStart;

                if ( vecDelta.*Frame.pRight != 0 || vecDelta.*Frame.pUp != 0 )
                    Gesture.ResizeCursor = ResizeDirection( vecDelta.*Frame.pRight, vecDelta.*Frame.pUp );
            }

            for ( auto pAxis : { Frame.pRight, Frame.pUp } )
            {
                if ( !Gesture.bSnappedStart )
                    vecStart.*pAxis = fnAlign( vecStart.*pAxis );

                if ( !Target )
                    vecEnd.*pAxis = fnAlign( vecEnd.*pAxis );
            }

            if ( Gesture.Target == OverlayKind::Block )
            {
                vecStart.*Frame.pDepth = Gesture.Bounds.vecMins.*Frame.pDepth;
                vecEnd.*Frame.pDepth = Gesture.Bounds.vecMaxs.*Frame.pDepth;
            }
            else
            {
                vecStart.*Frame.pDepth = vecEnd.*Frame.pDepth = fnAlign( vecStart.*Frame.pDepth );
            }

            fnSetDraftBounds( Between( vecStart, vecEnd ) );
            m_Overlay.Handles = HandleMode::Resize;
            m_Overlay.Transform.reset();

            emit changed( m_Tool != ViewTool::Vertex );

            return;
        }

        const auto &Box = Gesture.Bounds;
        auto Custom = Gesture.Target == OverlayKind::Selection ? CustomPivot() : std::nullopt;

        if ( Custom )
            Custom = bEditSide ? ViewState_t::WorldToGrid( Gesture.Basis ).Apply( *Custom ) : View.GridCoordinates( *Custom );

        const Vec3 vecCenter = Gesture.ActionValue == Action::Rotate && Gesture.Target == OverlayKind::Selection
                                   ? View.GridCoordinates( Pivot().value_or( View.GridPosition( ( Box.vecMins + Box.vecMaxs ) * 0.5 ) ) )
                                   : Custom.value_or( ( Box.vecMins + Box.vecMaxs ) * 0.5 );
        Vec3 vecDelta = vecEnd - vecStart;
        vecDelta.*Frame.pDepth = 0;
        BrushTransform_t Transform;

        if ( Gesture.ActionValue == Action::Move )
        {
            for ( const auto pAxis : { Frame.pRight, Frame.pUp } )
                if ( vecDelta.*pAxis != 0 && !GestureActive( "drag.snap", Modifiers ) )
                    vecDelta.*pAxis = fnAlign( Box.vecMins.*pAxis + vecDelta.*pAxis ) - Box.vecMins.*pAxis;

            Transform = BrushTransform_t::Translation( vecDelta );
            if ( GestureActive( "drag.copy", Modifiers ) )
                Gesture.Modifiers |= Modifiers;
        }
        else if ( Gesture.ActionValue == Action::Rotate )
        {
            const auto vecA = vecStart - vecCenter;
            const auto vecB = vecEnd - vecCenter;
            double dblAngle = std::atan2( vecA.*Frame.pRight * vecB.*Frame.pUp - vecA.*Frame.pUp * vecB.*Frame.pRight,
                                          vecA.*Frame.pRight * vecB.*Frame.pRight + vecA.*Frame.pUp * vecB.*Frame.pUp ) *
                              180.0 / std::numbers::pi;

            if ( View.Preferences.bSnapRotation != GestureActive( "drag.rotate", Modifiers ) )
                dblAngle = std::trunc( dblAngle / 15.0 ) * 15.0;

            Vec3 angRotation{};
            angRotation.*Frame.pDepth = View.ProjectionValue == Projection::Side ? -dblAngle : dblAngle;
            Transform = View.SelectionRotation( angRotation, vecCenter, Box, !m_Selection.empty() && !Custom && !GestureActive( "drag.snap", Modifiers ) );
        }
        else
        {
            Vec3 vecPivot = vecCenter;

            for ( const auto &[pAxis, iSign] : { std::pair{ Frame.pRight, Gesture.Handle.iHorizontal },
                                                 std::pair{ Frame.pUp, Gesture.Handle.iVertical } } )
            {
                if ( !iSign )
                    continue;

                if ( !Custom )
                    vecPivot.*pAxis = iSign > 0 ? Box.vecMins.*pAxis : Box.vecMaxs.*pAxis;

                const double dblEdge = iSign > 0 ? Box.vecMaxs.*pAxis : Box.vecMins.*pAxis;
                const double dblSpan = dblEdge - vecPivot.*pAxis;

                if ( dblSpan == 0 )
                {
                    if ( bEditSide )
                    {
                        Cancel();

                        return;
                    }

                    continue;
                }

                if ( Gesture.ActionValue == Action::Shear )
                {
                    const auto pTangent = pAxis == Frame.pRight ? Frame.pUp : Frame.pRight;
                    Gesture.dblShearOffset = Target ? vecDelta.*pTangent : fnAlign( vecDelta.*pTangent );
                    Basis( Transform, pAxis ).*pTangent = Gesture.dblShearOffset / dblSpan;
                }
                else
                {
                    double dblTarget = vecEnd.*pAxis;

                    if ( !Target )
                        dblTarget = bEditSide && Gesture.Basis != BrushTransform_t{} ? dblEdge + fnAlign( vecDelta.*pAxis ) : fnAlign( dblEdge + vecDelta.*pAxis );

                    if ( Gesture.Target == OverlayKind::Block && m_BlockShape == BlockShape::Polygon && dblTarget == vecPivot.*pAxis )
                    {
                        const double dblStep = GestureActive( "drag.snap", Modifiers ) ? 1 : View.SnapStep();
                        dblTarget += std::copysign( std::min( dblStep, std::abs( dblSpan ) ), dblSpan );
                    }

                    // Peter: Keep an off-grid starting face reachable even on brushes thinner than one grid step.
                    if ( bEditSide && !Target && std::abs( vecDelta.*pAxis ) <= std::abs( dblTarget - vecEnd.*pAxis ) + 1e-6 )
                        dblTarget = dblEdge;

                    const double dblFactor = ( dblTarget - vecPivot.*pAxis ) / dblSpan;

                    if ( bEditSide && ( !std::isfinite( dblFactor ) || dblFactor <= 1e-7 ) )
                    {
                        Gesture.bGizmoSampleValid = false;

                        return;
                    }

                    Basis( Transform, pAxis ).*pAxis = dblFactor;
                }
            }

            if ( Gesture.ResizeCursor )
            {
                const auto dblRight = Basis( Transform, Frame.pRight ).*Frame.pRight;
                const auto dblUp = Basis( Transform, Frame.pUp ).*Frame.pUp;
                Gesture.ResizeCursor = ResizeDirection( dblRight < 0 ? -Gesture.Handle.iHorizontal : Gesture.Handle.iHorizontal,
                                                        dblUp < 0 ? -Gesture.Handle.iVertical : Gesture.Handle.iVertical );
            }

            Transform = Transform.Around( vecPivot );
        }

        if ( bEditSide )
        {
            if ( Gesture.Basis != BrushTransform_t{} && Transform != BrushTransform_t{} )
                Transform = ViewState_t::WorldToGrid( Gesture.Basis ).Then( Transform ).Then( Gesture.Basis );

            PreviewGizmoTransform( Transform, true, {} );

            return;
        }

        if ( Gesture.Target == OverlayKind::Selection )
        {
            if ( View.OrthoWorkplane )
                Transform = View.WorldToGrid().Then( Transform ).Then( *View.OrthoWorkplane );

            m_Overlay.Transform = Transform;
            m_Overlay.Bounds = ObjectBounds( true, &Transform );
        }
        else
        {
            fnSetDraftBounds( Between( Transform.Apply( Box.vecMins ), Transform.Apply( Box.vecMaxs ) ) );
        }

        emit changed( m_Tool != ViewTool::Vertex );
    }

    void BrushEditing::Release( const ViewState_t &View, QSize Size, QPointF Pixel, Qt::KeyboardModifiers Modifiers )
    {
        if ( !CheckVertexScaleVersion() )
            return;

        if ( View.ProjectionValue == Projection::Camera && !m_ClipDrag && !DrawingCameraBlock() &&
             ( Size.isEmpty() || !std::isfinite( Pixel.x() ) || !std::isfinite( Pixel.y() ) ) )
        {
            CancelPointerGesture();

            return;
        }

        if ( m_ClipDrag || m_VertexDrag )
        {
            GeometryRelease( View, Size, Pixel, Modifiers );

            return;
        }

        if ( !m_Gesture )
            return;

        if ( m_Gesture->ActionValue == Action::Extrude )
        {
            FinishExtrusion( View, Size, Pixel );

            return;
        }

        if ( DrawingCameraBlock() )
        {
            if ( m_Gesture->ActionValue == Action::BlockFootprint )
                UpdateCameraBlock( View, Size, Pixel, Modifiers, true );

            return;
        }

        const bool bCamera = View.ProjectionValue == Projection::Camera;

        const bool bInside = InsideViewport( Pixel, Size );
        const bool bTransform = ActiveGizmo() != GizmoHandle::None || ( bCamera && m_Gesture->ActionValue == Action::Move );

        if ( bCamera && ( m_Gesture->pView != &View || m_Gesture->Version != m_Document.Version() || ( !bInside && !bTransform ) ) )
        {
            CancelPointerGesture();

            return;
        }

        if ( bTransform )
        {
            // Peter: Commit the displayed transform even if the modifiers changed after the last mouse move.
            const auto &Gesture = *m_Gesture;
            const bool bCheckPlane = Gesture.Gizmo != GizmoHandle::None && Gesture.Gizmo != GizmoHandle::Uniform && Gesture.RotationPerPixel.isNull();

            if ( !bCamera || !m_bWorldBuilding || !View.Preferences.bWorldBuilding || !Gesture.bGizmoSampleValid || ( bInside && bCheckPlane && !View.GizmoHit( Pixel, Size, Gesture.DragPlane ) ) ||
                 ( Gesture.ActionValue != Action::Rotate && Pixel == Gesture.PressPixel ) )
            {
                Cancel();

                return;
            }
        }
        else if ( m_Gesture->ActionValue != Action::CameraPick )
        {
            Move( View, Size, Pixel, Modifiers );
        }

        if ( !m_Gesture )
            return;

        auto Gesture = std::move( *m_Gesture );
        m_Gesture.reset();
        m_Overlay.bDragging = false;

        if ( Gesture.ActionValue == Action::Pivot )
        {
            SetPivot( Gesture.PreviewPivot );

            return;
        }

        if ( Gesture.ActionValue == Action::CameraBox )
        {
            m_Overlay.CameraBox.reset();
            const bool bToggle = GestureActive( "drag.toggle", Gesture.Modifiers );

            if ( Gesture.bMoved )
                SelectCameraBox( View, Size, QRectF( Gesture.PressPixel, Pixel ), bToggle, GestureActive( "drag.inside", Modifiers ) );
            else if ( m_Tool == ViewTool::Vertex )
                PickVertexBrush( View, Size, Pixel, bToggle );
            else if ( !bToggle )
                SetSelection( {}, false, std::set<EntityId>{} );

            emit changed();

            return;
        }

        if ( Gesture.ActionValue == Action::CameraPick )
        {
            // Peter: A fast drag can deliver only a press and a release. It isn't a click and has no move preview.
            if ( ( Pixel - Gesture.PressPixel ).manhattanLength() >= 3 )
                return;

            if ( m_Tool == ViewTool::Vertex )
            {
                PickVertexBrush( View, Size, Pixel, GestureActive( "drag.toggle", Modifiers ) );

                return;
            }
        }

        if ( !Gesture.bMoved && Gesture.PressedMember && Gesture.Modifiers == Qt::NoModifier )
        {
            const auto nPreviousPoints = m_PointSelection.size();
            const auto pBrush = std::get_if<ObjectID_t>( &*Gesture.PressedMember );

            if ( pBrush && m_PointSelection.empty() )
                ChooseHit( *pBrush );
            else
                SelectMembers( View, { *Gesture.PressedMember }, false );

            if ( m_Selection != Gesture.PreviousSelection || m_PointSelection.size() != nPreviousPoints || !Gesture.bCycleHandles )
            {
                emit changed();

                return;
            }
        }

        if ( Gesture.Gizmo == GizmoHandle::Bounds || ( Gesture.Gizmo != GizmoHandle::None && Gesture.ActionValue == Action::Resize ) )
        {
            const auto Result = Gesture.PendingEdit ? m_Document.Commit( *Gesture.PendingEdit ) : std::nullopt;

            if ( Result )
            {
                FinishCommit( *Result, false );

                return;
            }

            m_Overlay = Gesture.PreviousOverlay;

            emit changed();

            return;
        }

        // Peter: Enter may arrive in a different pane after the user releases the vertex marquee.
        if ( m_Tool == ViewTool::Vertex && Gesture.Target == OverlayKind::Marquee && Gesture.bMoved )
            m_VertexMarquee = { Size, View.vecCenter, View.dblZoom, View.dblPixelRatio, GestureActive( "drag.inside", Modifiers ) };

        if ( Gesture.bMoved && Gesture.Target == OverlayKind::Selection && m_Overlay.Transform )
        {
            const auto Transform = *m_Overlay.Transform;
            const bool bCopy = Gesture.ActionValue == Action::Move && GestureActive( "drag.copy", Gesture.Modifiers );
            std::optional<HandleMode> Mode;

            if ( Gesture.ActionValue == Action::Rotate )
                Mode = HandleMode::Rotate;
            else if ( Gesture.ActionValue != Action::Move )
                Mode = Gesture.PreviousOverlay.Handles;

            if ( Transform != BrushTransform_t{} && TransformSelection( Transform, bCopy, View.Preferences.bKeepGroupWhenCloning, Mode ) )
                return;

            RestoreSelectionOverlay( m_Overlay.Handles );
        }
        else if ( !Gesture.bMoved && Gesture.ActionValue == Action::Draw )
        {
            if ( Gesture.Target == OverlayKind::Marquee )
            {
                if ( m_Tool == ViewTool::Vertex )
                {
                    if ( PickVertexBrush( View, Size, Pixel, m_bMarqueeAdd ) )
                        return;

                    if ( !m_bMarqueeAdd )
                        SelectVertexHandles( {} );
                }
                else if ( !GestureActive( "drag.toggle", Modifiers ) )
                {
                    m_Selection.clear();
                    m_bSelectionWasAdditive = false;
                }

                RestoreSelectionOverlay();
            }
        }
        else if ( !Gesture.bMoved && Gesture.bCycleHandles )
        {
            CycleSelectionHandles( View.ProjectionValue == Projection::Camera );

            return;
        }
        else if ( Gesture.bMoved && Gesture.Target == OverlayKind::Marquee && View.Preferences.bAutomaticSelection )
        {
            AcceptDraft( View, GestureActive( "drag.inside", Modifiers ) );

            return;
        }

        emit changed();
    }

    void BrushEditing::CycleSelectionHandles( bool bCamera )
    {
        if ( m_Tool != ViewTool::Selection || m_Overlay.KindValue != OverlayKind::Selection || m_Overlay.bDragging )
            return;

        auto &Mode = bCamera ? m_CameraHandles : m_Overlay.Handles;
        Mode = Mode == HandleMode::Resize   ? HandleMode::Rotate
               : Mode == HandleMode::Rotate ? HandleMode::Shear
                                            : HandleMode::Resize;

        emit changed();
    }

    bool BrushEditing::AcceptDraft( const ViewState_t &View, bool bContained )
    {
        if ( DrawingPolygon() && !ClosePolygon( View ) )
            return false;

        if ( DrawingCameraBlock() && ( m_Gesture->pView != &View || m_Gesture->Version != m_Document.Version() ) )
        {
            CancelPointerGesture();

            return false;
        }

        if ( !CheckVertexScaleVersion() || !HasDraft() || !m_Overlay.Bounds || ( m_Gesture && m_Gesture->ActionValue != Action::BlockHeight ) )
            return false;

        const auto Bounds = m_Overlay.GridBounds.value_or( *m_Overlay.Bounds );

        if ( m_Overlay.KindValue == OverlayKind::Block )
        {
            if ( m_BlockShape == BlockShape::Prefab )
            {
                emit prefabDraftRequested();

                return !HasDraft();
            }

            auto Brushes = PrimitiveBrushes();

            if ( !Brushes )
            {
                if ( m_BlockShape == BlockShape::Polygon )
                    emit polygonNotice( GeometryStatus() );

                return false;
            }

            auto Edit = m_Document.BeginEdit();
            const auto Batch = Brushes->size() > 1 ? std::optional<std::size_t>{ 0 } : std::nullopt;

            for ( auto &Brush : *Brushes )
                Edit.Add( std::move( Brush ), Batch );

            auto ResultValue = m_Document.Commit( Edit );

            if ( !ResultValue )
            {
                if ( m_BlockShape == BlockShape::Polygon )
                    emit polygonNotice( tr( "Polygon - the map rejected the solid. Press %1 to adjust the outline." ).arg( ShortcutLabel( "block.undoCorner" ) ) );

                return false;
            }

            const bool bReset = m_bReturnToBlock && m_BlockShape != BlockShape::Block;

            if ( bReset )
                m_BlockShape = BlockShape::Block;

            FinishCommit( *ResultValue, true );

            if ( bReset )
                emit primitiveReset();
        }
        else if ( m_Tool == ViewTool::Vertex )
        {
            ViewState_t Source;
            Source.ProjectionValue = m_MarqueeProjection;
            Source.OrthoWorkplane = m_Overlay.DraftFrame;
            Source.vecCenter = m_VertexMarquee.vecCenter;
            Source.dblZoom = m_VertexMarquee.dblZoom;
            Source.dblPixelRatio = m_VertexMarquee.dblPixelRatio;
            const auto Area = Source.GridRect( Bounds, m_VertexMarquee.Size );
            SelectVertexBox( Source, m_VertexMarquee.Size, Area, m_bMarqueeAdd, bContained || m_VertexMarquee.bContained );
            RestoreSelectionOverlay();

            emit changed();
        }
        else
        {
            std::set<ObjectID_t> Selected = m_bMarqueeAdd ? m_Selection : std::set<ObjectID_t>{};
            std::set<EntityId> Points = m_bMarqueeAdd ? m_PointSelection : std::set<EntityId>{};
            std::map<ObjectID_t, MapMemberID> Groups;
            const auto Frame = Axes( m_MarqueeProjection );
            const bool bSelectGroups = m_SelectionLevel == SelectionLevel::Groups;

            const auto fnInside = [&]( const Bounds_t &Box, const CBrush *pShape )
            {
                if ( View.Preferences.bCenterHandlesOnly )
                    return ProjectedInside( ( Box.vecMins + Box.vecMaxs ) * 0.5, Bounds, Frame );

                if ( bContained )
                    return ProjectedInside( Box.vecMins, Bounds, Frame ) && ProjectedInside( Box.vecMaxs, Bounds, Frame );

                return pShape ? Intersects( *pShape, Bounds, Frame ) : ProjectedOverlap( Box, Bounds, Frame );
            };

            for ( const auto &[ID, Brush] : m_Document.Brushes() )
            {
                if ( View.HiddenBrushes.contains( ID ) )
                    continue;

                const auto Local = View.OrthoWorkplane ? Brush.Transformed( View.WorldToGrid(), true ) : std::nullopt;
                const auto &Shape = Local ? *Local : Brush;

                if ( !fnInside( Shape.Bounds(), &Shape ) )
                    continue;

                Selected.merge( VisibleGroup( ID, View.HiddenBrushes ) );

                if ( bSelectGroups )
                    if ( const auto Group = m_Document.GroupOf( ID ) )
                        Groups.try_emplace( *Group, ID );
            }

            std::set<EntityId> VisiblePoints;

            if ( View.pPointEntities )
            {
                for ( const auto &Point : View.pPointEntities->Points )
                {
                    if ( bSelectGroups )
                        VisiblePoints.insert( Point.ID );

                    if ( !fnInside( View.GridBounds( Point.Bounds ), nullptr ) )
                        continue;

                    Points.insert( Point.ID );

                    if ( bSelectGroups )
                        if ( const auto Group = m_Document.GroupOf( Point.ID ) )
                            Groups.try_emplace( *Group, Point.ID );
                }
            }

            for ( const auto &[Group, Member] : Groups )
            {
                for ( const auto &Peer : OrdinaryGroupMembers( m_Document, Member ) )
                {
                    if ( const auto *pBrush = std::get_if<ObjectID_t>( &Peer ) )
                    {
                        if ( !View.HiddenBrushes.contains( *pBrush ) )
                            Selected.insert( *pBrush );
                    }
                    else if ( const auto Point = std::get<EntityId>( Peer ); VisiblePoints.contains( Point ) )
                    {
                        Points.insert( Point );
                    }
                }
            }

            SetSelection( std::move( Selected ), m_bMarqueeAdd, std::move( Points ) );
        }

        return true;
    }
}
