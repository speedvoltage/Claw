#include "visgroup_dialog.h"
#include "object_properties.h"

#include "editor_options.h"
#include "entity_colors.h"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QSignalBlocker>
#include <QVBoxLayout>

#include <algorithm>
#include <map>
#include <set>
#include <utility>

namespace pble
{
    namespace
    {
        const std::vector<MapVISGroup_t> &Groups( const CDocument &Document )
        {
            static const std::vector<MapVISGroup_t> Empty;
            const auto &Map = Document.Metadata();

            return Map.RMF ? Map.RMF->VISGroupsValue : Empty;
        }

        const MapVISGroup_t *FindGroup( const CDocument &Document, std::int32_t iID )
        {
            const auto &All = Groups( Document );
            auto Found = std::ranges::find( All, iID, &MapVISGroup_t::iID );

            return Found == All.end() ? nullptr : &*Found;
        }

        QString GroupName( const MapVISGroup_t &Group )
        {
            const auto strName = QString::fromStdString( Group.strName );

            return strName.isEmpty() ? QDialog::tr( "Unnamed group" ) : strName;
        }

        QColor GroupColor( const MapVISGroup_t &Group )
        {
            const auto [iRed, iGreen, iBlue, iAlpha] = Group.Color;

            return QColor( iRed, iGreen, iBlue, iAlpha );
        }

        std::array<std::uint8_t, 4> ColorFields( const QColor &Color )
        {
            return { std::uint8_t( Color.red() ), std::uint8_t( Color.green() ),
                     std::uint8_t( Color.blue() ), std::uint8_t( Color.alpha() ) };
        }

        std::map<std::int32_t, int> GroupCounts( const CDocument &Document )
        {
            std::map<std::int32_t, int> Counts;

            for ( const auto &Group : Groups( Document ) )
                ++Counts[Group.iID];

            return Counts;
        }

        QLabel *ErrorLabel( const char *pszName )
        {
            auto *pLabel = new QLabel;
            pLabel->setObjectName( pszName );
            pLabel->setTextFormat( Qt::PlainText );
            pLabel->setWordWrap( true );
            pLabel->hide();

            return pLabel;
        }

        class CVISGroupManager final : public QDialog
        {
        public:
            CVISGroupManager( QWidget &Parent, CDocument &Document, VISGroupEditHandler fnCommitted )
                : QDialog( &Parent ), m_Document( Document ), m_fnCommitted( std::move( fnCommitted ) ), m_Version( Document.Version() )
            {
                setObjectName( "VisGroupManager" );
                setWindowTitle( tr( "Visibility Groups" ) );
                resize( 590, 450 );

                auto *pLayout = new QVBoxLayout( this );
                m_pList = new QListWidget;
                m_pList->setObjectName( "VisGroupList" );
                m_pList->setAccessibleName( tr( "Visibility groups" ) );
                m_pList->setSelectionMode( QAbstractItemView::ExtendedSelection );
                pLayout->addWidget( m_pList, 1 );

                auto *pNameRow = new QHBoxLayout;
                auto *pLabel = new QLabel( tr( "Name" ) );
                m_pName = new QLineEdit;
                m_pName->setObjectName( "VisGroupName" );
                pLabel->setBuddy( m_pName );
                pNameRow->addWidget( pLabel );
                pNameRow->addWidget( m_pName, 1 );
                m_pRename = Button( tr( "Rename" ), "VisGroupRename" );
                pNameRow->addWidget( m_pRename );
                pLayout->addLayout( pNameRow );

                auto *pCommands = new QHBoxLayout;
                m_pColor = Button( tr( "Change color…" ), "VisGroupRecolor" );
                pCommands->addWidget( m_pColor );
                m_pMerge = Button( tr( "Merge…" ), "VisGroupMerge" );
                pCommands->addWidget( m_pMerge );
                m_pRemove = Button( tr( "Remove group" ), "VisGroupRemove" );
                pCommands->addWidget( m_pRemove );
                m_pPurge = Button( tr( "Purge unused" ), "VisGroupPurge" );
                pCommands->addWidget( m_pPurge );
                pCommands->addStretch();
                pLayout->addLayout( pCommands );
                m_pError = ErrorLabel( "VisGroupError" );
                pLayout->addWidget( m_pError );

                auto *pActions = new QDialogButtonBox( QDialogButtonBox::Close );
                m_pApply = pActions->addButton( tr( "Apply visibility" ), QDialogButtonBox::ApplyRole );
                m_pApply->setObjectName( "VisGroupApplyVisibility" );
                m_pApply->setAutoDefault( false );
                pLayout->addWidget( pActions );

                connect( m_pList, &QListWidget::itemSelectionChanged, this, [this]
                         {
                             UpdateDetails();
                         } );
                connect( m_pList, &QListWidget::itemChanged, this, [this]( QListWidgetItem *pItem )
                         {
                             StageVisibility( pItem );
                         } );
                connect( m_pName, &QLineEdit::textChanged, this, [this]( const QString &strName )
                         {
                             StageName( strName );
                         } );
                connect( m_pRename, &QPushButton::clicked, this, [this]
                         {
                             RenameGroup();
                         } );
                connect( m_pColor, &QPushButton::clicked, this, [this]
                         {
                             RecolorGroup();
                         } );
                connect( m_pMerge, &QPushButton::clicked, this, [this]
                         {
                             MergeSelected();
                         } );
                connect( m_pRemove, &QPushButton::clicked, this, [this]
                         {
                             RemoveSelected();
                         } );
                connect( m_pPurge, &QPushButton::clicked, this, [this]
                         {
                             PurgeEmpty();
                         } );
                connect( m_pApply, &QPushButton::clicked, this, [this]
                         {
                             ApplyVisibility();
                         } );
                connect( pActions, &QDialogButtonBox::rejected, this, &QDialog::reject );
                Rebuild( {}, 0 );
            }

