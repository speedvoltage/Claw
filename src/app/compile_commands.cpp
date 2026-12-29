#include "main_window.h"
#include "platform/diagnostics.h"
#include "compile_staging.h"
#include "compiler_overlay.h"
#include "compile_terminal.h"
#include "io/pointfile.h"

#include "application_identity.h"
#include "build_options.h"
#include "map_window.h"
#include "../render/lighting_preview.h"

#include <QApplication>
#include <QClipboard>
#include <QCryptographicHash>
#include <QSaveFile>
#include <QStandardPaths>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QFontDatabase>
#include <QPushButton>
#include <QScrollBar>
#include <QTemporaryDir>
#include <QSyntaxHighlighter>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>

namespace claw
{

namespace
{

class CCompileLogColors final : public QSyntaxHighlighter
{
public:
    using QSyntaxHighlighter::QSyntaxHighlighter;

    void highlightBlock( const QString &strText ) override
    {
        const bool bFollowsLeak = previousBlockState() == 1;
        setCurrentBlockState( CompileLeakDiagnostic( strText, bFollowsLeak ) ? 1 : 0 );

        switch ( GetCompileLineKind( strText, bFollowsLeak ) )
        {
        case CompileLineKind::Warning:
            setFormat( 0, strText.size(), QColor( "#ffc857" ) );

            break;
        case CompileLineKind::Error:
            setFormat( 0, strText.size(), QColor( "#ff6868" ) );

            break;
        case CompileLineKind::Normal:
            break;
        }
    }
};

bool HasSealedPortals( const QString &strBase, QDateTime Previous )
{
    QFile File( strBase + ".prt" );

    if ( QFileInfo( File ).lastModified() == Previous || !File.open( QIODevice::ReadOnly ) )
        return false;

    int nLeaves{}, nPortals{};

    return ReadPortalHeader( File, nLeaves, nPortals );
}

bool ChecksForLeaks( const BuildProgram_t &Program, const QString &strBSPCompiler )
{
    if ( QFileInfo( Program.strExecutable ) != QFileInfo( strBSPCompiler ) )
        return false;

    static const QStringList SkipFlags{ "nofill", "noflood", "nooutside", "forceprt", "onlyents", "noclip", "nohull2" };

    return std::ranges::none_of( Program.Arguments, []( const QString &strArg )
                                 {
                                     return ( strArg.startsWith( '-' ) || strArg.startsWith( '/' ) ) && SkipFlags.contains( strArg.mid( 1 ), Qt::CaseInsensitive );
                                 } );
}

}

class CBuildOutputDialog final : public QDialog
{
public:
    CBuildOutputDialog( QWidget &Parent, QString strBase, const QString &strDirectory, std::function<QString( const QString & )> fnShowPointfile,
                        std::function<void( bool )> fnClearRoute, std::function<bool()> fnMapOpen, std::function<bool()> fnSameMapRevision,
                        QAction &CancelAction, QAction &CopyAction, QAction &PointfileAction )
        : QDialog( &Parent ), m_fnShowPointfile( std::move( fnShowPointfile ) ), m_strDirectory( strDirectory )
    {
        setWindowTitle( "Compile Output" );
        setObjectName( "CompileOutput" );
        resize( 820, 510 );

        auto pLayout = new QVBoxLayout( this );
        auto pFallback = new QLabel( this );
        pFallback->setObjectName( "CompileFallbackReason" );
        pFallback->setWordWrap( true );
        pFallback->setTextFormat( Qt::PlainText );
        pLayout->addWidget( pFallback );

        m_pStatus = new QLabel( this );
        m_pStatus->setObjectName( "CompileStatus" );
        m_pStatus->setWordWrap( true );
        pLayout->addWidget( m_pStatus );

        m_pLog = new QPlainTextEdit( this );
        m_pLog->setObjectName( "CompileLog" );
        m_pLog->setReadOnly( true );
        m_pLog->setFont( QFontDatabase::systemFont( QFontDatabase::FixedFont ) );
        m_pLog->setStyleSheet( "QPlainTextEdit { background: #101010; color: white; }" );
        new CCompileLogColors( m_pLog->document() );
        m_pLog->setLineWrapMode( QPlainTextEdit::NoWrap );
        pLayout->addWidget( m_pLog );

        auto pButtons = new QDialogButtonBox( QDialogButtonBox::Close, this );
        m_pClose = pButtons->button( QDialogButtonBox::Close );
        m_pClose->setObjectName( "CompileClose" );
        m_pClose->setEnabled( false );

        auto pCancel = pButtons->addButton( "Cancel Build", QDialogButtonBox::ActionRole );
        pCancel->setObjectName( "CompileCancel" );

        auto pCopy = pButtons->addButton( "Copy Log", QDialogButtonBox::ActionRole );
        pCopy->setObjectName( "CompileCopy" );

        auto pLeak = pButtons->addButton( "Load Pointfile", QDialogButtonBox::ActionRole );
        pLeak->setObjectName( "CompileLoadPointfile" );
        pLeak->setEnabled( false );
        m_pFiles = pButtons->addButton( tr( "Open Compiler Files" ), QDialogButtonBox::ActionRole );
        m_pFiles->setObjectName( "CompileFiles" );
        m_pFiles->setEnabled( false );
        m_pFiles->setToolTip( QDir::toNativeSeparators( m_strDirectory ) );
        connect( m_pFiles, &QPushButton::clicked, this, [this]
                 {
                     OpenCompilerFiles( this, m_strDirectory );
                 } );
        pLayout->addWidget( pButtons );

        m_Refresh.setSingleShot( true );
        m_Refresh.setInterval( 25 );

        connect( &m_Refresh, &QTimer::timeout, this, &CBuildOutputDialog::UpdateLog );
        connect( pButtons, &QDialogButtonBox::rejected, this, &CBuildOutputDialog::reject );
        connect( pCancel, &QPushButton::clicked, this, &CBuildOutputDialog::CancelBuild );

        const auto fnCopyLog = [this]
        {
            QString strText;
            quint64 iPosition{};

            for ( ;; )
            {
                const auto strPart = m_Runner.ReadTranscript( iPosition, 65536 );

                if ( strPart.isEmpty() )
                    break;

                strText += strPart;
            }

            strText.replace( "\r\n", "\n" ).replace( u'\r', u'\n' );
            QApplication::clipboard()->setText( strText );
        };

        const auto fnLoadLeak = [this]
        {
            QString strError;

            for ( const auto &strFile : m_Pointfiles )
            {
                strError = m_fnShowPointfile( strFile );

                if ( strError.isEmpty() )
                    break;
            }

            if ( !strError.isEmpty() )
                QMessageBox::warning( parentWidget(), tr( "Load Pointfile" ), strError );
        };

        connect( pCopy, &QPushButton::clicked, this, fnCopyLog );
        connect( pLeak, &QPushButton::clicked, this, fnLoadLeak );
        connect( &CopyAction, &QAction::triggered, this, fnCopyLog );
        connect( &CancelAction, &QAction::triggered, this, &CBuildOutputDialog::CancelBuild );
        connect( &PointfileAction, &QAction::triggered, this, fnLoadLeak );
        CancelAction.setEnabled( true );
        CopyAction.setEnabled( true );
        PointfileAction.setEnabled( false );
        connect( &m_Terminal, &CompileTerminal::unavailable, this, [this, pFallback]( const QString &strReason )
                 {
                     pFallback->setText( tr( "Native compile terminal unavailable. %1" ).arg( strReason ) );
                     QDialog::open();
                     UpdateLog();
                 } );
        connect( &m_Runner, &BuildRunner::stepStarted, this, [this]( qsizetype, const QString &strName )
                 {
                     m_pStatus->setText( strName );
                 } );
        connect( &m_Runner, &BuildRunner::transcriptChanged, this, [this]
                 {
                     DetectLeakDiagnostics( false );

                     if ( isVisible() && !m_Refresh.isActive() )
                         m_Refresh.start();
                 } );
        connect( &m_Runner, &BuildRunner::stepStarted, this, [this, strBase]( qsizetype iStep, const QString & )
                 {
                     if ( m_BSPSteps.contains( iStep ) )
                         m_PreviousPortal = QFileInfo( strBase + ".prt" ).lastModified();
                 } );
        connect( &m_Runner, &BuildRunner::stepSucceeded, this, [this, strBase, fnClearRoute, fnSameMapRevision]( qsizetype iStep )
                 {
                     if ( !m_BSPSteps.contains( iStep ) )
                         return;

                     DetectLeakDiagnostics( false );

                     if ( m_bLeakReported || !BuildPointfiles( strBase ).isEmpty() )
                         return;

                     if ( fnSameMapRevision() && HasSealedPortals( strBase, m_PreviousPortal ) )
                         fnClearRoute( true );
                 } );
        connect( &m_Runner, &BuildRunner::finished, this, [this, pCancel, pLeak, strBase, fnClearRoute, fnMapOpen, fnSameMapRevision, &PointfileAction, &CancelAction]( const BuildResult &ResultValue )
                 {
                     m_Refresh.stop();
                     DetectLeakDiagnostics( true );

                     if ( isVisible() )
                         UpdateLog();

                     m_pStatus->setText( ResultValue.strMessage );
                     setProperty( "BuildStatus", static_cast<int>( ResultValue.Status ) );
                     pCancel->setEnabled( false );
                     CancelAction.setEnabled( false );
                     m_pClose->setEnabled( true );

                     if ( isVisible() )
                         m_pClose->setFocus();

                     if ( ResultValue.Status == BuildStatus::Cancelled )
                         return;

                     const auto Paths = BuildPointfiles( strBase );

                     if ( Paths.isEmpty() && !m_bLeakReported )
                         return;

                     m_bLeakReported = true;

                     if ( !fnMapOpen() )
                         return;

                     if ( !Paths.isEmpty() )
                     {
                         m_pPointfileDirectory = std::make_unique<QTemporaryDir>();

                         for ( const auto &strPath : Paths )
                         {
                             const QFileInfo File( strPath );
                             const auto strCopy = m_pPointfileDirectory->filePath( File.fileName() );

                             if ( m_pPointfileDirectory->isValid() && File.size() <= static_cast<qint64>( MAX_POINTFILE_BYTES ) && QFile::copy( strPath, strCopy ) )
                                 m_Pointfiles.append( strCopy );
                         }
                     }

                     PointfileAction.setEnabled( !m_Pointfiles.isEmpty() );
                     pLeak->setEnabled( !m_Pointfiles.isEmpty() );

                     if ( !fnSameMapRevision() )
                         return;

                     QString strError = tr( "The compiler did not produce a pointfile for this build." );

                     for ( const auto &strPath : Paths )
                     {
                         strError = m_fnShowPointfile( strPath );

                         if ( strError.isEmpty() )
                             break;
                     }

                     if ( !strError.isEmpty() )
                     {
                         fnClearRoute( false );
                         PointfileAction.setEnabled( false );
                         pLeak->setEnabled( false );
                     }

                     const auto strMessage = strError.isEmpty()
                                                 ? tr( "A leak was detected. Follow the pointfile from blue to the red endpoint." )
                                                 : tr( "A leak was detected. The route could not be displayed.\n%1" ).arg( strError );
                     auto pNotice = new QMessageBox( QMessageBox::Warning, tr( "Map leak detected" ), strMessage, QMessageBox::Ok,
                                                     isVisible() ? this : parentWidget() );
                     pNotice->setObjectName( "CompileLeakDetected" );
                     pNotice->setAttribute( Qt::WA_DeleteOnClose );
                     pNotice->open();
                 } );
    }

