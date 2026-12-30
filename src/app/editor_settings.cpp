#include "editor_settings.h"
#include "settings_json.h"
#include "settings_storage.h"

#include <limits>
#include <utility>

#include <QCryptographicHash>
#include <QDir>
#include <QLockFile>

namespace claw
{

namespace
{

QJsonValue Lookup( QJsonValue Value, const QStringList &Fields )
{
    for ( const auto &strField : Fields )
        Value = Value.toObject().value( strField );

    return Value;
}

// Peter: I compare against what this instance actually loaded. A stale
// window closing later mustn't undo a manual edit or a second window's save.
QJsonValue MergeChanges( const QJsonValue &Original, const QJsonValue &Edited, const QJsonValue &Disk, bool &bConflict )
{
    if ( Original == Edited || Edited == Disk )
        return Disk;

    if ( Disk == Original )
        return Edited;

    if ( ( Original.isObject() || Original.isUndefined() ) && Edited.isObject() && Disk.isObject() )
    {
        const auto Before = Original.toObject();
        const auto After = Edited.toObject();
        auto Result = Disk.toObject();
        auto Keys = Before.keys() + After.keys();
        Keys.removeDuplicates();

        for ( const auto &strKey : Keys )
            Result.insert( strKey, MergeChanges( Before.value( strKey ), After.value( strKey ), Result.value( strKey ), bConflict ) );

        return Result;
    }

    bConflict = true;

    return Disk;
}

}

CEditorSettings &EditorSettings()
{
    static CEditorSettings Settings;

    return Settings;
}

CEditorSettings::CEditorSettings()
{
    m_Timer.setSingleShot( true );
    QObject::connect( &m_Timer, &QTimer::timeout, &m_Timer, [this]
                      {
                          Sync();
                      } );
}

CEditorSettings::CEditorSettings( const QJsonObject &Values )
    : m_Data( Values )
{
}

const QJsonObject &CEditorSettings::Values() const
{
    return m_Data;
}

bool CEditorSettings::Commit( const QJsonObject &Before, const QJsonObject &Draft )
{
    // Peter: The Options dialog can stay open while other windows write
    // settings. Only publish its edits after the complete save succeeds.
    bool bConflict = false;
    const auto Merged = MergeChanges( Before, Draft, m_Data, bConflict ).toObject();

    if ( bConflict || m_bBlocked )
        return false;

    const auto Previous = m_Data;
    const bool bDirty = m_bDirty;
    m_Data = Merged;
    m_bDirty = bDirty || Previous != Merged;

    if ( Sync() )
        return true;

    m_Data = Previous;
    m_bDirty = bDirty;

    if ( bDirty )
        m_Timer.start( 500 );

    return false;
}

CEditorSettings::~CEditorSettings()
{
    Sync();
}

QString CEditorSettings::Open( const QString &strDirectory, const Import &fnImport )
{
    if ( !Sync() )
        return QObject::tr( "Could not save changes in %1." ).arg( m_strDirectory );

    const QDir Directory( strDirectory );
    const QFileInfo Folder( strDirectory );
    const auto strLock = Directory.filePath( ".settings.lock" );
    QLockFile Lock( strLock );

    if ( strDirectory.isEmpty() || !Directory.isAbsolute() || Folder.isSymLink() || Folder.isJunction() || !Directory.mkpath( "." ) ||
         !SafeFile( strLock ) || !Lock.tryLock( 5000 ) )
        return QObject::tr( "Cannot open settings in %1. Check permissions and other open instances." ).arg( strDirectory );

    m_Data = {};
    m_Original = {};
    m_Bars.clear();
    m_OriginalBars.clear();
    m_bDirty = false;
    m_bBlocked = false;
    m_Warnings.clear();
    m_strDirectory.clear();
    const auto strProblem = Load( Directory, fnImport );

    if ( !strProblem.isEmpty() )
        return strProblem;

    m_Original = m_Data;
    m_OriginalBars = m_Bars;
    m_bDirty = false;
    m_strDirectory = Directory.absolutePath();

    return {};
}

bool CEditorSettings::Sync()
{
    m_Timer.stop();

    if ( m_strDirectory.isEmpty() || ( !m_bDirty && m_OriginalBars == m_Bars ) )
        return true;

    const QDir Directory( m_strDirectory );
    const QFileInfo Folder( m_strDirectory );
    const auto strLock = Directory.filePath( ".settings.lock" );
    QLockFile Lock( strLock );

    if ( Folder.isSymLink() || Folder.isJunction() || !SafeFile( strLock ) || !Lock.tryLock( 1500 ) )
    {
        Warn( QObject::tr( "Could not lock the settings directory %1." ).arg( m_strDirectory ) );

        return false;
    }

    if ( m_OriginalBars != m_Bars )
    {
        SaveWindowState( m_strDirectory, m_OriginalBars, m_Bars );
        m_OriginalBars = m_Bars;
    }

    if ( !m_bDirty )
        return true;

    const auto strPath = Directory.filePath( "Editor.json" );
    QJsonObject Disk;

    if ( m_bBlocked || !ReadConfiguration( strPath, Disk ) )
    {
        Warn( QObject::tr( "Could not safely update %1. The file was left alone." ).arg( strPath ) );

        return false;
    }

    bool bConflict = false;
    const auto Updated = MergeChanges( m_Original, m_Data, Disk, bConflict ).toObject();

    if ( bConflict )
    {
        Warn( QObject::tr( "Another editor changed the same settings in %1. Reopen Claw to reload them." ).arg( strPath ) );

        return false;
    }

    if ( Updated != Disk && !SaveConfiguration( strPath, Disk, Updated ) )
    {
        Warn( QObject::tr( "Could not save %1. Check permissions and available space." ).arg( strPath ) );

        return false;
    }

    m_Original = m_Data;
    m_bDirty = false;

    return true;
}

QVariant CEditorSettings::Value( const QString &strKey, const QVariant &Default ) const
{
    if ( strKey == "Layout/bars" )
        return m_Bars.isEmpty() ? Default : QVariant( m_Bars );

    const auto Data = Lookup( m_Data, SettingPath( strKey ) );

    if ( Data.isUndefined() )
        return Default;

    const auto Result = DecodeSetting( strKey, Data );

    if ( !Result.isValid() )
        return Default;

    switch ( Default.typeId() )
    {
    case QMetaType::Bool:
        return Data.isBool() ? Result : Default;

    case QMetaType::Int:
        if ( strKey == "Terrain/mode" || strKey == "Primitives/sphere/detail" )
            return Result.toInt() >= 0 ? Result : Default;

        return Data.isDouble() ? Data.toInt( Default.toInt() ) : Default;

    case QMetaType::UInt:
        return Data.isDouble() && Data.toInteger( -1 ) >= 0 && Data.toInteger() <= std::numeric_limits<unsigned int>::max() ? Result : Default;

    case QMetaType::Double:
        return Data.isDouble() ? Result : Default;

    case QMetaType::QString:
        return Data.isString() ? Result : Default;

    default:
        return Result;
    }
}

bool CEditorSettings::Contains( const QString &strKey ) const
{
    return Value( strKey ).isValid();
}

QStringList CEditorSettings::Keys( const QString &strGroup ) const
{
    return Lookup( m_Data, SettingPath( strGroup ) ).toObject().keys();
}

void CEditorSettings::SetValue( const QString &strKey, const QVariant &Value )
{
    if ( strKey == "Layout/bars" )
    {
        if ( Value.isValid() && Value.typeId() != QMetaType::QByteArray )
            return;

        m_Bars = Value.toByteArray();

        return;
    }

    const auto Fields = SettingPath( strKey );
    const auto Data = Value.isValid() ? EncodeSetting( strKey, Value ) : QJsonValue( QJsonValue::Undefined );

    if ( Value.isValid() && ( Data.isUndefined() || ( m_strDirectory.isEmpty() &&
                                                      EncodeSetting( strKey, DecodeSetting( strKey, Data ) ) != Data ) ) )
    {
        Warn( QObject::tr( "Could not represent the setting %1. Its existing value was preserved." ).arg( strKey ) );

        return;
    }

    if ( Lookup( m_Data, Fields ) == Data )
        return;

    AssignSetting( m_Data, Fields, Data );
    m_bDirty = true;

    if ( !m_strDirectory.isEmpty() )
        m_Timer.start( 500 );
}

QString CEditorSettings::MapKey( const QString &strGroup, QString strPath )
{
#ifdef Q_OS_WIN
    if ( strGroup == "cameraViews" || strGroup == "collapsedAutoVisGroups" )
        strPath = strPath.toCaseFolded();
#endif

    const auto strPrefix = "Files/" + strGroup + "/";
    auto Fields = SettingPath( strPrefix + strPath );

    if ( Fields.size() > 3 )
        Fields.removeLast();

    // Peter: Older builds kept only a digest. I can recover the readable
    // key once I know the path, including any associated background images.
    const auto Digest = QCryptographicHash::hash( strPath.toUtf8(), QCryptographicHash::Sha256 ).toHex();
    auto Old = Fields;
    Old.last() = QString::fromLatin1( Digest );
    const auto Entry = Lookup( m_Data, Old );

    if ( !Entry.isUndefined() && Lookup( m_Data, Fields ).isUndefined() )
    {
        AssignSetting( m_Data, Fields, Entry );
        AssignSetting( m_Data, Old, QJsonValue::Undefined );
        m_bDirty = true;

        if ( !m_strDirectory.isEmpty() )
            m_Timer.start( 500 );
    }

    return strPrefix + strPath;
}

void CEditorSettings::Remove( const QString &strKey )
{
    if ( strKey == "Options" )
    {
        for ( const auto *pszSection : { "appearance", "editing", "autosave", "camera", "grid" } )
        {
            const auto Keys = m_Data.value( pszSection ).toObject().keys();

            for ( const auto &strName : Keys )
                if ( strName != "locations" )
                    SetValue( "Options/" + strName, {} );
        }

        return;
    }

    SetValue( strKey, {} );
}

QString CEditorSettings::Directory() const
{
    return m_strDirectory;
}

QStringList CEditorSettings::TakeWarnings()
{
    return std::exchange( m_Warnings, {} );
}

void CEditorSettings::Warn( const QString &strMessage )
{
    if ( m_Warnings.contains( strMessage ) )
        return;

    m_Warnings.append( strMessage );
    qWarning().noquote() << strMessage;
}

}
