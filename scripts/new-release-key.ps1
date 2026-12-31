# Makes the key that signs CppDesk releases. Run it once, on your own PC, never in CI.
#   powershell -ExecutionPolicy Bypass -File scripts\new-release-key.ps1 -KeyFile "D:\Keys\cppdesk-release.pfx"
# The key file is protected by the password you type. Keep a copy of both somewhere safe (not on GitHub): without them
# no installed copy with this key can update itself again.
param(
    [Parameter(Mandatory = $true)][string]$KeyFile,
    [System.Security.SecureString]$Password
)

$ErrorActionPreference = "Stop"

$KeyFile = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($KeyFile)
$folder = Split-Path -Parent $KeyFile
if (Test-Path -LiteralPath $KeyFile) { throw "$KeyFile already exists. It is not overwritten." }
if (-not (Test-Path -LiteralPath $folder -PathType Container)) { throw "The folder $folder does not exist." }
for ($d = $folder; $d; $d = Split-Path -Parent $d) {
    if (Test-Path -LiteralPath (Join-Path $d ".git")) { throw "$folder is inside a Git repository. Choose another folder." }
}

if (-not $Password) {
    $Password = Read-Host "Password for the key file (12 characters or more)" -AsSecureString
    $again = Read-Host "The same password again" -AsSecureString
    $a = (New-Object System.Net.NetworkCredential("", $Password)).Password
    $b = (New-Object System.Net.NetworkCredential("", $again)).Password
    if ($a -cne $b) { throw "The passwords are different. Nothing was made." }
}
if ($Password.Length -lt 12) { throw "The password is too short. Nothing was made." }

$sha256 = [System.Security.Cryptography.HashAlgorithmName]::SHA256
$key = [System.Security.Cryptography.ECDsa]::Create([System.Security.Cryptography.ECCurve+NamedCurves]::nistP256)
$cert = $null
$saved = $null
$savedKey = $null
try {
    # A certificate only because Windows can keep a key in a password-protected file that way.
    $request = New-Object System.Security.Cryptography.X509Certificates.CertificateRequest(
        "CN=CppDesk release", $key, $sha256)
    $now = [DateTimeOffset]::UtcNow
    $cert = $request.CreateSelfSigned($now.AddDays(-1), $now.AddYears(30))
    # Not Export-PfxCertificate: it writes a key that is only in memory as a certificate without the key, and says nothing.
    $file = $cert.Export([System.Security.Cryptography.X509Certificates.X509ContentType]::Pfx, $Password)

    # Read back before it is saved: a key file that cannot sign would only be noticed at the next release.
    $saved = New-Object System.Security.Cryptography.X509Certificates.X509Certificate2(
        $file, $Password, [System.Security.Cryptography.X509Certificates.X509KeyStorageFlags]::EphemeralKeySet)
    $savedKey = [System.Security.Cryptography.X509Certificates.ECDsaCertificateExtensions]::GetECDsaPrivateKey($saved)
    $probe = [byte[]](1..32)
    if (-not $savedKey -or -not $key.VerifyData($probe, $savedKey.SignData($probe, $sha256), $sha256)) {
        throw "Windows could not save the key. Nothing was made."
    }
    [System.IO.File]::WriteAllBytes($KeyFile, $file)
    $q = $key.ExportParameters($false).Q
} finally {
    foreach ($used in $savedKey, $saved, $cert, $key) { if ($used) { $used.Dispose() } }
}

$public = -join (($q.X + $q.Y) | ForEach-Object { $_.ToString("x2") })
Write-Host "Key file: $KeyFile"
Write-Host "Public key, for the first empty slot of kReleaseKeys in src/net/updater.hpp:"
Write-Output $public
