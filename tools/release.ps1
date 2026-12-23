# Publishes the version in src/version.h: builds, signs, uploads to a draft, compares, and only then makes it visible.
#   pwsh tools/release.ps1 -NotesFile notes.md -Short 'One line', 'for the update button'
# -NotesFile is the text of the release page. {setup} and {portable} in it are replaced by the checksums.
param([Parameter(Mandatory)][string]$NotesFile, [Parameter(Mandatory)][string[]]$Short, [switch]$Packed, [switch]$DraftOnly)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
$root = Split-Path $PSScriptRoot
Set-Location $root
$version = (Select-String src\version.h -Pattern 'BRENDER_VERSION_TEXT "(.+)"').Matches[0].Groups[1].Value
$tag = "v$version"
if (git status --porcelain) { throw 'Commit the changes first, a release is made from what is in the repository.' }
git fetch -q --tags
if ((git rev-parse HEAD) -ne (git rev-parse origin/main)) { throw 'Push to main first.' }
if (git tag -l $tag) { throw "$tag exists already, raise the version in src/version.h." }

if (!$Packed) { & "$PSScriptRoot\package.ps1" }
$setup = "$root\dist\Brender-Setup.exe"; $zip = "$root\dist\Brender-portable.zip"
$built = (Get-Item "$root\build\package\Brender\Brender.exe").VersionInfo.ProductVersion
if ($built -ne $version) { throw "The packed program is version $built, not $version." }
$repo = gh repo view --json nameWithOwner --jq .nameWithOwner
& "$PSScriptRoot\sign_update.ps1" -Setup $setup -Version $version -Url "https://github.com/$repo/releases/download/$tag/Brender-Setup.exe" -Notes $Short

$notes = New-TemporaryFile
(Get-Content $NotesFile -Raw).Replace('{setup}', (Get-FileHash $setup).Hash.ToLower()).Replace('{portable}', (Get-FileHash $zip).Hash.ToLower()) | Set-Content $notes
$files = $setup, $zip, "$root\dist\update.txt"
gh release create $tag --draft --title "Brender $version" --notes-file $notes --target (git rev-parse HEAD) $files | Out-Null
$online = gh release view $tag --json assets | ConvertFrom-Json
foreach ($f in $files) {
  $there = ($online.assets | Where-Object name -eq (Split-Path $f -Leaf)).digest
  if ($there -ne "sha256:$((Get-FileHash $f).Hash.ToLower())") { throw "$f was not uploaded correctly, the draft is not published." }
}
if ($DraftOnly) { "Draft of $tag is ready."; return }
gh release edit $tag --draft=false --latest | Out-Null
"Published https://github.com/$repo/releases/tag/$tag"