        private:
            static QPushButton *Button( const QString &strText, const char *pszName )
            {
                auto *pControl = new QPushButton( strText );
                pControl->setObjectName( pszName );
                pControl->setAutoDefault( false );

                return pControl;
            }

            static std::int32_t ItemID( const QListWidgetItem &Item )
            {
                return Item.data( Qt::UserRole ).toInt();
            }

            std::vector<std::int32_t> GetSelection() const
            {
                std::vector<std::int32_t> IDs;

                for ( const auto *pItem : m_pList->selectedItems() )
                    IDs.push_back( ItemID( *pItem ) );

                return IDs;
            }

            const MapVISGroup_t *SelectedGroup() const
            {
                const auto Selected = m_pList->selectedItems();

                return Selected.size() == 1 ? FindGroup( m_Document, ItemID( *Selected.front() ) ) : nullptr;
            }

            void Rebuild( const std::vector<std::int32_t> &Selected, int iCurrentRow, std::int32_t iCurrentID = 0 )
            {
                const QSignalBlocker Quiet( m_pList );
                const auto Counts = GroupCounts( m_Document );
                std::erase_if( m_Visibility, [&]( const auto &Edit )
                               {
                                   const auto Group = Counts.find( Edit.first );

                                   return Group == Counts.end() || Group->second != 1;
                               } );

                std::erase_if( m_Names, [&]( const auto &Edit )
                               {
                                   const auto Group = Counts.find( Edit.first );

                                   return Group == Counts.end() || Group->second != 1;
                               } );

                m_pList->clear();
                QListWidgetItem *pFirstEditable = nullptr;
                QListWidgetItem *pFirstSelected = nullptr;
                QListWidgetItem *pRestoredCurrent = nullptr;

                for ( const auto &Group : Groups( m_Document ) )
                {
                    auto *pItem = new QListWidgetItem( GroupName( Group ), m_pList );
                    pItem->setData( Qt::UserRole, Group.iID );
                    pItem->setData( Qt::DecorationRole, GroupColor( Group ) );
                    const bool bEditable = Group.iID != 0 && Counts.at( Group.iID ) == 1;

                    if ( !bEditable )
                    {
                        pItem->setFlags( Qt::NoItemFlags );
                        pItem->setToolTip( tr( "This stored group has a missing or ambiguous ID." ) );

                        continue;
                    }

                    if ( !pFirstEditable )
                        pFirstEditable = pItem;

                    const auto Staged = m_Visibility.find( Group.iID );
                    const bool bVisible = Staged == m_Visibility.end() ? Group.bVisible : Staged->second;
                    pItem->setCheckState( bVisible ? Qt::Checked : Qt::Unchecked );

                    if ( std::ranges::find( Selected, Group.iID ) != Selected.end() )
                    {
                        pItem->setSelected( true );

                        if ( !pFirstSelected )
                            pFirstSelected = pItem;

                        if ( Group.iID == iCurrentID )
                            pRestoredCurrent = pItem;
                    }
                }

                if ( pFirstSelected )
                {
                    m_pList->setCurrentItem( pRestoredCurrent ? pRestoredCurrent : pFirstSelected, QItemSelectionModel::NoUpdate );
                }
                else if ( pFirstEditable )
                {
                    auto *pReplacement = m_pList->item( std::clamp( iCurrentRow, 0, m_pList->count() - 1 ) );

                    if ( !pReplacement->flags().testFlag( Qt::ItemIsSelectable ) )
                        pReplacement = pFirstEditable;

                    m_pList->setCurrentItem( pReplacement, QItemSelectionModel::ClearAndSelect );
                }

                UpdateDetails();
            }