    bool Running() const
    {
        return m_Runner.Running();
    }

    QString KeepCompilerFiles( const QString &strBase, bool bPortals )
    {
        const QFileInfo Folder( m_strDirectory );

        if ( m_strDirectory.isEmpty() || Folder.isSymLink() || Folder.isJunction() )
            return {};

        const QDir Directory( m_strDirectory );
        const auto strName = QFileInfo( strBase ).fileName();
        QString strFirst;

        // Peter: A new CSG pass invalidates portals from the previous BSP.
        if ( !bPortals )
            QFile::remove( Directory.filePath( strName + ".prt" ) );

        for ( int i = 0; i < ( bPortals ? 1 : 4 ); ++i )
        {
            const auto strSuffix = bPortals ? QStringLiteral( ".prt" ) : ".p" + QString::number( i );
            QFile Source( strBase + strSuffix );
            const auto strPath = Directory.filePath( strName + strSuffix );

            if ( QFileInfo( strPath ).isSymLink() )
                continue;

            if ( !Source.exists() )
            {
                QFile::remove( strPath );

                continue;
            }

            QSaveFile Destination( strPath );
            const auto nSize = Source.size();

            if ( nSize <= 0 || nSize > MAX_OVERLAY_BYTES || !Source.open( QIODevice::ReadOnly ) ||
                 !Directory.mkpath( "." ) || !Destination.open( QIODevice::WriteOnly ) ||
                 Destination.write( Source.read( nSize ) ) != nSize || !Destination.commit() )
            {
                QFile::remove( strPath );
                m_pFiles->setToolTip( tr( "Could not retain %1" ).arg( strPath ) );
                continue;
            }

            m_pFiles->setEnabled( true );

            if ( strFirst.isEmpty() )
                strFirst = strPath;
        }

        return strFirst;
    }

