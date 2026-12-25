#pragma once

#include "core/map_organization.h"

#include <functional>
#include <memory>

#include <QWidget>

class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QTreeWidget;

namespace claw
{

struct FGDCatalog_t;
void AddSelectionAutoVISGroups( QTreeWidget &Tree, const CDocument &Document, std::span<const MapMemberID> Members,
                                const FGDCatalog_t *pCatalog );

class CVISGroupAssignmentPage final : public QWidget
{
public:
    CVISGroupAssignmentPage( const CDocument &Document, std::span<const MapMemberID> Members,
                             std::shared_ptr<const FGDCatalog_t> pCatalog, QWidget *pParent = nullptr,
                             std::function<void( bool )> fnEnableConfirm = {} );
    std::optional<VISGroupChoice_t> ReadChoice();
    bool HasDraft() const;
    void ShowError( const QString &strMessage );
    void SetMembers( const std::vector<MapMemberID> &Members );
    void RefreshFromDocument( bool bDiscardDraft = false );

private:
    const CDocument &m_Document;
    std::vector<MapMemberID> m_Members;
    std::vector<std::int32_t> m_Assignments;
    std::shared_ptr<const FGDCatalog_t> m_pCatalog;
    QTreeWidget *m_pAuto{};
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
                           std::shared_ptr<const FGDCatalog_t> pCatalog, std::function<bool()> fnAvailable, VISGroupEditHandler fnCommitted );

}
