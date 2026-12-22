# Downloads OpenCascade 7.8.1 (headers, import libraries and DLLs) into third_party\occt, from the
# netgen-occt wheels on PyPI. Needed only to build StepMesher.exe (STEP support).
#   powershell -ExecutionPolicy Bypass -File tools\get-occt.ps1
param([string] $Dest = (Join-Path $PSScriptRoot '..\third_party\occt'))
$ErrorActionPreference = 'Stop'

$Dest = [IO.Path]::GetFullPath($Dest)
if (Test-Path (Join-Path $Dest 'lib\TKernel.lib')) { Write-Host "OpenCascade already in $Dest"; return }

$tmp = Join-Path ([IO.Path]::GetTempPath()) ("occt-" + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Force $tmp | Out-Null
try {
    # Pinned by hash: pip refuses anything but these exact files.
    $req = Join-Path $tmp 'requirements.txt'
    Set-Content $req -Encoding ascii -Value @(
        'netgen-occt==7.8.1 --hash=sha256:f701705183832cf2497c6c9339886d95dede7be63187f06be89fa146f6463d09'
        'netgen-occt-devel==7.8.1 --hash=sha256:fd27167a8e5e0f79c879e567624d594722e632e092873d8e16c4fa40cd68153c')
    python -m pip download --require-hashes -r $req --no-deps --only-binary ':all:' `
        --platform win_amd64 --python-version 3.12 -d $tmp --quiet --disable-pip-version-check
    if ($LASTEXITCODE -ne 0) { throw 'pip download failed' }
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    foreach ($whl in Get-ChildItem $tmp -Filter *.whl) {
        $out = Join-Path $tmp $whl.BaseName
        [IO.Compression.ZipFile]::ExtractToDirectory($whl.FullName, $out)
        $data = Get-ChildItem $out -Directory -Filter '*.data' | ForEach-Object { Join-Path $_.FullName 'data' }
        foreach ($sub in 'include', 'lib', 'bin') {
            $src = Join-Path $data $sub
            if (Test-Path $src) {
                New-Item -ItemType Directory -Force (Join-Path $Dest $sub) | Out-Null
                Copy-Item (Join-Path $src '*') (Join-Path $Dest $sub) -Recurse -Force
            }
        }
        $lic = Get-ChildItem $out -Recurse -Filter 'LICENSE*.txt' | Select-Object -First 1
        if ($lic) { Copy-Item $lic.FullName (Join-Path $Dest 'LICENSE_OCCT.txt') -Force }
    }
    Write-Host "OpenCascade 7.8.1 in $Dest"
} finally {
    Remove-Item $tmp -Recurse -Force -ErrorAction SilentlyContinue
}
