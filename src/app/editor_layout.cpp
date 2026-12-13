#include "main_window.h"

#include "map_views.h"
#include "map_window.h"

#include <QDataStream>
#include <QMdiArea>
#include <QMenu>
#include <QPointer>
#include <QVariantMap>

#include <algorithm>
#include <bit>
#include <cmath>

namespace pble
{
    namespace
    {
        enum class Placement
        {
            Normal,
            Minimized,
            Maximized
        };

        struct WindowLayout_t
        {
            QRect Bounds;
            Placement PlacementValue;
            Projection ProjectionValue;
            DisplayMode Mode;
        };

        Placement PlacementOf( const CMapWindow &Window )
        {
            return Window.isMinimized()   ? Placement::Minimized
                   : Window.isMaximized() ? Placement::Maximized
                                          : Placement::Normal;
        }

        QRect FitGeometry( QRect Bounds, QSize Available )
        {
            const QSize Size = Bounds.size().boundedTo( Available );
            const int iLeft = std::clamp( Bounds.left(), 0, Available.width() - Size.width() );
            const int iTop = std::clamp( Bounds.top(), 0, Available.height() - Size.height() );

            return QRect( QPoint( iLeft, iTop ), Size );
        }

        bool AppendView( QList<WindowLayout_t> &Layouts, QRect Bounds, Placement PlacementValue, int iProjection, int iMode )
        {
            if ( iProjection < int( Projection::Camera ) || iProjection > int( Projection::Side ) || iMode < int( DisplayMode::Wireframe ) || iMode > int( DisplayMode::OrthoTexturedShaded ) )
                return false;

            Layouts.push_back( { Bounds, PlacementValue, Projection( iProjection ), DisplayMode( iMode ) } );

            return true;
        }

        struct LegacyGrid_t
        {
            quint16 nSize{};
            quint8 iSnap{};
            quint8 iVisible{};

            bool operator==( const LegacyGrid_t & ) const = default;
        };

        bool ReadLegacyNavigation( QDataStream &Stream, std::optional<LegacyGrid_t> &SharedGrid )
        {
            QVector3D vecCenter;
            QVector3D vecCameraPosition;
            double dblYaw{};
            double dblPitch{};
            double dblZoom{};
            LegacyGrid_t Grid;
            quint8 iCameraGridVisible{};
            Stream >> vecCenter >> vecCameraPosition >> dblYaw >> dblPitch >> dblZoom >> Grid.nSize >> Grid.iSnap >> Grid.iVisible >> iCameraGridVisible;
            const auto fnFinite = []( QVector3D vecPoint )
            {
                return std::isfinite( vecPoint.x() ) && std::isfinite( vecPoint.y() ) && std::isfinite( vecPoint.z() );
            };

            if ( Stream.status() != QDataStream::Ok || !fnFinite( vecCenter ) || !fnFinite( vecCameraPosition ) || !std::isfinite( dblYaw ) || !std::isfinite( dblPitch ) || std::abs( dblPitch ) > 89.0 || !std::isfinite( dblZoom ) || dblZoom < ViewState_t::MIN_ZOOM || dblZoom > ViewState_t::MAX_ZOOM || !std::has_single_bit( Grid.nSize ) || Grid.nSize > 512 || Grid.iSnap > 1 || Grid.iVisible > 1 || iCameraGridVisible > 1 || ( SharedGrid && *SharedGrid != Grid ) )
                return false;

            SharedGrid = Grid;

            return true;
        }

