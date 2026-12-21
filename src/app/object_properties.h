#pragma once

#include "core/map_organization.h"

#include <QDialog>
#include <QLabel>
#include <QPointer>
#include <QVBoxLayout>

namespace claw
{
    class CObjectInspectorHost;

    class CObjectPropertiesInspector : public QDialog
    {
    public:
        CObjectPropertiesInspector( QWidget &Parent, CDocument &Map, std::vector<MapMemberID> Targets )
            : QDialog( &Parent ), m_InspectedDocument( Map ), m_InspectedMembers( std::move( Targets ) )
        {
            setAttribute( Qt::WA_DeleteOnClose );
        }

        void Present();
        void Retire();
        virtual bool HasDraft() const = 0;
        virtual void RefreshFromDocument() = 0;
        CDocument &m_InspectedDocument;
        std::vector<MapMemberID> m_InspectedMembers;

    protected:
        void done( int iResult ) override;
    };

    class CObjectInspectorHost final : public QDialog
    {
    public:
        explicit CObjectInspectorHost( QWidget &Owner )
            : QDialog( &Owner )
        {
            setAttribute( Qt::WA_DeleteOnClose );

            auto pBody = new QVBoxLayout( this );
            pBody->setContentsMargins( 0, 0, 0, 0 );

            m_pEmpty = new QLabel( tr( "No objects selected" ), this );
            m_pEmpty->setAlignment( Qt::AlignCenter );
            pBody->addWidget( m_pEmpty );
            resize( 820, 530 );
        }

        void ShowPage( CObjectPropertiesInspector *pPage )
        {
            if ( m_pCurrent != pPage )
            {
                if ( m_pCurrent )
                {
                    if ( auto pFocus = m_pCurrent->focusWidget() )
                        pFocus->clearFocus();

                    m_pCurrent->hide();
                    layout()->removeWidget( m_pCurrent );
                    m_pCurrent->setParent( &m_Drafts, Qt::Widget );

                    if ( !m_pCurrent->HasDraft() )
                        m_pCurrent->deleteLater();
                }

                m_pCurrent = pPage;
                m_pEmpty->setVisible( !pPage );

                if ( pPage )
                {
                    pPage->setParent( this, Qt::Widget );
                    layout()->addWidget( pPage );
                    pPage->show();
                }
            }

            setObjectName( pPage ? pPage->objectName() : QStringLiteral( "ObjectProperties" ) );
            setWindowTitle( pPage ? pPage->windowTitle() : tr( "Object Properties" ) );

            if ( !isVisible() )
                show();

            if ( m_bActivatePage )
            {
                if ( isMinimized() )
                    showNormal();

                raise();
                activateWindow();
            }
        }

        CObjectPropertiesInspector *FindPage( const CDocument &Doc, const std::vector<MapMemberID> &Members, const char *pszName )
        {
            const auto fnMatches = [&]( CObjectPropertiesInspector *pPage )
            {
                return pPage && pPage->objectName() == QLatin1String( pszName ) && &pPage->m_InspectedDocument == &Doc &&
                       pPage->m_InspectedMembers == Members;
            };

            if ( fnMatches( m_pCurrent ) )
                return m_pCurrent;

            for ( auto pChild : m_Drafts.findChildren<QDialog *>( Qt::FindDirectChildrenOnly ) )
            {
                auto pPage = dynamic_cast<CObjectPropertiesInspector *>( pChild );

                if ( fnMatches( pPage ) && pPage->HasDraft() )
                {
                    pPage->setParent( this, Qt::Widget );

                    return pPage;
                }
            }

            return nullptr;
        }

        void Refresh( const CDocument &Doc, bool bClosing )
        {
            for ( auto pChild : m_Drafts.findChildren<QDialog *>( Qt::FindDirectChildrenOnly ) )
            {
                auto pPage = dynamic_cast<CObjectPropertiesInspector *>( pChild );

                if ( pPage && &pPage->m_InspectedDocument == &Doc )
                {
                    if ( bClosing )
                        delete pPage;
                    else
                        pPage->RefreshFromDocument();
                }
            }

            if ( m_pCurrent && &m_pCurrent->m_InspectedDocument == &Doc )
            {
                if ( bClosing )
                    m_pCurrent->Retire();
                else
                    m_pCurrent->RefreshFromDocument();
            }
        }

        void FinishPage( int iResult )
        {
            QDialog::done( iResult );
        }

        void ReleasePages( QWidget &Owner )
        {
            const auto Position = pos();
            const auto Size = this->size();
            auto Pages = m_Drafts.findChildren<QDialog *>( Qt::FindDirectChildrenOnly );

            if ( m_pCurrent )
                Pages.append( m_pCurrent );

            m_pCurrent.clear();

            for ( auto pDialog : Pages )
            {
                auto pPage = dynamic_cast<CObjectPropertiesInspector *>( pDialog );

                if ( !pPage || ( pPage->parentWidget() == &m_Drafts && !pPage->HasDraft() ) )
                    continue;

                pPage->setParent( &Owner, Qt::Dialog );
                pPage->resize( Size );
                pPage->move( Position );
                pPage->show();
            }

            QDialog::reject();
        }

