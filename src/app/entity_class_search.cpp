#include "entity_class_search.h"

#include <QAbstractItemView>
#include <QComboBox>
#include <QCompleter>
#include <QKeyEvent>
#include <QLineEdit>

#include <utility>

namespace pble
{
    namespace
    {
        QString EntitySearchKey( const QString &strName )
        {
            QString strKey;

            for ( const auto Ch : strName )
                if ( Ch.isLetterOrNumber() )
                    strKey += Ch.toCaseFolded();

            return strKey;
        }

        class CEntityCompleter final : public QCompleter
        {
        public:
            static constexpr int SEARCH_ROLE = Qt::UserRole + 1;

            CEntityCompleter( QComboBox &Box, std::function<void()> fnAccepted )
                : QCompleter( Box.model(), Box.lineEdit() ), m_Box( Box ), m_fnAccepted( std::move( fnAccepted ) )
            {
                setFilterMode( Qt::MatchContains );
                setCaseSensitivity( Qt::CaseInsensitive );
                setCompletionRole( SEARCH_ROLE );
            }

            QStringList splitPath( const QString &strPath ) const override
            {
                return { EntitySearchKey( strPath ) };
            }

            QString pathFromIndex( const QModelIndex &IndexValue ) const override
            {
                return IndexValue.data( Qt::DisplayRole ).toString();
            }

            bool SelectMatch()
            {
                if ( m_fnAccepted && !popup()->isVisible() )
                    return false;

                const auto strQuery = EntitySearchKey( m_Box.currentText() );

                if ( !strQuery.isEmpty() )
                {
                    int iRow = m_Box.findData( strQuery, SEARCH_ROLE );

                    if ( popup()->isVisible() && popup()->currentIndex().isValid() )
                        iRow = m_Box.findText( pathFromIndex( popup()->currentIndex() ) );

                    if ( iRow < 0 )
                        iRow = m_Box.findData( strQuery, SEARCH_ROLE, Qt::MatchContains );

                    if ( iRow >= 0 )
                    {
                        m_Box.setCurrentIndex( iRow );
                        m_Box.setEditText( m_Box.itemText( iRow ) );
                        popup()->hide();

                        return true;
                    }
                }

                return false;
            }

            bool eventFilter( QObject *pObject, QEvent *pEvent ) override
            {
                if ( pEvent->type() == QEvent::KeyPress )
                {
                    const auto iKey = static_cast<QKeyEvent *>( pEvent )->key();

                    if ( iKey == Qt::Key_Return || iKey == Qt::Key_Enter )
                    {
                        if ( SelectMatch() )
                        {
                            if ( m_fnAccepted )
                                m_fnAccepted();

                            return true;
                        }
                    }
                }

                return QCompleter::eventFilter( pObject, pEvent );
            }

        private:
            QComboBox &m_Box;
            std::function<void()> m_fnAccepted;
        };

    }

    void EnableEntityClassSearch( QComboBox &Box, std::function<void()> fnAccepted )
    {
        Box.setInsertPolicy( QComboBox::NoInsert );

        for ( int iLoopIndex = 0; iLoopIndex < Box.count(); ++iLoopIndex )
            Box.setItemData( iLoopIndex, EntitySearchKey( Box.itemText( iLoopIndex ) ), CEntityCompleter::SEARCH_ROLE );

        if ( !dynamic_cast<CEntityCompleter *>( Box.completer() ) )
        {
            Box.setCompleter( new CEntityCompleter( Box, std::move( fnAccepted ) ) );
            Box.lineEdit()->setPlaceholderText( QComboBox::tr( "Search entities" ) );
        }
    }

    void ResolveEntityClassSearch( QComboBox &Box )
    {
        if ( auto *pCompleter = dynamic_cast<CEntityCompleter *>( Box.completer() ) )
            pCompleter->SelectMatch();
    }
}
