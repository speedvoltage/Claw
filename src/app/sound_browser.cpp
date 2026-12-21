#include "sound_browser.h"

#include "game_profiles.h"
#include "pack_directory.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QTimer>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QUrl>
#include <QtEndian>

#include <algorithm>
#include <atomic>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <roapi.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Media.Core.h>
#include <winrt/Windows.Media.Playback.h>
#include <mfreadwrite.h>
#include <wrl/client.h>
#endif

namespace pble
{
    namespace
    {
        class CMountedSounds
        {
        public:
            explicit CMountedSounds( const GameProfile_t &Profile )
                : m_Roots( Profile.ResourceRoots() )
            {
            }

            QString File( QString strKey, QString *pOwner = nullptr )
            {
                strKey = QDir::cleanPath( strKey.trimmed().replace( '\\', '/' ) );

                if ( strKey.startsWith( "sound/", Qt::CaseInsensitive ) )
                    strKey.remove( 0, 6 );

                if ( strKey.isEmpty() || strKey == "." || strKey == ".." || strKey.startsWith( "../" ) || strKey.contains( ':' ) || !QDir::isRelativePath( strKey ) )
                    return {};

                for ( const auto &strRoot : m_Roots )
                {
                    const auto strFolder = QFileInfo( QDir( strRoot ).filePath( "sound" ) ).canonicalFilePath();

                    if ( !strFolder.isEmpty() )
                    {
                        const auto strAbsolute = QFileInfo( QDir( strFolder ).filePath( strKey ) ).canonicalFilePath();
                        const auto strRelative = QDir( strFolder ).relativeFilePath( strAbsolute );

                        if ( !strAbsolute.isEmpty() && QDir::isRelativePath( strRelative ) && !strRelative.startsWith( "../" ) &&
                             QFileInfo( strAbsolute ).isFile() )
                        {
                            if ( pOwner )
                                *pOwner = strRoot;

                            return strAbsolute;
                        }
                    }

                    auto IndexValue = m_Packed.find( strRoot );

                    if ( IndexValue == m_Packed.end() )
                    {
                        IndexValue = m_Packed.insert( strRoot, {} );
                        auto Packs = QDir( strRoot ).entryInfoList( { "pak*.pak" }, QDir::Files, QDir::Name | QDir::Reversed );
                        const auto fnNumber = []( const QFileInfo &Pack )
                        {
                            bool bOk;
                            const int iValue = Pack.baseName().sliced( 3 ).toInt( &bOk );

                            return bOk ? iValue : -1;
                        };

                        std::stable_sort( Packs.begin(), Packs.end(), [&]( const auto &A, const auto &B )
                                          {
                                              return fnNumber( A ) > fnNumber( B );
                                          } );

                        for ( const auto &Pack : Packs )
                        {
                            QFile Archive( Pack.absoluteFilePath() );
                            VisitPackEntries( Archive, [&]( const QString &strName, PackEntry_t )
                                              {
                                                  if ( strName.startsWith( "sound/", Qt::CaseInsensitive ) )
                                                      IndexValue->tryEmplace( strName.sliced( 6 ).toCaseFolded(), Pack.absoluteFilePath() );

                                                  return true;
                                              } );
                        }
                    }

                    const auto strPack = IndexValue->value( strKey.toCaseFolded() );

                    if ( !strPack.isEmpty() )
                    {
                        if ( pOwner )
                            *pOwner = strRoot;

                        return strPack + "!/sound/" + strKey;
                    }
                }

                return {};
            }

        private:
            QStringList m_Roots;
            QHash<QString, QHash<QString, QString>> m_Packed;
        };

        QString LocalSoundFile( const QString &strPath, std::unique_ptr<QTemporaryDir> &pTemporary, qint64 nSizeLimit = 256 * 1024 * 1024 )
        {
            const auto iMarker = strPath.lastIndexOf( ".pak!/", -1, Qt::CaseInsensitive );

            if ( iMarker < 0 )
                return strPath;

            QFile Archive( strPath.first( iMarker + 4 ) );
            const auto Entry = FindPackEntry( Archive, strPath.sliced( iMarker + 6 ) );

            if ( !Entry || Entry->nSize > nSizeLimit || !Archive.seek( Entry->iOffset ) )
                return {};

            pTemporary = std::make_unique<QTemporaryDir>( QDir::temp().filePath( "claw-sound-XXXXXX" ) );

            if ( !pTemporary->isValid() )
                return {};

            QFile Staged( pTemporary->filePath( "sample." + QFileInfo( strPath ).suffix() ) );

            if ( !Staged.open( QIODevice::WriteOnly | QIODevice::NewOnly ) )
                return {};

            for ( qint64 iLeft = Entry->nSize; iLeft > 0; )
            {
                const auto Block = Archive.read( std::min<qint64>( iLeft, 65536 ) );

                if ( Block.isEmpty() || Staged.write( Block ) != Block.size() )
                    return {};

                iLeft -= Block.size();
            }

            if ( !Staged.flush() )
                return {};

            return Staged.fileName();
        }

