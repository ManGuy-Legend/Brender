# Builds Brender and packs it into dist\Brender-Setup.exe and dist\Brender-portable.zip, which hold the same files.
# Needs Inno Setup 6 (winget install JRSoftware.InnoSetup).
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
$log = & "$root\build.cmd" 2>&1
if ($LASTEXITCODE) { $log | Select-Object -Last 20; throw 'The build failed.' }
$iscc = Get-Item "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe", "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe", "$env:ProgramFiles\Inno Setup 6\ISCC.exe" -ErrorAction Ignore | Select-Object -First 1
if (!$iscc) { throw 'Inno Setup 6 was not found.' }
$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -property installationPath
$crt = Get-Item "$vs\VC\Redist\MSVC\*\x64\Microsoft.VC*.CRT" | Sort-Object FullName | Select-Object -Last 1
if (!$crt) { throw 'The Visual C++ runtime was not found.' }
if (!(Test-Path "$root\build\evaluation\brender-eval.exe")) { throw 'The scene evaluation is missing, see eval\deploy.py.' }
$blender = (Select-String -Path "$root\build\CMakeCache.txt" -Pattern '^BLENDER_SRC:PATH=(.+)$').Matches[0].Groups[1].Value.Replace('/', '\')

# Everything that belongs to the program, collected in one folder.
$app = "$root\build\package\Brender"
if (Test-Path "$root\build\package") { Remove-Item "$root\build\package" -Recurse -Force }
New-Item -ItemType Directory "$app\licenses", "$app\shaders" | Out-Null
Copy-Item "$root\build\Brender.exe", "$root\build\brender-cli.exe" $app
# The part of Open Image Denoise for Intel graphics cards needs a runtime that is not here, the processor is used instead.
Copy-Item "$root\build\*.dll" $app -Exclude 'OpenImageDenoise_device_sycl.dll'
Copy-Item "$($crt.FullName)\msvcp140*.dll", "$($crt.FullName)\vcruntime140.dll", "$($crt.FullName)\vcruntime140_1.dll" $app
# Blender's own scene evaluation, a program of its own with its libraries and data.
Copy-Item "$root\build\evaluation" $app -Recurse
Copy-Item "$($crt.FullName)\*.dll" "$app\evaluation"
Copy-Item "$root\shaders\*.slang" "$app\shaders"
Copy-Item "$root\build\colormanagement" $app -Recurse
Copy-Item "$root\docs\details.md" "$app\README.md"
# The evaluation is Blender code, so the program as a whole falls under the GPL, version 3.
Copy-Item "$root\LICENSE" "$app\LICENSE.txt"
Copy-Item "$root\extern\bui\LICENSE" "$app\licenses\BUI (GPL-3.0).txt"
Copy-Item "$root\extern\bui\THIRD_PARTY_NOTICES.md" "$app\licenses\BUI third party notices.md"
Copy-Item "$blender\release\license\license.md" "$app\licenses\Blender libraries.md"
Copy-Item "$blender\release\license\spdx" "$app\licenses" -Recurse
Copy-Item "$PSScriptRoot\licenses\*.txt" "$app\licenses"
Get-ChildItem $app -Recurse -Directory -Filter __pycache__ | Remove-Item -Recurse -Force

New-Item -ItemType Directory "$root\dist" -Force | Out-Null
$zip = "$root\dist\Brender-portable.zip"
if (Test-Path $zip) { Remove-Item $zip }
$pack = Start-ThreadJob { [IO.Compression.ZipFile]::CreateFromDirectory($using:app, $using:zip, [IO.Compression.CompressionLevel]::Optimal, $true) }
& $iscc.FullName /Qp "/DAppDir=$app" "$PSScriptRoot\brender.iss"
if ($LASTEXITCODE) { throw 'Inno Setup failed.' }
$pack | Receive-Job -Wait -AutoRemoveJob
Get-Item "$root\dist\Brender-Setup.exe", $zip | ForEach-Object { '{0}  {1:n1} MB  SHA-256 {2}' -f $_.Name, ($_.Length / 1MB), (Get-FileHash $_).Hash.ToLower() }
