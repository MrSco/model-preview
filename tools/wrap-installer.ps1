# Wraps the plain installer (dist\ModelPreviewSetup-<version>-classic.exe, made by Inno Setup) in
# the branded setup window (installer\setup\ModelPreviewSetup.cs) and writes
# dist\ModelPreviewSetup-<version>.exe. Uses the .NET Framework compiler that ships with Windows.
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
$version = (Get-Item "$root\build\ModelPreview.dll").VersionInfo.ProductVersion
$core = "$root\dist\ModelPreviewSetup-$version-classic.exe"
$out = "$root\dist\ModelPreviewSetup-$version.exe"
$csc = "$env:WINDIR\Microsoft.NET\Framework64\v4.0.30319\csc.exe"
if (-not (Test-Path $csc)) { throw "The .NET Framework compiler was not found at $csc" }
if (-not (Test-Path $core)) { throw "Build the plain installer first: $core is missing" }

$info = Join-Path ([IO.Path]::GetTempPath()) "ModelPreviewSetup-version.cs"
"[assembly: System.Reflection.AssemblyVersion(""$version.0"")]`n[assembly: System.Reflection.AssemblyFileVersion(""$version.0"")]" |
    Set-Content $info -Encoding utf8
Remove-Item $out -ErrorAction SilentlyContinue
& $csc /nologo /optimize+ /target:winexe "/out:$out" "/win32icon:$root\installer\brand\ModelPreview.ico" `
    "/resource:$core,setup.core" "/resource:$root\installer\brand\icon-512.png,icon.png" `
    /reference:System.Windows.Forms.dll /reference:System.Drawing.dll `
    "$root\installer\setup\ModelPreviewSetup.cs" $info
if ($LASTEXITCODE) { throw "csc failed" }
Remove-Item $info
"Branded installer: $out"
