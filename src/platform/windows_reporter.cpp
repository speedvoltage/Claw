#include "windows_dump.h"

#include <commctrl.h>
#include <psapi.h>
#include <shellapi.h>
#include <algorithm>
#include <atomic>
#include <filesystem>
#include <format>
#include <fstream>
#include <thread>
#include <vector>

#pragma comment( linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='amd64' publicKeyToken='6595b64144ccf1df' language='*'\"" )

namespace claw
{

namespace
{

namespace fs = std::filesystem;
constexpr int MAX_REPORTS = 20;
constexpr auto MARKER = L".claw-incident-v1";
constexpr auto PENDING = L".pending";
std::atomic<int> g_nNotices{};

std::string Snapshot( const DiagnosticLine_t &Line )
{
    const LONG iStart = Line.iSequence;

    if ( !iStart || ( iStart & 1 ) )
        return {};

    MemoryBarrier();
    std::string strText( Line.Text, strnlen( Line.Text, sizeof( Line.Text ) ) );
    MemoryBarrier();

    return iStart == Line.iSequence ? strText : std::string{};
}

void History( const Incident_t &Data, std::ostream &Report )
{
    const auto iEnd = static_cast<unsigned>( Data.iEvents );

    for ( auto i = iEnd > HISTORY_LENGTH ? iEnd - HISTORY_LENGTH : 0; i < iEnd; ++i )
    {
        const auto strText = Snapshot( Data.History[i % HISTORY_LENGTH] );

        if ( !strText.empty() )
            Report << strText << '\n';
    }
}

std::string Stamp()
{
    SYSTEMTIME Time{};
    GetSystemTime( &Time );

    return std::format( "{:04}-{:02}-{:02}-{:02}{:02}{:02}-{:03}", Time.wYear, Time.wMonth, Time.wDay,
                        Time.wHour, Time.wMinute, Time.wSecond, Time.wMilliseconds );
}

bool RegularDirectory( const fs::path &Path )
{
    const auto Flags = GetFileAttributesW( Path.c_str() );

    return Flags != INVALID_FILE_ATTRIBUTES && ( Flags & FILE_ATTRIBUTE_DIRECTORY ) && !( Flags & FILE_ATTRIBUTE_REPARSE_POINT );
}

fs::path CreateFolder( const Incident_t &Data )
{
    for ( int i = 0; i < 2; ++i )
    {
        wchar_t Temp[32768]{};

        if ( i && !GetTempPathW( 32768, Temp ) )
            break;

        const auto Root = i ? fs::path( Temp ) / L"Claw" / L"CrashReports" : fs::path( Data.Root );
        std::error_code Error;
        fs::create_directories( Root, Error );

        if ( Error || !RegularDirectory( Root ) )
            continue;

        const auto strName = std::format( "Claw-{}-{}-", Stamp(), Data.iProcess );

        for ( int j = 0; j < 32; ++j )
        {
            const auto Folder = Root / ( strName + std::to_string( j ) );

            if ( fs::create_directory( Folder, Error ) )
            {
                std::ofstream( Folder / MARKER ) << "Claw incident 1\n";

                return Folder;
            }

            if ( Error )
                break;
        }
    }

    return {};
}

void CopySummary( const fs::path &Folder )
{
    std::ifstream File( Folder / "report.txt", std::ios::binary );
    std::string strSummary;
    std::string strLine;

    while ( strSummary.size() < 2000 && std::getline( File, strLine ) && strLine != "Modules (base, size, version, PDB GUID and age)" )
        strSummary += strLine + "\r\n";

    const auto nSize = MultiByteToWideChar( CP_UTF8, 0, strSummary.c_str(), -1, nullptr, 0 );
    const auto hText = GlobalAlloc( GMEM_MOVEABLE, sizeof( wchar_t ) * nSize );

    if ( !hText )
        return;

    if ( auto *pText = static_cast<wchar_t *>( GlobalLock( hText ) ) )
    {
        MultiByteToWideChar( CP_UTF8, 0, strSummary.c_str(), -1, pText, nSize );
        GlobalUnlock( hText );

        if ( OpenClipboard( GetDesktopWindow() ) )
        {
            EmptyClipboard();
            const bool bCopied = SetClipboardData( CF_UNICODETEXT, hText ) != nullptr;
            CloseClipboard();

            if ( bCopied )
                return;
        }
    }

    GlobalFree( hText );
}

HRESULT CALLBACK NoticeTimer( HWND hWindow, UINT iEvent, WPARAM iTime, LPARAM, LONG_PTR iData )
{
    if ( iEvent == TDN_TIMER && iTime >= 90000 )
    {
        *reinterpret_cast<bool *>( iData ) = true;
        SendMessageW( hWindow, TDM_CLICK_BUTTON, IDCLOSE, 0 );
    }

    return S_OK;
}

void Notify( const fs::path &Folder )
{
    const auto hPending = CreateFileW( ( Folder / PENDING ).c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr );

    if ( hPending == INVALID_HANDLE_VALUE )
        return;

    ++g_nNotices;
    std::thread( [Folder, hPending]
                 {
                     std::error_code Error;
                     const bool bHang = fs::exists( Folder / L"hang.dmp", Error );
                     const TASKDIALOG_BUTTON Buttons[]{ { 100, L"Open Report Folder" }, { 101, L"Copy Report Details" }, { IDCLOSE, L"Close" } };
                     TASKDIALOGCONFIG Dialog{};
                     Dialog.cbSize = sizeof( Dialog );
                     Dialog.dwFlags = TDF_CALLBACK_TIMER | TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
                     Dialog.pszWindowTitle = L"Claw";
                     Dialog.pszMainIcon = TD_WARNING_ICON;
                     Dialog.pszMainInstruction = bHang ? L"Claw stopped responding." : L"Claw has encountered an unexpected error.";
                     Dialog.pszContent = bHang ? L"A local diagnostic report was saved. You can continue waiting for Claw.\n\nDumps may contain private data. Review files before sharing."
                                               : L"A local diagnostic report was saved. This can help identify the problem.\n\nDumps may contain private data. Review files before sharing.";
                     Dialog.pButtons = Buttons;
                     Dialog.cButtons = 3;
                     Dialog.nDefaultButton = IDCLOSE;
                     bool bExpired = false;
                     Dialog.pfCallback = NoticeTimer;
                     Dialog.lpCallbackData = reinterpret_cast<LONG_PTR>( &bExpired );
                     int iButton = 0;
                     const auto Result = TaskDialogIndirect( &Dialog, &iButton, nullptr, nullptr );
                     CloseHandle( hPending );

                     if ( SUCCEEDED( Result ) && !bExpired )
                     {
                         DeleteFileW( ( Folder / PENDING ).c_str() );

                         if ( iButton == 100 )
                             ShellExecuteW( nullptr, L"open", Folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL );
                         else if ( iButton == 101 )
                             CopySummary( Folder );
                     }

                     --g_nNotices;
                 } )
        .detach();
}

void ReviewReports( const fs::path &Root, bool bStartup )
{
    if ( !RegularDirectory( Root ) )
        return;

    std::error_code Error;
    std::vector<fs::path> Reports;

    for ( fs::directory_iterator It( Root, Error ); !Error && It != fs::directory_iterator{}; It.increment( Error ) )
    {
        const auto &Path = It->path();

        if ( !Path.filename().native().starts_with( L"Claw-" ) || !RegularDirectory( Path ) )
            continue;

        std::string strMarker;
        std::ifstream Marker( Path / MARKER );

        if ( std::getline( Marker, strMarker ) && strMarker == "Claw incident 1" )
            Reports.push_back( Path );
    }

    std::sort( Reports.begin(), Reports.end(), std::greater<>() );

    for ( std::size_t i = 0; i < Reports.size(); ++i )
    {
        const auto &Folder = Reports[i];

        if ( i < MAX_REPORTS )
        {
            if ( bStartup && fs::exists( Folder / PENDING, Error ) )
            {
                Notify( Folder );
                bStartup = false;
            }

            continue;
        }

        // Peter: I only expire files created by this reporter. A folder
        // containing a user's own notes or other files stays in place.
        if ( !RegularDirectory( Folder ) )
            continue;

        for ( const auto *pszFile : { L"report.txt", L"editor.log", L"crash.dmp", L"hang.dmp", L"sample.tmp", PENDING, MARKER } )
            DeleteFileW( ( Folder / pszFile ).c_str() );

        RemoveDirectoryW( Folder.c_str() );
    }
}

void SystemDetails( const Incident_t &Data, std::ostream &Report )
{
    OSVERSIONINFOW OS{};
    OS.dwOSVersionInfoSize = sizeof( OS );
    using VersionFn = LONG( WINAPI * )( OSVERSIONINFOW * );
    const auto fnVersion = reinterpret_cast<VersionFn>( GetProcAddress( GetModuleHandleW( L"ntdll.dll" ), "RtlGetVersion" ) );

    if ( fnVersion && fnVersion( &OS ) == 0 )
        Report << "Windows " << OS.dwMajorVersion << "." << OS.dwMinorVersion << " build " << OS.dwBuildNumber << "\n";

    wchar_t CPU[256]{};
    DWORD nSize = sizeof( CPU );
    RegGetValueW( HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString", RRF_RT_REG_SZ, nullptr, CPU, &nSize );
    Report << "CPU " << Utf8( CPU ) << " | " << GetActiveProcessorCount( ALL_PROCESSOR_GROUPS ) << " logical processors\n";
    MEMORYSTATUSEX Memory{};
    Memory.dwLength = sizeof( Memory );

    if ( GlobalMemoryStatusEx( &Memory ) )
        Report << "RAM bytes " << Memory.ullTotalPhys << " installed, " << Memory.ullAvailPhys << " available\n";

    PROCESS_MEMORY_COUNTERS_EX Process{};

    if ( GetProcessMemoryInfo( Data.hEditor, reinterpret_cast<PROCESS_MEMORY_COUNTERS *>( &Process ), sizeof( Process ) ) )
        Report << "Working set " << Process.WorkingSetSize << " bytes, private " << Process.PrivateUsage << " bytes\n";

    const auto strDevice = Snapshot( Data.Graphics );
    Report << "Graphics " << ( strDevice.empty() ? "not initialized" : strDevice ) << "\n";
}

const char *ExceptionName( DWORD iCode )
{
    switch ( iCode )
    {
    case EXCEPTION_ACCESS_VIOLATION:
        return "Access violation";
    case EXCEPTION_INT_DIVIDE_BY_ZERO:
        return "Integer division by zero";
    case EXCEPTION_FLT_DIVIDE_BY_ZERO:
        return "Floating point division by zero";
    case EXCEPTION_STACK_OVERFLOW:
        return "Stack overflow";
    case EXCEPTION_ILLEGAL_INSTRUCTION:
        return "Illegal instruction";
    case 0xe06d7363:
        return "Microsoft C++ exception";
    case TERMINATE_FAULT:
        return "std::terminate";
    case QT_FATAL_FAULT:
        return "Fatal Qt error";
    default:
        return "Unhandled exception";
    }
}

void FaultDetails( const Incident_t &Data, std::ostream &Report )
{
    const auto &Exception = Data.Exception;
    const auto &C = Data.Context;
    Report << std::format( "{} 0x{:08X}, thread {}, instruction 0x{:X}\n", ExceptionName( Exception.ExceptionCode ),
                           Exception.ExceptionCode, Data.iFaultThread, C.Rip );

    if ( Exception.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && Exception.NumberParameters >= 2 )
    {
        const auto iAction = Exception.ExceptionInformation[0];
        Report << std::format( "Invalid {} at 0x{:X}\n", iAction == 8 ? "execution" : iAction ? "write"
                                                                                              : "read",
                               Exception.ExceptionInformation[1] );
    }

    Report << std::format( "RIP {:X} RSP {:X} RBP {:X} RFLAGS {:X}\nRAX {:X} RBX {:X} RCX {:X} RDX {:X} RSI {:X} RDI {:X}\n"
                           "R8 {:X} R9 {:X} R10 {:X} R11 {:X} R12 {:X} R13 {:X} R14 {:X} R15 {:X}\n",
                           C.Rip, C.Rsp, C.Rbp, C.EFlags, C.Rax, C.Rbx, C.Rcx, C.Rdx, C.Rsi, C.Rdi,
                           C.R8, C.R9, C.R10, C.R11, C.R12, C.R13, C.R14, C.R15 );
}

fs::path Record( const Incident_t &Data, ULONGLONG nHang, bool bExited )
{
    const bool bCrash = !nHang && !bExited;
    const auto Folder = CreateFolder( Data );

    if ( Folder.empty() )
        return {};

    std::ofstream Report( Folder / "report.txt", std::ios::binary );
    Report << ( nHang ? "Suspected hang" : "Crash" ) << " | UTC " << Stamp() << "\n"
           << Data.Build << "\n";
    Report << "Process " << Data.iProcess << " | main thread " << Data.iMainThread << " | uptime " << AwakeMilliseconds() - Data.iStart << " ms\n";

    if ( nHang )
        Report << "No main event loop heartbeat for " << nHang << " ms\n";
    else if ( bExited )
    {
        DWORD iExit = 0;
        GetExitCodeProcess( Data.hEditor, &iExit );
        Report << std::format( "Abnormal exit 0x{:08X}. Process ended before capture. No exception context or dump available.\n", iExit );
    }
    else
        FaultDetails( Data, Report );

    SystemDetails( Data, Report );
    Report << "Editor " << Snapshot( Data.State ) << "\nRecent activity\n";
    History( Data, Report );
    std::ofstream Log( Folder / "editor.log", std::ios::binary );
    History( Data, Log );
    Log.close();
    Report.flush();

    if ( !bExited )
        CaptureDump( Data, Folder / ( nHang ? L"hang.dmp" : L"crash.dmp" ), bCrash, Report );

    Report.close();

    if ( bCrash )
        SetEvent( Data.hCaptured );

    if ( Report )
    {
        std::ofstream( Folder / PENDING ) << "1\n";
        Notify( Folder );
    }

    ReviewReports( Folder.parent_path(), false );

    return Folder;
}

int Watch( Incident_t &Data )
{
    const HANDLE Handles[]{ Data.hSignal, Data.hEditor };
    fs::path Hang;
    auto iStart = Data.iStart;
    auto iSample = iStart;
    bool bSampled = false;

    ReviewReports( Data.Root, true );

    for ( ;; )
    {
        const auto iResult = WaitForMultipleObjects( 2, Handles, FALSE, 250 );

        if ( iResult == WAIT_FAILED )
            return 1;

        if ( Data.iFault == 2 )
        {
            Record( Data, 0, false );
            break;
        }

        BOOL bDebugger = FALSE;
        CheckRemoteDebuggerPresent( Data.hEditor, &bDebugger );

        if ( iResult == WAIT_OBJECT_0 + 1 )
        {
            if ( !Data.iFinished && !bDebugger && Hang.empty() )
                Record( Data, 0, true );

            break;
        }

        const auto iNow = AwakeMilliseconds();
        const auto iBeat = static_cast<ULONGLONG>( InterlockedCompareExchange64( &Data.iHeartbeat, 0, 0 ) );

        if ( bDebugger || Data.iFinished )
            iStart = iNow;

        if ( iBeat > iStart )
        {
            if ( !Hang.empty() )
                std::ofstream( Hang / "report.txt", std::ios::app ) << "\nResponsive again at " << Stamp() << " UTC after " << iBeat - iStart << " ms\n";

            Hang.clear();
            iStart = iBeat;
        }

        if ( iNow <= iStart || iNow - iStart < HANG_MILLISECONDS )
            continue;

        if ( Hang.empty() )
        {
            Hang = Record( Data, iNow - iStart, false );
            iSample = AwakeMilliseconds();
            bSampled = false;
        }
        else if ( !bSampled && iNow - iSample >= 1500 )
        {
            std::ofstream Report( Hang / "report.txt", std::ios::app );
            Report << "\nSecond stack sample after " << iNow - iStart << " ms\n";
            const auto Temporary = Hang / "sample.tmp";
            CaptureDump( Data, Temporary, false, Report );
            DeleteFileW( Temporary.c_str() );
            bSampled = true;
        }
    }

    for ( int i = 0; i < 930 && g_nNotices; ++i )
        Sleep( 100 );

    return 0;
}

}

int RunReporter( HANDLE hMapping )
{
    auto *pData = static_cast<Incident_t *>( MapViewOfFile( hMapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof( Incident_t ) ) );

    if ( !pData || pData->iVersion != REPORT_VERSION || !pData->iProcess || GetProcessId( pData->hEditor ) != pData->iProcess )
        return 1;

    // Peter: I bound the helper's lifetime even if a driver or symbol reader
    // stalls after the editor exits. Only the helper ends on this timeout.
    std::thread( [hEditor = pData->hEditor]
                 {
                     if ( WaitForSingleObject( hEditor, INFINITE ) == WAIT_OBJECT_0 )
                     {
                         Sleep( 120000 );
                         TerminateProcess( GetCurrentProcess(), 1 );
                     }
                 } )
        .detach();

    return Watch( *pData );
}

}

int wmain( int nArgc, wchar_t *Argv[] )
{
    if ( nArgc != 3 || wcscmp( Argv[1], L"--watch" ) )
        return 1;

    try
    {
        return claw::RunReporter( reinterpret_cast<HANDLE>( wcstoull( Argv[2], nullptr, 10 ) ) );
    }
    catch ( const std::exception & )
    {
        return 1;
    }
}
