#include "application_identity.h"
#include "asset_browser.h"

#include "asset_gallery.h"
#include "asset_preview.h"
#include "game_profiles.h"
#include "sound_browser.h"
#include "steam_olive_palette.h"
#include "stock_entity_visuals.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDirListing>
#include <QFile>
#include <QFileInfo>
#include <QFuture>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPalette>
#include <QPushButton>
#include <QPointer>
#include <QScreen>
#include <QSet>
#include <QSettings>
#include <QSignalBlocker>
#include <QSlider>
#include <QSplitter>
#include <QStyleFactory>
#include <QThreadPool>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QtEndian>

#include <algorithm>
#include <atomic>
#include <memory>

namespace pble
{
    namespace
    {
        QString FolderName( AssetKind KindValue )
        {
            switch ( KindValue )
            {
            case AssetKind::Model:
                return "models";
            case AssetKind::Sprite:
                return "sprites";
            case AssetKind::Sound:
                return "sound";
            default:
                return {};
            }
        }

        QString Title( AssetKind KindValue )
        {
            switch ( KindValue )
            {
            case AssetKind::Model:
                return QObject::tr( "Model Browser" );
            case AssetKind::Sprite:
                return QObject::tr( "Sprite Browser" );
            case AssetKind::Sound:
                return QObject::tr( "Sound Browser" );
            default:
                return {};
            }
        }

        void Olive( QWidget &Host )
        {
            auto pFusion = QStyleFactory::create( "Fusion" );

            if ( pFusion )
            {
                pFusion->setParent( &Host );
                Host.setStyle( pFusion );

                for ( auto pChild : Host.findChildren<QWidget *>() )
                    pChild->setStyle( pFusion );
            }

            Host.setPalette( SteamOlivePalette() );
            Host.setAutoFillBackground( true );
        }

        struct Entry_t
        {
            QString strKey;
            QString strDirectory;
            QString strSource;
            QString strFullPath;
            QStringList Recordings;
            QString strDescription;
        };

        bool StudioBody( const QString &strPath )
        {
            QFile File( strPath );

            if ( !File.open( QIODevice::ReadOnly ) )
                return false;

            const auto Header = File.read( 208 );

            if ( Header.size() < 208 || !Header.startsWith( "IDST" ) )
                return false;

            return qFromLittleEndian<qint32>( Header.constData() + 4 ) == 10 &&
                   qFromLittleEndian<qint32>( Header.constData() + 204 ) > 0;
        }

        QList<Entry_t> Scan( const GameProfile_t &Profile, AssetKind KindValue, const SoundBinding_t &BindingValue,
                             const std::atomic_bool *pCancelled = nullptr )
        {
            QList<Entry_t> ResultValue;
            QSet<QString> Keys;
            const auto strFolder = FolderName( KindValue );
            const QStringList Extensions = KindValue == AssetKind::Model ? QStringList{ "*.mdl" } : KindValue == AssetKind::Sprite ? QStringList{ "*.spr" }
                                                                                                                                   : QStringList{ "*.wav", "*.mp3", "*.ogg", "*.opus" };
            const auto Roots = KindValue != AssetKind::Sound || BindingValue.KindValue == SoundKind::Files ? Profile.ResourceRoots() : QStringList{};

            for ( const auto &strSource : Roots )
            {
                const auto strRoot = QFileInfo( QDir( strSource ).filePath( strFolder ) ).canonicalFilePath();

                if ( strRoot.isEmpty() )
                    continue;

                const QDir Base( strRoot );

                for ( const auto &File : QDirListing( strRoot, Extensions, QDirListing::IteratorFlag::FilesOnly | QDirListing::IteratorFlag::Recursive ) )
                {
                    if ( pCancelled && pCancelled->load( std::memory_order_relaxed ) )
                        return {};

                    const auto strFull = File.fileInfo().canonicalFilePath();
                    const auto strRelative = Base.relativeFilePath( strFull );

                    if ( strFull.isEmpty() || !QDir::isRelativePath( strRelative ) || strRelative == ".." || strRelative.startsWith( "../" ) )
                        continue;

                    const auto strFolded = strRelative.toCaseFolded();

                    if ( Keys.contains( strFolded ) )
                        continue;

                    Keys.insert( strFolded );

                    if ( KindValue == AssetKind::Model && !StudioBody( strFull ) )
                        continue;

                    const auto strDir = QFileInfo( strRelative ).path();
                    ResultValue.append( { KindValue == AssetKind::Sound ? strRelative : strFolder + "/" + strRelative,
                                          strDir == "." ? QString{} : strDir,
                                          strSource,
                                          strFull,
                                          {},
                                          {} } );
                }
            }

            if ( KindValue == AssetKind::Sound )
                for ( auto Sound : DefinedBrowserSounds( Profile, BindingValue ) )
                    ResultValue.push_back( { std::move( Sound.strKey ), std::move( Sound.strCollection ), std::move( Sound.strSource ), {}, std::move( Sound.Files ), std::move( Sound.strDescription ) } );

            if ( BindingValue.KindValue != SoundKind::Presets )
                std::sort( ResultValue.begin(), ResultValue.end(), []( const Entry_t &A, const Entry_t &B )
                           {
                               return A.strKey.compare( B.strKey, Qt::CaseInsensitive ) < 0;
                           } );

            return ResultValue;
        }

