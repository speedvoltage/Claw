#include "keyboard_shortcuts.h"
#include "editor_options.h"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QShortcut>
#include <QTabWidget>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace claw
{
    namespace
    {
        struct Command_t
        {
            QString strID;
            QString strName;
            QString strContext;
            QList<QKeySequence> Defaults;
            bool bGesture{};
        };

        using Commands = QMap<QString, Command_t>;

        Commands MakeCommands()
        {
            Commands Items;
            const auto fnKey = [&]( const QString &strID, const QString &strName, const QString &strContext, const QString &strKeys )
            {
                Items.insert( strID, { strID, strName, strContext, QKeySequence::listFromString( strKeys ) } );
            };

            fnKey( "camera.forward", "Move forward", "Camera (hold)", "W" );
            fnKey( "camera.back", "Move backward", "Camera (hold)", "S" );
            fnKey( "camera.left", "Strafe left", "Camera (hold)", "A" );
            fnKey( "camera.right", "Strafe right", "Camera (hold)", "D" );
            fnKey( "camera.turnLeft", "Turn left", "Camera (hold)", "Left" );
            fnKey( "camera.turnRight", "Turn right", "Camera (hold)", "Right" );
            fnKey( "camera.up", "Look up", "Camera (hold)", "Up" );
            fnKey( "camera.down", "Look down", "Camera (hold)", "Down" );
            fnKey( "camera.look", "Toggle mouse look", "Camera", "Z" );
            fnKey( "camera.grid", "Toggle surface grid", "Camera", "P" );
            fnKey( "camera.stats", "Toggle diagnostics", "Camera", "O" );
            fnKey( "viewport.navigate", "Pan or navigate (hold)", "Map views", "Space; Shift+Space" );
            fnKey( "viewport.cancel", "Cancel current edit or navigation", "Map views", "Esc" );
            fnKey( "viewport.confirm", "Confirm edit", "Map views", "Return; Enter" );
            fnKey( "viewport.enclose", "Confirm fully enclosed selection", "Map views", "Shift+Return; Shift+Enter" );
            fnKey( "viewport.dimensions", "Exact construction dimensions", "3D construction", "Tab" );
            fnKey( "selection.gizmo", "Cycle 3D gizmo", "Selection", "X" );
            fnKey( "clip.points", "Three-point clipping", "3D Clip", "X" );
            fnKey( "clip.remove", "Remove last clipping point", "3D Clip", "Backspace" );
            fnKey( "selection.previous", "Previous overlapping grip or object", "Selection", "PgUp" );
            fnKey( "selection.next", "Next overlapping grip or object", "Selection", "PgDown" );
            fnKey( "terrain.x", "Terrain X axis", "Terrain", "X" );
            fnKey( "terrain.y", "Terrain Y axis", "Terrain", "Y" );
            fnKey( "terrain.z", "Terrain Z axis", "Terrain", "Alt+Z" );
            fnKey( "viewport.leakPrevious", "Previous leak point", "Map views", "Home" );
            fnKey( "viewport.leakNext", "Next leak point", "Map views", "End" );
            fnKey( "annotation.delete", "Delete camera or path node", "Camera / Path tool", "Del" );
            fnKey( "annotation.previous", "Previous stored camera", "Camera tool", "PgUp" );
            fnKey( "annotation.next", "Next stored camera", "Camera tool", "PgDown" );
            fnKey( "curve.remove", "Remove last curve control", "Draw Curve", "Backspace" );
            fnKey( "block.undoCorner", "Remove last polygon point", "Block", "Backspace" );
            fnKey( "ortho.clip", "Toggle clipping dimensions", "2D Clip", "O" );
            fnKey( "ortho.cycle", "Cycle orthographic view", "2D views", "Tab" );
            fnKey( "ortho.in", "Zoom in", "2D views", "+; =; Shift++" );
            fnKey( "ortho.out", "Zoom out", "2D views", "-" );
            fnKey( "ortho.allIn", "Zoom all in", "2D views", "Ctrl++; Ctrl+=; Ctrl+Shift++" );
            fnKey( "ortho.allOut", "Zoom all out", "2D views", "Ctrl+-" );

            for ( int i = 0; i < 10; ++i )
                fnKey( QStringLiteral( "ortho.zoom%1" ).arg( i ), QStringLiteral( "Zoom preset %1" ).arg( i ), "2D views", QStringLiteral( "%1; Ctrl+%1" ).arg( i ) );

            for ( const QString strDirection : { "Left", "Right", "Up", "Down" } )
            {
                fnKey( "ortho.nudge" + strDirection, "Pan or nudge " + strDirection.toLower(), "2D views", strDirection );
                fnKey( "ortho.copy" + strDirection, "Duplicate and nudge " + strDirection.toLower(), "2D views", "Shift+" + strDirection );
            }

            fnKey( "face.liftSelect", "Lift+Select", "Face", "Shift+F1" );
            fnKey( "face.lift", "Lift Values", "Face", "Shift+F2" );
            fnKey( "face.select", "Select", "Face", "Shift+F3" );
            fnKey( "face.material", "Apply Texture", "Face", "Shift+F4" );
            fnKey( "face.values", "Apply (texture + values)", "Face", "Shift+F5" );
            fnKey( "face.axes", "Apply (texture + axes + values)", "Face", "Shift+F6" );
            fnKey( "face.nullSelected", "NULL to Selected", "Face", "Shift+F7" );
            fnKey( "face.nullUnselected", "NULL to Unselected", "Face", "Shift+F8" );
            fnKey( "face.alignView", "Align to View", "Face", "Shift+F9" );
            fnKey( "dialog.entityHelp", "Entity definition help", "Object Properties", "F1" );
            fnKey( "dialog.class", "Accept entity class", "Class search", "Return; Enter" );
            fnKey( "dialog.choose", "Choose texture", "Textures", "Return; Enter" );
            fnKey( "dialog.scale", "Finish vertex scaling", "Scale Vertices", "Return; Enter" );
            fnKey( "dialog.rename", "Rename game profile", "Profiles", "F2" );
            fnKey( "dialog.up", "Move entry up", "Profile lists", "Alt+Up" );
            fnKey( "dialog.down", "Move entry down", "Profile lists", "Alt+Down" );

            auto Close = QKeySequence::keyBindings( QKeySequence::Close );
            Close.removeAll( QKeySequence( "Ctrl+W" ) );
            Items.insert( "window.closePane", { "window.closePane", "Close map window", "Editor", Close } );

            const auto fnGesture = [&]( const QString &strID, const QString &strName, const QString &strContext, Qt::KeyboardModifier Modifier )
            {
                Items.insert( strID, { strID, strName, strContext, { QKeySequence( QKeyCombination( Modifier, Qt::Key( 0 ) ) ) }, true } );
            };

            fnGesture( "drag.snap", "Bypass snapping", "Geometry", Qt::AltModifier );
            fnGesture( "selection.chooser", "Objects Under Cursor (right-click)", "Selection context menu", Qt::AltModifier );
            fnGesture( "drag.toggle", "Toggle selection or paint", "Selection / Vertex", Qt::ControlModifier );
            fnGesture( "drag.inside", "Require full enclosure", "Marquee", Qt::ShiftModifier );
            fnGesture( "drag.copy", "Duplicate while dragging", "Move", Qt::ShiftModifier );
            fnGesture( "drag.rotate", "Invert rotation snapping", "Rotate", Qt::ShiftModifier );
            fnGesture( "drag.single", "Isolate a projected grip", "Vertex", Qt::ShiftModifier );
            fnGesture( "drag.square", "Draw square footprint", "Block", Qt::ShiftModifier );
            fnGesture( "drag.extend", "Extend original instead of extruding", "Extrude Face", Qt::ShiftModifier );
            fnGesture( "drag.clipRestart", "Start a new cut", "Clip", Qt::ShiftModifier );
            fnGesture( "drag.clipDepth", "Pick face plane or adjust cut depth", "Clip", Qt::ControlModifier );
            fnGesture( "drag.newCordon", "Create a new cordon", "Cordon", Qt::ShiftModifier );
            fnGesture( "curve.extend", "Extend a curve", "Draw Curve", Qt::ShiftModifier );
            fnGesture( "drag.newPath", "Create a new path", "Path tool", Qt::ShiftModifier );
            fnGesture( "drag.newCamera", "Create a camera", "Camera tool", Qt::ShiftModifier );
            fnGesture( "drag.insert", "Insert path node", "Path tool", Qt::ControlModifier );
            fnGesture( "drag.flatten", "Flatten terrain", "Terrain", Qt::ShiftModifier );
            fnGesture( "drag.fine", "Use one-unit terrain steps", "Terrain", Qt::AltModifier );
            fnGesture( "drag.faceToggle", "Toggle face selection", "Face", Qt::ControlModifier );
            fnGesture( "drag.whole", "Select or apply to whole brush", "Face", Qt::ShiftModifier );
            fnGesture( "drag.transfer", "Transfer texture alignment", "Face", Qt::AltModifier );
            fnGesture( "drag.reverse", "Reverse texture rotation", "Face Properties", Qt::ShiftModifier );
            fnGesture( "drag.pan", "Pan asset preview", "Asset preview", Qt::ShiftModifier );
            fnGesture( "drag.camera", "Change camera drag mode", "Navigation", Qt::ShiftModifier );
            fnGesture( "drag.zoom", "Zoom all views with wheel", "Wheel", Qt::ControlModifier );

            return Items;
        }

        Commands &CommandsList()
        {
            static Commands Items = MakeCommands();
            return Items;
        }

        ShortcutBindings Active;

        const QList<QKeySequence> &Bindings( const QString &strID, const ShortcutBindings &Overrides )
        {
            const auto Found = Overrides.constFind( strID );

            if ( Found != Overrides.cend() )
                return Found.value();

            const auto &Items = CommandsList();
            const auto Default = Items.constFind( strID );
            static const QList<QKeySequence> Empty;

            return Default == Items.cend() ? Empty : Default->Defaults;
        }

        QString KeyText( const QKeySequence &Key )
        {
            if ( Key.isEmpty() || Key[0].key() != 0 )
                return Key.toString( QKeySequence::NativeText );

            QStringList Names;
            const auto Mods = Key[0].keyboardModifiers();

            if ( Mods.testFlag( Qt::ControlModifier ) )
                Names.append( "Ctrl" );

            if ( Mods.testFlag( Qt::AltModifier ) )
                Names.append( "Alt" );

            if ( Mods.testFlag( Qt::ShiftModifier ) )
                Names.append( "Shift" );

            if ( Mods.testFlag( Qt::MetaModifier ) )
                Names.append( "Meta" );

            return Names.join( '+' );
        }

        QString KeysText( const QList<QKeySequence> &Keys )
        {
            QStringList Names;

            for ( const auto &Key : Keys )
                Names.append( KeyText( Key ) );

            return Names.join( ", " );
        }

        QKeySequence EventKey( const QKeyEvent &Event )
        {
            auto Mods = Event.modifiers() & ~Qt::KeypadModifier;
            auto Key = Qt::Key( Event.key() );

            if ( Key == Qt::Key_Backtab )
            {
                Key = Qt::Key_Tab;
                Mods |= Qt::ShiftModifier;
            }

            return QKeySequence( QKeyCombination( Mods, Key ) );
        }

        struct Target_t
        {
            QPointer<QObject> pObject;
            QString strID;
            QString strTip;
            QString strDefaultTip;
            bool bTipOnly{};
        };

        QList<Target_t> Targets;

        void UpdateTarget( const Target_t &Target )
        {
            const auto &Keys = Bindings( Target.strID, Active );

            if ( auto pAction = qobject_cast<QAction *>( Target.pObject.data() ); pAction && !Target.bTipOnly )
            {
                pAction->setShortcuts( Keys );
                if ( !Active.contains( Target.strID ) )
                    pAction->setToolTip( Target.strDefaultTip );
                else
                    pAction->setToolTip( Keys.isEmpty() ? Target.strTip : Target.strTip + " (" + KeysText( Keys ) + ")" );
            }
            else if ( auto pShortcut = qobject_cast<QShortcut *>( Target.pObject.data() ) )
                pShortcut->setKeys( Keys );
            else
                Target.pObject->setProperty( "toolTip", Target.strTip.arg( ShortcutLabel( Target.strID ) ) );
        }

        void AddTarget( QObject &Object, const QString &strID, const QString &strTip = {}, bool bTipOnly = false )
        {
            Targets.removeIf( []( const Target_t &Target )
                              {
                                  return !Target.pObject;
                              } );

            Targets.append( { &Object, strID, strTip, Object.property( "toolTip" ).toString(), bTipOnly } );
            UpdateTarget( Targets.last() );
        }

        bool Conflict( const Command_t &A, const Command_t &B )
        {
            if ( A.strID == B.strID || A.bGesture != B.bGesture )
                return false;

            if ( A.bGesture )
            {
                if ( A.strID == "selection.chooser" || B.strID == "selection.chooser" )
                    return false;

                if ( A.strContext == B.strContext )
                    return true;

                if ( A.strID == "drag.snap" || B.strID == "drag.snap" )
                {
                    const auto &Other = A.strID == "drag.snap" ? B : A;

                    return Other.strContext != "Face" && Other.strContext != "Face Properties" && Other.strContext != "Terrain" &&
                           Other.strContext != "Asset preview" && Other.strContext != "Navigation" && Other.strContext != "Wheel" &&
                           Other.strContext != "Marquee";
                }

                if ( A.strID == "drag.toggle" || B.strID == "drag.toggle" )
                {
                    const auto &Other = A.strID == "drag.toggle" ? B : A;

                    return Other.strContext == "Move" || Other.strContext == "Vertex" || Other.strContext == "Marquee" || Other.strContext == "Rotate";
                }

                return false;
            }

            if ( A.strID.startsWith( "dialog." ) || B.strID.startsWith( "dialog." ) )
                return A.strContext == B.strContext;

            if ( ( A.strID == "tools.snapVertex" && B.strID == "tools.snapSelected" ) ||
                 ( B.strID == "tools.snapVertex" && A.strID == "tools.snapSelected" ) )
                return false;

            const auto fnViews = []( const Command_t &Item )
            {
                if ( Item.strID.startsWith( "camera." ) || Item.strID == "selection.gizmo" || Item.strID.startsWith( "clip." ) || Item.strID == "viewport.dimensions" )
                    return 1;

                if ( Item.strID.startsWith( "ortho." ) )
                    return 2;

                return 3;
            };

            if ( !( fnViews( A ) & fnViews( B ) ) )
                return false;

            const auto fnTool = []( const Command_t &Item ) -> QString
            {
                const auto strSection = Item.strID.section( '.', 0, 0 );

                if ( strSection == "curve" || strSection == "terrain" || strSection == "selection" || strSection == "annotation" || strSection == "block" || strSection == "face" )
                    return strSection;

                if ( Item.strID == "ortho.clip" || Item.strID.startsWith( "clip." ) )
                    return "clip";

                if ( Item.strID == "tools.snapVertex" || Item.strID == "tools.weld" || Item.strID == "tools.split" ||
                     Item.strID == "tools.vertexScale" || Item.strID == "tools.triangulate" )
                    return "vertex";

                return {};
            };
            const auto ToolA = fnTool( A );
            const auto ToolB = fnTool( B );

            return ToolA.isEmpty() || ToolB.isEmpty() || ToolA == ToolB;
        }

        class CShortcutRecorder final : public QDialog
        {
        public:
            CShortcutRecorder( QWidget &Parent, const Command_t &Command )
                : QDialog( &Parent ), m_bGesture( Command.bGesture )
            {
                setWindowTitle( tr( "Record shortcut" ) );
                setObjectName( "ShortcutRecorder" );
                auto pLayout = new QVBoxLayout( this );
                auto pName = new QLabel( Command.strName );
                pName->setTextFormat( Qt::PlainText );
                pLayout->addWidget( pName );
                m_pPrompt = new QLabel( m_bGesture ? tr( "Hold the modifier keys and release to record." ) : tr( "Press a key or key combination." ) );
                pLayout->addWidget( m_pPrompt );
                auto pCancel = new QPushButton( tr( "Cancel" ) );
                pCancel->setFocusPolicy( Qt::NoFocus );
                connect( pCancel, &QPushButton::clicked, this, &QDialog::reject );
                pLayout->addWidget( pCancel, 0, Qt::AlignRight );
                connect( qApp, &QApplication::applicationStateChanged, this, [this]( Qt::ApplicationState State )
                         {
                             if ( State != Qt::ApplicationActive && isVisible() )
                                 reject();
                         } );
                ApplyDialogStyle( *this );
            }

            QKeySequence Key;

        protected:
            bool event( QEvent *pEvent ) override
            {
                if ( pEvent->type() != QEvent::ShortcutOverride && pEvent->type() != QEvent::KeyPress && pEvent->type() != QEvent::KeyRelease )
                    return QDialog::event( pEvent );

                const auto &Event = *static_cast<QKeyEvent *>( pEvent );
                pEvent->accept();

                if ( Event.type() == QEvent::ShortcutOverride || Event.isAutoRepeat() )
                    return true;

                // Peter: Wait for release so the recorded key cannot reach the options page or a held camera command.
                if ( Event.type() == QEvent::KeyRelease )
                {
                    if ( m_iKey && Event.key() == m_iKey )
                        accept();

                    return true;
                }

                const int iKey = Event.key();
                Qt::KeyboardModifiers Modifiers = Event.modifiers() & ~Qt::KeypadModifier;

                if ( iKey == Qt::Key_Shift || iKey == Qt::Key_Control || iKey == Qt::Key_Alt || iKey == Qt::Key_Meta )
                {
                    if ( m_bGesture )
                    {
                        Modifiers |= iKey == Qt::Key_Shift ? Qt::ShiftModifier : iKey == Qt::Key_Control ? Qt::ControlModifier
                                                                             : iKey == Qt::Key_Alt       ? Qt::AltModifier
                                                                                                         : Qt::MetaModifier;
                        Key = QKeySequence( QKeyCombination( Modifiers, Qt::Key( 0 ) ) );
                        m_iKey = iKey;
                        m_pPrompt->setText( KeyText( Key ) );
                    }

                    return true;
                }

                if ( m_bGesture || !iKey || iKey == Qt::Key_unknown )
                {
                    m_iKey = 0;
                    m_pPrompt->setText( tr( "Use modifier keys only for this gesture." ) );
                    return true;
                }

                Key = EventKey( Event );
                m_iKey = iKey;
                m_pPrompt->setText( KeyText( Key ) );

                return true;
            }

        private:
            bool m_bGesture{};
            int m_iKey{};
            QLabel *m_pPrompt{};
        };

        class CShortcutPage final : public QWidget
        {
        public:
            explicit CShortcutPage( ShortcutBindings &Draft )
                : m_Draft( Draft )
            {
                setObjectName( "KeyboardShortcuts" );
                auto pLayout = new QVBoxLayout( this );
                auto pSearch = new QLineEdit;
                pSearch->setObjectName( "ShortcutSearch" );
                pSearch->setClearButtonEnabled( true );
                pSearch->setPlaceholderText( tr( "Search commands, contexts or keys" ) );
                pLayout->addWidget( pSearch );
                m_pTree = new QTreeWidget;
                m_pTree->setObjectName( "ShortcutCommands" );
                m_pTree->setHeaderLabels( { tr( "Command" ), tr( "Context" ), tr( "Current bindings" ), tr( "Defaults" ) } );
                m_pTree->setAlternatingRowColors( true );
                m_pTree->setUniformRowHeights( true );
                m_pTree->setColumnWidth( 0, 181 );
                m_pTree->setColumnWidth( 1, 106 );
                m_pTree->setColumnWidth( 2, 145 );
                m_pTree->setColumnWidth( 3, 135 );
                pLayout->addWidget( m_pTree, 1 );
                QMap<QString, QTreeWidgetItem *> Categories;

                for ( const auto &Item : std::as_const( CommandsList() ) )
                {
                    auto strCategory = Item.strID.section( '.', 0, 0 );
                    strCategory[0] = strCategory.front().toUpper();

                    if ( strCategory == "Drag" )
                        strCategory = tr( "Mouse modifiers" );
                    else if ( strCategory == "Ortho" )
                        strCategory = tr( "2D views" );

                    auto &pGroup = Categories[strCategory];

                    if ( !pGroup )
                    {
                        pGroup = new QTreeWidgetItem( m_pTree, { strCategory } );
                        pGroup->setFlags( Qt::ItemIsEnabled );
                        pGroup->setFirstColumnSpanned( true );
                    }

                    auto pRow = new QTreeWidgetItem( pGroup, { Item.strName, Item.strContext, {}, KeysText( Item.Defaults ) } );
                    pRow->setData( 0, Qt::UserRole, Item.strID );
                    pRow->setToolTip( 0, Item.strName );
                }

                m_pTree->sortItems( 0, Qt::AscendingOrder );
                m_pTree->expandAll();
                auto pButtons = new QHBoxLayout;
                pLayout->addLayout( pButtons );
                m_pKeys = new QComboBox;
                m_pKeys->setMinimumContentsLength( 12 );
                m_pKeys->setSizeAdjustPolicy( QComboBox::AdjustToMinimumContentsLengthWithIcon );
                pButtons->addWidget( m_pKeys, 1 );
                m_pAdd = new QPushButton( tr( "Add..." ) );
                m_pReplace = new QPushButton( tr( "Replace..." ) );
                m_pClear = new QPushButton( tr( "Clear" ) );
                m_pReset = new QPushButton( tr( "Reset" ) );
                auto pRestore = new QPushButton( tr( "Restore All Defaults" ) );

                for ( auto pButton : { m_pAdd, m_pReplace, m_pClear, m_pReset, pRestore } )
                {
                    pButton->setAutoDefault( false );
                    pButtons->addWidget( pButton );
                }

                m_pClear->setToolTip( tr( "Remove the selected binding" ) );
                m_pReset->setToolTip( tr( "Restore this command's default bindings" ) );
                connect( pSearch, &QLineEdit::textChanged, this, [this]( const QString &strText )
                         {
                             m_strFilter = strText.trimmed();
                             Refresh();
                         } );
                connect( m_pTree, &QTreeWidget::currentItemChanged, this, [this]
                         {
                             UpdateButtons();
                         } );
                connect( m_pTree, &QTreeWidget::itemDoubleClicked, this, [this]( QTreeWidgetItem *pItem )
                         {
                             if ( pItem->parent() )
                                 Record( m_pKeys->count() > 0 );
                         } );
                connect( m_pAdd, &QPushButton::clicked, this, [this]
                         {
                             Record( false );
                         } );
                connect( m_pReplace, &QPushButton::clicked, this, [this]
                         {
                             Record( true );
                         } );
                connect( m_pClear, &QPushButton::clicked, this, [this]
                         {
                             auto Keys = Bindings( Current(), m_Draft );
                             Keys.removeAt( m_pKeys->currentIndex() );
                             SetKeys( Current(), Keys );
                         } );
                connect( m_pReset, &QPushButton::clicked, this, [this]
                         {
                             SetKeys( Current(), CommandsList().value( Current() ).Defaults );
                         } );
                connect( pRestore, &QPushButton::clicked, this, [this]
                         {
                             m_Draft.clear();
                             Refresh();
                         } );
                Refresh();
            }

        private:
            QString Current() const
            {
                auto pItem = m_pTree->currentItem();

                return pItem && !pItem->isHidden() ? pItem->data( 0, Qt::UserRole ).toString() : QString{};
            }

            void UpdateButtons()
            {
                const auto strID = Current();
                m_pKeys->clear();

                for ( const auto &Key : Bindings( strID, m_Draft ) )
                    m_pKeys->addItem( KeyText( Key ) );

                m_pAdd->setEnabled( !strID.isEmpty() );
                m_pReplace->setEnabled( m_pKeys->count() > 0 );
                m_pClear->setEnabled( m_pKeys->count() > 0 );
                m_pReset->setEnabled( m_Draft.contains( strID ) );
            }

            void Refresh()
            {
                QTreeWidgetItem *pFirst{};

                for ( int i = 0; i < m_pTree->topLevelItemCount(); ++i )
                {
                    auto pGroup = m_pTree->topLevelItem( i );
                    bool bVisible = false;

                    for ( int j = 0; j < pGroup->childCount(); ++j )
                    {
                        const auto pItem = pGroup->child( j );
                        const auto strID = pItem->data( 0, Qt::UserRole ).toString();
                        const auto strKeys = KeysText( Bindings( strID, m_Draft ) );
                        pItem->setText( 2, strKeys );
                        pItem->setToolTip( 2, strKeys );
                        pItem->setToolTip( 3, pItem->text( 3 ) );
                        const auto strText = QStringList{ pGroup->text( 0 ), pItem->text( 0 ), pItem->text( 1 ), strKeys, pItem->text( 3 ) }.join( ' ' );
                        const bool bMatch = strText.contains( m_strFilter, Qt::CaseInsensitive );
                        pItem->setHidden( !bMatch );
                        bVisible |= bMatch;

                        if ( bMatch && !pFirst )
                            pFirst = pItem;
                    }

                    pGroup->setHidden( !bVisible );

                    if ( !m_strFilter.isEmpty() )
                        pGroup->setExpanded( true );
                }

                if ( Current().isEmpty() )
                    m_pTree->setCurrentItem( pFirst );

                UpdateButtons();
            }

            void Record( bool bReplace )
            {
                const auto strID = Current();
                const auto iIndex = m_pKeys->currentIndex();
                CShortcutRecorder Recorder( *this, CommandsList().value( strID ) );

                if ( Recorder.exec() != QDialog::Accepted || Recorder.Key.isEmpty() )
                    return;

                auto Keys = Bindings( strID, m_Draft );

                if ( bReplace )
                    Keys.removeAt( iIndex );

                if ( Keys.contains( Recorder.Key ) )
                    return;

                Keys.insert( bReplace ? iIndex : Keys.size(), Recorder.Key );
                SetKeys( strID, Keys );
            }

            void Store( const Command_t &Command, const QList<QKeySequence> &Keys )
            {
                if ( Keys == Command.Defaults )
                    m_Draft.remove( Command.strID );
                else
                    m_Draft[Command.strID] = Keys;
            }

            void SetKeys( const QString &strID, const QList<QKeySequence> &Keys )
            {
                const auto &Items = CommandsList();
                const auto Command = Items.value( strID );
                QStringList Messages;
                ShortcutBindings Conflicts;

                for ( const auto &Key : Keys )
                {
                    if ( Bindings( strID, m_Draft ).contains( Key ) )
                        continue;

                    for ( const auto &Other : std::as_const( Items ) )
                    {
                        if ( !Conflict( Command, Other ) )
                            continue;

                        for ( const auto &Assigned : Bindings( Other.strID, m_Draft ) )
                        {
                            if ( Key != Assigned )
                            {
                                if ( !Command.bGesture )
                                    continue;

                                // Peter: A modifier chord also activates a gesture bound to a subset of its modifiers.
                                const auto A = Key[0].keyboardModifiers();
                                const auto B = Assigned[0].keyboardModifiers();

                                if ( !A.testFlags( B ) && !B.testFlags( A ) )
                                    continue;
                            }

                            // Peter: The editor already resolves shared defaults such as Escape and the camera grid key by context.
                            if ( Command.Defaults.contains( Key ) && Other.Defaults.contains( Assigned ) )
                                continue;

                            Messages.append( tr( "%1 is assigned to %2 (%3)." ).arg( KeyText( Assigned ), Other.strName, Other.strContext ) );
                            Conflicts[Other.strID].append( Assigned );
                        }
                    }
                }

                if ( !Messages.isEmpty() )
                {
                    QMessageBox Box( QMessageBox::Question, tr( "Shortcut conflict" ),
                                     Messages.join( '\n' ) + tr( "\nReassign to %1 and remove the listed bindings?" ).arg( Command.strName ),
                                     QMessageBox::Cancel, this );
                    const auto pReassign = Box.addButton( tr( "Reassign" ), QMessageBox::AcceptRole );
                    Box.setDefaultButton( QMessageBox::Cancel );
                    Box.exec();

                    if ( Box.clickedButton() != pReassign )
                        return;

                    for ( auto It = Conflicts.cbegin(); It != Conflicts.cend(); ++It )
                    {
                        auto Other = Bindings( It.key(), m_Draft );

                        for ( const auto &Key : It.value() )
                            Other.removeAll( Key );

                        Store( Items.value( It.key() ), Other );
                    }
                }

                Store( Command, Keys );
                Refresh();
            }

            ShortcutBindings &m_Draft;
            QString m_strFilter;
            QTreeWidget *m_pTree{};
            QComboBox *m_pKeys{};
            QPushButton *m_pAdd{};
            QPushButton *m_pReplace{};
            QPushButton *m_pClear{};
            QPushButton *m_pReset{};
        };
    }

    void LoadShortcuts( QSettings &Settings, ShortcutBindings &Overrides )
    {
        Settings.beginGroup( "KeyboardShortcuts" );
        Overrides.clear();

        for ( const auto &strID : Settings.childKeys() )
        {
            if ( strID == "drag.model" )
                continue;

            auto &Keys = Overrides[strID];

            for ( const auto &Value : Settings.value( strID ).toList() )
            {
                const QKeySequence Key( QKeyCombination::fromCombined( Value.toInt() ) );

                if ( !Key.isEmpty() && !Keys.contains( Key ) )
                    Keys.append( Key );
            }
        }

        Settings.endGroup();
    }

    void SaveShortcuts( QSettings &Settings, const ShortcutBindings &Overrides )
    {
        Settings.beginGroup( "KeyboardShortcuts" );
        Settings.remove( "" );

        for ( auto It = Overrides.cbegin(); It != Overrides.cend(); ++It )
        {
            QVariantList Values;

            for ( const auto &Key : It.value() )
                Values.append( Key[0].toCombined() );

            Settings.setValue( It.key(), Values );
        }

        Settings.endGroup();
    }

    void BindShortcut( const QString &strID, QAction &Action )
    {
        auto strTip = Action.toolTip();
        const auto strSuffix = " (" + Action.shortcut().toString( QKeySequence::NativeText ) + ")";

        if ( strTip.endsWith( strSuffix ) )
            strTip.chop( strSuffix.size() );

        AddTarget( Action, strID, strTip );
    }

    void BindShortcut( const QString &strID, QShortcut &Shortcut )
    {
        AddTarget( Shortcut, strID );
    }

    void BindGestureTip( QObject &Target, const QString &strID, const QString &strTip )
    {
        AddTarget( Target, strID, strTip, true );
    }

    void ApplyShortcuts( const ShortcutBindings &Overrides )
    {
        Active = Overrides;

        for ( const auto &Target : std::as_const( Targets ) )
            if ( Target.pObject )
                UpdateTarget( Target );
    }

    void RegisterEditorShortcuts( QWidget &Editor, const ShortcutBindings &Overrides )
    {
        // Peter: Capture the platform's shortcuts after the menus and toolbars have added their alternate keys.
        static const QMap<QString, QString> IDs{
            { "Previous Map", "window.previous" },
            { "Next Map", "window.next" },
            { "New", "file.new" },
            { "Open", "file.open" },
            { "Save", "file.save" },
            { "Save As", "file.saveAs" },
            { "Repeat MAP Export", "file.repeatExport" },
            { "Export DXF", "file.dxf" },
            { "Run Map", "file.run" },
            { "Close", "file.close" },
            { "Undo", "edit.undo" },
            { "Redo", "edit.redo" },
            { "Cut", "edit.cut" },
            { "Copy", "edit.copy" },
            { "Paste", "edit.paste" },
            { "Delete", "edit.delete" },
            { "Clear Selection", "edit.clear" },
            { "Group", "edit.group" },
            { "Ungroup", "edit.ungroup" },
            { "Ignore Groups", "edit.ignoreGroups" },
            { "Choose Entity Color", "edit.color" },
            { "Object Properties", "edit.properties" },
            { "Snap to Grid", "map.snap" },
            { "Show Grid", "map.grid" },
            { "Smaller Grid", "map.smaller" },
            { "Larger Grid", "map.larger" },
            { "Go to Brush Number", "map.brush" },
            { "Check for Problems", "map.check" },
            { "Transparent NULL Faces", "view.transparentNullFaces" },
            { "Pick Workplane for 2D Views", "view.workplane" },
            { "Maximize/Restore View", "view.maximize" },
            { "Autosize 4 Views", "view.autosize" },
            { "Center Views on Selection", "view.center" },
            { "Quick Hide", "view.hide" },
            { "QuickHide Unselect", "view.hideOthers" },
            { "Restore Hidden", "view.restore" },
            { "Lock UV coordinates during vertex manipulation", "view.uvLock" },
            { "Edit Pivot", "tools.pivot" },
            { "Weld Vertices", "tools.weld" },
            { "Split Face", "tools.split" },
            { "Scale Vertices", "tools.vertexScale" },
            { "Triangulate", "tools.triangulate" },
            { "Snap by Vertex", "tools.snapVertex" },
            { "Carve", "tools.carve" },
            { "Make Hollow", "tools.hollow" },
            { "Merge Brushes", "tools.merge" },
            { "Tie to Entity", "tools.tie" },
            { "Move to World", "tools.world" },
            { "Texture Application", "tools.face" },
            { "Texture Lock", "tools.textureLock" },
            { "Snap Selected to Grid", "tools.snapSelected" },
            { "Transform", "tools.transform" },
            { "Flip Horizontally", "tools.flipH" },
            { "Flip Vertically", "tools.flipV" },
            { "Rotate 90 degrees clockwise", "tools.clockwise" },
            { "Create Prefab", "tools.prefab" },
            { "Help Topics", "help.topics" },
            { "Selection", "tools.selection" },
            { "Magnify", "tools.zoom" },
            { "Camera", "tools.camera" },
            { "Block", "tools.block" },
            { "Entity", "tools.entity" },
            { "Clip", "tools.clip" },
            { "Vertex", "tools.vertex" },
            { "Decal", "tools.decal" },
            { "Apply Current Texture", "tools.apply" },
            { "Terrain", "tools.terrain" },
            { "Extrude Face", "tools.extrude" },
            { "Polygon", "tools.polygon" },
            { "Cordon Bounds", "tools.cordon" },
            { "Rotate 90 degrees counterclockwise", "tools.counterclockwise" } };

        ApplyShortcuts( Overrides );

        for ( auto pAction : Editor.findChildren<QAction *>() )
        {
            const auto strName = pAction->text().remove( '&' ).remove( "..." );
            const auto strID = IDs.value( strName );

            if ( strID.isEmpty() || pAction->property( "sharedMapAction" ).toBool() )
                continue;

            auto Keys = pAction->shortcuts();

            if ( strID == "window.previous" )
                Keys.append( QKeySequence( "Ctrl+Shift+Tab" ) );
            else if ( strID == "window.next" )
                Keys.append( QKeySequence( "Ctrl+Tab" ) );

            CommandsList().insert( strID, { strID, strName, "Editor", Keys } );
            BindShortcut( strID, *pAction );
        }
    }

    void AddShortcutPage( QTabWidget &Tabs, ShortcutBindings &Draft )
    {
        Tabs.addTab( new CShortcutPage( Draft ), QObject::tr( "Keyboard Shortcuts" ) );
    }

    bool ShortcutMatches( const QString &strID, const QKeyEvent &Event )
    {
        return Bindings( strID, Active ).contains( EventKey( Event ) );
    }

    bool GestureActive( const QString &strID, Qt::KeyboardModifiers Modifiers )
    {
        if ( !Modifiers )
            return false;

        for ( const auto &Key : Bindings( strID, Active ) )
            if ( Modifiers.testFlags( Key[0].keyboardModifiers() ) )
                return true;

        return false;
    }

    QString ShortcutLabel( const QString &strID )
    {
        const auto &Keys = Bindings( strID, Active );

        if ( Keys.isEmpty() )
            return QObject::tr( "Unassigned" );

        if ( Keys.front() == QKeySequence( Qt::Key_Return ) )
            return QObject::tr( "Enter" );

        if ( Keys.front() == QKeySequence( Qt::Key_Escape ) )
            return QObject::tr( "Escape" );

        return KeyText( Keys.front() );
    }
}
