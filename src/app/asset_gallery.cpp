#include "asset_gallery.h"

#include "asset_thumbnail.h"
#include "game_profiles.h"
#include "studio_preview.h"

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

namespace claw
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

        constexpr int DEFAULT_RENDER_WIDTH = 216;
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
            m_ActiveModel = {};
            m_SpriteFrame = {};
            m_ActiveImage = {};
            m_Orbit = {};
            ++m_iOrbitVersion;
        }

        void SetModelFrame( const QString &strFile, const PointStudioView_t &Model, double dblSeconds )
        {
            const auto Tile = m_Gallery.currentIndex();

            if ( !Tile.isValid() || Tile.data( FILE_PATH_ROLE ).toString() != strFile )
                return;

            if ( m_OrbitTile == Tile && m_ActiveModel.pPreview == Model.pPreview && m_ActiveModel.iSequence == Model.iSequence &&
                 m_ActiveModel.iSkin == Model.iSkin && m_dblSeconds == dblSeconds )
                return;

            m_OrbitTile = Tile;
            m_ActiveModel = Model;
            m_dblSeconds = dblSeconds;
            ++m_iOrbitVersion;

            if ( m_Gallery.isVisible() && m_Gallery.viewport()->rect().intersects( m_Gallery.visualRect( Tile ) ) )
                RenderOrbit();
        }

        void SetSpriteFrame( const QString &strFile, const QImage &Frame, QRect Canvas, bool bAdditive )
        {
            const auto Tile = m_Gallery.currentIndex();

            if ( !Tile.isValid() || Tile.data( FILE_PATH_ROLE ).toString() != strFile ||
                 ( Tile == m_OrbitTile && m_SpriteFrame.cacheKey() == Frame.cacheKey() && m_SpriteCanvas == Canvas ) )
                return;

            m_OrbitTile = Tile;
            m_SpriteFrame = Frame;
            m_SpriteCanvas = Canvas;
            m_bAdditive = bAdditive;
            m_ActiveImage = {};
            m_Gallery.viewport()->update( m_Gallery.visualRect( Tile ) );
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
            const int iWidth = m_Gallery.gridSize().width() > DEFAULT_RENDER_WIDTH ? MAX_TILE_WIDTH : DEFAULT_RENDER_WIDTH;
            const auto Size = QSize( iWidth, iWidth * 3 / 4 ) * dblRatio;

            if ( Size != m_ImageSize )
            {
                m_ImageSize = Size;
                ++m_iGeneration;
                m_Cache.clear();
                ++m_iOrbitVersion;
                m_ActiveImage = {};
                RenderOrbit();
            }

            if ( IndexValue == m_OrbitTile )
            {
                if ( !m_SpriteFrame.isNull() && m_ActiveImage.isNull() )
                    m_ActiveImage = RenderSpriteThumbnail( m_SpriteFrame, m_SpriteCanvas, Size, m_bAdditive );

                if ( m_ActiveModel.pPreview && m_iRenderedVersion != m_iOrbitVersion )
                    RenderOrbit();

                if ( !m_ActiveImage.isNull() )
                    return &m_ActiveImage;
            }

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
            if ( m_bRenderingOrbit || !m_OrbitTile.isValid() || !m_ActiveModel.pPreview || m_ImageSize.isEmpty() )
                return;

            m_bRenderingOrbit = true;
            const auto Tile = m_OrbitTile;
            auto Future = QtFuture::makeReadyVoidFuture().then( &ThumbnailWorkers(),
                                                                [Model = m_ActiveModel, Size = m_ImageSize, Orbit = m_Orbit, dblSeconds = m_dblSeconds]
                                                                {
                                                                    return RenderModelThumbnail( Model, Size, Orbit, dblSeconds );
                                                                } );
            Future.then( this, [this, Tile, iVersion = m_iOrbitVersion]( QImage Frame )
                         {
                             m_bRenderingOrbit = false;

                             if ( Tile.isValid() && Tile == m_OrbitTile )
                             {
                                 m_iRenderedVersion = iVersion;
                                 m_ActiveImage = std::move( Frame );
                             }

                             if ( m_OrbitTile.isValid() )
                                 m_Gallery.viewport()->update( m_Gallery.visualRect( m_OrbitTile ) );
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
        PointStudioView_t m_ActiveModel;
        double m_dblSeconds{};
        quint64 m_iRenderedVersion{};
        QImage m_SpriteFrame;
        QRect m_SpriteCanvas;
        bool m_bAdditive{};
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
        SetTileWidth( DEFAULT_TILE_WIDTH );
        setSelectionMode( QAbstractItemView::SingleSelection );
        setEditTriggers( QAbstractItemView::NoEditTriggers );
        setVerticalScrollMode( QAbstractItemView::ScrollPerPixel );
        setHorizontalScrollMode( QAbstractItemView::ScrollPerPixel );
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

    void AssetGallery::SetModelFrame( const QString &strFile, const PointStudioView_t &Model, double dblSeconds )
    {
        m_pFiles->SetModelFrame( strFile, Model, dblSeconds );
    }

    void AssetGallery::SetSpriteFrame( const QString &strFile, const QImage &Frame, QRect Canvas, bool bAdditive )
    {
        m_pFiles->SetSpriteFrame( strFile, Frame, Canvas, bAdditive );
    }

    void AssetGallery::SetTileWidth( int iWidth )
    {
        const int nCellWidth = std::clamp( iWidth, MIN_TILE_WIDTH, MAX_TILE_WIDTH );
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
