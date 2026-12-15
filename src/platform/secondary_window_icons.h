#pragma once

#include <QApplication>
#include <QEvent>
#include <QIcon>
#include <QMainWindow>
#include <QWidget>
#include <QWindow>

#ifdef Q_OS_WIN
#include <QtCore/qt_windows.h>
#include <cwchar>
#endif

namespace pble
{
    class CSecondaryWindowIcons final : public QObject
    {
    public:
        explicit CSecondaryWindowIcons( QApplication &Application )
        {
            QPixmap Blank( 16, 16 );
            Blank.fill( Qt::transparent );
            m_BlankIcon = QIcon( Blank );
            Application.installEventFilter( this );
#ifdef Q_OS_WIN
            // Peter: Native file pickers have their own HWND, outside the QWidget hierarchy.
            if ( Application.platformName() == QLatin1String( "windows" ) )
                m_hDialogEvents = SetWinEventHook( EVENT_OBJECT_SHOW, EVENT_OBJECT_SHOW, nullptr, OnNativeDialogShown, GetCurrentProcessId(), 0, WINEVENT_OUTOFCONTEXT );
#endif
        }

#ifdef Q_OS_WIN
        ~CSecondaryWindowIcons() override
        {
            if ( m_hDialogEvents )
                UnhookWinEvent( m_hDialogEvents );
        }
#endif

    protected:
        bool eventFilter( QObject *pObject, QEvent *pEvent ) override
        {
            if ( pEvent->type() != QEvent::Show )
                return false;

            auto *pWidget = qobject_cast<QWidget *>( pObject );

            if ( !pWidget || !pWidget->isWindow() || pWidget->windowFlags().testFlag( Qt::FramelessWindowHint ) )
                return false;

            const bool bMain = qobject_cast<QMainWindow *>( pWidget ) != nullptr;
            const auto Type = pWidget->windowType();

            if ( Type != Qt::Window && Type != Qt::Dialog && Type != Qt::Tool && Type != Qt::Sheet )
                return false;

#ifdef Q_OS_WIN
            const auto Handle = reinterpret_cast<HWND>( pWidget->internalWinId() );

            if ( Handle && QApplication::platformName() == QLatin1String( "windows" ) )
            {
                TakeClassIcon( Handle );

                if ( bMain )
                {
                    if ( auto *pWindow = pWidget->windowHandle(); pWindow && pWindow->icon().isNull() )
                        pWindow->setIcon( m_EditorIcon );
                }
                else
                {
                    HideNativeIcon( Handle );
                }

                return false;
            }
#endif

            // Peter: Some window managers inherit the application icon when a dialog has an empty icon.
            if ( !bMain )
                pWidget->setWindowIcon( m_BlankIcon );

            return false;
        }

    private:
#ifdef Q_OS_WIN
        void TakeClassIcon( HWND Handle )
        {
            // Peter: Qt registers the same native class for the editor and its dialogs. Windows
            // falls back to both class icons when a window has no explicit icon.
            wchar_t wszClass[128]{};

            if ( !GetClassNameW( Handle, wszClass, 128 ) || std::wcsncmp( wszClass, L"Qt", 2 ) != 0 )
                return;

            for ( const int iSlot : { GCLP_HICONSM, GCLP_HICON } )
            {
                const auto hIcon = reinterpret_cast<HICON>( GetClassLongPtrW( Handle, iSlot ) );

                if ( !hIcon )
                    continue;

                m_EditorIcon.addPixmap( QPixmap::fromImage( QImage::fromHICON( hIcon ) ) );
                SetClassLongPtrW( Handle, iSlot, 0 );
            }
        }

        static void HideNativeIcon( HWND Handle )
        {
            // Peter: Windows supplies a fallback caption icon unless the dialog frame also suppresses it.
            const auto Flags = GetWindowLongPtrW( Handle, GWL_EXSTYLE );
            SetWindowLongPtrW( Handle, GWL_EXSTYLE, Flags | WS_EX_DLGMODALFRAME );
            PostMessageW( Handle, WM_SETICON, ICON_SMALL, 0 );
            PostMessageW( Handle, WM_SETICON, ICON_BIG, 0 );
            SetWindowPos( Handle, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_ASYNCWINDOWPOS );
        }

        static void CALLBACK OnNativeDialogShown( HWINEVENTHOOK, DWORD, HWND Handle, LONG iObject, LONG iChild, DWORD, DWORD )
        {
            if ( !Handle || iObject != OBJID_WINDOW || iChild != CHILDID_SELF || ( GetWindowLongPtrW( Handle, GWL_STYLE ) & WS_CHILD ) )
                return;

            wchar_t wszClass[16]{};

            if ( GetClassNameW( Handle, wszClass, 16 ) && std::wcscmp( wszClass, L"#32770" ) == 0 )
                HideNativeIcon( Handle );
        }

        QIcon m_EditorIcon;
        HWINEVENTHOOK m_hDialogEvents{};
#endif
        QIcon m_BlankIcon;
    };
}
