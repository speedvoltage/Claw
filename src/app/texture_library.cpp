#include "application_identity.h"
#include "texture_library.h"
#include "keyboard_shortcuts.h"

#include "editor_options.h"
#include "texture_catalog.h"

#include <QAbstractListModel>
#include <QCache>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QHash>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QMenu>
#include <QPainter>
#include <QPixmapCache>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScreen>
#include <QSettings>
#include <QSet>
#include <QShortcut>
#include <QInputDialog>
#include <QMouseEvent>
#include <QScrollBar>
#include <QTabBar>
#include <QSignalBlocker>
#include <QStyledItemDelegate>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>

namespace claw
{

namespace
{

constexpr int IMAGE_ROLE = Qt::UserRole + 1;
constexpr int THUMBNAIL_EDGE_ROLE = Qt::UserRole + 2;
constexpr int CHECKER_ROLE = Qt::UserRole + 3;
constexpr int TILE_MARGIN = 2;

QIcon TextureListThumbnail( const QImage &Image, qreal dblScale )
{
    const int iPixels = qRound( 26 * dblScale );
    const auto strKey = QStringLiteral( "claw.texture.%1.%2" ).arg( Image.cacheKey() ).arg( iPixels );
    QPixmap Thumbnail;

    if ( !QPixmapCache::find( strKey, &Thumbnail ) )
    {
        Thumbnail = QPixmap::fromImage( Image.scaled( iPixels, iPixels, Qt::KeepAspectRatio, Qt::SmoothTransformation ) );
        Thumbnail.setDevicePixelRatio( dblScale );
        QPixmapCache::insert( strKey, Thumbnail );
    }

    return QIcon( Thumbnail );
}

class CTextureListDelegate final : public QStyledItemDelegate
{
public:
    explicit CTextureListDelegate( QComboBox &Box, std::function<const CTextureCatalog *()> fnCatalog )
        : QStyledItemDelegate( &Box ), m_fnCatalog( std::move( fnCatalog ) )
    {
    }

    QSize sizeHint( const QStyleOptionViewItem &Option, const QModelIndex &Index ) const override
    {
        return { Option.fontMetrics.horizontalAdvance( Index.data().toString() ) + 40, std::max( 30, Option.fontMetrics.height() + 4 ) };
    }

protected:
    void initStyleOption( QStyleOptionViewItem *pOption, const QModelIndex &Index ) const override
    {
        QStyledItemDelegate::initStyleOption( pOption, Index );
        const auto *pCatalog = m_fnCatalog();
        const auto *pTexture = pCatalog ? pCatalog->Find( pOption->text ) : nullptr;

        if ( !pTexture || pTexture->Image.isNull() )
            return;

        const qreal dblScale = pOption->widget ? pOption->widget->devicePixelRatioF() : 1;
        pOption->icon = TextureListThumbnail( pTexture->Image, dblScale );
        pOption->decorationSize = QSize( 26, 26 );
        pOption->features |= QStyleOptionViewItem::HasDecoration;
    }

private:
    std::function<const CTextureCatalog *()> m_fnCatalog;
};

class CTextureListModel final : public QAbstractListModel
{
public:
    CTextureListModel( const CTextureCatalog &Catalog, const QStringList &Used, QObject *pParent )
        : QAbstractListModel( pParent ), m_Catalog( Catalog )
    {
        for ( const auto &strName : Used )
            m_Used.insert( strName.toCaseFolded() );
    }

    void Filter( const QString &strArchive, const QString &strTerm, bool bUsedOnly, int iThumbnailEdge, const QSet<QString> *pFavorites )
    {
        beginResetModel();
        m_Rows.clear();
        m_iThumbnailEdge = iThumbnailEdge;
        const auto &Textures = m_Catalog.Textures();

        for ( auto Item = Textures.cbegin(); Item != Textures.cend(); ++Item )
        {
            if ( ( strArchive.isEmpty() || Item->strArchivePath == strArchive ) &&
                 ( !pFavorites || pFavorites->contains( Item->strName.toCaseFolded() ) ) &&
                 Item->strName.contains( strTerm, Qt::CaseInsensitive ) &&
                 ( !bUsedOnly || m_Used.contains( Item->strName.toCaseFolded() ) ) )
                m_Rows.append( Item.key() );
        }

        endResetModel();
    }

    int rowCount( const QModelIndex &Parent = {} ) const override
    {
        return Parent.isValid() ? 0 : m_Rows.size();
    }

    void SetAlphaDisplay( bool bEnabled )
    {
        m_bAlpha = bEnabled;

        if ( rowCount() )
            emit dataChanged( index( 0 ), index( rowCount() - 1 ), { IMAGE_ROLE, CHECKER_ROLE } );
    }

    const CatalogTexture_t *Texture( const QModelIndex &IndexValue ) const
    {
        if ( !IndexValue.isValid() || IndexValue.row() < 0 || IndexValue.row() >= m_Rows.size() )
            return nullptr;

        auto Item = m_Catalog.Textures().constFind( m_Rows[IndexValue.row()] );

        return Item == m_Catalog.Textures().cend() ? nullptr : &Item.value();
    }

