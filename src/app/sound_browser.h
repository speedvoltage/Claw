#pragma once

#include <QStringList>
#include <QObject>
#include <functional>
#include <memory>

namespace claw
{
    struct GameProfile_t;
    struct FGDProperty_t;

    enum class SoundKind
    {
        Files,
        Sentences,
        Soundscapes,
        Presets
    };

    struct SoundBinding_t
    {
        SoundKind KindValue{};
        QString strClassname;
        QString strKey;
        QString strMessage;
        QString strMapFile;
        const FGDProperty_t *pField{};
    };

    SoundBinding_t BindSoundField( const QString &strClassname, const FGDProperty_t &Field, const QString &strMessage,
                                   const QString &strMapFile );
    bool HasAuditionValue( const SoundBinding_t &BindingValue, const QString &strValue );

    struct BrowserSound_t
    {
        QString strKey;
        QString strCollection;
        QString strSource;
        QStringList Files;
        QString strDescription;
    };

    QList<BrowserSound_t> DefinedBrowserSounds( const GameProfile_t &Profile, const SoundBinding_t &BindingValue = {} );
    QStringList SoundFilesForKey( const GameProfile_t &Profile, const QString &strValue, const SoundBinding_t &BindingValue = {} );
    QString DescribeSoundFile( const QString &strPath );

    class CSoundAudition final : public QObject
    {
    public:
        explicit CSoundAudition( QObject *pParent );
        ~CSoundAudition() override;
        bool Play( QStringList Files );
        void Stop();
        void SetVolume( int iPercent );
        bool Playing() const;
        std::function<void( const QString & )> m_fnStatusChanged;

    private:
        struct Player_t;
        std::unique_ptr<Player_t> m_pPlayer;
    };
}