            void UpdateDetails()
            {
                const auto *pGroup = SelectedGroup();
                const QSignalBlocker Quiet( m_pName );
                m_pName->setEnabled( pGroup != nullptr );
                m_pRename->setEnabled( false );
                m_pColor->setEnabled( pGroup != nullptr );
                m_pRemove->setEnabled( pGroup != nullptr );
                m_pMerge->setEnabled( m_pList->selectedItems().size() > 1 );
                m_pPurge->setEnabled( !Groups( m_Document ).empty() );
                m_pApply->setEnabled( !m_Visibility.empty() );

                if ( !pGroup )
                {
                    m_pName->clear();
                    m_pColor->setText( tr( "Change color…" ) );

                    return;
                }

                const auto Name = m_Names.find( pGroup->iID );
                m_pName->setText( Name == m_Names.end() ? QString::fromStdString( pGroup->strName ) : Name->second );
                m_pRename->setEnabled( Name != m_Names.end() );
                m_pColor->setText( tr( "Change color… %1" ).arg( GroupColor( *pGroup ).name( QColor::HexRgb ) ) );
            }

            void StageVisibility( const QListWidgetItem *pItem )
            {
                const auto iID = ItemID( *pItem );

                if ( !pItem->flags().testFlag( Qt::ItemIsSelectable ) )
                    return;

                if ( const auto *pGroup = FindGroup( m_Document, iID ) )
                {
                    const bool bVisible = pItem->checkState() == Qt::Checked;

                    if ( bVisible == pGroup->bVisible )
                        m_Visibility.erase( iID );
                    else
                        m_Visibility[iID] = bVisible;
                }

                m_pApply->setEnabled( !m_Visibility.empty() );
            }

            void StageName( const QString &strName )
            {
                if ( const auto *pGroup = SelectedGroup() )
                {
                    if ( strName == QString::fromStdString( pGroup->strName ) )
                        m_Names.erase( pGroup->iID );
                    else
                        m_Names[pGroup->iID] = strName;

                    m_pRename->setEnabled( m_Names.contains( pGroup->iID ) );
                }
            }

            bool Current()
            {
                if ( m_Version == m_Document.Version() )
                    return true;

                m_Version = m_Document.Version();
                m_Visibility.clear();
                m_Names.clear();
                Rebuild( {}, 0 );
                Fail( tr( "The map changed. Visibility groups were refreshed and pending edits were discarded." ) );

                return false;
            }

            void Fail( const QString &strMessage )
            {
                m_pError->setText( strMessage );
                m_pError->show();
            }

            void RefreshAfter( const EditResult &ResultValue )
            {
                const auto Selected = GetSelection();
                const int iRow = m_pList->currentRow();
                const auto *pCurrentItem = m_pList->currentItem();
                const auto iID = pCurrentItem ? ItemID( *pCurrentItem ) : 0;
                m_Version = ResultValue.Version;

                if ( m_fnCommitted )
                    m_fnCommitted( ResultValue );

                if ( Current() )
                {
                    Rebuild( Selected, iRow, iID );
                    m_pError->hide();
                }
            }