    QModelIndex IndexFor( const QString &strName ) const
    {
        const auto strKey = strName.toCaseFolded();
        const auto Row = std::lower_bound( m_Rows.cbegin(), m_Rows.cend(), strKey );

        return Row != m_Rows.cend() && *Row == strKey ? index( int( Row - m_Rows.cbegin() ) ) : QModelIndex{};
    }

    QVariant data( const QModelIndex &IndexValue, int iRole ) const override
    {
        const auto *pItem = Texture( IndexValue );

        if ( !pItem )
            return {};

        switch ( iRole )
        {
        case Qt::DisplayRole:
            return pItem->strName;
        case Qt::ToolTipRole:
            return QStringLiteral( "%1<br>%2 × %3 px<br>%4" ).arg( pItem->strName.toHtmlEscaped() ).arg( pItem->Image.width() ).arg( pItem->Image.height() ).arg( pItem->strArchivePath.toHtmlEscaped() );
        case CHECKER_ROLE:
            return m_bAlpha && ( !pItem->DecalImage.isNull() || pItem->strName.startsWith( '{' ) );
        case IMAGE_ROLE:
        {
            if ( m_bAlpha )
                return pItem->DecalImage.isNull() ? pItem->Image : pItem->DecalImage;

            if ( !pItem->strName.startsWith( '{' ) )
                return pItem->Image;

            const auto iKey = pItem->Image.cacheKey();

            if ( auto pCached = m_Opaque.object( iKey ) )
                return *pCached;

            auto Image = pItem->Image.copy();

            for ( int iY = 0; iY < Image.height(); ++iY )
            {
                auto pPixels = Image.scanLine( iY );

                for ( int iX = 0; iX < Image.width(); ++iX )
                    pPixels[iX * 4 + 3] = 255;
            }

            m_Opaque.insert( iKey, new QImage( Image ), int( Image.sizeInBytes() / 1024 + 1 ) );

            return Image;
        }
        case THUMBNAIL_EDGE_ROLE:
            return m_iThumbnailEdge;
        default:
            return {};
        }
    }

private:
    const CTextureCatalog &m_Catalog;
    QSet<QString> m_Used;
    QStringList m_Rows;
    int m_iThumbnailEdge{};
    bool m_bAlpha = true;
    mutable QCache<qint64, QImage> m_Opaque{ 16384 };
};

class CTextureTile final : public QStyledItemDelegate
{
public:
    explicit CTextureTile( QObject *pParent )
        : QStyledItemDelegate( pParent )
    {
    }

    QSize sizeHint( const QStyleOptionViewItem &Option, const QModelIndex &IndexValue ) const override
    {
        const int iEdge = IndexValue.data( THUMBNAIL_EDGE_ROLE ).toInt();
        const QSize Area = iEdge ? QSize( iEdge, iEdge ) : IndexValue.data( IMAGE_ROLE ).value<QImage>().size();
        const int nWidth = iEdge ? iEdge : std::max( Area.width(), std::min( 128, Option.fontMetrics.horizontalAdvance( IndexValue.data().toString() ) + 4 ) );

        return { nWidth + 2 * TILE_MARGIN,
                 Area.height() + Option.fontMetrics.height() + 2 * TILE_MARGIN };
    }

