string(TIMESTAMP build "%Y%m%d" UTC)
string(SUBSTRING "${build}" 0 4 year)
string(SUBSTRING "${build}" 4 4 day)
string(REGEX REPLACE "^0" "" day "${day}")
string(REPLACE "." "," components "${VERSION}")

set(build_suffix "")
if(EXISTS "${SOURCE_DIR}/.git")
    execute_process(COMMAND git rev-parse --verify HEAD WORKING_DIRECTORY "${SOURCE_DIR}"
        OUTPUT_VARIABLE commit OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    execute_process(COMMAND git rev-parse --is-shallow-repository WORKING_DIRECTORY "${SOURCE_DIR}"
        OUTPUT_VARIABLE shallow OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    if(shallow STREQUAL "false")
        execute_process(COMMAND git rev-list --first-parent --count HEAD WORKING_DIRECTORY "${SOURCE_DIR}"
            OUTPUT_VARIABLE revision OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    endif()
    execute_process(COMMAND git status --porcelain --untracked-files=normal
        WORKING_DIRECTORY "${SOURCE_DIR}" OUTPUT_VARIABLE changes RESULT_VARIABLE status ERROR_QUIET)
    if(NOT status STREQUAL "0")
        set(commit "unknown")
    elseif(NOT changes STREQUAL "")
        set(build_suffix " (modified)")
    endif()
else()
    set(commit "$ENV{CLAW_SOURCE_COMMIT}")
    set(revision "$ENV{CLAW_SOURCE_REVISION}")
endif()

string(LENGTH "${commit}" length)
if(NOT commit MATCHES "^[0-9a-f]+$" OR NOT (length EQUAL 40 OR length EQUAL 64))
    set(commit "unknown")
    set(build_suffix " (unverified)")
endif()
if(NOT revision MATCHES "^[1-9][0-9]*$")
    set(revision 0)
    set(build_suffix " (unverified)")
endif()

file(CONFIGURE OUTPUT claw_build.h CONTENT [=[#pragma once

#define CLAW_VERSION "@VERSION@"
#define CLAW_BUILD_NUMBER "@build@"
#define CLAW_REVISION "@revision@"
#define CLAW_BUILD_SUFFIX "@build_suffix@"
#define CLAW_GIT_COMMIT "@commit@"
#define CLAW_FILE_VERSION @components@,@year@,@day@
#define CLAW_FILE_VERSION_STRING "@VERSION@.@year@.@day@"
]=] @ONLY)

file(CONFIGURE OUTPUT claw_build.txt CONTENT [=[Version=@VERSION@
Build=@build@
Revision=@revision@
Commit=@commit@
Status=@build_suffix@
FileVersion=@VERSION@.@year@.@day@
]=] @ONLY)
