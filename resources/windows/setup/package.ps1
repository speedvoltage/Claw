[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$OutputDirectory,
    [Parameter(Mandatory)][string]$Iscc,
    [string]$QtPrefix = $env:CLAW_QT_PREFIX,
    [string]$QtNotices = $env:CLAW_QT_NOTICES,
    [string]$ShaderBaker = "$env:CLAW_QT_PREFIX\bin\qsb.exe",
    [Parameter(Mandatory)][string]$NoticeDirectory
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

function Invoke-Tool([string]$File, [string[]]$Arguments) {
    & $File @Arguments
    if ($LASTEXITCODE) { throw "$File failed with exit code $LASTEXITCODE." }
}

$source = (Resolve-Path "$PSScriptRoot\..\..\..").Path
$work = [IO.Path]::GetFullPath($OutputDirectory)
if ($work.StartsWith("$source\", [StringComparison]::OrdinalIgnoreCase) -or $work -eq $source) {
    throw 'Choose a build directory outside the source tree.'
}
if ($env:VSCMD_ARG_HOST_ARCH -ne 'x64' -or $env:VSCMD_ARG_TGT_ARCH -ne 'x64' -or ![Environment]::Is64BitProcess) {
    throw 'Use an x64 native Visual Studio developer prompt.'
}

$Iscc = (Resolve-Path -LiteralPath $Iscc).Path
$qt = (Resolve-Path -LiteralPath $QtPrefix).Path
$crt = (Resolve-Path "$env:VCToolsRedistDir\x64\Microsoft.VC143.CRT").Path
$sbom = "$qt\sbom\qtbase-6.10.2.spdx"
$qtSource = "$qt\Claw-Qt-6.10.2-source.zip"
$runtimeRecord = "$qt\claw-qt.txt"
if (!(Test-Path -LiteralPath $runtimeRecord -PathType Leaf)) {
    throw 'Build the Vulkan-corrected Qt runtime with build_qt.ps1 and pass its install folder as -QtPrefix.'
}
foreach ($path in @("$qt\bin\windeployqt.exe",$ShaderBaker,$qtSource,"$env:VULKAN_SDK\Include\vulkan\vulkan.h",
                    "$crt\msvcp140.dll","$crt\vcruntime140.dll","$crt\vcruntime140_1.dll",$sbom,
                    "$QtNotices\GPL-3.0.txt","$QtNotices\LGPL-3.0.txt","$QtNotices\Qt-EntryPoint-BSD-3-Clause.txt",
                    "$NoticeDirectory\NOTICE-WINDOWS.txt","$NoticeDirectory\LICENSE-INVENTORY.md",
                    "$NoticeDirectory\windows-artifacts.ps1","$NoticeDirectory\Vulkan-Headers.txt",
                    (Join-Path (Split-Path $Iscc) 'license.txt'))) {
    if (!(Test-Path -LiteralPath $path -PathType Leaf)) { throw "Required packaging input missing at $path" }
}
foreach ($tool in 'ninja','cmake','cl','dumpbin') { $null = Get-Command "$tool.exe" }

$runtime = @(Get-Content -LiteralPath $runtimeRecord)
if ($runtime.Count -ne 2 -or $runtime[0] -ne (Get-FileHash "$qt\bin\Qt6Gui.dll").Hash -or
    $runtime[1] -ne (Get-FileHash $qtSource).Hash) {
    throw 'The Qt runtime and its corresponding source must come from the same build.'
}

$build = "$work\build"
$stage = Join-Path $work ('stage-' + [guid]::NewGuid().ToString('N'))
$payload = "$stage\release"
$null = New-Item -ItemType Directory -Path $payload
$oldPath = $env:PATH
$oldHostPath = $env:QT_HOST_PATH
$oldPlugins = $env:QT_PLUGIN_PATH
Push-Location $source
try {
    $env:PATH = "$qt\bin;$oldPath"
    $env:QT_HOST_PATH = $null
    $env:QT_PLUGIN_PATH = "$qt\plugins"
    Invoke-Tool cmake.exe @('--preset','windows-release','-B',$build,'-DCLAW_PACKAGE=ON',"-DCMAKE_PREFIX_PATH=$qt","-DQt6_DIR=$qt\lib\cmake\Qt6","-DCLAW_QSB=$ShaderBaker")
    Invoke-Tool cmake.exe @('--build',$build,'--target','claw')

    $cache = Get-Content "$build\CMakeCache.txt" -Raw
    $metadata = ConvertFrom-StringData (Get-Content "$build\claw_build.txt" -Raw)
    $version = $metadata.Version
    $number = $metadata.Build
    $fileVersion = $metadata.FileVersion
    if ($version -cnotmatch '^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)(-(beta|rc)-[1-9][0-9]*)?$' -or
        $number -notmatch '^[0-9]{8}$' -or
        $metadata.Revision -notmatch '^[1-9][0-9]*$' -or $metadata.Commit -notmatch '^([0-9a-f]{40}|[0-9a-f]{64})$' -or
        $metadata.Status -or $cache -notmatch 'CMAKE_BUILD_TYPE:STRING=Release') {
        throw 'Packaging requires a clean Release build with a known commit and a full Git history.'
    }
    $revision = $metadata.Revision
    if ((git rev-parse --verify HEAD) -cne $metadata.Commit -or (git rev-parse --is-shallow-repository) -ne 'false' -or
        (git rev-list --first-parent --count HEAD) -ne $revision -or (git status --porcelain --untracked-files=normal) -or $LASTEXITCODE) {
        throw 'The release must match the clean working tree and its complete Git history.'
    }
    $productVersion = $metadata.ProductVersion
    foreach ($name in 'Claw','ClawReporter') {
        $info = (Get-Item "$build\$name.exe").VersionInfo
        $numericProduct = "$($info.ProductMajorPart).$($info.ProductMinorPart).$($info.ProductBuildPart).$($info.ProductPrivatePart)"
        if ($info.ProductVersion -cne $version -or $info.FileVersion -ne $fileVersion -or $numericProduct -ne $productVersion -or
            $info.Comments -ne "Build $number, Revision $($metadata.Revision)") {
            throw "Build information does not match $name.exe."
        }
    }

    . "$NoticeDirectory\windows-artifacts.ps1"
    $symbols = "$work\symbols\$version-$number-$revision"
    Save-ClawSymbols $build $symbols
    Copy-Item -LiteralPath "$build\claw_build.txt" -Destination $symbols
    $editor = "$payload\Claw.exe"
    Copy-Item -LiteralPath "$build\Claw.exe" -Destination $editor
    Copy-Item -LiteralPath "$build\ClawReporter.exe" -Destination $payload
    Copy-Item -LiteralPath "$source\LICENSE" -Destination $payload
    Invoke-Tool windeployqt.exe @('--release','--no-translations','--no-compiler-runtime','--no-system-d3d-compiler','--no-system-dxc-compiler',
                                 '--no-opengl-sw','--include-plugins','qmodernwindowsstyle','--dir',$payload,$editor)
    Remove-ClawSystemIcu $payload
    if ((Get-FileHash "$payload\Qt6Gui.dll").Hash -ne $runtime[0]) {
        throw 'Deployment selected a different Qt runtime.'
    }
    foreach ($dll in 'Qt6Core','Qt6Gui','Qt6Network','Qt6Widgets','platforms\qwindows','styles\qmodernwindowsstyle') {
        $info = (Get-Item "$payload\$dll.dll").VersionInfo
        if ("$($info.FileMajorPart).$($info.FileMinorPart).$($info.FileBuildPart)" -ne '6.10.2') {
            throw "Unexpected Qt version in $dll"
        }
    }

    foreach ($dll in 'msvcp140','msvcp140_1','msvcp140_2','msvcp140_atomic_wait','vcruntime140','vcruntime140_1') {
        Copy-Item -LiteralPath "$crt\$dll.dll" -Destination $payload
    }
    @('[Paths]','Prefix=.','Plugins=.') | Set-Content "$payload\qt.conf" -Encoding ASCII
    $binaries = Get-ChildItem $payload -Recurse -File -Include '*.dll','*.exe'
    $dependencies = foreach ($binary in $binaries) {
        # Peter: Qt can embed its own source path even in a Release DLL.
        $image = [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($binary.FullName))
        if ($image -match '(?i)[a-z]:[/\\]users[/\\]') {
            throw "Private build path in $($binary.Name). Rebuild outside the user profile."
        }
        $pe = Invoke-Tool dumpbin.exe @('/headers','/dependents',$binary.FullName)
        if (!($pe -match '^\s+8664\s')) { throw "Expected an x64 binary at $binary" }
        foreach ($line in $pe) {
            if ($line -match '^\s+([\w.-]+\.dll)\s*$') {
                $dll = $Matches[1]
                $systemLibrary = $dll -notmatch '^(msvcp|vcruntime|concrt|Qt6)' -and (Test-Path "$env:SystemRoot\System32\$dll")
                if (!(Test-Path "$payload\$dll") -and !$systemLibrary -and $dll -notmatch '^(api|ext)-ms-') {
                    throw "Missing dependency $dll for $binary"
                }
                "$($binary.Name) $dll"
            }
        }
    }
    $dependencies | Set-Content "$stage\dependencies.txt"
    Copy-Item "$NoticeDirectory\NOTICE-WINDOWS.txt" "$payload\NOTICE.txt"
    $inventory = (Get-Content "$NoticeDirectory\LICENSE-INVENTORY.md" -Raw -Encoding UTF8).Replace(
        'Microsoft Visual C++ x64 Redistributable supplied separately','Microsoft VC143 x64 runtime DLLs deployed beside Claw.exe')
    $inventory | Set-Content "$payload\LICENSE-INVENTORY.md" -Encoding UTF8
    Copy-Item -LiteralPath $QtNotices -Destination "$payload\licenses" -Recurse
    # Peter: Qt inserts absolute build paths into the generated resource comments.
    $buildRoot = (Split-Path $qt).Replace('\','/') + '/build/'
    $inventoryText = [IO.File]::ReadAllText($sbom).Replace($buildRoot,'generated/')
    if ($inventoryText -match '(?i)[a-z]:[/\\]users[/\\]') { throw 'Private path in Qt inventory.' }
    [IO.File]::WriteAllText("$payload\licenses\qtbase-6.10.2.spdx", $inventoryText)
    Copy-Item -LiteralPath "$NoticeDirectory\Vulkan-Headers.txt" -Destination "$payload\licenses"
    Copy-Item -LiteralPath (Join-Path (Split-Path $Iscc) 'license.txt') -Destination "$payload\licenses\Inno-Setup.txt"
    Set-ClawQtNotices "$payload\licenses"
    @("Claw $version","Build $number","Revision $revision","Qt 6.10.2","Qt source SHA256 $($runtime[1])","Microsoft VC143 x64 CRT (app-local)") | Set-Content "$payload\BUILD.txt" -Encoding ASCII
    $files = @(Get-ChildItem $payload -File -Recurse -Force | Sort-Object FullName)
    $longest = 0
    $lines = foreach ($file in $files) {
        $relative = $file.FullName.Substring($payload.Length+1)
        if ($relative -notmatch '^[\x20-\x7E]+$' -or $file.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "Invalid payload entry $relative" }
        $longest = [Math]::Max($longest,$relative.Length)
        "$( (Get-FileHash -LiteralPath $file.FullName).Hash )  $relative"
    }
    $lines | Set-Content "$stage\files.txt" -Encoding ASCII
    $bytes = ($files | Measure-Object -Property Length -Sum).Sum + ($files.Length * 4096) + 4MB
    Invoke-Tool cl.exe @('/nologo','/std:c++20','/EHsc','/O2','/MT','/W4','/LD',"$PSScriptRoot\setup_support.cpp",
                         "/Fo$stage\support.obj","/Fe$stage\setup_support.dll",'/link',"/IMPLIB:$stage\support.lib",
                         'advapi32.lib','shell32.lib','user32.lib')
    Invoke-Tool $Iscc @('/Q',"/O$work","/DStage=$stage","/DVersion=$version","/DBuildNumber=$number",
                        "/DRevision=$revision","/DFileVersion=$fileVersion","/DProductVersion=$productVersion",
                        "/DRequiredBytes=$bytes","/DMaxRelative=$longest","$PSScriptRoot\claw.iss")
    $installer = Get-Item -LiteralPath "$work\Claw-Setup-$version-$number-$revision-x64.exe"
    # Peter: Inno Setup pads the version strings in its executable with spaces.
    $info = $installer.VersionInfo
    $numericProduct = "$($info.ProductMajorPart).$($info.ProductMinorPart).$($info.ProductBuildPart).$($info.ProductPrivatePart)"
    if ($info.ProductVersion.TrimEnd(' ') -cne $version -or $info.FileVersion.TrimEnd(' ') -ne $fileVersion -or
        $numericProduct -ne $productVersion) {
        throw 'Installer resources do not match the editor.'
    }
    Copy-Item -LiteralPath $qtSource -Destination $work
    & "$PSScriptRoot\portable.ps1" -Stage $stage -Destination "$work\Claw-Portable-$version-$number-$revision-x64.zip"
    $files = @($installer, (Get-Item "$work\Claw-Portable-$version-$number-$revision-x64.zip"), (Get-Item "$work\$(Split-Path $qtSource -Leaf)"))
    $files | ForEach-Object { "$((Get-FileHash -LiteralPath $_.FullName).Hash)  $($_.Name)" } |
        Set-Content -LiteralPath "$work\SHA256SUMS" -Encoding ASCII
    $installer
}
finally {
    $env:PATH = $oldPath
    $env:QT_HOST_PATH = $oldHostPath
    $env:QT_PLUGIN_PATH = $oldPlugins
    Pop-Location
}