    void paint( QPainter *pPainter, const QStyleOptionViewItem &Option, const QModelIndex &IndexValue ) const override
    {
        const auto Image = IndexValue.data( IMAGE_ROLE ).value<QImage>();

        if ( Image.isNull() )
            return;

        const QString strName = IndexValue.data( Qt::DisplayRole ).toString();
        const int iEdge = IndexValue.data( THUMBNAIL_EDGE_ROLE ).toInt();
        const int nImageAreaHeight = iEdge ? iEdge : Image.height();
        const QSize Display = iEdge ? Image.size().scaled( iEdge, iEdge, Qt::KeepAspectRatio ).expandedTo( { 1, 1 } )
                                    : Image.size();
        const QRect Contents = Option.rect.adjusted( TILE_MARGIN, TILE_MARGIN, -TILE_MARGIN, -TILE_MARGIN );
        const QRect Target( Contents.left() + ( Contents.width() - Display.width() ) / 2,
                            Contents.top() + ( nImageAreaHeight - Display.height() ) / 2,
                            Display.width(), Display.height() );
        const QRect Label( Contents.left(), Contents.top() + nImageAreaHeight,
                           Contents.width(), Option.fontMetrics.height() );
        const bool bSelected = Option.state.testFlag( QStyle::State_Selected );
        pPainter->save();
        pPainter->setClipRect( Option.rect, Qt::IntersectClip );
        const QColor Strip = bSelected ? QColor( 255, 202, 74 ) : QColor( 17, 40, 154 );
        pPainter->fillRect( Contents, Qt::black );

        if ( IndexValue.data( CHECKER_ROLE ).toBool() )
        {
            const auto Visible = Target.intersected( pPainter->clipBoundingRect().toAlignedRect() );
            pPainter->fillRect( Visible, QColor( 75, 75, 75 ) );

            for ( int iY = Target.top() + std::max( 0, ( Visible.top() - Target.top() ) / 8 ) * 8; iY <= Visible.bottom(); iY += 8 )
                for ( int iX = Target.left() + std::max( 0, ( Visible.left() - Target.left() ) / 8 ) * 8; iX <= Visible.right(); iX += 8 )
                    if ( ( ( ( iX - Target.left() ) / 8 + ( iY - Target.top() ) / 8 ) & 1 ) == 0 )
                        pPainter->fillRect( QRect( iX, iY, 8, 8 ).intersected( Target ), QColor( 112, 112, 112 ) );
        }

        pPainter->setRenderHint( QPainter::SmoothPixmapTransform, false );
        pPainter->drawImage( Target, Image );
        pPainter->setFont( Option.font );
        pPainter->fillRect( Label, Strip );

        if ( bSelected )
        {
            pPainter->setPen( Strip );
            pPainter->drawRect( Contents.adjusted( 0, 0, -1, -1 ) );
        }

        pPainter->setPen( bSelected ? Qt::black : Qt::white );
        const QRect Caption = Label.adjusted( 2, 0, -2, 0 );
        pPainter->drawText( Caption, Qt::AlignLeft | Qt::AlignVCenter,
                            Option.fontMetrics.elidedText( strName, Qt::ElideRight, Caption.width() ) );
        pPainter->restore();
    }
};

class CTextureLibraryDialog final : public QDialog
{
public:
    CTextureLibraryDialog( QWidget &Parent, QSettings &Settings, QSettings &State, CTextureCatalog &Catalog, const QString &strCurrent,
                           const QStringList &Used, const QStringList &Recent, const QString &strGroup, bool bChooseOnly, const QString &strProfile, const QString &strMap )
        : QDialog( &Parent ), m_Settings( Settings ), m_State( State ), m_Catalog( Catalog ), m_RecentNames( Recent ), m_bChooseOnly( bChooseOnly )
    {
        setObjectName( "TextureLibrary" );
        setWindowTitle( tr( "Textures" ) );
        const int iFrame = style()->pixelMetric( QStyle::PM_MdiSubWindowFrameWidth, nullptr, this );
        const int iTitle = style()->pixelMetric( QStyle::PM_TitleBarHeight, nullptr, this );
        const QSize Available = Parent.screen()->availableGeometry().size() - QSize( 2 * iFrame, 2 * iFrame + iTitle );
        resize( QSize( 988, 744 ).boundedTo( Available ) );

        auto pLayout = new QVBoxLayout( this );
        pLayout->setContentsMargins( 0, 0, 0, 0 );
        pLayout->setSpacing( 0 );

        m_pList = new QListView;
        m_pList->setObjectName( "TextureList" );
        m_pList->setAccessibleName( tr( "Texture gallery" ) );
        m_pList->setViewMode( QListView::IconMode );
        m_pList->setMovement( QListView::Static );
        m_pList->setResizeMode( QListView::Adjust );
        m_pList->setLayoutMode( QListView::Batched );
        m_pList->setBatchSize( 128 );
        m_pList->setSpacing( 0 );
        m_pList->setFrameShape( QFrame::NoFrame );
        m_pList->setVerticalScrollMode( QAbstractItemView::ScrollPerPixel );
        m_pList->setHorizontalScrollMode( QAbstractItemView::ScrollPerPixel );

        auto GalleryPalette = m_pList->palette();
        GalleryPalette.setColor( QPalette::Base, Qt::black );
        m_pList->setPalette( GalleryPalette );

        m_pModel = new CTextureListModel( m_Catalog, Used, m_pList );
        m_pList->setModel( m_pModel );
        m_pList->setItemDelegate( new CTextureTile( m_pList ) );

        if ( !m_bChooseOnly )
        {
            m_strKey = "TextureLibrary/" + QString::fromLatin1( strProfile.toUtf8().toHex() ) + "/";
            InitializeTabs( *pLayout );
        }

        pLayout->addWidget( m_pList, 1 );
        m_pErrors = new QPlainTextEdit;
        m_pErrors->setObjectName( "TextureLibraryError" );
        m_pErrors->setReadOnly( true );
        m_pErrors->setMaximumHeight( 90 );
        m_pErrors->hide();
        pLayout->addWidget( m_pErrors );

        auto pControls = new QGridLayout;
        pControls->setContentsMargins( 4, 3, 4, 3 );
        pControls->setSpacing( 4 );
        pControls->setColumnStretch( 1, 2 );
        pControls->setColumnStretch( 2, 1 );
        pLayout->addLayout( pControls );

        auto pSizeRow = new QHBoxLayout;
        pControls->addLayout( pSizeRow, 0, 0 );

        auto pSizeLabel = new QLabel( tr( "Size" ) );
        pSizeRow->addWidget( pSizeLabel );

        m_pThumbnail = new QComboBox;
        m_pThumbnail->setObjectName( "TextureThumbnailSize" );

        for ( int iEdge : { 32, 64, 128 } )
            m_pThumbnail->addItem( tr( "%1 × %1" ).arg( iEdge ), iEdge );

        m_pThumbnail->addItem( tr( "Native" ), 0 );
        m_pThumbnail->setCurrentIndex( m_pThumbnail->findData( 128 ) );
        pSizeLabel->setBuddy( m_pThumbnail );
        pSizeRow->addWidget( m_pThumbnail, 1 );

        auto pAlpha = new QCheckBox( tr( "Show alpha" ) );
        pAlpha->setObjectName( "TextureShowAlpha" );
        pAlpha->setToolTip( tr( "Show masked textures and decal opacity on a checkerboard" ) );
        pAlpha->setChecked( m_Settings.value( "Options/textureBrowserAlpha", true ).toBool() );
        m_pModel->SetAlphaDisplay( pAlpha->isChecked() );
        pSizeRow->addWidget( pAlpha );
        connect( pAlpha, &QCheckBox::toggled, this, [this]( bool bEnabled )
                 {
                     m_pModel->SetAlphaDisplay( bEnabled );
                     m_Settings.setValue( "Options/textureBrowserAlpha", bEnabled );
                 } );

        auto pFilterRow = new QHBoxLayout;
        pControls->addLayout( pFilterRow, 0, 1 );

        auto pFilterLabel = new QLabel( tr( "Filter" ) );
        pFilterRow->addWidget( pFilterLabel );

        m_pName = new QLineEdit;
        m_pName->setObjectName( "TextureNameFilter" );
        m_pName->setAccessibleName( tr( "Texture name filter" ) );
        m_pName->setClearButtonEnabled( true );
        if ( !m_bChooseOnly )
            m_pName->setText( m_Settings.value( "TextureLibrary/nameFilter" ).toString() );
        else if ( !m_Catalog.Find( strCurrent ) )
            m_pName->setText( strCurrent );

        pFilterLabel->setBuddy( m_pName );
        pFilterRow->addWidget( m_pName, 1 );

        auto pSelection = new QHBoxLayout;
        pControls->addLayout( pSelection, 0, 2 );

        m_pMaterial = new QLabel;
        m_pMaterial->setObjectName( "TextureSelection" );
        m_pMaterial->setAccessibleName( tr( "Selected texture" ) );
        m_pMaterial->setTextFormat( Qt::PlainText );
        pSelection->addWidget( m_pMaterial, 1 );

        m_pDimensions = new QLabel;
        m_pDimensions->setObjectName( "TextureDimensions" );
        pSelection->addWidget( m_pDimensions );

        m_pUsed = new QCheckBox( tr( "Only used textures" ) );
        m_pUsed->setObjectName( "TextureUsedOnly" );
        pControls->addWidget( m_pUsed, 1, 0 );

        auto pArchiveRow = new QHBoxLayout;
        pControls->addLayout( pArchiveRow, 1, 1 );

        m_pArchive = new QComboBox;
        m_pArchive->setAccessibleName( tr( "Texture archive" ) );
        m_pArchive->setObjectName( "TextureArchiveFilter" );
        m_pArchive->setSizeAdjustPolicy( QComboBox::AdjustToMinimumContentsLengthWithIcon );
        m_pArchive->setMinimumContentsLength( 12 );
        pArchiveRow->addWidget( m_pArchive, 1 );

        auto pArchives = new QToolButton;
        pArchives->setText( tr( "WADs" ) );
        pArchives->setAccessibleName( tr( "Manage WAD archives" ) );
        pArchives->setPopupMode( QToolButton::InstantPopup );

        auto pMenu = new QMenu( pArchives );
        pArchives->setMenu( pMenu );
        pMenu->addAction( tr( "Add WAD…" ), this, [this]
                          {
                              AddArchives();
                          } )
            ->setObjectName( "TextureAddArchive" );
        m_pRemove = pMenu->addAction( tr( "Remove WAD" ), this, [this]
                                      {
                                          RemoveArchive();
                                      } );

        m_pRemove->setObjectName( "TextureRemoveArchive" );
        pMenu->setToolTipsVisible( true );
        pArchiveRow->addWidget( pArchives );

        m_pRecent = new QComboBox;
        m_pRecent->setObjectName( "TextureRecent" );
        m_pRecent->setIconSize( QSize( 26, 26 ) );
        m_pRecent->setAccessibleName( tr( "Recent textures" ) );
        m_pRecent->setPlaceholderText( tr( "Recent textures" ) );
        pControls->addWidget( m_pRecent, 1, 2 );

        m_pMark = new QPushButton( tr( "Mark" ) );
        m_pMark->setObjectName( "TextureMark" );
        m_pMark->setAutoDefault( false );
        pControls->addWidget( m_pMark, 0, 3 );

        m_pReplace = new QPushButton( tr( "Replace…" ) );
        m_pReplace->setObjectName( "TextureReplace" );
        m_pReplace->setAutoDefault( false );
        pControls->addWidget( m_pReplace, 0, 4 );

        if ( m_bChooseOnly )
        {
            pArchives->hide();
            pMenu->setEnabled( false );
            m_pMark->hide();
            m_pReplace->hide();
        }

        m_pChoose = new QPushButton( tr( "Choose" ) );
        m_pChoose->setObjectName( "TextureChoose" );
        m_pChoose->setDefault( true );
        pControls->addWidget( m_pChoose, 1, 3 );

        auto pCancel = new QPushButton( tr( "Cancel" ) );
        pCancel->setAutoDefault( false );
        pControls->addWidget( pCancel, 1, 4 );

        connect( m_pArchive, &QComboBox::currentIndexChanged, this, [this]
                 {
                     UpdateList( SelectedMaterial() );
                 } );
        connect( m_pName, &QLineEdit::textChanged, this, [this]( const QString &strName )
                 {
                     m_EditedFilter = strName;
                     UpdateList( SelectedMaterial() );
                 } );
        connect( m_pUsed, &QCheckBox::toggled, this, [this]
                 {
                     UpdateList( SelectedMaterial() );
                 } );
        connect( m_pThumbnail, &QComboBox::currentIndexChanged, this, [this]
                 {
                     UpdateList( SelectedMaterial() );
                 } );
        connect( m_pRecent, &QComboBox::activated, this, [this]( int iIndex )
                 {
                     SelectRecent( iIndex );
                 } );
        connect( m_pList->selectionModel(), &QItemSelectionModel::currentChanged, this, [this]
                 {
                     UpdatePreview();
                 } );
        connect( m_pList, &QListView::doubleClicked, this, [this]( const QModelIndex &IndexValue )
                 {
                     Confirm( IndexValue, TextureLibraryAction::Choose );
                 } );
        connect( m_pChoose, &QPushButton::clicked, this, [this]
                 {
                     Confirm( m_pList->currentIndex(), TextureLibraryAction::Choose );
                 } );
        connect( m_pMark, &QPushButton::clicked, this, [this]
                 {
                     Confirm( m_pList->currentIndex(), TextureLibraryAction::Mark );
                 } );
        connect( m_pReplace, &QPushButton::clicked, this, [this]
                 {
                     Confirm( m_pList->currentIndex(), TextureLibraryAction::Replace );
                 } );

        auto pShortcut = new QShortcut( m_pList );
        BindShortcut( "dialog.choose", *pShortcut );
        pShortcut->setContext( Qt::WidgetShortcut );
        connect( pShortcut, &QShortcut::activated, m_pChoose, &QPushButton::click );

        connect( pCancel, &QPushButton::clicked, this, &QDialog::reject );
        RefreshCatalog( strCurrent, strGroup );

        if ( m_pTabs )
            RestoreTabs( strGroup, strMap );

        m_pName->setFocus();
        m_pName->selectAll();
    }