        class CFileList final : public QTreeWidget
        {
        public:
            bool MouseSelecting() const
            {
                return m_bMouseSelecting;
            }

        protected:
            void mousePressEvent( QMouseEvent *pEvent ) override
            {
                m_bMouseSelecting = true;
                QTreeWidget::mousePressEvent( pEvent );
                m_bMouseSelecting = false;
            }

        private:
            bool m_bMouseSelecting{};
        };

        class CBrowser final : public QDialog
        {
        public:
            CBrowser( QWidget &Parent, const GameProfile_t &Profile, AssetKind KindValue, const QString &strCurrent, const SoundBinding_t &BindingValue )
                : QDialog( &Parent ), m_Profile( Profile ), m_Kind( KindValue ), m_strPrefix( "AssetBrowsers/" + FolderName( KindValue ) +
                                                                                              ( KindValue == AssetKind::Sound ? QString::number( int( BindingValue.KindValue ) ) : QString{} ) + "/" ),
                  m_Audition( this )
            {
                setObjectName( KindValue == AssetKind::Model ? "ModelBrowser" : KindValue == AssetKind::Sprite ? "SpriteBrowser"
                                                                                                               : "SoundBrowser" );
                setWindowTitle( Title( KindValue ) );
                resize( ( KindValue == AssetKind::Sound ? QSize( 850, 580 ) : ( KindValue == AssetKind::Model ? QSize( 1530, 740 ) : QSize( 1120, 700 ) ) ).boundedTo( screen()->availableSize() ) );

                auto pLayout = new QVBoxLayout( this );
                auto pSplit = new QSplitter( Qt::Horizontal );
                pSplit->setChildrenCollapsible( false );
                pLayout->addWidget( pSplit, 1 );

                auto pBrowser = new QWidget;
                auto pLeft = new QVBoxLayout( pBrowser );
                pLeft->setContentsMargins( 0, 0, 0, 0 );

                auto pRoots = new QHBoxLayout;
                pRoots->addWidget( new QLabel( tr( "Mod filter" ) ) );

                m_pSources = new QComboBox;
                m_pSources->setObjectName( "AssetSource" );

                if ( KindValue != AssetKind::Sound )
                {
                    m_pSources->setSizeAdjustPolicy( QComboBox::AdjustToMinimumContentsLengthWithIcon );
                    m_pSources->setMinimumContentsLength( 10 );
                }

                UpdateSources();
                pRoots->addWidget( m_pSources, 1 );

                if ( KindValue != AssetKind::Sound )
                {
                    m_pRescan = new QPushButton( tr( "Rescan" ) );
                    m_pRescan->setObjectName( "AssetRescan" );
                    m_pRescan->setAutoDefault( false );
                    pRoots->addWidget( m_pRescan );
                    connect( m_pRescan, &QPushButton::clicked, this, [this]
                             {
                                 RescanFiles();
                             } );
                }

                pLeft->addLayout( pRoots );

                auto pSearch = new QHBoxLayout;
                pSearch->addWidget( new QLabel( tr( "Filter" ) ) );

                m_pFilter = new QLineEdit;
                m_pFilter->setObjectName( "AssetFilter" );
                m_pFilter->setClearButtonEnabled( true );
                pSearch->addWidget( m_pFilter, 1 );
                pLeft->addLayout( pSearch );

                auto pTreeSplit = new QSplitter( Qt::Vertical );
                pLeft->addWidget( pTreeSplit, 1 );

                m_pFolders = new QTreeWidget;
                m_pFolders->setObjectName( "AssetFolders" );
                m_pFolders->setHeaderHidden( true );
                pTreeSplit->addWidget( m_pFolders );

                m_pFiles = new CFileList;
                m_pFiles->setObjectName( "AssetFiles" );
                m_pFiles->setRootIsDecorated( false );
                m_pFiles->setUniformRowHeights( true );
                m_pFiles->setAlternatingRowColors( true );
                m_pFiles->setHeaderLabels( { tr( "Asset" ), tr( "Mod" ) } );

                if ( KindValue != AssetKind::Sound )
                    m_pFiles->header()->setStretchLastSection( false );

                m_pFiles->header()->setSectionResizeMode( 0, QHeaderView::Stretch );
                m_pFiles->header()->setSectionResizeMode( 1, QHeaderView::ResizeToContents );
                pTreeSplit->addWidget( m_pFiles );
                pTreeSplit->setSizes( KindValue == AssetKind::Sound ? QList<int>{ 160, 260 } : QList<int>{ 285, 155 } );

                m_pRecursive = new QCheckBox( tr( "Include subfolders" ) );
                m_pRecursive->setObjectName( "AssetRecursive" );
                pLeft->addWidget( m_pRecursive );
                pSplit->addWidget( pBrowser );

                if ( KindValue == AssetKind::Sound )
                {
                    pSplit->addWidget( CreateSoundControls() );
                }
                else
                {
                    const bool bModel = KindValue == AssetKind::Model;
                    auto pRight = new QSplitter( bModel ? Qt::Horizontal : Qt::Vertical );
                    pRight->setChildrenCollapsible( false );
                    m_pGallery = new AssetGallery( KindValue, m_Profile, m_pFiles->model() );
                    pRight->addWidget( m_pGallery );

                    auto pSizeRow = new QHBoxLayout;
                    auto pSizeLabel = new QLabel( tr( "Thumbnail size" ) );
                    auto pSize = new QSlider( Qt::Horizontal );
                    pSize->setObjectName( "AssetThumbnailSize" );
                    pSize->setAccessibleName( pSizeLabel->text() );
                    pSizeLabel->setBuddy( pSize );
                    pSize->setRange( AssetGallery::MIN_TILE_WIDTH, AssetGallery::MAX_TILE_WIDTH );
                    pSize->setPageStep( 24 );
                    pSize->setValue( OpenEditorSettings().value( m_strPrefix + "tileWidth", AssetGallery::DEFAULT_TILE_WIDTH ).toInt() );
                    m_pGallery->SetTileWidth( pSize->value() );
                    connect( pSize, &QSlider::valueChanged, m_pGallery, &AssetGallery::SetTileWidth );
                    pSizeRow->addWidget( pSizeLabel );
                    pSizeRow->addWidget( pSize, 1 );
                    pLeft->addLayout( pSizeRow );
                    m_pThumbnailSize = pSize;

                    m_pPreview = new CAssetPreview( nullptr, bModel ? Qt::Vertical : Qt::Horizontal );
                    m_pPreview->setObjectName( "BrowserAssetPreview" );
                    pRight->addWidget( m_pPreview );
                    pRight->setStretchFactor( 0, 1 );
                    pRight->setSizes( bModel ? QList<int>{ 780, 445 } : QList<int>{ 455, 135 } );
                    connect( m_pPreview, &CAssetPreview::modelFrameChanged, m_pGallery, &AssetGallery::SetModelFrame );
                    connect( m_pPreview, &CAssetPreview::spriteFrameChanged, m_pGallery, &AssetGallery::SetSpriteFrame );
                    pSplit->addWidget( pRight );

                    auto pFull = new QHBoxLayout;
                    pFull->addWidget( new QLabel( tr( "Full path" ) ) );

                    m_pFullPath = new QLineEdit;
                    m_pFullPath->setObjectName( "AssetFullPath" );
                    m_pFullPath->setReadOnly( true );
                    pFull->addWidget( m_pFullPath, 1 );
                    pLayout->addLayout( pFull );
                    connect( m_pGallery, &AssetGallery::fileSelected, this, [this]( const QModelIndex &SourceValue )
                             {
                                 m_pFiles->setCurrentIndex( SourceValue );
                             } );
                    connect( m_pGallery, &AssetGallery::fileActivated, this, [this]
                             {
                                 if ( Chosen() )
                                     accept();
                             } );
                }

                pSplit->setSizes( KindValue == AssetKind::Sound ? QList<int>{ 500, 300 } : ( KindValue == AssetKind::Model ? QList<int>{ 270, 1225 } : QList<int>{ 270, 810 } ) );

                auto pFooter = new QHBoxLayout;
                pFooter->addWidget( new QLabel( tr( "Selected asset" ) ) );

                m_pPath = new QLineEdit;
                m_pPath->setObjectName( "AssetPath" );
                m_pPath->setReadOnly( true );
                pFooter->addWidget( m_pPath, 1 );

                m_pButtons = new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel );
                pFooter->addWidget( m_pButtons );
                pLayout->addLayout( pFooter );
                connect( m_pButtons, &QDialogButtonBox::accepted, this, &CBrowser::accept );
                connect( m_pButtons, &QDialogButtonBox::rejected, this, &CBrowser::reject );
                connect( m_pFiles, &QTreeWidget::itemDoubleClicked, this, [this]
                         {
                             if ( Chosen() )
                                 accept();
                         } );
                connect( m_pFiles, &QTreeWidget::currentItemChanged, this, [this]
                         {
                             PreviewSelection( !m_pFiles->MouseSelecting() );
                         } );
                connect( m_pFiles, &QTreeWidget::itemClicked, this, [this]
                         {
                             if ( m_Kind == AssetKind::Sound && m_pAutoPlay->isChecked() && m_pSoundPlay->isEnabled() )
                                 m_Audition.Play( Recordings() );
                         } );

