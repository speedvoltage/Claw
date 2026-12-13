#include "asset_gallery.h"

#include "asset_thumbnail.h"
#include "game_profiles.h"

#include <QCache>
#include <QApplication>
#include <QMouseEvent>
#include <QFuture>
#include <QItemSelectionModel>
#include <QPainter>
#include <QScroller>
#include <QSortFilterProxyModel>
#include <QStyledItemDelegate>
#include <QThreadPool>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <memory>

namespace pble
{
    namespace
    {
        QThreadPool &ThumbnailWorkers()
        {
            class CPool final : public QThreadPool
            {
            public:
                CPool()
                {
                    setMaxThreadCount( 2 );
                }
            };

            static CPool Pool;

            return Pool;
        }

        constexpr int PREFERRED_CELL_WIDTH = 178;
        constexpr QSize THUMBNAIL_SIZE{ 216, 162 };
    }

    class AssetGallery::CFiles final : public QSortFilterProxyModel
    {
    public:
        CFiles( AssetKind KindValue, const GameProfile_t &Profile, AssetGallery &Gallery )
            : QSortFilterProxyModel( &Gallery ), m_Gallery( Gallery ), m_Kind( KindValue ), m_pProfile( std::make_shared<const GameProfile_t>( Profile ) )
        {
            setDynamicSortFilter( false );
        }

        ~CFiles() override
        {
            for ( auto &Job : m_Running )
                Job.cancel();
        }

        void Filter( QBitArray Visible )
        {
            if ( Visible == m_Visible )
                return;

            beginFilterChange();
            m_Visible = std::move( Visible );
            endFilterChange( Direction::Rows );
        }

        void ClearThumbnails()
        {
            ++m_iGeneration;
            m_Cache.clear();
            ResetOrbit();
            m_Gallery.viewport()->update();
        }

        void ResetOrbit()
        {
            m_OrbitTile = QPersistentModelIndex{};
            m_pActiveModel.reset();
            m_ActiveImage = {};
            m_Orbit = {};
            ++m_iOrbitVersion;
        }

        void AdjustOrbit( const QModelIndex &Tile, QPoint Delta, double dblZoomFactor )
        {
            if ( Tile != m_OrbitTile )
            {
                ResetOrbit();
                m_OrbitTile = Tile;
            }

            m_Orbit.dblYaw -= Delta.x() * 0.015;
            m_Orbit.dblPitch = std::clamp( m_Orbit.dblPitch + Delta.y() * 0.015, -1.5, 1.5 );
            m_Orbit.dblZoom = std::clamp( m_Orbit.dblZoom * dblZoomFactor, 0.2, 8.0 );
            ++m_iOrbitVersion;
            RenderOrbit();
        }

        QVariant data( const QModelIndex &IndexValue, int iRole ) const override
        {
            if ( iRole == Qt::DecorationRole )
            {
                if ( IndexValue == m_OrbitTile && !m_ActiveImage.isNull() )
                    return m_ActiveImage;

                const auto strKey = QSortFilterProxyModel::data( IndexValue, FILE_PATH_ROLE ).toString();

                if ( const auto *pImage = m_Cache.object( strKey ) )
                    return *pImage;

                return {};
            }

            return QSortFilterProxyModel::data( IndexValue, iRole );
        }

