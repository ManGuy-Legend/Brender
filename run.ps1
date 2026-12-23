# Builds, then runs a tool from the build directory: run.ps1 <exe> <arguments>
$PSStyle.OutputRendering = 'PlainText'
$o = & "$PSScriptRoot\build.cmd" 2>&1 | ForEach-Object { "$_" } | Where-Object { $_ -match "error|BUILD_OK|unresolved|FAILED|src\\.*warning C" -and $_ -notmatch "farmhash" } | Select-Object -First 25
$o
$exe, $rest = $args
if ($exe -and ("$o" -match "BUILD_OK")) { & "$PSScriptRoot\build\$exe.exe" @rest }