            void RenameGroup()
            {
                if ( !Current() )
                    return;

                const auto *pGroup = SelectedGroup();

                if ( !pGroup )
                    return;

                const auto strName = m_pName->text().trimmed();
                const auto BytesValue = strName.toUtf8();

                if ( strName.isEmpty() || BytesValue.size() > 127 || BytesValue.contains( '\0' ) )
                {
                    Fail( tr( "Enter a name between 1 and 127 UTF-8 bytes." ) );

                    return;
                }

                const auto iID = pGroup->iID;

                if ( strName == QString::fromStdString( pGroup->strName ) )
                {
                    m_Names.erase( iID );
                    UpdateDetails();
                    m_pError->hide();
                }
                else if ( const auto Edit = RenameVISGroup( m_Document, m_Version, iID, BytesValue.toStdString() ) )
                {
                    m_Names.erase( iID );
                    RefreshAfter( *Edit );
                }
                else
                {
                    Fail( tr( "Choose a name that another visibility group does not use." ) );
                }
            }

            void RecolorGroup()
            {
                if ( !Current() )
                    return;

                const auto *pGroup = SelectedGroup();

                if ( !pGroup )
                    return;

                const auto iID = pGroup->iID;
                const auto Before = pGroup->Color;
                const auto Picked = ChooseMapColor( *this, GroupColor( *pGroup ), m_Document.Metadata().RMF->ColorPalette, true );

                if ( !Picked || !Current() )
                    return;

                const auto After = ColorFields( Picked->Color );

                if ( After == Before && Picked->PaletteValue == m_Document.Metadata().RMF->ColorPalette )
                    return;

                auto Metadata = m_Document.Metadata();
                auto Entry = std::ranges::find( Metadata.RMF->VISGroupsValue, iID, &MapVISGroup_t::iID );

                if ( Entry == Metadata.RMF->VISGroupsValue.end() )
                    return;

                Entry->Color = After;
                Metadata.RMF->ColorPalette = Picked->PaletteValue;

                auto Transaction = m_Document.BeginEdit();
                Transaction.SetMetadata( std::move( Metadata ) );

                if ( const auto Edit = m_Document.Commit( Transaction ) )
                    RefreshAfter( *Edit );
                else
                    Fail( tr( "The visibility group color could not be changed." ) );
            }

            void MergeSelected()
            {
                if ( !Current() )
                    return;

                auto Selected = GetSelection();

                if ( Selected.size() < 2 )
                    return;

                QStringList Names;

                for ( const auto iID : Selected )
                {
                    const auto *pGroup = FindGroup( m_Document, iID );

                    if ( !pGroup )
                        return;

                    Names.append( tr( "%1 · ID %2" ).arg( GroupName( *pGroup ) ).arg( iID ) );
                }

                QInputDialog Picker( this );
                Picker.setObjectName( "VisGroupMergeDialog" );
                Picker.setWindowTitle( tr( "Merge visibility groups" ) );
                Picker.setLabelText( tr( "Keep this group and move the other selected groups into it" ) );
                Picker.setComboBoxItems( Names );
                Picker.setComboBoxEditable( false );
                Picker.setTextValue( Names.front() );

                if ( Picker.exec() != QDialog::Accepted || !Current() )
                    return;

                const auto iChoice = Names.indexOf( Picker.textValue() );

                if ( iChoice < 0 )
                    return;

                const auto iDestination = Selected[iChoice];
                Selected.erase( Selected.begin() + iChoice );

                if ( const auto Edit = MergeVISGroups( m_Document, m_Version, Selected, iDestination ) )
                    RefreshAfter( *Edit );
                else
                    Fail( tr( "The selected visibility groups could not be merged." ) );
            }

            void RemoveSelected()
            {
                if ( !Current() )
                    return;

                if ( const auto *pGroup = SelectedGroup() )
                {
                    if ( const auto Edit = RemoveVISGroup( m_Document, m_Version, pGroup->iID ) )
                        RefreshAfter( *Edit );
                    else
                        Fail( tr( "The selected visibility group could not be removed." ) );
                }
            }

            void PurgeEmpty()
            {
                if ( !Current() )
                    return;

                if ( const auto Edit = PurgeEmptyVISGroups( m_Document, m_Version ) )
                    RefreshAfter( *Edit );
                else
                    Fail( tr( "There are no unused visibility groups." ) );
            }

