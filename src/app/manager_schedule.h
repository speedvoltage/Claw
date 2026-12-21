#pragma once

#include "entity_helpers.h"

#include <QSortFilterProxyModel>
#include <cmath>

namespace claw
{
    class CManagerSchedule final : public QSortFilterProxyModel
    {
    public:
        CManagerSchedule( QAbstractItemModel &Fields, const MapEntity_t &Entity, const FGDClass_t *pDefinition, QObject *pParent )
            : QSortFilterProxyModel( pParent ), m_Entity( Entity ), m_pDefinition( pDefinition )
        {
            setSourceModel( &Fields );
        }

        QVariant headerData( int iSection, Qt::Orientation Orientation, int iRole ) const override
        {
            if ( Orientation == Qt::Horizontal && iRole == Qt::DisplayRole )
                return iSection == 0 ? tr( "Target name" ) : tr( "Delay (seconds)" );

            return QSortFilterProxyModel::headerData( iSection, Orientation, iRole );
        }

        QVariant data( const QModelIndex &IndexValue, int iRole ) const override
        {
            const auto Value = QSortFilterProxyModel::data( IndexValue, iRole );

            if ( IndexValue.column() != 0 || ( iRole != Qt::EditRole && iRole != Qt::DisplayRole ) )
                return Value;

            const auto strKey = Value.toString().toStdString();
            const auto Name = ManagerTargetName( m_Entity, strKey, m_pDefinition );

            return Name ? QString::fromUtf8( Name->data(), qsizetype( Name->size() ) ) : Value;
        }

        bool setData( const QModelIndex &IndexValue, const QVariant &Value, int iRole ) override
        {
            if ( iRole != Qt::EditRole || !IndexValue.isValid() )
                return false;

            if ( IndexValue.column() == 1 )
            {
                bool bOk;
                const auto dblDelay = Value.toString().toDouble( &bOk );

                return bOk && std::isfinite( dblDelay ) && QSortFilterProxyModel::setData( IndexValue, Value, iRole );
            }

            const auto strName = Value.toString().trimmed();

            if ( strName == data( IndexValue, Qt::EditRole ) )
                return true;

            const auto strBytes = strName.toStdString();

            if ( strBytes.empty() || strName.contains( QLatin1Char( '#' ) ) )
                return false;

            QString strKey = ManagerTargetName( m_Entity, strBytes, m_pDefinition ) ? strName : strName + QStringLiteral( "#1" );
            const auto iRow = mapToSource( IndexValue ).row();
            const auto fnTaken = [&]( const QString &strCandidate )
            {
                for ( int iLoopIndex = 0; iLoopIndex < sourceModel()->rowCount(); ++iLoopIndex )
                    if ( iLoopIndex != iRow && sourceModel()->index( iLoopIndex, 0 ).data().toString().compare( strCandidate, Qt::CaseInsensitive ) == 0 )
                        return true;

                return false;
            };

            for ( int iSuffix = strKey == strName ? 1 : 2; fnTaken( strKey ); ++iSuffix )
                strKey = strName + QLatin1Char( '#' ) + QString::number( iSuffix );

            return QSortFilterProxyModel::setData( IndexValue, strKey, iRole );
        }

    protected:
        bool filterAcceptsRow( int iRow, const QModelIndex &Parent ) const override
        {
            const auto strKey = sourceModel()->index( iRow, 0, Parent ).data( Qt::EditRole ).toString().toStdString();

            return strKey.empty() || ManagerTargetName( m_Entity, strKey, m_pDefinition ).has_value();
        }

    private:
        const MapEntity_t &m_Entity;
        const FGDClass_t *m_pDefinition;
    };
}
