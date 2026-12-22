# Removes the 3D model preview handler and thumbnail provider (one administrator prompt).
$ErrorActionPreference = 'Stop'
$root = Join-Path $env:LOCALAPPDATA 'Programs\ModelPreview'
if (Test-Path $root) {
    $steps = foreach ($d in Get-ChildItem $root -Directory) {
        $dll = Join-Path $d.FullName 'ModelPreview.dll'
        if (Test-Path $dll) { "regsvr32 /s /u `"$dll`"" }
    }
    if ($steps) { Start-Process cmd.exe -ArgumentList ('/c ' + ($steps -join ' & ')) -Verb RunAs -Wait -WindowStyle Hidden }
# Preview and thumbnail hosts keep the old version loaded. Windows starts new ones when needed.
Get-Process prevhost, dllhost -ErrorAction SilentlyContinue |
    Where-Object { try { $_.Modules.ModuleName -contains 'ModelPreview.dll' } catch { $false } } |
    Stop-Process -Force -ErrorAction SilentlyContinue
    Remove-Item $root -Recurse -Force -ErrorAction SilentlyContinue
    if (Test-Path $root) { Write-Warning "Some files are in use by Explorer; sign out and delete $root to finish." }
}
$cache = Join-Path ([Environment]::GetFolderPath('LocalApplicationData') + 'Low') 'ModelPreview'
Remove-Item $cache -Recurse -Force -ErrorAction SilentlyContinue
Write-Host 'Uninstalled.'
