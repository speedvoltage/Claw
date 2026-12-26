#pragma once

#include "windows_incident.h"

#include <filesystem>
#include <iosfwd>

namespace claw
{

bool CaptureDump( const Incident_t &Data, const std::filesystem::path &Path, bool bCrash, std::ostream &Report );
std::string Utf8( const wchar_t *pszText );

}
