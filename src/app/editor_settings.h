#pragma once

#include <QJsonObject>
#include <QTimer>
#include <QVariant>

#include <functional>

class QWidget;
class QDir;

namespace claw
{

class CEditorSettings
{
public:
    using Import = std::function<QString( CEditorSettings & )>;

    CEditorSettings();
    explicit CEditorSettings( const QJsonObject &Values );
    ~CEditorSettings();

    QString Open( const QString &strDirectory, const Import &fnImport = {} );
    QVariant Value( const QString &strKey, const QVariant &Default = {} ) const;
    bool Contains( const QString &strKey ) const;
    void SetValue( const QString &strKey, const QVariant &Value );
    QString MapKey( const QString &strGroup, QString strPath );
    void Remove( const QString &strKey );
    QStringList Keys( const QString &strGroup ) const;
    bool Sync();
    const QJsonObject &Values() const;
    bool Commit( const QJsonObject &Before, const QJsonObject &Draft );
    QString Directory() const;
    QStringList TakeWarnings();
    void Warn( const QString &strMessage );

private:
    QString Load( const QDir &Directory, const Import &fnImport );
    QJsonObject m_Original;
    QJsonObject m_Data;
    QByteArray m_OriginalBars;
    QByteArray m_Bars;
    bool m_bBlocked = false;
    bool m_bDirty = false;
    QString m_strDirectory;
    QStringList m_Warnings;
    QTimer m_Timer;
};

CEditorSettings &EditorSettings();
void RememberAutosaveDirectory( CEditorSettings &Settings, const QString &strDirectory );

QVariantMap WindowGeometry( const QWidget &Window );
bool RestoreWindowGeometry( QWidget &Window, const QVariant &Value );
QVariantMap UpgradeMapLayout( const QVariantMap &Saved );

}
