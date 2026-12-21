#include "control_sizes.h"
#include "keyboard_shortcuts.h"
#include "entity_properties.h"
#include "entity_colors.h"
#include "entity_class_search.h"
#include "entity_picker_icon.h"
#include "skybox_preview.h"

#include "asset_browser.h"
#include "asset_preview.h"
#include "assets/fgd.h"
#include "core/entity_editing.h"
#include "editor_options.h"
#include "game_profiles.h"
#include "manager_schedule.h"
#include "object_properties.h"
#include "sound_browser.h"
#include "stock_entity_visuals.h"
#include "visgroup_dialog.h"

#include <QAbstractTableModel>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QCompleter>
#include <QStringListModel>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDial>
#include <QDir>
#include <QFileInfo>
#include <QGridLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QPainter>
#include <QPointer>
#include <QPersistentModelIndex>
#include <QPushButton>
#include <QScrollArea>
#include <QShortcut>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QStyledItemDelegate>
#include <QTabWidget>
#include <QTableView>
#include <QToolButton>
#include <QTreeWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <numbers>
#include <set>
#include <string_view>
#include <utility>

namespace claw
{
    bool BrushEntityOptions_t::PickOwner( QWidget &Parent, bool bAllowNew, std::optional<EntityId> &Owner ) const
    {
        QStringList Names;

        if ( bAllowNew )
            Names.push_back( QObject::tr( "New Brush Entity" ) );

        for ( const auto &Entry : Owners )
            Names.push_back( Entry.second );

        QInputDialog Picker( &Parent );
        Picker.setObjectName( "BrushEntityOwnerDialog" );
        Picker.setWindowTitle( QObject::tr( "Tie to Entity" ) );
        Picker.setLabelText( QObject::tr( "Attach the selected brushes to" ) );
        Picker.setComboBoxItems( Names );
        Picker.setComboBoxEditable( false );
        auto pChoices = Picker.findChild<QComboBox *>();
        pChoices->setObjectName( "BrushEntityOwner" );
        ApplyDialogStyle( Picker );

        if ( Picker.exec() != QDialog::Accepted || pChoices->currentIndex() < 0 )
            return false;

        Owner.reset();
        const int iIndex = pChoices->currentIndex() - ( bAllowNew ? 1 : 0 );

        if ( iIndex >= 0 )
            Owner = Owners.at( std::size_t( iIndex ) ).first;

        return true;
    }

    namespace
    {
        QString Text( std::string_view strBytes )
        {
            return QString::fromUtf8( strBytes.data(), static_cast<qsizetype>( strBytes.size() ) );
        }

        std::vector<std::string_view> KeyValues( const MapProperties &Properties, std::string_view strKey )
        {
            std::vector<std::string_view> Values;

            for ( const auto &[strName, strValue] : Properties )
                if ( strKey == strName )
                    Values.push_back( strValue );

            return Values;
        }

        template <typename Parse>
        auto ParseMatching( std::string_view strKey, const std::vector<std::string_view> &Values, Parse fnParse )
        {
            using Result = decltype( fnParse( std::declval<const MapEntity_t &>() ) );
            Result ResultValue;
            MapEntity_t Sample;
            Sample.Properties.emplace_back( strKey, "" );

            for ( const auto strValue : Values )
            {
                Sample.Properties.front().second = strValue;
                const auto Candidate = fnParse( Sample );

                if ( !Candidate || ( ResultValue && ResultValue != Candidate ) )
                    return Result{};

                ResultValue = Candidate;
            }

            return ResultValue;
        }

        using SharedValues = std::map<std::string, std::optional<std::string>, std::less<>>;

        struct SharedProperties_t
        {
            SharedValues Values;
            std::optional<std::uint32_t> FlagsInAll = std::numeric_limits<std::uint32_t>::max();
            std::uint32_t iFlagsInAny{};
        };

        SharedProperties_t GatherSharedProperties( std::span<const MapEntity_t *const> Entities )
        {
            struct CountedValue_t
            {
                std::optional<std::string> Value;
                std::size_t nCount{};
            };

            std::map<std::string, CountedValue_t, std::less<>> Counted;
            SharedProperties_t Shared;

            for ( const auto *pEntity : Entities )
            {
                std::set<std::string_view, std::less<>> Seen;

                for ( auto Property = pEntity->Properties.rbegin(); Property != pEntity->Properties.rend(); ++Property )
                {
                    const auto &[strKey, strValue] = *Property;

                    if ( !Seen.insert( strKey ).second )
                        continue;

                    auto &Field = Counted.try_emplace( strKey, CountedValue_t{ strValue } ).first->second;

                    if ( Field.Value != strValue )
                        Field.Value.reset();

                    ++Field.nCount;
                }

                if ( const auto Flags = EntitySpawnFlags( *pEntity ) )
                {
                    if ( Shared.FlagsInAll )
                        *Shared.FlagsInAll &= *Flags;

                    Shared.iFlagsInAny |= *Flags;
                }
                else
                {
                    Shared.FlagsInAll.reset();
                }
            }

            for ( auto &[strKey, Field] : Counted )
                Shared.Values.emplace( strKey, Field.nCount == Entities.size() ? std::move( Field.Value ) : std::nullopt );

            return Shared;
        }

        MapEntity_t WorldEntity( const CDocument &Document )
        {
            const auto &Metadata = Document.Metadata();
            MapEntity_t World;
            World.strClassName = "worldspawn";
            World.Properties = Metadata.WorldProperties;

            if ( Metadata.RMF )
                World.RMFSpawnFlags = Metadata.RMF->iWorldSpawnFlags;

            return World;
        }

        struct EntityFields_t
        {
            std::string strClassName;
            MapProperties Properties;
            std::optional<Vec3> Origin;
            std::optional<std::int32_t> Flags;
            std::string strComments;

            bool operator==( const EntityFields_t & ) const = default;
        };

        EntityFields_t FieldsOf( const MapEntity_t &Entity )
        {
            return { Entity.strClassName, Entity.Properties, Entity.RMFOrigin, Entity.RMFSpawnFlags, Entity.strEditorComments };
        }

        template <typename T>
        bool MergeField( const T &Original, const T &Draft, T &Current )
        {
            if ( Original == Draft )
                return true;

            if ( Current != Original && Current != Draft )
                return false;

            Current = Draft;

            return true;
        }

        bool MergePropertyKeys( const MapProperties &Base, const MapProperties &Draft, MapProperties &Current )
        {
            if ( Base == Draft )
                return true;

            if ( Current == Base || Current == Draft )
            {
                Current = Draft;

                return true;
            }

            struct Values_t
            {
                std::vector<std::string_view> Before;
                std::vector<std::string_view> Edited;
                std::vector<std::string_view> Live;
                std::size_t iWritten{};
                std::size_t iOccurrence{};
                bool bChanged{};
            };

            std::map<std::string_view, Values_t> Keys;
            const auto fnIndex = [&]( const MapProperties &Properties, auto Column )
            {
                for ( const auto &[strName, strValue] : Properties )
                    ( Keys[strName].*Column ).push_back( strValue );
            };

            fnIndex( Base, &Values_t::Before );
            fnIndex( Draft, &Values_t::Edited );
            fnIndex( Current, &Values_t::Live );

            for ( auto &Entry : Keys )
            {
                auto &Values = Entry.second;
                Values.bChanged = Values.Edited != Values.Before && Values.Edited != Values.Live;

                if ( Values.bChanged && Values.Live != Values.Before )
                    return false;
            }

            MapProperties Merged;

            for ( const auto &Property : Current )
            {
                auto &Values = Keys.at( Property.first );

                if ( !Values.bChanged )
                    Merged.push_back( Property );
                else if ( Values.iWritten < Values.Edited.size() )
                    Merged.emplace_back( Property.first, Values.Edited[Values.iWritten++] );
            }

            for ( const auto &Property : Draft )
            {
                auto &Values = Keys.at( Property.first );

                if ( Values.bChanged && Values.iOccurrence++ >= Values.iWritten )
                    Merged.push_back( Property );
            }

            Current = std::move( Merged );

            return true;
        }

        class CPropertyModel final : public QAbstractTableModel
        {
        public:
            static constexpr int MIXED_VALUE_ROLE = Qt::UserRole + 1;

            CPropertyModel( MapProperties Properties, SharedValues *pShared, QObject *pParent )
                : QAbstractTableModel( pParent ), m_Properties( std::move( Properties ) ), m_pShared( pShared )
            {
            }

            std::function<bool( const std::string &, const std::string &, int )> m_fnAmbiguousReference;

            int rowCount( const QModelIndex &Parent = {} ) const override
            {
                return Parent.isValid() ? 0 : int( m_Properties.size() );
            }

            int columnCount( const QModelIndex &Parent = {} ) const override
            {
                return Parent.isValid() ? 0 : 2;
            }

            QVariant headerData( int iSection, Qt::Orientation Orientation, int iRole ) const override
            {
                if ( Orientation == Qt::Horizontal && iRole == Qt::DisplayRole )
                    return iSection == 0 ? tr( "Key" ) : tr( "Value" );

                return QAbstractTableModel::headerData( iSection, Orientation, iRole );
            }

            QVariant data( const QModelIndex &IndexValue, int iRole ) const override
            {
                if ( !IndexValue.isValid() || IndexValue.row() >= rowCount() || IndexValue.column() >= columnCount() )
                    return {};

                const auto &Property = m_Properties[IndexValue.row()];
                const bool bMixed = IndexValue.column() == 1 && IsMixed( Property.first );

                if ( iRole == Qt::FontRole && !bMixed && m_fnAmbiguousReference &&
                     m_fnAmbiguousReference( Property.first, Property.second, IndexValue.column() ) )
                {
                    auto Font = QApplication::font();
                    Font.setBold( true );

                    return Font;
                }

                if ( iRole == MIXED_VALUE_ROLE )
                    return bMixed;

                if ( bMixed && iRole == Qt::DisplayRole )
                    return tr( "Multiple values" );

                if ( iRole != Qt::DisplayRole && iRole != Qt::EditRole )
                    return {};

                return Text( IndexValue.column() == 0 ? Property.first : Property.second );
            }

            Qt::ItemFlags flags( const QModelIndex &IndexValue ) const override
            {
                if ( !IndexValue.isValid() || IndexValue.row() >= rowCount() || IndexValue.column() >= columnCount() )
                    return Qt::NoItemFlags;

                const auto Base = QAbstractTableModel::flags( IndexValue );

                if ( m_pShared && ( IndexValue.column() != 1 || !SharedEntityKeyEditable( m_Properties[IndexValue.row()].first ) ) )
                    return Base;

                return Base | Qt::ItemIsEditable;
            }

            bool setData( const QModelIndex &IndexValue, const QVariant &Value, int iRole ) override
            {
                if ( iRole != Qt::EditRole || !IndexValue.isValid() || IndexValue.row() >= rowCount() || IndexValue.column() >= columnCount() )
                    return false;

                auto &Property = m_Properties[IndexValue.row()];

                if ( m_pShared )
                    return IndexValue.column() == 1 && Write( Property.first, Value.toString().toStdString() );

                auto &strStored = IndexValue.column() == 0 ? Property.first : Property.second;
                const auto strEdited = Value.toString();

                if ( strEdited != Text( strStored ) )
                {
                    strStored = strEdited.toStdString();

                    emit dataChanged( IndexValue, IndexValue, { Qt::DisplayRole, Qt::EditRole } );
                }

                return true;
            }

            bool Append( std::string strKey = {}, std::string strValue = {} )
            {
                if ( m_Properties.size() >= MAX_MAP_PROPERTIES )
                    return false;

                if ( m_Properties.size() == m_Properties.capacity() )
                    m_Properties.reserve( std::min( MAX_MAP_PROPERTIES, std::max( std::size_t{ 1 }, m_Properties.size() * 2 ) ) );

                const int iRow = rowCount();
                beginInsertRows( {}, iRow, iRow );
                m_Properties.emplace_back( std::move( strKey ), std::move( strValue ) );
                endInsertRows();

                return true;
            }

            void Remove( int iRow )
            {
                beginRemoveRows( {}, iRow, iRow );
                m_Properties.erase( m_Properties.begin() + iRow );
                endRemoveRows();
            }

            std::optional<std::string_view> Value( std::string_view strKey ) const
            {
                if ( IsMixed( strKey ) )
                    return {};

                for ( auto Property = m_Properties.rbegin(); Property != m_Properties.rend(); ++Property )
                    if ( Property->first == strKey )
                        return Property->second;

                return {};
            }

            bool Write( std::string_view strKey, const std::string &strValue, bool bAll = false )
            {
                if ( m_pShared && !SharedEntityKeyEditable( strKey ) )
                    return false;

                int iFirst = rowCount();
                int iLast = -1;

                for ( int iRow = rowCount() - 1; iRow >= 0; --iRow )
                {
                    auto &Property = m_Properties[iRow];

                    if ( Property.first != strKey )
                        continue;

                    Property.second = strValue;
                    iFirst = iRow;
                    iLast = std::max( iLast, iRow );

                    if ( !bAll )
                        break;
                }

                if ( iLast == -1 && m_Properties.size() == MAX_MAP_PROPERTIES )
                    return false;

                if ( m_pShared )
                {
                    const auto Original = m_pShared->find( strKey );

                    if ( Original != m_pShared->end() && Original->second == strValue )
                        m_Changes.erase( std::string( strKey ) );
                    else
                        m_Changes.insert_or_assign( std::string( strKey ), strValue );
                }

                if ( iLast == -1 )
                    return Append( std::string( strKey ), strValue );

                emit dataChanged( index( iFirst, 1 ), index( iLast, 1 ), { Qt::DisplayRole, Qt::EditRole, MIXED_VALUE_ROLE } );

                return true;
            }

            bool IsMixed( std::string_view strKey ) const
            {
                if ( !m_pShared || m_Changes.contains( strKey ) )
                    return false;

                const auto Original = m_pShared->find( strKey );

                return Original != m_pShared->end() && !Original->second;
            }

            MapProperties SharedChanges() const
            {
                return MapProperties( m_Changes.begin(), m_Changes.end() );
            }

            void AcceptSharedValue( const std::string &strKey, const std::optional<std::string> &Value )
            {
                if ( m_pShared )
                {
                    ( *m_pShared )[strKey] = Value;
                    m_Changes.erase( strKey );
                }
            }

            void AdoptColor( const std::string &strKey, const std::optional<std::string> &Value )
            {
                beginResetModel();
                AcceptSharedValue( strKey, Value );
                ReplaceVisualField( m_Properties, strKey, Value ? Value : std::optional<std::string>{ "" } );
                endResetModel();
            }

            const MapProperties &Properties() const
            {
                return m_Properties;
            }

            void ResetProperties( MapProperties Properties )
            {
                beginResetModel();
                m_Changes.clear();
                m_Properties = std::move( Properties );
                endResetModel();
            }

            bool HasSharedChanges() const
            {
                return !m_Changes.empty();
            }

        private:
            MapProperties m_Properties;
            SharedValues *m_pShared{};
            std::map<std::string, std::string, std::less<>> m_Changes;
        };

        class CPropertyGridDelegate final : public QStyledItemDelegate
        {
        public:
            using QStyledItemDelegate::QStyledItemDelegate;

            void paint( QPainter *pPainter, const QStyleOptionViewItem &Option, const QModelIndex &Index ) const override
            {
                QStyledItemDelegate::paint( pPainter, Option, Index );

                auto Color = Option.palette.color( QPalette::Text );
                Color.setAlpha( 46 );
                pPainter->save();
                pPainter->setPen( Color );
                pPainter->drawLine( Option.rect.bottomLeft(), Option.rect.bottomRight() );
                pPainter->drawLine( Option.rect.topRight(), Option.rect.bottomRight() );
                pPainter->restore();
            }
        };

        class CRawPropertyEditor final : public QStyledItemDelegate
        {
        public:
            CRawPropertyEditor( QObject *pParent, std::function<void( QLineEdit &, const QModelIndex & )> fnConfigure )
                : QStyledItemDelegate( pParent ), m_fnConfigure( std::move( fnConfigure ) )
            {
            }

            QWidget *createEditor( QWidget *pParent, const QStyleOptionViewItem &, const QModelIndex &Index ) const override
            {
                auto pField = new QLineEdit( pParent );
                PadEditorValue( *pField );
                pField->setMaxLength( std::numeric_limits<int>::max() );

                m_fnConfigure( *pField, Index );

                return pField;
            }

            void setEditorData( QWidget *pEditor, const QModelIndex &IndexValue ) const override
            {
                auto pField = static_cast<QLineEdit *>( pEditor );
                pField->setText( IndexValue.data( Qt::EditRole ).toString() );
                pField->setPlaceholderText( IndexValue.data( CPropertyModel::MIXED_VALUE_ROLE ).toBool() ? tr( "Multiple values" ) : QString{} );
                pField->setProperty( "initialText", pField->text() );
            }

