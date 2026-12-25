# Signs the SHA256SUMS.txt of a release. Run it on your own PC with the key from new-release-key.ps1.
#   powershell -ExecutionPolicy Bypass -File scripts\sign-release.ps1 -Version 1.2.2 -SumsFile SHA256SUMS.txt -KeyFile "D:\Keys\cppdesk-release.pfx"
# It writes SHA256SUMS.txt.sig beside the list. Upload that file to the same release, and never change the list afterwards.
param(
    [Parameter(Mandatory = $true)][string]$Version,
    [Parameter(Mandatory = $true)][string]$SumsFile,
    [Parameter(Mandatory = $true)][string]$KeyFile,
    [System.Security.SecureString]$Password
)

$ErrorActionPreference = "Stop"

$SumsFile = (Resolve-Path -LiteralPath $SumsFile).ProviderPath
$KeyFile = (Resolve-Path -LiteralPath $KeyFile).ProviderPath
$bytes = [System.IO.File]::ReadAllBytes($SumsFile)
$text = [System.Text.Encoding]::ASCII.GetString($bytes)

# The app reads the version from the name of the .deb, so an older list cannot pass as a newer release.
foreach ($name in "CppDesk.exe", "CppDesk-x86_64.AppImage", "cppdesk_$($Version)_amd64.deb") {
    $found = [regex]::Match($text, "(?m)^([0-9a-f]{64})  " + [regex]::Escape($name) + "\n")
    if (-not $found.Success) { throw "$SumsFile does not list $name. Nothing was signed." }
    $file = Join-Path (Split-Path -Parent $SumsFile) $name
    if (-not (Test-Path -LiteralPath $file)) { throw "Download $name into the same folder first, so its checksum can be compared. Nothing was signed." }
    if ((Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash -ne $found.Groups[1].Value) { throw "$name does not match $SumsFile. Nothing was signed." }
}

if (-not $Password) { $Password = Read-Host "Password of the key file" -AsSecureString }

# EphemeralKeySet: the key stays in memory and is not copied into the Windows key store.
$cert = New-Object System.Security.Cryptography.X509Certificates.X509Certificate2(
    $KeyFile, $Password, [System.Security.Cryptography.X509Certificates.X509KeyStorageFlags]::EphemeralKeySet)
$key = $null
try {
    $key = [System.Security.Cryptography.X509Certificates.ECDsaCertificateExtensions]::GetECDsaPrivateKey($cert)
    if (-not $key -or $key.KeySize -ne 256) { throw "$KeyFile holds no P-256 key. Nothing was signed." }
    $signature = $key.SignData($bytes, [System.Security.Cryptography.HashAlgorithmName]::SHA256)
    $q = $key.ExportParameters($false).Q
} finally {
    if ($key) { $key.Dispose() }
    $cert.Dispose()
}
[System.IO.File]::WriteAllBytes("$SumsFile.sig", $signature)

Write-Host "Signed version $Version with the key whose public half is:"
Write-Output (-join (($q.X + $q.Y) | ForEach-Object { $_.ToString("x2") }))
Write-Host "Upload this file to the release: $SumsFile.sig"
