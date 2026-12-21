#pragma once

#include <QKeySequence>
#include <QMap>

class QAction;
class QKeyEvent;
class QSettings;
class QShortcut;
class QTabWidget;
class QWidget;

namespace claw
{
    using ShortcutBindings = QMap<QString, QList<QKeySequence>>;

    void LoadShortcuts( QSettings &Settings, ShortcutBindings &Overrides );
    void SaveShortcuts( QSettings &Settings, const ShortcutBindings &Overrides );
    void RegisterEditorShortcuts( QWidget &Editor, const ShortcutBindings &Overrides );
    void ApplyShortcuts( const ShortcutBindings &Overrides );
    void BindShortcut( const QString &strID, QAction &Action );
    void BindShortcut( const QString &strID, QShortcut &Shortcut );
    void AddShortcutPage( QTabWidget &Tabs, ShortcutBindings &Draft );

    bool ShortcutMatches( const QString &strID, const QKeyEvent &Event );
    bool GestureActive( const QString &strID, Qt::KeyboardModifiers Modifiers );
    QString ShortcutLabel( const QString &strID );
    void BindGestureTip( QObject &Target, const QString &strID, const QString &strTip );
}