    ~CTextureLibraryDialog() override
    {
        if ( !m_pTabs )
            return;

        if ( m_EditedFilter )
            m_Settings.setValue( "TextureLibrary/nameFilter", *m_EditedFilter );

        StoreTab();
        QVariantList Tabs;

        for ( int i = 0; i < m_pTabs->count(); ++i )
        {
            auto Tab = m_pTabs->tabData( i ).toMap();
            Tab.insert( "title", m_pTabs->tabText( i ) );
            Tabs.append( Tab );
        }

        WriteSettingsRecord( m_State, m_strKey + "tabs", Tabs );
        m_State.setValue( m_strKey + "activeTab", m_pTabs->currentIndex() );
        m_State.setValue( m_strKey + "favorites", QStringList( m_Favorites.values() ) );
    }

    const std::optional<TextureLibraryResult_t> &Choice() const
    {
        return m_Choice;
    }

private:
    bool eventFilter( QObject *pObject, QEvent *pEvent ) override
    {
        if ( pObject == m_pTabs && pEvent->type() == QEvent::MouseButtonPress )
        {
            const auto pMouse = static_cast<QMouseEvent *>( pEvent );

            if ( pMouse->button() == Qt::MiddleButton )
            {
                CloseTab( m_pTabs->tabAt( pMouse->position().toPoint() ) );

                return true;
            }
        }

        return QDialog::eventFilter( pObject, pEvent );
    }

