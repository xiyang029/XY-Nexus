[CmdletBinding()]
param([switch]$Rebuild)

$ErrorActionPreference = 'Stop'
$previewExe = Join-Path $PSScriptRoot 'build\ui-preview\nexus-ui-preview.exe'

$preview = Get-Item -LiteralPath $previewExe -ErrorAction SilentlyContinue
if ($preview -and -not $Rebuild) {
    $inputs = 'src\ui', 'tools\ui_preview', 'src\sources\work_size.cpp', 'src\color\encoding.cpp' |
        ForEach-Object { Join-Path $PSScriptRoot $_ }
    $Rebuild = [bool](Get-ChildItem -LiteralPath $inputs -File -Recurse |
        Where-Object { $_.LastWriteTimeUtc -gt $preview.LastWriteTimeUtc } | Select-Object -First 1)
}
if ($Rebuild -or -not $preview) {
    $running = Get-Process -Name 'nexus-ui-preview' -ErrorAction SilentlyContinue |
        Where-Object { $_.Path -eq $previewExe }
    if ($running) {
        throw 'Close the XY Nexus UI Preview window before rebuilding.'
    }

    # The preview build launches the window on success.
    & (Join-Path $PSScriptRoot 'build.cmd') preview
    if ($LASTEXITCODE -ne 0) {
        throw "Preview build failed with exit code $LASTEXITCODE."
    }
    return
}

Start-Process -FilePath $previewExe -WorkingDirectory (Split-Path -Parent $previewExe)