    void CaptureDiagnostics( const BuildPlan_t &Plan, const QString &strTool, std::function<void()> fnCapture )
    {
        for ( qsizetype iStep = 0; iStep < Plan.Steps.size(); ++iStep )
        {
            const auto &Step = Plan.Steps[iStep];
            const auto pProgram = std::get_if<BuildProgram_t>( &Step.OperationValue );

            if ( !Step.bEnabled || !pProgram || strTool.isEmpty() || QFileInfo( pProgram->strExecutable ) != QFileInfo( strTool ) )
                continue;

            if ( pProgram->Arguments.contains( "-onlyents", Qt::CaseInsensitive ) || pProgram->Arguments.contains( "/onlyents", Qt::CaseInsensitive ) )
                continue;

            connect( &m_Runner, &BuildRunner::stepSucceeded, this, [fnCapture, iStep]( qsizetype iFinished )
                     {
                         if ( iFinished == iStep )
                             fnCapture();
                     } );
        }
    }

    void Execute( BuildPlan_t Plan, const QString &strBSPCompiler, std::function<void( bool )> fnFinished )
    {
        for ( qsizetype iLoopIndex = 0; !strBSPCompiler.isEmpty() && iLoopIndex < Plan.Steps.size(); ++iLoopIndex )
        {
            const auto *pProgram = std::get_if<BuildProgram_t>( &Plan.Steps[iLoopIndex].OperationValue );

            if ( pProgram && Plan.Steps[iLoopIndex].bEnabled && ChecksForLeaks( *pProgram, strBSPCompiler ) )
                m_BSPSteps.insert( iLoopIndex );
        }

        m_pStatus->setText( "Starting build" );
        Plan.bRetainFullTranscript = true;
        connect( &m_Runner, &BuildRunner::finished, this, [this, fnFinished = std::move( fnFinished )]( const BuildResult &ResultValue )
                 {
                     fnFinished( !m_bLeakReported && ResultValue.Status == BuildStatus::Succeeded );
                 },
                 Qt::SingleShotConnection );
        m_Terminal.Open( m_Runner );
        m_Runner.Start( std::move( Plan ) );
    }

