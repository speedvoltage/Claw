#pragma once

#include <cstddef>
#include <cstdint>

namespace claw
{

void StartDiagnostics();
void StopDiagnostics();
void DiagnosticsHeartbeat();
void DiagnosticEvent( const char *pszEvent );
void DiagnosticState( const char *pszState );
void DiagnosticGraphics( const char *pszAdapter, std::uint32_t iVendor, std::uint32_t iDriver, std::uint32_t iAPI );
void DiagnosticFatal();

}