            void ApplyVisibility()
            {
                if ( !Current() || m_Visibility.empty() )
                    return;

                std::vector<VISGroupVisibility_t> Values;
                Values.reserve( m_Visibility.size() );

                for ( const auto &[iID, bVisible] : m_Visibility )
                    Values.push_back( { iID, bVisible } );

                if ( const auto Edit = ApplyVISGroupVisibility( m_Document, m_Version, Values ) )
                {
                    m_Visibility.clear();
                    RefreshAfter( *Edit );
                }
                else
                {
                    Fail( tr( "The pending visibility changes could not be applied." ) );
                }
            }

            CDocument &m_Document;
            VISGroupEditHandler m_fnCommitted;
            DocumentVersion_t m_Version;
            std::map<std::int32_t, bool> m_Visibility;
            std::map<std::int32_t, QString> m_Names;
            QListWidget *m_pList{};
            QLineEdit *m_pName{};
            QPushButton *m_pRename{};
            QPushButton *m_pColor{};
            QPushButton *m_pMerge{};
            QPushButton *m_pRemove{};
            QPushButton *m_pPurge{};
            QPushButton *m_pApply{};
            QLabel *m_pError{};
        };
    }

    CVISGroupAssignmentPage::CVISGroupAssignmentPage( const CDocument &Document, std::span<const MapMemberID> Members,
                                                      QWidget *pParent, std::function<void( bool )> fnEnableConfirm )
        : QWidget( pParent ), m_Document( Document ), m_Members( Members.begin(), Members.end() )
    {
        auto *pLayout = new QVBoxLayout( this );
        auto *pForm = new QFormLayout;
        m_pChoice = new QComboBox;
        m_pChoice->setObjectName( "VisGroupAssignmentChoice" );
        m_pChoice->setSizeAdjustPolicy( QComboBox::AdjustToMinimumContentsLengthWithIcon );
        m_pChoice->setMinimumContentsLength( 18 );
        m_pChoice->setPlaceholderText( tr( "New group" ) );
        m_pChoice->setAccessibleName( tr( "VisGroup" ) );

        auto *pCreate = new QPushButton( tr( "New VisGroup..." ) );
        pCreate->setObjectName( "NewVisGroup" );
        pCreate->setAutoDefault( false );

        auto *pGroupRow = new QHBoxLayout;
        pGroupRow->addWidget( m_pChoice, 1 );
        pGroupRow->addWidget( pCreate );
        pForm->addRow( tr( "VisGroup" ), pGroupRow );

        m_pNewName = new QLineEdit;
        m_pNewName->setObjectName( "NewVisGroupName" );
        pForm->addRow( tr( "Name" ), m_pNewName );
        pLayout->addLayout( pForm );

        m_pInherited = new QListWidget;
        m_pInherited->setObjectName( "VisGroupInherited" );
        m_pInherited->setAccessibleName( tr( "Inherited groups" ) );
        m_pInherited->setSelectionMode( QAbstractItemView::NoSelection );

        pLayout->addWidget( new QLabel( Members.size() == 1 ? tr( "Inherited groups" ) : tr( "Inherited across the selection" ) ) );
        pLayout->addWidget( m_pInherited, 1 );
        m_pError = ErrorLabel( "VisGroupAssignmentError" );
        pLayout->addWidget( m_pError );
        RefreshFromDocument( true );
        const auto fnUpdateChoice = [this, pForm, fnEnableConfirm]
        {
            const bool bCreating = m_pChoice->currentIndex() < 0;
            pForm->setRowVisible( m_pNewName, bCreating );

            if ( fnEnableConfirm )
                fnEnableConfirm( m_bValid && ( !bCreating || !m_pNewName->text().trimmed().isEmpty() ) );
        };

        connect( pCreate, &QPushButton::clicked, this, [this]
                 {
                     m_pChoice->setCurrentIndex( -1 );
                     m_pNewName->setFocus();
                     m_pNewName->selectAll();
                 } );
        connect( m_pChoice, &QComboBox::currentIndexChanged, this, [this, fnUpdateChoice]( int iIndex )
                 {
                     if ( iIndex == m_iInitial && m_pError->isVisible() )
                         RefreshFromDocument( true );

                     fnUpdateChoice();
                 } );
        connect( m_pNewName, &QLineEdit::textChanged, this, fnUpdateChoice );
        fnUpdateChoice();
    }

