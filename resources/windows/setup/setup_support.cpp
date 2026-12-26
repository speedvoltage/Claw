#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#include <shellapi.h>

#include <string>

namespace claw
{

namespace
{

bool TrustedOwner( PSID pSID )
{
    if ( IsWellKnownSid( pSID, WinBuiltinAdministratorsSid ) || IsWellKnownSid( pSID, WinLocalSystemSid ) )
        return true;

    SID_NAME_USE Use{};
    DWORD nSize = SECURITY_MAX_SID_SIZE;
    BYTE Buffer[SECURITY_MAX_SID_SIZE];
    WCHAR Domain[256];
    DWORD nDomain = 256;

    return LookupAccountNameW( nullptr, L"NT SERVICE\\TrustedInstaller", Buffer, &nSize, Domain, &nDomain, &Use ) &&
           EqualSid( pSID, Buffer );
}

bool SafePermissions( const std::wstring &strPath, bool bRoot )
{
    PSID pOwner = nullptr;
    PACL pACL = nullptr;
    PSECURITY_DESCRIPTOR pDescriptor = nullptr;

    if ( GetNamedSecurityInfoW( strPath.c_str(), SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                                &pOwner, nullptr, &pACL, nullptr, &pDescriptor ) != ERROR_SUCCESS )
        return false;

    bool bSafe = pOwner && pACL && TrustedOwner( pOwner );

    // Peter: A drive root may allow creating folders. Check each resulting child
    // separately, and never trust a parent where a user can replace an existing child.
    // https://learn.microsoft.com/en-us/windows/win32/fileio/file-security-and-access-rights
    DWORD nUnsafe = GENERIC_ALL | WRITE_DAC | WRITE_OWNER | FILE_DELETE_CHILD;

    if ( !bRoot )
        nUnsafe |= GENERIC_WRITE | DELETE | FILE_WRITE_ATTRIBUTES | FILE_WRITE_EA | FILE_WRITE_DATA | FILE_APPEND_DATA;

    for ( DWORD i = 0; bSafe && i < pACL->AceCount; ++i )
    {
        void *pEntry = nullptr;

        if ( !GetAce( pACL, i, &pEntry ) )
        {
            bSafe = false;
            break;
        }

        const auto pAccess = static_cast<ACCESS_ALLOWED_ACE *>( pEntry );

        if ( ( pAccess->Header.AceFlags & INHERIT_ONLY_ACE ) || pAccess->Header.AceType == ACCESS_DENIED_ACE_TYPE )
            continue;

        bSafe = pAccess->Header.AceType == ACCESS_ALLOWED_ACE_TYPE &&
                ( !( pAccess->Mask & nUnsafe ) || TrustedOwner( &pAccess->SidStart ) );
    }

    LocalFree( pDescriptor );

    return bSafe;
}

bool CreateFolder( const std::wstring &strPath, bool bMachine )
{
    if ( !bMachine )
        return CreateDirectoryW( strPath.c_str(), nullptr );

    // Peter: Custom drives may grant every user write access by inheritance.
    // Grant users read and execute access to new machine directories only.
    // https://learn.microsoft.com/en-us/windows/win32/secauthz/security-descriptor-string-format
    SECURITY_ATTRIBUTES Security{};
    Security.nLength = sizeof( Security );
    const auto pszPermissions = L"O:BAD:P(A;OICI;FA;;;BA)(A;OICI;FA;;;SY)(A;OICI;FRFX;;;BU)";

    if ( !ConvertStringSecurityDescriptorToSecurityDescriptorW( pszPermissions, SDDL_REVISION_1, &Security.lpSecurityDescriptor, nullptr ) )
        return false;

    const bool bCreated = CreateDirectoryW( strPath.c_str(), &Security );
    LocalFree( Security.lpSecurityDescriptor );

    return bCreated;
}

bool CheckDirectory( const std::wstring &strPath, bool bMachine )
{
    if ( strPath.size() < 7 || strPath.substr( 1, 2 ) != L":\\" ||
         _wcsicmp( strPath.c_str() + strPath.size() - 5, L"\\claw" ) != 0 )
        return false;

    const auto strDrive = strPath.substr( 0, 3 );
    const auto nDrive = GetDriveTypeW( strDrive.c_str() );

    if ( nDrive != DRIVE_FIXED && ( bMachine || nDrive != DRIVE_REMOVABLE ) )
        return false;

    WCHAR Device[1024];

    if ( !QueryDosDeviceW( strDrive.substr( 0, 2 ).c_str(), Device, 1024 ) || _wcsnicmp( Device, L"\\Device\\", 8 ) != 0 )
        return false;

    if ( bMachine && !SafePermissions( strDrive, true ) )
        return false;

    size_t iEnd = 2;

    while ( iEnd < strPath.size() )
    {
        iEnd = strPath.find( L'\\', iEnd + 1 );
        const auto strPart = strPath.substr( 0, iEnd );
        auto nAttributes = GetFileAttributesW( strPart.c_str() );

        if ( nAttributes == INVALID_FILE_ATTRIBUTES )
        {
            if ( GetLastError() != ERROR_FILE_NOT_FOUND || !CreateFolder( strPart, bMachine ) )
                return false;

            nAttributes = GetFileAttributesW( strPart.c_str() );
        }

        if ( !( nAttributes & FILE_ATTRIBUTE_DIRECTORY ) || ( nAttributes & FILE_ATTRIBUTE_REPARSE_POINT ) ||
             ( bMachine && !SafePermissions( strPart, false ) ) )
            return false;
    }

    WCHAR Temp[MAX_PATH];

    return GetTempFileNameW( strPath.c_str(), L"clw", 0, Temp ) && DeleteFileW( Temp );
}

}

extern "C" __declspec( dllexport ) BOOL WINAPI PrepareDirectory( LPCWSTR pszDirectory, BOOL bMachine )
{
    return CheckDirectory( pszDirectory, bMachine != FALSE );
}

extern "C" __declspec( dllexport ) BOOL WINAPI SafeEntry( LPCWSTR pszDirectory, LPCWSTR pszRelative, BOOL bMachine )
{
    const std::wstring strPath = std::wstring( pszDirectory ) + L"\\" + pszRelative;
    size_t iEnd = wcslen( pszDirectory );

    while ( iEnd < strPath.size() )
    {
        iEnd = strPath.find( L'\\', iEnd + 1 );
        const auto strPart = strPath.substr( 0, iEnd );
        const DWORD nAttributes = GetFileAttributesW( strPart.c_str() );

        if ( nAttributes == INVALID_FILE_ATTRIBUTES )
            return GetLastError() == ERROR_FILE_NOT_FOUND;

        if ( ( nAttributes & FILE_ATTRIBUTE_REPARSE_POINT ) || ( bMachine && !SafePermissions( strPart, false ) ) )
            return false;

        if ( ( iEnd != std::wstring::npos ) != ( ( nAttributes & FILE_ATTRIBUTE_DIRECTORY ) != 0 ) )
            return false;
    }

    HANDLE hFile = CreateFileW( strPath.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                                OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr );

    if ( hFile == INVALID_HANDLE_VALUE )
        return false;

    BY_HANDLE_FILE_INFORMATION Info{};
    const bool bSafe = GetFileInformationByHandle( hFile, &Info ) && Info.nNumberOfLinks == 1;
    CloseHandle( hFile );

    return bSafe;
}

using ProgressCallback = void( WINAPI * )( int iFile, int iProgress );

static UINT ProgressMessage()
{
    static const UINT ID = RegisterWindowMessageW( L"Claw.Editor.x64.Setup.Progress" );

    return ID;
}

extern "C" __declspec( dllexport ) void WINAPI NotifyProgress( HWND hWizard, int iFile, int iProgress )
{
    WCHAR ClassName[64]{};

    if ( ProgressMessage() && GetClassNameW( hWizard, ClassName, 64 ) && wcscmp( ClassName, L"TWizardForm" ) == 0 )
        PostMessageW( hWizard, ProgressMessage(), static_cast<WPARAM>( iFile ), static_cast<LPARAM>( iProgress ) );
}

extern "C" __declspec( dllexport ) DWORD WINAPI InstallForAllUsers( HWND hWizard, LPCWSTR pszSetup, LPCWSTR pszDirectory, DWORD *pExitCode,
                                                                    ProgressCallback fnProgress )
{
    // Peter: Inno's ShellExec doesn't allow running Setup itself from the options page.
    // Ask Windows for a handle so cancelling UAC and a failed install stay distinct.
    // https://jrsoftware.org/inno-setup/documentation/topic_isxfunc_shellexec.htm
    // https://learn.microsoft.com/en-us/windows/win32/api/shellapi/ns-shellapi-shellexecuteinfow
    const auto strArguments = std::wstring( L"/ALLUSERS /VERYSILENT /SUPPRESSMSGBOXES /NORESTART /Stage=Machine /Progress=" ) +
                              std::to_wstring( HandleToLong( hWizard ) ) + L" /DIR=\"" + pszDirectory + L"\"";
    SHELLEXECUTEINFOW Info{};
    Info.cbSize = sizeof( Info );
    Info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    Info.hwnd = hWizard;
    Info.lpVerb = L"runas";
    Info.lpFile = pszSetup;
    Info.lpParameters = strArguments.c_str();
    Info.nShow = SW_SHOWNORMAL;

    if ( !ShellExecuteExW( &Info ) )
        return GetLastError();

    if ( !Info.hProcess )
        return ERROR_INVALID_HANDLE;

    while ( MsgWaitForMultipleObjects( 1, &Info.hProcess, FALSE, INFINITE, QS_ALLINPUT ) == WAIT_OBJECT_0 + 1 )
    {
        MSG Message;

        while ( PeekMessageW( &Message, nullptr, 0, 0, PM_REMOVE ) )
        {
            // Peter: I only relay display values. The parent still checks the child exit code and installed files.
            if ( Message.hwnd == hWizard && Message.message == ProgressMessage() && Message.message != 0 )
            {
                fnProgress( static_cast<int>( Message.wParam ), static_cast<int>( Message.lParam ) );
                continue;
            }

            TranslateMessage( &Message );
            DispatchMessageW( &Message );
        }
    }

    const auto nError = GetExitCodeProcess( Info.hProcess, pExitCode ) ? ERROR_SUCCESS : GetLastError();
    CloseHandle( Info.hProcess );
    SetForegroundWindow( hWizard );

    return nError;
}

}
