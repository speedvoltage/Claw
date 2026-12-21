#pragma once

#include "assets/fgd.h"
#include "game_engine.h"

#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>
#include <functional>

class QColor;
class QSettings;
class QWidget;

namespace pble
{
    struct EditorOptions_t;

    struct LightDefinitionSources_t
    {
        QStringList Global;
        QStringList Map;
    };

    QMap<QString, int> DefaultTextureTransparency();

    struct GameProfile_t
    {
        QString strID;
        QString strName;
        GameEngine Engine{};
        QString strGameDirectory;
        QString strModDirectory;
        QString strExecutable;
        QString strMapDirectory;
        QString strDefaultPointClass;
        QString strDefaultBrushClass;
        QStringList FGDFiles;
        QStringList WADFiles;
        QString strCSG;
        QString strBSP;
        QString strVIS;
        QString strRAD;
        QString strBaseGameDirectory;
        QString strRMFDirectory;
        QMap<QString, int> TextureTransparency = DefaultTextureTransparency();
        int nNullTransparency = 65;

        QStringList ResourceRoots() const;
        QString CompiledMapPath( const QString &strSourcePath, const QString &strFilename ) const;
        bool UsesValveRAD() const;
        LightDefinitionSources_t LightDefinitionSources( const QString &strSourcePath ) const;
        QStringList LightDefinitionFiles( const QString &strSourcePath, const QStringList &ExplicitFiles = {} ) const;
        QString ResourcePath( const QString &strFile ) const;

        bool operator==( const GameProfile_t & ) const = default;
    };

    struct GameProfiles_t
    {
        QList<GameProfile_t> Profiles;
        QString strDefaultID;
        QStringList WADFiles;

        const GameProfile_t *Find( const QString &strID ) const;

        bool operator==( const GameProfiles_t & ) const = default;
    };

    GameProfiles_t LoadGameProfiles( const QSettings &Settings );
    FGDReadResult LoadProfileClasses( const GameProfile_t &Profile );
    void SaveGameProfiles( QSettings &Settings, const GameProfiles_t &Profiles );
    bool EditGameProfiles( QWidget &Parent, GameProfiles_t &Profiles );
    void EditOptions( QWidget &Parent, EditorOptions_t &Options, GameProfiles_t &Profiles, const QString &strActiveProfile,
                      const std::function<void( bool )> &fnApplied, const std::function<void( QColor )> &fnBackground = {} );
}
