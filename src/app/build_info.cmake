string(TIMESTAMP build "%Y%m%d" UTC)
string(SUBSTRING "${build}" 0 4 year)
string(SUBSTRING "${build}" 4 4 day)
string(REGEX REPLACE "^0" "" day "${day}")
string(REPLACE "." "," components "${VERSION}")

if(EXISTS "${SOURCE_DIR}/.git")
    execute_process(COMMAND git rev-parse --verify HEAD WORKING_DIRECTORY "${SOURCE_DIR}"
        OUTPUT_VARIABLE revision OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
else()
    set(revision "$ENV{CLAW_SOURCE_COMMIT}")
endif()

string(LENGTH "${revision}" length)
if(NOT revision MATCHES "^[0-9a-f]+$" OR NOT (length EQUAL 40 OR length EQUAL 64))
    set(revision "unknown")
endif()
string(SUBSTRING "${revision}" 0 12 short_revision)

file(CONFIGURE OUTPUT claw_build.h CONTENT [=[#pragma once

#define CLAW_VERSION "@VERSION@"
#define CLAW_BUILD_NUMBER "@build@"
#define CLAW_REVISION "@revision@"
#define CLAW_SHORT_REVISION "@short_revision@"
#define CLAW_FILE_VERSION @components@,@year@,@day@
#define CLAW_FILE_VERSION_STRING "@VERSION@.@year@.@day@"
]=] @ONLY)

file(CONFIGURE OUTPUT claw_build.txt CONTENT [=[Version=@VERSION@
Build=@build@
Revision=@revision@
FileVersion=@VERSION@.@year@.@day@
]=] @ONLY)
