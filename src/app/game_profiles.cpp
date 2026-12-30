#include "pack_directory.h"
#include "entity_class_search.h"
#include "keyboard_shortcuts.h"
#include "game_profiles.h"
#include "application_identity.h"
#include "camera_material.h"
#include "texture_catalog.h"
#include "texture_library.h"
#include "dialog_unit_layout.h"
#include "editor_options.h"
#include "settings_transfer.h"

#include <QAction>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QGridLayout>
#include <QInputDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMap>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QSet>
#include <QSignalBlocker>
#include <QHeaderView>
#include <QSpinBox>
#include <QStyle>
#include <QTableWidget>
#include <QTabBar>
#include <QTabWidget>
#include <QUuid>
#include <QUrl>
#include <QVariant>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <utility>

namespace claw
{

namespace
{

using CompilerNames = std::array<const char *, 4>;

struct CompilerSuite_t
{
    QString strLabel;
    QStringList Paths;
};

QList<CompilerSuite_t> CompilerSuites( const QDir &Directory, QStringList &Missing )
{
    const CompilerNames Suites[]{
        { "sdHLCSG_x64", "sdHLBSP_x64", "sdHLVIS_x64", "sdHLRAD_x64" },
        { "sdHLCSG", "sdHLBSP", "sdHLVIS", "sdHLRAD" },
        { "hlcsg_x64", "hlbsp_x64", "hlvis_x64", "hlrad_x64" },
        { "hlcsg", "hlbsp", "hlvis", "hlrad" },
        { "qcsg", "qbsp2", "vis", "qrad" } };

    QMap<QString, QString> Files;

    for ( const auto &File : Directory.entryInfoList( QDir::Files | QDir::Executable ) )
        Files.insert( File.fileName().toCaseFolded(), File.absoluteFilePath() );

    QList<CompilerSuite_t> Complete;

    for ( const auto &Names : Suites )
    {
        QStringList Paths;
        QStringList Absent;

        for ( const auto *pszName : Names )
        {
            QString strFilename = QLatin1String( pszName );
#ifdef Q_OS_WIN
            strFilename += ".exe";
#endif
            const auto File = Files.constFind( strFilename.toCaseFolded() );

            if ( File == Files.cend() )
                Absent.append( strFilename );
            else
                Paths.append( File.value() );
        }

        if ( Absent.isEmpty() )
            Complete.append( { QFileInfo( Paths.first() ).fileName(), Paths } );
        else if ( !Paths.isEmpty() && ( Missing.isEmpty() || Absent.size() < Missing.size() ) )
            Missing = Absent;
    }

    return Complete;
}

QStringList UniqueLightPaths( QStringList Paths )
{
    for ( auto &strPath : Paths )
        strPath = QDir::cleanPath( QFileInfo( strPath ).absoluteFilePath() );

    std::ranges::reverse( Paths );
    Paths.removeDuplicates();
    std::ranges::reverse( Paths );

    return Paths;
}

}

QStringList GameProfile_t::ResourceRoots() const
{
    QStringList Roots;
    const auto strBase = strGameDirectory.isEmpty() ? QString() : QDir( strGameDirectory ).absolutePath();

    if ( !strModDirectory.isEmpty() )
        Roots.push_back( QDir( QDir( strBase ).absoluteFilePath( strModDirectory ) ).absolutePath() );

    for ( const auto &strDirectory : strResourceDirectories.split( ';', Qt::SkipEmptyParts ) )
    {
        if ( strDirectory.trimmed().isEmpty() )
            continue;

        const auto strRoot = QDir( QDir( strBase ).absoluteFilePath( strDirectory.trimmed() ) ).absolutePath();

        if ( !Roots.contains( strRoot ) )
            Roots.push_back( strRoot );
    }

    if ( !strBaseGameDirectory.isEmpty() )
    {
        const auto strGame = QDir( QDir( strBase ).absoluteFilePath( strBaseGameDirectory ) ).absolutePath();

        if ( !Roots.contains( strGame ) )
            Roots.push_back( strGame );
    }

    if ( !strBase.isEmpty() && !Roots.contains( strBase ) )
        Roots.push_back( strBase );

    // Peter: A Half-Life installation keeps the base game under valve. Search it
    // last so explicit resources and the profile's default output root stay intact.
    if ( Engine == GameEngine::GoldSrc && strBaseGameDirectory.isEmpty() && !strBase.isEmpty() )
    {
        const auto strValve = QDir( strBase ).filePath( "valve" );

        if ( !Roots.contains( strValve ) && QFileInfo( QDir( strValve ), "liblist.gam" ).isFile() )
            Roots.push_back( strValve );
    }

    return Roots;
}

QString GameProfile_t::ResourcePath( const QString &strFile ) const
{
    if ( QDir::isAbsolutePath( strFile ) )
        return strFile;

    const auto Roots = ResourceRoots();

    for ( const auto &strRoot : Roots )
    {
        const auto strCandidate = QDir( strRoot ).absoluteFilePath( strFile );

        if ( QFileInfo( strCandidate ).isFile() )
            return strCandidate;

        if ( strFile.endsWith( ".wad", Qt::CaseInsensitive ) )
        {
            const auto strPacked = MountedArchiveFiles( strRoot ).value( QDir::fromNativeSeparators( strFile ).toCaseFolded() );

            if ( !strPacked.isEmpty() )
                return strPacked;
        }
    }

    return QDir( Roots.value( 0 ) ).absoluteFilePath( strFile );
}

QString GameProfile_t::CompiledMapPath( const QString &strSourcePath, const QString &strFilename ) const
{
    auto strDirectory = strMapDirectory;
    const auto Roots = ResourceRoots();

    if ( !strDirectory.isEmpty() && QDir::isRelativePath( strDirectory ) && !Roots.isEmpty() )
        strDirectory = QDir( Roots.front() ).filePath( strDirectory );

    if ( strDirectory.isEmpty() && !Roots.isEmpty() )
        strDirectory = QDir( Roots.front() ).filePath( "maps" );

    if ( strDirectory.isEmpty() && !strSourcePath.isEmpty() )
        strDirectory = QFileInfo( strSourcePath ).absolutePath();

    return strDirectory.isEmpty() ? QString{} : QDir( strDirectory ).absoluteFilePath( strFilename );
}

bool GameProfile_t::UsesValveRAD() const
{
    return QFileInfo( strRAD ).completeBaseName().compare( "qrad", Qt::CaseInsensitive ) == 0;
}

LightDefinitionSources_t GameProfile_t::LightDefinitionSources( const QString &strSourcePath ) const
{
    auto Roots = ResourceRoots();
    std::ranges::reverse( Roots );
    auto Globals = Roots;

    if ( !strRAD.isEmpty() )
        Globals.prepend( QFileInfo( ResourcePath( strRAD ) ).absolutePath() );

    QStringList Files;
    const auto strModName = QFileInfo( QDir::cleanPath( strModDirectory ) ).fileName();

    for ( const auto &strDirectory : Globals )
    {
        Files << QDir( strDirectory ).filePath( "lights.rad" );

        if ( !strModDirectory.isEmpty() && !strModName.isEmpty() )
            Files << QDir( strDirectory ).filePath( strModName + ".rad" );
    }

    QStringList MapFiles;

    if ( !strSourcePath.isEmpty() )
    {
        const QFileInfo SourceValue( strSourcePath );
        const auto strLevelFile = SourceValue.completeBaseName() + ".rad";
        const auto strOutput = CompiledMapPath( strSourcePath, strLevelFile );

        if ( !strOutput.isEmpty() )
            Files << QFileInfo( strOutput ).dir().filePath( "lights.rad" );

        Files << SourceValue.dir().filePath( "lights.rad" );

        for ( const auto &strRoot : Roots )
            MapFiles << QDir( strRoot ).filePath( "maps/" + strLevelFile );

        if ( !strOutput.isEmpty() )
            MapFiles << strOutput;

        MapFiles << SourceValue.dir().filePath( strLevelFile );
    }

    return { UniqueLightPaths( std::move( Files ) ), UniqueLightPaths( std::move( MapFiles ) ) };
}

QStringList GameProfile_t::LightDefinitionFiles( const QString &strSourcePath, const QStringList &ExplicitFiles ) const
{
    auto Sources = LightDefinitionSources( strSourcePath );

    return UniqueLightPaths( Sources.Global + ( UsesValveRAD() ? ExplicitFiles + Sources.Map : Sources.Map + ExplicitFiles ) );
}

static QString DefinitionPath( const GameProfile_t &Profile, const QString &strFile )
{
    const QFileInfo Info( Profile.ResourcePath( strFile ) );
    const auto strCanonical = Info.canonicalFilePath();

    return strCanonical.isEmpty() ? Info.absoluteFilePath() : strCanonical;
}

FGDReadResult LoadProfileClasses( const GameProfile_t &Profile )
{
    std::vector<std::filesystem::path> Roots;
    QStringList Directories;

    for ( const auto &strFile : Profile.FGDFiles )
    {
        const auto strPath = DefinitionPath( Profile, strFile );
        Roots.emplace_back( strPath.toStdU16String() );
        Directories.append( QFileInfo( strPath ).absolutePath() );
    }

    return ReadFGDCatalog( Roots, [&]( const std::filesystem::path &Path ) -> std::optional<std::string>
                           {
                               const QFileInfo Info( QString::fromStdU16String( Path.generic_u16string() ) );
                               const auto strCanonical = Info.canonicalFilePath();

                               if ( strCanonical.isEmpty() || !Info.isFile() )
                                   return {};

                               const bool bAvailable = std::ranges::any_of( Directories, [&]( const QString &strDirectory )
                                                                            {
                                                                                const auto strRelative = QDir( strDirectory ).relativeFilePath( strCanonical );

                                                                                return QDir::isRelativePath( strRelative ) && !strRelative.startsWith( "../" );
                                                                            } );

                               if ( !bAvailable )
                                   return {};

                               constexpr qint64 MAX_FGD_READ = 8 * 1024 * 1024;
                               QFile Input( strCanonical );

                               if ( !Input.open( QIODevice::ReadOnly ) )
                                   return {};

                               const auto BytesValue = Input.read( MAX_FGD_READ + 1 );

                               if ( Input.error() != QFileDevice::NoError || BytesValue.size() > MAX_FGD_READ )
                                   return {};

                               return BytesValue.toStdString();
                           },
                           Profile.Engine == GameEngine::Xash3D ? 65536 : 8192, FGDReadMode::Jack );
}

namespace
{

void AddInstalledToolWAD( GameProfile_t &Profile, const QStringList &Shared )
{
    const auto Configured = Profile.WADFiles + Shared;

    if ( std::ranges::any_of( Configured, [&]( const QString &strPath )
                              {
                                  return QFileInfo( strPath ).fileName().compare( "zhlt.wad", Qt::CaseInsensitive ) == 0 &&
                                         QFileInfo( Profile.ResourcePath( strPath ) ).isFile();
                              } ) )
        return;

    for ( const auto &strRoot : Profile.ResourceRoots() )
    {
        const auto Files = QDir( strRoot ).entryList( { QStringLiteral( "zhlt.wad" ) }, QDir::Files );

        if ( !Files.isEmpty() )
        {
            Profile.WADFiles.append( Files.first() );

            return;
        }
    }
}

struct TextField_t
{
    const char *pszKey;
    QString GameProfile_t::*pMember;
};

constexpr TextField_t TEXT_FIELDS[] = {
    { "id", &GameProfile_t::strID },
    { "name", &GameProfile_t::strName },
    { "gameDirectory", &GameProfile_t::strGameDirectory },
    { "modDirectory", &GameProfile_t::strModDirectory },
    { "resourceDirectories", &GameProfile_t::strResourceDirectories },
    { "executable", &GameProfile_t::strExecutable },
    { "modelViewer", &GameProfile_t::strModelViewer },
    { "mapDirectory", &GameProfile_t::strMapDirectory },
    { "rmfDirectory", &GameProfile_t::strRMFDirectory },
    { "baseGameDirectory", &GameProfile_t::strBaseGameDirectory },
    { "defaultPointClass", &GameProfile_t::strDefaultPointClass },
    { "defaultBrushClass", &GameProfile_t::strDefaultBrushClass },
    { "csg", &GameProfile_t::strCSG },
    { "bsp", &GameProfile_t::strBSP },
    { "vis", &GameProfile_t::strVIS },
    { "rad", &GameProfile_t::strRAD } };

GameProfile_t NewProfile( QString strID, QString strName, GameEngine Engine )
{
    GameProfile_t Profile;
    Profile.strID = std::move( strID );
    Profile.strName = std::move( strName );
    Profile.Engine = Engine;
    Profile.strDefaultPointClass = "info_player_start";
    Profile.strDefaultBrushClass = "func_wall";

    return Profile;
}

GameProfiles_t Defaults()
{
    return { { NewProfile( "goldsrc", "GoldSrc", GameEngine::GoldSrc ),
               NewProfile( "xash3d", "Xash3D", GameEngine::Xash3D ) },
             "goldsrc" };
}

bool ValidID( const QString &strID )
{
    return !strID.isEmpty() && strID.trimmed() == strID;
}

QString EngineKey( GameEngine Engine )
{
    switch ( Engine )
    {
    case GameEngine::GoldSrc:
        return "goldsrc";
    case GameEngine::Xash3D:
        return "xash3d";
    }

    return {};
}

class COrderedFiles final : public QListWidget
{
public:
    explicit COrderedFiles( const QString &strName )
    {
        setObjectName( strName );
        setHorizontalScrollMode( QAbstractItemView::ScrollPerPixel );
    }

