#include "texture_recovery.h"

#include "assets/wad3.h"
#include "game_profiles.h"
#include "pack_directory.h"
#include "texture_catalog.h"

#include <QDialog>
#include <QDialogButtonBox>
#include <QDirIterator>
#include <QFileDialog>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QProgressDialog>
#include <QPushButton>
#include <QSaveFile>
#include <QSet>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace claw
{

namespace
{

struct RecoveryTexture_t
{
    QString strName;
    QSize Size;
    QString strSource;
    QByteArray Mip;
    QPixmap Thumbnail;
};

QPixmap Thumbnail( const MipTexture_t &Texture )
{
    const auto Size = QSize( int( Texture.nWidth ), int( Texture.nHeight ) ).scaled( 48, 48, Qt::KeepAspectRatio ).expandedTo( { 1, 1 } );
    QImage Image( Size, QImage::Format_ARGB32 );

    for ( int y = 0; y < Size.height(); ++y )
    {
        const auto iRow = y * Texture.nHeight / Size.height() * Texture.nWidth;

        for ( int x = 0; x < Size.width(); ++x )
        {
            const auto iPixel = iRow + x * Texture.nWidth / Size.width();
            const auto iIndex = static_cast<unsigned char>( Texture.strPixels[iPixel] );
            const auto pColor = reinterpret_cast<const unsigned char *>( Texture.strPalette.data() ) + 3 * iIndex;
            const auto Color = iIndex == 255 && Texture.strName.front() == '{' ? 0u : qRgb( pColor[0], pColor[1], pColor[2] );
            Image.setPixel( x, y, Color );
        }
    }

    return QPixmap::fromImage( Image );
}

class CTextureRecovery final : public QDialog
{
public:
    CTextureRecovery( QWidget &Parent, const GameProfile_t *pProfile, const CTextureCatalog *pCatalog, const QStringList &Used );
    QStringList SelectedWADs() const;

private:
    void Read( const QString &strPath, bool bSearch );
    void Add( const QByteArray &Bytes, const QString &strSource, bool bWAD, bool bSearch );
    void FindWADs();
    void Refresh();
    void Extract( bool bAll );
    void ShowErrors();

    QLineEdit m_Filter;
    QTreeWidget m_Textures;
    QTreeWidget m_Packages;
    QLabel m_Status;
    QStringList m_Roots;
    QStringList m_WADs;
    QSet<QString> m_InputFiles;
    QStringList m_Errors;
    QList<RecoveryTexture_t> m_Sources;
    QMap<QString, QList<RecoveryTexture_t>> m_Matches;
    QSet<QString> m_Needed;
    qsizetype m_nBytes{};
    std::size_t m_nRecords{};
};

CTextureRecovery::CTextureRecovery( QWidget &Parent, const GameProfile_t *pProfile, const CTextureCatalog *pCatalog, const QStringList &Used )
    : QDialog( &Parent )
{
    setObjectName( "RecoverMapTextures" );
    setWindowTitle( tr( "Recover Map Textures" ) );
    resize( 850, 620 );

    auto pLayout = new QVBoxLayout( this );
    auto pSources = new QHBoxLayout;
    pLayout->addLayout( pSources );

    auto pAdd = new QPushButton( tr( "Add Source Files..." ) );
    pAdd->setObjectName( "AddTextureSources" );
    pSources->addWidget( pAdd );
    m_Filter.setPlaceholderText( tr( "Filter by name or source" ) );
    pSources->addWidget( &m_Filter );

    m_Textures.setObjectName( "RecoveryTextures" );
    m_Textures.setHeaderLabels( { tr( "Texture" ), tr( "Size" ), tr( "Status" ), tr( "Source" ), tr( "Matching WADs" ) } );
    m_Textures.setIconSize( { 48, 48 } );
    m_Textures.setSelectionMode( QAbstractItemView::ExtendedSelection );
    m_Textures.setRootIsDecorated( false );
    m_Textures.setColumnWidth( 0, 170 );
    m_Textures.setColumnWidth( 2, 150 );
    m_Textures.setColumnWidth( 3, 210 );
    pLayout->addWidget( &m_Textures, 3 );

    auto pControls = new QHBoxLayout;
    pLayout->addLayout( pControls );
    auto pAll = new QPushButton( tr( "Select All" ) );
    auto pMissing = new QPushButton( tr( "Select Missing" ) );
    auto pExtract = new QPushButton( tr( "Extract Selected..." ) );
    auto pExtractAll = new QPushButton( tr( "Extract All..." ) );
    pExtractAll->setObjectName( "ExtractAllTextures" );

    for ( auto pButton : { pAll, pMissing, pExtract, pExtractAll } )
        pControls->addWidget( pButton );

    pLayout->addWidget( &m_Status );
    m_Packages.setObjectName( "RecoveryPackages" );
    m_Packages.setRootIsDecorated( false );
    m_Packages.setHeaderLabels( { tr( "Matching WADs (suggestions checked)" ), tr( "Matches" ), tr( "Conflicts" ) } );
    m_Packages.header()->setSectionResizeMode( 0, QHeaderView::Stretch );
    pLayout->addWidget( &m_Packages, 1 );

    auto pButtons = new QDialogButtonBox( QDialogButtonBox::Close );
    auto pAddRoot = pButtons->addButton( tr( "Add WAD Folder..." ), QDialogButtonBox::ActionRole );
    auto pFind = pButtons->addButton( tr( "Find Missing WADs" ), QDialogButtonBox::ActionRole );
    auto pMount = pButtons->addButton( tr( "Mount Selected WADs" ), QDialogButtonBox::AcceptRole );
    pFind->setObjectName( "FindMissingWADs" );
    pMount->setEnabled( pCatalog != nullptr );
    pLayout->addWidget( pButtons );

    if ( pProfile )
    {
        m_Roots = pProfile->ResourceRoots();

        for ( const auto &strPath : pProfile->WADFiles )
            m_WADs.append( pProfile->ResourcePath( strPath ) );
    }

    if ( pCatalog )
    {
        m_WADs.append( pCatalog->ArchivePaths() );
        QSet<QString> Seen;

        for ( const auto &strName : Used )
        {
            const auto strKey = strName.toLower();

            if ( !Seen.contains( strKey ) && !pCatalog->Find( strName ) )
            {
                Seen.insert( strKey );
                m_Sources.append( { strName, {}, tr( "Current map" ), {}, {} } );
            }
        }
    }

    connect( pAll, &QPushButton::clicked, &m_Textures, &QTreeWidget::selectAll );
    connect( pMissing, &QPushButton::clicked, this, [this]
             {
                 for ( int i = 0; i < m_Sources.size(); ++i )
                 {
                     auto pItem = m_Textures.topLevelItem( i );
                     pItem->setSelected( !pItem->isHidden() && m_Sources[i].Mip.isEmpty() );
                 }
             } );
    connect( &m_Filter, &QLineEdit::textChanged, this, [this]( const QString &strFilter )
             {
                 for ( int i = 0; i < m_Sources.size(); ++i )
                 {
                     const auto &Source = m_Sources[i];
                     m_Textures.topLevelItem( i )->setHidden( !Source.strName.contains( strFilter, Qt::CaseInsensitive ) && !Source.strSource.contains( strFilter, Qt::CaseInsensitive ) );
                 }
             } );
    connect( pAdd, &QPushButton::clicked, this, [this]
             {
                 const auto Files = QFileDialog::getOpenFileNames( this, tr( "Add Source Files" ), {}, tr( "Textures (*.bsp *.wad *.pak *.BSP *.WAD *.PAK)" ) );

                 for ( const auto &strPath : Files )
                     Read( strPath, false );

                 Refresh();
                 ShowErrors();
             } );
    connect( pAddRoot, &QPushButton::clicked, this, [this]
             {
                 const auto strPath = QFileDialog::getExistingDirectory( this, tr( "WAD folder" ) );

                 if ( !strPath.isEmpty() )
                 {
                     m_Roots.append( strPath );
                     FindWADs();
                 }
             } );
    connect( pFind, &QPushButton::clicked, this, &CTextureRecovery::FindWADs );
    connect( pExtract, &QPushButton::clicked, this, [this]
             {
                 Extract( false );
             } );
    connect( pExtractAll, &QPushButton::clicked, this, [this]
             {
                 Extract( true );
             } );
    connect( pButtons, &QDialogButtonBox::accepted, this, &QDialog::accept );
    connect( pButtons, &QDialogButtonBox::rejected, this, &QDialog::reject );
    Refresh();
}

void CTextureRecovery::ShowErrors()
{
    if ( m_Errors.isEmpty() )
        return;

    QMessageBox Box( QMessageBox::Warning, windowTitle(), tr( "%1 sources could not be read." ).arg( m_Errors.size() ), QMessageBox::Ok, this );
    Box.setDetailedText( m_Errors.join( '\n' ) );
    Box.exec();
    m_Errors.clear();
}

void CTextureRecovery::Read( const QString &strPath, bool bSearch )
{
    QFile File( strPath );
    const auto strType = QFileInfo( strPath ).suffix().toLower();
    constexpr qint64 MAX_SOURCE = 256 * 1024 * 1024;

    if ( IsArchiveResource( strPath ) )
    {
        Add( ReadAssetBytes( strPath, MAX_SOURCE ), strPath, strType == "wad", bSearch );

        return;
    }

    if ( strType == "pak" )
    {
        bool bFound = false;
        qint64 nRemaining = 2LL * 1024 * 1024 * 1024;
        VisitPackEntries( File, [&]( const QString &strFile, PackEntry_t Entry )
                          {
                              if ( !strFile.endsWith( ".bsp", Qt::CaseInsensitive ) )
                                  return true;

                              if ( Entry.nSize > nRemaining )
                              {
                                  m_Errors.append( strPath + tr( " - stopped after the 2 GiB BSP scan budget." ) );

                                  return false;
                              }

                              nRemaining -= Entry.nSize;
                              bFound = true;
                              const auto strSource = strPath + "/" + strFile;

                              if ( Entry.nSize <= MAX_SOURCE && File.seek( Entry.iOffset ) )
                                  Add( File.read( Entry.nSize ), strSource, false, false );
                              else
                                  m_Errors.append( strSource + tr( " - invalid size or offset" ) );

                              return m_nRecords < MAX_WAD_TEXTURES && m_Errors.size() < 64;
                          } );

        if ( !bFound )
            m_Errors.append( strPath + tr( " - no readable BSP entries" ) );

        return;
    }

    if ( !File.open( QIODevice::ReadOnly ) || File.size() > MAX_SOURCE )
    {
        m_Errors.append( strPath + tr( " - cannot read or exceeds 256 MiB" ) );

        return;
    }

    const auto Bytes = File.read( File.size() );

    if ( Bytes.size() != File.size() )
        m_Errors.append( strPath + tr( " - incomplete read" ) );
    else
        Add( Bytes, strPath, strType == "wad", bSearch );
}

void CTextureRecovery::Add( const QByteArray &Bytes, const QString &strSource, bool bWAD, bool bSearch )
{
    const std::string_view Data( Bytes.constData(), Bytes.size() );
    const auto Parsed = bWAD ? ReadWADIndex( Data ) : ReadBSPTextures( Data );

    if ( const auto pError = std::get_if<WADError_t>( &Parsed ) )
    {
        m_Errors.append( strSource + " - " + QString::fromStdString( pError->strMessage ) );

        return;
    }

    if ( bWAD )
    {
        if ( !IsArchiveResource( strSource ) )
            m_InputFiles.insert( QFileInfo( strSource ).canonicalFilePath() );

        if ( !bSearch )
            m_WADs.append( strSource );
    }

    for ( const auto &Texture : std::get<TextureIndex_t>( Parsed ).Textures )
    {
        const auto strName = QString::fromLatin1( Texture.strName.data(), Texture.strName.size() );
        const auto strKey = strName.toLower();

        if ( bSearch && !m_Needed.contains( strKey ) )
            continue;

        if ( m_nRecords >= MAX_WAD_TEXTURES || Texture.strMip.size() > MAX_WAD_BYTES - m_nBytes )
        {
            m_Errors.append( strSource + tr( " - recovery limit reached. Load fewer sources." ) );

            return;
        }

        RecoveryTexture_t Record{ strName, { int( Texture.nWidth ), int( Texture.nHeight ) }, strSource, {}, {} };

        if ( !Texture.strMip.empty() )
        {
            Record.Thumbnail = Thumbnail( Texture );
            Record.Mip = QByteArray( Texture.strMip.data(), Texture.strMip.size() );

            // Peter: WAD lookup uses the directory entry. Older archives can
            // still have a different name in the embedded mip header.
            if ( bWAD && QByteArray( Record.Mip.constData(), 16 ).split( '\0' ).front() != strName.toLatin1() )
                Record.Mip.replace( 0, 16, strName.toLatin1().leftJustified( 16, '\0' ) );

            m_nBytes += Record.Mip.size();
        }

        ++m_nRecords;

        if ( bSearch )
            m_Matches[strKey].append( Record );
        else
            m_Sources.append( Record );
    }
}

void CTextureRecovery::FindWADs()
{
    m_Needed.clear();

    for ( const auto &Source : m_Sources )
        if ( Source.Mip.isEmpty() )
            m_Needed.insert( Source.strName.toLower() );

    if ( m_Needed.isEmpty() )
    {
        m_Status.setText( tr( "No external references to resolve." ) );

        return;
    }

    m_Matches.clear();
    m_nRecords = m_Sources.size();
    m_nBytes = 0;

    for ( const auto &Source : m_Sources )
        m_nBytes += Source.Mip.size();

    auto Paths = m_WADs;
    QProgressDialog Progress( tr( "Looking for WAD files..." ), tr( "Cancel" ), 0, 0, this );
    Progress.setWindowModality( Qt::WindowModal );

    for ( const auto &strRoot : m_Roots )
    {
        if ( strRoot.isEmpty() )
            continue;

        const auto Packed = MountedArchiveFiles( strRoot );

        for ( auto i = Packed.cbegin(); i != Packed.cend() && Paths.size() < 4096; ++i )
            if ( i.key().endsWith( ".wad" ) )
                Paths.append( i.value() );

        QDirIterator Files( strRoot, { "*.wad" }, QDir::Files, QDirIterator::Subdirectories );

        while ( Files.hasNext() && !Progress.wasCanceled() && Paths.size() < 4096 )
            Paths.append( Files.next() );
    }

    Paths.removeDuplicates();
    Progress.setRange( 0, int( Paths.size() ) );

    for ( int i = 0; i < Paths.size(); ++i )
    {
        Progress.setValue( i );

        if ( Progress.wasCanceled() || m_nRecords >= MAX_WAD_TEXTURES )
            break;

        Progress.setLabelText( Paths[i] );
        Read( Paths[i], true );
    }

    Progress.close();
    Refresh();
    ShowErrors();
}

QStringList CTextureRecovery::SelectedWADs() const
{
    QStringList Paths;

    for ( int i = 0; i < m_Packages.topLevelItemCount(); ++i )
    {
        const auto pItem = m_Packages.topLevelItem( i );

        if ( pItem->checkState( 0 ) == Qt::Checked )
            Paths.append( pItem->text( 0 ) );
    }

    return Paths;
}

void CTextureRecovery::Refresh()
{
    m_Textures.clear();
    m_Packages.clear();
    QMap<QString, QSet<QString>> Coverage;
    QMap<QString, int> Conflicts;
    int nMissing{};

    for ( const auto &Source : m_Sources )
    {
        const auto strKey = Source.strName.toLower();
        const auto &Matches = m_Matches[strKey];
        const bool bExternal = Source.Mip.isEmpty();
        const RecoveryTexture_t *pDisplay = &Source;
        auto strStatus = bExternal ? tr( "External - missing" ) : Source.strSource.endsWith( ".wad", Qt::CaseInsensitive ) ? tr( "WAD" )
                                                                                                                           : tr( "Embedded" );
        QStringList Paths;
        bool bConflict = false;

        if ( bExternal )
        {
            for ( const auto &Match : Matches )
            {
                bConflict |= Match.Mip != Matches.first().Mip || ( Source.Size.isValid() && Source.Size != Match.Size );
                Paths.append( Match.strSource );
                Coverage[Match.strSource].insert( strKey );
            }

            if ( Matches.isEmpty() )
                ++nMissing;
            else if ( bConflict )
            {
                strStatus = tr( "External - conflict" );

                for ( const auto &strPath : Paths )
                    ++Conflicts[strPath];
            }
            else
            {
                strStatus = tr( "External - found" );
                pDisplay = &Matches.first();
            }
        }

        const auto Size = pDisplay->Size;
        const auto strSize = Size.isValid() ? QString( "%1 x %2" ).arg( Size.width() ).arg( Size.height() ) : QString{};
        auto pItem = new QTreeWidgetItem( &m_Textures, { Source.strName, strSize, strStatus, QFileInfo( Source.strSource ).fileName(), Paths.join( ", " ) } );
        pItem->setIcon( 0, pDisplay->Thumbnail );
        pItem->setToolTip( 3, Source.strSource );
        pItem->setToolTip( 4, Paths.join( '\n' ) );
        pItem->setHidden( !Source.strName.contains( m_Filter.text(), Qt::CaseInsensitive ) && !Source.strSource.contains( m_Filter.text(), Qt::CaseInsensitive ) );
    }

    QSet<QString> Covered;

    while ( !Coverage.isEmpty() )
    {
        auto Best = Coverage.cbegin();
        qsizetype nBest{};

        for ( auto It = Coverage.cbegin(); It != Coverage.cend(); ++It )
        {
            const auto nNew = ( It.value() - Covered ).size();

            if ( nNew > nBest )
            {
                nBest = nNew;
                Best = It;
            }
        }

        const auto strPath = Best.key();
        auto pItem = new QTreeWidgetItem( &m_Packages, { strPath, QString::number( Best->size() ), QString::number( Conflicts.value( strPath ) ) } );
        pItem->setCheckState( 0, nBest && !Conflicts.value( strPath ) ? Qt::Checked : Qt::Unchecked );

        if ( pItem->checkState( 0 ) == Qt::Checked )
            Covered.unite( *Best );

        Coverage.remove( strPath );
    }

    m_Status.setText( tr( "%1 textures, %2 missing. Review conflicting WADs before mounting." ).arg( m_Sources.size() ).arg( nMissing ) );
}

void CTextureRecovery::Extract( bool bAll )
{
    const auto Paths = SelectedWADs();
    QMap<QString, QByteArray> Records;
    int nSkipped{};

    for ( int i = 0; i < m_Sources.size(); ++i )
    {
        const auto &Source = m_Sources[i];

        if ( !bAll && !m_Textures.topLevelItem( i )->isSelected() )
            continue;

        const auto strKey = Source.strName.toLower();
        auto Mip = Source.Mip;
        bool bConflict = false;

        if ( Mip.isEmpty() )
        {
            for ( const auto &Match : m_Matches[strKey] )
            {
                if ( !Paths.contains( Match.strSource ) )
                    continue;

                bConflict |= ( !Mip.isEmpty() && Mip != Match.Mip ) || ( Source.Size.isValid() && Source.Size != Match.Size );
                Mip = Match.Mip;
            }
        }

        if ( Mip.isEmpty() )
        {
            ++nSkipped;
            continue;
        }

        if ( bConflict || ( Records.contains( strKey ) && Records[strKey] != Mip ) )
        {
            QMessageBox::warning( this, windowTitle(), tr( "Conflicting definitions of %1. Select one compatible source." ).arg( Source.strName ) );

            return;
        }

        Records.insert( strKey, Mip );
    }

    if ( Records.isEmpty() )
    {
        m_Status.setText( tr( "No texture data selected. Find missing WADs or select embedded textures." ) );

        return;
    }

    if ( nSkipped && QMessageBox::question( this, windowTitle(), tr( "%1 references have no selected WAD. Extract the remaining %2 textures?" ).arg( nSkipped ).arg( Records.size() ) ) != QMessageBox::Yes )
        return;

    std::vector<std::string_view> Mips;

    for ( const auto &Bytes : std::as_const( Records ) )
        Mips.emplace_back( Bytes.constData(), Bytes.size() );

    const auto Result = WriteWAD3( Mips );

    if ( const auto pError = std::get_if<WADError_t>( &Result ) )
    {
        QMessageBox::warning( this, windowTitle(), QString::fromStdString( pError->strMessage ) );

        return;
    }

    QFileDialog Save( this, tr( "Extract textures" ), {}, tr( "Half-Life WAD (*.wad)" ) );
    Save.setDefaultSuffix( "wad" );
    Save.setAcceptMode( QFileDialog::AcceptSave );

    if ( Save.exec() != QDialog::Accepted )
        return;

    const auto strPath = Save.selectedFiles().first();

    if ( !strPath.endsWith( ".wad", Qt::CaseInsensitive ) || m_WADs.contains( strPath, Qt::CaseInsensitive ) ||
         m_InputFiles.contains( QFileInfo( strPath ).canonicalFilePath() ) )
    {
        QMessageBox::warning( this, windowTitle(), tr( "Choose a separate .wad output." ) );

        return;
    }

    QSaveFile File( strPath );
    const auto &Bytes = std::get<std::string>( Result );

    if ( !File.open( QIODevice::WriteOnly ) || File.write( Bytes.data(), Bytes.size() ) != qint64( Bytes.size() ) || !File.commit() )
        QMessageBox::warning( this, windowTitle(), File.errorString() );
    else
        m_Status.setText( tr( "Extracted %1 textures to %2" ).arg( Mips.size() ).arg( strPath ) );
}

}

QStringList RecoverMapTextures( QWidget &Parent, const GameProfile_t *pProfile, const CTextureCatalog *pCatalog, const QStringList &Used )
{
    CTextureRecovery Dialog( Parent, pProfile, pCatalog, Used );

    return Dialog.exec() == QDialog::Accepted ? Dialog.SelectedWADs() : QStringList{};
}

}