                auto pCurrentItem = ReplaceEntries( Scan( Profile, KindValue, BindingValue ), QDir::fromNativeSeparators( strCurrent.trimmed() ) );
                auto Prefs = OpenEditorSettings();
                restoreGeometry( Prefs.value( m_strPrefix + ( m_Kind == AssetKind::Model ? "wideGeometry" : "geometry" ) ).toByteArray() );
                m_pRecursive->setChecked( Prefs.value( m_strPrefix + "recursive", true ).toBool() );
                const auto strPreviousFolder = Prefs.value( m_strPrefix + "folder" ).toString();

                if ( !pCurrentItem )
                {
                    m_pFilter->setText( Prefs.value( m_strPrefix + "filter" ).toString() );
                    const int iSourceIndex = m_pSources->findData( Prefs.value( m_strPrefix + "root" ).toString() );
                    m_pSources->setCurrentIndex( std::max( 0, iSourceIndex ) );

                    if ( m_Directories.contains( strPreviousFolder ) )
                        m_pFolders->setCurrentItem( m_Directories.value( strPreviousFolder ) );
                }
                else
                {
                    const auto &Entry = m_Entries[pCurrentItem->data( 0, Qt::UserRole ).toInt()];
                    m_pFolders->setCurrentItem( m_pRecursive->isChecked() ? m_Directories.value( {} ) : m_Directories.value( Entry.strDirectory ) );
                }