    QGroupBox *ArchiveGroup( const QString &strTitle, const QString &strFilter )
    {
        auto pGroup = new QGroupBox( strTitle );
        auto pLayout = new QVBoxLayout( pGroup );
        pLayout->addWidget( this, 1 );

        auto pButtons = new QHBoxLayout;
        pButtons->addWidget( AddButton( strTitle, strFilter, tr( "Add WAD…" ) ) );
        pButtons->addWidget( RemoveButton() );

        for ( const int iStep : { -1, 1 } )
        {
            auto pAction = MoveAction( iStep );
            auto pButton = CommandButton( pAction->text(), pAction->objectName() );
            connect( pButton, &QPushButton::clicked, pAction, &QAction::trigger );
            connect( pAction, &QAction::enabledChanged, pButton, &QWidget::setEnabled );
            pButton->setEnabled( pAction->isEnabled() );
            pButtons->addWidget( pButton );
        }

        pButtons->addStretch();
        pLayout->addLayout( pButtons );

        return pGroup;
    }

    void PlaceDefinitions( QGridLayout &Layout, const std::function<void( const QString & )> &fnEditFile )
    {
        auto pLabel = new QLabel( tr( "Game Data files:" ) );
        pLabel->setBuddy( this );
        Layout.addWidget( pLabel, 2, 0, 1, 3 );
        Layout.addWidget( this, 3, 0, 3, 2 );
        Layout.addWidget( AddButton( tr( "Game Data files" ), tr( "FGD files (*.fgd *.FGD);;All files (*)" ), tr( "Add" ) ), 3, 2 );
        auto pEdit = CommandButton( tr( "Edit" ), objectName() + "Edit" );
        connect( pEdit, &QPushButton::clicked, this, [this, fnEditFile]
                 {
                     if ( const auto *pItem = currentItem() )
                         fnEditFile( pItem->text() );
                 } );
        connect( this, &QListWidget::currentRowChanged, pEdit, [pEdit]( int iRow )
                 {
                     pEdit->setEnabled( iRow >= 0 );
                 } );

        pEdit->setEnabled( false );
        Layout.addWidget( pEdit, 4, 2 );
        Layout.addWidget( RemoveButton(), 5, 2, Qt::AlignTop );
        Layout.setRowStretch( 5, 1 );
        setContextMenuPolicy( Qt::ActionsContextMenu );

        auto pChange = addAction( tr( "Change file path..." ), this, [this]
                                  {
                                      auto pItem = currentItem();

                                      if ( !pItem )
                                          return;

                                      bool bAccepted = false;
                                      const auto strPath = QInputDialog::getText( this, tr( "Game Data file" ), tr( "File path:" ), QLineEdit::Normal,
                                                                                  pItem->text(), &bAccepted )
                                                               .trimmed();

                                      if ( bAccepted && !strPath.isEmpty() && ( strPath == pItem->text() || findItems( strPath, Qt::MatchExactly ).isEmpty() ) )
                                      {
                                          pItem->setText( strPath );
                                          pItem->setToolTip( QStringLiteral( "<qt>%1</qt>" ).arg( strPath.toHtmlEscaped() ) );
                                      }
                                  } );

        pChange->setObjectName( objectName() + "ChangePath" );
        pChange->setEnabled( false );
        connect( this, &QListWidget::currentRowChanged, pChange, [pChange]( int iRow )
                 {
                     pChange->setEnabled( iRow >= 0 );
                 } );

        for ( const int iStep : { -1, 1 } )
        {
            auto pAction = MoveAction( iStep );
            BindShortcut( iStep < 0 ? "dialog.up" : "dialog.down", *pAction );
            pAction->setShortcutContext( Qt::WidgetShortcut );
            addAction( pAction );
        }
    }

    void SetPaths( const QStringList &Paths )
    {
        clear();

        for ( const auto &strPath : Paths )
            Append( strPath );

        setCurrentRow( 0 );
    }

    QStringList Paths() const
    {
        QStringList ResultValue;

        for ( int iRow = 0; iRow < count(); ++iRow )
            ResultValue.append( item( iRow )->text() );

        return ResultValue;
    }

private:
    QPushButton *CommandButton( const QString &strLabel, const QString &strName )
    {
        auto pButton = new QPushButton( strLabel );
        pButton->setObjectName( strName );
        pButton->setAutoDefault( false );

        return pButton;
    }

    void Append( const QString &strPath )
    {
        auto pItem = new QListWidgetItem( strPath, this );
        pItem->setToolTip( QStringLiteral( "<qt>%1</qt>" ).arg( strPath.toHtmlEscaped() ) );
    }

    QPushButton *AddButton( const QString &strTitle, const QString &strFilter, const QString &strLabel )
    {
        auto pButton = CommandButton( strLabel, objectName() + "Add" );
        connect( pButton, &QPushButton::clicked, this, [this, strTitle, strFilter]
                 {
                     const auto Paths = QFileDialog::getOpenFileNames( this, strTitle, {}, strFilter );

                     if ( Paths.isEmpty() )
                         return;

                     for ( const auto &strPath : Paths )
                         if ( findItems( strPath, Qt::MatchExactly ).isEmpty() )
                             Append( strPath );

                     setCurrentItem( findItems( Paths.front(), Qt::MatchExactly ).front() );
                 } );

        return pButton;
    }

    QPushButton *RemoveButton()
    {
        auto pButton = CommandButton( tr( "Remove" ), objectName() + "Remove" );
        pButton->setEnabled( false );
        connect( this, &QListWidget::currentRowChanged, pButton, [pButton]( int iRow )
                 {
                     pButton->setEnabled( iRow >= 0 );
                 } );
        connect( pButton, &QPushButton::clicked, this, [this]
                 {
                     delete takeItem( currentRow() );
                 } );

        return pButton;
    }

    QAction *MoveAction( int iStep )
    {
        auto pAction = new QAction( iStep < 0 ? tr( "Move up" ) : tr( "Move down" ), this );
        pAction->setObjectName( objectName() + ( iStep < 0 ? "MoveUp" : "MoveDown" ) );
        const auto fnUpdate = [this, pAction, iStep]
        {
            const int iRow = currentRow();
            pAction->setEnabled( iRow >= 0 && iRow + iStep >= 0 && iRow + iStep < count() );
        };

        connect( this, &QListWidget::currentRowChanged, pAction, fnUpdate );
        connect( model(), &QAbstractItemModel::rowsInserted, pAction, fnUpdate );
        connect( model(), &QAbstractItemModel::rowsRemoved, pAction, fnUpdate );
        connect( pAction, &QAction::triggered, this, [this, iStep]
                 {
                     const int iTarget = currentRow() + iStep;
                     insertItem( iTarget, takeItem( currentRow() ) );
                     setCurrentRow( iTarget );
                 } );

        fnUpdate();

        return pAction;
    }
};

class CEntityClassBox final : public QComboBox
{
public:
    CEntityClassBox( const QString &strName, std::function<QStringList()> fnClasses )
        : m_fnClasses( std::move( fnClasses ) )
    {
        setObjectName( strName + "Choices" );
        setEditable( true );
        setInsertPolicy( NoInsert );
        lineEdit()->setObjectName( strName );
    }