    void InitializeTabs( QVBoxLayout &Layout )
    {
        const auto Names = m_State.value( m_strKey + "favorites" ).toStringList();
        m_Favorites = QSet<QString>( Names.cbegin(), Names.cend() );

        auto pRow = new QHBoxLayout;
        Layout.addLayout( pRow );
        m_pTabs = new QTabBar;
        m_pTabs->setObjectName( "TextureTabs" );
        m_pTabs->setExpanding( false );
        m_pTabs->setMovable( true );
        m_pTabs->setTabsClosable( true );
        m_pTabs->installEventFilter( this );
        pRow->addWidget( m_pTabs, 1 );

        auto pMore = new QToolButton;
        auto pMenu = new QMenu( pMore );
        pMore->setText( tr( "Tabs" ) );
        pMore->setMenu( pMenu );
        pMore->setPopupMode( QToolButton::InstantPopup );
        pRow->addWidget( pMore );

        const auto fnAction = [&]( const QString &strID, const QString &strLabel, auto fnCommand )
        {
            auto pAction = pMenu->addAction( strLabel, this, fnCommand );
            pAction->setObjectName( strID );
            BindShortcut( strID, *pAction );
            addAction( pAction );
        };

        fnAction( "textures.newTab", tr( "New Tab" ), [this]
                  {
                      NewTab( false );
                  } );
        fnAction( "textures.duplicateTab", tr( "Duplicate Tab" ), [this]
                  {
                      NewTab( true );
                  } );
        fnAction( "textures.renameTab", tr( "Rename Tab" ), [this]
                  {
                      RenameTab( m_iTab );
                  } );
        fnAction( "textures.closeTab", tr( "Close Tab" ), [this]
                  {
                      CloseTab( m_iTab );
                  } );
        fnAction( "textures.nextTab", tr( "Next Tab" ), [this]
                  {
                      m_pTabs->setCurrentIndex( ( m_iTab + 1 ) % m_pTabs->count() );
                  } );
        fnAction( "textures.previousTab", tr( "Previous Tab" ), [this]
                  {
                      m_pTabs->setCurrentIndex( ( m_iTab + m_pTabs->count() - 1 ) % m_pTabs->count() );
                  } );

        auto pNew = new QToolButton;
        pNew->setText( "+" );
        pNew->setToolTip( tr( "New Tab" ) );
        pRow->addWidget( pNew );
        connect( pNew, &QToolButton::clicked, this, [this]
                 {
                     NewTab( false );
                 } );

        m_pFavorite = new QToolButton;
        m_pFavorite->setObjectName( "TextureFavorite" );
        m_pFavorite->setCheckable( true );
        m_pFavorite->setText( tr( "Favorite" ) );
        pRow->addWidget( m_pFavorite );
        m_pFavoritesOnly = new QCheckBox( tr( "Favorites" ) );
        m_pFavoritesOnly->setObjectName( "TextureFavoritesOnly" );
        pRow->addWidget( m_pFavoritesOnly );

        connect( m_pFavorite, &QToolButton::clicked, this, [this]( bool bChecked )
                 {
                     const auto strName = SelectedMaterial().toCaseFolded();

                     if ( bChecked )
                         m_Favorites.insert( strName );
                     else
                         m_Favorites.remove( strName );

                     if ( m_pFavoritesOnly->isChecked() )
                         UpdateList( strName );
                 } );
        connect( m_pFavoritesOnly, &QCheckBox::toggled, this, [this]
                 {
                     UpdateList( SelectedMaterial() );
                 } );
        connect( m_pTabs, &QTabBar::tabCloseRequested, this, &CTextureLibraryDialog::CloseTab );
        connect( m_pTabs, &QTabBar::tabBarDoubleClicked, this, &CTextureLibraryDialog::RenameTab );
        connect( m_pTabs, &QTabBar::tabMoved, this, [this]
                 {
                     m_iTab = m_pTabs->currentIndex();
                 } );
    }

