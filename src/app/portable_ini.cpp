#include "application_identity.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QTemporaryDir>

namespace claw
{

namespace
{

constexpr auto EXTRA_KEY = "Storage/privateSettings";
constexpr auto EXTRA_VALUES = "Editor/privateSettings";

bool HasOpaqueText( const QString &strText )
{
    static const QRegularExpression Pattern(
        R"(@(?:ByteArray|Variant|String|DateTime|Rect|Size|Point)\(|[\x00-\x08\x0b\x0c\x0e-\x1f\x7f])"
        R"(|\\(?:x[0-9a-f]{1,4}(?![a-z0-9])|0)|\b0x[0-9a-f]+|#[0-9a-f]{3,8}\b)"
        R"(|[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}|[0-9a-f]{32,}|\b(?=[0-9a-f]{8,}\b)[0-9]*[a-f][0-9a-f]*\b)",
        QRegularExpression::CaseInsensitiveOption );

    return Pattern.match( strText ).hasMatch();
}

bool IsPlainIni( const QByteArray &Data )
{
    if ( !Data.isValidUtf8() )
        return false;

    const auto strText = QString::fromUtf8( Data );

    for ( const auto &strLine : strText.split( '\n' ) )
    {
        const auto iSeparator = strLine.indexOf( '=' );
        auto strKey = strLine.left( iSeparator );

        // Peter: Qt separates key groups with a backslash. A pane numbered
        // zero is a normal group, even though its suffix looks like a null.
        if ( strKey.contains( '%' ) || HasOpaqueText( strKey.replace( '\\', '/' ) ) ||
             ( iSeparator >= 0 && HasOpaqueText( strLine.mid( iSeparator + 1 ) ) ) )
            return false;
    }

    return true;
}

bool IsPlainScalar( const QVariant &Value )
{
    switch ( Value.metaType().id() )
    {
    case QMetaType::Bool:
    case QMetaType::Double:
    case QMetaType::Float:
    case QMetaType::Int:
    case QMetaType::UInt:
    case QMetaType::LongLong:
    case QMetaType::ULongLong:
    case QMetaType::QString:
        return !HasOpaqueText( Value.toString() );

    default:
        return false;
    }
}

bool IsPlainSetting( const QString &strKey, const QVariant &Value )
{
    static const QRegularExpression EscapedKey( "[^a-zA-Z0-9_./-]" );

    if ( strKey == EXTRA_KEY || EscapedKey.match( strKey ).hasMatch() || HasOpaqueText( strKey ) )
        return false;

    const int iType = Value.metaType().id();

    if ( iType != QMetaType::QStringList && iType != QMetaType::QVariantList )
        return IsPlainScalar( Value );

    for ( const auto &Item : Value.toList() )
        if ( !IsPlainScalar( Item ) )
            return false;

    return true;
}

// Peter: I let Qt handle the original INI syntax, including escaped quotes,
// Unicode and lists. Its INI codec takes a filename, so I use a private scratch
// file and check the complete output before letting it reach Editor.ini.
// https://doc.qt.io/qt-6/qsettings.html#registerFormat
QString ScratchPath()
{
    return QDir( PortableDataDirectory() ).filePath( ".ini-XXXXXX" );
}

bool ReadPortableIni( QIODevice &File, QSettings::SettingsMap &Values )
{
    QTemporaryDir Scratch( ScratchPath() );

    if ( !Scratch.isValid() )
        return false;

    QFile Copy( Scratch.filePath( "read.ini" ) );
    const auto Data = File.readAll();

    if ( Data.size() != File.size() || !Copy.open( QIODevice::WriteOnly ) || Copy.write( Data ) != Data.size() || !Copy.flush() )
        return false;

    Copy.close();
    QSettings Input( Copy.fileName(), QSettings::IniFormat );

    if ( Input.value( EXTRA_KEY ).toBool() )
    {
        auto Layout = OpenLayoutSettings();
        Values = Layout.value( EXTRA_VALUES ).toMap();

        if ( Values.isEmpty() )
            qWarning( "Some private editor settings are missing from the portable layout." );
    }

    for ( const auto &strKey : Input.allKeys() )
    {
        if ( strKey != EXTRA_KEY )
            Values.insert( strKey, Input.value( strKey ) );
    }

    return Input.status() == QSettings::NoError;
}

bool WritePortableIni( QIODevice &File, const QSettings::SettingsMap &Values )
{
    QTemporaryDir Scratch( ScratchPath() );

    if ( !Scratch.isValid() )
        return false;

    QSettings Output( Scratch.filePath( "write.ini" ), QSettings::IniFormat );
    QVariantMap Extra;

    for ( auto It = Values.cbegin(); It != Values.cend(); ++It )
    {
        if ( IsPlainSetting( It.key(), It.value() ) )
            Output.setValue( It.key(), It.value() );
        else
            Extra.insert( It.key(), It.value() );
    }

    if ( !Extra.isEmpty() )
        Output.setValue( EXTRA_KEY, true );

    QByteArray Data;

    if ( !Values.isEmpty() )
    {
        Output.sync();
        QFile Copy( Output.fileName() );

        if ( Output.status() != QSettings::NoError || !Copy.open( QIODevice::ReadOnly ) )
            return false;

        Data = Copy.readAll();

        if ( Data.size() != Copy.size() || !IsPlainIni( Data ) )
        {
            qWarning( "Cannot save portable preferences as plain text. Keeping the last saved Editor.ini." );

            return false;
        }
    }

    // Peter: I keep unexpected fields in their original types. If the private
    // write fails, Qt must leave the previous INI in place.
    auto Layout = OpenLayoutSettings();

    if ( !Extra.isEmpty() || Layout.contains( EXTRA_VALUES ) )
    {
        if ( Extra.isEmpty() )
            Layout.remove( EXTRA_VALUES );
        else
            Layout.setValue( EXTRA_VALUES, Extra );

        Layout.sync();

        if ( Layout.status() != QSettings::NoError )
            return false;
    }

    return File.write( Data ) == Data.size();
}

QSettings::Format PortableFormat()
{
    static const auto Format = QSettings::registerFormat( "ini", ReadPortableIni, WritePortableIni );

    return Format;
}

}

bool UsesIniSettings( const QSettings &Settings )
{
    return Settings.format() == QSettings::IniFormat || Settings.format() == PortableFormat();
}

QSettings OpenPortableSettings()
{
    return QSettings( QDir( PortableDataDirectory() ).filePath( "Editor.ini" ), PortableFormat() );
}

bool EnsureReadableSettings( QSettings &Settings )
{
    QFile File( Settings.fileName() );

    Settings.sync();

    if ( Settings.status() != QSettings::NoError )
        return false;

    if ( !File.exists() )
        return true;

    if ( !File.open( QIODevice::ReadOnly ) )
        return false;

    const auto Data = File.readAll();

    if ( Data.size() != File.size() )
        return false;

    File.close();

    if ( IsPlainIni( Data ) )
        return true;

    const auto strBackup = Settings.fileName() + ".bak";

    if ( !QFileInfo( strBackup ).isFile() && !QFile::copy( Settings.fileName(), strBackup ) )
        return false;

    // Peter: Older builds could leave a single opaque value under an
    // unfamiliar key. Force a guarded save even if no known setting changed.
    const auto Keys = Settings.allKeys();

    if ( Keys.isEmpty() )
        return false;

    Settings.setValue( Keys.first(), Settings.value( Keys.first() ) );
    Settings.sync();

    return Settings.status() == QSettings::NoError;
}

}
