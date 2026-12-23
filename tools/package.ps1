# Builds Brender and packs it into dist\Brender-Setup.exe. Needs Inno Setup 6 (winget install JRSoftware.InnoSetup).
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
$log = & "$root\build.cmd" 2>&1
if ($LASTEXITCODE) { $log | Select-Object -Last 20; throw 'The build failed.' }
$iscc = Get-Item "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe", "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe", "$env:ProgramFiles\Inno Setup 6\ISCC.exe" -ErrorAction Ignore | Select-Object -First 1
if (!$iscc) { throw 'Inno Setup 6 was not found.' }
$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -property installationPath
$crt = Get-Item "$vs\VC\Redist\MSVC\*\x64\Microsoft.VC*.CRT" | Sort-Object FullName | Select-Object -Last 1
if (!$crt) { throw 'The Visual C++ runtime was not found.' }
$blender = (Select-String -Path "$root\build\CMakeCache.txt" -Pattern '^BLENDER_SRC:PATH=(.+)$').Matches[0].Groups[1].Value.Replace('/', '\')
& $iscc.FullName /Qp "/DCrtDir=$($crt.FullName)" "/DBlenderDir=$blender" "$PSScriptRoot\brender.iss"
if ($LASTEXITCODE) { throw 'Inno Setup failed.' }
Get-Item "$root\dist\Brender-Setup.exe" | ForEach-Object { '{0}  {1:n1} MB' -f $_.FullName, ($_.Length / 1MB) }
