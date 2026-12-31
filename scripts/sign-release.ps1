# Signs the SHA256SUMS.txt of a release. Run it on your own PC with the key from new-release-key.ps1.
#   powershell -ExecutionPolicy Bypass -File scripts\sign-release.ps1 -Version 1.2.2 -SumsFile SHA256SUMS.txt -KeyFile "D:\Keys\cppdesk-release.pfx"
# It writes SHA256SUMS.txt.sig beside the list. Upload that file to the same release, and never change the list afterwards.
# While the key is being changed, -SecondKeyFile adds the signature of the other key (see SECURITY.md).
param(
    [Parameter(Mandatory = $true)][string]$Version,
    [Parameter(Mandatory = $true)][string]$SumsFile,
    [Parameter(Mandatory = $true)][string]$KeyFile,
    [string]$SecondKeyFile,
    [System.Security.SecureString]$Password,
    [System.Security.SecureString]$SecondPassword
)

$ErrorActionPreference = "Stop"

# The signature of $bytes with the key in $file, and the public half of that key.
function New-Signature([string]$file, [System.Security.SecureString]$filePassword, [byte[]]$bytes) {
    if (-not $filePassword) { $filePassword = Read-Host "Password of $file" -AsSecureString }
    # EphemeralKeySet: the key stays in memory and is not copied into the Windows key store.
    $cert = New-Object System.Security.Cryptography.X509Certificates.X509Certificate2(
        $file, $filePassword, [System.Security.Cryptography.X509Certificates.X509KeyStorageFlags]::EphemeralKeySet)
    $key = $null
    try {
        $key = [System.Security.Cryptography.X509Certificates.ECDsaCertificateExtensions]::GetECDsaPrivateKey($cert)
        if (-not $key -or $key.KeySize -ne 256) { throw "$file holds no P-256 key. Nothing was signed." }
        $q = $key.ExportParameters($false).Q
        return @{
            Bytes  = $key.SignData($bytes, [System.Security.Cryptography.HashAlgorithmName]::SHA256)
            Public = -join (($q.X + $q.Y) | ForEach-Object { $_.ToString("x2") })
        }
    } finally {
        if ($key) { $key.Dispose() }
        $cert.Dispose()
    }
}

$SumsFile = (Resolve-Path -LiteralPath $SumsFile).ProviderPath
$KeyFile = (Resolve-Path -LiteralPath $KeyFile).ProviderPath
if ($SecondKeyFile) { $SecondKeyFile = (Resolve-Path -LiteralPath $SecondKeyFile).ProviderPath }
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

$header = [System.IO.File]::ReadAllText((Join-Path (Split-Path -Parent $PSScriptRoot) "src\net\updater.hpp"))
$first = New-Signature $KeyFile $Password $bytes
if (-not $header.Contains('"' + $first.Public + '"')) {
    throw "The key in $KeyFile is not one of kReleaseKeys in src/net/updater.hpp, so no copy of CppDesk would accept it. Nothing was signed."
}
$signature = $first.Bytes
if ($SecondKeyFile) {
    $second = New-Signature $SecondKeyFile $SecondPassword $bytes
    if ($second.Public -eq $first.Public) { throw "Both files hold the same key. Nothing was signed." }
    if (-not $header.Contains('"' + $second.Public + '"')) {
        Write-Host "The second key is not in src/net/updater.hpp. That is right only if it is the old key, which older copies still know."
    }
    $signature += $second.Bytes
}
[System.IO.File]::WriteAllBytes("$SumsFile.sig", $signature)

Write-Host "Signed version $Version with the key whose public half is:"
Write-Output $first.Public
if ($SecondKeyFile) {
    Write-Host "and with the second key:"
    Write-Output $second.Public
}
Write-Host "Upload this file to the release: $SumsFile.sig"