    void showPopup() override
    {
        RefreshChoices();
        QComboBox::showPopup();
    }

    void InvalidateChoices()
    {
        const auto strText = currentText();
        clear();
        setEditText( strText );
    }

protected:
    void focusInEvent( QFocusEvent *pEvent ) override
    {
        if ( !count() )
            RefreshChoices();

        QComboBox::focusInEvent( pEvent );
    }

private:
    void RefreshChoices()
    {
        const auto strText = currentText();
        const auto Names = m_fnClasses();
        clear();
        addItems( Names );
        EnableEntityClassSearch( *this );
        setCurrentIndex( findText( strText, Qt::MatchFixedString ) );
        setEditText( strText );
    }

    std::function<QStringList()> m_fnClasses;
};

void UseConfigurationFont( QWidget &Widget )
{
    auto Font = Widget.font();
    Font.setPointSize( 8 );
    Widget.setFont( Font );
}

class CConfigurationManager final : public QDialog
{
public:
    CConfigurationManager( QWidget &Parent, GameProfiles_t &Profiles, int iSelected )
        : QDialog( &Parent ), m_Profiles( Profiles )
    {
        setObjectName( "GameConfigurationManager" );
        setWindowTitle( tr( "Edit Game Configurations" ) );
        UseConfigurationFont( *this );
        auto pLayout = new CDialogUnitLayout( *this, { 186, 103 }, { 6, 13 } );

        auto pLabel = new QLabel( tr( "Configurations:" ) );
        m_pList = new QListWidget;
        m_pList->setObjectName( "ManagedGameConfigurations" );
        pLabel->setBuddy( m_pList );
        pLayout->Place( pLabel, { 7, 7, 119, 9 } );
        pLayout->Place( m_pList, { 7, 17, 119, 58 }, { 0, 1, 0, 1 } );
        auto fnButton = [&]( const QString &strText, const char *pszName, int iY, StretchEdges_t Stretch )
        {
            auto pControl = new QPushButton( strText );
            pControl->setObjectName( QLatin1String( pszName ) );
            pControl->setAutoDefault( false );
            pLayout->Place( pControl, { 129, iY, 50, 14 }, Stretch );

            return pControl;
        };

        auto pAdd = fnButton( tr( "Add" ), "GameProfileNew", 17, { 1, 1 } );
        m_pRemove = fnButton( tr( "Remove" ), "GameProfileDelete", 34, { 1, 1 } );
        auto pCopy = fnButton( tr( "Copy" ), "GameProfileCopy", 51, { 1, 1 } );
        auto pClose = fnButton( tr( "Close" ), "GameConfigurationClose", 82, { 1, 1, 1, 1 } );
        pClose->setDefault( true );
        connect( pClose, &QPushButton::clicked, this, &QDialog::accept );
        connect( pAdd, &QPushButton::clicked, this, [this]
                 {
                     NameProfile( Operation::Add );
                 } );
        connect( pCopy, &QPushButton::clicked, this, [this]
                 {
                     NameProfile( Operation::Copy );
                 } );
        connect( m_pRemove, &QPushButton::clicked, this, [this]
                 {
                     const int iRow = m_pList->currentRow();

                     if ( iRow < 0 || m_Profiles.Profiles.size() == 1 )
                         return;

                     m_Profiles.Profiles.removeAt( iRow );
                     delete m_pList->takeItem( iRow );
                     m_pRemove->setEnabled( m_Profiles.Profiles.size() > 1 );

                     if ( !m_Profiles.Find( m_Profiles.strDefaultID ) )
                         m_Profiles.strDefaultID = m_Profiles.Profiles.first().strID;
                 } );

        m_pList->setContextMenuPolicy( Qt::ActionsContextMenu );

        auto pRename = m_pList->addAction( tr( "Rename..." ), this, [this]
                                           {
                                               NameProfile( Operation::Rename );
                                           } );

        BindShortcut( "dialog.rename", *pRename );
        pRename->setShortcutContext( Qt::WidgetShortcut );
        connect( m_pList, &QListWidget::itemDoubleClicked, this, [this]
                 {
                     NameProfile( Operation::Rename );
                 } );

        for ( const auto &Profile : m_Profiles.Profiles )
            m_pList->addItem( Profile.strName );

        m_pList->setCurrentRow( iSelected );
        m_pRemove->setEnabled( m_Profiles.Profiles.size() > 1 );
        ApplyDialogStyle( *this );
        resize( pLayout->sizeHint() );
    }

    int Selected() const
    {
        return m_pList->currentRow();
    }

private:
    enum class Operation
    {
        Add,
        Copy,
        Rename
    };

    void NameProfile( Operation OperationValue )
    {
        const int iRow = Selected();

        if ( iRow < 0 )
            return;

        const auto &SourceValue = m_Profiles.Profiles[iRow];
        const QString strBase = OperationValue == Operation::Copy ? tr( "Copy of %1" ).arg( SourceValue.strName ) : tr( "New profile" );
        QString strName = OperationValue == Operation::Rename ? SourceValue.strName : strBase;
        auto fnUsed = [&]( const QString &strCandidate )
        {
            for ( qsizetype iLoopIndex = 0; iLoopIndex < m_Profiles.Profiles.size(); ++iLoopIndex )
                if ( ( OperationValue != Operation::Rename || iLoopIndex != iRow ) &&
                     m_Profiles.Profiles[iLoopIndex].strName.compare( strCandidate, Qt::CaseInsensitive ) == 0 )
                    return true;

            return false;
        };

        for ( int iSuffix = 2; fnUsed( strName ); ++iSuffix )
            strName = tr( "%1 %2" ).arg( strBase ).arg( iSuffix );

        QInputDialog Prompt( this );
        Prompt.setWindowTitle( OperationValue == Operation::Rename ? tr( "Rename Configuration" ) : OperationValue == Operation::Copy ? tr( "Copy Configuration" )
                                                                                                                                      : tr( "Add Configuration" ) );
        Prompt.setLabelText( tr( "Configuration name:" ) );
        Prompt.setTextValue( strName );
        ApplyDialogStyle( Prompt );

        if ( Prompt.exec() != QDialog::Accepted )
            return;

        strName = Prompt.textValue().trimmed();

        if ( strName.isEmpty() || fnUsed( strName ) )
        {
            QMessageBox::information( this, tr( "Configuration name" ), tr( "Enter a unique name for the configuration." ) );

            return;
        }

        if ( OperationValue == Operation::Rename )
        {
            m_Profiles.Profiles[iRow].strName = strName;
            m_pList->currentItem()->setText( strName );

            return;
        }

        auto Profile = OperationValue == Operation::Copy ? SourceValue : NewProfile( {}, {}, SourceValue.Engine );
        Profile.strID = QUuid::createUuid().toString( QUuid::WithoutBraces );
        Profile.strName = strName;
        m_Profiles.Profiles.append( std::move( Profile ) );
        m_pList->addItem( strName );
        m_pList->setCurrentRow( m_pList->count() - 1 );
        m_pRemove->setEnabled( true );
    }