                connect( m_pSources, &QComboBox::currentIndexChanged, this, [this]
                         {
                             FilterEntries();
                         } );
                connect( m_pFolders, &QTreeWidget::currentItemChanged, this, [this]
                         {
                             FilterEntries();
                         } );
                connect( m_pRecursive, &QCheckBox::toggled, this, [this]
                         {
                             FilterEntries();
                         } );
                connect( m_pFilter, &QLineEdit::textChanged, this, [this]
                         {
                             FilterEntries();
                         } );

                FilterEntries( pCurrentItem );
                Olive( *this );
                m_pFilter->setFocus();
            }

            ~CBrowser() override
            {
                if ( m_pScanCancelled )
                    m_pScanCancelled->store( true, std::memory_order_relaxed );

                m_Audition.m_fnStatusChanged = {};

                auto Prefs = OpenEditorSettings();
                Prefs.setValue( m_strPrefix + ( m_Kind == AssetKind::Model ? "wideGeometry" : "geometry" ), saveGeometry() );
                Prefs.setValue( m_strPrefix + "filter", m_pFilter->text() );
                Prefs.setValue( m_strPrefix + "folder", m_pFolders->currentItem()->data( 0, Qt::UserRole ).toString() );
                Prefs.setValue( m_strPrefix + "root", m_pSources->currentData() );
                Prefs.setValue( m_strPrefix + "recursive", m_pRecursive->isChecked() );

                if ( m_pThumbnailSize )
                    Prefs.setValue( m_strPrefix + "tileWidth", m_pThumbnailSize->value() );
            }

