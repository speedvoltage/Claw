#include "script_preview.h"

#include "asset_preview.h"
#include "core/entity_editing.h"
#include "core/entity_links.h"
#include "map_window.h"
#include "sound_browser.h"
#include "stock_entity_visuals.h"

#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>

namespace pble
{
    namespace
    {
        QString Field( const MapEntity_t &Entity, std::string_view strKey )
        {
            return QString::fromUtf8( EntityProperty( Entity, strKey ) ).trimmed();
        }

        QLabel *TextLabel( QWidget &Parent, const QString &strText )
        {
            auto *pLabel = new QLabel( strText, &Parent );
            pLabel->setTextFormat( Qt::PlainText );
            pLabel->setWordWrap( true );

            return pLabel;
        }
    }

    bool IsScriptedSentence( const MapEntity_t &Entity )
    {
        return FoldedEntityName( Entity.strClassName ) == "scripted_sentence";
    }

    const MapEntity_t *ResolveSentenceSpeaker( OpenMap_t &Map, const MapEntity_t &Script )
    {
        const auto strKey = Field( Script, "entity" );

        if ( strKey.isEmpty() )
            return nullptr;

        const auto vecOrigin = EntityOrigin( Script ).value_or( Vec3{} );
        const double dblRadius = std::max( 0.0, EntityNumber( Script, "radius", 512 ) );
        double dblNearest = dblRadius * dblRadius;
        const MapEntity_t *pByClass{};

        for ( const auto &[ID, pEntity] : Map.Document.Entities() )
        {
            if ( !pEntity->IsPoint() || IsScriptedSentence( *pEntity ) )
                continue;

            const auto strClassname = QString::fromStdString( pEntity->strClassName );
            const bool bNamed = strKey.compare( Field( *pEntity, "targetname" ), Qt::CaseInsensitive ) == 0;

            if ( !bNamed && strKey.compare( strClassname, Qt::CaseInsensitive ) != 0 )
                continue;

            if ( !strClassname.startsWith( "monster_", Qt::CaseInsensitive ) )
            {
                const auto *pDefinition = Map.EntityClasses.Definition( Map.pClassCatalog, pEntity->strClassName );

                if ( !ResolvePointEntityAsset( *pEntity, pDefinition ).strPath.endsWith( ".mdl", Qt::CaseInsensitive ) )
                    continue;
            }

            if ( bNamed )
                return pEntity;

            const auto vecOffset = EntityOrigin( *pEntity ).value_or( Vec3{} ) - vecOrigin;
            const double dblDistance = Dot( vecOffset, vecOffset );

            if ( dblDistance < dblNearest || ( !pByClass && dblDistance == dblNearest ) )
            {
                pByClass = pEntity;
                dblNearest = dblDistance;
            }
        }

        return pByClass;
    }

    QDialog *ShowSentencePreview( QWidget &Parent, OpenMap_t &Map, const MapEntity_t &Script, const GameProfile_t *pProfile )
    {
        auto *pDialog = new QDialog( &Parent, Qt::Tool );
        pDialog->setAttribute( Qt::WA_DeleteOnClose );
        pDialog->setObjectName( "ScriptPreview" );
        pDialog->setWindowTitle( QObject::tr( "Preview Scripted Sentence" ) );

        auto *pLayout = new QVBoxLayout( pDialog );
        auto *pFields = new QFormLayout;
        pLayout->addLayout( pFields );
        const auto *pActor = ResolveSentenceSpeaker( Map, Script );
        const auto strKey = Field( Script, "entity" );
        auto strDescription = strKey.isEmpty() ? QObject::tr( "No actor specified" ) : QObject::tr( "%1 (not found)" ).arg( strKey );

        if ( pActor )
        {
            const auto strName = Field( *pActor, "targetname" );
            strDescription = QString::fromStdString( pActor->strClassName ) + ( strName.isEmpty() ? QString{} : QStringLiteral( " (%1)" ).arg( strName ) );
        }

        auto *pActorLabel = TextLabel( *pDialog, strDescription );
        pActorLabel->setObjectName( "ScriptActor" );
        pFields->addRow( QObject::tr( "Speaker" ), pActorLabel );

        if ( !Field( Script, "listener" ).isEmpty() )
            pFields->addRow( QObject::tr( "Listener" ), TextLabel( *pDialog, Field( Script, "listener" ) ) );

        auto *pPreview = new CAssetPreview( pDialog );
        pLayout->addWidget( pPreview, 1 );

        if ( pActor && pProfile )
        {
            const auto *pDefinition = Map.EntityClasses.Definition( Map.pClassCatalog, pActor->strClassName );
            const auto Asset = ResolvePointEntityAsset( *pActor, pDefinition );
            pPreview->ShowModel( ResolveEntityAssetFile( *pProfile, Asset ), pActor, &Asset, pProfile );
            pPreview->StopPlayback();
        }
        else
        {
            pPreview->Clear( pProfile ? QObject::tr( "No matching actor model to preview." ) : QObject::tr( "No game profile is configured." ) );
        }

        auto *pStatus = TextLabel( *pDialog, {} );
        pStatus->setObjectName( "ScriptPreviewStatus" );
        pLayout->addWidget( pStatus );

        auto *pButtons = new QDialogButtonBox( QDialogButtonBox::Close, pDialog );
        pLayout->addWidget( pButtons );

        auto *pStop = pButtons->addButton( QObject::tr( "Stop" ), QDialogButtonBox::ActionRole );
        pStop->setObjectName( "ScriptStop" );

        auto *pAudition = new CSoundAudition( pDialog );
        pAudition->m_fnStatusChanged = [pStatus]( const QString &strText )
        {
            pStatus->setText( strText );
        };

        QObject::connect( pStop, &QPushButton::clicked, pDialog, [pPreview, pAudition, pStatus]
                          {
                              pAudition->Stop();
                              pPreview->StopPlayback();
                              pStatus->setText( QObject::tr( "Stopped" ) );
                          } );

        QObject::connect( pButtons, &QDialogButtonBox::rejected, pDialog, &QDialog::reject );
        QObject::connect( pDialog, &QDialog::finished, pAudition, [pAudition]
                          {
                              pAudition->Stop();
                          } );

        const auto strSentence = Field( Script, "sentence" );
        pFields->addRow( QObject::tr( "Sentence" ), TextLabel( *pDialog, strSentence ) );

        auto *pPlay = pButtons->addButton( QObject::tr( "Play Sentence" ), QDialogButtonBox::ActionRole );
        pPlay->setObjectName( "ScriptPlaySentence" );
        const SoundBinding_t BindingValue{ SoundKind::Sentences, "scripted_sentence", "sentence", {}, Map.strFilePath, nullptr };
        const auto Files = pProfile && !strSentence.isEmpty() ? SoundFilesForKey( *pProfile, strSentence, BindingValue ) : QStringList{};
        pPlay->setEnabled( !Files.isEmpty() );

        if ( Files.isEmpty() )
            pStatus->setText( QObject::tr( "No mounted recording was found for this sentence." ) );

        const double dblVolume = EntityNumber( Script, "volume", 10 );
        pAudition->SetVolume( dblVolume <= 0 ? 100 : qRound( std::clamp( dblVolume, 0.0, 10.0 ) * 10 ) );
        QObject::connect( pPlay, &QPushButton::clicked, pDialog, [pAudition, Files]
                          {
                              pAudition->Play( Files );
                          } );

        pDialog->resize( 440, 470 );
        pDialog->show();

        return pDialog;
    }
}
