string(TIMESTAMP build "%Y%m%d" UTC)
string(SUBSTRING "${build}" 0 4 year)
string(SUBSTRING "${build}" 4 4 day)
string(REGEX REPLACE "^0" "" day "${day}")
if(NOT VERSION MATCHES "^([0-9]+)[.]([0-9]+)[.]([0-9]+)$")
    message(FATAL_ERROR "Use a numeric major.minor.patch project version.")
endif()
set(major "${CMAKE_MATCH_1}")
set(minor "${CMAKE_MATCH_2}")
set(patch "${CMAKE_MATCH_3}")
if(major GREATER 65535 OR minor GREATER 65535 OR patch GREATER 32767)
    message(FATAL_ERROR "Version exceeds the Windows resource limits.")
endif()

# Peter: I keep the date in FileVersion. The high bit in ProductVersion
# places patch releases above the year used by the original 1.0 binaries.
math(EXPR product_patch "32768 + ${patch}")
set(stage 65535)
set(prerelease_flag 0)
if(NOT "${PRERELEASE}" STREQUAL "")
    if(NOT PRERELEASE MATCHES "^(beta|rc)-([1-9][0-9]*)$" OR CMAKE_MATCH_2 GREATER 32767)
        message(FATAL_ERROR "Use beta-N or rc-N with N between 1 and 32767.")
    endif()
    set(stage "${CMAKE_MATCH_2}")
    if(CMAKE_MATCH_1 STREQUAL "rc")
        math(EXPR stage "32767 + ${stage}")
    endif()
    string(APPEND VERSION "-${PRERELEASE}")
    set(prerelease_flag 1)
endif()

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
#define CLAW_FILE_VERSION @major@,@minor@,@year@,@day@
#define CLAW_PRODUCT_VERSION @major@,@minor@,@product_patch@,@stage@
#define CLAW_PRERELEASE @prerelease_flag@
#define CLAW_FILE_VERSION_STRING "@major@.@minor@.@year@.@day@"
]=] @ONLY)

file(CONFIGURE OUTPUT claw_build.txt CONTENT [=[Version=@VERSION@
Build=@build@
Revision=@revision@
Commit=@commit@
Status=@build_suffix@
ProductVersion=@major@.@minor@.@product_patch@.@stage@
FileVersion=@major@.@minor@.@year@.@day@
]=] @ONLY)