        const QImage *Thumbnail( const QModelIndex &IndexValue )
        {
            const auto strKey = IndexValue.data( FILE_PATH_ROLE ).toString();

            if ( strKey.isEmpty() )
                return nullptr;

            const double dblRatio = m_Gallery.devicePixelRatioF();
            const auto Size = THUMBNAIL_SIZE * dblRatio;

            if ( Size != m_ImageSize )
            {
                m_ImageSize = Size;
                ClearThumbnails();
            }

            if ( IndexValue == m_OrbitTile && !m_ActiveImage.isNull() )
                return &m_ActiveImage;

            if ( const auto *pReady = m_Cache.object( strKey ) )
                return pReady;

            if ( m_Running.size() >= 2 || m_Running.contains( strKey ) )
                return nullptr;

            const auto strRelative = IndexValue.data( GAME_PATH_ROLE ).toString();
            auto Future = QtFuture::makeReadyVoidFuture().then( &ThumbnailWorkers(), [strKey, Size, strRelative, KindValue = m_Kind, pProfile = m_pProfile]
                                                                {
                                                                    return RenderAssetThumbnail( KindValue, strKey, Size, pProfile.get(), strRelative );
                                                                } );

            m_Running.insert( strKey, Future );
            Future.then( this, [this, strKey, iGeneration = m_iGeneration]( QImage Image )
                         {
                             m_Running.remove( strKey );

                             if ( iGeneration == m_iGeneration )
                             {
                                 const int iCost = std::max( 1, int( ( Image.sizeInBytes() + 1023 ) / 1024 ) );
                                 m_Cache.insert( strKey, new QImage( std::move( Image ) ), iCost );
                             }

                             m_Gallery.viewport()->update();
                         } );

            return nullptr;
        }

    private:
        void RenderOrbit()
        {
            if ( m_bRenderingOrbit || !m_OrbitTile.isValid() )
                return;

            m_bRenderingOrbit = true;
            const auto Tile = m_OrbitTile;
            const auto strPath = Tile.data( FILE_PATH_ROLE ).toString();
            const auto strRelative = Tile.data( GAME_PATH_ROLE ).toString();
            auto Future = QtFuture::makeReadyVoidFuture().then( &ThumbnailWorkers(),
                                                                [pModel = m_pActiveModel, pProfile = m_pProfile, strPath, strRelative, Size = m_ImageSize, Orbit = m_Orbit]
                                                                {
                                                                    const auto pLoaded = pModel ? pModel : ThumbnailModel( strPath, pProfile.get(), strRelative );

                                                                    return std::pair{ pLoaded, RenderModelThumbnail( pLoaded, Size, Orbit ) };
                                                                } );
            Future.then( this, [this, Tile, iVersion = m_iOrbitVersion]( const std::pair<std::shared_ptr<const StudioPreview_t>, QImage> &Frame )
                         {
                             m_bRenderingOrbit = false;

                             if ( Tile.isValid() && Tile == m_OrbitTile )
                             {
                                 m_pActiveModel = Frame.first;
                                 m_ActiveImage = Frame.second;
                                 m_Gallery.viewport()->update( m_Gallery.visualRect( Tile ) );
                             }

                             if ( iVersion != m_iOrbitVersion )
                                 RenderOrbit();
                         } );
        }

        bool filterAcceptsRow( int iRow, const QModelIndex &Parent ) const override
        {
            return !Parent.isValid() && iRow >= 0 && iRow < m_Visible.size() && m_Visible.testBit( iRow );
        }

        AssetGallery &m_Gallery;
        AssetKind m_Kind;
        std::shared_ptr<const GameProfile_t> m_pProfile;
        QBitArray m_Visible;
        QSize m_ImageSize;
        QHash<QString, QFuture<QImage>> m_Running;
        QCache<QString, QImage> m_Cache{ 64 * 1024 };
        quint64 m_iGeneration{};
        QPersistentModelIndex m_OrbitTile;
        ThumbnailOrbit_t m_Orbit;
        std::shared_ptr<const StudioPreview_t> m_pActiveModel;
        QImage m_ActiveImage;
        quint64 m_iOrbitVersion{};
        bool m_bRenderingOrbit{};
    };