    void reject() override
    {
        if ( m_Runner.Running() )
            CancelBuild();
        else
            QDialog::reject();
    }

private:
    void DetectLeakDiagnostics( bool bFinished )
    {
        if ( m_bLeakReported )
            return;

        for ( ;; )
        {
            const auto strChunk = m_Runner.ReadTranscript( m_iDiagnosticPosition, 32768 );

            if ( strChunk.isEmpty() )
                break;

            for ( const auto Ch : strChunk )
            {
                if ( Ch == u'\n' || Ch == u'\r' )
                {
                    if ( !m_strDiagnosticTail.isEmpty() && CompileLeakDiagnostic( m_strDiagnosticTail ) )
                    {
                        m_bLeakReported = true;

                        return;
                    }

                    m_strDiagnosticTail.clear();
                }
                else if ( m_strDiagnosticTail.size() < 1024 )
                {
                    m_strDiagnosticTail += Ch;
                }
            }
        }

        m_bLeakReported = bFinished && CompileLeakDiagnostic( m_strDiagnosticTail );
    }

    void CancelBuild()
    {
        if ( m_Runner.Running() )
        {
            m_pStatus->setText( "Cancelling build" );
            m_Runner.Cancel();
        }
    }

    void UpdateLog()
    {
        auto pScroll = m_pLog->verticalScrollBar();
        const auto iPrevious = pScroll->value();
        const bool bAtEnd = iPrevious == pScroll->maximum();
        const auto strSnapshot = m_Runner.Transcript();

        if ( strSnapshot.startsWith( m_strDisplayed ) )
        {
            QTextCursor Cursor( m_pLog->document() );
            Cursor.movePosition( QTextCursor::End );
            Cursor.insertText( strSnapshot.sliced( m_strDisplayed.size() ) );
        }
        else
        {
            m_pLog->setPlainText( strSnapshot );
        }

        m_strDisplayed = strSnapshot;

        if ( bAtEnd )
        {
            QTextCursor End( m_pLog->document() );
            End.movePosition( QTextCursor::End );
            m_pLog->setTextCursor( End );
            m_pLog->ensureCursorVisible();
            pScroll->setValue( pScroll->maximum() );
        }
        else
        {
            pScroll->setValue( iPrevious );
        }
    }

