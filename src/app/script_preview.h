#pragma once

class QDialog;
class QWidget;

namespace claw
{
    struct GameProfile_t;
    struct MapEntity_t;
    struct OpenMap_t;

    bool IsScriptedSentence( const MapEntity_t &Entity );
    const MapEntity_t *ResolveSentenceSpeaker( OpenMap_t &Map, const MapEntity_t &Script );
    QDialog *ShowSentencePreview( QWidget &Parent, OpenMap_t &Map, const MapEntity_t &Script, const GameProfile_t *pProfile );
}
