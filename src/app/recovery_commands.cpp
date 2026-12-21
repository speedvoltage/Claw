#include "main_window.h"

#include "io/map_document.h"
#include "map_window.h"
#include "recovery_store.h"

#include <QDialog>
#include <QCryptographicHash>
#include <QDialogButtonBox>
#include <QDir>
#include <QHeaderView>
#include <QLabel>
#include <QLocale>
#include <QMenu>
#include <QMdiArea>
#include <QMessageBox>
#include <QPushButton>
#include <QStatusBar>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <limits>
#include <set>

namespace claw
{
    namespace
    {
        constexpr int SNAPSHOT_ID_ROLE = Qt::UserRole;
        constexpr int RECOVERABLE_ROLE = Qt::UserRole + 1;
        constexpr int SNAPSHOT_REVISION_ROLE = Qt::UserRole + 2;
        constexpr int DIRECTORY_ROLE = Qt::UserRole + 3;
        constexpr int ARCHIVED_ROLE = Qt::UserRole + 4;

        CRecoveryStore ConfiguredStore( const EditorOptions_t &Options, QString strDirectory = {} )
        {
            if ( strDirectory.isEmpty() )
                strDirectory = Options.strAutosaveDirectory.isEmpty() ? CRecoveryStore().Directory() : Options.strAutosaveDirectory;

            return CRecoveryStore( strDirectory, Options.nAutosaveIterations, qint64( Options.nAutosaveMegabytes ) * 1024 * 1024 );
        }

        std::optional<std::uint64_t> ArchivedRevision( const QTreeWidgetItem &Row )
        {
            if ( Row.data( 0, ARCHIVED_ROLE ).toBool() )
                return Row.data( 0, SNAPSHOT_REVISION_ROLE ).toULongLong();

            return {};
        }

        void Notice( QWidget &Parent, QMessageBox::Icon Icon, const QString &strTitle, const QString &strText )
        {
            QMessageBox Dialog( Icon, strTitle, {}, QMessageBox::Ok, &Parent );
            Dialog.setTextFormat( Qt::PlainText );
            Dialog.setText( strText );
            Dialog.exec();
        }

        QString RecoveredTitle( QString strTitle )
        {
            const auto strSuffix = QStringLiteral( " (Recovered)" );

            if ( !strTitle.endsWith( strSuffix ) )
                strTitle += strSuffix;

            return strTitle;
        }

        void ClearRecoveryIdentity( OpenMap_t &Map )
        {
            Map.RecoveryID = QUuid{};
            Map.strRecoveryDirectory.clear();
            Map.iRecoveryOrdinal = 0;
            Map.LastAutosave.reset();
        }

        QStringList ReleasePreviousAutosaves( OpenMap_t &Map, const EditorOptions_t &Options )
        {
            QStringList Problems;
            std::erase_if( Map.PreviousAutosaves, [&]( const PreviousAutosave_t &Previous )
                           {
                               const auto Store = ConfiguredStore( Options, Previous.strDirectory );
                               const auto strProblem = Previous.bRetain ? Store.Finish( Previous.ID, Previous.iRevision ) : Store.Discard( Previous.ID, Previous.iRevision );

                               if ( !strProblem.isEmpty() )
                                   Problems.push_back( strProblem );

                               return strProblem.isEmpty();
                           } );

            return Problems;
        }
    }

    void CMainWindow::InitializeRecoveryCommands( QMenu *pMenu )
    {
        auto pAutosave = pMenu->addAction( "Autosave Now", this, [this]
                                           {
                                               AutosaveDocuments( true );
                                           } );

        pAutosave->setObjectName( "AutosaveNow" );

        auto pRecover = pMenu->addAction( "Recovery Drafts...", this, [this]
                                          {
                                              OpenRecoveryDrafts( false );
                                          } );

        pRecover->setObjectName( "RecoveryDrafts" );
        connect( &m_AutosaveTimer, &QTimer::timeout, this, [this]
                 {
                     AutosaveDocuments();
                 } );

        ConfigureAutosave();
        QTimer::singleShot( 0, this, [this]
                            {
                                OpenRecoveryDrafts( true );
                            } );
    }

