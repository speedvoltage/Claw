[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Stage,
    [Parameter(Mandatory)][string]$Destination
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
Add-Type -AssemblyName System.IO.Compression.FileSystem
Add-Type -AssemblyName System.IO.Compression

$manifest = Join-Path $Stage 'files.txt'
$payload = Join-Path $Stage 'release'
$entries = @{}
foreach ($line in Get-Content -LiteralPath $manifest -Encoding ASCII) {
    if ($line -notmatch '^([0-9A-F]{64})  ([^:/]+)$') { throw 'Invalid Claw file manifest.' }
    $expected = $Matches[1]
    $name = $Matches[2]
    if ($name -match '(^|\\)(\.{0,2})(\\|$)|^(data\\|claw\.(install|portable)$)|\.pdb$' -or $entries.ContainsKey($name)) {
        throw "Unexpected portable path: $name"
    }
    $path = Join-Path $payload $name
    if ((Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash -ne $expected) {
        throw "Portable payload differs from the installer: $name"
    }
    $entries.Add($name, $path)
}
foreach ($name in 'Claw.exe','ClawReporter.exe','BUILD.txt','qt.conf','platforms\qwindows.dll','NOTICE.txt','LICENSE') {
    if (!$entries.ContainsKey($name)) { throw "Missing portable file: $name" }
}

# Peter: Use Setup's ownership list so an extracted copy can also be updated through Setup.
$entries.Add('claw.portable', $manifest)
$temp = "$Destination.$([guid]::NewGuid().ToString('N')).tmp"
try {
    $archive = [IO.Compression.ZipFile]::Open($temp, [IO.Compression.ZipArchiveMode]::Create)
    try {
        foreach ($name in ($entries.Keys | Sort-Object)) {
            $entry = 'Claw/' + $name.Replace('\','/')
            $null = [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, $entries[$name], $entry)
        }
        $request = $archive.CreateEntry('Claw/data/claw-first-run.txt').Open()
        try {
            $bytes = [Text.Encoding]::ASCII.GetBytes("claw-portable" + [Environment]::NewLine + "keep" + [Environment]::NewLine + "pending" + [Environment]::NewLine)
            $request.Write($bytes, 0, $bytes.Length)
        } finally {
            $request.Dispose()
        }
    } finally {
        $archive.Dispose()
    }
    [IO.File]::Move($temp, $Destination)
} finally {
    if (Test-Path -LiteralPath $temp) { Remove-Item -LiteralPath $temp }
}
Get-FileHash -LiteralPath $Destination -Algorithm SHA256