    void CVISGroupAssignmentPage::RefreshFromDocument( bool bDiscardDraft )
    {
        if ( !bDiscardDraft && m_pChoice->currentIndex() != m_iInitial )
            return;

        const auto Memberships = VISGroupMemberships( m_Document, m_Members );
        m_bValid = Memberships.has_value();

        if ( !m_bValid )
        {
            ShowError( tr( "The selected objects are no longer available." ) );

            return;
        }

        const QSignalBlocker Quiet( m_pChoice );
        m_pChoice->clear();
        m_pChoice->addItem( tr( "(no group)" ), 0 );
        const auto Counts = GroupCounts( m_Document );

        for ( const auto &Group : Groups( m_Document ) )
            if ( Group.iID != 0 && Counts.at( Group.iID ) == 1 )
            {
                m_pChoice->addItem( GroupName( Group ), Group.iID );
                m_pChoice->setItemData( m_pChoice->count() - 1, GroupColor( Group ), Qt::DecorationRole );
            }

        m_Assignments.clear();
        std::set<std::int32_t> Direct;
        std::set<std::int32_t> Ancestors;

        for ( const auto &Member : *Memberships )
        {
            m_Assignments.push_back( Member.iOwn );
            Direct.insert( Member.iOwn );
            Ancestors.insert( Member.Inherited.begin(), Member.Inherited.end() );
        }

        m_iInitial = Direct.size() == 1 ? m_pChoice->findData( *Direct.begin() ) : -1;

        if ( m_iInitial < 0 )
        {
            m_iInitial = m_pChoice->count();
            m_pChoice->addItem( Direct.size() > 1 ? tr( "Mixed assignments" ) : tr( "Current group unavailable" ) );
        }

        m_pChoice->setCurrentIndex( m_iInitial );
        m_pNewName->clear();
        m_pInherited->clear();

        if ( Ancestors.empty() )
            m_pInherited->addItem( tr( "None" ) );

        for ( auto iID : Ancestors )
        {
            if ( const auto *pGroup = FindGroup( m_Document, iID ) )
            {
                auto *pItem = new QListWidgetItem( GroupName( *pGroup ), m_pInherited );
                pItem->setData( Qt::DecorationRole, GroupColor( *pGroup ) );
            }
            else
            {
                m_pInherited->addItem( tr( "Group ID %1 is unavailable" ).arg( iID ) );
            }
        }

        m_pError->hide();
    }

    bool CVISGroupAssignmentPage::HasDraft() const
    {
        return m_pChoice->currentIndex() != m_iInitial;
    }

    void CVISGroupAssignmentPage::ShowError( const QString &strMessage )
    {
        m_pError->setText( strMessage );
        m_pError->show();
    }

    std::optional<VISGroupChoice_t> CVISGroupAssignmentPage::ReadChoice()
    {
        if ( !m_bValid )
            return {};

        m_pError->hide();

        if ( m_pChoice->currentIndex() == m_iInitial )
            return VISGroupChoice_t{};

        const auto Current = VISGroupMemberships( m_Document, m_Members );

        if ( !Current || !std::ranges::equal( *Current, m_Assignments, {}, &VISGroupMembership_t::iOwn ) )
        {
            ShowError( tr( "The VisGroup assignment changed in the map. Reselect the current assignment to reload it." ) );

            return {};
        }

        if ( m_pChoice->currentIndex() >= 0 && m_pChoice->currentData().toInt() != 0 &&
             !FindGroup( m_Document, m_pChoice->currentData().toInt() ) )
        {
            ShowError( tr( "That VisGroup was removed. Select the current assignment to reload the groups." ) );

            return {};
        }

        if ( m_pChoice->currentIndex() < 0 )
        {
            auto Group = MakeVISGroup( m_Document.Metadata(), m_pNewName->text().trimmed().toStdString(), { 116, 161, 206, 255 } );

            if ( !Group )
            {
                ShowError( tr( "Enter a unique VisGroup name and try again." ) );

                return {};
            }

            return VISGroupChoice_t{ Group->iID, std::move( Group ) };
        }

        return VISGroupChoice_t{ m_pChoice->currentData().toInt(), {} };
    }