    void StoreTab()
    {
        if ( m_iTab < 0 )
            return;

        m_pTabs->setTabData( m_iTab, QVariantMap{
                                         { "archive", m_pArchive->currentData() }, { "size", m_pThumbnail->currentData() }, { "filter", m_pName->text() }, { "used", m_pUsed->isChecked() }, { "favorites", m_pFavoritesOnly->isChecked() }, { "material", SelectedMaterial() }, { "scroll", m_pList->verticalScrollBar()->value() } } );
    }

    void ShowTab( int iTab )
    {
        const auto Tab = m_pTabs->tabData( iTab ).toMap();
        m_iTab = iTab;
        const QSignalBlocker Archive( m_pArchive ), Size( m_pThumbnail ), Name( m_pName ), Used( m_pUsed ), Favorites( m_pFavoritesOnly );
        m_pName->setText( Tab.value( "filter" ).toString() );
        m_pUsed->setChecked( Tab.value( "used" ).toBool() );
        m_pFavoritesOnly->setChecked( Tab.value( "favorites" ).toBool() );
        m_pArchive->setCurrentIndex( std::max( 0, m_pArchive->findData( Tab.value( "archive" ) ) ) );
        m_pThumbnail->setCurrentIndex( std::max( 0, m_pThumbnail->findData( Tab.value( "size", 128 ) ) ) );
        UpdateList( Tab.value( "material" ).toString() );
        const auto nScroll = Tab.value( "scroll" ).toInt();

        if ( nScroll > 0 )
        {
            m_pList->doItemsLayout();
            m_pList->verticalScrollBar()->setValue( nScroll );
        }
        else
            m_pList->scrollToTop();
    }

    void RestoreTabs( const QString &strGroup, const QString &strMap )
    {
        const auto Tabs = ReadSettingsRecord( m_State, m_strKey + "tabs" ).toList();

        for ( const auto &Value : Tabs )
        {
            const auto Tab = Value.toMap();
            const auto i = m_pTabs->addTab( Tab.value( "title" ).toString() );
            m_pTabs->setTabData( i, Tab );
        }

        if ( Tabs.isEmpty() )
            m_iTab = m_pTabs->addTab( tr( "Textures" ) );
        else
        {
            const int i = std::clamp( m_State.value( m_strKey + "activeTab" ).toInt(), 0, m_pTabs->count() - 1 );
            m_pTabs->setCurrentIndex( i );

            // Peter: Opening a different map or choosing a WAD in the sidebar takes priority over an old tab scope.
            if ( strMap != m_State.value( m_strKey + "lastMap" ).toString() ||
                 strGroup != m_State.value( m_strKey + "sidebarArchive" ).toString() )
            {
                auto Current = m_pTabs->tabData( i ).toMap();
                Current.insert( "archive", strGroup );
                m_pTabs->setTabData( i, Current );
            }

            ShowTab( i );
        }

        m_State.setValue( m_strKey + "lastMap", strMap );
        m_State.setValue( m_strKey + "sidebarArchive", strGroup );
        connect( m_pTabs, &QTabBar::currentChanged, this, [this]( int iTab )
                 {
                     if ( iTab >= 0 && iTab != m_iTab )
                     {
                         StoreTab();
                         ShowTab( iTab );
                     }
                 } );
    }

