@echo off
setlocal EnableExtensions DisableDelayedExpansion
pushd "%~dp0.." || exit /b 1

if not "%~2"=="" goto usage
if not "%~1"=="" if /i not "%~1"=="--no-open" goto usage

if exist "build\vs-env.cmd" (
    call "build\vs-env.cmd"
    if errorlevel 1 goto failed
)

set "vs="
set "vswhere=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%vswhere%" (
    for /f "usebackq delims=" %%I in (`"%vswhere%" -latest -version [17.0^,18.0^) -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "vs=%%I"
)

if defined vs set "PATH=%PATH%;%vs%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin"
set "PATH=%PATH%;%ProgramFiles%\CMake\bin;C:\Qt\Tools\CMake_64\bin"
where cmake.exe >nul 2>&1
if errorlevel 1 (
    echo Install CMake 3.21 or newer on PATH or add C++ CMake tools for Windows in Visual Studio Installer.
    goto failed
)

if not defined CMAKE_PREFIX_PATH if defined CLAW_QT_PREFIX set "CMAKE_PREFIX_PATH=%CLAW_QT_PREFIX%"
if not defined CMAKE_PREFIX_PATH if defined QTDIR set "CMAKE_PREFIX_PATH=%QTDIR%"
if not defined CMAKE_PREFIX_PATH set "CMAKE_PREFIX_PATH=C:\Qt\6.10.2\msvc2022_64"

cmake.exe --preset windows-vs2022
if errorlevel 1 (
    echo Check Visual Studio 2022 Desktop development with C++, the Windows SDK and VULKAN_SDK.
    echo Set CMAKE_PREFIX_PATH to the Qt 6.10.2 MSVC x64 kit with Shader Tools.
    goto failed
)

set "solution=%CD%\build\windows-vs2022\Claw.sln"
if not exist "%solution%" (
    echo Could not find "%solution%".
    goto failed
)
echo Generated "%solution%"
if /i "%~1"=="--no-open" goto done
if not defined vs (
    echo Install the Visual Studio 2022 IDE with Desktop development with C++ to open this solution.
    goto failed
)

start "" "%vs%\Common7\IDE\devenv.exe" "%solution%"
if errorlevel 1 goto failed

:done
popd
exit /b 0

:usage
echo Usage: create_solution.bat [--no-open]

:failed
popd
if "%~1"=="" if not defined CLAW_NO_PAUSE pause
exit /b 1