            void setModelData( QWidget *pEditor, QAbstractItemModel *pModel, const QModelIndex &IndexValue ) const override
            {
                auto pField = static_cast<QLineEdit *>( pEditor );

                if ( pField->text() != pField->property( "initialText" ).toString() ||
                     ( IndexValue.data( CPropertyModel::MIXED_VALUE_ROLE ).toBool() && pField->isModified() ) )
                    pModel->setData( IndexValue, pField->text(), Qt::EditRole );
            }

        private:
            std::function<void( QLineEdit &, const QModelIndex & )> m_fnConfigure;
        };

        AssetKind GetAssetKind( const FGDProperty_t &Field, const FGDClass_t *pDefinition, const QString &strValue )
        {
            const auto strType = Text( Field.strType ).toCaseFolded();
            const auto strKey = Text( Field.strKey ).toCaseFolded();
            const auto strLabel = Text( Field.strLabel ).toCaseFolded();
            const auto strName = pDefinition ? Text( pDefinition->strName ).toCaseFolded() : QString{};
            const auto strNormalized = QDir::fromNativeSeparators( strValue );

            if ( strType == "sprite" || ( strKey == "model" && ( strNormalized.endsWith( ".spr", Qt::CaseInsensitive ) ||
                                                                 ( pDefinition && pDefinition->Sprite.has_value() && !pDefinition->Studio.has_value() ) ||
                                                                 strLabel.contains( "sprite" ) || strName == "env_sprite" || strName == "env_glow" || strName == "cycler_sprite" ) ) )
                return AssetKind::Sprite;

            if ( strType == "studio" || strType == "model" || ( strType == "string" && ( strKey == "model" || strKey == "gibmodel" ) ) )
                return AssetKind::Model;

            if ( strType == "sound" || strType == "soundfile" || strType == "soundscript" || strType == "soundscape" ||
                 ( strType == "string" && ( ( strName == "ambient_generic" && strKey == "message" ) ||
                                            ( strName == "scripted_sentence" && strKey == "sentence" ) ) ) )
                return AssetKind::Sound;

            return AssetKind::None;
        }

        class CYawDial final : public QDial
        {
        public:
            CYawDial()
            {
                setObjectName( "EntityAngleDial" );
                setAccessibleName( tr( "Yaw dial" ) );
                setToolTip( tr( "Set yaw. Right is 0 degrees and up is 90 degrees." ) );
                setRange( 0, 359 );
                setWrapping( true );
                setFixedSize( 40, 40 );
                setFocusPolicy( Qt::StrongFocus );
            }

            void Display( std::optional<double> Yaw )
            {
                m_bHasYaw = Yaw.has_value();

                if ( Yaw )
                    setValue( ( qRound( std::fmod( *Yaw, 360.0 ) ) + 360 ) % 360 );

                update();
            }

        protected:
            void paintEvent( QPaintEvent * ) override
            {
                QPainter Painter( this );
                Painter.setRenderHint( QPainter::Antialiasing );
                const auto Bounds = QRectF( rect() ).adjusted( 2, 2, -2, -2 );
                Painter.setPen( QPen( palette().color( hasFocus() ? QPalette::Highlight : QPalette::Mid ), hasFocus() ? 2 : 1 ) );
                Painter.setBrush( Qt::black );
                Painter.drawEllipse( Bounds );

                if ( m_bHasYaw )
                {
                    Painter.setPen( Qt::white );
                    Painter.drawLine( QLineF::fromPolar( Bounds.width() / 2 - 2, value() ).translated( Bounds.center() ) );
                }
            }

            void mousePressEvent( QMouseEvent *pEvent ) override
            {
                if ( pEvent->button() == Qt::LeftButton )
                    PointAt( pEvent->position() );
                else
                    pEvent->ignore();
            }

            void mouseMoveEvent( QMouseEvent *pEvent ) override
            {
                if ( pEvent->buttons().testFlag( Qt::LeftButton ) )
                    PointAt( pEvent->position() );
            }

            void mouseReleaseEvent( QMouseEvent *pEvent ) override
            {
                if ( pEvent->button() == Qt::LeftButton )
                    PointAt( pEvent->position() );
                else
                    pEvent->ignore();
            }

        private:
            void PointAt( QPointF Point )
            {
                const auto Offset = Point - QRectF( rect() ).center();

                if ( std::hypot( Offset.x(), Offset.y() ) < 2 )
                    return;

                const int iYaw = qRound( std::atan2( -Offset.y(), Offset.x() ) * 180 / std::numbers::pi );
                setValue( ( iYaw + 360 ) % 360 );
                triggerAction( QAbstractSlider::SliderMove );
            }

            bool m_bHasYaw{};
        };

        class CEntityPropertiesDialog final : public CObjectPropertiesInspector
        {
        public:
            CEntityPropertiesDialog( QWidget &Parent, MapEntity_t Entity, const EntityPropertyTarget_t &Target,
                                     std::shared_ptr<const FGDCatalog_t> pCatalog, const GameProfile_t *pProfile,
                                     const BrushEntityOptions_t *pBrush, std::optional<SharedProperties_t> Shared )
                : CObjectPropertiesInspector( Parent, Target.Document, { Target.Entities.begin(), Target.Entities.end() } ),
                  m_Original( std::move( Entity ) ), m_Target( Target ), m_Version( Target.Document.Version() ),
                  m_pCatalog( std::move( pCatalog ) ), m_pDefinition( m_pCatalog ? m_pCatalog->Find( m_Original.strClassName ) : nullptr ),
                  m_Profile( pProfile ? std::optional{ *pProfile } : std::nullopt ), m_bWorld( Target.Entities.empty() ), m_bModern( Target.bModern && !m_bWorld ),
                  m_Shared( std::move( Shared ) ), m_Brush( pBrush ? std::optional{ *pBrush } : std::nullopt ), m_Audition( this )
            {
                setObjectName( "EntityProperties" );
                setWindowTitle( m_bWorld ? tr( "Map Properties" ) : tr( "Entity Properties" ) );
                resize( m_bModern ? QSize( 680, 500 ) : QSize( 820, 530 ) );

                if ( m_bModern && !Parent.isVisible() && dynamic_cast<CObjectInspectorHost *>( &Parent ) )
                    Parent.resize( size() );

                auto pLayout = new QVBoxLayout( this );
                m_pTabs = new QTabWidget;
                m_pTabs->setObjectName( "EntityPropertyTabs" );
                m_pModel = new CPropertyModel( m_Original.Properties, m_Shared ? &m_Shared->Values : nullptr, this );
                m_pModel->m_fnAmbiguousReference = [this]( const std::string &strKey, const std::string &strValue, int iColumn )
                {
                    if ( iColumn == 1 )
                        return LinkRole( m_Original, strKey ) != EntityLinkRole::None && AmbiguousName( strValue );

                    const auto Target = ManagerTargetName( m_Original, strKey, m_pDefinition );

                    return Target && AmbiguousName( *Target );
                };

                AddPropertiesTab();
                AddFlagsTab();

                auto pHelpKey = new QShortcut( this );
                BindShortcut( "dialog.entityHelp", *pHelpKey );
                connect( pHelpKey, &QShortcut::activated, this, &CEntityPropertiesDialog::ShowDefinitionHelp );

                if ( !m_bWorld )
                {
                    const std::vector<MapMemberID> Members( Target.Entities.begin(), Target.Entities.end() );
                    m_pGroupPage = new CVISGroupAssignmentPage( Target.Document, Members );
                    m_pTabs->addTab( m_pGroupPage, tr( "VisGroup" ) );
                }

                pLayout->addWidget( m_pTabs, 1 );

                m_pError = new QLabel;
                m_pError->setObjectName( "EntityPropertyError" );
                m_pError->setTextFormat( Qt::PlainText );
                m_pError->setWordWrap( true );
                m_pError->hide();
                pLayout->addWidget( m_pError );
                m_Audition.m_fnStatusChanged = [this]( const QString &strMessage )
                {
                    m_pSoundStatus->setText( strMessage );
                    m_pSoundStop->setEnabled( m_Audition.Playing() );
                };

                auto pButtons = new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel | QDialogButtonBox::Apply );

                auto pActions = new QHBoxLayout;

                if ( m_Brush && !m_Brush->Owners.empty() )
                {
                    auto pAttach = new QPushButton( tr( "Attach to existing..." ) );
                    pActions->addWidget( pAttach );
                    pAttach->setObjectName( "BrushEntityAttach" );
                    pAttach->setAutoDefault( false );
                    connect( pAttach, &QPushButton::clicked, this, [this, pAttach]
                             {
                                 const auto Revision = m_Target.Document.Version();
                                 std::optional<EntityId> Owner;

                                 if ( !m_Brush->PickOwner( *this, false, Owner ) || !Owner || !m_Target.fnAvailable() ||
                                      m_Target.Document.Version() != Revision || !TargetsExist() )
                                     return;

                                 if ( AttachToExistingOwner( *Owner ) )
                                     pAttach->hide();
                             } );
                }

                m_pReload = pButtons->addButton( tr( "Reload from map" ), QDialogButtonBox::ResetRole );
                m_pReload->setObjectName( "EntityReloadProperties" );
                m_pReload->hide();
                connect( m_pReload, &QPushButton::clicked, this, [this]
                         {
                             ReloadFromDocument();
                         } );

                pActions->addStretch();
                pActions->addWidget( pButtons );
                pLayout->addLayout( pActions );

                auto pApply = pButtons->button( QDialogButtonBox::Apply );
                pApply->setAutoDefault( false );
                m_pClass->installEventFilter( this );

                if ( qobject_cast<QComboBox *>( m_pClass->parentWidget() ) )
                    m_pClass->parentWidget()->installEventFilter( this );

                connect( pApply, &QPushButton::clicked, this, [this]
                         {
                             if ( ApplyChanges() )
                                 m_bUseBrushClassDefaults = false;
                         } );
                connect( pButtons, &QDialogButtonBox::accepted, this, &CEntityPropertiesDialog::accept );
                connect( pButtons, &QDialogButtonBox::rejected, this, &QDialog::reject );
                connect( m_pClass, &QLineEdit::textChanged, this, [this]
                         {
                             UpdateClass();
                         } );

                const auto fnUpdated = [this]
                {
                    RefreshValues();
                    CommitLiveFields();
                };

                connect( m_pModel, &CPropertyModel::dataChanged, this, fnUpdated );
                connect( m_pModel, &CPropertyModel::rowsInserted, this, fnUpdated );
                connect( m_pModel, &CPropertyModel::rowsRemoved, this, fnUpdated );
                connect( m_pTabs, &QTabWidget::currentChanged, this, [this]
                         {
                             m_Audition.Stop();

                             if ( m_pAnimation && m_pTabs->currentWidget() == m_pAnimation )
                                 RefreshAnimationPreview();
                         } );

                UpdateClass();
                RememberTargets();
                InspectRow( Target.PropertyRow );
                ApplyDialogStyle( *this );
            }

            void ApplyClassFromEditor()
            {
                if ( ApplyChanges() )
                    m_bUseBrushClassDefaults = false;
            }

            bool eventFilter( QObject *pWatched, QEvent *pEvent ) override
            {
                if ( pWatched == m_pValue && pEvent->type() == QEvent::FocusIn )
                {
                    if ( CurrentReference().first == EntityLinkRole::Target )
                        m_pTargetSuggestions->setStringList( TargetNames() );
                    else if ( m_pTargetSuggestions->rowCount() )
                        m_pTargetSuggestions->setStringList( {} );
                }

                if ( pEvent->type() == QEvent::KeyPress && !m_pClass->isReadOnly() &&
                     ( pWatched == m_pClass || pWatched == m_pClass->parentWidget() ) )
                {
                    if ( ShortcutMatches( "dialog.class", *static_cast<QKeyEvent *>( pEvent ) ) )
                    {
                        if ( auto pBox = qobject_cast<QComboBox *>( m_pClass->parentWidget() ) )
                            ResolveEntityClassSearch( *pBox );

                        ApplyClassFromEditor();

                        return true;
                    }
                }

                return CObjectPropertiesInspector::eventFilter( pWatched, pEvent );
            }

            void accept() override
            {
                if ( ApplyChanges() )
                    QDialog::accept();
            }

            ~CEntityPropertiesDialog() override
            {
                m_Audition.m_fnStatusChanged = {};
            }

            void InspectRow( std::optional<std::size_t> Row )
            {
                if ( Row && *Row < m_pModel->Properties().size() )
                {
                    ShowRawKeys();
                    m_pKeys->setCurrentIndex( m_pModel->index( static_cast<int>( *Row ), 1 ) );
                    m_pKeys->setFocus();
                }
            }

            void RefreshFromDocument() override
            {
                const auto &Document = m_InspectedDocument;

                if ( Document.Version() == m_Version )
                    return;

                if ( !m_Target.fnAvailable() || !TargetsExist() )
                {
                    Retire();

                    return;
                }

                if ( m_pGroupPage )
                    m_pGroupPage->RefreshFromDocument();

                RefreshNameCounts();
                RefreshDefinedField();

                if ( HasDraft() )
                    return;

                if ( CurrentFields() != m_Baseline )
                    ReloadFromDocument( false );

                m_Version = Document.Version();
            }

            bool HasDraft() const override
            {
                if ( m_Baseline.empty() )
                    return false;

                const auto &Base = m_Baseline.begin()->second;
                const bool bChangedFields = m_Shared ? m_pModel->HasSharedChanges()
                                                     : m_pClass->text() != Text( Base.strClassName ) || m_pModel->Properties() != Base.Properties ||
                                                           m_Original.RMFSpawnFlags != Base.Flags;

                return bChangedFields || m_iFlagsToClear || m_SharedAngles != std::array<QString, 3>{} ||
                       m_AngleFields[0]->isModified() || m_AngleFields[2]->isModified() || ( m_pComments && m_pComments->toPlainText() != Text( Base.strComments ) ) ||
                       !m_PendingTargetNames.empty() || ( m_pAngle && m_pAngle->lineEdit()->isModified() ) ||
                       m_pKeys->findChild<QLineEdit *>() ||
                       ( m_pGroupPage && m_pGroupPage->HasDraft() );
            }

        private:
            void CommitLiveFields()
            {
                if ( m_bWorld || m_Baseline.empty() || m_bCommittingLive || !m_Target.fnAvailable() || !TargetsExist() )
                    return;

                const QScopedValueRollback Committing( m_bCommittingLive, true );
                std::map<EntityId, MapProperties> Updates;
                std::map<std::string, std::optional<std::string>> Accepted;

                for ( const std::string strKey : { "rendermode", "renderfx", "renderamt", "rendercolor", "_light", "_cone", "_cone2", "pitch", "WaveHeight" } )
                {
                    if ( m_pModel->IsMixed( strKey ) )
                        continue;

                    const auto Value = m_pModel->Value( strKey );
                    const auto Original = KeyValues( m_Original.Properties, strKey );

                    if ( m_Shared )
                    {
                        const auto Changes = m_pModel->SharedChanges();

                        if ( !std::ranges::any_of( Changes, [&]( const auto &Entry )
                                                   {
                                                       return Entry.first == strKey;
                                                   } ) )
                            continue;
                    }
                    else if ( Value ? !Original.empty() && Original.back() == *Value : Original.empty() )
                    {
                        continue;
                    }

                    if ( Value )
                    {
                        const auto Components = Text( *Value ).simplified().split( ' ', Qt::SkipEmptyParts );
                        const bool bValidCount = strKey == "rendercolor" ? Components.size() == 3 : strKey == "_light" ? ( Components.size() == 1 || Components.size() == 3 || Components.size() == 4 )
                                                                                                                       : Components.size() == 1;

                        if ( !bValidCount || !std::ranges::all_of( Components, []( const auto &Part )
                                                                   {
                                                                       bool bOk = false;
                                                                       const double dblNumber = Part.toDouble( &bOk );

                                                                       return bOk && std::isfinite( dblNumber );
                                                                   } ) )
                            continue;
                    }

                    auto Next = Value ? std::optional{ std::string( *Value ) } : std::nullopt;

                    for ( const auto ID : m_Target.Entities )
                    {
                        const auto &Fields = m_Target.Document.FindEntity( ID )->Properties;
                        const auto Now = KeyValues( Fields, strKey );

                        if ( Now != KeyValues( m_Baseline.at( ID ).Properties, strKey ) &&
                             ( Value ? Now.empty() || Now.back() != *Value : !Now.empty() ) )
                        {
                            Conflict();

                            return;
                        }

                        auto &Copy = Updates.try_emplace( ID, Fields ).first->second;
                        ReplaceVisualField( Copy, strKey, Next );
                    }

                    Accepted.emplace( strKey, Next );
                }

                if ( Accepted.empty() )
                    return;

                const auto Edit = CommitVisualFields( m_Target.Document, Updates );

                if ( !Edit )
                    return;

                for ( const auto &[strKey, Value] : Accepted )
                {
                    ReplaceVisualField( m_Original.Properties, strKey, Value );

                    for ( auto &[ID, Base] : m_Baseline )
                        ReplaceVisualField( Base.Properties, strKey, Value );

                    m_pModel->AcceptSharedValue( strKey, Value );
                }

                m_Version = Edit->Version;
                m_Target.fnCommitted( *Edit );
            }