    void NewTab( bool bDuplicate )
    {
        StoreTab();
        const auto i = m_pTabs->addTab( bDuplicate ? m_pTabs->tabText( m_iTab ) : tr( "Textures" ) );

        if ( bDuplicate )
            m_pTabs->setTabData( i, m_pTabs->tabData( m_iTab ) );

        m_pTabs->setCurrentIndex( i );
    }

    void CloseTab( int i )
    {
        if ( i < 0 || m_pTabs->count() == 1 )
            return;

        StoreTab();
        const QSignalBlocker Quiet( m_pTabs );
        m_pTabs->removeTab( i );
        ShowTab( m_pTabs->currentIndex() );
    }

    void RenameTab( int i )
    {
        if ( i < 0 )
            return;

        const auto strTitle = QInputDialog::getText( this, tr( "Rename Tab" ), tr( "Name" ), QLineEdit::Normal, m_pTabs->tabText( i ) ).trimmed();

        if ( !strTitle.isEmpty() )
            m_pTabs->setTabText( i, strTitle );
    }

    QString SelectedMaterial() const
    {
        const auto *pTexture = m_pModel->Texture( m_pList->currentIndex() );

        return pTexture ? pTexture->strName : QString{};
    }

    void UpdateList( const QString &strMaterial )
    {
        const QString strArchive = m_pArchive->currentData().toString();
        const int iEdge = m_pThumbnail->currentData().toInt();
        const bool bLocal = m_Catalog.LocalArchivePaths().contains( strArchive );
        m_pRemove->setEnabled( !m_bChooseOnly && bLocal );
        m_pRemove->setToolTip( strArchive.isEmpty() || bLocal ? QString{} : tr( "Manage configured WADs in Options > Textures." ) );
        m_pArchive->setToolTip( QDir::toNativeSeparators( strArchive ) );
        m_pList->setUniformItemSizes( iEdge != 0 );
        m_pModel->Filter( strArchive, m_pName->text(), m_pUsed->isChecked(), iEdge, m_pFavoritesOnly && m_pFavoritesOnly->isChecked() ? &m_Favorites : nullptr );
        const auto Match = m_pModel->IndexFor( strMaterial );
        m_pList->setCurrentIndex( Match.isValid() ? Match : m_pModel->index( 0 ) );
        UpdatePreview();
    }

    void UpdatePreview()
    {
        const auto *pTexture = m_pModel->Texture( m_pList->currentIndex() );
        const bool bAvailable = pTexture != nullptr;

        if ( m_pFavorite )
        {
            m_pFavorite->setEnabled( bAvailable );
            m_pFavorite->setChecked( bAvailable && m_Favorites.contains( pTexture->strName.toCaseFolded() ) );
        }

        m_pChoose->setEnabled( bAvailable );
        m_pMark->setEnabled( bAvailable && !m_bChooseOnly );
        m_pReplace->setEnabled( bAvailable && !m_bChooseOnly );
        m_pMaterial->setText( bAvailable ? pTexture->strName : tr( "No matching textures" ) );
        m_pMaterial->setToolTip( bAvailable ? QDir::toNativeSeparators( pTexture->strArchivePath ) : QString{} );
        m_pDimensions->setText( bAvailable ? tr( "%1 × %2 px" ).arg( pTexture->Image.width() ).arg( pTexture->Image.height() )
                                           : QString{} );
    }

    void RefreshCatalog( const QString &strMaterial, const std::optional<QString> &InitialGroup = {} )
    {
        PopulateTextureGroups( *m_pArchive, m_Catalog.ArchivePaths(),
                               InitialGroup.value_or( m_pArchive->currentData().toString() ), tr( "All archives" ) );

        m_pRecent->clear();
        QSet<QString> Seen;

        for ( const QString &strName : m_RecentNames )
        {
            const auto *pItem = m_Catalog.Find( strName );

            if ( pItem && !Seen.contains( pItem->strName.toCaseFolded() ) )
            {
                Seen.insert( pItem->strName.toCaseFolded() );
                m_pRecent->addItem( TextureListThumbnail( pItem->Image, devicePixelRatioF() ), pItem->strName );
            }
        }

        m_pRecent->setCurrentIndex( -1 );
        m_pRecent->setEnabled( m_pRecent->count() != 0 );
        UpdateList( strMaterial );
    }

