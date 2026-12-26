#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace claw
{

constexpr DWORD REPORT_VERSION = 1;
constexpr DWORD TERMINATE_FAULT = 0xe0434c01;
constexpr DWORD QT_FATAL_FAULT = 0xe0434c02;
constexpr unsigned HISTORY_LENGTH = 48;
constexpr ULONGLONG HANG_MILLISECONDS = 30000;

struct DiagnosticLine_t
{
    volatile LONG iSequence;
    char Text[256];
};

// Peter: I pass only anonymous inherited handles. The child never needs a
// named pipe, a global object or permission to attach to an arbitrary PID.
struct Incident_t
{
    DWORD iVersion;
    DWORD iProcess;
    DWORD iMainThread;
    HANDLE hEditor;
    HANDLE hSignal;
    HANDLE hCaptured;
    ULONGLONG iStart;
    volatile LONG64 iHeartbeat;
    volatile LONG iFinished;
    volatile LONG iFault;
    volatile LONG iEvents;
    DiagnosticLine_t State;
    DiagnosticLine_t Graphics;
    DiagnosticLine_t History[HISTORY_LENGTH];
    char Build[256];
    wchar_t Root[32768];
    DWORD iFaultThread;
    EXCEPTION_RECORD Exception;
    CONTEXT Context;
};

inline ULONGLONG AwakeMilliseconds()
{
    // Peter: I exclude suspend time so resuming the PC doesn't look like a hang.
    // https://learn.microsoft.com/windows/win32/api/realtimeapiset/nf-realtimeapiset-queryunbiasedinterrupttime
    ULONGLONG iTicks = 0;
    QueryUnbiasedInterruptTime( &iTicks );

    return iTicks / 10000;
}

}
