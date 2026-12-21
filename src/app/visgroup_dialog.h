#pragma once

#include "core/map_organization.h"

#include <functional>

#include <QWidget>

class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QTreeWidget;

namespace claw
{
    struct OpenMap_t;
    void AddSelectionAutoVISGroups( QTreeWidget &Tree, const OpenMap_t &Map );

    class CVISGroupAssignmentPage final : public QWidget
    {
    public:
        CVISGroupAssignmentPage( const CDocument &Document, std::span<const MapMemberID> Members, QWidget *pParent = nullptr,
                                 std::function<void( bool )> fnEnableConfirm = {} );
        std::optional<VISGroupChoice_t> ReadChoice();
        bool HasDraft() const;
        void ShowError( const QString &strMessage );
        void RefreshFromDocument( bool bDiscardDraft = false );

    private:
        const CDocument &m_Document;
        std::vector<MapMemberID> m_Members;
        std::vector<std::int32_t> m_Assignments;
        QListWidget *m_pInherited{};
        QComboBox *m_pChoice{};
        QLineEdit *m_pNewName{};
        QLabel *m_pError{};
        int m_iInitial{};
        bool m_bValid = true;
    };

    using VISGroupEditHandler = std::function<void( const EditResult & )>;

    void ManageVISGroups( QWidget &Parent, CDocument &Document, VISGroupEditHandler fnCommitted );
    void AssignVISGroupDialog( QWidget &Parent, CDocument &Document, std::span<const MapMemberID> Members,
                               std::function<bool()> fnAvailable, VISGroupEditHandler fnCommitted );
}