        void AddSentences( CMountedSounds &Sounds, const QString &strRoot, const QString &strSentences,
                           QList<BrowserSound_t> &ResultValue, QSet<QString> &Known, bool bIncludeGroups )
        {
            std::unique_ptr<QTemporaryDir> pTemporary;
            QFile File( LocalSoundFile( strSentences, pTemporary, 8 * 1024 * 1024 ) );

            if ( !File.open( QIODevice::ReadOnly ) || File.size() > 8 * 1024 * 1024 )
                return;

            static const QRegularExpression Parameters( "\\([^)]*\\)" );
            static const QRegularExpression Spaces( "\\s+" );
            static const QRegularExpression GroupPattern( "^!(.+?)(\\d+)$" );
            QHash<QString, QString> Samples;
            QSet<QString> Groups;

            while ( !File.atEnd() )
            {
                const auto strLine = QString::fromLatin1( File.readLine() ).section( "//", 0, 0 ).trimmed();

                if ( strLine.isEmpty() )
                    continue;

                auto Words = QString( strLine ).remove( Parameters ).split( Spaces, Qt::SkipEmptyParts );

                if ( Words.size() < 2 )
                    continue;

                const auto strKey = "!" + Words.takeFirst();

                if ( Known.contains( strKey.toCaseFolded() ) )
                    continue;

                Known.insert( strKey.toCaseFolded() );
                QString strPrefix = "vox/";
                QStringList Files;

                for ( auto strWord : Words )
                {
                    const auto iSlash = strWord.lastIndexOf( '/' );

                    if ( iSlash >= 0 )
                    {
                        strPrefix = strWord.left( iSlash + 1 );
                        strWord.remove( 0, iSlash + 1 );
                    }

                    while ( strWord.endsWith( ',' ) || strWord.endsWith( '.' ) )
                        strWord.chop( 1 );

                    if ( !strWord.isEmpty() )
                    {
                        const auto strPath = strPrefix + strWord + ".wav";
                        auto Found = Samples.find( strPath );

                        if ( Found == Samples.end() )
                            Found = Samples.insert( strPath, Sounds.File( strPath ) );

                        const auto &strResolved = Found.value();

                        if ( !strResolved.isEmpty() )
                            Files.push_back( strResolved );
                    }
                }

                if ( bIncludeGroups && !Files.isEmpty() )
                {
                    const auto strGroup = GroupPattern.match( strKey ).captured( 1 );

                    if ( !strGroup.isEmpty() && !Groups.contains( strGroup.toCaseFolded() ) )
                    {
                        Groups.insert( strGroup.toCaseFolded() );
                        ResultValue.push_back( { strGroup, QObject::tr( "Sentence groups" ), strRoot, Files, {} } );
                    }
                }

                ResultValue.push_back( { strKey, QObject::tr( "Sentences" ), strRoot, Files, {} } );
            }
        }