    AssetGallery::AssetGallery( AssetKind KindValue, const GameProfile_t &Profile, QAbstractItemModel *pFiles, QWidget *pParent )
        : QListView( pParent ), m_pFiles( new CFiles( KindValue, Profile, *this ) ), m_bModelTiles( KindValue == AssetKind::Model )
    {
        class CTiles final : public QStyledItemDelegate
        {
        public:
            CTiles( CFiles &Files, QListView &View )
                : QStyledItemDelegate( &View ), m_Files( Files ), m_View( View )
            {
            }

            QSize sizeHint( const QStyleOptionViewItem &, const QModelIndex & ) const override
            {
                return m_View.gridSize();
            }

            void paint( QPainter *pPainter, const QStyleOptionViewItem &Option, const QModelIndex &IndexValue ) const override
            {
                const QRect Tile = Option.rect.adjusted( 2, 2, -2, -2 );
                const int nCaptionHeight = Option.fontMetrics.height() + 6;
                const QRect Picture = Tile.adjusted( 3, 3, -3, -nCaptionHeight );
                const QRect Caption( Tile.left() + 3, Picture.bottom() + 1, Tile.width() - 6, Tile.bottom() - Picture.bottom() );
                const bool bSelected = Option.state.testFlag( QStyle::State_Selected );
                const bool bFocused = Option.state.testFlag( QStyle::State_HasFocus );
                const auto &Colors = Option.palette;
                pPainter->save();
                pPainter->setClipRect( Tile );
                pPainter->fillRect( Tile, bSelected ? Colors.highlight() : Colors.alternateBase() );
                pPainter->fillRect( Picture, QColor( "#343a2c" ) );
                const auto *pImage = m_Files.Thumbnail( IndexValue );

                if ( pImage && !pImage->isNull() )
                {
                    pPainter->setRenderHint( QPainter::SmoothPixmapTransform );
                    pPainter->drawImage( Picture, *pImage );
                }
                else if ( pImage )
                {
                    pPainter->setPen( Colors.placeholderText().color() );
                    pPainter->drawText( Picture, Qt::AlignCenter, tr( "No preview" ) );
                }

                pPainter->setFont( Option.font );
                pPainter->setPen( bSelected ? Colors.highlightedText().color() : Colors.text().color() );
                const auto strName = IndexValue.data( FILENAME_ROLE ).toString();
                pPainter->drawText( Caption, Qt::AlignCenter | Qt::TextSingleLine,
                                    Option.fontMetrics.elidedText( strName, Qt::ElideMiddle, Caption.width() ) );

                if ( bSelected || bFocused )
                {
                    pPainter->setPen( bSelected ? Colors.highlight().color().lighter( 130 ) : Colors.text().color() );
                    pPainter->drawRect( Tile.adjusted( 0, 0, -1, -1 ) );
                }

                pPainter->restore();
            }

        private:
            CFiles &m_Files;
            QListView &m_View;
        };

        setObjectName( "AssetGallery" );
        setAccessibleName( tr( "Asset thumbnails" ) );
        setToolTip( m_bModelTiles ? tr( "Drag a model to rotate it. Scroll over the selected model to zoom. Middle-drag to scroll the gallery." )
                                  : tr( "Middle-drag to scroll the gallery." ) );
        QScroller::grabGesture( viewport(), QScroller::MiddleMouseButtonGesture );
        setViewMode( QListView::IconMode );
        setMovement( QListView::Static );
        setResizeMode( QListView::Adjust );
        setUniformItemSizes( true );
        setGridSize( { PREFERRED_CELL_WIDTH, PREFERRED_CELL_WIDTH * 3 / 4 + fontMetrics().height() + 7 } );
        setSelectionMode( QAbstractItemView::SingleSelection );
        setEditTriggers( QAbstractItemView::NoEditTriggers );
        setVerticalScrollMode( QAbstractItemView::ScrollPerPixel );
        setHorizontalScrollBarPolicy( Qt::ScrollBarAlwaysOff );
        m_pFiles->setSourceModel( pFiles );
        setModel( m_pFiles );
        setItemDelegate( new CTiles( *m_pFiles, *this ) );
        connect( selectionModel(), &QItemSelectionModel::currentChanged, this, [this]( const QModelIndex &Selected )
                 {
                     m_pFiles->ResetOrbit();

                     if ( Selected.isValid() )
                         emit fileSelected( m_pFiles->mapToSource( Selected ) );
                 } );
        connect( this, &QAbstractItemView::activated, this, [this]( const QModelIndex &IndexValue )
                 {
                     if ( IndexValue.isValid() )
                         emit fileActivated();
                 } );
    }

