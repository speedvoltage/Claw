#pragma once

#include "core/document.h"

#include <QStringList>
#include <functional>
#include <memory>

class QWidget;

namespace pble
{
    struct GameProfile_t;
    struct FGDCatalog_t;

    struct EntityPropertyTarget_t
    {
        CDocument &Document;
        std::set<EntityId> Entities;
        std::function<bool()> fnAvailable;
        std::function<void( const EditResult & )> fnCommitted;
        std::optional<std::size_t> PropertyRow{};
        QString strMapFilePath{};
        std::function<void( const std::set<EntityId> &, bool )> fnMarkEntities{};
        std::function<void( QWidget &, std::function<void( EntityId )> )> fnPickEntity{};
        std::function<std::size_t( const std::string & )> fnNamedEntityCount{};
        bool bModern{};
    };

    struct BrushEntityOptions_t
    {
        QStringList Classes;
        std::function<MapEntity_t( const QString & )> fnDefaults;
        std::vector<std::pair<EntityId, QString>> Owners;
        std::vector<ObjectID_t> Brushes;

        bool PickOwner( QWidget &Parent, bool bAllowNew, std::optional<EntityId> &Owner ) const;
    };

    void EditMapEntityProperties( QWidget &Parent, const EntityPropertyTarget_t &Target, std::shared_ptr<const FGDCatalog_t> pCatalog,
                                  const GameProfile_t *pProfile, const BrushEntityOptions_t *pBrush = nullptr );
}