    void CMainWindow::ConfigureAutosave()
    {
        const auto Store = ConfiguredStore( m_Options );

        if ( m_strActiveAutosaveDirectory != Store.Directory() || m_nActiveAutosaveIterations != m_Options.nAutosaveIterations ||
             m_nActiveAutosaveMegabytes != m_Options.nAutosaveMegabytes )
        {
            m_strActiveAutosaveDirectory = Store.Directory();
            m_nActiveAutosaveIterations = m_Options.nAutosaveIterations;
            m_nActiveAutosaveMegabytes = m_Options.nAutosaveMegabytes;

            if ( !Store.Directory().isEmpty() && Store.Directory() != CRecoveryStore().Directory() )
            {
                const auto Key = QCryptographicHash::hash( Store.Directory().toUtf8(), QCryptographicHash::Sha256 ).toHex();
                m_Settings.setValue( "AutosaveLocations/" + QString::fromLatin1( Key ), Store.Directory() );
                m_Settings.sync();
            }

            if ( const auto strProblem = Store.EnforceLimits(); !strProblem.isEmpty() )
                statusBar()->showMessage( strProblem, 8000 );
        }

        if ( !m_Options.bAutosaveEnabled )
        {
            m_AutosaveTimer.stop();

            return;
        }

        constexpr int MINUTE = 60'000;
        const auto nMinutes = std::clamp( m_Options.nAutosaveMinutes, 1, std::numeric_limits<int>::max() / MINUTE );
        const auto iInterval = nMinutes * MINUTE;

        if ( !m_AutosaveTimer.isActive() || m_AutosaveTimer.interval() != iInterval )
            m_AutosaveTimer.start( iInterval );
    }

    void CMainWindow::AutosaveDocuments( bool bManual )
    {
        const auto Store = ConfiguredStore( m_Options );
        std::set<OpenMap_t *> Considered;
        QStringList Problems;
        int iSaved{};

        for ( auto pWindow : Windows() )
        {
            auto &Map = *pWindow->Map();
            const auto Version = Map.Document.Version();

            if ( !Considered.insert( &Map ).second || !Map.Document.IsModified() )
                continue;

            const bool bSameDirectory = Store.Directory() == Map.strRecoveryDirectory;

            if ( bSameDirectory && Map.LastAutosave == Version && Store.Contains( Map.RecoveryID ) )
            {
                Problems.append( ReleasePreviousAutosaves( Map, m_Options ) );

                continue;
            }

            if ( bSameDirectory && Map.iRecoveryOrdinal == std::numeric_limits<std::uint64_t>::max() )
            {
                Problems.push_back( QString( "%1 reached the recovery revision limit." ).arg( Map.strTitle ) );

                continue;
            }

            const auto ID = bSameDirectory && !Map.RecoveryID.isNull() ? Map.RecoveryID : QUuid::createUuid();
            const auto &strSource = Map.strFilePath.isEmpty() ? Map.strRecoverySourcePath : Map.strFilePath;
            RecoveryMetadata_t Metadata{ ID, strSource, Map.strTitle, Map.strProfileID, Map.TextureMounts, bSameDirectory ? Map.iRecoveryOrdinal + 1 : 1 };
            const auto Snapshot = SnapshotMap( Map.Document );
            QString strRetentionProblem;
            auto strProblem = Store.Save( Metadata, Snapshot, &strRetentionProblem );

            if ( !strProblem.isEmpty() && bSameDirectory && !Map.RecoveryID.isNull() )
            {
                const auto Prior = Store.Read( ID );

                if ( const auto *pDraft = std::get_if<RecoveryDraft_t>( &Prior );
                     pDraft && pDraft->Info.Metadata.iRevision >= Metadata.iRevision )
                {
                    Metadata.ID = QUuid::createUuid();
                    Metadata.iRevision = 1;
                    strProblem = Store.Save( Metadata, Snapshot, &strRetentionProblem );
                }
            }

            if ( !strProblem.isEmpty() )
            {
                Problems.push_back( QString( "Could not autosave %1. %2" ).arg( Map.strTitle, strProblem ) );

                continue;
            }

            if ( !bSameDirectory && !Map.RecoveryID.isNull() )
                Map.PreviousAutosaves.push_back( { Map.strRecoveryDirectory, Map.RecoveryID, Map.iRecoveryOrdinal,
                                                   !strSource.isEmpty() } );

            Map.RecoveryID = Metadata.ID;
            Map.strRecoveryDirectory = Store.Directory();
            Map.iRecoveryOrdinal = Metadata.iRevision;
            Map.LastAutosave = Version;
            Problems.append( ReleasePreviousAutosaves( Map, m_Options ) );

            if ( !strRetentionProblem.isEmpty() )
                Problems.push_back( QString( "Autosaved %1. Older iterations could not be trimmed. %2" ).arg( Map.strTitle, strRetentionProblem ) );

            ++iSaved;
        }

        if ( !Problems.isEmpty() )
        {
            if ( bManual )
                Notice( *this, QMessageBox::Warning, "Autosave", Problems.join( u'\n' ) );
            else
                statusBar()->showMessage( Problems.front(), 8000 );
        }
        else if ( bManual )
        {
            statusBar()->showMessage( iSaved == 0   ? QStringLiteral( "No changes need autosaving." )
                                      : iSaved == 1 ? QStringLiteral( "Autosaved one map." )
                                                    : QStringLiteral( "Autosaved %1 maps." ).arg( iSaved ),
                                      5000 );
        }
    }