            const Entry_t *Chosen() const
            {
                const auto *pItem = m_pFiles->currentItem();

                return pItem && !pItem->isHidden() ? &m_Entries[pItem->data( 0, Qt::UserRole ).toInt()] : nullptr;
            }

        private:
            void UpdateSources()
            {
                const auto strPrevious = m_pSources->currentData().toString();
                const QSignalBlocker Quiet( m_pSources );
                m_pSources->clear();
                m_pSources->addItem( tr( "All mounted folders" ), QString{} );

                for ( const auto &strRoot : m_Profile.ResourceRoots() )
                {
                    if ( QFileInfo( QDir( strRoot ).filePath( FolderName( m_Kind ) ) ).isDir() )
                    {
                        m_pSources->addItem( QDir::toNativeSeparators( strRoot ), strRoot );
                        m_pSources->setItemData( m_pSources->count() - 1, QDir::toNativeSeparators( strRoot ), Qt::ToolTipRole );
                    }
                }

                m_pSources->setCurrentIndex( std::max( 0, m_pSources->findData( strPrevious ) ) );
            }

            QTreeWidgetItem *ReplaceEntries( QList<Entry_t> Entries, const QString &strWanted )
            {
                const QSignalBlocker QuietFolders( m_pFolders );
                const QSignalBlocker QuietFiles( m_pFiles );
                const QSignalBlocker QuietGallery( m_pGallery );
                m_Directories.clear();
                m_pFolders->clear();
                m_pFiles->clear();
                m_Entries = std::move( Entries );
                auto pRoot = AddFolder( {} );
                m_pFolders->setCurrentItem( pRoot );
                QTreeWidgetItem *pCurrent{};
                QList<QTreeWidgetItem *> Rows;
                Rows.reserve( m_Entries.size() );

                for ( int iLoopIndex = 0; iLoopIndex < m_Entries.size(); ++iLoopIndex )
                {
                    const auto &Entry = m_Entries[iLoopIndex];
                    AddFolder( Entry.strDirectory );
                    const auto strFilename = QFileInfo( Entry.strFullPath ).fileName();
                    QString strLabel;

                    if ( m_Kind == AssetKind::Sound )
                        strLabel = Entry.strDescription.isEmpty() ? Entry.strKey : Entry.strKey + "   " + Entry.strDescription;
                    else
                        strLabel = Entry.strDirectory.isEmpty() ? strFilename : Entry.strDirectory + "/" + strFilename;

                    auto pItem = new QTreeWidgetItem( { strLabel, QFileInfo( Entry.strSource ).fileName() } );
                    pItem->setData( 0, Qt::UserRole, iLoopIndex );

                    if ( m_pGallery )
                    {
                        pItem->setData( 0, AssetGallery::FILE_PATH_ROLE, Entry.strFullPath );
                        pItem->setData( 0, AssetGallery::FILENAME_ROLE, strFilename );
                        pItem->setData( 0, AssetGallery::GAME_PATH_ROLE, Entry.strKey );
                    }

                    pItem->setToolTip( 0, Entry.strFullPath.isEmpty() ? Entry.strKey : QDir::toNativeSeparators( Entry.strFullPath ) );
                    Rows.append( pItem );

                    if ( Entry.strKey.compare( strWanted, Qt::CaseInsensitive ) == 0 )
                        pCurrent = pItem;
                }

                m_pFiles->addTopLevelItems( Rows );
                m_pFolders->sortItems( 0, Qt::AscendingOrder );
                pRoot->setExpanded( true );

                return pCurrent;
            }