    void ManageVISGroups( QWidget &Parent, CDocument &Document, VISGroupEditHandler fnCommitted )
    {
        CVISGroupManager Manager( Parent, Document, std::move( fnCommitted ) );
        Manager.exec();
    }

    class CObjectVISGroupDialog final : public CObjectPropertiesInspector
    {
    public:
        CObjectVISGroupDialog( QWidget &Parent, CDocument &Document, std::vector<MapMemberID> Members,
                               std::function<bool()> fnAvailable, VISGroupEditHandler fnCommitted )
            : CObjectPropertiesInspector( Parent, Document, std::move( Members ) ), m_fnAvailable( std::move( fnAvailable ) ),
              m_fnCommitted( std::move( fnCommitted ) )
        {
            setObjectName( "VisGroupAssignment" );
            setWindowTitle( tr( "Object Properties" ) );
            resize( 430, 285 );

            auto *pLayout = new QVBoxLayout( this );
            auto *pButtons = new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel | QDialogButtonBox::Apply );
            auto *pConfirm = pButtons->button( QDialogButtonBox::Ok );
            auto *pApply = pButtons->button( QDialogButtonBox::Apply );
            pApply->setAutoDefault( false );
            m_pPage = new CVISGroupAssignmentPage( Document, m_InspectedMembers, this, [pConfirm, pApply]( bool bEnabled )
                                                   {
                                                       pConfirm->setEnabled( bEnabled );
                                                       pApply->setEnabled( bEnabled );
                                                   } );

            pLayout->addWidget( m_pPage );
            pLayout->addWidget( pButtons );
            connect( pApply, &QPushButton::clicked, this, [this]
                     {
                         ApplyChanges();
                     } );
            connect( pButtons, &QDialogButtonBox::accepted, this, [this]
                     {
                         if ( ApplyChanges() )
                             accept();
                     } );
            connect( pButtons, &QDialogButtonBox::rejected, this, &QDialog::reject );
            ApplyDialogStyle( *this );
        }

        void RefreshFromDocument() override
        {
            if ( !m_fnAvailable() || !VISGroupMemberships( m_InspectedDocument, m_InspectedMembers ) )
            {
                Retire();

                return;
            }

            m_pPage->RefreshFromDocument();
        }

        bool HasDraft() const override
        {
            return m_pPage->HasDraft();
        }

    private:
        bool ApplyChanges()
        {
            if ( !m_fnAvailable() )
            {
                reject();

                return false;
            }

            const auto Group = m_pPage->ReadChoice();

            if ( !Group || !Group->ID )
                return Group.has_value();

            std::optional<EditResult> ResultValue;

            if ( Group->Created )
            {
                auto Created = CreateVISGroup( m_InspectedDocument, m_InspectedDocument.Version(), m_InspectedMembers,
                                               Group->Created->strName, Group->Created->Color );

                if ( Created )
                    ResultValue = std::move( Created->Edit );
            }
            else
            {
                ResultValue = AssignVISGroup( m_InspectedDocument, m_InspectedDocument.Version(), m_InspectedMembers, *Group->ID );
            }

            if ( !ResultValue )
            {
                m_pPage->ShowError( tr( "These objects could not be assigned to the visibility group." ) );

                return false;
            }

            m_pPage->RefreshFromDocument( true );
            m_fnCommitted( *ResultValue );

            return true;
        }

        std::function<bool()> m_fnAvailable;
        VISGroupEditHandler m_fnCommitted;
        CVISGroupAssignmentPage *m_pPage{};
    };

    void AssignVISGroupDialog( QWidget &Parent, CDocument &Document, std::span<const MapMemberID> Members,
                               std::function<bool()> fnAvailable, VISGroupEditHandler fnCommitted )
    {
        if ( Members.empty() )
            return;

        std::vector<MapMemberID> Targets( Members.begin(), Members.end() );

        if ( auto *pInspector = FindObjectInspector( Parent, Document, Targets, "VisGroupAssignment" ) )
        {
            pInspector->Present();

            return;
        }

        auto *pDialog = new CObjectVISGroupDialog( Parent, Document, std::move( Targets ), std::move( fnAvailable ), std::move( fnCommitted ) );
        pDialog->Present();
    }
}