    GameProfiles_t &m_Profiles;
    QListWidget *m_pList{};
    QPushButton *m_pRemove{};
};

void ArrangeOptionTabs( QTabWidget &Tabs, QVBoxLayout &Layout )
{
    // Peter: Keep a single page stack for validation, Ctrl+Tab and the existing settings connections.
    Tabs.tabBar()->hide();
    auto pRows = new QVBoxLayout;
    pRows->setSpacing( 0 );
    Layout.insertLayout( 0, pRows );

    const int iSplit = ( Tabs.count() + 1 ) / 2;

    for ( const int iFirst : { iSplit, 0 } )
    {
        auto pRow = new QTabBar;
        pRow->setUsesScrollButtons( false );
        pRow->setDrawBase( false );
        pRow->setExpanding( true );
        pRows->addWidget( pRow );

        // Peter: The inactive row needs an unselected appearance without disabling any of its tabs.
        pRow->addTab( QString{} );
        pRow->setTabVisible( 0, false );
        const int iEnd = iFirst == 0 ? iSplit : Tabs.count();

        for ( int i = iFirst; i < iEnd; ++i )
            pRow->addTab( Tabs.tabText( i ) );

        const auto fnSelect = [pRow, iFirst, iEnd]( int iIndex )
        {
            const QSignalBlocker Quiet( pRow );
            pRow->setCurrentIndex( iIndex >= iFirst && iIndex < iEnd ? iIndex - iFirst + 1 : 0 );
        };

        fnSelect( Tabs.currentIndex() );
        QObject::connect( &Tabs, &QTabWidget::currentChanged, pRow, fnSelect );
        QObject::connect( pRow, &QTabBar::currentChanged, &Tabs, [&Tabs, iFirst]( int iIndex )
                          {
                              if ( iIndex > 0 )
                                  Tabs.setCurrentIndex( iFirst + iIndex - 1 );
                          } );
    }
}

void EditTextureTransparency( QWidget &Parent, GameProfile_t &Profile, const QStringList &Shared )
{
    QDialog Dialog( &Parent );
    Dialog.setWindowTitle( QObject::tr( "Texture transparency - %1" ).arg( Profile.strName ) );
    Dialog.setObjectName( "TextureTransparency" );
    Dialog.setSizeGripEnabled( true );
    auto pLayout = new QVBoxLayout( &Dialog );
    CTextureCatalog Catalog;

    for ( const auto &strWAD : Profile.WADFiles + Shared )
        Catalog.AddWAD( Profile.ResourcePath( strWAD ), WADSource::Configuration );

    auto pNullRow = new QHBoxLayout;
    auto pTile = new QLabel;
    const auto pNull = Catalog.Find( "NULL" );
    const auto Image = pNull ? pNull->Image : QImage( ":/toolbar/null-faces.png" );
    pTile->setPixmap( QPixmap::fromImage( Image.scaled( 32, 32, Qt::KeepAspectRatio, Qt::FastTransformation ) ) );
    pNullRow->addWidget( pTile );
    pNullRow->addWidget( new QLabel( QObject::tr( "NULL  (Transparent NULL Faces)" ) ), 1 );
    auto pPercent = new QSpinBox;
    pPercent->setObjectName( "NullTransparency" );
    pPercent->setRange( 0, 100 );
    pPercent->setSuffix( "%" );
    pPercent->setValue( Profile.nNullTransparency );
    pNullRow->addWidget( pPercent );
    pLayout->addLayout( pNullRow );

    pLayout->addWidget( new QLabel( QObject::tr( "Transparent Tool Textures controls the following list." ) ) );
    auto pTable = new QTableWidget( 0, 2 );
    pTable->setObjectName( "TextureTransparencyRules" );
    pTable->setHorizontalHeaderLabels( { QObject::tr( "Texture" ), QObject::tr( "Transparency (%)" ) } );
    pTable->horizontalHeader()->setSectionResizeMode( 0, QHeaderView::Stretch );
    pTable->horizontalHeader()->setSectionResizeMode( 1, QHeaderView::ResizeToContents );
    pTable->verticalHeader()->hide();
    pTable->verticalHeader()->setDefaultSectionSize( 38 );
    pTable->setIconSize( { 32, 32 } );
    pTable->setSelectionBehavior( QAbstractItemView::SelectRows );
    pTable->setSelectionMode( QAbstractItemView::SingleSelection );
    pTable->setEditTriggers( QAbstractItemView::NoEditTriggers );
    pLayout->addWidget( pTable, 1 );

    const auto fnAppend = [&]( const QString &strName, int nValue )
    {
        const int iRow = pTable->rowCount();
        pTable->insertRow( iRow );
        auto pItem = new QTableWidgetItem( strName );

        if ( const auto pTexture = Catalog.Find( strName ) )
        {
            pItem->setText( pTexture->strName );
            pItem->setIcon( QPixmap::fromImage( pTexture->Image.scaled( 32, 32, Qt::KeepAspectRatio ) ) );
        }
        else
            pItem->setToolTip( QObject::tr( "Unavailable in the configured WADs" ) );

        pTable->setItem( iRow, 0, pItem );
        auto pSpin = new QSpinBox;
        pSpin->setRange( 0, 100 );
        pSpin->setValue( nValue );
        pTable->setCellWidget( iRow, 1, pSpin );
    };

    const auto fnLoad = [&]( const QMap<QString, int> &Rules )
    {
        pTable->setRowCount( 0 );

        for ( auto It = Rules.cbegin(); It != Rules.cend(); ++It )
            fnAppend( It.key(), It.value() );
    };

    fnLoad( Profile.TextureTransparency );
    auto pActions = new QHBoxLayout;
    auto pAdd = new QPushButton( QObject::tr( "Add..." ) );
    auto pRemove = new QPushButton( QObject::tr( "Remove" ) );
    auto pDefaults = new QPushButton( QObject::tr( "Restore Defaults" ) );
    pRemove->setEnabled( false );
    pActions->addWidget( pAdd );
    pActions->addWidget( pRemove );
    pActions->addStretch();
    pActions->addWidget( pDefaults );
    pLayout->addLayout( pActions );

    QObject::connect( pAdd, &QPushButton::clicked, &Dialog, [&]
                      {
                          auto &Settings = EditorSettings();
                          const auto Pick = BrowseTextures( Dialog, Settings, Catalog, {}, {}, {}, {}, true );

                          if ( !Pick )
                              return;

                          if ( Pick->strMaterial.compare( "NULL", Qt::CaseInsensitive ) == 0 )
                          {
                              pPercent->setFocus();
                              pPercent->selectAll();

                              return;
                          }

                          const auto Matches = pTable->findItems( Pick->strMaterial, Qt::MatchFixedString );

                          if ( Matches.isEmpty() )
                              fnAppend( Pick->strMaterial, 65 );

                          const int iRow = Matches.isEmpty() ? pTable->rowCount() - 1 : Matches.first()->row();
                          pTable->setCurrentCell( iRow, 0 );
                          pTable->cellWidget( iRow, 1 )->setFocus();
                      } );
    QObject::connect( pTable, &QTableWidget::currentCellChanged, &Dialog, [pRemove]( int iRow )
                      {
                          pRemove->setEnabled( iRow >= 0 );
                      } );
    QObject::connect( pRemove, &QPushButton::clicked, &Dialog, [pTable]
                      {
                          pTable->removeRow( pTable->currentRow() );
                      } );
    QObject::connect( pDefaults, &QPushButton::clicked, &Dialog, [&]
                      {
                          fnLoad( DefaultTextureTransparency() );
                          pPercent->setValue( 65 );
                      } );

    auto pButtons = new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel );
    pLayout->addWidget( pButtons );
    QObject::connect( pButtons, &QDialogButtonBox::accepted, &Dialog, &QDialog::accept );
    QObject::connect( pButtons, &QDialogButtonBox::rejected, &Dialog, &QDialog::reject );
    ApplyDialogStyle( Dialog );
    Dialog.resize( 434, 476 );

    if ( Dialog.exec() != QDialog::Accepted )
        return;

    Profile.nNullTransparency = pPercent->value();
    Profile.TextureTransparency.clear();