            void RescanFiles()
            {
                m_pRescan->setEnabled( false );
                m_pRescan->setText( tr( "Scanning…" ) );
                m_pScanCancelled = std::make_shared<std::atomic_bool>( false );
                QtFuture::makeReadyVoidFuture().then( QThreadPool::globalInstance(), [Profile = m_Profile, KindValue = m_Kind, pCancel = m_pScanCancelled]
                                                      {
                                                          return Scan( Profile, KindValue, {}, pCancel.get() );
                                                      } )
                    .then( this, [this]( QList<Entry_t> Entries )
                           {
                               m_pScanCancelled.reset();
                               const auto *pSelection = Chosen();
                               const auto strWanted = pSelection ? pSelection->strKey : QString{};
                               const auto strFolder = m_pFolders->currentItem()->data( 0, Qt::UserRole ).toString();
                               m_pGallery->ClearThumbnails();
                               m_pPreview->Clear();
                               auto pItem = ReplaceEntries( std::move( Entries ), strWanted );
                               {
                                   const QSignalBlocker Quiet( m_pFolders );
                                   m_pFolders->setCurrentItem( m_Directories.value( strFolder, m_Directories.value( {} ) ) );
                               }
                               UpdateSources();
                               FilterEntries( pItem );
                               m_pRescan->setText( tr( "Rescan" ) );
                               m_pRescan->setEnabled( true );
                           } );
            }

            QTreeWidgetItem *AddFolder( const QString &strPath )
            {
                if ( auto pExisting = m_Directories.value( strPath ) )
                    return pExisting;

                QTreeWidgetItem *pNode;

                if ( strPath.isEmpty() )
                {
                    pNode = new QTreeWidgetItem( m_pFolders, { FolderName( m_Kind ) } );
                }
                else
                {
                    const auto iSeparator = strPath.lastIndexOf( '/' );
                    auto pParent = AddFolder( iSeparator >= 0 ? strPath.left( iSeparator ) : QString{} );
                    pNode = new QTreeWidgetItem( pParent, { strPath.mid( iSeparator + 1 ) } );
                }

                pNode->setData( 0, Qt::UserRole, strPath );
                m_Directories.insert( strPath, pNode );

                return pNode;
            }

            void FilterEntries( QTreeWidgetItem *pPreferred = nullptr )
            {
                const auto strDirectory = m_pFolders->currentItem()->data( 0, Qt::UserRole ).toString();
                const auto strMod = m_pSources->currentData().toString();
                const auto strQuery = m_pFilter->text().trimmed();
                auto pActive = pPreferred ? pPreferred : m_pFiles->currentItem();
                QTreeWidgetItem *pFirst{};
                QBitArray Matches( m_pFiles->topLevelItemCount() );
                {
                    const QSignalBlocker Quiet( m_pFiles );

                    for ( int iLoopIndex = 0; iLoopIndex < m_pFiles->topLevelItemCount(); ++iLoopIndex )
                    {
                        auto pItem = m_pFiles->topLevelItem( iLoopIndex );
                        const auto &Entry = m_Entries[pItem->data( 0, Qt::UserRole ).toInt()];
                        const bool bFolder = strDirectory == Entry.strDirectory || ( m_pRecursive->isChecked() &&
                                                                                     ( strDirectory.isEmpty() || Entry.strDirectory.startsWith( strDirectory + "/" ) ) );
                        const bool bVisible = bFolder && ( strMod.isEmpty() || Entry.strSource.isEmpty() || Entry.strSource == strMod ) &&
                                              ( m_pGallery ? Entry.strKey : pItem->text( 0 ) ).contains( strQuery, Qt::CaseInsensitive );
                        pItem->setHidden( !bVisible );
                        Matches.setBit( iLoopIndex, bVisible );

                        if ( bVisible && !pFirst )
                            pFirst = pItem;
                    }

                    m_pFiles->setCurrentItem( pActive && !pActive->isHidden() ? pActive : pFirst );
                }

                if ( m_pGallery )
                {
                    const QSignalBlocker Quiet( m_pGallery );
                    m_pGallery->SetVisibleFiles( std::move( Matches ) );
                }

                if ( m_pFiles->currentItem() )
                    m_pFiles->scrollToItem( m_pFiles->currentItem() );

                PreviewSelection( false );
            }