        void AddSoundScripts( const GameProfile_t &Profile, CMountedSounds &Sounds, const SoundBinding_t &BindingValue,
                              QList<BrowserSound_t> &ResultValue, QSet<QString> &Known )
        {
            const bool bLandscapes = BindingValue.KindValue == SoundKind::Soundscapes;
            const auto strManifest = bLandscapes ? QStringLiteral( "scripts/soundscapes_manifest.txt" ) : QStringLiteral( "scripts/game_sounds_manifest.txt" );
            QStringList Names;
            QFile Listing( Profile.ResourcePath( strManifest ) );

            if ( Listing.open( QIODevice::ReadOnly ) && Listing.size() <= 2 * 1024 * 1024 )
            {
                static const QRegularExpression FileKey(
                    R"re(^\s*"?(?:file|precache_file|preload_file)"?\s+"?([^"\s]+\.txt)"?)re",
                    QRegularExpression::CaseInsensitiveOption | QRegularExpression::MultilineOption );
                auto Matches = FileKey.globalMatch( QString::fromUtf8( Listing.readAll() ) );

                while ( Matches.hasNext() )
                {
                    const auto strPath = QDir::cleanPath( Matches.next().captured( 1 ).replace( '\\', '/' ) );

                    if ( strPath.startsWith( "scripts/", Qt::CaseInsensitive ) )
                        Names.push_back( strPath );
                }
            }

            if ( bLandscapes && !BindingValue.strMapFile.isEmpty() )
                Names.push_back( "scripts/soundscapes_" + QFileInfo( BindingValue.strMapFile ).completeBaseName() + ".txt" );

            Names.removeDuplicates();
            static const QRegularExpression Tokens( R"re(//[^\n]*|"([^"]*)"|([{}])|([^\s{}"]+))re" );

            for ( const auto &strName : Names )
            {
                QFile File( Profile.ResourcePath( strName ) );

                if ( !File.open( QIODevice::ReadOnly ) || File.size() > 8 * 1024 * 1024 )
                    continue;

                const auto Roots = Profile.ResourceRoots();
                const auto Owner = std::find_if( Roots.begin(), Roots.end(), [&]( const QString &strRoot )
                                                 {
                                                     return QFileInfo( QDir( strRoot ).filePath( strName ) ).isFile();
                                                 } );

                auto It = Tokens.globalMatch( QString::fromUtf8( File.readAll() ) );
                QString strPending;
                QString strKey;
                QStringList Recordings;
                int iDepth = 0;

                while ( It.hasNext() )
                {
                    const auto Match = It.next();

                    if ( Match.captured().startsWith( "//" ) )
                        continue;

                    const auto strValue = Match.captured( Match.lastCapturedIndex() );

                    if ( strValue == "{" )
                    {
                        if ( iDepth++ == 0 )
                        {
                            strKey = strPending;
                            Recordings.clear();
                        }
                    }
                    else if ( strValue == "}" )
                    {
                        if ( iDepth <= 0 || --iDepth || strKey.isEmpty() || Known.contains( strKey.toCaseFolded() ) )
                            continue;

                        Known.insert( strKey.toCaseFolded() );
                        ResultValue.push_back( { strKey, bLandscapes ? QObject::tr( "Soundscapes" ) : QObject::tr( "Game sounds" ), Owner == Roots.end() ? QString{} : *Owner, Recordings, {} } );
                    }
                    else
                    {
                        if ( iDepth > 0 && strPending.compare( "wave", Qt::CaseInsensitive ) == 0 )
                        {
                            auto strPath = strValue;

                            while ( !strPath.isEmpty() && QStringLiteral( "*#@><^)}$?" ).contains( strPath.front() ) )
                                strPath.remove( 0, 1 );

                            const auto strResolved = Sounds.File( strPath );

                            if ( !strResolved.isEmpty() )
                                Recordings.push_back( strResolved );
                        }

                        strPending = strValue;
                    }
                }
            }
        }

#ifdef Q_OS_WIN
        using Microsoft::WRL::ComPtr;

        class CMediaRuntime
        {
        public:
            CMediaRuntime()
            {
                m_iApartment = RoInitialize( RO_INIT_SINGLETHREADED );

                if ( SUCCEEDED( m_iApartment ) || m_iApartment == RPC_E_CHANGED_MODE )
                    m_bActive = SUCCEEDED( MFStartup( MF_VERSION ) );
            }

            ~CMediaRuntime()
            {
                if ( m_bActive )
                    MFShutdown();

                if ( SUCCEEDED( m_iApartment ) )
                    RoUninitialize();
            }

            bool m_bActive{};
            HRESULT m_iApartment{};
        };

        using NativePlayer = winrt::Windows::Media::Playback::MediaPlayer;
        using NativeSource = winrt::Windows::Media::Core::MediaSource;

        enum class AudioState
        {
            Playing,
            Ended,
            Failed
        };
#endif
    }

    SoundBinding_t BindSoundField( const QString &strClassname, const FGDProperty_t &Field, const QString &strMessage,
                                   const QString &strMapFile )
    {
        SoundBinding_t BindingValue{ SoundKind::Files, strClassname.toLower(), QString::fromStdString( Field.strKey ).toLower(),
                                     strMessage, strMapFile, &Field };
        const auto &strName = BindingValue.strClassname;
        const auto &strKey = BindingValue.strKey;

        if ( ( ( strName == "speaker" || strName == "player_hevsentence" ) && strKey == "message" ) ||
             strKey == "sentence" || strKey == "usesentence" || strKey == "unusesentence" || strKey == "refusalsentence" ||
             ( Field.strType == "string" && ( strKey.endsWith( "_sentence" ) || strKey.endsWith( "_sentence_override" ) ) ) ||
             Field.strType == "sentence" )
        {
            BindingValue.KindValue = SoundKind::Sentences;
        }
        else if ( Field.strType == "soundscape" || ( strName.startsWith( "env_soundscape" ) && strKey == "soundscape" ) )
        {
            BindingValue.KindValue = SoundKind::Soundscapes;
        }
        else if ( !Field.Choices.empty() )
        {
            const bool bDoor = strName == "func_door" || strName == "func_door_rotating" || strName == "momentary_door";
            const bool bButton = strName == "func_button" || strName == "func_rot_button" || strName == "momentary_rot_button";
            const bool bPlatform = strName == "func_plat" || strName == "func_platrot" || strName == "func_train" ||
                                   strName == "func_trackchange" || strName == "func_trackautochange";

            if ( ( strName == "speaker" && strKey == "preset" ) ||
                 ( ( bDoor || bPlatform ) && ( strKey == "movesnd" || strKey == "stopsnd" ) ) ||
                 ( ( bButton || strName == "func_tracktrain" ) && strKey == "sounds" ) ||
                 ( strName == "func_rotating" && strKey == "sounds" ) || ( strName == "monster_tentacle" && strKey == "sound" ) ||
                 ( strName == "env_shooter" && strKey == "shootsounds" ) ||
                 ( ( bDoor || bButton ) && ( strKey == "locked_sound" || strKey == "unlocked_sound" ||
                                             strKey == "locked_sentence" || strKey == "unlocked_sentence" ) ) )
                BindingValue.KindValue = SoundKind::Presets;
        }

        return BindingValue;
    }

    static QString PresetSound( const SoundBinding_t &BindingValue, const QString &strValue )
    {
        bool bOk{};
        const int iPreset = strValue.toInt( &bOk );

        if ( !bOk || iPreset < 0 )
            return {};

        if ( BindingValue.strClassname == "monster_tentacle" )
            return QStringList{ "tentacle/te_strike1.wav", "player/pl_dirt1.wav", "player/pl_slosh1.wav" }.value( iPreset );

        if ( BindingValue.strClassname == "env_shooter" )
            return QStringList{ "debris/glass1.wav", "debris/wood1.wav", "debris/metal1.wav",
                                "debris/flesh1.wav", "debris/concrete1.wav" }
                .value( iPreset );

        if ( iPreset == 0 )
            return BindingValue.strClassname == "speaker" ? BindingValue.strMessage : QString{};

        if ( BindingValue.strClassname == "func_rotating" )
            return iPreset <= 5 ? QStringLiteral( "fans/fan%1.wav" ).arg( iPreset ) : QString{};

        const auto fnNameAt = [iPreset]( const QStringList &Names )
        {
            return Names.value( iPreset - 1 );
        };

        const auto &strKey = BindingValue.strKey;

        if ( strKey == "preset" )
            return fnNameAt( { "C1A0_", "C1A1_", "C1A2_", "C1A3_", "C1A4_", "C2A1_", "C2A2_", "C2A3_", "C2A4_",
                               "C2A5_", "C3A1_", "C3A2_" } );

        if ( strKey == "locked_sentence" )
            return fnNameAt( { "NA", "ND", "NF", "NFIRE", "NCHEM", "NRAD", "NCON", "NH", "NG" } );

        if ( strKey == "unlocked_sentence" )
            return fnNameAt( { "EA", "ED", "EF", "EFIRE", "ECHEM", "ERAD", "ECON", "EH" } );

        if ( strKey == "movesnd" || strKey == "stopsnd" || BindingValue.strClassname == "func_tracktrain" )
        {
            const bool bMove = strKey == "movesnd";

            if ( BindingValue.strClassname.contains( "door" ) )
            {
                const int nPresets = bMove && BindingValue.strClassname != "momentary_door" ? 10 : 8;

                return iPreset > nPresets ? QString{} : ( bMove ? QStringLiteral( "doors/doormove%1.wav" ) : QStringLiteral( "doors/doorstop%1.wav" ) ).arg( iPreset );
            }

            QString strStem;

            if ( BindingValue.strClassname == "func_tracktrain" )
                strStem = fnNameAt( { "ttrain1", "ttrain2", "ttrain3", "ttrain4", "ttrain6", "ttrain7" } );
            else if ( bMove )
                strStem = fnNameAt( { "bigmove1", "bigmove2", "elevmove1", "elevmove2", "elevmove3", "freightmove1",
                                      "freightmove2", "heavymove1", "rackmove1", "railmove1", "squeekmove1", "talkmove1", "talkmove2" } );
            else
                strStem = fnNameAt( { "bigstop1", "bigstop2", "freightstop1", "heavystop2", "rackstop1", "railstop1",
                                      "squeekstop1", "talkstop1" } );

            return strStem.isEmpty() ? QString{} : "plats/" + strStem + ".wav";
        }

        if ( iPreset >= 12 && iPreset <= 14 )
            return "buttons/" + QStringList{ "latchlocked1", "latchunlocked1", "lightswitch2" }.at( iPreset - 12 ) + ".wav";

        if ( iPreset >= 21 && iPreset <= 25 )
            return QStringLiteral( "buttons/lever%1.wav" ).arg( iPreset - 20 );

        return QStringLiteral( "buttons/button%1.wav" ).arg( iPreset <= 11 ? iPreset : 9 );
    }

    bool HasAuditionValue( const SoundBinding_t &BindingValue, const QString &strValue )
    {
        return BindingValue.KindValue == SoundKind::Presets ? !PresetSound( BindingValue, strValue ).isEmpty() : !strValue.trimmed().isEmpty();
    }

    QList<BrowserSound_t> DefinedBrowserSounds( const GameProfile_t &Profile, const SoundBinding_t &BindingValue )
    {
        QList<BrowserSound_t> ResultValue;
        QSet<QString> Known;
        CMountedSounds Sounds( Profile );

        if ( BindingValue.KindValue != SoundKind::Soundscapes )
        {
            QString strRoot;
            const auto strSentences = Sounds.File( "sentences.txt", &strRoot );

            if ( !strSentences.isEmpty() )
                AddSentences( Sounds, strRoot, strSentences, ResultValue, Known, BindingValue.KindValue != SoundKind::Files );
        }

        if ( BindingValue.KindValue == SoundKind::Presets && BindingValue.pField )
        {
            QList<BrowserSound_t> Presets;
            QHash<QString, QStringList> Sentences;

            for ( const auto &S : ResultValue )
                Sentences.insert( S.strKey.toCaseFolded(), S.Files );

            for ( const auto &Choice : BindingValue.pField->Choices )
            {
                const auto strKey = QString::fromStdString( Choice.strValue );
                const auto strName = PresetSound( BindingValue, strKey );
                const auto strPath = strName.isEmpty() ? QString{} : Sounds.File( strName );
                Presets.push_back( { strKey, QObject::tr( "Presets" ), {}, strPath.isEmpty() ? Sentences.value( strName.toCaseFolded() ) : QStringList{ strPath }, QString::fromStdString( Choice.strLabel ) } );
            }

            return Presets;
        }

        if ( BindingValue.KindValue == SoundKind::Soundscapes || BindingValue.KindValue == SoundKind::Files )
            AddSoundScripts( Profile, Sounds, BindingValue, ResultValue, Known );

        return ResultValue;
    }

    QStringList SoundFilesForKey( const GameProfile_t &Profile, const QString &strValue, const SoundBinding_t &BindingValue )
    {
        if ( BindingValue.KindValue == SoundKind::Files || BindingValue.KindValue == SoundKind::Presets )
        {
            const auto strKey = BindingValue.KindValue == SoundKind::Presets ? PresetSound( BindingValue, strValue ) : strValue;

            if ( strKey.isEmpty() )
                return {};

            const auto strFile = CMountedSounds( Profile ).File( strKey );

            if ( !strFile.isEmpty() )
                return { strFile };

            if ( strKey.endsWith( ".wav", Qt::CaseInsensitive ) )
                return {};
        }

        for ( const auto &Sound : DefinedBrowserSounds( Profile, BindingValue ) )
            if ( Sound.strKey.compare( strValue, Qt::CaseInsensitive ) == 0 )
                return Sound.Files;

        return {};
    }

    static QString ChannelLabel( int nCount )
    {
        return nCount == 1 ? QObject::tr( "1 channel" ) : QObject::tr( "%1 channels" ).arg( nCount );
    }

    static QStringList OggDetails( QFile &File )
    {
        const auto Head = File.read( 4096 );

        if ( !Head.startsWith( "OggS" ) || Head.size() < 27 )
            return {};

        const int iPacket = 27 + quint8( Head[26] );

        if ( Head.size() < iPacket + 19 )
            return {};

        const auto iSerial = qFromLittleEndian<quint32>( Head.constData() + 14 );
        const auto *pszData = Head.constData() + iPacket;
        quint32 iRate{};
        int iChannels{};
        int iPreSkip{};
        const auto Signature = QByteArrayView( Head ).sliced( iPacket );

        if ( Signature.startsWith( "OpusHead" ) )
        {
            iChannels = quint8( pszData[9] );
            iPreSkip = qFromLittleEndian<quint16>( pszData + 10 );
            iRate = 48000;
        }
        else if ( Signature.startsWith( QByteArrayView( "\1vorbis", 7 ) ) )
        {
            iChannels = quint8( pszData[11] );
            iRate = qFromLittleEndian<quint32>( pszData + 12 );
        }

        if ( !iChannels || !iRate )
            return {};

        QStringList Fields{ QObject::tr( "%1 Hz" ).arg( iRate ), ChannelLabel( iChannels ) };

        if ( !File.seek( std::max<qint64>( 0, File.size() - 131072 ) ) )
            return Fields;

        const auto Tail = File.read( 131072 );

        for ( auto iOffset = Tail.lastIndexOf( "OggS" ); iOffset >= 0; iOffset = Tail.lastIndexOf( "OggS", iOffset - 1 ) )
        {
            if ( Tail.size() - iOffset >= 27 && quint8( Tail[iOffset + 4] ) == 0 &&
                 qFromLittleEndian<quint32>( Tail.constData() + iOffset + 14 ) == iSerial )
            {
                const auto nSamples = qFromLittleEndian<qint64>( Tail.constData() + iOffset + 6 );

                if ( nSamples >= iPreSkip )
                {
                    Fields.prepend( QObject::tr( "%1 s" ).arg( ( nSamples - iPreSkip ) / double( iRate ), 0, 'f', 2 ) );

                    break;
                }
            }

            if ( !iOffset )
                break;
        }

        return Fields;
    }

#ifndef Q_OS_WIN
    static QStringList WaveDetails( QFile &File )
    {
        File.seek( 0 );
        const auto Header = File.read( 12 );

        if ( !Header.startsWith( "RIFF" ) || !Header.endsWith( "WAVE" ) )
            return {};

        quint32 iSampleRate{};
        quint32 iBytesPerSecond{};
        quint32 nDataBytes{};
        int iChannels{};

        for ( int iLoopIndex = 0; iLoopIndex < 128 && !File.atEnd(); ++iLoopIndex )
        {
            const auto Chunk = File.read( 8 );

            if ( Chunk.size() != 8 )
                break;

            const auto nLength = qFromLittleEndian<quint32>( Chunk.constData() + 4 );
            const auto iEnd = File.pos() + nLength;

            if ( iEnd > File.size() )
                return {};

            if ( Chunk.startsWith( "fmt " ) && nLength >= 16 )
            {
                const auto Format = File.read( 16 );
                iChannels = qFromLittleEndian<quint16>( Format.constData() + 2 );
                iSampleRate = qFromLittleEndian<quint32>( Format.constData() + 4 );
                iBytesPerSecond = qFromLittleEndian<quint32>( Format.constData() + 8 );
            }
            else if ( Chunk.startsWith( "data" ) )
            {
                nDataBytes = nLength;
            }

            if ( iChannels && iSampleRate && iBytesPerSecond && nDataBytes )
                return { QObject::tr( "%1 s" ).arg( nDataBytes / double( iBytesPerSecond ), 0, 'f', 2 ),
                         QObject::tr( "%1 Hz" ).arg( iSampleRate ), ChannelLabel( iChannels ) };

            if ( !File.seek( iEnd + ( nLength & 1 ) ) )
                break;
        }

        return {};
    }

    static QStringList MpegDetails( QFile &File )
    {
        File.seek( 0 );
        const auto Tag = File.peek( 10 );

        if ( Tag.startsWith( "ID3" ) && Tag.size() == 10 )
        {
            qint64 nLength = 0;

            for ( int iThirdIndex = 6; iThirdIndex < 10; ++iThirdIndex )
                nLength = ( nLength << 7 ) + ( quint8( Tag[iThirdIndex] ) & 127 );

            File.seek( nLength + 10 );
        }

        const auto Bytes = File.read( 8192 );
        static constexpr int RATES[]{ 44100, 48000, 32000 };

        for ( qsizetype iLoopIndex = 0; iLoopIndex + 4 <= Bytes.size(); ++iLoopIndex )
        {
            const auto iHdr = qFromBigEndian<quint32>( Bytes.constData() + iLoopIndex );
            const auto iVersion = ( iHdr >> 19 ) & 3;
            const auto iLayer = ( iHdr >> 17 ) & 3;
            const auto iRate = ( iHdr >> 10 ) & 3;
            const auto iBitrate = ( iHdr >> 12 ) & 15;

            if ( ( iHdr >> 21 ) != 0x7ff || iVersion == 1 || iLayer != 1 || iRate == 3 || !iBitrate || iBitrate == 15 )
                continue;

            return { QObject::tr( "%1 Hz" ).arg( RATES[iRate] / ( iVersion == 3 ? 1 : iVersion == 2 ? 2
                                                                                                    : 4 ) ),
                     ChannelLabel( ( ( iHdr >> 6 ) & 3 ) == 3 ? 1 : 2 ) };
        }

        return {};
    }
#endif

    QString DescribeSoundFile( const QString &strRecording )
    {
        std::unique_ptr<QTemporaryDir> pTemporary;
        const auto strPath = LocalSoundFile( strRecording, pTemporary );
        const QFileInfo File( strPath );

        if ( !File.isFile() )
            return {};

        QStringList Fields{ File.suffix().toUpper() };
        QFile Stream( strPath );

        if ( !Stream.open( QIODevice::ReadOnly ) )
            return {};

        Fields.append( OggDetails( Stream ) );
        bool bValid = Fields.size() > 1;
#ifdef Q_OS_WIN
        CMediaRuntime Runtime;
        ComPtr<IMFSourceReader> Reader;

        if ( Fields.size() == 1 && Runtime.m_bActive && SUCCEEDED( MFCreateSourceReaderFromURL( reinterpret_cast<LPCWSTR>( strPath.utf16() ), nullptr, Reader.GetAddressOf() ) ) )
        {
            PROPVARIANT Value{};

            if ( SUCCEEDED( Reader->GetPresentationAttribute( static_cast<DWORD>( MF_SOURCE_READER_MEDIASOURCE ), MF_PD_DURATION, &Value ) ) &&
                 Value.vt == VT_UI8 )
                Fields.push_back( QObject::tr( "%1 s" ).arg( Value.uhVal.QuadPart / 1e7, 0, 'f', 2 ) );

            PropVariantClear( &Value );
            ComPtr<IMFMediaType> Type;

            if ( SUCCEEDED( Reader->GetNativeMediaType( static_cast<DWORD>( MF_SOURCE_READER_FIRST_AUDIO_STREAM ), 0, Type.GetAddressOf() ) ) )
            {
                bValid = true;
                UINT32 iRate = 0;
                UINT32 iChannels = 0;

                if ( SUCCEEDED( Type->GetUINT32( MF_MT_AUDIO_SAMPLES_PER_SECOND, &iRate ) ) )
                    Fields.push_back( QObject::tr( "%1 Hz" ).arg( iRate ) );

                if ( SUCCEEDED( Type->GetUINT32( MF_MT_AUDIO_NUM_CHANNELS, &iChannels ) ) )
                    Fields.push_back( ChannelLabel( int( iChannels ) ) );
            }
        }
#else
        if ( !bValid )
        {
            Fields.append( WaveDetails( Stream ) );

            if ( Fields.size() == 1 )
                Fields.append( MpegDetails( Stream ) );

            bValid = Fields.size() > 1;
        }
#endif

        if ( !bValid )
            return {};

        Fields.push_back( QObject::tr( "%1 KiB" ).arg( ( File.size() + 1023 ) / 1024 ) );

        return Fields.join( "    " );
    }

    struct CSoundAudition::Player_t
    {
        explicit Player_t( CSoundAudition &Parent )
            : Owner( Parent )
        {
#ifdef Q_OS_WIN
            QObject::connect( &Poll, &QTimer::timeout, &Parent, [this]
                              {
                                  if ( !pRecording )
                                      return;

                                  switch ( pRecording->load() )
                                  {
                                  case AudioState::Ended:
                                      Next();

                                      break;
                                  case AudioState::Failed:
                                      Finish( QObject::tr( "The Windows audio device or decoder could not play this sound." ) );

                                      break;
                                  case AudioState::Playing:
                                      break;
                                  }
                              } );
#endif
            QObject::connect( &Process, &QProcess::finished, &Parent, [this]( int iExit, QProcess::ExitStatus Status )
                              {
                                  if ( bActive )
                                  {
                                      if ( iExit || Status != QProcess::NormalExit )
                                          Finish( QObject::tr( "The audio player could not decode this sound." ) );
                                      else
                                          Next();
                                  }
                              } );

            QObject::connect( &Process, &QProcess::errorOccurred, &Parent, [this]( QProcess::ProcessError )
                              {
                                  if ( bActive )
                                      Finish( Process.errorString() );
                              } );
        }

        void Release()
        {
#ifdef Q_OS_WIN
            Poll.stop();

            if ( Native )
            {
                try
                {
                    Native.Close();
                }
                catch ( const winrt::hresult_error & )
                {
                }

                Native = nullptr;
            }

            pRecording.reset();
#endif
            pTemporary.reset();
        }

        void Finish( const QString &strStatus )
        {
            bActive = false;
            Queued.clear();
            Release();

            if ( Owner.m_fnStatusChanged )
                Owner.m_fnStatusChanged( strStatus );
        }

        bool External( const QString &strFile )
        {
            QStringList Names{ "ffplay" };
#ifdef Q_OS_MACOS
            names << "afplay";
#elif defined( Q_OS_LINUX )
            Names << "play" << "pw-play" << "paplay";
#endif

            for ( const auto &strName : Names )
            {
                const auto strProgram = QStandardPaths::findExecutable( strName );

                if ( strProgram.isEmpty() )
                    continue;

                QStringList Args;
                const auto strGain = QString::number( iVolume / 100.0 );

                if ( strName == "ffplay" )
                    Args = { "-nodisp", "-autoexit", "-loglevel", "error", "-volume", QString::number( iVolume ), "-i" };
                else if ( strName == "afplay" || strName == "play" )
                    Args = { "-v", strGain };
                else if ( strName == "pw-play" )
                    Args = { "--volume", strGain };
                else
                    Args = { "--volume", QString::number( qRound( iVolume * 65536.0 / 100 ) ) };

                Args.push_back( strFile );
                Process.start( strProgram, Args );

                return true;
            }

            return false;
        }

        bool Next()
        {
            Release();

            if ( Queued.isEmpty() )
            {
                Finish( QObject::tr( "Finished" ) );

                return true;
            }

            const auto strRecordingPath = Queued.takeFirst();
            std::unique_ptr<QTemporaryDir> pStaged;
            const auto strFile = LocalSoundFile( strRecordingPath, pStaged );

            if ( strFile.isEmpty() )
            {
                Finish( QObject::tr( "The sound could not be read from its game archive." ) );

                return false;
            }

            bool bStarted = false;
#ifdef Q_OS_WIN
            if ( Runtime.m_bActive )
            {
                try
                {
                    Native = NativePlayer();
                    pRecording = std::make_shared<std::atomic<AudioState>>( AudioState::Playing );
                    Native.MediaEnded( [pState = pRecording]( const auto &, const auto & )
                                       {
                                           *pState = AudioState::Ended;
                                       } );

                    Native.MediaFailed( [pState = pRecording]( const auto &, const auto & )
                                        {
                                            *pState = AudioState::Failed;
                                        } );

                    const auto strURL = QUrl::fromLocalFile( strFile ).toString( QUrl::FullyEncoded ).toStdWString();
                    Native.Source( NativeSource::CreateFromUri( winrt::Windows::Foundation::Uri( strURL ) ) );
                    Native.Volume( iVolume / 100.0 );
                    Native.Play();

                    Poll.start( 40 );
                    bStarted = true;
                }
                catch ( const winrt::hresult_error & )
                {
                    Release();
                }
            }
#endif

            if ( !bStarted && !External( strFile ) )
            {
                Finish( QObject::tr( "No audio decoder is available for this file." ) );

                return false;
            }

            pTemporary = std::move( pStaged );

            if ( Owner.m_fnStatusChanged )
                Owner.m_fnStatusChanged( QObject::tr( "Playing %1" ).arg( QFileInfo( strRecordingPath ).fileName() ) );

            return true;
        }

        CSoundAudition &Owner;
        std::unique_ptr<QTemporaryDir> pTemporary;
        QStringList Queued;
        QProcess Process;

        int iVolume{ 85 };
        bool bActive{};
#ifdef Q_OS_WIN
        CMediaRuntime Runtime;
        NativePlayer Native{ nullptr };
        std::shared_ptr<std::atomic<AudioState>> pRecording;
        QTimer Poll;
#endif
    };

    CSoundAudition::CSoundAudition( QObject *pParent )
        : QObject( pParent ), m_pPlayer( std::make_unique<Player_t>( *this ) )
    {
    }

    CSoundAudition::~CSoundAudition()
    {
        m_fnStatusChanged = {};
        Stop();
    }

    bool CSoundAudition::Play( QStringList Files )
    {
        Stop();

        if ( Files.isEmpty() )
        {
            if ( m_fnStatusChanged )
                m_fnStatusChanged( tr( "There is no playable recording for this sound." ) );

            return false;
        }

        m_pPlayer->Queued = std::move( Files );
        m_pPlayer->bActive = true;

        return m_pPlayer->Next();
    }

    void CSoundAudition::Stop()
    {
        const bool bNotify = m_pPlayer->bActive;
        m_pPlayer->bActive = false;
        m_pPlayer->Queued.clear();

        if ( m_pPlayer->Process.state() != QProcess::NotRunning )
        {
            m_pPlayer->Process.kill();
            m_pPlayer->Process.waitForFinished( 1000 );
        }

        m_pPlayer->Release();

        if ( bNotify && m_fnStatusChanged )
            m_fnStatusChanged( tr( "Stopped" ) );
    }

    void CSoundAudition::SetVolume( int iPercent )
    {
        m_pPlayer->iVolume = std::clamp( iPercent, 0, 100 );
#ifdef Q_OS_WIN
        if ( m_pPlayer->Native )
        {
            try
            {
                m_pPlayer->Native.Volume( m_pPlayer->iVolume / 100.0 );
            }
            catch ( const winrt::hresult_error & )
            {
                m_pPlayer->Finish( tr( "The Windows audio session ended." ) );
            }
        }
#endif
    }

    bool CSoundAudition::Playing() const
    {
        return m_pPlayer->bActive;
    }
}