        bool ReadLegacyViews( const QVariantMap &Record, QRect Bounds, Placement PlacementValue, QList<WindowLayout_t> &Layouts )
        {
            const auto Independent = Record.value( "independent" );

            if ( Independent.metaType().id() != QMetaType::Bool )
                return false;

            QDataStream Stream( Record.value( "views" ).toByteArray() );
            Stream.setVersion( QDataStream::Qt_6_10 );
            quint32 iSignature{};
            quint8 nCount{};
            Stream >> iSignature >> nCount;

            if ( nCount != ( Independent.toBool() ? 1 : 4 ) )
                return false;

            const bool bFullState = iSignature == 0x50575631;

            if ( bFullState )
            {
                quint8 iActive{};
                quint8 iMaximized{};
                Stream >> iActive >> iMaximized;

                if ( iActive >= nCount || iMaximized > 1 || ( nCount == 1 && iMaximized ) )
                    return false;

                if ( nCount == 4 )
                {
                    quint32 iHorizontal{};
                    quint32 iVertical{};
                    Stream >> iHorizontal >> iVertical;

                    if ( iHorizontal < 1 || iHorizontal > 9999 || iVertical < 1 || iVertical > 9999 )
                        return false;
                }
            }
            else if ( iSignature != 0x50575632 || nCount != 1 )
            {
                return false;
            }

            std::optional<LegacyGrid_t> SharedGrid;

            for ( int iLoopIndex = 0; iLoopIndex < nCount; ++iLoopIndex )
            {
                quint8 iProjection{};
                quint8 iMode{};
                Stream >> iProjection >> iMode;

                if ( !AppendView( Layouts, Bounds, PlacementValue, iProjection, iMode ) )
                    return false;

                if ( bFullState && !ReadLegacyNavigation( Stream, SharedGrid ) )
                    return false;
            }

            return Stream.status() == QDataStream::Ok && Stream.atEnd();
        }
    }

    void CMainWindow::UpdateWindowList()
    {
        qDeleteAll( m_WindowList );
        m_WindowList.clear();
        int nNumber = 0;

        for ( auto *pWindow : Windows() )
        {
            static constexpr std::array LABELS{ "camera", "top (x/y)", "front (y/z)", "side (x/z)" };
            const auto ProjectionValue = pWindow->Views()->ActiveState().ProjectionValue;
            const QString strLabel = pWindow->Map()->strTitle + ( pWindow->Independent()
                                                                      ? QStringLiteral( " - " ) + LABELS.at( static_cast<std::size_t>( ProjectionValue ) )
                                                                      : QString() );
            auto *pAction = m_pWindowMenu->addAction( QString( "&%1 %2" ).arg( ++nNumber ).arg( strLabel ) );
            pAction->setCheckable( true );
            pAction->setChecked( pWindow == CurrentMapWindow() );
            connect( pAction, &QAction::triggered, this, [this, pTarget = QPointer<CMapWindow>( pWindow )]
                     {
                         if ( !pTarget || pTarget->Closing() )
                             return;

                         if ( pTarget->isMinimized() )
                             pTarget->showNormal();

                         m_pArea->setActiveSubWindow( pTarget );
                         pTarget->Views()->setFocus();
                     } );

            m_WindowList.push_back( pAction );
        }
    }

    void CMainWindow::SaveMapLayout()
    {
        const auto *pActive = CurrentMapWindow();

        if ( !pActive )
            return;

        QVariantList Records;

        for ( auto *pWindow : Windows( pActive->Map().get() ) )
        {
            for ( int iLoopIndex = 0; iLoopIndex < pWindow->Views()->PaneCount(); ++iLoopIndex )
            {
                const auto &State = pWindow->Views()->PaneState( iLoopIndex );
                Records.append( QVariantMap{
                    { "bounds", pWindow->LayoutGeometry() }, { "placement", int( PlacementOf( *pWindow ) ) }, { "projection", int( State.ProjectionValue ) }, { "displayMode", int( State.DisplayModeValue ) } } );
            }
        }

        m_Settings.setValue( "Layout/windows", QVariantMap{
                                                   { "version", 3 }, { "records", Records } } );
    }