            void PickColor( const FGDProperty_t &Field )
            {
                std::map<EntityId, FGDProperty_t> Targets;

                if ( m_bWorld )
                    Targets.emplace( EntityId{}, Field );

                for ( auto ID : m_Target.Entities )
                    Targets.emplace( ID, Field );

                const auto Edit = EditEntityColors( *this, m_Target.Document, Targets );

                if ( !Edit )
                    return;

                std::optional<std::string> Common;
                bool bMixed = false;

                for ( const auto &[ID, Entry] : Targets )
                {
                    const auto &Current = m_bWorld ? m_Target.Document.Metadata().WorldProperties : m_Target.Document.FindEntity( ID )->Properties;
                    const auto Vals = KeyValues( Current, Field.strKey );

                    if ( Vals.empty() )
                        continue;

                    std::string strValue( Vals.back() );
                    ReplaceVisualField( m_Baseline.at( ID ).Properties, Field.strKey, strValue );

                    if ( Common && *Common != strValue )
                        bMixed = true;

                    Common = std::move( strValue );
                }

                if ( bMixed )
                    Common.reset();

                ReplaceVisualField( m_Original.Properties, Field.strKey, Common ? Common : std::optional<std::string>{ "" } );
                m_pModel->AdoptColor( Field.strKey, Common );
                m_Version = Edit->Version;
                m_Target.fnCommitted( *Edit );
                RefreshValues();
            }

            std::map<EntityId, EntityFields_t> CurrentFields() const
            {
                const auto &Document = m_InspectedDocument;
                std::map<EntityId, EntityFields_t> ResultValue;

                if ( m_bWorld )
                    ResultValue.emplace( EntityId{}, FieldsOf( WorldEntity( Document ) ) );

                for ( auto ID : m_Target.Entities )
                    if ( const auto *pEntity = Document.FindEntity( ID ) )
                        ResultValue.emplace( ID, FieldsOf( *pEntity ) );

                return ResultValue;
            }

            bool TargetsExist() const
            {
                return std::ranges::all_of( m_Target.Entities, [this]( EntityId ID )
                                            {
                                                const auto *pEntity = m_InspectedDocument.FindEntity( ID );

                                                return pEntity && ( !m_Shared || pEntity->strClassName == m_Original.strClassName );
                                            } );
            }

            void RememberTargets()
            {
                m_Baseline = CurrentFields();
                m_Version = m_InspectedDocument.Version();
            }

            void ReloadFromDocument( bool bDiscardGroup = true )
            {
                const auto &Document = m_InspectedDocument;

                if ( !TargetsExist() )
                {
                    Retire();

                    return;
                }

                if ( m_Shared )
                {
                    std::vector<const MapEntity_t *> Stored;

                    for ( auto ID : m_Target.Entities )
                        Stored.push_back( Document.FindEntity( ID ) );

                    m_iFlagsToClear = 0;
                    m_SharedAngles = {};
                    *m_Shared = GatherSharedProperties( Stored );
                    m_Original.Properties.clear();

                    for ( const auto &[strKey, Value] : m_Shared->Values )
                        m_Original.Properties.emplace_back( strKey, Value.value_or( std::string{} ) );

                    m_pModel->ResetProperties( m_Original.Properties );
                    RefreshValues();
                }
                else
                {
                    LoadEntity( m_bWorld ? WorldEntity( Document ) : *Document.FindEntity( *m_Target.Entities.begin() ) );
                }

                m_PendingTargetNames.clear();

                if ( bDiscardGroup && m_pGroupPage )
                    m_pGroupPage->RefreshFromDocument( true );

                m_pError->hide();
                m_pReload->hide();
                RememberTargets();
            }

            bool Conflict()
            {
                ShowError( tr( "This field also changed in the map. Reload its current values to edit it again." ) );
                m_pReload->show();

                return false;
            }

            bool ApplyChanges()
            {
                auto &Document = m_Target.Document;

                if ( !m_Target.fnAvailable() || !TargetsExist() )
                {
                    Retire();

                    return false;
                }

                if ( auto pEditor = QApplication::focusWidget(); pEditor && m_pKeys->isAncestorOf( pEditor ) )
                    m_pKeys->setFocus( Qt::OtherFocusReason );

                VISGroupChoice_t Group;

                if ( m_pGroupPage )
                {
                    const auto Choice = m_pGroupPage->ReadChoice();

                    if ( !Choice )
                    {
                        m_pTabs->setCurrentWidget( m_pGroupPage );

                        return false;
                    }

                    Group = *Choice;
                }

                m_pError->hide();
                const auto Names = ReferencedPendingNames();
                std::optional<EditResult> ResultValue;

                if ( m_Shared )
                {
                    if ( !CommitAngle() || !CommitComponent( 0 ) || !CommitComponent( 2 ) )
                        return false;

                    const auto Changes = m_pModel->SharedChanges();
                    std::map<EntityId, std::pair<std::string, std::string>> Angles;

                    if ( m_SharedAngles != std::array<QString, 3>{} && !PrepareSharedAngles( Angles ) )
                        return false;

                    if ( Changes.empty() && !Group.ID && Names.empty() && !m_iFlagsToClear && Angles.empty() )
                        return true;

                    for ( const auto ID : m_Target.Entities )
                    {
                        for ( const auto &[strKey, strValue] : Changes )
                        {
                            const auto Now = KeyValues( Document.FindEntity( ID )->Properties, strKey );

                            if ( Now != KeyValues( m_Baseline.at( ID ).Properties, strKey ) && ( Now.empty() || Now.back() != strValue ) )
                                return Conflict();
                        }
                    }

                    ResultValue = ApplySharedEntityProperties( Document, m_Target.Entities, Changes, Group, Names, m_iFlagsToClear, Angles );
                }
                else
                {
                    auto Replacement = PendingEntity();

                    if ( !Replacement )
                        return false;

                    auto Current = m_bWorld ? WorldEntity( Document ) : *Document.FindEntity( m_Original.ID );
                    const auto &Base = m_Baseline.begin()->second;

                    if ( !MergeField( Base.strClassName, Replacement->strClassName, Current.strClassName ) ||
                         !MergeField( Base.strComments, Replacement->strEditorComments, Current.strEditorComments ) ||
                         !MergeField( Base.Origin, Replacement->RMFOrigin, Current.RMFOrigin ) ||
                         !MergeField( Base.Flags, Replacement->RMFSpawnFlags, Current.RMFSpawnFlags ) ||
                         !MergePropertyKeys( Base.Properties, Replacement->Properties, Current.Properties ) )
                        return Conflict();

                    Replacement = std::move( Current );

                    if ( m_bWorld )
                    {
                        if ( *Replacement == WorldEntity( Document ) )
                            return true;

                        auto Metadata = Document.Metadata();
                        Metadata.WorldProperties = std::move( Replacement->Properties );

                        if ( Metadata.RMF && Replacement->RMFSpawnFlags )
                            Metadata.RMF->iWorldSpawnFlags = *Replacement->RMFSpawnFlags;

                        auto Edit = Document.BeginEdit();
                        Edit.SetMetadata( std::move( Metadata ) );
                        ResultValue = Document.Commit( Edit );
                    }
                    else
                    {
                        const auto ID = m_Original.ID;
                        const auto *pStored = Document.FindEntity( ID );

                        if ( pStored && *pStored == *Replacement && !Group.ID && Names.empty() )
                            return true;

                        const auto *pNextClass = m_pCatalog ? m_pCatalog->Find( Replacement->strClassName ) : nullptr;
                        ResultValue = ReplaceEntity( Document, ID, std::move( *Replacement ), Group, Names, pNextClass && pNextClass->bOriginHelper );
                    }
                }

                if ( !ResultValue )
                {
                    ShowError( tr( "The property changes could not be applied to this map." ) );

                    return false;
                }

                ReloadFromDocument();
                m_Target.fnCommitted( *ResultValue );

                return true;
            }

            void LoadEntity( MapEntity_t Entity, bool bKeepCommentDraft = false )
            {
                if ( m_pComments && !bKeepCommentDraft && ( Entity.ID != m_Original.ID || m_pComments->toPlainText() != Text( Entity.strEditorComments ) ) )
                    m_pComments->setPlainText( Text( Entity.strEditorComments ) );

                m_Original = std::move( Entity );

                if ( m_pModel->Properties() != m_Original.Properties )
                    m_pModel->ResetProperties( m_Original.Properties );

                m_pClass->setText( Text( m_Original.strClassName ) );
                RefreshDefinition();
            }

            bool AttachToExistingOwner( EntityId ID )
            {
                auto &Document = m_Target.Document;
                const auto ResultValue = TieBrushes( Document, m_Brush->Brushes, ID );

                if ( !ResultValue )
                {
                    ShowError( tr( "The selected brushes could not be attached to that entity." ) );

                    return false;
                }

                if ( QPointer<CObjectPropertiesInspector> pExisting = FindObjectInspector( *parentWidget(), Document, { ID }, "EntityProperties" ) )
                {
                    reject();
                    m_Target.fnCommitted( *ResultValue );

                    if ( pExisting )
                        pExisting->Present();

                    return false;
                }

                m_Version = ResultValue->Version;
                const auto iTab = m_pTabs->currentIndex();
                delete m_pGroupPage;
                const std::array<MapMemberID, 1> Members{ ID };
                m_pGroupPage = new CVISGroupAssignmentPage( Document, Members );
                m_pTabs->addTab( m_pGroupPage, tr( "VisGroup" ) );
                m_pTabs->setCurrentIndex( iTab );
                LoadEntity( *Document.FindEntity( ID ) );
                m_Target.Entities = { ID };
                m_InspectedMembers = { ID };
                RememberTargets();
                m_pError->hide();
                m_Target.fnCommitted( *ResultValue );

                return true;
            }

            std::optional<MapEntity_t> PendingEntity()
            {
                if ( m_Brush )
                {
                    const auto strName = m_pClass->text().trimmed();
                    const auto *pDefinition = m_pCatalog ? m_pCatalog->Find( strName.toStdString() ) : nullptr;

                    if ( strName.isEmpty() || strName.compare( "worldspawn", Qt::CaseInsensitive ) == 0 ||
                         ( pDefinition && pDefinition->KindValue != FGDClassKind::Solid ) )
                    {
                        ShowError( tr( "Choose a brush entity class." ) );
                        m_pTabs->setCurrentIndex( 0 );

                        return {};
                    }

                    ChangeBrushClass();
                }

                if ( !CommitAngle() || !CommitComponent( 0 ) || !CommitComponent( 2 ) )
                    return {};

                const auto strInputClass = m_pClass->text();
                auto strNewClass = m_Original.strClassName;

                if ( !m_bWorld && strInputClass != Text( m_Original.strClassName ) )
                {
                    const auto strChanged = strInputClass.trimmed();

                    if ( strChanged.isEmpty() || strChanged.compare( "worldspawn", Qt::CaseInsensitive ) == 0 )
                    {
                        ShowError( tr( "Enter a non-world entity class." ) );

                        return {};
                    }

                    strNewClass = strChanged.toStdString();
                }

                const auto &Properties = m_pModel->Properties();

                if ( KeyValues( Properties, "" ).size() > KeyValues( m_Original.Properties, "" ).size() )
                {
                    ShowError( tr( "Enter a name for each raw key." ) );
                    ShowRawKeys();

                    return {};
                }

                const auto Classes = KeyValues( Properties, "classname" );

                if ( !Classes.empty() && Classes != KeyValues( m_Original.Properties, "classname" ) )
                {
                    ShowError( tr( "Use the Class field to edit the entity class." ) );
                    ShowRawKeys();

                    return {};
                }

                const auto Origins = KeyValues( Properties, "origin" );
                const auto Flags = KeyValues( Properties, "spawnflags" );
                const auto OldOrigins = KeyValues( m_Original.Properties, "origin" );
                const auto OldFlags = KeyValues( m_Original.Properties, "spawnflags" );
                const bool bRemoveOrigin = Origins.empty() && !OldOrigins.empty();

                if ( bRemoveOrigin && !m_bWorld && m_Original.IsPoint() )
                {
                    ShowError( tr( "A point entity with an explicit origin needs three coordinates. Edit its origin to move it." ) );
                    ShowRawKeys();

                    return {};
                }

                MapEntity_t Numeric;

                if ( !Origins.empty() && Origins != OldOrigins )
                {
                    const auto Origin = ParseMatching( "origin", Origins, EntityOrigin );

                    if ( !Origin || !SetEntityOrigin( Numeric, *Origin ) )
                    {
                        ShowError( tr( "Origin requires three finite coordinates. Repeated origin keys must agree." ) );
                        ShowRawKeys();

                        return {};
                    }
                }

                if ( Flags != OldFlags )
                {
                    const auto Mask = Flags.empty() ? std::optional<std::uint32_t>{ 0 }
                                                    : ParseMatching( "spawnflags", Flags, EntitySpawnFlags );

                    if ( !Mask )
                    {
                        ShowError( tr( "Spawnflags requires a 32-bit integer. Repeated spawnflags keys must agree." ) );
                        ShowRawKeys();

                        return {};
                    }

                    SetEntitySpawnFlags( Numeric, *Mask );
                }

                auto Replacement = m_Original;

                if ( m_pComments && m_pComments->toPlainText() != Text( m_Original.strEditorComments ) )
                {
                    Replacement.strEditorComments = m_pComments->toPlainText().toStdString();
                    const auto &strNotes = Replacement.strEditorComments;
                    const bool bInvalid = std::any_of( strNotes.begin(), strNotes.end(), []( unsigned char iCh )
                                                       {
                                                           return ( iCh < 32 && iCh != '\n' && iCh != '\t' ) || iCh == 127;
                                                       } );

                    if ( bInvalid || strNotes.size() > MAX_ENTITY_COMMENT_BYTES )
                    {
                        ShowError( bInvalid ? tr( "Remove control characters from the comment." ) : tr( "Shorten the comment to %1 UTF-8 bytes for RMF compatibility." ).arg( MAX_ENTITY_COMMENT_BYTES ) );
                        m_pTabs->setCurrentIndex( 0 );
                        m_pComments->setFocus();

                        return {};
                    }
                }

                if ( bRemoveOrigin )
                    Replacement.RMFOrigin.reset();
                else if ( Numeric.RMFOrigin )
                    Replacement.RMFOrigin = Numeric.RMFOrigin;

                if ( Numeric.RMFSpawnFlags )
                    Replacement.RMFSpawnFlags = Numeric.RMFSpawnFlags;

                Replacement.strClassName = std::move( strNewClass );
                Replacement.Properties = Properties;

                if ( Replacement.strClassName != m_Original.strClassName )
                {
                    if ( auto strBrightness = MissingLightBrightness( Replacement ); !strBrightness.empty() )
                    {
                        if ( const auto *pNext = m_pCatalog ? m_pCatalog->Find( Replacement.strClassName ) : nullptr )
                        {
                            for ( const auto &Field : pNext->Properties )
                                if ( FoldedEntityName( Field.strKey ) == "_light" && Field.DefaultValue && !Field.DefaultValue->empty() )
                                    strBrightness = *Field.DefaultValue;
                        }

                        Replacement.Properties.emplace_back( "_light", strBrightness );
                    }
                }

                return Replacement;
            }