            QWidget *CreateSoundControls()
            {
                auto pPanel = new QWidget;
                auto pLayout = new QVBoxLayout( pPanel );
                pLayout->setContentsMargins( 6, 0, 0, 0 );

                auto pRow = new QHBoxLayout;
                m_pSoundPlay = new QPushButton( tr( "Play" ) );
                m_pSoundPlay->setObjectName( "SoundPlay" );
                m_pSoundPlay->setAutoDefault( false );
                pRow->addWidget( m_pSoundPlay );

                m_pSoundStop = new QPushButton( tr( "Stop" ) );
                m_pSoundStop->setAutoDefault( false );
                m_pSoundStop->setObjectName( "SoundStop" );
                pRow->addWidget( m_pSoundStop );
                pLayout->addLayout( pRow );

                auto pGain = new QHBoxLayout;
                pGain->addWidget( new QLabel( tr( "Volume" ) ) );

                auto pVolume = new QSlider( Qt::Horizontal );
                pVolume->setObjectName( "SoundVolume" );
                pVolume->setRange( 0, 100 );
                pVolume->setValue( OpenEditorSettings().value( m_strPrefix + "volume", 85 ).toInt() );
                m_Audition.SetVolume( pVolume->value() );
                pGain->addWidget( pVolume );
                pLayout->addLayout( pGain );

                m_pAutoPlay = new QCheckBox( tr( "Preview on selection" ) );
                m_pAutoPlay->setObjectName( "SoundAutoPlay" );
                m_pAutoPlay->setChecked( OpenEditorSettings().value( m_strPrefix + "autoplay", false ).toBool() );
                pLayout->addWidget( m_pAutoPlay );

                m_pSoundInfo = new QLabel;
                m_pSoundInfo->setObjectName( "SoundInfo" );
                m_pSoundInfo->setTextFormat( Qt::PlainText );
                m_pSoundInfo->setWordWrap( true );
                pLayout->addWidget( m_pSoundInfo );

                m_pSoundStatus = new QLabel;
                m_pSoundStatus->setObjectName( "SoundStatus" );
                m_pSoundStatus->setTextFormat( Qt::PlainText );
                m_pSoundStatus->setWordWrap( true );
                pLayout->addWidget( m_pSoundStatus );
                pLayout->addStretch();
                m_Audition.m_fnStatusChanged = [this]( const QString &strStatus )
                {
                    m_pSoundStatus->setText( strStatus );
                    m_pSoundStop->setEnabled( m_Audition.Playing() );
                };

                connect( m_pSoundPlay, &QPushButton::clicked, this, [this]
                         {
                             m_Audition.Play( Recordings() );
                         } );
                connect( m_pSoundStop, &QPushButton::clicked, this, [this]
                         {
                             m_Audition.Stop();
                         } );
                connect( pVolume, &QSlider::valueChanged, this, [this]( int iValue )
                         {
                             m_Audition.SetVolume( iValue );
                             OpenEditorSettings().setValue( m_strPrefix + "volume", iValue );
                         } );
                connect( m_pAutoPlay, &QCheckBox::toggled, this, [this]( bool bOn )
                         {
                             OpenEditorSettings().setValue( m_strPrefix + "autoplay", bOn );

                             if ( bOn && m_pSoundPlay->isEnabled() )
                                 m_Audition.Play( Recordings() );
                             else
                                 m_Audition.Stop();
                         } );

                return pPanel;
            }