    bool CMainWindow::LoadMapLayout( const std::shared_ptr<OpenMap_t> &pMap )
    {
        const auto Saved = m_Settings.value( "Layout/windows" ).toMap();
        const auto Records = Saved.value( "records" ).toList();
        const int iVersion = Saved.value( "version" ).toInt();

        if ( iVersion < 1 || iVersion > 3 || Records.empty() )
            return false;

        if ( iVersion == 1 )
        {
            bool bValidIndex = false;
            const int iActiveIndex = Saved.value( "active" ).toInt( &bValidIndex );

            if ( !bValidIndex || iActiveIndex < 0 || iActiveIndex >= Records.size() )
                return false;
        }

        QList<WindowLayout_t> Layouts;

        for ( const auto &Entry : Records )
        {
            const auto Record = Entry.toMap();
            bool bValidPlacement = false;
            const int iPlacement = Record.value( "placement" ).toInt( &bValidPlacement );
            const QRect Bounds = Record.value( "bounds" ).toRect();

            if ( !Bounds.isValid() || !bValidPlacement || iPlacement < int( Placement::Normal ) || iPlacement > int( Placement::Maximized ) )
                return false;

            if ( iVersion == 3 )
            {
                bool bValidProjection{};
                bool bValidMode{};
                const int iProjection = Record.value( "projection" ).toInt( &bValidProjection );
                const int iMode = Record.value( "displayMode" ).toInt( &bValidMode );

                if ( !bValidProjection || !bValidMode || !AppendView( Layouts, Bounds, Placement( iPlacement ), iProjection, iMode ) )
                    return false;
            }
            else if ( !ReadLegacyViews( Record, Bounds, Placement( iPlacement ), Layouts ) )
            {
                return false;
            }
        }

        QList<CMapWindow *> Available;
        QList<CMapWindow *> Composites;

        for ( auto *pWindow : Windows( pMap.get() ) )
        {
            if ( pWindow->Independent() )
                Available.push_back( pWindow );
            else
                Composites.push_back( pWindow );
        }

        CMapWindow *pActivate = CurrentMapWindow();

        for ( const auto &Layout : Layouts )
        {
            CMapWindow *pWindow;
            Placement PlacementValue = Layout.PlacementValue;

            if ( Available.isEmpty() )
            {
                pWindow = AddMapWindow( pMap, NextIndependentProjection() );
                pActivate = pWindow;
            }
            else
            {
                pWindow = Available.takeFirst();
                PlacementValue = PlacementOf( *pWindow );

                if ( Composites.contains( pActivate ) )
                    pActivate = pWindow;
            }

            if ( pWindow->isMinimized() || pWindow->isMaximized() )
                pWindow->showNormal();

            pWindow->setGeometry( FitGeometry( Layout.Bounds, m_pArea->viewport()->size() ) );
            pWindow->show();
            pWindow->Views()->SetPaneMode( 0, Layout.ProjectionValue, Layout.Mode );

            if ( PlacementValue == Placement::Minimized )
                pWindow->showMinimized();

            if ( PlacementValue == Placement::Maximized )
                pWindow->showMaximized();
        }

        for ( auto *pWindow : Composites )
            pWindow->close();

        m_pArea->setActiveSubWindow( pActivate );
        UpdatePanels();
        UpdateActions();
        UpdateStatus();

        return true;
    }

    void CMainWindow::ArrangeIcons()
    {
        int iX = 0;
        int iBottom = m_pArea->viewport()->height();
        int nRowHeight = 0;

        for ( auto *pWindow : Windows() )
        {
            if ( !pWindow->isMinimized() )
                continue;

            if ( iX != 0 && iX + pWindow->width() > m_pArea->viewport()->width() )
            {
                iX = 0;
                iBottom -= nRowHeight;
                nRowHeight = 0;
            }

            pWindow->move( iX, std::max( 0, iBottom - pWindow->height() ) );
            iX += pWindow->width();
            nRowHeight = std::max( nRowHeight, pWindow->height() );
        }
    }
}