    for ( int iRow = 0; iRow < pTable->rowCount(); ++iRow )
    {
        const auto pSpin = static_cast<QSpinBox *>( pTable->cellWidget( iRow, 1 ) );
        Profile.TextureTransparency.insert( pTable->item( iRow, 0 )->text(), pSpin->value() );
    }
}

class CGameProfileDialog final : public QDialog
{
public:
    CGameProfileDialog( QWidget &Parent, const GameProfiles_t &Profiles, EditorOptions_t *pOptions = nullptr,
                        const QString &strActiveProfile = {}, const std::function<void( QColor )> &fnBackground = {} )
        : QDialog( &Parent ), m_Draft( Profiles.Profiles.isEmpty() ? Defaults() : Profiles ), m_bUseSelectionAsDefault( strActiveProfile.isEmpty() )
    {
        setObjectName( pOptions ? "EditorOptions" : "GameProfiles" );
        setWindowTitle( pOptions ? tr( "Options" ) : tr( "Game Profiles" ) );

        auto pLayout = new QVBoxLayout( this );
        m_pTabs = new QTabWidget;
        m_pTabs->setObjectName( "GameProfileTabs" );

        if ( pOptions )
            pOptions->AddPages( *m_pTabs, fnBackground );

        m_nOptionPages = m_pTabs->count();
        pLayout->addWidget( m_pTabs, 1 );

        const auto strWADFilter = tr( "WAD files (*.wad *.WAD);;All files (*)" );
        auto pTextures = new QWidget;
        pTextures->setWhatsThis( tr( "Add WAD3 archives to make their materials available in the texture browser. "
                                     "Additional archives apply only to the selected configuration and take precedence over shared archives." ) );

        auto pTextureLayout = new QVBoxLayout( pTextures );
        m_pGlobalWads = new COrderedFiles( "OptionsWadFiles" );
        m_pGlobalWads->SetPaths( m_Draft.WADFiles );
        pTextureLayout->addWidget( m_pGlobalWads->ArchiveGroup( tr( "Texture archives for all configurations" ), strWADFilter ), 1 );

        auto pTextureForm = new QFormLayout;
        m_pTextureConfiguration = new QComboBox;
        m_pTextureConfiguration->setObjectName( "TextureConfiguration" );
        pTextureForm->addRow( tr( "Configuration" ), m_pTextureConfiguration );
        pTextureLayout->addLayout( pTextureForm );
        m_pWAD = new COrderedFiles( "GameProfileWadFiles" );
        pTextureLayout->addWidget( m_pWAD->ArchiveGroup( tr( "Additional archives for this configuration" ), strWADFilter ), 1 );

        auto pTransparency = new QGroupBox( tr( "Texture transparency" ) );
        auto pRow = new QHBoxLayout( pTransparency );
        m_pTransparencySummary = new QLabel;
        auto pConfigure = new QPushButton( tr( "Configure..." ) );
        pConfigure->setObjectName( "ConfigureTextureTransparency" );
        pRow->addWidget( m_pTransparencySummary, 1 );
        pRow->addWidget( pConfigure );
        pTextureLayout->addWidget( pTransparency );
        connect( pConfigure, &QPushButton::clicked, this, [this]
                 {
                     StoreActive();
                     EditTextureTransparency( *this, m_Draft.Profiles[m_iActive], m_pGlobalWads->Paths() );
                     UpdateTransparencySummary();
                 } );

        m_pTabs->addTab( pTextures, tr( "Textures" ) );

        m_pConfigurations = new QWidget;
        m_pConfigurations->setObjectName( "GameConfigurationPage" );
        UseConfigurationFont( *m_pConfigurations );
        m_pConfigurations->setWhatsThis( tr( "Select a configuration or use Edit to add, copy or remove one. "
                                             "Select a game data file and use its context menu to change its path or order. "
                                             "The RMF directory is the starting folder when opening or saving a map. "
                                             "Game Profiles includes engine selection and the default for new maps." ) );

        auto pSheet = new QGridLayout( m_pConfigurations );
        pSheet->setColumnStretch( 0, 1 );
        pSheet->setColumnStretch( 1, 1 );
        auto fnLabel = [pSheet]( const QString &strText, QWidget *pBuddy, int iRow, int iColumn, int iSpan )
        {
            auto pControl = new QLabel( strText );
            pControl->setBuddy( pBuddy );
            pSheet->addWidget( pControl, iRow, iColumn, 1, iSpan );
        };

        m_pConfiguration = new QComboBox;
        m_pConfiguration->setObjectName( "GameConfiguration" );
        const auto strScope = strActiveProfile.isEmpty() ? tr( "Use this configuration for new maps." ) : tr( "Use this configuration for the current map." );

        m_pConfiguration->setToolTip( strScope );
        m_pTextureConfiguration->setToolTip( strScope );
        fnLabel( tr( "Configuration:" ), m_pConfiguration, 0, 0, 3 );
        pSheet->addWidget( m_pConfiguration, 1, 0, 1, 2 );

        auto pManage = new QPushButton( tr( "Edit" ) );
        pManage->setObjectName( "EditGameConfigurations" );
        pManage->setAutoDefault( false );
        pSheet->addWidget( pManage, 1, 2 );
        connect( pManage, &QPushButton::clicked, this, [this]
                 {
                     StoreActive();
                     auto Managed = m_Draft;
                     CConfigurationManager Dialog( *this, Managed, m_iActive );

                     if ( Dialog.exec() == QDialog::Accepted )
                     {
                         m_Draft = std::move( Managed );
                         RebuildProfiles( Dialog.Selected() );
                     }
                 } );

        m_pFGD = new COrderedFiles( "GameProfileFgdFiles" );
        m_pFGD->PlaceDefinitions( *pSheet, [this]( const QString &strFile )
                                  {
                                      EditDefinition( strFile );
                                  } );

        auto fnFormat = [&]( const char *pszName, const QString &strCaption, const QString &strValue, int iColumn )
        {
            auto pBox = new QComboBox;
            pBox->setObjectName( QLatin1String( pszName ) );
            pBox->addItem( strValue );
            pBox->setEnabled( false );
            fnLabel( strCaption, pBox, 6, iColumn, 1 );
            pSheet->addWidget( pBox, 7, iColumn );
        };

        fnFormat( "GameTextureFormat", tr( "Texture Format:" ), tr( "WAD3 (HalfLife / TFC)" ), 0 );
        fnFormat( "GameMapType", tr( "Map Type:" ), tr( "HalfLife / TFC" ), 1 );
        m_pPointClass = new CEntityClassBox( "GameProfilePointClass", [this]
                                             {
                                                 return ClassNames( FGDClassKind::Point );
                                             } );

        fnLabel( tr( "Default PointEntity class:" ), m_pPointClass, 8, 0, 1 );
        pSheet->addWidget( m_pPointClass, 9, 0 );
        m_pBrushClass = new CEntityClassBox( "GameProfileBrushClass", [this]
                                             {
                                                 return ClassNames( FGDClassKind::Solid );
                                             } );

        fnLabel( tr( "Default SolidEntity class:" ), m_pBrushClass, 8, 1, 2 );
        pSheet->addWidget( m_pBrushClass, 9, 1, 1, 2 );
        int iDirectoryRow = 10;
        auto fnDirectory = [&]( const QString &strCaption, const char *pszName, QString GameProfile_t::*pMember )
        {
            const auto [pField, pBrowse] = PathControls( strCaption, QLatin1String( pszName ), pMember, true );
            fnLabel( strCaption, pField, iDirectoryRow, 0, 3 );
            pSheet->addWidget( pField, iDirectoryRow + 1, 0, 1, 2 );
            pSheet->addWidget( pBrowse, iDirectoryRow + 1, 2 );
            iDirectoryRow += 2;
        };

        fnDirectory( tr( "Game Executable Directory (ex: c:\\Half-Life)" ), "GameProfileGameDirectory",
                     &GameProfile_t::strGameDirectory );
        fnDirectory( tr( "Mod Directory (ex: C:\\Half-Life\\tfc):" ), "GameProfileModDirectory",
                     &GameProfile_t::strModDirectory );
        fnDirectory( tr( "Game Directory (ex: C:\\Half-Life\\valve)" ), "GameProfileBaseGameDirectory",
                     &GameProfile_t::strBaseGameDirectory );
        fnDirectory( tr( "Additional resource folders (separate with ;)" ), "GameProfileResources", &GameProfile_t::strResourceDirectories );
        fnDirectory( tr( "RMF Directory:" ), "GameProfileRmfDirectory", &GameProfile_t::strRMFDirectory );
        auto pFiles = m_pFGD->model();
        connect( pFiles, &QAbstractItemModel::rowsInserted, this, &CGameProfileDialog::InvalidateClasses );
        connect( pFiles, &QAbstractItemModel::rowsRemoved, this, &CGameProfileDialog::InvalidateClasses );
        connect( pFiles, &QAbstractItemModel::modelReset, this, &CGameProfileDialog::InvalidateClasses );
        connect( pFiles, &QAbstractItemModel::dataChanged, this, &CGameProfileDialog::InvalidateClasses );
        m_pTabs->addTab( m_pConfigurations, tr( "Game Configurations" ) );

        auto pCompilers = new QWidget;
        pCompilers->setWhatsThis( tr( "Choose the game and compile executables for the selected configuration. "
                                      "Run Map uses these paths and publishes the compiled BSP to the compiled maps directory." ) );

        auto pCompilerForm = new QFormLayout( pCompilers );
        m_pBuildConfiguration = new QComboBox;
        m_pBuildConfiguration->setObjectName( "BuildConfiguration" );
        m_pBuildConfiguration->setToolTip( strScope );
        pCompilerForm->addRow( tr( "Configuration" ), m_pBuildConfiguration );
        AddPath( *pCompilerForm, tr( "Game executable" ), "GameProfileExecutable", &GameProfile_t::strExecutable, false );

        AddPath( *pCompilerForm, tr( "Model viewer" ), "GameProfileModelViewer", &GameProfile_t::strModelViewer, false );
        auto pChooseFolder = new QPushButton( tr( "Choose Folder..." ) );
        pChooseFolder->setObjectName( "GameProfileCompilerFolder" );
        pChooseFolder->setToolTip( tr( "Fill the four compiler paths from an installed SDHLT, ReSDHLT, VHLT or Valve SDK suite." ) );
        pChooseFolder->setAutoDefault( false );
        connect( pChooseFolder, &QPushButton::clicked, this, &CGameProfileDialog::ChooseCompilerFolder );
        pCompilerForm->addRow( tr( "Compiler suite" ), pChooseFolder );
        m_CompilerFields = {
            AddPath( *pCompilerForm, tr( "CSG executable" ), "GameProfileCsg", &GameProfile_t::strCSG, false ),
            AddPath( *pCompilerForm, tr( "BSP executable" ), "GameProfileBsp", &GameProfile_t::strBSP, false ),
            AddPath( *pCompilerForm, tr( "VIS executable" ), "GameProfileVis", &GameProfile_t::strVIS, false ),
            AddPath( *pCompilerForm, tr( "RAD executable" ), "GameProfileRad", &GameProfile_t::strRAD, false ) };
        AddPath( *pCompilerForm, tr( "Compiled maps directory" ), "GameProfileMapDirectory", &GameProfile_t::strMapDirectory, true );
        m_pTabs->addTab( pCompilers, tr( "Build Programs" ) );

        if ( pOptions )
        {
            AddShortcutPage( *m_pTabs, pOptions->Shortcuts );
            ArrangeOptionTabs( *m_pTabs, *pLayout );
        }
        else
        {
            auto pProfilePage = new QWidget;
            auto pProfileLayout = new QHBoxLayout( pProfilePage );
            auto pColumn = new QVBoxLayout;
            m_pProfiles = new QListWidget;
            m_pProfiles->setObjectName( "GameProfileList" );
            pColumn->addWidget( new QLabel( tr( "Configurations" ) ) );
            pColumn->addWidget( m_pProfiles );

            auto pCommands = new QHBoxLayout;
            auto fnButton = [&]( const QString &strText, const char *pszName, auto fnCallback )
            {
                auto pControl = new QPushButton( strText );
                pControl->setObjectName( QLatin1String( pszName ) );
                pControl->setAutoDefault( false );
                pCommands->addWidget( pControl );
                connect( pControl, &QPushButton::clicked, this, fnCallback );

                return pControl;
            };

            fnButton( tr( "Add" ), "GameProfileNew", [this]
                      {
                          AddProfile( false );
                      } );

            fnButton( tr( "Copy" ), "GameProfileCopy", [this]
                      {
                          AddProfile( true );
                      } );

            m_pRemove = fnButton( tr( "Remove" ), "GameProfileDelete", [this]
                                  {
                                      DeleteProfile();
                                  } );

            pColumn->addLayout( pCommands );
            pProfileLayout->addLayout( pColumn );

            auto pDetails = new QFormLayout;
            m_pName = new QLineEdit;
            m_pName->setObjectName( "GameProfileName" );
            pDetails->addRow( tr( "Configuration name" ), m_pName );

            m_pEngine = new QComboBox;
            m_pEngine->setObjectName( "GameProfileEngine" );
            m_pEngine->addItem( tr( "GoldSrc" ), int( GameEngine::GoldSrc ) );
            m_pEngine->addItem( tr( "Xash3D" ), int( GameEngine::Xash3D ) );
            pDetails->addRow( tr( "Engine" ), m_pEngine );

            m_pDefault = new QComboBox;
            m_pDefault->setObjectName( "GameProfileDefault" );
            pDetails->addRow( tr( "Default for new maps" ), m_pDefault );
            pProfileLayout->addLayout( pDetails );
            m_pTabs->addTab( pProfilePage, tr( "Profiles" ) );
            m_pTabs->setCurrentWidget( pProfilePage );
            connect( m_pProfiles, &QListWidget::currentRowChanged, m_pConfiguration, &QComboBox::setCurrentIndex );
            connect( m_pDefault, &QComboBox::currentIndexChanged, this, [this]
                     {
                         m_bUseSelectionAsDefault = false;
                         m_Draft.strDefaultID = m_pDefault->currentData().toString();
                     } );
            connect( m_pName, &QLineEdit::textChanged, this, [this]( const QString &strName )
                     {
                         if ( m_iActive >= 0 )
                         {
                             const auto strLabel = DisplayName( strName );
                             m_pProfiles->item( m_iActive )->setText( strLabel );

                             for ( auto pSelector : { m_pConfiguration, m_pDefault, m_pBuildConfiguration, m_pTextureConfiguration } )
                                 pSelector->setItemText( m_iActive, strLabel );
                         }

                         m_pError->hide();
                     } );
        }

        m_pError = new QLabel;
        m_pError->setObjectName( "GameProfileError" );
        m_pError->setTextFormat( Qt::PlainText );
        m_pError->setWordWrap( true );
        m_pError->hide();
        pLayout->addWidget( m_pError );

        m_pButtons = new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel );

        auto *pFooter = new QBoxLayout( QBoxLayout::LeftToRight );
        pLayout->addLayout( pFooter );

