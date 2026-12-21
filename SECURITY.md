# Security Policy

## Supported Versions

We provide security updates and patches for the following versions:

| Version | Supported          |
| ------- | ------------------ |
| 1.0.x   | Yes                |

We strongly recommend always running the latest stable release to receive security enhancements, crypto hardening, and critical protocol updates.

Release binaries are built exclusively in GitHub Actions CI (`.github/workflows/release.yml`) from tagged commits on `oocsng/cppdesk`, published with SLSA build provenance attestations (`actions/attest-build-provenance`) and `SHA256SUMS.txt`, and auto-updated over HTTPS with SHA-256 verification. Windows binaries are currently unsigned pending SignPath Foundation onboarding (see [docs/code-signing-policy.md](docs/code-signing-policy.md)); Linux binaries are not code-signed.

## Reporting a Vulnerability

If you discover a security vulnerability in CppDesk, please report it privately. Do not open public GitHub issues or post publicly on social channels.

### Preferred Channel

Use GitHub Private Vulnerability Reporting:
1. Navigate to the **Security** tab of the CppDesk repository on GitHub.
2. Select **Advisories** and click **Report a vulnerability**.
3. Provide details on the vulnerability, affected components, reproduction steps, and potential impact.

If you cannot use GitHub Security Advisories, open a public issue asking for a private contact and put no details in it. Do not describe the vulnerability publicly.

Include in your report:
- Type of vulnerability (e.g., buffer overflow, crypto bypass, authentication flaw)
- Affected platforms and versions
- Step-by-step reproduction instructions or a minimal proof of concept
- Potential impact on client or host machines

## Response Timeline

- **Initial acknowledgment**: Within 48 hours of receipt.
- **Triage and assessment**: Within 5 business days.
- **Remediation and disclosure**: We coordinate patches and public advisories within 14 to 30 days depending on severity and coordination requirements.

We appreciate responsible disclosure and will credit researchers in release notes with your consent.

## Verifying Releases

### Build Provenance Attestations (SLSA)

Verify that a downloaded release artifact was built by GitHub Actions from `oocsng/cppdesk` using the [GitHub CLI](https://cli.github.com/):

```bash
gh attestation verify CppDesk.exe --repo oocsng/cppdesk
gh attestation verify CppDesk-x86_64.AppImage --repo oocsng/cppdesk
gh attestation verify cppdesk_<version>_amd64.deb --repo oocsng/cppdesk
```

### SHA-256 Checksums

Compare downloaded artifacts against the release's `SHA256SUMS.txt`:

```bash
# Linux / macOS / Git Bash
sha256sum -c SHA256SUMS.txt
```

```powershell
# Windows PowerShell
Get-FileHash CppDesk.exe -Algorithm SHA256
```

### How In-App Auto-Updates Are Verified

On Windows, `src/net/updater.cpp` queries `api.github.com` over HTTPS (`WINHTTP_FLAG_SECURE`), extracts the `CppDesk.exe` asset from GitHub Releases metadata, and requires a valid `sha256:` `digest` before starting any download. It rejects non-HTTPS URLs, refuses HTTPS-to-HTTP redirects (`WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP`), caps the API JSON response at 2 MB and the binary at 256 MB, and downloads into an owner-only staging directory (`%LOCALAPPDATA%\CppDesk\updates`, falling back to `%TEMP%\CppDesk_updates`, with SDDL `D:P(A;OICI;FA;;;OW)`). While holding an exclusive file handle so no other process can swap the file mid-check, it verifies the SHA-256 digest and PE headers (`IMAGE_DOS_SIGNATURE` and `IMAGE_NT_SIGNATURE`), deleting the staged file if any check fails.

### Automated Security Scans

The repository runs continuous static analysis and supply-chain checks in CI:
- **CodeQL** (GitHub default setup): scans C/C++, C#, Python, JavaScript/TypeScript, and GitHub Actions workflows on push, pull requests, and weekly schedule.
- **OpenSSF Scorecard** (`.github/workflows/scorecard.yml`): evaluates repository security practices and publishes SARIF results.

## Outbound Network Surface

CppDesk only initiates outbound connections to these **3** destinations:

1. **Direct LAN peer or user-configured self-hosted relay** (`relay-dotnet/Program.cs`). Defaults to `127.0.0.1:50999`.
2. **Optional STUN server** (`stun.l.google.com:19302` by default). Configurable or clearable in **Settings > Network & Relay** (choosing the **LAN** preset clears it).
3. **GitHub Releases API** (`api.github.com` / `github.com/oocsng/cppdesk/releases`) for update checks and downloads in `src/net/updater.cpp`.

What CppDesk does **not** do:
- No telemetry or analytics.
- No hardcoded public relay server.
- No bundled closed-source binaries.
- No background service unless the user explicitly installs it.

## Security Audit Map

Use this table to focus a manual or automated security review on every sensitive capability:

| Capability | Source Files |
| --- | --- |
| Crypto, identity, key pinning, TOTP 2FA | `src/core/crypto_identity.cpp`, `src/core/totp_manager.cpp`, `src/core/protocol.hpp`, `src/net/network_host_session.cpp`, `src/net/network_viewer_session.cpp` |
| Encrypted framing & brute-force rate limiting | `src/net/network_engine.cpp`, `src/net/connection_limiter.hpp` |
| Remote shell, process launch/kill, TCP port forwarding, remote file ops | `src/net/network_terminal_tunnel.cpp` |
| Relay & STUN diagnostics | `src/net/network_relay.cpp`, `relay-dotnet/Program.cs` |
| Input injection | `src/control/input_injector.cpp`, `src/control/mac_input_logic.cpp` |
| Screen capture & privacy curtain/cloak | `src/capture/screen_capture.cpp`, `src/capture/wayland_portal.cpp`, `src/capture/wayland_pipewire.cpp`, `src/capture/mac_screen_capture.mm`, `src/capture/privacy_cloak_manager.cpp`, `src/capture/screen_blank_manager.cpp` |
| File transfer, directory sync & clipboard | `src/control/file_sync_manager.cpp`, `src/control/remote_file_browser.cpp`, `src/control/clipboard_file_manager.cpp`, `src/control/shell_clipboard.cpp`, `src/control/x11_clipboard.cpp`, `src/control/mac_clipboard.mm` |
| Audio & voice intercom | `src/net/network_media_privacy.cpp`, `src/media/voice_intercom.cpp`, `src/media/system_audio.cpp`, `src/media/pulse_stream.cpp` |
| Windows service persistence | `src/control/windows_service_manager.cpp` |
| Auto-updater | `src/net/updater.cpp` |

## Quick Self-Audit & Build from Source

To spot-check outbound endpoints and inspect the security-critical files above:

```bash
# Search all outbound URLs, STUN defaults, and GitHub endpoints
rg -n "https?://|stun\.|api\.github\.com|oocsng" src relay-dotnet

# Check updater hardening
rg -n "REDIRECT_POLICY|sha256|validatePe|SDDL_REVISION_1" src/net/updater.cpp
```

Build and test directly from source:

```powershell
# Windows (builds CppDesk.exe, runs CppDeskTests.exe, and builds/tests relay-dotnet)
./build.ps1 -Test -BuildRelay
```

```bash
# Linux / macOS
cmake -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build
```
