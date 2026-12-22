# Installs the 3D model preview handler and thumbnail provider. Files go in the current user's
# profile; the COM registration is machine-wide (one UAC prompt). Run build.cmd first.
#
#   .\install.ps1                         install or update (one administrator prompt)
#   .\install.ps1 -ClearThumbnailCache    also restart Explorer and wipe cached thumbnails,
#                                         so files already seen get fresh thumbnails
param([switch] $ClearThumbnailCache)
$ErrorActionPreference = 'Stop'

$build = Join-Path $PSScriptRoot 'build'
# Visual Studio builds put their output one folder further down.
if (Test-Path "$build\Release\ModelPreview.dll") { $build = "$build\Release" }
if (-not (Test-Path "$build\ModelPreview.dll")) { throw "Build first: build.cmd (see README)" }

$root = Join-Path $env:LOCALAPPDATA 'Programs\ModelPreview'
$dest = Join-Path $root (Get-Date -Format 'yyyyMMdd-HHmmss')
New-Item -ItemType Directory -Force $dest | Out-Null

Copy-Item "$build\ModelPreview.dll" $dest
if (Test-Path "$build\StepMesher.exe") {
    Copy-Item "$build\StepMesher.exe" $dest
    Get-ChildItem $build -Filter *.dll | Where-Object Name -ne 'ModelPreview.dll' | Copy-Item -Destination $dest
} else {
    Write-Warning 'StepMesher.exe not built: STEP files will show a message instead of a model.'
}

# Unregister the previous version, register the new one, in one elevated step. Explorer only
# follows machine-wide file type mappings, and its preview and thumbnail hosts only load
# machine-wide COM classes, so a per-user registration does nothing in Explorer.
$previous = Get-ChildItem $root -Directory | Where-Object FullName -ne $dest
$steps = @()
foreach ($p in $previous) {
    if (Test-Path "$($p.FullName)\ModelPreview.dll") { $steps += "regsvr32 /s /u `"$($p.FullName)\ModelPreview.dll`"" }
}
$steps += "regsvr32 /s `"$dest\ModelPreview.dll`""
$cmd = '/c ' + ($steps -join ' & ')
Write-Host 'Windows will ask for administrator approval to register the handlers.'
$proc = Start-Process cmd.exe -ArgumentList $cmd -Verb RunAs -Wait -PassThru -WindowStyle Hidden
if ($proc.ExitCode -ne 0) { throw "regsvr32 failed with exit code $($proc.ExitCode)" }

# Preview and thumbnail hosts keep the old version loaded. Windows starts new ones when needed.
Get-Process prevhost, dllhost -ErrorAction SilentlyContinue |
    Where-Object { try { $_.Modules.ModuleName -contains 'ModelPreview.dll' } catch { $false } } |
    Stop-Process -Force -ErrorAction SilentlyContinue
# Old versions may still be loaded by Explorer; delete whatever is free now.
foreach ($p in $previous) { Remove-Item $p.FullName -Recurse -Force -ErrorAction SilentlyContinue }

if ($ClearThumbnailCache) {
    Stop-Process -Name explorer -Force
    Start-Sleep -Seconds 2
    Get-ChildItem "$env:LOCALAPPDATA\Microsoft\Windows\Explorer" -Filter 'thumbcache_*.db' |
        Remove-Item -Force -ErrorAction SilentlyContinue
    Start-Process explorer.exe
}

Write-Host "Installed to $dest"
Write-Host 'In Explorer, turn on the preview pane with Alt+P and select an .stl, .3mf or .step file.'