        void accept() override
        {
            if ( m_pCurrent )
                m_pCurrent->accept();
        }

        void reject() override
        {
            if ( m_pCurrent )
                m_pCurrent->reject();
            else
                QDialog::reject();
        }

        bool m_bActivatePage = true;

    private:
        QPointer<CObjectPropertiesInspector> m_pCurrent;
        QWidget m_Drafts;
        QLabel *m_pEmpty{};
    };

    inline bool IsPropertyWindow( const QWidget *pWindow, const QWidget *pEditor )
    {
        if ( !pWindow || !pWindow->isWindow() || pWindow->parentWidget() != pEditor )
            return false;

        return dynamic_cast<const CObjectInspectorHost *>( pWindow ) || dynamic_cast<const CObjectPropertiesInspector *>( pWindow ) ||
               pWindow->objectName() == "Surface Editor";
    }

    inline void CObjectPropertiesInspector::Present()
    {
        if ( auto pHost = dynamic_cast<CObjectInspectorHost *>( parentWidget() ) )
        {
            pHost->ShowPage( this );

            return;
        }

        if ( isMinimized() )
            showNormal();
        else
            show();

        raise();
        activateWindow();
    }

    inline void CObjectPropertiesInspector::done( int iResult )
    {
        auto pHost = dynamic_cast<CObjectInspectorHost *>( parentWidget() );
        QPointer<QWidget> pOwner = window()->isActiveWindow() ? ( pHost ? pHost->parentWidget() : parentWidget() ) : nullptr;

        for ( auto pChild : findChildren<QDialog *>( Qt::FindDirectChildrenOnly ) )
            if ( pChild->isVisible() )
                pChild->reject();

        QDialog::done( iResult );

        if ( pHost )
            pHost->FinishPage( iResult );

        if ( pOwner && pOwner->isVisible() )
            pOwner->activateWindow();
    }

    inline void CObjectPropertiesInspector::Retire()
    {
        if ( auto pHost = dynamic_cast<CObjectInspectorHost *>( parentWidget() ) )
        {
            const auto bActivate = pHost->m_bActivatePage;
            pHost->m_bActivatePage = false;
            pHost->ShowPage( nullptr );
            pHost->m_bActivatePage = bActivate;
        }

        reject();
    }

    inline CObjectInspectorHost *SelectionInspector( QWidget &Owner )
    {
        for ( auto pDialog : Owner.findChildren<QDialog *>( Qt::FindDirectChildrenOnly ) )
            if ( auto pHost = dynamic_cast<CObjectInspectorHost *>( pDialog ); pHost && pHost->isVisible() )
                return pHost;

        return nullptr;
    }

    inline void ChangeInspectorMode( QWidget &Owner, bool bMultiple )
    {
        if ( bMultiple )
        {
            if ( auto pHost = SelectionInspector( Owner ) )
                pHost->ReleasePages( Owner );

            return;
        }

        CObjectInspectorHost *pHost{};
        const auto Windows = Owner.findChildren<QDialog *>( Qt::FindDirectChildrenOnly );

        for ( auto pDialog : Windows )
        {
            auto pPage = dynamic_cast<CObjectPropertiesInspector *>( pDialog );

            if ( !pPage || !pPage->isVisible() )
                continue;

            if ( !pHost )
            {
                pHost = new CObjectInspectorHost( Owner );
                pHost->setGeometry( pPage->geometry() );
                pHost->m_bActivatePage = false;
            }

            pHost->ShowPage( pPage );
        }
    }

    inline CObjectPropertiesInspector *FindObjectInspector( QWidget &Parent, const CDocument &Document,
                                                            const std::vector<MapMemberID> &Members, const char *pszName )
    {
        if ( auto pHost = dynamic_cast<CObjectInspectorHost *>( &Parent ) )
            return pHost->FindPage( Document, Members, pszName );

        for ( auto pDialog : Parent.findChildren<QDialog *>( pszName, Qt::FindDirectChildrenOnly ) )
        {
            auto pInspector = dynamic_cast<CObjectPropertiesInspector *>( pDialog );

            if ( pInspector && pInspector->isVisible() && &pInspector->m_InspectedDocument == &Document &&
                 pInspector->m_InspectedMembers == Members )
                return pInspector;
        }

        return nullptr;
    }

    inline void UpdateObjectInspectors( QWidget &Parent, const CDocument &Document, bool bClosing = false )
    {
        for ( auto pDialog : Parent.findChildren<QDialog *>( Qt::FindDirectChildrenOnly ) )
        {
            if ( auto pHost = dynamic_cast<CObjectInspectorHost *>( pDialog ) )
            {
                if ( pHost->isVisible() )
                    pHost->Refresh( Document, bClosing );

                continue;
            }

            auto pInspector = dynamic_cast<CObjectPropertiesInspector *>( pDialog );

            if ( !pInspector || &pInspector->m_InspectedDocument != &Document || !pInspector->isVisible() )
                continue;

            if ( bClosing )
                pInspector->reject();
            else
                pInspector->RefreshFromDocument();
        }
    }
}
