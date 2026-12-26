[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$SourceZip,
    [Parameter(Mandatory)][string]$OutputDirectory,
    [int]$Jobs = 10
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$archive = (Resolve-Path -LiteralPath $SourceZip).Path
$work = [IO.Path]::GetFullPath($OutputDirectory)
$prefix = "$work\install"
$source = "$work\qtbase-everywhere-src-6.10.2"
if ((Get-FileHash -LiteralPath $archive).Hash -ne '690e08ce807041150d388b5351de2e591febf0a0bc973b56e1197e2df9a2d96f') {
    throw 'Expected https://download.qt.io/archive/qt/6.10/6.10.2/submodules/qtbase-everywhere-src-6.10.2.zip'
}
if ($env:VSCMD_ARG_HOST_ARCH -ne 'x64' -or $env:VSCMD_ARG_TGT_ARCH -ne 'x64') {
    throw 'Use an x64 Visual Studio developer prompt.'
}
if ((Test-Path -LiteralPath $work) -and (Get-ChildItem -LiteralPath $work -Force)) {
    throw 'Choose an empty Qt build folder.'
}

Add-Type -AssemblyName System.IO.Compression.FileSystem
[IO.Compression.ZipFile]::ExtractToDirectory($archive, $work)
$file = "$source\src\gui\rhi\qrhivulkan.cpp"
$code = [IO.File]::ReadAllText($file)
# Peter: I change both the Vulkan image and the layout tracked for its first barrier.
# https://docs.vulkan.org/refpages/latest/refpages/source/VkImageCreateInfo.html#VUID-VkImageCreateInfo-initialLayout-12478
$notice = '// Modified for Claw, 2026-12-26. Start optimally tiled images and their tracked layouts as undefined (VUID-VkImageCreateInfo-initialLayout-12478).'
$code = $code.Replace('VK_IMAGE_LAYOUT_PREINITIALIZED','VK_IMAGE_LAYOUT_UNDEFINED')
$code = $code.Replace('new textures have this set to PREINITIALIZED','new textures have this set to UNDEFINED')
[IO.File]::WriteAllText($file, $notice + [Environment]::NewLine + $code)
if ((Get-FileHash $file).Hash -ne '760720019d13620fc7bc4217e8a98bddb84707074194a7b96eff8ec9f70db26c') {
    throw 'Unexpected Qt Vulkan source after applying the layout correction.'
}

$oldPrefix = $env:CMAKE_PREFIX_PATH
$oldHost = $env:QT_HOST_PATH
$oldPlugins = $env:QT_PLUGIN_PATH
try {
    $env:CMAKE_PREFIX_PATH = $null
    $env:QT_HOST_PATH = $null
    $env:QT_PLUGIN_PATH = $null
    & cmake.exe -S $source -B "$work\build" -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_INSTALL_PREFIX=$prefix" `
        -DBUILD_SHARED_LIBS=ON -DQT_BUILD_EXAMPLES=OFF -DQT_BUILD_TESTS=OFF -DQT_GENERATE_SBOM=ON `
        -DQT_FEATURE_vulkan=ON -DQT_FEATURE_openssl=OFF -DQT_FEATURE_schannel=ON -DQT_BUILD_DOCS=OFF `
        -DQT_FEATURE_icu=OFF -DQT_FEATURE_printsupport=OFF -DQT_FEATURE_sql=OFF
    if ($LASTEXITCODE) { throw 'Qt configuration failed.' }
    & cmake.exe --build "$work\build" --parallel $Jobs
    if ($LASTEXITCODE) { throw 'Qt build failed.' }
    & cmake.exe --install "$work\build"
    if ($LASTEXITCODE) { throw 'Qt installation failed.' }
}
finally {
    $env:CMAKE_PREFIX_PATH = $oldPrefix
    $env:QT_HOST_PATH = $oldHost
    $env:QT_PLUGIN_PATH = $oldPlugins
}

$kit = "$work\source"
$null = New-Item -ItemType Directory -Path $kit
Copy-Item -LiteralPath $archive -Destination "$kit\qtbase-everywhere-src-6.10.2.zip"
Copy-Item -LiteralPath $PSCommandPath -Destination "$kit\build_qt.ps1"
Copy-Item -LiteralPath "$source\LICENSES\LGPL-3.0-only.txt","$source\LICENSES\GPL-3.0-only.txt" -Destination $kit
[IO.Compression.ZipFile]::CreateFromDirectory($kit, "$prefix\Claw-Qt-6.10.2-source.zip", [IO.Compression.CompressionLevel]::NoCompression, $false)
(Get-FileHash -LiteralPath "$prefix\bin\Qt6Gui.dll","$prefix\Claw-Qt-6.10.2-source.zip").Hash | Set-Content "$prefix\claw-qt.txt" -Encoding ASCII
Write-Host "Qt runtime and corresponding source prepared at $prefix"