            QVBoxLayout *AddModernProperties( QVBoxLayout &Page, QHBoxLayout &Fields )
            {
                auto pKeyRow = new QHBoxLayout;
                auto pKeys = new QLabel( tr( "Keyvalues:" ) );
                pKeyRow->addWidget( pKeys );

                m_pCopy = new QToolButton;
                m_pCopy->setText( tr( "Copy" ) );
                m_pCopy->setObjectName( "EntityCopyValue" );
                m_pCopy->setToolTip( tr( "Copy the selected property's value" ) );
                pKeyRow->addWidget( m_pCopy );

                m_pPaste = new QToolButton;
                m_pPaste->setText( tr( "Paste" ) );
                m_pPaste->setObjectName( "EntityPasteValue" );
                m_pPaste->setToolTip( tr( "Paste a value into the selected property" ) );
                pKeyRow->addWidget( m_pPaste );
                pKeyRow->addStretch();
                Page.addLayout( pKeyRow );

                connect( m_pCopy, &QToolButton::clicked, this, [this]
                         {
                             if ( const auto pField = SelectedField() )
                             {
                                 QApplication::clipboard()->setText( DisplayedFieldValue( *pField, ReferenceKey( pField->strKey ) ) );
                             }
                         } );

                connect( m_pPaste, &QToolButton::clicked, this, [this]
                         {
                             const auto pField = SelectedField();
                             const auto strValue = QApplication::clipboard()->text();

                             if ( !pField || strValue.isNull() )
                                 return;

                             if ( std::any_of( strValue.cbegin(), strValue.cend(), []( QChar Ch )
                                               {
                                                   return ( Ch.unicode() < 32 && Ch != '\t' ) || Ch.unicode() == 127 || Ch == '"';
                                               } ) )
                             {
                                 ShowError( tr( "Paste a single property value without quotation marks." ) );
                                 return;
                             }

                             Write( pField->strKey, strValue.toStdString() );
                         } );

                m_pFieldTable = new QTreeWidget;
                m_pFieldTable->setObjectName( "EntityDefinedFields" );
                m_pFieldTable->setAccessibleName( tr( "Class-defined fields" ) );
                m_pFieldTable->setHeaderLabels( { tr( "Property Name" ), tr( "Value" ) } );
                m_pFieldTable->setRootIsDecorated( false );
                m_pFieldTable->setUniformRowHeights( true );
                m_pFieldTable->setItemDelegate( new CPropertyGridDelegate( m_pFieldTable ) );
                m_pFieldTable->setColumnWidth( 0, 196 );
                m_pFieldTable->setIconSize( QSize( 36, 12 ) );
                m_pFieldTable->header()->setSectionsMovable( false );
                pKeys->setBuddy( m_pFieldTable );
                Fields.setContentsMargins( 0, 0, 0, 0 );
                Fields.addWidget( m_pFieldTable );

                auto pColumns = new QHBoxLayout;
                pColumns->addWidget( m_pPropertyPages, 3 );
                auto pDetails = new QVBoxLayout;
                pColumns->addLayout( pDetails, 2 );
                Page.addLayout( pColumns, 1 );

                m_pFieldEditor = new QWidget;
                auto pEditor = new QVBoxLayout( m_pFieldEditor );
                pEditor->setContentsMargins( 0, 0, 0, 0 );
                pDetails->addWidget( m_pFieldEditor );

                m_pHelp = new QPlainTextEdit;
                m_pHelp->setObjectName( "EntityFieldHelp" );
                m_pHelp->setReadOnly( true );
                m_pHelp->setAccessibleName( tr( "Help" ) );
                pDetails->addWidget( new QLabel( tr( "Help" ) ) );
                pDetails->addWidget( m_pHelp, 3 );

                if ( !m_Shared )
                {
                    m_pComments = new QPlainTextEdit;
                    m_pComments->setObjectName( "EntityComments" );
                    m_pComments->setAccessibleName( tr( "Comments" ) );
                    m_pComments->setToolTip( tr( "Saved with the map, omitted from game exports. Up to %1 UTF-8 bytes." ).arg( MAX_ENTITY_COMMENT_BYTES ) );
                    m_pComments->setTabChangesFocus( true );
                    pDetails->addWidget( new QLabel( tr( "Comments" ) ) );
                    pDetails->addWidget( m_pComments, 2 );
                    m_pComments->setPlainText( Text( m_Original.strEditorComments ) );
                }

                return pEditor;
            }

            void ShowDefinitionHelp()
            {
                auto strHelp = ClassHelp();
                const int iRow = CurrentFieldRow();

                if ( m_bDefinitionActive && m_pSmart->isChecked() && iRow >= 0 && std::size_t( iRow ) < m_Defined.size() )
                {
                    const auto &Field = *m_Defined[iRow];
                    strHelp += "\n\n" + Text( Field.strLabel ) + " (" + Text( Field.strKey ) + ")";

                    if ( !Field.strDescription.empty() )
                        strHelp += "\n" + Text( Field.strDescription );

                    if ( Field.DefaultValue )
                        strHelp += tr( "\nDefault value - %1" ).arg( Text( *Field.DefaultValue ) );
                }

                QMessageBox Help( QMessageBox::Information, m_pClass->text(), strHelp, QMessageBox::Ok, this );
                Help.setTextFormat( Qt::PlainText );
                Help.exec();
            }

            QString ClassHelp() const
            {
                if ( !m_bDefinitionActive )
                    return tr( "No class definition is available. Use the raw keyvalues to edit this entity." );

                QStringList Lines;

                if ( !m_pDefinition->strTitle.empty() )
                    Lines.append( Text( m_pDefinition->strTitle ) );

                if ( !m_pDefinition->strDescription.empty() )
                    Lines.append( Text( m_pDefinition->strDescription ) );

                return Lines.isEmpty() ? tr( "No help is defined for this class." ) : Lines.join( "\n\n" );
            }

            int CurrentFieldRow() const
            {
                return m_bModern ? m_pFieldTable->currentIndex().row() : m_pFields->currentRow();
            }

            void AddFieldRow( const QString &strLabel )
            {
                if ( m_bModern )
                    new QTreeWidgetItem( m_pFieldTable, { strLabel } );
                else
                    m_pFields->addItem( strLabel );
            }

            void RefreshFieldHelp( const FGDProperty_t *pField, bool bSchedule )
            {
                const bool bSmart = m_pSmart->isChecked();
                m_pFieldEditor->setVisible( bSmart );
                m_pCopy->setVisible( bSmart );
                m_pPaste->setVisible( bSmart );
                m_pCopy->setEnabled( pField && !m_pModel->IsMixed( ReferenceKey( pField->strKey ) ) );
                m_pPaste->setEnabled( pField && ( !m_Shared || SharedEntityKeyEditable( pField->strKey ) ) );

                QStringList Lines;

                if ( bSmart && pField )
                {
                    Lines.append( tr( "%1 (%2)" ).arg( Text( pField->strKey ), Text( pField->strType ) ) );

                    if ( !pField->strDescription.empty() )
                        Lines.append( Text( pField->strDescription ) );

                    if ( pField->DefaultValue )
                        Lines.append( tr( "Default value - %1" ).arg( Text( *pField->DefaultValue ) ) );
                }
                else if ( bSmart && bSchedule )
                {
                    Lines.append( tr( "Add each target and the delay in seconds before it fires." ) );
                }
                else
                {
                    Lines.append( ClassHelp() );
                }

                const auto strHelp = Lines.join( "\n\n" );

                if ( m_pHelp->toPlainText() != strHelp )
                    m_pHelp->setPlainText( strHelp );
            }

            void RefreshModernValues()
            {
                for ( int iRow = 0; iRow < int( m_Defined.size() ); ++iRow )
                {
                    auto pRow = m_pFieldTable->topLevelItem( iRow );
                    const auto &Field = *m_Defined[iRow];
                    const auto strKey = ReferenceKey( Field.strKey );
                    const bool bMixed = m_pModel->IsMixed( strKey );
                    const auto strValue = DisplayedFieldValue( Field, strKey );
                    const auto strDefault = Field.DefaultValue ? Text( *Field.DefaultValue ) : QString{};
                    const bool bChanged = !bMixed && strValue != strDefault;
                    const QBrush Background = bChanged ? QBrush( QColor( 55, 110, 255, 34 ) ) : QBrush{};
                    pRow->setBackground( 0, Background );
                    pRow->setBackground( 1, Background );
                    pRow->setToolTip( 0, Text( Field.strKey ) );

                    if ( bMixed )
                    {
                        pRow->setText( 1, tr( "Multiple values" ) );
                        pRow->setIcon( 1, {} );
                        pRow->setToolTip( 1, {} );
                        continue;
                    }

                    auto strLabel = strValue;

                    for ( const auto &Choice : Field.Choices )
                    {
                        if ( Text( Choice.strValue ) == strValue )
                        {
                            strLabel = Text( Choice.strLabel );
                            break;
                        }
                    }

                    pRow->setText( 1, strLabel );
                    pRow->setToolTip( 1, strValue );

                    if ( IsEntityColor( Field ) )
                    {
                        if ( strValue.isEmpty() )
                        {
                            pRow->setIcon( 1, {} );
                            continue;
                        }

                        QPixmap Swatch( m_pFieldTable->iconSize() );
                        Swatch.fill( FieldColor( Field, strValue ) );
                        QPainter Painter( &Swatch );
                        Painter.setPen( m_pFieldTable->palette().color( QPalette::Text ) );
                        Painter.drawRect( Swatch.rect().adjusted( 0, 0, -1, -1 ) );
                        Painter.end();
                        pRow->setIcon( 1, Swatch );
                    }
                }
            }