    QStringList m_Pointfiles;
    std::unique_ptr<QTemporaryDir> m_pPointfileDirectory;
    std::function<QString( const QString & )> m_fnShowPointfile;
    QSet<qsizetype> m_BSPSteps;
    QDateTime m_PreviousPortal;
    BuildRunner m_Runner;
    CompileTerminal m_Terminal;
    QString m_strDisplayed;
    QString m_strDiagnosticTail;
    quint64 m_iDiagnosticPosition{};
    bool m_bLeakReported{};
    QTimer m_Refresh;
    QLabel *m_pStatus{};
    QPlainTextEdit *m_pLog{};
    QPushButton *m_pClose{};
    QPushButton *m_pFiles{};
    QString m_strDirectory;
};

namespace
{

QString MapBaseName( const OpenMap_t &Map )
{
    const auto strTitle = Map.strFilePath.isEmpty() ? Map.strTitle : QFileInfo( Map.strFilePath ).completeBaseName();
    QString strName;

    for ( const auto Letter : strTitle )
    {
        if ( strName.size() == 64 )
            break;

        const auto Code = Letter.unicode();
        const bool bValid = ( Code >= 'a' && Code <= 'z' ) || ( Code >= 'A' && Code <= 'Z' ) ||
                            ( Code >= '0' && Code <= '9' ) || Code == '-' || Code == '_';
        strName += bValid ? Letter : QChar( '_' );
    }

    return strName.isEmpty() ? QStringLiteral( "claw_map" ) : strName;
}

bool StageCompileLights( const GameProfile_t &Profile, const QString &strSourcePath, const RADBuildSettings_t &Lights,
                         CompilePlanResult_t &ResultValue, QMap<QString, QByteArray> &StagedRAD )
{
    auto &Plan = *ResultValue.Plan;
    Plan.InputFallbacks = Lights.InputFallbacks;
    auto MapFiles = Profile.LightDefinitionFiles( strSourcePath );

    if ( Profile.UsesValveRAD() && !Plan.InputFallbacks.isEmpty() )
    {
        QTemporaryDir Inputs( QDir( Plan.strWorkingDirectory ).filePath( "texlights-XXXXXX" ) );

        if ( !Inputs.isValid() )
            return false;

        Inputs.setAutoRemove( false );
        const auto Sources = Profile.LightDefinitionSources( strSourcePath );
        MapFiles = Sources.Map;
        const auto strGlobals = Inputs.filePath( "globals.rad" );

        if ( !StageTextureLights( Sources.Global, strGlobals, nullptr, &StagedRAD ) )
            return false;

        const QFileInfo Compiler( Profile.ResourcePath( Profile.strRAD ) );

        for ( qsizetype iLoopIndex = 0; iLoopIndex < Plan.Steps.size(); ++iLoopIndex )
        {
            auto &Step = Plan.Steps[iLoopIndex];
            auto pCommand = std::get_if<BuildProgram_t>( &Step.OperationValue );

            if ( !Step.bEnabled || !pCommand || QFileInfo( pCommand->strExecutable ) != Compiler )
                continue;

            const auto ExplicitFile = std::find_if( Plan.InputFallbacks.rbegin(), Plan.InputFallbacks.rend(),
                                                    [iLoopIndex]( const auto &File )
                                                    {
                                                        return File.iStep == iLoopIndex;
                                                    } );

            if ( ExplicitFile != Plan.InputFallbacks.rend() )
            {
                ExplicitFile->strPrefixFile = strGlobals;
                ExplicitFile->strMergedFile = Inputs.filePath( QString::number( iLoopIndex ) + ".rad" );
            }
            else
            {
                pCommand->Arguments.prepend( strGlobals );
                pCommand->Arguments.prepend( "-lights" );
            }
        }
    }

    return std::ranges::none_of( MapFiles, []( const auto &Path )
                                 {
                                     return QFileInfo( Path ).isFile();
                                 } ) ||
           StageTextureLights( MapFiles, ResultValue.strStagedMapBase + ".rad", nullptr, &StagedRAD );
}

}

QString CMainWindow::CompilerFilesDirectory( const OpenMap_t &Map ) const
{
    const auto strRoot = UsesIniSettings( m_Settings ) ? QFileInfo( m_Settings.fileName() ).absolutePath()
                                                       : QStandardPaths::writableLocation( QStandardPaths::CacheLocation );

    if ( strRoot.isEmpty() )
        return {};

    // Peter: Maps in different projects can have the same file name.
    const auto strPath = Map.strFilePath.isEmpty() ? Map.strTitle : Map.strFilePath;
    const auto Key = QCryptographicHash::hash( strPath.toUtf8(), QCryptographicHash::Sha256 ).toHex().left( 12 );

    return QDir( strRoot ).filePath( "Compiler Files/" + MapBaseName( Map ) + "-" + QString::fromLatin1( Key ) );
}

void CMainWindow::InitializeCompileCommands( QMenu *pMenu )
{
    m_pRunMapAction = MapAction( pMenu, "Run Map...", QKeySequence( Qt::Key_F9 ), [this]( CMapWindow &Window )
                                 {
                                     RunMap( Window );
                                 } );

    m_pRunMapAction->setAutoRepeat( false );
    m_pCancelBuild = pMenu->addAction( tr( "Cancel Build" ) );
    m_pCopyBuildLog = pMenu->addAction( tr( "Copy Compile Log" ) );
    m_pLoadBuildPointfile = pMenu->addAction( tr( "Load Compile Pointfile" ) );

    for ( auto pItem : { m_pCancelBuild, m_pCopyBuildLog, m_pLoadBuildPointfile } )
        pItem->setEnabled( false );
}

void CMainWindow::RunMap( CMapWindow &Window )
{
    DiagnosticEvent( "Compile map" );

    if ( m_pCompileOutput && m_pCompileOutput->Running() )
        return;

    const auto pMap = Window.Map();
    if ( !CanExportGeometry( pMap ) )
        return;

    const auto *pConfigured = m_GameProfiles.Find( pMap->strProfileID );
    const auto fnFail = [&]( const QString &strMessage )
    {
        QMessageBox::warning( this, "Run Map", strMessage );
    };

    if ( !pConfigured )
    {
        fnFail( "Choose a game profile for this map before running a build." );

        return;
    }

    const auto Profile = *pConfigured;
    auto Options = LoadCompileOptions( m_Settings, Profile.strID );
    const auto PreviousRAD = RADBuildSettings( Profile, Options, pMap->strFilePath );
    const bool bRun = EditCompileOptions( *this, Profile, Options );
    SaveCompileOptions( m_Settings, Profile.strID, Options );
    const auto LightingSettings = RADBuildSettings( Profile, Options, pMap->strFilePath );

    if ( LightingSettings != PreviousRAD && !Windows( pMap.get() ).isEmpty() )
        UpdateMapLighting( *pMap, Profile );

    if ( !bRun || Windows( pMap.get() ).isEmpty() )
        return;

    const auto pDirectory = std::make_shared<QTemporaryDir>( QDir::temp().filePath( "claw-build-XXXXXX" ) );

    if ( !pDirectory->isValid() )
    {
        fnFail( pDirectory->errorString() );

        return;
    }

    const QDir Staging( pDirectory->path() );
    const auto pInitialInputs = CaptureLightingBuildInputs( pMap->pTextureLights );
    const auto strName = MapBaseName( *pMap );
    const CompilePaths_t Paths{ Staging.absolutePath(), Staging.filePath( strName + ".map" ), Staging.filePath( strName + ".bsp" ),
                                Profile.CompiledMapPath( pMap->strFilePath, strName + ".bsp" ) };
    const bool bExportedInput = Options.Mode == CompileMode::Expert || Options.Normal.CSG != CompileCSGMode::Skip ||
                                Options.Normal.bBSP || Options.Normal.VIS != CompileVISMode::Skip || Options.Normal.RAD != CompileRADMode::Skip;
    QMap<QString, QByteArray> StagedInputs;
    QString strInputWarning;

    if ( bExportedInput )
    {
        auto Serialized = CompileMapSnapshot( *pMap, CompileVisibleOnly( Options ) );

        if ( const auto *pError = std::get_if<MapFileError_t>( &Serialized ) )
        {
            fnFail( QString::fromStdString( pError->strMessage ) );

            return;
        }

        auto &Snapshot = std::get<MapFile_t>( Serialized );
        strInputWarning = CompilerPrecisionWarning( Snapshot );
        const auto Wads = CompileWADPaths( Snapshot, pMap->TextureCatalog.ArchivePaths(),
                                           CompilerSolidHintWAD( Profile.strCSG.isEmpty() ? QString{} : Profile.ResourcePath( Profile.strCSG ), pMap->TextureCatalog ) );

        if ( const auto strError = StageCompileWads( Snapshot, Staging, Wads, nullptr,
                                                     Options.Mode == CompileMode::Normal ? &StagedInputs : nullptr );
             !strError.isEmpty() )
        {
            fnFail( strError );

            return;
        }

        if ( const auto strError = WriteStagedMap( Paths.strMapPath, Snapshot, Profile.strCSG ); !strError.isEmpty() )
        {
            fnFail( strError );

            return;
        }
    }

    auto Plan = MakeCompilePlan( Profile, Options, Paths );

    if ( !Plan.Plan )
    {
        fnFail( Plan.strError );

        return;
    }

    if ( !StageCompileLights( Profile, pMap->strFilePath, LightingSettings, Plan, StagedInputs ) )
    {
        fnFail( tr( "Could not stage the map's texture light definitions." ) );

        return;
    }

    for ( const auto &Step : Plan.Plan->Steps )
    {
        const auto *pCopy = std::get_if<BuildCopy_t>( &Step.OperationValue );

        if ( Step.bEnabled && pCopy && !Paths.strDestinationBSP.isEmpty() && pCopy->strDestination == Paths.strDestinationBSP &&
             !QDir().mkpath( QFileInfo( Paths.strDestinationBSP ).absolutePath() ) )
        {
            fnFail( "The BSP destination folder could not be created." );

            return;
        }
    }

    const auto Version = pMap->Document.Version();
    const std::weak_ptr<OpenMap_t> pOwner = pMap;
    const auto fnMapOpen = [this, pOwner]
    {
        const auto pMap = pOwner.lock();

        return pMap && !Windows( pMap.get() ).isEmpty();
    };

    const auto fnSameMapRevision = [this, pOwner, Version]
    {
        const auto pMap = pOwner.lock();

        return pMap && ActiveDocument() == &pMap->Document && pMap->Document.Version() == Version;
    };

    const auto fnClearRoute = [this, pOwner]( bool bSealed )
    {
        const auto pMap = pOwner.lock();

        if ( !pMap )
            return;

        if ( pMap->Annotations.pPointfileCopy || ( bSealed && !pMap->Annotations.LeakPoints.empty() ) )
        {
            pMap->Annotations.LeakPoints.clear();
            pMap->Annotations.iLeakPointIndex = 0;
            pMap->Annotations.strPointfilePath.clear();
            pMap->Annotations.pPointfileCopy.reset();
            UpdateAnnotationViews( *pMap );
        }
    };

    delete m_pCompileOutput;
    m_pCompileOutput = new CBuildOutputDialog( *this, Plan.strStagedMapBase, CompilerFilesDirectory( *pMap ), [this, pOwner]( const QString &strPath )
                                               {
                                                   const auto pMap = pOwner.lock();

                                                   if ( !pMap || Windows( pMap.get() ).isEmpty() )
                                                       return tr( "The compiled map has been closed." );

                                                   if ( ActiveDocument() != &pMap->Document )
                                                       return tr( "Activate the compiled map before loading its pointfile." );

                                                   return LoadPointfile( *pMap, strPath, true );
                                               },
                                               fnClearRoute, fnMapOpen, fnSameMapRevision, *m_pCancelBuild, *m_pCopyBuildLog, *m_pLoadBuildPointfile );

    // Peter: BSP may consume the hulls and VIS may consume the portals.
    // Keep each stage's output before the next tool starts, even with overlays off.
    const auto fnKeep = [this, pOwner, pOutput = m_pCompileOutput, strBase = Plan.strStagedMapBase, fnSameMapRevision]( bool bPortals )
    {
        const auto strFile = pOutput->KeepCompilerFiles( strBase, bPortals );
        const auto strOption = bPortals ? "Overlays/LoadPortals" : "Overlays/LoadHulls";

        if ( strFile.isEmpty() )
            return;

        LogMessage( ( bPortals ? tr( "Portals saved in %1" ) : tr( "Hulls saved in %1" ) ).arg( QDir::toNativeSeparators( QFileInfo( strFile ).absolutePath() ) ) );

        if ( !m_Settings.value( strOption, false ).toBool() )
            return;

        if ( const auto pMap = pOwner.lock(); pMap && fnSameMapRevision() )
            LoadCompilerOverlay( *pMap, strFile, false );
    };
    m_pCompileOutput->CaptureDiagnostics( *Plan.Plan, Profile.ResourcePath( Profile.strCSG ), [fnKeep]
                                          {
                                              fnKeep( false );
                                          } );
    m_pCompileOutput->CaptureDiagnostics( *Plan.Plan, Profile.ResourcePath( Profile.strBSP ), [fnKeep]
                                          {
                                              fnKeep( true );
                                          } );

    const auto PreviousBSP = QFileInfo( Paths.strDestinationBSP ).lastModified();
    const auto pLighting = pMap->pTextureLights;
    const bool bFullLighting = Options.Mode == CompileMode::Normal && Options.Normal.CSG == CompileCSGMode::Full &&
                               Options.Normal.bBSP && Options.Normal.VIS != CompileVISMode::Skip && Options.Normal.RAD != CompileRADMode::Skip &&
                               !Options.Normal.bVisibleOnly && !pMap->Annotations.ActiveCordon();
    const auto strBSPCompiler = CompileVisibleOnly( Options ) || pMap->Annotations.ActiveCordon() ? QString{} : Profile.ResourcePath( Profile.strBSP );
    QList<QFileInfo> Compilers;

    for ( const auto &strPath : { Profile.strCSG, Profile.strBSP, Profile.strVIS, Profile.strRAD } )
        if ( !strPath.isEmpty() )
            Compilers.emplaceBack( Profile.ResourcePath( strPath ) );

    for ( auto &Step : Plan.Plan->Steps )
    {
        auto pProgram = std::get_if<BuildProgram_t>( &Step.OperationValue );

        if ( pProgram && Compilers.contains( QFileInfo( pProgram->strExecutable ) ) )
        {
            Step.UseProcessWindow = true;
            pProgram->Window = BuildWindowMode::Hidden;
        }
    }

    Plan.Plan->strInputWarning = strInputWarning;

    if ( !strInputWarning.isEmpty() )
        LogMessage( strInputWarning, QtWarningMsg );

    m_pCompileOutput->Execute( std::move( *Plan.Plan ), strBSPCompiler,
                               [this, pOwner, bFullLighting, Version, pLighting, Paths, pInitialInputs, pDirectory, StagedInputs = std::move( StagedInputs ),
                                PreviousBSP, Profile]( bool bSucceeded ) mutable
                               {
                                   const auto pMap = pOwner.lock();

                                   if ( !pMap || Windows( pMap.get() ).isEmpty() )
                                       return;

                                   if ( bSucceeded && bFullLighting && Version == pMap->Document.Version() && pLighting == pMap->pTextureLights )
                                   {
                                       RecordStagedLighting( Paths.strDestinationBSP, Paths.strStagedBSP, pMap->Document, pLighting, pInitialInputs, pDirectory, std::move( StagedInputs ),
                                                             [pEditor = QPointer<CMainWindow>( this ), pOwner = std::weak_ptr<OpenMap_t>( pMap )]
                                                             {
                                                                 const auto pMap = pOwner.lock();

                                                                 if ( pEditor && pMap )
                                                                     if ( const auto *pActive = pEditor->m_GameProfiles.Find( pMap->strProfileID ) )
                                                                         pEditor->UpdateMapLighting( *pMap, *pActive );
                                                             } );
                                   }
                                   else if ( ( bSucceeded && bFullLighting ) || PreviousBSP != QFileInfo( Paths.strDestinationBSP ).lastModified() )
                                       UpdateMapLighting( *pMap, Profile );
                               } );
}

}