        if ( pOptions )
        {
            auto *pTools = new QHBoxLayout;
            const auto fnButton = [&]( const QString &strName, const QString &strText )
            {
                auto *pButton = new QPushButton( strText );
                pButton->setObjectName( strName );
                pButton->setAutoDefault( false );
                pTools->addWidget( pButton );

                return pButton;
            };

            m_pImport = fnButton( "ImportSettings", tr( "Import Settings..." ) );
            m_pExport = fnButton( "ExportSettings", tr( "Export Settings..." ) );
            m_pRestore = fnButton( "RestoreSettings", tr( "Restore Defaults..." ) );
            pTools->addStretch();
            pFooter->addLayout( pTools, 1 );
            m_pButtons->addButton( QDialogButtonBox::Apply );
        }

        pFooter->addWidget( m_pButtons );
        connect( m_pButtons, &QDialogButtonBox::accepted, this, &CGameProfileDialog::accept );
        connect( m_pButtons, &QDialogButtonBox::rejected, this, &QDialog::reject );
        connect( m_pConfiguration, &QComboBox::currentIndexChanged, this, [this]( int iRow )
                 {
                     StoreActive();
                     ShowProfile( iRow );
                 } );

        for ( auto pSelector : { m_pBuildConfiguration, m_pTextureConfiguration } )
            connect( pSelector, &QComboBox::currentIndexChanged, m_pConfiguration, &QComboBox::setCurrentIndex );

        const auto strID = m_Draft.Find( strActiveProfile ) ? strActiveProfile : m_Draft.strDefaultID;
        const auto Initial = std::ranges::find( m_Draft.Profiles, strID, &GameProfile_t::strID );
        RebuildProfiles( Initial == m_Draft.Profiles.end() ? 0 : int( Initial - m_Draft.Profiles.begin() ) );
        ApplyDialogStyle( *this );

        const int iFrame = style()->pixelMetric( QStyle::PM_MdiSubWindowFrameWidth, nullptr, this );
        const int iTitle = style()->pixelMetric( QStyle::PM_TitleBarHeight, nullptr, this );
        const QSize Available = screen()->availableGeometry().size() - QSize( 2 * iFrame, 2 * iFrame + iTitle );
        if ( pOptions && pFooter->minimumSize().width() + pLayout->contentsMargins().left() + pLayout->contentsMargins().right() > Available.width() )
            pFooter->setDirection( QBoxLayout::TopToBottom );

        const QSize Preferred = sizeHint();

        if ( Preferred.width() > Available.width() || Preferred.height() > Available.height() )
        {
            const int iTabs = pLayout->indexOf( m_pTabs );
            auto *pScroll = new QScrollArea( this );
            pScroll->setFrameShape( QFrame::NoFrame );
            pScroll->setWidgetResizable( true );
            pLayout->removeWidget( m_pTabs );
            pScroll->setWidget( m_pTabs );
            pLayout->insertWidget( iTabs, pScroll, 1 );
            const int nScrollWidth = Preferred.height() > Available.height() ? style()->pixelMetric( QStyle::PM_ScrollBarExtent ) : 0;
            resize( ( Preferred + QSize( nScrollWidth, 0 ) ).boundedTo( Available ) );
        }
    }

    ~CGameProfileDialog() override
    {
        disconnect( m_pFGD->model(), nullptr, this, nullptr );
    }

    void AllowSkip()
    {
        m_pButtons->button( QDialogButtonBox::Cancel )->setText( tr( "Skip" ) );
    }

    void ConnectOptions( const std::function<bool()> &fnCommit, const std::function<void()> &fnImport,
                         const std::function<void()> &fnExport, const std::function<void()> &fnRestore )
    {
        m_fnCommit = fnCommit;
        connect( m_pButtons->button( QDialogButtonBox::Apply ), &QPushButton::clicked, this, fnCommit );
        connect( m_pImport, &QPushButton::clicked, this, fnImport );
        connect( m_pExport, &QPushButton::clicked, this, fnExport );
        connect( m_pRestore, &QPushButton::clicked, this, fnRestore );
    }

    void ReloadOptions( EditorOptions_t &Draft, CEditorSettings &Store, const std::function<void( QColor )> &fnBackground )
    {
        const auto strID = SelectedID();
        const int iTab = m_pTabs->currentIndex();
        const QSignalBlocker Quiet( m_pTabs );

        // Peter: These pages bind directly to the draft. Rebuilding them
        // also refreshes slider pairs, dependencies and the shortcut tree.
        delete m_pTabs->widget( m_pTabs->count() - 1 );

        for ( int i = 0; i < m_nOptionPages; ++i )
            delete m_pTabs->widget( 0 );

        Draft = {};
        Draft.Load( Store );
        Draft.ApplyAppearance();
        Draft.AddPages( *m_pTabs, fnBackground );
        AddShortcutPage( *m_pTabs, Draft.Shortcuts );
        m_pTabs->setCurrentIndex( iTab );
        m_Draft = LoadGameProfiles( Store );
        m_pGlobalWads->SetPaths( m_Draft.WADFiles );
        const auto *pActive = m_Draft.Find( m_bUseSelectionAsDefault ? m_Draft.strDefaultID : strID );
        RebuildProfiles( pActive ? int( pActive - m_Draft.Profiles.constData() ) : 0 );
        InvalidateClasses();
        m_pError->hide();

        if ( fnBackground )
            fnBackground( Draft.Views.CameraColor );
    }

    QString SelectedID() const
    {
        return m_pConfiguration->currentData().toString();
    }

    const GameProfiles_t &Profiles() const
    {
        return m_Draft;
    }

    bool OpenedDefinition() const
    {
        return m_bOpenedDefinition;
    }

    GameProfiles_t TakeProfiles()
    {
        return std::move( m_Draft );
    }

    void done( int iResult ) override
    {
        if ( iResult != QDialog::Accepted || ( m_fnCommit ? m_fnCommit() : Validate() ) )
            QDialog::done( iResult );
    }

    bool Validate()
    {
        StoreActive();
        m_Draft.WADFiles = m_pGlobalWads->Paths();
        QSet<QString> IDs;
        QSet<QString> Names;

        for ( int iRow = 0; iRow < m_Draft.Profiles.size(); ++iRow )
        {
            const auto &Profile = m_Draft.Profiles[iRow];
            const auto strName = Profile.strName.toCaseFolded();

            if ( strName.isEmpty() || Names.contains( strName ) )
            {
                const int iInvalid = m_Draft.Profiles[m_iActive].strName.toCaseFolded() == strName ? m_iActive : iRow;
                m_pConfiguration->setCurrentIndex( iInvalid );

                if ( m_pName )
                {
                    m_pTabs->setCurrentWidget( m_pTabs->widget( m_pTabs->count() - 1 ) );
                    m_pName->setFocus();
                }

                ShowError( strName.isEmpty() ? tr( "Enter a name for each profile." )
                                             : tr( "Each profile needs a unique name. “%1” is used twice." ).arg( Profile.strName ) );

                return false;
            }

            if ( !ValidID( Profile.strID ) || IDs.contains( Profile.strID ) || EngineKey( Profile.Engine ).isEmpty() )
            {
                m_pConfiguration->setCurrentIndex( iRow );
                ShowError( tr( "This profile has an invalid identifier or engine." ) );

                return false;
            }

            Names.insert( strName );
            IDs.insert( Profile.strID );
        }

        if ( !IDs.contains( m_Draft.strDefaultID ) )
        {
            ShowError( tr( "Choose a default profile for new maps." ) );

            return false;
        }

        return true;
    }

private:
    void InvalidateClasses()
    {
        m_pPointClass->InvalidateChoices();
        m_pBrushClass->InvalidateChoices();

        if ( m_bClassError )
            m_pError->hide();
    }

    QStringList ClassNames( FGDClassKind KindValue )
    {
        StoreActive();
        const auto &Profile = m_Draft.Profiles[m_iActive];
        auto ResultValue = LoadProfileClasses( Profile );
        QStringList Names;

        if ( const auto *pError = std::get_if<FGDDiagnostic_t>( &ResultValue ) )
        {
            const auto &Location = pError->Location;
            const auto strPath = QString::fromStdU16String( Location.File.generic_u16string() );
            ShowError( tr( "Class suggestions incomplete. Check %1 (line %2, column %3). %4" )
                           .arg( QFileInfo( strPath ).fileName() )
                           .arg( Location.iLine )
                           .arg( Location.iColumn )
                           .arg( QString::fromStdString( pError->strMessage ) ) );
            m_bClassError = true;

            // Peter: I only retry suggestions when the error identifies a top-level file.
            // The profile and the map still use the full, ordered list of definitions.
            if ( Profile.FGDFiles.size() > 1 )
            {
                auto Remaining = Profile;
                const auto nRemoved = Remaining.FGDFiles.removeIf( [&]( const QString &strFile )
                                                                   {
                                                                       return DefinitionPath( Profile, strFile ) == strPath;
                                                                   } );

                if ( nRemoved && !Remaining.FGDFiles.isEmpty() )
                    ResultValue = LoadProfileClasses( Remaining );
            }
        }
        else if ( m_bClassError )
        {
            m_pError->hide();
            m_bClassError = false;
        }

        if ( const auto *pCatalog = std::get_if<FGDCatalog_t>( &ResultValue ) )
        {
            for ( const auto &Entry : pCatalog->Classes )
                if ( Entry.KindValue == KindValue && Entry.strName != "worldspawn" )
                    Names.append( QString::fromStdString( Entry.strName ) );
        }

        return Names;
    }

    void EditDefinition( const QString &strFile )
    {
        StoreActive();
        const QFileInfo Info( m_Draft.Profiles[m_iActive].ResourcePath( strFile ) );

        if ( !Info.isFile() )
        {
            ShowError( tr( "Game data file was not found: %1" ).arg( Info.absoluteFilePath() ) );

            return;
        }

        const auto strPath = Info.canonicalFilePath();
        InvalidateClasses();

        if ( QFileInfo( strPath ).suffix().compare( "fgd", Qt::CaseInsensitive ) == 0 &&
             !QFileInfo( strPath ).isExecutable() && QDesktopServices::openUrl( QUrl::fromLocalFile( strPath ) ) )
        {
            m_bOpenedDefinition = true;

            return;
        }

        const auto strEditor = QFileDialog::getOpenFileName( this, tr( "Choose a text editor for the game data file" ) );

        if ( strEditor.isEmpty() )
            return;

        if ( QProcess::startDetached( strEditor, { strPath } ) )
            m_bOpenedDefinition = true;
        else
            ShowError( tr( "Could not start the selected text editor." ) );
    }