            void AddPropertiesTab()
            {
                auto pPage = new QWidget;
                auto pLayout = new QVBoxLayout( pPage );
                auto pHeading = new QGridLayout;
                QWidget *pClassControl{};

                if ( !m_bWorld && !m_Shared )
                {
                    auto pClasses = new QComboBox;
                    pClasses->setObjectName( m_Brush ? "BrushEntityClasses" : "PointEntityClasses" );
                    pClasses->setEditable( true );

                    if ( m_Brush )
                    {
                        pClasses->addItems( m_Brush->Classes );
                    }
                    else if ( m_pCatalog )
                    {
                        const auto Kind = m_Original.IsPoint() ? FGDClassKind::Point : FGDClassKind::Solid;

                        for ( const auto &Definition : m_pCatalog->Classes )
                            if ( Definition.KindValue == Kind && FoldedEntityName( Definition.strName ) != "worldspawn" )
                                pClasses->addItem( Text( Definition.strName ) );
                    }

                    EnableEntityClassSearch( *pClasses, [this]
                                             {
                                                 ApplyClassFromEditor();
                                             } );
                    pClasses->setCurrentText( Text( m_Original.strClassName ) );
                    m_pClass = pClasses->lineEdit();
                    pClassControl = pClasses;

                    if ( m_Brush )
                    {
                        connect( pClasses, &QComboBox::activated, this, [this]
                                 {
                                     ChangeBrushClass();
                                 } );
                        connect( m_pClass, &QLineEdit::editingFinished, this, [this]
                                 {
                                     ChangeBrushClass();
                                 } );
                    }
                }
                else
                {
                    m_pClass = new QLineEdit( Text( m_Original.strClassName ) );
                    pClassControl = m_pClass;
                }

                m_pClass->setObjectName( "EntityClass" );
                m_pClass->setReadOnly( m_bWorld || m_Shared );

                auto pClassLabel = new QLabel( m_bModern ? tr( "Class:" ) : tr( "Class" ) );
                pClassLabel->setBuddy( m_pClass );
                pHeading->addWidget( pClassLabel, 0, 0 );
                pHeading->addWidget( pClassControl, 1, 0 );
                pHeading->setColumnStretch( m_bModern ? 1 : 0, 1 );

                if ( m_bModern )
                {
                    pClassControl->setFixedWidth( 196 );
                    auto pSwitch = new QPushButton( tr( "SmartEdit" ) );
                    pSwitch->setCheckable( true );
                    pSwitch->setAutoDefault( false );
                    m_pSmart = pSwitch;

                    auto pHelp = new QPushButton( tr( "Help" ) );
                    pHelp->setAutoDefault( false );
                    pHelp->setObjectName( "EntityClassHelp" );
                    connect( pHelp, &QPushButton::clicked, this, &CEntityPropertiesDialog::ShowDefinitionHelp );

                    auto pTools = new QHBoxLayout;
                    pTools->addStretch();
                    pTools->addWidget( pSwitch );
                    pTools->addWidget( pHelp );
                    pHeading->addLayout( pTools, 1, 1 );
                }
                else
                {
                    m_pSmart = new QCheckBox( tr( "SmartEdit" ) );
                    pHeading->addWidget( m_pSmart, 1, 1 );
                }

                m_pSmart->setObjectName( "EntitySmartEdit" );

                AddAngleControls( *pHeading );

                pLayout->addLayout( pHeading );

                m_pPropertyPages = new QStackedWidget;
                m_pTabs->addTab( pPage, tr( "Class Info" ) );

                auto pDefined = new QWidget;
                auto pDefinedLayout = new QHBoxLayout( pDefined );
                QVBoxLayout *pValueLayout{};

                if ( m_bModern )
                {
                    pValueLayout = AddModernProperties( *pLayout, *pDefinedLayout );
                }
                else
                {
                    pLayout->addWidget( m_pPropertyPages, 1 );
                    m_pFields = new QListWidget;
                    m_pFields->setObjectName( "EntityDefinedFields" );
                    m_pFields->setAccessibleName( tr( "Class-defined fields" ) );
                    pDefinedLayout->addWidget( m_pFields, 1 );

                    pValueLayout = new QVBoxLayout;
                    pDefinedLayout->addLayout( pValueLayout, 2 );
                    m_pDescription = new QLabel;
                    m_pDescription->setTextFormat( Qt::PlainText );
                    m_pDescription->setWordWrap( true );
                    pValueLayout->addWidget( m_pDescription );
                }

                auto pValueRow = new QHBoxLayout;
                m_pValuePages = new QStackedWidget;
                m_pValuePages->setSizePolicy( QSizePolicy::Expanding, QSizePolicy::Fixed );

                m_pValue = new QLineEdit;
                m_pTargetSuggestions = AttachTargetCompleter( *m_pValue, {} );
                m_pValue->installEventFilter( this );
                PadEditorValue( *m_pValue );
                m_pValue->setSizePolicy( QSizePolicy::Expanding, QSizePolicy::Fixed );
                m_pValue->setObjectName( "EntityFieldValue" );
                m_pValue->setMaxLength( std::numeric_limits<int>::max() );
                m_pValue->setAccessibleName( tr( "Property value" ) );

                m_pChoices = new QComboBox;
                m_pChoices->setSizePolicy( QSizePolicy::Expanding, QSizePolicy::Fixed );
                m_pChoices->setObjectName( "EntityFieldChoices" );
                m_pChoices->setAccessibleName( tr( "Property choices" ) );
                m_pChoices->setSizeAdjustPolicy( QComboBox::AdjustToMinimumContentsLengthWithIcon );
                m_pChoices->setMinimumContentsLength( 12 );

                m_pValuePages->addWidget( m_pValue );
                m_pValuePages->addWidget( m_pChoices );

                if ( m_bWorld && m_Profile )
                {
                    m_pSkyChoices = new QComboBox;
                    m_pSkyChoices->setObjectName( "MapSkybox" );
                    m_pSkyChoices->setAccessibleName( tr( "Skybox" ) );
                    m_pSkyChoices->setEditable( true );
                    m_pSkyChoices->setInsertPolicy( QComboBox::NoInsert );
                    m_pSkyChoices->setIconSize( { 28, 28 } );
                    m_pValuePages->addWidget( m_pSkyChoices );
                    connect( m_pSkyChoices, &QComboBox::activated, this, [this]
                             {
                                 Write( "skyname", m_pSkyChoices->currentText().toStdString() );
                             } );
                    connect( m_pSkyChoices->lineEdit(), &QLineEdit::editingFinished, this, [this]
                             {
                                 if ( m_pSkyChoices->lineEdit()->isModified() )
                                 {
                                     m_pSkyChoices->lineEdit()->setModified( false );
                                     Write( "skyname", m_pSkyChoices->currentText().trimmed().toStdString() );
                                 }
                             } );
                }

                pValueRow->addWidget( m_pValuePages, 1 );

                m_pBrowse = new QPushButton( tr( "Browse…" ) );
                m_pBrowse->setObjectName( "EntityBrowseAsset" );
                m_pBrowse->setAutoDefault( false );

                m_pColorButton = new QPushButton( m_bModern ? tr( "Pick color" ) : tr( "Choose color…" ) );
                m_pColorButton->setObjectName( "EntityChooseColor" );
                m_pColorButton->setAutoDefault( false );
                m_pColorButton->hide();

                if ( !m_bModern )
                {
                    pValueRow->addWidget( m_pBrowse );
                    pValueRow->addWidget( m_pColorButton );
                }

                connect( m_pColorButton, &QPushButton::clicked, this, [this]
                         {
                             if ( const auto *pField = SelectedField() )
                                 PickColor( *pField );
                         } );

                pValueLayout->addLayout( pValueRow );

                if ( m_bModern )
                {
                    pValueLayout->addWidget( m_pBrowse, 0, Qt::AlignLeft );
                    pValueLayout->addWidget( m_pColorButton, 0, Qt::AlignLeft );
                }

                m_pInlineSound = new QVBoxLayout;
                pValueLayout->addLayout( m_pInlineSound );

                m_pSchedulePanel = new QWidget;

                auto pScheduleLayout = new QVBoxLayout( m_pSchedulePanel );
                pScheduleLayout->setContentsMargins( 0, 0, 0, 0 );

                m_pScheduleTable = new QTableView;
                m_pScheduleTable->setObjectName( "ManagerTargets" );
                m_pScheduleTable->setItemDelegateForColumn( 0, new CRawPropertyEditor( m_pScheduleTable, [this]( QLineEdit &Field, const QModelIndex & )
                                                                                       {
                                                                                           AttachTargetCompleter( Field, TargetNames() );
                                                                                       } ) );
                m_pScheduleTable->setSelectionBehavior( QAbstractItemView::SelectRows );
                m_pScheduleTable->setSelectionMode( QAbstractItemView::SingleSelection );
                pScheduleLayout->addWidget( m_pScheduleTable );

                auto pScheduleButtons = new QHBoxLayout;
                auto pAddTarget = new QPushButton( tr( "Add target" ) );
                pAddTarget->setObjectName( "ManagerAddTarget" );

                m_pRemoveTarget = new QPushButton( tr( "Remove target" ) );
                m_pRemoveTarget->setObjectName( "ManagerRemoveTarget" );

                for ( auto pButton : { pAddTarget, m_pRemoveTarget } )
                {
                    pButton->setAutoDefault( false );
                    pScheduleButtons->addWidget( pButton );
                }

                pScheduleButtons->addStretch();
                pScheduleLayout->addLayout( pScheduleButtons );
                pValueLayout->addWidget( m_pSchedulePanel, 1 );
                connect( pAddTarget, &QPushButton::clicked, this, [this]
                         {
                             if ( !m_pModel->Append( {}, "0" ) )
                             {
                                 ShowError( tr( "This entity has reached the key limit." ) );

                                 return;
                             }

                             const auto Idx = m_pSchedule->mapFromSource( m_pModel->index( m_pModel->rowCount() - 1, 0 ) );
                             m_pScheduleTable->setCurrentIndex( Idx );
                             m_pScheduleTable->edit( Idx );
                         } );
                connect( m_pRemoveTarget, &QPushButton::clicked, this, [this]
                         {
                             const auto Idx = m_pSchedule->mapToSource( m_pScheduleTable->currentIndex() );

                             if ( Idx.isValid() )
                                 m_pModel->Remove( Idx.row() );
                         } );

                auto pReferences = new QHBoxLayout;
                m_pMark = new QPushButton( tr( "Mark" ) );
                m_pMark->setObjectName( "EntityMarkTarget" );

                m_pGo = new QPushButton( tr( "Mark and Go To" ) );
                m_pGo->setObjectName( "EntityGoToTarget" );

                m_pPick = new QPushButton;
                m_pPick->setObjectName( "EntityPickTarget" );
                m_pPick->setAccessibleName( tr( "Pick entity" ) );

                m_pPick->setIcon( EntityPickerPixmap( devicePixelRatioF() ) );
                m_pPick->setFixedWidth( m_pPick->sizeHint().height() + 4 );
                m_pPick->setToolTip( tr( "Pick an entity in a map view to copy its name" ) );

                for ( auto pButton : { m_pMark, m_pGo, m_pPick } )
                {
                    pButton->setAutoDefault( false );
                    pReferences->addWidget( pButton );
                }

                pReferences->addStretch();
                pValueLayout->addLayout( pReferences );
                connect( m_pMark, &QPushButton::clicked, this, [this]
                         {
                             MarkTargets( false );
                         } );
                connect( m_pGo, &QPushButton::clicked, this, [this]
                         {
                             MarkTargets( true );
                         } );
                connect( m_pPick, &QPushButton::clicked, this, [this]
                         {
                             BeginTargetPick();
                         } );

                m_pSoundPanel = new QWidget;

                auto pSoundRow = new QHBoxLayout( m_pSoundPanel );
                pSoundRow->setContentsMargins( 0, 0, 0, 0 );

                m_pSoundPlay = new QPushButton( tr( "Play" ) );
                m_pSoundPlay->setObjectName( "EntitySoundPlay" );

                m_pSoundStop = new QPushButton( tr( "Stop" ) );
                m_pSoundStop->setObjectName( "EntitySoundStop" );

                for ( auto pButton : { m_pSoundPlay, m_pSoundStop } )
                {
                    pButton->setAutoDefault( false );
                    pSoundRow->addWidget( pButton );
                }

                m_pInlineSound->addWidget( m_pSoundPanel );

                m_pSoundStatus = new QLabel;
                m_pSoundStatus->setObjectName( "EntitySoundStatus" );
                m_pSoundStatus->setTextFormat( Qt::PlainText );
                m_pSoundStatus->setWordWrap( true );
                pSoundRow->addWidget( m_pSoundStatus, 1 );

                if ( !m_bModern )
                {
                    m_pDefault = new QLabel;
                    m_pDefault->setObjectName( "EntityFieldDefault" );
                    m_pDefault->setTextFormat( Qt::PlainText );
                    m_pDefault->setWordWrap( true );
                    pValueLayout->addWidget( m_pDefault );
                    pValueLayout->addStretch();
                }

                m_pPropertyPages->addWidget( pDefined );

                auto pRaw = new QWidget;
                auto pRawLayout = new QVBoxLayout( pRaw );

                if ( m_bModern )
                    pRawLayout->setContentsMargins( 0, 0, 0, 0 );

                m_pKeys = new QTableView;
                m_pKeys->setObjectName( "EntityKeys" );
                m_pKeys->setModel( m_pModel );
                m_pKeys->setItemDelegate( new CRawPropertyEditor( m_pKeys, [this]( QLineEdit &Field, const QModelIndex &Index )
                                                                  {
                                                                      const auto strKey = Index.siblingAtColumn( 0 ).data().toString().toStdString();

                                                                      if ( ( Index.column() == 1 && LinkRole( m_Original, strKey ) == EntityLinkRole::Target ) ||
                                                                           ( Index.column() == 0 && ManagerTargetName( m_Original, strKey, m_pDefinition ) ) )
                                                                          AttachTargetCompleter( Field, TargetNames() );
                                                                  } ) );
                m_pKeys->setSelectionBehavior( QAbstractItemView::SelectRows );
                m_pKeys->setSelectionMode( QAbstractItemView::ExtendedSelection );
                m_pKeys->horizontalHeader()->setStretchLastSection( true );
                m_pKeys->horizontalHeader()->resizeSection( 0, 200 );
                pRawLayout->addWidget( m_pKeys, 1 );

                auto pCommands = new QHBoxLayout;
                auto pAdd = new QPushButton( tr( "Add key" ) );
                pAdd->setObjectName( "EntityAddKey" );
                pAdd->setAutoDefault( false );
                pAdd->setVisible( !m_Shared );
                pCommands->addWidget( pAdd );

                auto pRemove = new QPushButton( tr( "Remove key" ) );
                pRemove->setObjectName( "EntityRemoveKey" );
                pRemove->setAutoDefault( false );
                pRemove->setEnabled( false );
                pRemove->setVisible( !m_Shared );
                pCommands->addWidget( pRemove );

                m_pRawColorButton = new QPushButton( tr( "Choose color…" ) );
                m_pRawColorButton->setObjectName( "EntityRawChooseColor" );
                m_pRawColorButton->setAutoDefault( false );
                m_pRawColorButton->hide();
                pCommands->addWidget( m_pRawColorButton );
                connect( m_pRawColorButton, &QPushButton::clicked, this, [this]
                         {
                             if ( const auto Field = RawColorField() )
                                 PickColor( *Field );
                         } );

                pCommands->addStretch();
                pRawLayout->addLayout( pCommands );
                m_pRawSound = new QVBoxLayout;
                pRawLayout->addLayout( m_pRawSound );
                m_pPropertyPages->addWidget( pRaw );

                connect( m_pSmart, &QAbstractButton::toggled, this, [this]( bool bTyped )
                         {
                             m_pPropertyPages->setCurrentIndex( bTyped ? 0 : 1 );
                             m_Audition.Stop();
                             m_pSoundStatus->clear();

                             RefreshSoundControls();

                             if ( m_bModern )
                                 RefreshDefinedField();
                         } );

                const auto fnFieldChanged = [this]
                {
                    RefreshSoundControls();
                    RefreshDefinedField();
                };

                if ( m_bModern )
                {
                    connect( m_pFieldTable, &QTreeWidget::currentItemChanged, this, fnFieldChanged );
                    connect( m_pFieldTable, &QTreeWidget::itemDoubleClicked, this, [this]
                             {
                                 auto pEditor = m_pValuePages->currentWidget();

                                 if ( !pEditor->isVisible() || !pEditor->isEnabled() )
                                     return;

                                 pEditor->setFocus( Qt::MouseFocusReason );

                                 if ( auto pCombo = qobject_cast<QComboBox *>( pEditor ) )
                                 {
                                     QTimer::singleShot( 0, pCombo, [pCombo]
                                                         {
                                                             if ( pCombo->isVisible() && pCombo->isEnabled() )
                                                                 pCombo->showPopup();
                                                         } );
                                 }
                                 else
                                 {
                                     m_pValue->selectAll();
                                 }
                             } );
                }
                else
                    connect( m_pFields, &QListWidget::currentRowChanged, this, fnFieldChanged );

                connect( m_pValue, &QLineEdit::textChanged, this, [this]( const QString &strValue )
                         {
                             if ( const auto *pField = SelectedField() )
                                 Write( pField->strKey, strValue.toStdString() );
                         } );
                connect( m_pChoices, &QComboBox::activated, this, [this]( int iIndex )
                         {
                             const auto Value = m_pChoices->itemData( iIndex );

                             if ( const auto *pField = SelectedField(); pField && Value.isValid() )
                                 Write( pField->strKey, Value.toByteArray().toStdString() );
                         } );
                connect( m_pBrowse, &QPushButton::clicked, this, [this]
                         {
                             BrowseAsset();
                         } );
                connect( m_pSoundPlay, &QPushButton::clicked, this, [this]
                         {
                             if ( const auto *pField = AuditionField(); pField && m_Profile )
                                 m_Audition.Play( SoundFilesForKey( *m_Profile, DisplayedFieldValue( *pField ), SoundBinding( *pField ) ) );
                         } );
                connect( m_pSoundStop, &QPushButton::clicked, this, [this]
                         {
                             m_Audition.Stop();
                         } );
                connect( pAdd, &QPushButton::clicked, this, [this]
                         {
                             if ( !m_pModel->Append() )
                             {
                                 ShowError( tr( "This entity has reached the key limit." ) );

                                 return;
                             }

                             const auto Row = m_pModel->index( m_pModel->rowCount() - 1, 0 );
                             m_pKeys->setCurrentIndex( Row );
                             m_pKeys->edit( Row );
                         } );
                connect( pRemove, &QPushButton::clicked, this, [this]
                         {
                             auto Rows = m_pKeys->selectionModel()->selectedRows();
                             std::ranges::sort( Rows, std::greater{}, []( const QModelIndex &IndexValue )
                                                {
                                                    return IndexValue.row();
                                                } );

                             for ( const auto &Row : Rows )
                                 m_pModel->Remove( Row.row() );
                         } );
                connect( m_pKeys->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this, pRemove]
                         {
                             pRemove->setEnabled( m_pKeys->selectionModel()->hasSelection() );
                             m_pRawColorButton->setVisible( RawColorField().has_value() );

                             if ( !m_pSmart->isChecked() )
                                 RefreshSoundControls();
                         } );
            }

            void AddFlagsTab()
            {
                auto pPage = new QWidget;
                auto pLayout = new QVBoxLayout( pPage );
                m_pFlagStatus = new QLabel;
                m_pFlagStatus->setObjectName( "EntityFlagStatus" );
                m_pFlagStatus->setWordWrap( true );
                pLayout->addWidget( m_pFlagStatus );
                m_pAttenuation = new QLabel;
                m_pAttenuation->setObjectName( "AmbientAttenuation" );
                m_pAttenuation->setWordWrap( true );
                pLayout->addWidget( m_pAttenuation );
                m_pClearFlags = new QPushButton( tr( "Clear All Flags" ) );
                m_pClearFlags->setObjectName( "ClearAllFlags" );
                m_pClearFlags->setToolTip( tr( "Clear flags defined by the active FGD. Unlisted bits are preserved." ) );
                pLayout->addWidget( m_pClearFlags, 0, Qt::AlignLeft );
                connect( m_pClearFlags, &QPushButton::clicked, this, [this]
                         {
                             std::uint32_t iKnown = 0;

                             for ( const auto &Entry : m_FlagEditors )
                                 iKnown |= Entry.first->iBit;

                             if ( m_Shared )
                             {
                                 m_iFlagsToClear = iKnown;
                                 RefreshValues();
                             }
                             else if ( const auto Mask = DisplayedFlags() )
                             {
                                 MapEntity_t Value;
                                 Value.Properties.emplace_back( "spawnflags", "" );
                                 SetEntitySpawnFlags( Value, *Mask & ~iKnown );
                                 Write( "spawnflags", Value.Properties.front().second, true );
                             }
                         } );

                auto pScroll = new QScrollArea;
                pScroll->setWidgetResizable( true );

                m_pFlagPanel = new QWidget;

                m_pFlags = new QVBoxLayout( m_pFlagPanel );
                PopulateFlags();
                pScroll->setWidget( m_pFlagPanel );
                pLayout->addWidget( pScroll, 1 );
                m_pTabs->addTab( pPage, tr( "Flags" ) );
            }

            void PopulateFlags()
            {
                if ( m_pDefinition )
                    for ( const auto &Field : m_pDefinition->Properties )
                    {
                        if ( Text( Field.strKey ).compare( "spawnflags", Qt::CaseInsensitive ) != 0 )
                            continue;

                        for ( const auto &Flag : Field.Flags )
                        {
                            auto pToggle = new QCheckBox( Text( Flag.strLabel ) );
                            pToggle->setObjectName( QStringLiteral( "EntityFlag%1" ).arg( Flag.iBit ) );

                            const auto strMask = QStringLiteral( "%1 (0x%2)" ).arg( Flag.iBit ).arg( Flag.iBit, 8, 16, QLatin1Char( '0' ) );
                            auto strTip = Text( Flag.strDescription ).toHtmlEscaped();

                            if ( !strTip.isEmpty() )
                                strTip += "<br>";

                            pToggle->setToolTip( "<qt>" + strTip + strMask + "</qt>" );

                            m_pFlags->addWidget( pToggle );
                            m_FlagEditors.push_back( { &Flag, pToggle } );
                            connect( pToggle, &QCheckBox::toggled, this, [this, iBit = Flag.iBit]( bool bChecked )
                                     {
                                         if ( auto Mask = DisplayedFlags() )
                                         {
                                             MapEntity_t Value;
                                             Value.Properties.emplace_back( "spawnflags", "" );
                                             SetEntitySpawnFlags( Value, bChecked ? ( *Mask | iBit ) : ( *Mask & ~iBit ) );
                                             Write( "spawnflags", Value.Properties.front().second, true );
                                         }
                                     } );
                        }
                    }

                m_pFlags->addStretch();
            }

            void ChangeBrushClass()
            {
                const auto strName = m_pClass->text().trimmed();
                const auto *pDefinition = m_pCatalog ? m_pCatalog->Find( strName.toStdString() ) : nullptr;

                if ( strName.isEmpty() || strName.compare( Text( m_Original.strClassName ), Qt::CaseInsensitive ) == 0 ||
                     strName.compare( "worldspawn", Qt::CaseInsensitive ) == 0 || ( pDefinition && pDefinition->KindValue != FGDClassKind::Solid ) )
                    return;

                if ( !m_bUseBrushClassDefaults )
                {
                    m_Original.strClassName = strName.toStdString();
                    RefreshDefinition();

                    return;
                }

                const auto *pStored = m_Target.Document.FindEntity( m_Original.ID );

                if ( pStored && strName.compare( Text( pStored->strClassName ), Qt::CaseInsensitive ) == 0 )
                {
                    LoadEntity( *pStored, true );

                    return;
                }

                auto Defaults = m_Brush->fnDefaults( strName );
                m_Original.strClassName = std::move( Defaults.strClassName );
                m_Original.Properties = std::move( Defaults.Properties );
                m_Original.RMFSpawnFlags = Defaults.RMFSpawnFlags;
                m_pModel->ResetProperties( m_Original.Properties );
                RefreshDefinition();
            }

            void RefreshDefinition()
            {
                const auto *pDefinition = m_pCatalog ? m_pCatalog->Find( m_Original.strClassName ) : nullptr;

                if ( m_pDefinition != pDefinition )
                {
                    m_pDefinition = pDefinition;
                    m_FlagEditors.clear();

                    while ( auto pItem = m_pFlags->takeAt( 0 ) )
                    {
                        delete pItem->widget();
                        delete pItem;
                    }

                    PopulateFlags();
                    m_bClassInitialized = false;
                }

                UpdateClass();
            }