            QStringList Recordings() const
            {
                if ( const auto *pEntry = Chosen() )
                    return pEntry->strFullPath.isEmpty() ? pEntry->Recordings : QStringList{ pEntry->strFullPath };

                return {};
            }

            void PreviewSelection( bool bUserSelection )
            {
                const auto *pEntry = Chosen();

                if ( m_pGallery )
                {
                    const QSignalBlocker Quiet( m_pGallery );
                    m_pGallery->SetSelectedFile( m_pFiles->currentIndex() );
                    m_pFullPath->setText( pEntry ? QDir::toNativeSeparators( pEntry->strFullPath ) : QString{} );
                }

                m_pButtons->button( QDialogButtonBox::Ok )->setEnabled( pEntry != nullptr );
                m_pPath->setText( pEntry ? pEntry->strKey : QString{} );

                if ( m_Kind == AssetKind::Sound )
                {
                    m_Audition.Stop();
                    m_pSoundStatus->clear();
                    const auto List = Recordings();
                    const auto strInformation = List.isEmpty() ? QString{} : DescribeSoundFile( List.front() );

                    if ( List.isEmpty() )
                        m_pSoundInfo->setText( tr( "No playable recording." ) );
                    else if ( strInformation.isEmpty() )
                        m_pSoundInfo->setText( tr( "This recording is invalid or unsupported." ) );
                    else if ( List.size() == 1 )
                        m_pSoundInfo->setText( strInformation );
                    else
                        m_pSoundInfo->setText( tr( "%1 recordings" ).arg( List.size() ) );

                    m_pSoundPlay->setEnabled( !strInformation.isEmpty() );
                    m_pSoundStop->setEnabled( false );

                    if ( bUserSelection && m_pAutoPlay->isChecked() && m_pSoundPlay->isEnabled() )
                        m_Audition.Play( List );
                }
                else if ( !pEntry )
                {
                    m_pPreview->Clear( tr( "No matching assets." ) );
                }
                else if ( m_Kind == AssetKind::Model )
                {
                    PointEntityAsset_t Asset;
                    Asset.strPath = pEntry->strKey;
                    m_pPreview->ShowModel( pEntry->strFullPath, nullptr, &Asset, &m_Profile );
                }
                else
                {
                    m_pPreview->ShowSprite( pEntry->strFullPath );
                }
            }

            const GameProfile_t m_Profile;
            AssetKind m_Kind;
            QString m_strPrefix;
            QList<Entry_t> m_Entries;
            CSoundAudition m_Audition;
            QMap<QString, QTreeWidgetItem *> m_Directories;
            QTreeWidget *m_pFolders{};
            CFileList *m_pFiles{};
            QComboBox *m_pSources{};
            QLineEdit *m_pFilter{};
            QLineEdit *m_pPath{};
            QLineEdit *m_pFullPath{};
            QCheckBox *m_pRecursive{};
            QDialogButtonBox *m_pButtons{};
            QSlider *m_pThumbnailSize{};
            CAssetPreview *m_pPreview{};
            AssetGallery *m_pGallery{};
            QPushButton *m_pRescan{};
            std::shared_ptr<std::atomic_bool> m_pScanCancelled;
            QCheckBox *m_pAutoPlay{};
            QPushButton *m_pSoundPlay{};
            QPushButton *m_pSoundStop{};
            QLabel *m_pSoundInfo{};
            QLabel *m_pSoundStatus{};
        };
    }

    std::optional<QString> BrowseEntityAsset( QWidget &Parent, const GameProfile_t &Profile, AssetKind KindValue,
                                              const QString &strCurrent, const SoundBinding_t *pSound )
    {
        if ( KindValue == AssetKind::None )
            return {};

        QPointer<CBrowser> pDialog = new CBrowser( Parent, Profile, KindValue, strCurrent, pSound ? *pSound : SoundBinding_t{} );
        const int iResult = pDialog->exec();
        std::optional<QString> Selected;

        if ( pDialog && iResult == QDialog::Accepted )
            if ( const auto *pChoice = pDialog->Chosen() )
                Selected = pChoice->strKey;

        delete pDialog.data();

        return Selected;
    }
}