    void SelectRecent( int iIndex )
    {
        const QString strMaterial = m_pRecent->itemText( iIndex );
        m_pRecent->setCurrentIndex( -1 );

        if ( const auto Match = m_pModel->IndexFor( strMaterial ); Match.isValid() )
        {
            m_pList->setCurrentIndex( Match );
            m_pList->scrollTo( Match );
        }
        else
        {
            const QSignalBlocker BlockArchive( m_pArchive );
            const QSignalBlocker BlockName( m_pName );
            const QSignalBlocker BlockUsed( m_pUsed );
            m_pArchive->setCurrentIndex( 0 );
            m_pName->clear();
            m_pUsed->setChecked( false );

            if ( m_pFavoritesOnly )
                m_pFavoritesOnly->setChecked( false );

            UpdateList( strMaterial );
            m_pList->scrollTo( m_pList->currentIndex() );
        }
    }

    void AddArchives()
    {
        const auto Paths = QFileDialog::getOpenFileNames( this, tr( "Add texture archives" ), {},
                                                          tr( "WAD archives (*.wad *.WAD);;All files (*)" ) );

        if ( Paths.isEmpty() )
            return;

        const QString strMaterial = SelectedMaterial();
        QStringList Errors;

        for ( const QString &strPath : Paths )
        {
            const QString strError = m_Catalog.AddWAD( strPath );

            if ( !strError.isEmpty() )
                Errors.append( tr( "%1 - %2" ).arg( strPath, strError ) );
        }

        m_pErrors->setPlainText( Errors.join( u'\n' ) );
        m_pErrors->setVisible( !Errors.isEmpty() );
        RefreshCatalog( strMaterial );
    }

    void RemoveArchive()
    {
        const QString strPath = m_pArchive->currentData().toString();

        if ( strPath.isEmpty() )
            return;

        const QString strMaterial = SelectedMaterial();
        m_Catalog.RemoveWAD( strPath );
        m_pErrors->clear();
        m_pErrors->hide();
        RefreshCatalog( strMaterial );
    }

    void Confirm( const QModelIndex &IndexValue, TextureLibraryAction ActionValue )
    {
        if ( m_bChooseOnly && ActionValue != TextureLibraryAction::Choose )
            return;

        if ( const auto *pTexture = m_pModel->Texture( IndexValue ) )
        {
            m_Choice = TextureLibraryResult_t{ pTexture->strName, ActionValue, m_pArchive->currentData().toString() };
            accept();
        }
    }

    QTabBar *m_pTabs{};
    int m_iTab = -1;
    QString m_strKey;
    QSet<QString> m_Favorites;
    QToolButton *m_pFavorite{};
    QCheckBox *m_pFavoritesOnly{};
    QSettings &m_Settings;
    QSettings &m_State;
    std::optional<QString> m_EditedFilter;
    CTextureCatalog &m_Catalog;
    QStringList m_RecentNames;
    bool m_bChooseOnly;
    QComboBox *m_pArchive{};
    QComboBox *m_pThumbnail{};
    QComboBox *m_pRecent{};
    QLineEdit *m_pName{};
    QCheckBox *m_pUsed{};
    QListView *m_pList{};
    CTextureListModel *m_pModel{};
    QLabel *m_pMaterial{};
    QLabel *m_pDimensions{};
    QPlainTextEdit *m_pErrors{};
    QAction *m_pRemove{};
    QPushButton *m_pChoose{};
    QPushButton *m_pMark{};
    QPushButton *m_pReplace{};
    std::optional<TextureLibraryResult_t> m_Choice;
};

}

void InstallTextureListThumbnails( QComboBox &Box, std::function<const CTextureCatalog *()> fnCatalog )
{
    Box.setItemDelegate( new CTextureListDelegate( Box, std::move( fnCatalog ) ) );
}

void PopulateTextureGroups( QComboBox &Combo, const QStringList &Paths, const QString &strSelected, const QString &strAllLabel )
{
    const QSignalBlocker Quiet( &Combo );
    Combo.clear();
    Combo.addItem( strAllLabel );
    QHash<QString, int> Filenames;

    for ( const auto &strPath : Paths )
        ++Filenames[QFileInfo( strPath ).fileName().toCaseFolded()];

    for ( const auto &strPath : Paths )
    {
        const auto strFilename = QFileInfo( strPath ).fileName();
        const auto strFullPath = QDir::toNativeSeparators( strPath );
        Combo.addItem( Filenames.value( strFilename.toCaseFolded() ) > 1 ? strFullPath : strFilename, strPath );
        Combo.setItemData( Combo.count() - 1, strFullPath, Qt::ToolTipRole );
    }

    Combo.setCurrentIndex( std::max( 0, Combo.findData( strSelected ) ) );
}

std::optional<TextureLibraryResult_t> BrowseTextures( QWidget &Parent, QSettings &Settings, CTextureCatalog &Catalog,
                                                      const QString &strCurrent, const QStringList &Used, const QStringList &Recent, const QString &strGroup, bool bChooseOnly, const QString &strProfile, const QString &strMap )
{
    auto Layout = OpenLayoutSettings();
    auto &State = PortableDataDirectory().isEmpty() ? Settings : Layout;
    CTextureLibraryDialog Dialog( Parent, Settings, State, Catalog, strCurrent, Used, Recent, strGroup, bChooseOnly, strProfile, strMap );
    ApplyDialogStyle( Dialog );

    return Dialog.exec() == QDialog::Accepted ? Dialog.Choice() : std::nullopt;
}

}