            void AddAngleControls( QGridLayout &Heading )
            {
                m_pAngle = new QComboBox;
                m_pAngle->setEditable( true );
                PadEditorValue( *m_pAngle->lineEdit() );
                m_pAngle->setInsertPolicy( QComboBox::NoInsert );
                m_pAngle->setCompleter( nullptr );
                m_pAngle->setObjectName( "EntityAngle" );
                m_pAngle->setAccessibleName( tr( "Yaw in degrees" ) );
                m_pAngle->setMinimumContentsLength( m_bModern ? 5 : 8 );

                for ( int iYaw = 0; iYaw < 360; iYaw += 45 )
                    m_pAngle->addItem( QString::number( iYaw ) );

                auto pLabel = new QLabel( tr( "Yaw" ) );
                pLabel->setBuddy( m_pAngle );
                m_pDial = new CYawDial;
                Heading.addWidget( pLabel, 0, 2 );
                Heading.addWidget( m_pAngle, 1, 2 );
                Heading.addWidget( m_pDial, 0, 3, 2, 1 );

                for ( int iComponent : { 0, 2 } )
                {
                    const QString strName = iComponent ? "Roll" : "Pitch";
                    const int iColumn = iComponent ? 6 : 4;
                    auto pNumber = new QLineEdit;
                    pNumber->setMaximumWidth( 76 );
                    pNumber->setObjectName( "Entity" + strName );
                    pNumber->setAccessibleName( strName );
                    auto pCaption = new QLabel( strName );
                    pCaption->setBuddy( pNumber );
                    auto pDial = new CYawDial;
                    pDial->setObjectName( "Entity" + strName + "Dial" );
                    pDial->setAccessibleName( strName + " dial" );
                    pDial->setToolTip( tr( "Set %1 in degrees" ).arg( strName.toLower() ) );
                    Heading.addWidget( pCaption, 0, iColumn );
                    Heading.addWidget( pNumber, 1, iColumn );
                    Heading.addWidget( pDial, 0, iColumn + 1, 2, 1 );
                    m_AngleLabels[iComponent] = pCaption;
                    m_AngleFields[iComponent] = pNumber;
                    m_AngleDials[iComponent] = pDial;
                    connect( pNumber, &QLineEdit::editingFinished, this, [this, iComponent]
                             {
                                 CommitComponent( iComponent );
                             } );
                    connect( pDial, &QAbstractSlider::actionTriggered, this, [this, pNumber, pDial, iComponent]
                             {
                                 const int iDegrees = pDial->sliderPosition();
                                 pNumber->setText( QString::number( iDegrees > 180 ? iDegrees - 360 : iDegrees ) );
                                 pNumber->setModified( true );
                                 CommitComponent( iComponent );
                             } );
                }

                m_pAngle->setVisible( !m_bWorld );
                m_pDial->setVisible( !m_bWorld );
                pLabel->setVisible( !m_bWorld );
                connect( m_pAngle, &QComboBox::activated, this, [this]
                         {
                             StoreAngle( m_pAngle->currentText() );
                         } );
                connect( m_pAngle->lineEdit(), &QLineEdit::editingFinished, this, [this]
                         {
                             CommitAngle();
                         } );
                connect( m_pDial, &QAbstractSlider::actionTriggered, this, [this]
                         {
                             StoreAngle( QString::number( m_pDial->sliderPosition() ) );
                         } );
            }

            const FGDProperty_t *AngleField( const QString &strName ) const
            {
                const auto Field = std::ranges::find_if( m_Defined, [&]( const FGDProperty_t *pItem )
                                                         {
                                                             return Text( pItem->strKey ).compare( strName, Qt::CaseInsensitive ) == 0;
                                                         } );

                return Field == m_Defined.end() ? nullptr : *Field;
            }

            std::string OrientationKey() const
            {
                std::optional<std::string> Scalar;
                std::optional<std::string> Vector;
                const auto &Properties = m_pModel->Properties();

                for ( auto It = Properties.rbegin(); It != Properties.rend(); ++It )
                {
                    const auto strKey = Text( It->first );

                    if ( !Vector && strKey.compare( "angles", Qt::CaseInsensitive ) == 0 )
                        Vector = It->first;

                    if ( !Scalar && strKey.compare( "angle", Qt::CaseInsensitive ) == 0 )
                        Scalar = It->first;
                }

                if ( Vector && ( !Scalar || !AngleVector( *Vector ).isEmpty() ) )
                    return *Vector;

                if ( Scalar )
                    return *Scalar;

                if ( const auto *pField = AngleField( "angles" ) )
                    return pField->strKey;

                if ( const auto *pField = AngleField( "angle" ) )
                    return pField->strKey;

                return "angle";
            }

            QString OrientationValue( const std::string &strKey, const QString &strFallback ) const
            {
                if ( const auto Value = m_pModel->Value( strKey ) )
                    return Text( *Value );

                return AngleDefault( strKey, strFallback );
            }

            QString AngleDefault( const std::string &strKey, const QString &strFallback ) const
            {
                const auto pField = AngleField( Text( strKey ) );

                return pField && pField->DefaultValue ? Text( *pField->DefaultValue ) : strFallback;
            }

            QStringList AngleVector( const std::string &strKey ) const
            {
                const QString strRaw = OrientationValue( strKey, "0 0 0" );
                const auto Parts = strRaw.simplified().split( ' ' );

                return ValidAngleParts( Parts ) ? Parts : QStringList{};
            }

            static bool ValidAngleParts( const QStringList &Parts )
            {
                if ( Parts.size() != 3 )
                    return false;

                for ( const auto &strPart : Parts )
                {
                    bool bOk;
                    const auto dblNumber = strPart.toDouble( &bOk );

                    if ( !bOk || !std::isfinite( dblNumber ) )
                        return false;
                }

                return true;
            }

            bool SeparatePitch() const
            {
                const auto strClass = FoldedEntityName( m_Original.strClassName );

                return ( strClass == "light_spot" || strClass == "light_environment" || strClass == "light" ) &&
                       ( AngleField( "pitch" ) || m_pModel->Value( "pitch" ) );
            }

            bool CommitComponent( int iComponent )
            {
                auto pField = m_AngleFields[iComponent];

                if ( !pField->isModified() || pField->isHidden() )
                    return true;

                const auto strInput = pField->text().trimmed();
                bool bOK;
                const double dblAngle = strInput.toDouble( &bOK );

                if ( !bOK || !std::isfinite( dblAngle ) || std::abs( dblAngle ) > 360 )
                {
                    ShowError( tr( "Enter a finite angle between -360 and 360 degrees." ) );

                    return false;
                }

                const bool bPitchKey = !iComponent && SeparatePitch();
                const auto strKey = bPitchKey ? std::string( "pitch" ) : OrientationKey();
                QString strValue = strInput;

                if ( !bPitchKey )
                {
                    if ( m_Shared )
                    {
                        m_SharedAngles[iComponent] = strInput;
                        pField->setModified( false );
                        RefreshAngle();

                        return true;
                    }

                    auto Parts = AngleVector( strKey );

                    if ( Parts.isEmpty() )
                    {
                        ShowError( tr( "Edit the angles property to supply a valid pitch, yaw and roll." ) );

                        return false;
                    }

                    Parts[iComponent] = strInput;
                    strValue = Parts.join( ' ' );
                }

                if ( !Write( strKey, strValue.toStdString() ) )
                    return false;

                pField->setModified( false );
                RefreshAngle();

                return true;
            }

            static const std::string &StoredAngleKey( const MapProperties &Properties, const std::string &strKey )
            {
                const auto strFolded = FoldedEntityName( strKey );

                for ( auto It = Properties.rbegin(); It != Properties.rend(); ++It )
                    if ( FoldedEntityName( It->first ) == strFolded )
                        return It->first;

                return strKey;
            }

            bool PrepareSharedAngles( std::map<EntityId, std::pair<std::string, std::string>> &Angles )
            {
                const auto strKey = OrientationKey();
                const bool bVector = FoldedEntityName( strKey ) == "angles";

                for ( auto ID : m_Target.Entities )
                {
                    const auto &Properties = m_Target.Document.FindEntity( ID )->Properties;
                    const auto &strStoredKey = StoredAngleKey( Properties, strKey );
                    const auto Values = KeyValues( Properties, strStoredKey );

                    if ( Values != KeyValues( m_Baseline.at( ID ).Properties, strStoredKey ) )
                        return Conflict();

                    QString strValue = m_SharedAngles[1];

                    if ( bVector )
                    {
                        const auto strSource = Values.empty() ? AngleDefault( strKey, "0 0 0" ) : Text( Values.back() );
                        auto Parts = strSource.simplified().split( ' ' );

                        if ( !ValidAngleParts( Parts ) )
                        {
                            ShowError( tr( "One selected entity has malformed angles. Edit it separately." ) );

                            return false;
                        }

                        for ( int i = 0; i < 3; ++i )
                            if ( !m_SharedAngles[i].isEmpty() )
                                Parts[i] = m_SharedAngles[i];

                        strValue = Parts.join( ' ' );
                    }

                    Angles.emplace( ID, std::make_pair( strStoredKey, strValue.toStdString() ) );
                }

                return true;
            }

            bool CommitAngle()
            {
                return !m_pAngle->lineEdit()->isModified() || StoreAngle( m_pAngle->currentText().trimmed() );
            }

            bool StoreAngle( const QString &strInput )
            {
                bool bOk;
                const double dblYaw = strInput.toDouble( &bOk );
                const auto strKey = OrientationKey();
                const bool bVector = Text( strKey ).compare( "angles", Qt::CaseInsensitive ) == 0;
                std::string strStored;

                if ( !bVector && ( strInput == tr( "Up" ) || strInput == "-1" ) )
                {
                    strStored = "-1";
                }
                else if ( !bVector && ( strInput == tr( "Down" ) || strInput == "-2" ) )
                {
                    strStored = "-2";
                }
                else if ( bOk && std::isfinite( dblYaw ) && dblYaw >= 0 && dblYaw <= 360 )
                {
                    strStored = QString::number( dblYaw, 'g', 15 ).toStdString();
                }
                else
                {
                    ShowError( tr( "Enter a yaw from 0 to 360 degrees or choose a direction from the list." ) );

                    return false;
                }

                if ( m_Shared )
                {
                    m_SharedAngles[1] = Text( strStored );
                    m_pAngle->lineEdit()->setModified( false );
                    RefreshAngle();

                    return true;
                }

                if ( bVector )
                {
                    auto Parts = AngleVector( strKey );

                    if ( Parts.isEmpty() )
                    {
                        ShowError( tr( "Edit the angles property to supply a valid pitch, yaw and roll." ) );

                        return false;
                    }

                    Parts[1] = QString::fromStdString( strStored );
                    strStored = Parts.join( ' ' ).toStdString();
                }

                if ( !Write( strKey, strStored ) )
                    return false;

                m_pAngle->lineEdit()->setModified( false );

                return true;
            }

            void RefreshAngle()
            {
                const auto strKey = OrientationKey();
                const bool bVector = Text( strKey ).compare( "angles", Qt::CaseInsensitive ) == 0;
                const QSignalBlocker Quiet( m_pAngle );
                const auto iUpIndex = m_pAngle->findText( tr( "Up" ) );

                if ( !bVector && iUpIndex == -1 )
                {
                    m_pAngle->addItem( tr( "Up" ) );
                    m_pAngle->addItem( tr( "Down" ) );
                }
                else if ( bVector && iUpIndex >= 0 )
                {
                    m_pAngle->removeItem( m_pAngle->findText( tr( "Down" ) ) );
                    m_pAngle->removeItem( iUpIndex );
                }

                auto Parts = bVector ? AngleVector( strKey ) : QStringList{ {}, OrientationValue( strKey, "0" ), {} };

                if ( m_Shared )
                {
                    bool bFirst = true;
                    bool bCompatible = true;

                    for ( auto ID : m_Target.Entities )
                    {
                        const auto pEntity = m_InspectedDocument.FindEntity( ID );

                        if ( !pEntity )
                            continue;

                        const auto Values = KeyValues( pEntity->Properties, StoredAngleKey( pEntity->Properties, strKey ) );
                        const auto strRaw = Values.empty() ? AngleDefault( strKey, bVector ? "0 0 0" : "0" ) : Text( Values.back() );
                        const auto Current = bVector ? strRaw.simplified().split( ' ' ) : QStringList{ {}, strRaw, {} };

                        if ( ( bVector && !ValidAngleParts( Current ) ) ||
                             !KeyValues( pEntity->Properties, StoredAngleKey( pEntity->Properties, bVector ? "angle" : "angles" ) ).empty() )
                        {
                            bCompatible = false;
                            break;
                        }

                        if ( bFirst )
                            Parts = Current;
                        else
                            for ( int i = 0; i < 3; ++i )
                                if ( Parts[i] != Current[i] )
                                    Parts[i].clear();

                        bFirst = false;
                    }

                    m_pAngle->setEnabled( bCompatible );
                    m_pDial->setEnabled( bCompatible );

                    for ( int i = 0; i < 3; ++i )
                        if ( !m_SharedAngles[i].isEmpty() && Parts.size() == 3 )
                            Parts[i] = m_SharedAngles[i];
                }

                for ( int i : { 0, 2 } )
                {
                    const bool bSeparate = !i && SeparatePitch();
                    const bool bShow = !m_bWorld && ( bVector || bSeparate );
                    auto pField = m_AngleFields[i];
                    m_AngleLabels[i]->setVisible( bShow );
                    pField->setVisible( bShow );
                    m_AngleDials[i]->setVisible( bShow );
                    pField->setEnabled( bSeparate || m_pAngle->isEnabled() );
                    m_AngleDials[i]->setEnabled( pField->isEnabled() );

                    if ( !bShow || pField->isModified() )
                        continue;

                    const auto strAngle = !bSeparate ? Parts.value( i ) : m_pModel->IsMixed( "pitch" ) ? QString{}
                                                                                                       : OrientationValue( "pitch", "0" );
                    bool bValid;
                    const auto dblAngle = strAngle.toDouble( &bValid );
                    pField->setText( strAngle );
                    pField->setPlaceholderText( m_Shared ? tr( "Mixed" ) : QString{} );
                    m_AngleDials[i]->Display( bValid && std::isfinite( dblAngle ) ? std::optional{ dblAngle } : std::nullopt );
                }

                if ( m_pAngle->lineEdit()->isModified() && m_pAngle->lineEdit()->hasFocus() )
                    return;

                QString strValue = Parts.value( 1 );
                bool bNumeric;
                const auto dblYaw = strValue.toDouble( &bNumeric );
                const bool bUp = !bVector && bNumeric && dblYaw == -1;
                const bool bDown = !bVector && bNumeric && dblYaw == -2;

                if ( bUp )
                    strValue = tr( "Up" );
                else if ( bDown )
                    strValue = tr( "Down" );

                const int iIndex = m_pAngle->findText( strValue );
                m_pAngle->setCurrentIndex( iIndex );

                if ( iIndex < 0 )
                    m_pAngle->setEditText( strValue );

                m_pAngle->lineEdit()->setModified( false );
                m_pDial->Display( bNumeric && std::isfinite( dblYaw ) && !bUp && !bDown ? std::optional{ dblYaw } : std::nullopt );
            }

            void UpdateClass()
            {
                if ( m_bModern )
                {
                    setWindowTitle( tr( "Object Properties: %1" ).arg( m_pClass->text().trimmed() ) );

                    if ( isVisible() && !isWindow() )
                        window()->setWindowTitle( windowTitle() );
                }

                const bool bAvailable = m_pDefinition && m_pClass->text().trimmed().compare( Text( m_pDefinition->strName ), Qt::CaseInsensitive ) == 0;

                if ( !m_bClassInitialized || m_bDefinitionActive != bAvailable )
                {
                    const QSignalBlocker Quiet( m_bModern ? static_cast<QObject *>( m_pFieldTable ) : m_pFields );

                    if ( m_bModern )
                        m_pFieldTable->clear();
                    else
                        m_pFields->clear();

                    m_Defined.clear();
                    m_bDefinitionActive = bAvailable;
                    m_bClassInitialized = true;

                    if ( bAvailable )
                        for ( const auto &Field : m_pDefinition->Properties )
                        {
                            const auto strKey = Text( Field.strKey ).toCaseFolded();

                            if ( strKey == "classname" || strKey == "spawnflags" )
                                continue;

                            m_Defined.push_back( &Field );
                            const QString strLabel = Text( Field.strLabel.empty() ? Field.strKey : Field.strLabel );
                            AddFieldRow( strLabel );
                        }

                    if ( m_pSkyChoices && !std::ranges::any_of( m_Defined, []( const FGDProperty_t *pField )
                                                                {
                                                                    return pField->strKey == "skyname";
                                                                } ) )
                    {
                        m_Defined.push_back( &m_SkyField );
                        AddFieldRow( Text( m_SkyField.strLabel ) );
                    }

                    const bool bSchedule = !m_Shared && FoldedEntityName( m_pClass->text().trimmed().toStdString() ) == "multi_manager";

                    if ( bSchedule )
                        AddFieldRow( tr( "Scheduled targets" ) );

                    const QSignalBlocker QuietSmart( m_pSmart );
                    const bool bCanEdit = !m_Defined.empty() || bSchedule;
                    m_pSmart->setEnabled( bCanEdit );
                    m_pSmart->setChecked( bCanEdit );
                    m_pPropertyPages->setCurrentIndex( bCanEdit ? 0 : 1 );

                    if ( m_bModern )
                        m_pFieldTable->setCurrentItem( m_pFieldTable->topLevelItem( 0 ) );
                    else
                        m_pFields->setCurrentRow( 0 );

                    m_Audition.Stop();
                    m_pSoundStatus->clear();
                    m_pFlagPanel->setVisible( bAvailable && !m_FlagEditors.empty() );
                }

                RefreshValues();
            }

            std::optional<FGDProperty_t> RawColorField() const
            {
                const auto Rows = m_pKeys->selectionModel()->selectedRows();

                if ( Rows.size() != 1 )
                    return {};

                const auto strKey = Rows.front().data().toString().toStdString();

                if ( m_bDefinitionActive )
                {
                    const auto Match = std::ranges::find( m_pDefinition->Properties, strKey, &FGDProperty_t::strKey );

                    if ( Match != m_pDefinition->Properties.end() && IsEntityColor( *Match ) )
                        return *Match;
                }

                if ( strKey == "rendercolor" || strKey == "_light" )
                    return FGDProperty_t{ strKey, "color255", strKey, "255 255 255" };

                return {};
            }