    AssetGallery::~AssetGallery() = default;

    void AssetGallery::mousePressEvent( QMouseEvent *pEvent )
    {
        QListView::mousePressEvent( pEvent );

        if ( m_bModelTiles && pEvent->button() == Qt::LeftButton )
        {
            m_PressPosition = m_LastPosition = pEvent->position().toPoint();
            m_PressedTile = indexAt( m_PressPosition );
            m_bOrbiting = false;
        }
    }

    void AssetGallery::mouseMoveEvent( QMouseEvent *pEvent )
    {
        const auto Position = pEvent->position().toPoint();

        if ( m_PressedTile.isValid() && pEvent->buttons().testFlag( Qt::LeftButton ) )
        {
            if ( m_bOrbiting || ( Position - m_PressPosition ).manhattanLength() >= QApplication::startDragDistance() )
            {
                m_bOrbiting = true;
                m_pFiles->AdjustOrbit( m_PressedTile, Position - m_LastPosition, 1 );
                m_LastPosition = Position;
            }

            pEvent->accept();

            return;
        }

        QListView::mouseMoveEvent( pEvent );
    }

    void AssetGallery::mouseReleaseEvent( QMouseEvent *pEvent )
    {
        m_PressedTile = QPersistentModelIndex{};

        if ( m_bOrbiting && pEvent->button() == Qt::LeftButton )
        {
            m_bOrbiting = false;
            setState( NoState );
            pEvent->accept();

            return;
        }

        QListView::mouseReleaseEvent( pEvent );
    }

    void AssetGallery::wheelEvent( QWheelEvent *pEvent )
    {
        const auto IndexValue = indexAt( pEvent->position().toPoint() );

        if ( m_bModelTiles && IndexValue.isValid() && IndexValue == currentIndex() )
        {
            const double dblSteps = pEvent->pixelDelta().isNull() ? pEvent->angleDelta().y() / 120.0 : pEvent->pixelDelta().y() / 40.0;

            if ( dblSteps != 0 )
            {
                m_pFiles->AdjustOrbit( IndexValue, {}, std::pow( 1.2, dblSteps ) );
                pEvent->accept();

                return;
            }
        }

        QListView::wheelEvent( pEvent );
    }

    void AssetGallery::resizeEvent( QResizeEvent *pEvent )
    {
        QListView::resizeEvent( pEvent );
        const int nWidth = std::max( 1, viewport()->width() );
        const int nColumns = std::max( 1, qRound( double( nWidth ) / PREFERRED_CELL_WIDTH ) );
        const int nCellWidth = std::max( 1, ( nWidth - 1 ) / nColumns );
        const int nPictureHeight = std::max( 1, ( nCellWidth - 10 ) * 3 / 4 );
        const QSize CellValue( nCellWidth, nPictureHeight + fontMetrics().height() + 13 );

        if ( CellValue != gridSize() )
            setGridSize( CellValue );
    }

    void AssetGallery::SetVisibleFiles( QBitArray Visible )
    {
        m_pFiles->Filter( std::move( Visible ) );
    }

    void AssetGallery::SetSelectedFile( const QModelIndex &SourceValue )
    {
        const auto IndexValue = m_pFiles->mapFromSource( SourceValue.siblingAtColumn( 0 ) );

        if ( IndexValue != currentIndex() )
            selectionModel()->setCurrentIndex( IndexValue, QItemSelectionModel::ClearAndSelect );

        if ( IndexValue.isValid() )
            scrollTo( IndexValue, EnsureVisible );
    }

    void AssetGallery::ClearThumbnails()
    {
        m_pFiles->ClearThumbnails();
    }
}
