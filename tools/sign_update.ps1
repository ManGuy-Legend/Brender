# Writes update.txt, which tells installed copies of Brender about a new version. See src/ui/Updater.h.
param([Parameter(Mandatory)][string]$Setup, [Parameter(Mandatory)][string]$Version, [Parameter(Mandatory)][string]$Url, [string[]]$Notes = @(),
      [string]$Key = "$env:USERPROFILE\.brender\update-key.pem", [string]$Out = "$(Split-Path $Setup)\update.txt")
$ErrorActionPreference = 'Stop'
if (!(Test-Path $Key)) { throw "The signing key is missing: $Key. Without it, no installed copy accepts the update." }
$file = Get-Item $Setup
$lines = @("version=$Version", "size=$($file.Length)", "sha256=$((Get-FileHash $file).Hash.ToLower())", "url=$Url") + ($Notes | ForEach-Object { 'note=' + ($_ -replace '[\r\n]', ' ') })
$body = [Text.UTF8Encoding]::new($false).GetBytes(($lines -join "`n") + "`n")
$ecdsa = [Security.Cryptography.ECDsa]::Create()
$ecdsa.ImportFromPem([IO.File]::ReadAllText($Key))
$signature = [Convert]::ToHexString($ecdsa.SignData($body, [Security.Cryptography.HashAlgorithmName]::SHA256)).ToLower()
[IO.File]::WriteAllBytes($Out, [Text.Encoding]::ASCII.GetBytes("signature=$signature`n") + $body)