            const FGDProperty_t *SelectedField() const
            {
                const int iRow = CurrentFieldRow();

                return iRow >= 0 && iRow < int( m_Defined.size() ) ? m_Defined[iRow] : nullptr;
            }

            EntityLinkRole LinkRole( const MapEntity_t &Entity, std::string_view strKey )
            {
                return GetEntityLinkRole( Entity, strKey, [this]( const MapEntity_t &Owner, std::string_view strProperty )
                                          {
                                              return m_LinkDefinitions.Role( m_pCatalog, Owner.strClassName, strProperty );
                                          } );
            }

            std::string_view ReferenceKey( std::string_view strKey )
            {
                if ( LinkRole( m_Original, strKey ) != EntityLinkRole::None )
                {
                    const auto strFolded = FoldedEntityName( strKey );

                    for ( auto It = m_pModel->Properties().rbegin(); It != m_pModel->Properties().rend(); ++It )
                        if ( FoldedEntityName( It->first ) == strFolded )
                            return It->first;
                }

                return strKey;
            }

            std::set<std::string> EntityNames( const MapEntity_t &Entity, const MapProperties &Properties )
            {
                std::set<std::string> Names;

                for ( const auto &[strKey, strValue] : Properties )
                    if ( !strValue.empty() && LinkRole( Entity, strKey ) == EntityLinkRole::Name )
                        Names.insert( FoldedEntityName( strValue ) );

                return Names;
            }

            void RefreshNameCounts()
            {
                if ( !m_Target.fnNamedEntityCount && m_IndexedNames != m_Target.Document.Version() )
                {
                    m_IndexedNames = m_Target.Document.Version();
                    m_MapNameCounts.clear();

                    for ( const auto &[ID, pEntity] : m_Target.Document.Entities() )
                        for ( const auto &strName : EntityNames( *pEntity, pEntity->Properties ) )
                            ++m_MapNameCounts[strName];
                }

                m_DraftNameDelta.clear();
                const auto PendingNames = ReferencedPendingNames();
                const auto Edits = m_Shared ? m_pModel->SharedChanges() : MapProperties{};

                for ( const auto ID : m_Target.Entities )
                {
                    const auto *pEntity = m_Target.Document.FindEntity( ID );

                    if ( !pEntity )
                        continue;

                    auto Names = EntityNames( *pEntity, pEntity->Properties );

                    for ( const auto &strName : Names )
                        --m_DraftNameDelta[strName];

                    if ( m_Shared )
                    {
                        auto Proposed = *pEntity;

                        for ( const auto &[strKey, strValue] : Edits )
                            if ( LinkRole( *pEntity, strKey ) == EntityLinkRole::Name )
                                AssignEntityProperty( Proposed, strKey, strValue );

                        Names = EntityNames( Proposed, Proposed.Properties );
                    }
                    else
                    {
                        Names = EntityNames( m_Original, m_pModel->Properties() );
                    }

                    if ( const auto PendingValue = PendingNames.find( ID ); PendingValue != PendingNames.end() )
                        Names.insert( FoldedEntityName( PendingValue->second ) );

                    for ( const auto &strName : Names )
                        ++m_DraftNameDelta[strName];
                }

                for ( const auto &[ID, strValue] : PendingNames )
                    if ( !m_Target.Entities.contains( ID ) )
                        ++m_DraftNameDelta[FoldedEntityName( strValue )];

                m_pKeys->viewport()->update();
                m_pScheduleTable->viewport()->update();
            }

            bool AmbiguousName( std::string_view strLabel ) const
            {
                if ( strLabel.empty() )
                    return false;

                const auto strKey = FoldedEntityName( strLabel );
                const auto Count = m_MapNameCounts.find( strKey );
                const auto Delta = m_DraftNameDelta.find( strKey );
                const auto iSaved = m_Target.fnNamedEntityCount ? int( m_Target.fnNamedEntityCount( strKey ) ) : Count == m_MapNameCounts.end() ? 0
                                                                                                                                                : Count->second;

                return iSaved + ( Delta == m_DraftNameDelta.end() ? 0 : Delta->second ) > 1;
            }

            std::map<EntityId, std::string> ReferencedPendingNames()
            {
                if ( m_PendingTargetNames.empty() )
                    return {};

                std::set<std::string> Used;

                for ( const auto &[strKey, strValue] : m_pModel->Properties() )
                {
                    if ( const auto Receiver = ManagerTargetName( m_Original, strKey, m_pDefinition ) )
                        Used.insert( FoldedEntityName( *Receiver ) );
                    else if ( LinkRole( m_Original, strKey ) != EntityLinkRole::None )
                        Used.insert( FoldedEntityName( strValue ) );
                }

                auto Names = m_PendingTargetNames;
                std::erase_if( Names, [&]( const auto &Entry )
                               {
                                   return !Used.contains( FoldedEntityName( Entry.second ) );
                               } );

                return Names;
            }

            static QStringListModel *AttachTargetCompleter( QLineEdit &Field, const QStringList &Names )
            {
                auto pNames = new QStringListModel( Names, &Field );
                auto pCompleter = new QCompleter( pNames, &Field );
                pCompleter->setCaseSensitivity( Qt::CaseInsensitive );
                pCompleter->setFilterMode( Qt::MatchContains );
                Field.setCompleter( pCompleter );

                return pNames;
            }

            QStringList TargetNames()
            {
                QStringList Names;

                for ( const auto &[ID, pEntity] : m_Target.Document.Entities() )
                    for ( const auto &[strKey, strValue] : pEntity->Properties )
                        if ( !strValue.empty() && LinkRole( *pEntity, strKey ) == EntityLinkRole::Name )
                            Names.push_back( Text( strValue ) );

                for ( const auto &[ID, strName] : m_PendingTargetNames )
                    Names.push_back( Text( strName ) );

                Names.removeDuplicates();
                Names.sort( Qt::CaseInsensitive );

                return Names;
            }

            std::pair<EntityLinkRole, QString> CurrentReference()
            {
                if ( const auto *pField = SelectedField() )
                    return { LinkRole( m_Original, pField->strKey ), Text( m_pModel->Value( ReferenceKey( pField->strKey ) ).value_or( "" ) ) };

                if ( m_pSchedule && !m_pSchedulePanel->isHidden() )
                    return { EntityLinkRole::Target, m_pScheduleTable->currentIndex().siblingAtColumn( 0 ).data().toString() };

                return {};
            }

            void UpdateReferenceControls()
            {
                const auto [Role, strName] = CurrentReference();

                for ( auto pButton : { m_pMark, m_pGo } )
                {
                    pButton->setVisible( Role != EntityLinkRole::None && bool( m_Target.fnMarkEntities ) );
                    pButton->setEnabled( !strName.isEmpty() );
                }

                m_pPick->setVisible( Role != EntityLinkRole::None && bool( m_Target.fnPickEntity ) && !m_bWorld );
                m_pRemoveTarget->setEnabled( m_pScheduleTable->currentIndex().isValid() );
            }

            void MarkTargets( bool bCenter )
            {
                const auto [Role, strLabel] = CurrentReference();
                const auto strName = FoldedEntityName( strLabel.toStdString() );

                if ( Role == EntityLinkRole::None || strName.empty() )
                    return;

                std::set<EntityId> Matches;

                for ( const auto &[ID, pEntity] : m_Target.Document.Entities() )
                {
                    for ( const auto &[strKey, strValue] : pEntity->Properties )
                    {
                        const auto Field = LinkRole( *pEntity, strKey );
                        const auto Manager = Role == EntityLinkRole::Name ? ManagerTargetName( *pEntity, strKey, m_LinkDefinitions.Definition( m_pCatalog, pEntity->strClassName ) ) : std::nullopt;

                        if ( ( Field != EntityLinkRole::None && Field != Role && FoldedEntityName( strValue ) == strName ) ||
                             ( Manager && FoldedEntityName( *Manager ) == strName ) )
                        {
                            Matches.insert( ID );

                            break;
                        }
                    }
                }

                if ( Role == EntityLinkRole::Target )
                    for ( const auto &[ID, strPending] : m_PendingTargetNames )
                        if ( FoldedEntityName( strPending ) == strName && m_Target.Document.FindEntity( ID ) )
                            Matches.insert( ID );

                if ( Matches.empty() )
                    ShowError( tr( "No matching entity in this map." ) );
                else
                    m_Target.fnMarkEntities( Matches, bCenter );
            }

            void BeginTargetPick()
            {
                const auto *pField = SelectedField();
                const auto strKey = pField ? pField->strKey : std::string{};
                const QPersistentModelIndex Row = m_pScheduleTable->currentIndex().siblingAtColumn( 0 );

                if ( !pField && !m_pSchedule )
                    return;

                m_Target.fnPickEntity( *m_pPick, [this, strKey, Row]( EntityId Picked )
                                       {
                                           const auto *pEntity = m_Target.Document.FindEntity( Picked );

                                           if ( !pEntity || !TargetsExist() )
                                               return;

                                           auto strName = LinkRole( *pEntity, strKey ) == EntityLinkRole::Name ? std::string( EntityProperty( *pEntity, strKey ) ) : std::string{};

                                           if ( strName.empty() )
                                               strName = EntityProperty( *pEntity, "targetname" );

                                           if ( strName.empty() )
                                           {
                                               for ( const auto &[strField, strValue] : pEntity->Properties )
                                                   if ( !strValue.empty() && LinkRole( *pEntity, strField ) == EntityLinkRole::Name )
                                                   {
                                                       strName = strValue;

                                                       break;
                                                   }
                                           }

                                           const bool bUnnamed = strName.empty();

                                           if ( bUnnamed )
                                           {
                                               if ( const auto Found = m_PendingTargetNames.find( Picked ); Found != m_PendingTargetNames.end() )
                                               {
                                                   strName = Found->second;
                                               }
                                               else
                                               {
                                                   auto Reserved = ReservedEntityNames( m_Target.Document );

                                                   for ( const auto &[ID, strPending] : m_PendingTargetNames )
                                                       Reserved.insert( FoldedEntityName( strPending ) );

                                                   const auto strSuggestion = CEntityNameAllocator( std::move( Reserved ) ).Next( pEntity->strClassName );
                                                   bool bOk = false;
                                                   QPointer<CEntityPropertiesDialog> pGuard( this );
                                                   strName = QInputDialog::getText( this, tr( "Name picked entity" ), tr( "Target name" ), QLineEdit::Normal,
                                                                                    Text( strSuggestion ), &bOk )
                                                                 .trimmed()
                                                                 .toStdString();

                                                   if ( !pGuard || !bOk || strName.empty() || !isVisible() || !m_Target.Document.FindEntity( Picked ) )
                                                       return;
                                               }
                                           }

                                           if ( !strKey.empty() )
                                           {
                                               if ( !Write( strKey, strName ) )
                                                   return;
                                           }
                                           else
                                           {
                                               QModelIndex IndexValue = Row;

                                               if ( !IndexValue.isValid() )
                                               {
                                                   if ( !m_pModel->Append( {}, "0" ) )
                                                       return;

                                                   IndexValue = m_pSchedule->mapFromSource( m_pModel->index( m_pModel->rowCount() - 1, 0 ) );
                                                   m_pScheduleTable->setCurrentIndex( IndexValue );
                                               }

                                               if ( !m_pSchedule->setData( IndexValue, Text( strName ), Qt::EditRole ) )
                                                   return;
                                           }

                                           if ( bUnnamed )
                                           {
                                               m_PendingTargetNames[Picked] = strName;
                                               RefreshNameCounts();
                                               RefreshDefinedField();
                                           }
                                       } );
            }

            void RefreshDefinedField()
            {
                const QSignalBlocker QuietValue( m_pValue );
                const QSignalBlocker QuietChoices( m_pChoices );
                const auto *pField = SelectedField();
                const bool bSchedulePage = CurrentFieldRow() >= int( m_Defined.size() );

                if ( m_bModern )
                    RefreshFieldHelp( pField, bSchedulePage );

                m_pSchedulePanel->setVisible( bSchedulePage );
                m_pValuePages->setVisible( pField != nullptr );

                if ( bSchedulePage && !m_pSchedule )
                {
                    m_pSchedule = new CManagerSchedule( *m_pModel, m_Original, m_pDefinition, this );
                    m_pScheduleTable->setModel( m_pSchedule );
                    m_pScheduleTable->horizontalHeader()->setSectionResizeMode( 0, QHeaderView::Stretch );
                    m_pScheduleTable->horizontalHeader()->setSectionResizeMode( 1, QHeaderView::ResizeToContents );
                    connect( m_pScheduleTable->selectionModel(), &QItemSelectionModel::currentChanged, this, [this]
                             {
                                 UpdateReferenceControls();
                             } );
                }

                UpdateReferenceControls();
                m_pColorButton->setVisible( pField && IsEntityColor( *pField ) );

                if ( !pField )
                {
                    if ( !m_bModern )
                    {
                        m_pDescription->clear();
                        m_pDefault->clear();
                    }

                    m_pBrowse->hide();

                    return;
                }

                const bool bEditable = !m_Shared || SharedEntityKeyEditable( pField->strKey );
                const auto strKey = ReferenceKey( pField->strKey );
                const bool bMixed = m_pModel->IsMixed( strKey );
                const auto Stored = m_pModel->Value( strKey );
                const auto strStoredText = Stored ? Text( *Stored ) : QString{};
                const bool bReference = LinkRole( m_Original, strKey ) != EntityLinkRole::None;
                auto ValueFont = m_pValue->font();
                ValueFont.setBold( bReference && Stored && !bMixed && AmbiguousName( *Stored ) );
                m_pValue->setFont( ValueFont );
                m_pChoices->setFont( ValueFont );

                if ( !m_bModern )
                {
                    m_pDescription->setText( Text( pField->strDescription ) );
                    m_pDefault->setText( pField->DefaultValue ? tr( "Default value · %1" ).arg( Text( *pField->DefaultValue ) ) : QString{} );
                }

                const auto strAsset = DisplayedFieldValue( *pField );
                const auto BindingValue = SoundBinding( *pField );
                const auto KindValue = BindingValue.KindValue != SoundKind::Files ? AssetKind::Sound : GetAssetKind( *pField, m_pDefinition, strAsset );
                m_pBrowse->setVisible( bEditable && KindValue != AssetKind::None && !( BindingValue.KindValue == SoundKind::Presets && !pField->Choices.empty() ) );
                m_pBrowse->setEnabled( m_Profile && !m_Profile->ResourceRoots().isEmpty() );

                if ( m_pSkyChoices && pField->strKey == "skyname" )
                {
                    m_pValuePages->setCurrentWidget( m_pSkyChoices );
                    const QSignalBlocker Blocked( m_pSkyChoices );

                    if ( !m_bSkyMenuLoaded )
                    {
                        const auto ImagesValue = SkyboxMenuImages( m_Profile->ResourceRoots(), m_pSkyChoices->iconSize() );

                        for ( auto It = ImagesValue.cbegin(); It != ImagesValue.cend(); ++It )
                            m_pSkyChoices->addItem( QPixmap::fromImage( It.value() ), It.key() );

                        m_bSkyMenuLoaded = true;
                    }

                    const auto strName = Stored ? strStoredText : Text( pField->DefaultValue.value_or( "desert" ) );
                    const int iIndex = m_pSkyChoices->findText( strName, Qt::MatchFixedString );
                    m_pSkyChoices->setCurrentIndex( iIndex );

                    if ( iIndex < 0 )
                        m_pSkyChoices->setEditText( strName );
                }
                else if ( pField->Choices.empty() )
                {
                    m_pValuePages->setCurrentWidget( m_pValue );
                    m_pValue->setReadOnly( !bEditable );

                    if ( m_pValue->text() != strStoredText )
                        m_pValue->setText( strStoredText );

                    m_pValue->setPlaceholderText( bMixed ? tr( "Multiple values" ) : pField->DefaultValue ? Text( *pField->DefaultValue )
                                                                                                          : QString{} );
                }
                else
                {
                    m_pValuePages->setCurrentWidget( m_pChoices );
                    m_pChoices->setEnabled( bEditable );
                    m_pChoices->clear();
                    const auto strEffective = Stored.value_or( pField->DefaultValue ? std::string_view( *pField->DefaultValue )
                                                                                    : std::string_view{} );
                    int iCurrent = -1;

                    for ( const auto &Choice : pField->Choices )
                    {
                        if ( !bMixed && strEffective == Choice.strValue && ( Stored || pField->DefaultValue ) )
                            iCurrent = m_pChoices->count();

                        m_pChoices->addItem( Text( Choice.strLabel ), QByteArray::fromStdString( Choice.strValue ) );

                        if ( bReference )
                        {
                            auto Font = ValueFont;
                            Font.setBold( AmbiguousName( Choice.strValue ) );
                            m_pChoices->setItemData( m_pChoices->count() - 1, Font, Qt::FontRole );
                        }
                    }

                    if ( iCurrent < 0 )
                    {
                        iCurrent = m_pChoices->count();
                        const auto strLabel = bMixed ? tr( "Multiple values" ) : Stored || pField->DefaultValue ? tr( "Custom value · %1" ).arg( Text( strEffective ) )
                                                                                                                : tr( "No value set" );
                        m_pChoices->addItem( strLabel );
                    }

                    m_pChoices->setCurrentIndex( iCurrent );
                }
            }