    void CMainWindow::OpenRecoveryDrafts( bool bStartup )
    {
        QStringList Directories{ ConfiguredStore( m_Options ).Directory(), CRecoveryStore().Directory() };
        m_Settings.beginGroup( "AutosaveLocations" );

        for ( const auto &strKey : m_Settings.childKeys() )
            Directories.append( m_Settings.value( strKey ).toString() );

        m_Settings.endGroup();
        Directories.removeDuplicates();
        RecoveryListing_t Listing;
        QStringList Problems;

        for ( const auto &strDirectory : Directories )
        {
            auto Found = CRecoveryStore( strDirectory ).List();
            Listing.Entries.append( std::move( Found.Entries ) );

            if ( !Found.strProblem.isEmpty() )
                Problems.push_back( Found.strProblem );
        }

        Listing.strProblem = Problems.join( u'\n' );

        if ( bStartup )
            Listing.Entries.removeIf( []( const RecoveryEntry_t &Entry )
                                      {
                                          return Entry.ArchivedRevision.has_value();
                                      } );

        if ( Listing.Entries.isEmpty() )
        {
            if ( !bStartup )
            {
                const auto strMessage = Listing.strProblem.isEmpty() ? QStringLiteral( "There are no recovery drafts." ) : Listing.strProblem;
                Notice( *this, Listing.strProblem.isEmpty() ? QMessageBox::Information : QMessageBox::Warning,
                        "Recovery Drafts", strMessage );
            }

            return;
        }

        QDialog Dialog( this );
        Dialog.setObjectName( "RecoveryDraftDialog" );
        Dialog.setWindowTitle( "Recovery Drafts" );
        Dialog.resize( 720, 340 );
        QVBoxLayout Layout( &Dialog );
        auto pInstructions = new QLabel( "Choose a draft to recover as a new unsaved map.", &Dialog );
        pInstructions->setTextFormat( Qt::PlainText );
        Layout.addWidget( pInstructions );

        if ( !Listing.strProblem.isEmpty() )
        {
            auto pProblem = new QLabel( Listing.strProblem, &Dialog );
            pProblem->setTextFormat( Qt::PlainText );
            pProblem->setWordWrap( true );
            Layout.addWidget( pProblem );
        }

        auto pDrafts = new QTreeWidget( &Dialog );
        pDrafts->setObjectName( "RecoveryDraftList" );
        pDrafts->setRootIsDecorated( false );
        pDrafts->setHeaderLabels( { "Map", "Original File", "Autosaved", "Iteration" } );
        pDrafts->header()->setSectionResizeMode( 0, QHeaderView::ResizeToContents );
        pDrafts->header()->setSectionResizeMode( 1, QHeaderView::Stretch );
        pDrafts->header()->setSectionResizeMode( 2, QHeaderView::ResizeToContents );
        Layout.addWidget( pDrafts );

        for ( const auto &Entry : Listing.Entries )
        {
            auto pRow = new QTreeWidgetItem( pDrafts );
            pRow->setData( 0, SNAPSHOT_ID_ROLE, Entry.ID );
            pRow->setData( 0, DIRECTORY_ROLE, Entry.strDirectory );
            pRow->setData( 0, ARCHIVED_ROLE, Entry.ArchivedRevision.has_value() );

            if ( Entry.ArchivedRevision )
                pRow->setData( 0, SNAPSHOT_REVISION_ROLE, QVariant::fromValue( static_cast<qulonglong>( *Entry.ArchivedRevision ) ) );

            pRow->setData( 0, RECOVERABLE_ROLE, Entry.Info.has_value() );

            if ( Entry.Info )
            {
                const auto &Metadata = Entry.Info->Metadata;
                pRow->setData( 0, SNAPSHOT_REVISION_ROLE, QVariant::fromValue( static_cast<qulonglong>( Metadata.iRevision ) ) );
                pRow->setText( 0, Metadata.strTitle );
                pRow->setText( 1, Metadata.strSourcePath.isEmpty() ? "Untitled map" : QDir::toNativeSeparators( Metadata.strSourcePath ) );
                pRow->setToolTip( 1, pRow->text( 1 ) );
                pRow->setText( 2, QLocale().toString( Entry.Info->SavedAt.toLocalTime(), QLocale::ShortFormat ) );
                const auto strRevision = QString::number( static_cast<qulonglong>( Metadata.iRevision ) );
                pRow->setText( 3, Entry.ArchivedRevision ? strRevision : strRevision + " (latest)" );
            }
            else
            {
                pRow->setText( 0, "Unreadable recovery draft" );
                pRow->setText( 1, Entry.strProblem );
                pRow->setToolTip( 1, Entry.strProblem );
            }
        }

        auto pButtons = new QDialogButtonBox( QDialogButtonBox::Close, &Dialog );
        auto pRecover = pButtons->addButton( "Recover", QDialogButtonBox::ActionRole );
        pRecover->setObjectName( "RecoverSelectedDraft" );

        auto pDiscard = pButtons->addButton( "Discard...", QDialogButtonBox::DestructiveRole );
        pDiscard->setObjectName( "DiscardSelectedDraft" );
        pButtons->button( QDialogButtonBox::Close )->setDefault( true );
        Layout.addWidget( pButtons );
        connect( pButtons, &QDialogButtonBox::rejected, &Dialog, &QDialog::reject );

        const auto fnUpdateButtons = [=]
        {
            const auto *pRow = pDrafts->currentItem();
            pRecover->setEnabled( pRow && pRow->data( 0, RECOVERABLE_ROLE ).toBool() );
            pDiscard->setEnabled( pRow != nullptr );
        };

        connect( pDrafts, &QTreeWidget::currentItemChanged, &Dialog, fnUpdateButtons );
        pDrafts->setCurrentItem( pDrafts->topLevelItem( 0 ) );
        fnUpdateButtons();

        const auto fnRecoverSelected = [&]
        {
            const auto *pRow = pDrafts->currentItem();

            if ( !pRow || !pRow->data( 0, RECOVERABLE_ROLE ).toBool() )
                return;

            const auto ID = pRow->data( 0, SNAPSHOT_ID_ROLE ).toUuid();
            const CRecoveryStore Store( pRow->data( 0, DIRECTORY_ROLE ).toString() );
            const auto Archived = ArchivedRevision( *pRow );

            for ( auto pWindow : Windows() )
            {
                if ( !Archived && pWindow->Map()->RecoveryID == ID && pWindow->Map()->strRecoveryDirectory == Store.Directory() )
                {
                    if ( pWindow->isMinimized() )
                        pWindow->showNormal();

                    m_pArea->setActiveSubWindow( pWindow );
                    Dialog.accept();

                    return;
                }
            }

            auto Loaded = Store.Read( ID, Archived );

            if ( const auto *pProblem = std::get_if<QString>( &Loaded ) )
            {
                Notice( Dialog, QMessageBox::Warning, "Cannot recover map", *pProblem );

                return;
            }

            auto Draft = std::get<RecoveryDraft_t>( std::move( Loaded ) );
            auto pMap = std::make_shared<OpenMap_t>();

            if ( !ImportMap( std::move( Draft.Map ), pMap->Document ) )
            {
                Notice( Dialog, QMessageBox::Warning, "Cannot recover map", "The draft could not be added as an editable map." );

                return;
            }

            pMap->Document.ForgetSavedState();

            if ( !Archived )
            {
                pMap->RecoveryID = ID;
                pMap->strRecoveryDirectory = Store.Directory();
                pMap->iRecoveryOrdinal = Draft.Info.Metadata.iRevision;
            }

            pMap->strRecoverySourcePath = std::move( Draft.Info.Metadata.strSourcePath );
            pMap->strTitle = RecoveredTitle( std::move( Draft.Info.Metadata.strTitle ) );
            pMap->TextureMounts = std::move( Draft.Info.Metadata.TextureMounts );

            const auto WADProblems = pMap->TextureMounts || !pMap->strRecoverySourcePath.isEmpty()
                                         ? LoadReferencedWads( *pMap, pMap->strRecoverySourcePath )
                                         : QStringList{};

            auto Visibility = MapBrushVisibility( pMap->Document );
            pMap->FilterMembers = std::move( Visibility.Members );
            pMap->Hidden = std::move( Visibility.Hidden );
            pMap->HiddenPoints = HiddenPointEntities( pMap->Document );
            pMap->pFilterColors = std::make_shared<const std::map<ObjectID_t, Vec3>>( std::move( Visibility.Colors ) );

            if ( const auto *pProfile = m_GameProfiles.Find( Draft.Info.Metadata.strProfileID ) )
                ActivateMapProfile( *pMap, *pProfile );
            else
                InitializeMapProfile( *pMap );

            pMap->LastAutosave = pMap->Document.Version();

            if ( !ShowMap( pMap ) )
                return;

            ShowActiveMapCamera( *pMap );
            CenterOpenedMap( *pMap );

            if ( !WADProblems.isEmpty() )
                statusBar()->showMessage( WADProblems.front(), 8000 );

            Dialog.accept();
        };

        connect( pRecover, &QPushButton::clicked, &Dialog, fnRecoverSelected );
        connect( pDrafts, &QTreeWidget::itemDoubleClicked, &Dialog, fnRecoverSelected );
        connect( pDiscard, &QPushButton::clicked, &Dialog, [&]
                 {
                     auto pRow = pDrafts->currentItem();

                     if ( !pRow )
                         return;

                     const auto ID = pRow->data( 0, SNAPSHOT_ID_ROLE ).toUuid();
                     const auto Revision = pRow->data( 0, SNAPSHOT_REVISION_ROLE );
                     const CRecoveryStore Store( pRow->data( 0, DIRECTORY_ROLE ).toString() );
                     const auto Archived = ArchivedRevision( *pRow );
                     std::optional<std::uint64_t> Expected;

                     if ( Revision.isValid() && pRow->data( 0, RECOVERABLE_ROLE ).toBool() )
                         Expected = static_cast<std::uint64_t>( Revision.toULongLong() );

                     const auto Damage = Store.DamagedFingerprint( ID, Expected, Archived );
                     QMessageBox Confirm( QMessageBox::Question, "Discard recovery draft", {},
                                          QMessageBox::Discard | QMessageBox::Cancel, &Dialog );
                     Confirm.setTextFormat( Qt::PlainText );

                     if ( !Damage.isEmpty() )
                         Confirm.setText( QString( "Discard the damaged autosave for %1?" ).arg( pRow->text( 0 ) ) );
                     else if ( Archived )
                         Confirm.setText( QString( "Discard iteration %1 of %2?" ).arg( pRow->text( 3 ), pRow->text( 0 ) ) );
                     else
                         Confirm.setText( QString( "Discard the recovery draft and its iterations for %1?" ).arg( pRow->text( 0 ) ) );

                     Confirm.setDefaultButton( QMessageBox::Cancel );

                     if ( Confirm.exec() != QMessageBox::Discard )
                         return;

                     const auto strProblem = Store.Discard( ID, Expected, Archived, Damage );

                     if ( !strProblem.isEmpty() )
                     {
                         Notice( Dialog, QMessageBox::Warning, "Cannot discard recovery draft", strProblem );

                         return;
                     }

                     for ( auto pWindow : Windows() )
                     {
                         if ( !Archived && pWindow->Map()->RecoveryID == ID && pWindow->Map()->strRecoveryDirectory == Store.Directory() )
                             ClearRecoveryIdentity( *pWindow->Map() );
                     }

                     for ( int iLoopIndex = pDrafts->topLevelItemCount() - 1; iLoopIndex >= 0; --iLoopIndex )
                     {
                         auto pItem = pDrafts->topLevelItem( iLoopIndex );

                         if ( pItem == pRow || ( !Archived && Expected && Damage.isEmpty() && pItem->data( 0, SNAPSHOT_ID_ROLE ).toUuid() == ID &&
                                                 pItem->data( 0, DIRECTORY_ROLE ).toString() == Store.Directory() ) )
                             delete pDrafts->takeTopLevelItem( iLoopIndex );
                     }

                     if ( pDrafts->topLevelItemCount() == 0 )
                         Dialog.reject();
                     else
                         fnUpdateButtons();
                 } );

        Dialog.exec();
    }

    void CMainWindow::FinishRecovery( OpenMap_t &Map, bool bRetainHistory )
    {
        auto Problems = ReleasePreviousAutosaves( Map, m_Options );

        if ( !Map.RecoveryID.isNull() )
        {
            const auto Store = ConfiguredStore( m_Options, Map.strRecoveryDirectory );
            const auto strProblem = bRetainHistory ? Store.Finish( Map.RecoveryID, Map.iRecoveryOrdinal ) : Store.Discard( Map.RecoveryID, Map.iRecoveryOrdinal );

            if ( strProblem.isEmpty() )
                ClearRecoveryIdentity( Map );
            else
                Problems.push_back( strProblem );
        }

        if ( !Problems.isEmpty() )
            statusBar()->showMessage( Problems.front(), 8000 );
    }
}
