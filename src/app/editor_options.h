#pragma once

#include "view_state.h"
#include "keyboard_shortcuts.h"

#include <functional>

class QDialog;
class QSettings;
class QTabWidget;

namespace claw
{
    void ApplyDialogStyle( QDialog &Dialog );

    bool DarkEditorStyleActive();

    enum class EditorTheme
    {
        Light,
        Dark,
        SteamOlive
    };

    struct EditorOptions_t
    {
        EditorTheme Theme = EditorTheme::Light;
        bool bIndependentWindows = false;
        bool bMultipleObjectProperties = false;
        bool bShowRoomDialog = true;
        bool bModernEntityProperties = false;
        bool bLoadWindowPositions = true;
        bool bStretchArches = true;
        bool bFaceAlignedNewTextures = false;
        int nNewMapGridSize = ViewState_t::DEFAULT_GRID_SIZE;
        int nHistoryLength = 50;
        bool bAutosaveEnabled = true;
        int nAutosaveMinutes = 5;
        QString strAutosaveDirectory;
        int nAutosaveIterations = 5;
        int nAutosaveMegabytes = 100;
        ViewPreferences_t Views;
        ShortcutBindings Shortcuts;

        void Load( QSettings &Settings );
        void Save( QSettings &Settings ) const;
        void ApplyAppearance() const;
        void AddPages( QTabWidget &Tabs, const std::function<void( QColor )> &fnBackground = {} );
    };
}