    QString DisplayName( const QString &strName ) const
    {
        const auto strTrimmed = strName.trimmed();

        return strTrimmed.isEmpty() ? tr( "Unnamed profile" ) : strTrimmed;
    }

    std::pair<QLineEdit *, QPushButton *> PathControls( const QString &strLabel, const QString &strName,
                                                        QString GameProfile_t::*pMember, bool bDirectory )
    {
        auto pField = new QLineEdit;
        pField->setObjectName( strName );

        if ( pMember == &GameProfile_t::strGameDirectory || pMember == &GameProfile_t::strModDirectory || pMember == &GameProfile_t::strBaseGameDirectory )
            connect( pField, &QLineEdit::textChanged, this, &CGameProfileDialog::InvalidateClasses );

        m_PathFields.append( { pMember, pField } );

        auto pBrowse = new QPushButton( tr( "Browse..." ) );
        pBrowse->setObjectName( strName + "Browse" );
        pBrowse->setAutoDefault( false );
        connect( pBrowse, &QPushButton::clicked, this, [this, strLabel, bDirectory, pField]
                 {
                     const QString strInitial = pField->text();
                     const auto strChosen = bDirectory ? QFileDialog::getExistingDirectory( this, strLabel, strInitial )
                                                       : QFileDialog::getOpenFileName( this, strLabel, strInitial );

                     if ( !strChosen.isEmpty() )
                         pField->setText( strChosen );
                 } );

        return { pField, pBrowse };
    }

    QLineEdit *AddPath( QFormLayout &Form, const QString &strLabel, const QString &strName, QString GameProfile_t::*pMember, bool bDirectory )
    {
        const auto [pField, pBrowse] = PathControls( strLabel, strName, pMember, bDirectory );
        auto pRow = new QHBoxLayout;
        pRow->addWidget( pField, 1 );
        pRow->addWidget( pBrowse );
        Form.addRow( strLabel, pRow );

        return pField;
    }

    void ChooseCompilerFolder()
    {
        const auto &Profile = m_Draft.Profiles[m_iActive];
        const auto strCSG = m_CompilerFields.front()->text();
        const auto strInitial = strCSG.isEmpty() ? Profile.strGameDirectory : QFileInfo( Profile.ResourcePath( strCSG ) ).absolutePath();
        const auto strSelected = QFileDialog::getExistingDirectory( this, tr( "Choose a compiler folder" ), strInitial );

        if ( strSelected.isEmpty() )
            return;

        const QDir Folder( strSelected );
        QStringList Missing;
        auto Suites = CompilerSuites( Folder, Missing );

        if ( Suites.isEmpty() )
            Suites = CompilerSuites( QDir( Folder.filePath( "tools" ) ), Missing );

        if ( Suites.isEmpty() )
        {
            ShowError( Missing.isEmpty()
                           ? tr( "Could not find a compiler suite in %1. Choose a folder with the SDHLT, ReSDHLT, VHLT or Valve SDK programs." ).arg( strSelected )
                           : tr( "The compiler suite in %1 is incomplete. Missing %2." ).arg( strSelected, Missing.join( ", " ) ) );

            return;
        }

        qsizetype iChosen = 0;

        if ( Suites.size() > 1 )
        {
            QStringList Labels;

            for ( const auto &Suite : Suites )
                Labels.append( Suite.strLabel );

            bool bAccepted = false;
            const auto strChoice = QInputDialog::getItem( this, tr( "Choose compiler suite" ), tr( "CSG program for the suite" ),
                                                          Labels, 0, false, &bAccepted );

            if ( !bAccepted )
                return;

            iChosen = Labels.indexOf( strChoice );
        }

        const auto &Paths = Suites.at( iChosen ).Paths;

        for ( std::size_t iLoopIndex = 0; iLoopIndex < m_CompilerFields.size(); ++iLoopIndex )
            m_CompilerFields[iLoopIndex]->setText( Paths.at( qsizetype( iLoopIndex ) ) );

        m_pError->hide();
    }

    void StoreActive()
    {
        if ( m_iActive < 0 )
            return;

        auto &Profile = m_Draft.Profiles[m_iActive];
        const auto PreviousRoots = Profile.ResourceRoots();

        if ( m_pName )
        {
            Profile.strName = m_pName->text().trimmed();
            Profile.Engine = GameEngine( m_pEngine->currentData().toInt() );
        }

        Profile.strDefaultPointClass = m_pPointClass->currentText().trimmed();
        Profile.strDefaultBrushClass = m_pBrushClass->currentText().trimmed();
        Profile.FGDFiles = m_pFGD->Paths();
        Profile.WADFiles = m_pWAD->Paths();

        for ( const auto &[pMember, pField] : m_PathFields )
            Profile.*pMember = pField->text();

        if ( Profile.ResourceRoots() != PreviousRoots )
        {
            AddInstalledToolWAD( Profile, m_pGlobalWads->Paths() );
            m_pWAD->SetPaths( Profile.WADFiles );
        }
    }

    void UpdateTransparencySummary()
    {
        const auto &Profile = m_Draft.Profiles[m_iActive];
        m_pTransparencySummary->setText( tr( "%1 textures    NULL %2%" ).arg( Profile.TextureTransparency.size() ).arg( Profile.nNullTransparency ) );
    }

    void ShowProfile( int iRow )
    {
        m_iActive = iRow;

        if ( m_iActive < 0 )
            return;

        const QSignalBlocker QuietConfiguration( m_pConfiguration );
        const QSignalBlocker QuietBuild( m_pBuildConfiguration );
        const QSignalBlocker QuietTextures( m_pTextureConfiguration );
        m_pConfiguration->setCurrentIndex( iRow );
        m_pBuildConfiguration->setCurrentIndex( iRow );
        m_pTextureConfiguration->setCurrentIndex( iRow );
        const auto &Profile = m_Draft.Profiles[m_iActive];

        // Peter: With no map open I follow the selection until the user
        // explicitly chooses a separate default on the Profiles tab.
        if ( m_bUseSelectionAsDefault )
        {
            m_Draft.strDefaultID = Profile.strID;

            if ( m_pDefault )
            {
                const QSignalBlocker QuietDefault( m_pDefault );
                m_pDefault->setCurrentIndex( iRow );
            }
        }

        if ( m_pName )
        {
            const QSignalBlocker QuietName( m_pName );
            const QSignalBlocker QuietList( m_pProfiles );
            m_pName->setText( Profile.strName );
            m_pEngine->setCurrentIndex( std::max( 0, m_pEngine->findData( int( Profile.Engine ) ) ) );
            m_pProfiles->setCurrentRow( iRow );
        }

        m_pPointClass->setEditText( Profile.strDefaultPointClass );
        m_pBrushClass->setEditText( Profile.strDefaultBrushClass );
        UpdateTransparencySummary();
        m_pFGD->SetPaths( Profile.FGDFiles );
        m_pWAD->SetPaths( Profile.WADFiles );

        for ( const auto &[pMember, pField] : m_PathFields )
            pField->setText( Profile.*pMember );
    }

    void RebuildProfiles( int iRow )
    {
        const QSignalBlocker QuietList( m_pProfiles );
        const QSignalBlocker QuietConfiguration( m_pConfiguration );
        const QSignalBlocker QuietDefault( m_pDefault );
        const QSignalBlocker QuietBuild( m_pBuildConfiguration );
        const QSignalBlocker QuietTextures( m_pTextureConfiguration );

        if ( m_pProfiles )
            m_pProfiles->clear();

        for ( auto pSelector : { m_pConfiguration, m_pDefault, m_pBuildConfiguration, m_pTextureConfiguration } )
            if ( pSelector )
                pSelector->clear();

        for ( const auto &Profile : m_Draft.Profiles )
        {
            const auto strName = DisplayName( Profile.strName );

            if ( m_pProfiles )
                m_pProfiles->addItem( strName );

            for ( auto pSelector : { m_pConfiguration, m_pDefault, m_pBuildConfiguration, m_pTextureConfiguration } )
                if ( pSelector )
                    pSelector->addItem( strName, Profile.strID );
        }

        if ( !m_Draft.Find( m_Draft.strDefaultID ) )
        {
            m_Draft.strDefaultID = m_Draft.Profiles.first().strID;
            iRow = 0;
        }

        if ( m_pDefault )
            m_pDefault->setCurrentIndex( m_pDefault->findData( m_Draft.strDefaultID ) );

        ShowProfile( iRow );

        if ( m_pRemove )
            m_pRemove->setEnabled( m_Draft.Profiles.size() > 1 );
    }

    void AddProfile( bool bCopy )
    {
        StoreActive();
        const auto strBase = bCopy ? tr( "Copy of %1" ).arg( m_Draft.Profiles[m_iActive].strName ) : tr( "New profile" );
        QString strName = strBase;
        int iSuffix = 2;

        while ( std::ranges::any_of( m_Draft.Profiles, [&]( const GameProfile_t &Profile )
                                     {
                                         return Profile.strName.compare( strName, Qt::CaseInsensitive ) == 0;
                                     } ) )
            strName = tr( "%1 %2" ).arg( strBase ).arg( iSuffix++ );

        const auto Engine = m_iActive >= 0 ? m_Draft.Profiles[m_iActive].Engine : GameEngine::GoldSrc;
        auto Profile = bCopy ? m_Draft.Profiles[m_iActive] : NewProfile( {}, {}, Engine );
        Profile.strID = QUuid::createUuid().toString( QUuid::WithoutBraces );
        Profile.strName = strName;
        m_Draft.Profiles.append( std::move( Profile ) );
        RebuildProfiles( int( m_Draft.Profiles.size() - 1 ) );
        m_pTabs->setCurrentWidget( m_pTabs->widget( m_pTabs->count() - 1 ) );
        m_pName->selectAll();
        m_pName->setFocus();
    }

    void DeleteProfile()
    {
        if ( m_iActive < 0 || m_Draft.Profiles.size() < 2 )
            return;

        const int iRemoved = m_iActive;
        m_Draft.Profiles.removeAt( iRemoved );
        RebuildProfiles( std::min( iRemoved, int( m_Draft.Profiles.size() - 1 ) ) );
        m_pError->hide();
    }

    void ShowError( const QString &strMessage )
    {
        m_bClassError = false;
        m_pError->setText( strMessage );
        m_pError->show();
    }

