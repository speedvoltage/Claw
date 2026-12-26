#include "windows_dump.h"

#include <dbghelp.h>
#include <cstdio>
#include <format>
#include <ostream>
#include <string>

namespace claw
{

std::string Utf8( const wchar_t *pszText )
{
    const int nBytes = WideCharToMultiByte( CP_UTF8, 0, pszText, -1, nullptr, 0, nullptr, nullptr );

    if ( nBytes <= 1 )
        return {};

    std::string strText( nBytes, '\0' );
    WideCharToMultiByte( CP_UTF8, 0, pszText, -1, strText.data(), nBytes, nullptr, nullptr );
    strText.pop_back();

    return strText;
}

namespace
{

const wchar_t *BaseName( const wchar_t *pszPath )
{
    const auto *pszSlash = wcsrchr( pszPath, L'\\' );

    return pszSlash ? pszSlash + 1 : pszPath;
}

std::string ThreadName( DWORD iThread )
{
    const auto hThread = OpenThread( THREAD_QUERY_LIMITED_INFORMATION, FALSE, iThread );

    if ( !hThread )
        return {};

    PWSTR pName = nullptr;
    std::string strName;

    if ( SUCCEEDED( GetThreadDescription( hThread, &pName ) ) && pName )
    {
        strName = Utf8( pName ).substr( 0, 100 );
        LocalFree( pName );
    }

    CloseHandle( hThread );

    return strName;
}

template <typename T>
T *Stream( void *pDump, MINIDUMP_STREAM_TYPE Type )
{
    MINIDUMP_DIRECTORY *pDirectory = nullptr;
    void *pData = nullptr;
    ULONG nBytes = 0;

    if ( !MiniDumpReadDumpStream( pDump, Type, &pDirectory, &pData, &nBytes ) )
        return nullptr;

    return static_cast<T *>( pData );
}

// Peter: I walk the stacks saved in this dump. Suspending live threads
// during symbol lookup could freeze a recovered editor or its loader.
// https://learn.microsoft.com/windows/win32/api/dbghelp/nf-dbghelp-stackwalk64
const MINIDUMP_THREAD *g_pThread = nullptr;
const BYTE *g_pDump = nullptr;

BOOL CALLBACK ReadStack( HANDLE hProcess, DWORD64 iAddress, PVOID pBuffer, DWORD nBytes, LPDWORD pRead )
{
    const auto &Stack = g_pThread->Stack;
    const auto iOffset = iAddress - Stack.StartOfMemoryRange;

    if ( iOffset < Stack.Memory.DataSize )
    {
        *pRead = std::min( nBytes, Stack.Memory.DataSize - static_cast<DWORD>( iOffset ) );
        memcpy( pBuffer, g_pDump + Stack.Memory.Rva + iOffset, *pRead );

        return TRUE;
    }

    SIZE_T nRead = 0;
    const auto bRead = ReadProcessMemory( hProcess, reinterpret_cast<void *>( iAddress ), pBuffer, nBytes, &nRead );
    *pRead = static_cast<DWORD>( nRead );

    return bRead;
}

std::string ModuleAddress( const MINIDUMP_MODULE_LIST *pModules, DWORD64 iPC )
{
    for ( ULONG i = 0; pModules && i < pModules->NumberOfModules; ++i )
    {
        const auto &Module = pModules->Modules[i];

        if ( iPC - Module.BaseOfImage < Module.SizeOfImage )
        {
            const auto *pName = reinterpret_cast<const MINIDUMP_STRING *>( g_pDump + Module.ModuleNameRva );

            return std::format( "{}+0x{:X}", Utf8( BaseName( pName->Buffer ) ), iPC - Module.BaseOfImage );
        }
    }

    return "unknown module";
}

void Modules( HANDLE hProcess, const MINIDUMP_MODULE_LIST &List, bool bSymbols, std::ostream &Report )
{
    Report << "\nModules (base, size, version, PDB GUID and age)\n";

    for ( ULONG i = 0; i < List.NumberOfModules; ++i )
    {
        const auto &Module = List.Modules[i];
        const auto *pszName = reinterpret_cast<const MINIDUMP_STRING *>( g_pDump + Module.ModuleNameRva )->Buffer;
        const auto &Version = Module.VersionInfo;
        Report << std::format( "{} 0x{:X} {} {}.{}.{}.{}", Utf8( BaseName( pszName ) ), Module.BaseOfImage, Module.SizeOfImage,
                               HIWORD( Version.dwFileVersionMS ), LOWORD( Version.dwFileVersionMS ),
                               HIWORD( Version.dwFileVersionLS ), LOWORD( Version.dwFileVersionLS ) );

        const auto *pCodeView = g_pDump + Module.CvRecord.Rva;

        if ( Module.CvRecord.DataSize >= 24 && memcmp( pCodeView, "RSDS", 4 ) == 0 )
        {
            GUID ID{};
            DWORD iAge = 0;
            memcpy( &ID, pCodeView + 4, sizeof( ID ) );
            memcpy( &iAge, pCodeView + 20, sizeof( iAge ) );
            wchar_t Text[40]{};
            StringFromGUID2( ID, Text, 40 );
            Report << " " << Utf8( Text ) << " age " << iAge;
        }

        Report << "\n";

        if ( bSymbols && pszName[0] && pszName[1] == L':' && GetDriveTypeW( std::wstring( pszName, 3 ).c_str() ) == DRIVE_FIXED )
            SymLoadModuleExW( hProcess, nullptr, pszName, nullptr, Module.BaseOfImage, Module.SizeOfImage, nullptr, 0 );
    }
}

void Walk( HANDLE hProcess, const MINIDUMP_THREAD &Thread, CONTEXT Context, const MINIDUMP_MODULE_LIST *pModules,
           bool bSymbols, std::ostream &Report )
{
    g_pThread = &Thread;
    STACKFRAME64 Frame{};
    Frame.AddrPC = { Context.Rip, 0, AddrModeFlat };
    Frame.AddrFrame = { Context.Rbp, 0, AddrModeFlat };
    Frame.AddrStack = { Context.Rsp, 0, AddrModeFlat };
    DWORD64 iPreviousPC = 0;
    DWORD64 iPreviousStack = 0;
    int nFrames = 0;

    for ( int i = 0; i < 128 && Frame.AddrPC.Offset; ++i )
    {
        const auto iPC = Frame.AddrPC.Offset;

        if ( iPC != iPreviousPC || Frame.AddrStack.Offset != iPreviousStack )
        {
            Report << std::format( "  #{:02} 0x{:016X} {}", nFrames++, iPC, ModuleAddress( pModules, iPC ) );
            alignas( SYMBOL_INFOW ) BYTE Storage[sizeof( SYMBOL_INFOW ) + MAX_SYM_NAME * sizeof( wchar_t )]{};
            auto *pSymbol = reinterpret_cast<SYMBOL_INFOW *>( Storage );
            pSymbol->SizeOfStruct = sizeof( SYMBOL_INFOW );
            pSymbol->MaxNameLen = MAX_SYM_NAME;
            DWORD64 iOffset = 0;

            if ( bSymbols && SymFromAddrW( hProcess, iPC, &iOffset, pSymbol ) )
            {
                Report << std::format( " {}+0x{:X}", Utf8( pSymbol->Name ), iOffset );
                IMAGEHLP_LINEW64 Line{};
                Line.SizeOfStruct = sizeof( Line );
                DWORD iLineOffset = 0;

                if ( SymGetLineFromAddrW64( hProcess, iPC, &iLineOffset, &Line ) )
                    Report << " " << Utf8( BaseName( Line.FileName ) ) << ":" << Line.LineNumber;
            }
            else
                Report << " [unresolved]";

            Report << "\n";
        }
        else if ( i > 1 )
            break;

        iPreviousPC = iPC;
        iPreviousStack = Frame.AddrStack.Offset;

        if ( !bSymbols || !StackWalk64( IMAGE_FILE_MACHINE_AMD64, hProcess, nullptr, &Frame, &Context, ReadStack,
                                        SymFunctionTableAccess64, SymGetModuleBase64, nullptr ) )
            break;
    }

    if ( !nFrames )
        Report << "  No stack available\n";
}

void ReadDump( void *pDump, const Incident_t &Data, bool bCrash, std::ostream &Report )
{
    g_pDump = static_cast<BYTE *>( pDump );
    const auto *pThreads = Stream<MINIDUMP_THREAD_LIST>( pDump, ThreadListStream );
    const auto *pModules = Stream<MINIDUMP_MODULE_LIST>( pDump, ModuleListStream );
    const auto *pFault = Stream<MINIDUMP_EXCEPTION_STREAM>( pDump, ExceptionStream );

    if ( bCrash )
        Report << "Faulting module " << ModuleAddress( pModules, Data.Context.Rip ) << "\n";

    if ( !pThreads || ( bCrash && !pFault ) )
        Report << "Incomplete dump streams\n";

    wchar_t Directory[32768]{};
    GetModuleFileNameW( nullptr, Directory, 32768 );
    const auto Bin = std::filesystem::path( Directory ).parent_path();
    const auto hProcess = Data.hEditor;
    SymSetOptions( SYMOPT_UNDNAME | SYMOPT_LOAD_LINES | SYMOPT_FAIL_CRITICAL_ERRORS | SYMOPT_NO_PROMPTS |
                   SYMOPT_IGNORE_NT_SYMPATH | SYMOPT_DEFERRED_LOADS | SYMOPT_EXACT_SYMBOLS | SYMOPT_DISABLE_SYMSRV_AUTODETECT );
    const bool bSymbols = SymInitializeW( hProcess, Bin.c_str(), FALSE );

    if ( pModules )
        Modules( hProcess, *pModules, bSymbols, Report );

    for ( ULONG i = 0; pThreads && i < pThreads->NumberOfThreads; ++i )
    {
        const auto &Thread = pThreads->Threads[i];
        const bool bFault = pFault && Thread.ThreadId == pFault->ThreadId;
        Report << "\nThread " << Thread.ThreadId << ( Thread.ThreadId == Data.iMainThread ? " [main]" : "" )
               << ( bFault ? " [fault]" : "" ) << " " << ThreadName( Thread.ThreadId ) << "\n";
        const auto &Location = bFault ? pFault->ThreadContext : Thread.ThreadContext;

        if ( Location.DataSize < sizeof( CONTEXT ) )
        {
            Report << "  Missing x64 context\n";
            continue;
        }

        CONTEXT Context;
        memcpy( &Context, g_pDump + Location.Rva, sizeof( Context ) );
        Walk( hProcess, Thread, Context, pModules, bSymbols, Report );
    }

    if ( bSymbols )
        SymCleanup( hProcess );

    g_pThread = nullptr;
    g_pDump = nullptr;
}

}

// Peter: I keep the reporter outside the process that owns the loader and
// pass a local copy of the exception pointers, including the original thread.
// https://learn.microsoft.com/windows/win32/api/minidumpapiset/nf-minidumpapiset-minidumpwritedump
bool CaptureDump( const Incident_t &Data, const std::filesystem::path &Path, bool bCrash, std::ostream &Report )
{
    const auto hFile = CreateFileW( Path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr );

    if ( hFile == INVALID_HANDLE_VALUE )
    {
        Report << "Cannot create dump. Windows error " << GetLastError() << "\n";

        return false;
    }

    auto Exception = Data.Exception;
    auto Context = Data.Context;
    EXCEPTION_POINTERS Pointers{ &Exception, &Context };
    MINIDUMP_EXCEPTION_INFORMATION Info{ Data.iFaultThread, &Pointers, FALSE };
    const auto Flags = static_cast<MINIDUMP_TYPE>( MiniDumpNormal | MiniDumpWithThreadInfo | MiniDumpWithoutOptionalData );
    const bool bSaved = MiniDumpWriteDump( Data.hEditor, Data.iProcess, hFile, Flags, bCrash ? &Info : nullptr, nullptr, nullptr );

    if ( bSaved )
    {
        const auto hMapping = CreateFileMappingW( hFile, nullptr, PAGE_READONLY, 0, 0, nullptr );

        if ( hMapping )
        {
            if ( auto *pDump = MapViewOfFile( hMapping, FILE_MAP_READ, 0, 0, 0 ) )
            {
                ReadDump( pDump, Data, bCrash, Report );
                UnmapViewOfFile( pDump );
            }
            else
                Report << "Cannot map dump for stack reading\n";

            CloseHandle( hMapping );
        }
        else
            Report << "Cannot reopen dump for stack reading\n";
    }
    else
        Report << "MiniDumpWriteDump failed with Windows error " << GetLastError() << "\n";

    CloseHandle( hFile );

    if ( !bSaved )
        DeleteFileW( Path.c_str() );

    return bSaved;
}

}