            std::optional<std::uint32_t> DisplayedFlags() const
            {
                const auto Values = KeyValues( m_pModel->Properties(), "spawnflags" );

                if ( Values != KeyValues( m_Original.Properties, "spawnflags" ) )
                    return Values.empty() ? std::optional<std::uint32_t>{ 0 }
                                          : ParseMatching( "spawnflags", Values, EntitySpawnFlags );

                if ( m_Original.RMFSpawnFlags || Values.empty() )
                    return EntitySpawnFlags( m_Original );

                return ParseMatching( "spawnflags", Values, EntitySpawnFlags );
            }

            void ShowAttenuation( std::optional<std::uint32_t> Flags )
            {
                const bool bAmbient = m_pClass->text().compare( "ambient_generic", Qt::CaseInsensitive ) == 0;
                m_pAttenuation->setVisible( bAmbient );

                if ( !bAmbient )
                    return;

                const auto strMod = m_Profile ? QFileInfo( QDir::cleanPath( m_Profile->strModDirectory ) ).fileName() : QString{};
                const bool bHardDuty = m_Profile && m_Profile->Engine == GameEngine::Xash3D &&
                                       strMod.compare( "hardduty", Qt::CaseInsensitive ) == 0 && AngleField( "attenuation" );
                const bool bStock = !m_Profile || m_Profile->strModDirectory.isEmpty() || strMod.compare( "valve", Qt::CaseInsensitive ) == 0;
                const auto strLabel = bStock || bHardDuty ? tr( "Attenuation" ) : tr( "Half-Life SDK attenuation (mod rules unverified)" );
                const auto fnRadius = []( std::uint32_t iFlags )
                {
                    if ( iFlags & 1 )
                        return 6;

                    if ( iFlags & 2 )
                        return 1;

                    return ( iFlags & 4 ) || !( iFlags & 8 ) ? 2 : 3;
                };

                const auto strOverride = bHardDuty ? OrientationValue( "attenuation", "0" ) : QStringLiteral( "0" );
                bool bValid;
                const int iOverride = strOverride.toInt( &bValid );

                bool bMixed = bHardDuty && m_pModel->IsMixed( "attenuation" );
                int iRadius = iOverride ? iOverride : fnRadius( Flags.value_or( 0 ) );

                if ( m_Shared && Flags && !iOverride )
                {
                    bool bFirst = true;

                    for ( auto ID : m_Target.Entities )
                    {
                        const auto pEntity = m_InspectedDocument.FindEntity( ID );

                        if ( !pEntity )
                            continue;

                        const int iCurrent = fnRadius( EntitySpawnFlags( *pEntity ).value_or( 0 ) & ~m_iFlagsToClear );
                        bMixed |= !bFirst && iRadius != iCurrent;
                        iRadius = iCurrent;
                        bFirst = false;
                    }
                }

                if ( bMixed )
                {
                    m_pAttenuation->setText( strLabel + tr( " - multiple values" ) );

                    return;
                }

                if ( !bValid || iOverride < 0 || iOverride > 6 || ( !Flags && !iOverride ) )
                {
                    m_pAttenuation->setText( strLabel + tr( " - invalid settings" ) );

                    return;
                }

                const QStringList Values{ {}, tr( "Small (2.0)" ), tr( "Medium (1.25)" ), tr( "Large (0.8)" ), tr( "Huge (0.5)" ), tr( "Enormous (0.25)" ), tr( "Everywhere (0)" ) };
                m_pAttenuation->setText( strLabel + " - " + Values[iRadius] );
                m_pAttenuation->setToolTip( tr( "Distance falloff factor. Actual audibility also depends on volume and the sound engine." ) );
            }

            void RefreshValues()
            {
                if ( m_bModern )
                    RefreshModernValues();

                RefreshNameCounts();
                m_pRawColorButton->setVisible( RawColorField().has_value() );
                RefreshSoundControls();
                RefreshDefinedField();
                auto Flags = m_Shared ? m_Shared->FlagsInAll : DisplayedFlags();
                const auto iAny = m_Shared ? m_Shared->iFlagsInAny & ~m_iFlagsToClear : Flags.value_or( 0 );

                if ( Flags )
                    *Flags &= ~m_iFlagsToClear;

                std::uint32_t iNamed{};

                for ( const auto &[pFlag, pToggle] : m_FlagEditors )
                {
                    const QSignalBlocker Quiet( pToggle );
                    const bool bMixed = m_Shared && ( !Flags || ( ( *Flags ^ iAny ) & pFlag->iBit ) );
                    pToggle->setEnabled( !m_Shared && Flags.has_value() );
                    pToggle->setCheckState( bMixed ? Qt::PartiallyChecked : Flags && ( *Flags & pFlag->iBit ) ? Qt::Checked
                                                                                                              : Qt::Unchecked );
                    iNamed |= pFlag->iBit;
                }

                m_pClearFlags->setEnabled( m_bDefinitionActive && Flags && ( iAny & iNamed ) );
                ShowAttenuation( Flags );

                if ( !m_bDefinitionActive || m_FlagEditors.empty() )
                    m_pFlagStatus->setText( m_Shared ? tr( "No flags are defined for this class." ) : tr( "No flags are defined for this class. Use the raw keys to edit spawnflags." ) );
                else if ( m_Shared && ( !Flags || *Flags != iAny ) )
                    m_pFlagStatus->setText( tr( "Multiple values" ) );
                else if ( !Flags )
                    m_pFlagStatus->setText( tr( "Fix the spawnflags value in the raw keys." ) );
                else
                    m_pFlagStatus->setText( tr( "Current mask %1 · Unnamed bits %2" ).arg( *Flags ).arg( *Flags & ~iNamed ) );

                RefreshAngle();

                RefreshAnimationPreview();
            }

            QString DisplayedFieldValue( const FGDProperty_t &Field, std::string_view strKey = {} ) const
            {
                if ( const auto Value = m_pModel->Value( strKey.empty() ? std::string_view( Field.strKey ) : strKey ) )
                    return Text( *Value );

                return Field.DefaultValue ? Text( *Field.DefaultValue ) : QString{};
            }

            SoundBinding_t SoundBinding( const FGDProperty_t &Field ) const
            {
                return BindSoundField( m_pClass->text().trimmed(), Field, Text( m_pModel->Value( "message" ).value_or( "" ) ),
                                       m_Target.strMapFilePath );
            }

            const FGDProperty_t *AuditionField() const
            {
                const auto *pField = SelectedField();

                if ( !m_pSmart->isChecked() )
                {
                    const auto Rows = m_pKeys->selectionModel()->selectedRows();

                    if ( Rows.size() != 1 )
                        return nullptr;

                    const auto strKey = Rows.front().siblingAtColumn( 0 ).data().toString().toStdString();
                    const auto It = std::ranges::find( m_Defined, strKey, &FGDProperty_t::strKey );
                    pField = It != m_Defined.end() ? *It : nullptr;
                }

                if ( !pField || ( SoundBinding( *pField ).KindValue == SoundKind::Files &&
                                  GetAssetKind( *pField, m_pDefinition, DisplayedFieldValue( *pField ) ) != AssetKind::Sound ) )
                    return nullptr;

                return pField;
            }

            void RefreshSoundControls()
            {
                const auto *pField = AuditionField();

                if ( m_pAuditionField != pField )
                {
                    m_Audition.Stop();
                    m_pSoundStatus->clear();
                    m_pAuditionField = pField;
                }

                const bool bSmart = m_pSmart->isChecked();
                auto pLayout = bSmart ? m_pInlineSound : m_pRawSound;

                if ( pField && pLayout->indexOf( m_pSoundPanel ) < 0 )
                {
                    ( bSmart ? m_pRawSound : m_pInlineSound )->removeWidget( m_pSoundPanel );
                    pLayout->addWidget( m_pSoundPanel );
                }

                m_pSoundPanel->setVisible( pField != nullptr );
                m_pSoundPlay->setEnabled( m_Profile && pField && !m_pModel->IsMixed( pField->strKey ) &&
                                          HasAuditionValue( SoundBinding( *pField ), DisplayedFieldValue( *pField ) ) );
                m_pSoundStop->setEnabled( m_Audition.Playing() );
            }

            void RefreshAnimationPreview()
            {
                if ( !m_Profile || m_bWorld || m_Shared || m_Brush || !m_Original.IsPoint() )
                    return;

                MapEntity_t Entity;
                Entity.strClassName = m_pClass->text().trimmed().toStdString();
                Entity.Properties = m_pModel->Properties();
                const auto *pDefinition = m_pCatalog ? m_pCatalog->Find( Entity.strClassName ) : nullptr;
                const auto Asset = ResolvePointEntityAsset( Entity, pDefinition );
                const bool bModel = Asset.strPath.endsWith( ".mdl", Qt::CaseInsensitive );
                const bool bSprite = !Asset.bIcon && Asset.strPath.endsWith( ".spr", Qt::CaseInsensitive );

                if ( !bModel && !bSprite )
                {
                    if ( m_pAnimation )
                    {
                        m_pTabs->setTabVisible( m_pTabs->indexOf( m_pAnimation ), false );
                        m_pAnimation->Clear();
                    }

                    return;
                }

                if ( !m_pAnimation )
                {
                    m_pAnimation = new CAssetPreview;
                    m_pAnimation->setObjectName( "EntityAnimationPreview" );
                    m_pTabs->addTab( m_pAnimation, tr( "Preview" ) );
                }

                m_pTabs->setTabVisible( m_pTabs->indexOf( m_pAnimation ), true );

                if ( m_pTabs->currentWidget() != m_pAnimation )
                    return;

                const auto strFile = ResolveEntityAssetFile( *m_Profile, Asset );

                if ( bModel )
                    m_pAnimation->ShowModel( strFile, &Entity, &Asset, &*m_Profile );
                else
                    m_pAnimation->ShowSprite( strFile );
            }

            void BrowseAsset()
            {
                const auto *pField = SelectedField();

                if ( !pField || !m_Profile )
                    return;

                const auto strCurrent = DisplayedFieldValue( *pField );
                m_Audition.Stop();
                const auto BindingValue = SoundBinding( *pField );
                const auto KindValue = BindingValue.KindValue == SoundKind::Files ? GetAssetKind( *pField, m_pDefinition, strCurrent ) : AssetKind::Sound;
                const auto strKey = pField->strKey;
                const QPointer<CEntityPropertiesDialog> pOwner( this );
                const auto Chosen = BrowseEntityAsset( *this, *m_Profile, KindValue, strCurrent, &BindingValue );

                if ( Chosen && pOwner && pOwner->isVisible() && pOwner->TargetsExist() )
                    pOwner->Write( strKey, Chosen->toStdString() );
            }

            bool Write( std::string_view strKey, const std::string &strValue, bool bAll = false )
            {
                const auto strStoredKey = std::string( ReferenceKey( strKey ) );

                if ( !m_pModel->Write( strStoredKey, strValue, bAll ) )
                {
                    ShowError( tr( "This entity has reached the key limit." ) );

                    return false;
                }

                m_pError->hide();

                return true;
            }

            void ShowRawKeys()
            {
                m_pTabs->setCurrentIndex( 0 );
                m_pSmart->setChecked( false );
            }

            void ShowError( const QString &strError )
            {
                m_pError->setText( strError );
                m_pError->show();
            }

            MapEntity_t m_Original;
            EntityPropertyTarget_t m_Target;
            DocumentVersion_t m_Version;
            std::shared_ptr<const FGDCatalog_t> m_pCatalog;
            const FGDClass_t *m_pDefinition;
            std::optional<GameProfile_t> m_Profile;
            bool m_bWorld;
            bool m_bModern;
            std::optional<SharedProperties_t> m_Shared;
            std::optional<BrushEntityOptions_t> m_Brush;
            CSoundAudition m_Audition;
            std::map<EntityId, EntityFields_t> m_Baseline;
            QPushButton *m_pReload{};
            bool m_bUseBrushClassDefaults{ true };
            CVISGroupAssignmentPage *m_pGroupPage{};
            QVBoxLayout *m_pFlags{};
            bool m_bDefinitionActive{};
            bool m_bClassInitialized{};
            std::vector<const FGDProperty_t *> m_Defined;
            std::vector<std::pair<const FGDFlag_t *, QCheckBox *>> m_FlagEditors;
            CPropertyModel *m_pModel{};
            QLineEdit *m_pClass{};
            QAbstractButton *m_pSmart{};
            QTreeWidget *m_pFieldTable{};
            QWidget *m_pFieldEditor{};
            QPlainTextEdit *m_pHelp{};
            QPlainTextEdit *m_pComments{};
            QToolButton *m_pCopy{};
            QToolButton *m_pPaste{};
            QTabWidget *m_pTabs{};
            QStackedWidget *m_pPropertyPages{};
            QStackedWidget *m_pValuePages{};
            QTableView *m_pKeys{};
            QListWidget *m_pFields{};
            QLineEdit *m_pValue{};
            QStringListModel *m_pTargetSuggestions{};
            QComboBox *m_pChoices{};
            QPushButton *m_pBrowse{};
            QPushButton *m_pColorButton{};
            QPushButton *m_pRawColorButton{};
            QPushButton *m_pMark{};
            QPushButton *m_pGo{};
            QPushButton *m_pPick{};
            QWidget *m_pSchedulePanel{};
            QTableView *m_pScheduleTable{};
            QPushButton *m_pRemoveTarget{};
            CManagerSchedule *m_pSchedule{};
            CFGDEntityIndex m_LinkDefinitions;
            std::optional<DocumentVersion_t> m_IndexedNames;
            std::map<std::string, int> m_MapNameCounts;
            std::map<std::string, int> m_DraftNameDelta;
            std::map<EntityId, std::string> m_PendingTargetNames;
            QComboBox *m_pSkyChoices{};
            const FGDProperty_t m_SkyField{ "skyname", "string", "Environment map (cl_skyname)", "desert" };
            bool m_bSkyMenuLoaded{};
            bool m_bCommittingLive{};
            QWidget *m_pSoundPanel{};
            const FGDProperty_t *m_pAuditionField{};
            QVBoxLayout *m_pInlineSound{};
            QVBoxLayout *m_pRawSound{};
            QPushButton *m_pSoundPlay{};
            QPushButton *m_pSoundStop{};
            QLabel *m_pSoundStatus{};
            CAssetPreview *m_pAnimation{};
            QWidget *m_pFlagPanel{};
            QComboBox *m_pAngle{};
            CYawDial *m_pDial{};
            std::array<QLabel *, 3> m_AngleLabels{};
            std::array<QLineEdit *, 3> m_AngleFields{};
            std::array<CYawDial *, 3> m_AngleDials{};
            std::array<QString, 3> m_SharedAngles{};
            QLabel *m_pDescription{};
            QLabel *m_pDefault{};
            QLabel *m_pFlagStatus{};
            QLabel *m_pAttenuation{};
            QPushButton *m_pClearFlags{};
            std::uint32_t m_iFlagsToClear{};
            QLabel *m_pError{};
        };
    }

    void EditMapEntityProperties( QWidget &Parent, const EntityPropertyTarget_t &Target, std::shared_ptr<const FGDCatalog_t> pCatalog,
                                  const GameProfile_t *pProfile, const BrushEntityOptions_t *pBrush )
    {
        const std::vector<MapMemberID> Members( Target.Entities.begin(), Target.Entities.end() );

        if ( auto pInspector = static_cast<CEntityPropertiesDialog *>( FindObjectInspector( Parent, Target.Document, Members, "EntityProperties" ) ) )
        {
            pInspector->InspectRow( Target.PropertyRow );
            pInspector->Present();

            return;
        }

        MapEntity_t SourceValue;
        std::optional<SharedProperties_t> Shared;

        if ( Target.Entities.empty() )
        {
            SourceValue = WorldEntity( Target.Document );
        }
        else
        {
            std::vector<const MapEntity_t *> Entities;

            for ( const auto ID : Target.Entities )
            {
                const auto *pEntity = Target.Document.FindEntity( ID );

                if ( !pEntity || ( !Entities.empty() && Entities.front()->strClassName != pEntity->strClassName ) )
                    return;

                Entities.push_back( pEntity );
            }

            if ( Entities.size() == 1 )
            {
                SourceValue = *Entities.front();
            }
            else
            {
                Shared = GatherSharedProperties( Entities );
                SourceValue.strClassName = Entities.front()->strClassName;

                for ( const auto &[strKey, Value] : Shared->Values )
                    SourceValue.Properties.emplace_back( strKey, Value.value_or( std::string{} ) );
            }
        }

        auto pDialog = new CEntityPropertiesDialog( Parent, std::move( SourceValue ), Target, std::move( pCatalog ), pProfile, pBrush,
                                                    std::move( Shared ) );
        pDialog->Present();
    }
}