    std::function<bool()> m_fnCommit;
    QPushButton *m_pImport{};
    QPushButton *m_pExport{};
    QPushButton *m_pRestore{};
    int m_nOptionPages = 0;
    GameProfiles_t m_Draft;
    bool m_bUseSelectionAsDefault;
    int m_iActive = -1;
    QComboBox *m_pConfiguration{};
    QListWidget *m_pProfiles{};
    QComboBox *m_pDefault{};
    QComboBox *m_pBuildConfiguration{};
    QComboBox *m_pTextureConfiguration{};
    QComboBox *m_pEngine{};
    QLineEdit *m_pName{};
    CEntityClassBox *m_pPointClass{};
    CEntityClassBox *m_pBrushClass{};
    bool m_bOpenedDefinition{};
    QTabWidget *m_pTabs{};
    QWidget *m_pConfigurations{};
    QDialogButtonBox *m_pButtons{};
    COrderedFiles *m_pFGD{};
    QLabel *m_pTransparencySummary{};
    COrderedFiles *m_pWAD{};
    COrderedFiles *m_pGlobalWads{};
    QPushButton *m_pRemove{};
    QLabel *m_pError{};
    bool m_bClassError{};
    std::array<QLineEdit *, 4> m_CompilerFields{};
    QList<std::pair<QString GameProfile_t::*, QLineEdit *>> m_PathFields;
};

}

const GameProfile_t *GameProfiles_t::Find( const QString &strID ) const
{
    const auto Item = std::ranges::find( Profiles, strID, &GameProfile_t::strID );

    return Item == Profiles.end() ? nullptr : &*Item;
}

QMap<QString, int> DefaultTextureTransparency()
{
    QMap<QString, int> Rules;

    for ( const auto &Tool : TOOL_TEXTURES )
        if ( Tool.Material != ToolMaterial::Null )
            Rules.insert( QString::fromLatin1( Tool.pszName ).toUpper(), 65 );

    return Rules;
}

bool GameProfiles_t::HasAlternativeProfile() const
{
    // Peter: I skip the picker when the only alternatives are the unused
    // GoldSrc and Xash3D templates that ship with every new installation.
    const auto Stock = Defaults();

    return std::ranges::any_of( Profiles, [&]( const auto &Profile )
                                {
                                    return Profile.strID != strDefaultID && !Stock.Profiles.contains( Profile );
                                } );
}

GameProfiles_t LoadGameProfiles( const CEditorSettings &Settings )
{
    const auto Stored = Settings.Value( "GameProfiles/configuration" ).toMap();
    GameProfiles_t ResultValue;
    QSet<QString> IDs;
    QSet<QString> Names;

    for ( const auto &Value : Stored.value( "profiles" ).toList() )
    {
        const auto Record = Value.toMap();
        GameProfile_t Profile;

        for ( const auto &Field : TEXT_FIELDS )
            Profile.*Field.pMember = Record.value( QLatin1String( Field.pszKey ) ).toString();

        if ( !Record.contains( "rmfDirectory" ) )
            Profile.strRMFDirectory = Profile.strMapDirectory;

        Profile.strName = Profile.strName.trimmed();
        const auto strName = Profile.strName.toCaseFolded();
        const auto strEngine = Record.value( "engine" ).toString();

        if ( !ValidID( Profile.strID ) || IDs.contains( Profile.strID ) || strName.isEmpty() || Names.contains( strName ) || ( strEngine != "goldsrc" && strEngine != "xash3d" ) )
            continue;

        Profile.Engine = strEngine == "xash3d" ? GameEngine::Xash3D : GameEngine::GoldSrc;
        Profile.FGDFiles = Record.value( "fgdFiles" ).toStringList();
        Profile.WADFiles = Record.value( "wadFiles" ).toStringList();
        Profile.nNullTransparency = std::clamp( Record.value( "nullTransparency", 65 ).toInt(), 0, 100 );

        // Peter: An empty list is intentional. Only older profiles need the tool defaults.
        if ( Record.contains( "textureTransparency" ) )
        {
            Profile.TextureTransparency.clear();
            QSet<QString> Seen{ "null" };
            const auto Rules = Record.value( "textureTransparency" ).toMap();

            for ( auto It = Rules.cbegin(); It != Rules.cend(); ++It )
            {
                const auto strKey = It.key().toCaseFolded();

                if ( strKey.isEmpty() || Seen.contains( strKey ) )
                    continue;

                Seen.insert( strKey );
                Profile.TextureTransparency.insert( It.key(), std::clamp( It.value().toInt(), 0, 100 ) );
            }
        }

        if ( !Record.contains( "toolWadInitialized" ) )
            AddInstalledToolWAD( Profile, Stored.value( "wadFiles" ).toStringList() );

        IDs.insert( Profile.strID );
        Names.insert( strName );
        ResultValue.Profiles.append( std::move( Profile ) );
    }

    if ( ResultValue.Profiles.isEmpty() )
        ResultValue = Defaults();
    else
        ResultValue.strDefaultID = Stored.value( "defaultId" ).toString();

    ResultValue.WADFiles = Stored.value( "wadFiles" ).toStringList();

    if ( !ResultValue.Find( ResultValue.strDefaultID ) )
        ResultValue.strDefaultID = ResultValue.Profiles.first().strID;

    return ResultValue;
}

static QVariantMap ProfileValues( const GameProfiles_t &Profiles, QVariantMap Saved )
{
    QMap<QString, QVariantMap> Prior;

    for ( const auto &Value : Saved.value( "profiles" ).toList() )
    {
        const auto Entry = Value.toMap();
        Prior.insert( Entry.value( "id" ).toString(), Entry );
    }

    QVariantList Entries;
    Entries.reserve( Profiles.Profiles.size() );

    for ( const auto &Profile : Profiles.Profiles )
    {
        auto Entry = Prior.value( Profile.strID );

        for ( const auto &Field : TEXT_FIELDS )
            Entry.insert( QLatin1String( Field.pszKey ), Profile.*Field.pMember );

        Entry.insert( "engine", EngineKey( Profile.Engine ) );
        Entry.insert( "fgdFiles", Profile.FGDFiles );
        Entry.insert( "wadFiles", Profile.WADFiles );
        Entry.insert( "nullTransparency", Profile.nNullTransparency );
        QVariantMap Rules;

        for ( auto It = Profile.TextureTransparency.cbegin(); It != Profile.TextureTransparency.cend(); ++It )
            Rules.insert( It.key(), It.value() );

        Entry.insert( "textureTransparency", Rules );
        Entry.insert( "toolWadInitialized", true );
        Entries.append( Entry );
    }

    Saved.insert( "defaultId", Profiles.strDefaultID );
    Saved.insert( "profiles", Entries );
    Saved.insert( "wadFiles", Profiles.WADFiles );

    return Saved;
}

void SaveGameProfiles( CEditorSettings &Settings, const GameProfiles_t &Profiles )
{
    const auto Saved = Settings.Value( "GameProfiles/configuration" ).toMap();
    Settings.SetValue( "GameProfiles/configuration", ProfileValues( Profiles, Saved ) );
}

bool EditGameProfiles( QWidget &Parent, GameProfiles_t &Profiles, bool bFirstRun, QString *pMapProfile )
{
    CGameProfileDialog Dialog( Parent, Profiles, nullptr, pMapProfile ? *pMapProfile : QString{} );

    if ( bFirstRun )
        Dialog.AllowSkip();

    if ( Dialog.exec() != QDialog::Accepted )
        return false;

    if ( pMapProfile )
        *pMapProfile = Dialog.SelectedID();

    Profiles = Dialog.TakeProfiles();

    return true;
}

void EditOptions( QWidget &Parent, EditorOptions_t &Options, GameProfiles_t &Profiles, const QString &strActiveProfile,
                  const std::function<void( bool, const QString & )> &fnApplied, const std::function<void( QColor )> &fnBackground,
                  CEditorSettings &Settings, const QString &strMapPath )
{
    auto Draft = Options;
    auto Before = Settings.Values();
    auto Pending = Before;
    CGameProfileDialog Dialog( Parent, Profiles, &Draft, strActiveProfile, fnBackground );
    const auto fnCapture = [&]
    {
        if ( !Dialog.Validate() )
            return false;

        CEditorSettings Store( Pending );
        Draft.Save( Store );
        SaveGameProfiles( Store, Dialog.Profiles() );
        const auto Errors = Store.TakeWarnings();

        if ( !Errors.isEmpty() )
        {
            QMessageBox::warning( &Dialog, QObject::tr( "Settings" ), Errors.join( '\n' ) );

            return false;
        }

        Pending = Store.Values();

        return true;
    };
    const auto fnCommit = [&]
    {
        if ( !fnCapture() )
            return false;

        const auto strSelected = Dialog.SelectedID();
        CEditorSettings Store( Pending );

        if ( !strMapPath.isEmpty() )
            Store.SetValue( Store.MapKey( "gameProfiles", strMapPath ), strSelected );

        if ( !Settings.Commit( Before, Store.Values() ) )
        {
            QMessageBox::warning( &Dialog, QObject::tr( "Settings" ),
                                  QObject::tr( "No changes were applied. Check write access or reopen Claw if another window changed the same settings." ) );

            return false;
        }

        Before = Settings.Values();
        Pending = Before;
        const bool bChangedProfiles = Profiles != Dialog.Profiles();
        Options = Draft;
        Profiles = Dialog.Profiles();
        fnApplied( bChangedProfiles || Dialog.OpenedDefinition(), strSelected );

        return true;
    };
    const auto fnReload = [&]
    {
        CEditorSettings Store( Pending );
        Dialog.ReloadOptions( Draft, Store, fnBackground );
    };

    Dialog.ConnectOptions( fnCommit, [&]
                           {
                               if ( fnCapture() && ImportSettingsDialog( Dialog, Pending ) )
                                   fnReload();
                           },
                           [&]
                           {
                               if ( fnCapture() )
                                   ExportSettingsDialog( Dialog, Settings.Directory(), Pending );
                           },
                           [&]
                           {
                               if ( fnCapture() && RestoreSettingsDialog( Dialog, Pending ) )
                                   fnReload();
                           } );
    Dialog.exec();
    Options.ApplyAppearance();

    if ( fnBackground )
        fnBackground( Options.Views.CameraColor );
}

}
