#include "windows_incident.h"
#include "claw_build.h"
#include "diagnostics.h"
#include "app/diagnostics.h"

#include <QtGlobal>
#include <cstdio>
#include <exception>
#include <vector>

namespace claw
{

namespace
{

Incident_t *g_pIncident = nullptr;
HANDLE g_hReporter = nullptr;

void Publish( DiagnosticLine_t &Line, const char *pszText )
{
    const LONG iSequence = Line.iSequence;

    if ( ( iSequence & 1 ) || InterlockedCompareExchange( &Line.iSequence, iSequence + 1, iSequence ) != iSequence )
        return;

    std::snprintf( Line.Text, sizeof( Line.Text ), "%s", pszText );
    InterlockedIncrement( &Line.iSequence );
}

LONG WINAPI CaptureException( EXCEPTION_POINTERS *pFault )
{
    auto *pData = g_pIncident;

    if ( !pData || IsDebuggerPresent() || InterlockedCompareExchange( &pData->iFault, 1, 0 ) )
        return EXCEPTION_CONTINUE_SEARCH;

    // Peter: I only copy the OS context here. The other process owns all
    // file access and symbol handling, even for an exhausted thread stack.
    pData->iFaultThread = GetCurrentThreadId();
    pData->Exception = *pFault->ExceptionRecord;
    pData->Exception.ExceptionRecord = nullptr;
    pData->Context = *pFault->ContextRecord;
    InterlockedExchange( &pData->iFault, 2 );
    SetEvent( pData->hSignal );

    const HANDLE Handles[]{ pData->hCaptured, g_hReporter };

    if ( WaitForMultipleObjects( 2, Handles, FALSE, 15000 ) != WAIT_OBJECT_0 )
        return EXCEPTION_CONTINUE_SEARCH;

    return EXCEPTION_EXECUTE_HANDLER;
}

void CaptureTermination( DWORD iReason )
{
    if ( IsDebuggerPresent() )
        return;

    CONTEXT Context{};
    RtlCaptureContext( &Context );
    EXCEPTION_RECORD Record{};
    Record.ExceptionCode = iReason;
    Record.ExceptionAddress = reinterpret_cast<void *>( Context.Rip );
    EXCEPTION_POINTERS Fault{ &Record, &Context };
    CaptureException( &Fault );
}

void Terminated()
{
    CaptureTermination( TERMINATE_FAULT );
    std::abort();
}

bool Launch( Incident_t &Data, HANDLE hMapping )
{
    HANDLE Handles[]{ hMapping, Data.hEditor, Data.hSignal, Data.hCaptured };
    SIZE_T nBytes = 0;
    InitializeProcThreadAttributeList( nullptr, 1, 0, &nBytes );
    std::vector<std::byte> Buffer( nBytes );
    STARTUPINFOEXW Startup{};
    Startup.StartupInfo.cb = sizeof( Startup );
    Startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>( Buffer.data() );

    if ( !InitializeProcThreadAttributeList( Startup.lpAttributeList, 1, 0, &nBytes ) )
        return false;

    wchar_t File[32768]{};
    const auto nLength = GetModuleFileNameW( nullptr, File, 32768 );
    std::wstring strPath( File, nLength );
    strPath.resize( strPath.find_last_of( L'\\' ) + 1 );
    strPath += L"ClawReporter.exe";
    auto strArgs = L"\"" + strPath + L"\" --watch " + std::to_wstring( reinterpret_cast<UINT_PTR>( hMapping ) );
    PROCESS_INFORMATION Process{};

    // Peter: I restrict inheritance to this session, then remove the
    // flags before starting compilers or the game.
    // https://learn.microsoft.com/windows/win32/api/processthreadsapi/nf-processthreadsapi-updateprocthreadattribute
    const bool bStarted = nLength && UpdateProcThreadAttribute( Startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, Handles, sizeof( Handles ), nullptr, nullptr ) &&
                          CreateProcessW( strPath.c_str(), strArgs.data(), nullptr, nullptr, TRUE, EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW,
                                          nullptr, nullptr, &Startup.StartupInfo, &Process );
    DeleteProcThreadAttributeList( Startup.lpAttributeList );

    if ( !bStarted )
        return false;

    CloseHandle( Process.hThread );
    g_hReporter = Process.hProcess;

    return true;
}

}

void StartDiagnostics()
{
    SECURITY_ATTRIBUTES Security{ sizeof( Security ), nullptr, TRUE };
    const auto hMapping = CreateFileMappingW( INVALID_HANDLE_VALUE, &Security, PAGE_READWRITE, 0, sizeof( Incident_t ), nullptr );

    if ( !hMapping )
        return;

    auto *pData = static_cast<Incident_t *>( MapViewOfFile( hMapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof( Incident_t ) ) );

    if ( !pData )
    {
        CloseHandle( hMapping );

        return;
    }

    pData->iVersion = REPORT_VERSION;
    pData->iProcess = GetCurrentProcessId();
    pData->iMainThread = GetCurrentThreadId();
    pData->iStart = AwakeMilliseconds();
    pData->iHeartbeat = pData->iStart;
    pData->hSignal = CreateEventW( &Security, FALSE, FALSE, nullptr );
    pData->hCaptured = CreateEventW( &Security, TRUE, FALSE, nullptr );
    DuplicateHandle( GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(), &pData->hEditor,
                     SYNCHRONIZE | PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, TRUE, 0 );
    const auto strRoot = ReportDirectory().toStdWString();
    std::snprintf( pData->Build, sizeof( pData->Build ), "Claw %s build %s revision %s%s | %s | %s x64 | MSVC %d | Qt %s",
                   CLAW_VERSION, CLAW_BUILD_NUMBER, CLAW_REVISION, CLAW_BUILD_SUFFIX, CLAW_GIT_COMMIT, CLAW_CONFIGURATION, _MSC_FULL_VER, qVersion() );
    const bool bReady = pData->hEditor && pData->hSignal && pData->hCaptured && !strRoot.empty() &&
                        !wcscpy_s( pData->Root, strRoot.c_str() ) && Launch( *pData, hMapping );
    CloseHandle( hMapping );

    if ( pData->hEditor )
        CloseHandle( pData->hEditor );

    for ( auto hEvent : { pData->hSignal, pData->hCaptured } )
    {
        if ( bReady )
            SetHandleInformation( hEvent, HANDLE_FLAG_INHERIT, 0 );
        else if ( hEvent )
            CloseHandle( hEvent );
    }

    if ( !bReady )
    {
        UnmapViewOfFile( pData );

        return;
    }

    g_pIncident = pData;
    ULONG nReserve = 65536;
    SetThreadStackGuarantee( &nReserve );
    SetUnhandledExceptionFilter( CaptureException );
    std::set_terminate( Terminated );
    DiagnosticEvent( "Starting editor" );
}

void StopDiagnostics()
{
    // Peter: I leave the mapping alive for late worker and static destructors.
    if ( g_pIncident )
        InterlockedExchange( &g_pIncident->iFinished, 1 );
}

void DiagnosticsHeartbeat()
{
    if ( g_pIncident )
        InterlockedExchange64( &g_pIncident->iHeartbeat, AwakeMilliseconds() );
}

void DiagnosticEvent( const char *pszEvent )
{
    if ( !g_pIncident )
        return;

    const auto iIndex = static_cast<unsigned>( InterlockedIncrement( &g_pIncident->iEvents ) - 1 ) % HISTORY_LENGTH;
    char Text[256];
    std::snprintf( Text, sizeof( Text ), "+%llu ms  %s", AwakeMilliseconds() - g_pIncident->iStart, pszEvent );
    Publish( g_pIncident->History[iIndex], Text );
}

void DiagnosticState( const char *pszState )
{
    if ( g_pIncident )
        Publish( g_pIncident->State, pszState );
}

void DiagnosticGraphics( const char *pszAdapter, std::uint32_t iVendor, std::uint32_t iDriver, std::uint32_t iAPI )
{
    char Text[256];
    std::snprintf( Text, sizeof( Text ), "%s | vendor 0x%04x | driver 0x%08x | Vulkan %u.%u.%u",
                   pszAdapter, iVendor, iDriver, iAPI >> 22, ( iAPI >> 12 ) & 1023, iAPI & 4095 );

    if ( g_pIncident )
        Publish( g_pIncident->Graphics, Text );
}

void DiagnosticFatal()
{
    CaptureTermination( QT_FATAL_FAULT );
}

}
