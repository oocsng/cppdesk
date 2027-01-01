# Security Policy

## Supported Versions

We provide security updates and patches for the following versions:

| Version | Supported          |
| ------- | ------------------ |
| 1.3.x   | Yes                |
| 1.2.x and older | No, update to 1.3.x |

We strongly recommend always running the latest stable release to receive security enhancements, crypto hardening, and critical protocol updates.

From the first release after v1.0.1, release binaries are built only in GitHub Actions (`.github/workflows/release.yml`) from tagged commits on `oocsng/cppdesk` and published with SLSA build provenance attestations (`actions/attest-build-provenance`) and `SHA256SUMS.txt`. v1.0.1 and earlier have neither, and their `CppDesk.exe` was built by the maintainer and uploaded by hand. In-app updates (Windows and Linux) are downloaded over HTTPS and checked against the SHA-256 digest from GitHub Releases metadata. No binaries are code-signed.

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
- **OpenAI**: A weakness that may affect people who signed in with ChatGPT is also reported to OpenAI promptly, as its "Sign in with ChatGPT Terms" ask.

We appreciate responsible disclosure and will credit researchers in release notes with your consent.

## Verifying Releases

### Build Provenance Attestations (SLSA)

These steps work for releases after v1.0.1. Verify that a downloaded release artifact was built by GitHub Actions from `oocsng/cppdesk` using the [GitHub CLI](https://cli.github.com/):

```bash
gh attestation verify CppDesk.exe --repo oocsng/cppdesk
gh attestation verify CppDesk-x86_64.AppImage --repo oocsng/cppdesk
gh attestation verify cppdesk_<version>_amd64.deb --repo oocsng/cppdesk
```

### SHA-256 Checksums

Compare downloaded artifacts against the release's `SHA256SUMS.txt`:

```bash
# Linux / Git Bash
sha256sum -c --ignore-missing SHA256SUMS.txt
```

```powershell
# Windows PowerShell
Get-FileHash CppDesk.exe -Algorithm SHA256
```

### How In-App Auto-Updates Are Verified

On Windows, `src/net/updater.cpp` queries `api.github.com` over HTTPS (`WINHTTP_FLAG_SECURE`), extracts the `CppDesk.exe` asset from GitHub Releases metadata, and requires a valid `sha256:` `digest` before starting any download. It rejects non-HTTPS URLs, refuses HTTPS-to-HTTP redirects (`WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP`), caps the API JSON response at 2 MB and the binary at 256 MB, and downloads into an owner-only staging directory (`%LOCALAPPDATA%\CppDesk\updates`, falling back to `%TEMP%\CppDesk_updates`, with SDDL `D:P(A;OICI;FA;;;OW)`). While holding an exclusive file handle so no other process can swap the file mid-check, it verifies the SHA-256 digest and PE headers (`IMAGE_DOS_SIGNATURE` and `IMAGE_NT_SIGNATURE`), deleting the staged file if any check fails.

On Linux and macOS, the check runs the system's `curl` program (HTTPS only, including redirects, ignoring `~/.curlrc`, with a 30-second limit and the same 2 MB cap). Without `curl` the check fails and nothing else changes.

On Linux, `src/net/linux_updater.cpp` updates the AppImage and the installed .deb when you press the update button. It downloads the matching release file with `curl` under the same HTTPS rules and a 256 MB cap, and keeps it in memory until its size and SHA-256 digest match the GitHub Releases metadata; a file that fails is never written to disk. The AppImage is replaced in one step, so it is always either the old version or the new one. The .deb is written to a new folder only your account can open and installed with `pkexec apt-get install`, which asks for an administrator password. Until `apt-get` has read the .deb, another program already running under your account could replace it. A program run straight from a build folder, an AppImage in a folder you cannot write to, and a .deb install without `pkexec` get a button that opens the release page instead.

On macOS, CppDesk never downloads or installs an update; the button opens the release page in your browser.

### The Release Signature

The checks above trust what GitHub says. A second one does not: a key that is never on GitHub signs the exact bytes of `SHA256SUMS.txt` (ECDSA P-256 over SHA-256). `SHA256SUMS.txt.sig` holds one signature of 64 raw bytes (`r || s`), or two in a row while the key is being changed. The public half is built into the app (`kReleaseKeys` in `src/net/updater.hpp`). No setting, file or server answer can change it.

- **No key is built in yet.** Until there is one, updates work as described above and this check is skipped.
- With a key built in, CppDesk reads both files from the release before it downloads the update. It goes on only if the release is newer than the running version, a signature fits a built-in key, the list names this version (in the name of the .deb) and the list holds the checksum GitHub gave for the file. If anything is missing or wrong, nothing is installed and the app says "This update could not be verified. Download it from the CppDesk page." If the release was a required one, the app stays usable until the next start. Trouble with the network is reported as that, and you can try again.
- There are two slots for keys. One signature that fits either of them is enough.
- What it does not stop: somebody who controls the GitHub account can offer nothing newer, or offer a signed release that is newer than yours but not the newest. A file you download from the page yourself is not checked by the app. The maintainer signs what GitHub Actions built, so a changed workflow is only caught if the maintainer notices it.

For the maintainer:

1. Run `scripts/new-release-key.ps1` once on your own PC. It writes a password-protected key file and prints the public key, which goes into `kReleaseKeys`. The key file's own encryption is weak (3DES, 2,000 rounds), so use a long random password and keep the file and the password offline, with a copy of both: an installed copy that knows only a lost key can no longer update itself.
2. From the release that carries the key onwards, sign every release. Create the GitHub release as a draft with its tag name before you push the tag, so nobody is offered it unsigned; the release workflow adds the files to that draft.
3. Download the files into one folder and check them with `gh attestation verify` as shown above. Then run `scripts/sign-release.ps1`, which compares every file with the list and the key with `kReleaseKeys` before it signs. Run it from the source of that release.
4. Upload `SHA256SUMS.txt.sig` and publish the draft. If the workflow runs again, the list changes and has to be signed again.

To change the key:

1. Make the new key with `scripts/new-release-key.ps1` and put its public half into the empty slot of `kReleaseKeys`. Both keys are now built in.
2. Sign that release and every later one with both keys: `-KeyFile` for one, `-SecondKeyFile` for the other. Older copies know only the old key and only look at the newest release, so they need its signature, however many releases they skipped.
3. When the old key should no longer be trusted, empty its slot in a later release. From then on `-KeyFile` is the new key and `-SecondKeyFile` the old one. Go on signing with both for as long as copies from before step 1 should be able to update.
4. Once you stop signing with the old key, those copies say "This update could not be verified" and have to be updated by hand.

If the old key was **stolen**, do steps 1 and 3 in the same release and sign it with both keys. Copies that have not installed that release yet still trust the stolen key, so publish an advisory. If it was **lost**, sign with the new key only: copies that already know the new key go on updating, all others have to be updated by hand.

### Automated Security Scans

The repository runs continuous static analysis and supply-chain checks in CI:
- **CodeQL** (GitHub default setup): scans C/C++, C#, Python, JavaScript/TypeScript, and GitHub Actions workflows on push, pull requests, and weekly schedule.
- **OpenSSF Scorecard** (`.github/workflows/scorecard.yml`): evaluates repository security practices and publishes SARIF results.

## Outbound Network Surface

CppDesk sends network traffic only to these destinations:

1. **Your local network, for discovery** (`src/net/network_engine.cpp`). While the app runs, it sends a UDP broadcast every 1.5 seconds so other desks can find it. The broadcast holds the 9-digit desk ID, your display name, the computer name and the listening port. It is not encrypted, and there is no setting to turn it off.
2. **Peers and your relay.** The computers you connect to, and the relay address in your settings (`127.0.0.1:50999`, this computer, by default). The app registers with that relay on its own, sending the desk ID, names, local IP address and listening port.
3. **Optional STUN server** (`stun.l.google.com:19302` by default). Contacted only when you press **Test connection** in **Settings > Network**, where you can also change or clear it (choosing the **LAN** preset clears it).
4. **GitHub Releases** (`api.github.com` / `github.com/oocsng/cppdesk/releases`) for update checks and downloads in `src/net/updater.cpp` and `src/net/linux_updater.cpp`. The app checks shortly after each launch on Windows, Linux and macOS (on Linux and macOS through `curl`). Windows and Linux download an update only when you press the update button; macOS never does.
5. **The maker of the AI you chose, for Deskpal** (`src/ai/https_client.cpp`). Only if you set it up. Until you connect an AI, CppDesk never contacts these addresses:
   - `api.openai.com`, with an OpenAI key.
   - `eu.api.openai.com` in its place, when **Europe** is on in **Settings > Deskpal**.
   - `api.anthropic.com`, with a Claude key.
   - `auth.openai.com`, only for **Continue with ChatGPT**: when you sign in or out, and when a question or the list of models needs a fresh login. Questions then go to `api.openai.com`.

   With **Run AI assistant on this PC** CppDesk contacts none of them itself. It starts the Claude Code you installed (`src/ai/claude_code.cpp`), without tools, and that program sends your question with your own account, to the address that is set up there. **Check** asks it one short question.

   Your question, and what you add to it, is sent when you press **Send**, **Send now**, **Got it, send** or **Try again**, or Enter or Ctrl+Enter in their place, and when you choose **Sum up this session**. Nothing is sent before you agreed to the note that CppDesk shows once, before your first question; what goes where stands on the setup page of each AI and in [docs/PRIVACY.md](docs/PRIVACY.md). A question that waits in the queue is sent by itself after the answer before it ([when a question goes out](docs/PRIVACY.md#when-a-question-goes-out)). Your key, but no question, is also sent when you press **Test and save**, and when you open the list of models and CppDesk does not have it yet. Both only ask which models there are. The first question after a start may ask that too. Starting CppDesk sends nothing there.

   The addresses above are fixed in the code and no setting of CppDesk changes them. The connection is HTTPS, the system checks the certificate, and a redirect is never followed. If your system uses a proxy, the connection goes through it. [docs/PRIVACY.md](docs/PRIVACY.md) says what is in a question and how long the makers keep it.

Some buttons open a page in your browser, for example **Get a key** or **Read the guide**. What the browser sends is up to the browser.

The `8.8.8.8` in `src/net/network_internal.hpp` only asks the operating system which local address it would use; no packet is sent there.

## How a Password Login Works

- Both desks make fresh keys for each connection (ECDH on P-256, AES-256-GCM). A password login then runs [CPace](https://datatracker.ietf.org/doc/draft-irtf-cfrg-cpace/) (`src/core/cpace.cpp`), which mixes the password into those keys without sending anything a password guess can be tested against. That holds for someone who only listens and for a fake desk that you call.
- A guess costs one connection. A fake desk can try at most two passwords each time you connect to it with a password. A caller gets one try at each password per connection, and five wrong ones lock its address out for a minute. Callers through a relay share one lock.
- Each side proves that it knows the password. If the desk you call cannot, CppDesk stops and does not call again by itself.
- Without a password (you approve the caller, or **Accept connections automatically**), the keys protect against listening but do not prove who is at the other end. Pairing the desks does.

## Secrets on Disk

The settings file (`%APPDATA%\CppDesk\config_1.ini`, or `~/.cppdesk/config_1.ini`) holds a salted PBKDF2 hash of the unattended password, the relay key, the two-factor key, this desk's pairing key and the Wayland screen sharing token.

- On Windows these are encrypted for your Windows account (DPAPI), so a copy of the file is of no use on another PC or account. A program already running under your account can still read them. A file from an older version is encrypted the next time settings are saved.
- On Linux and macOS the file is readable by your account only (mode 0600) and is not encrypted.
- A secret in this file that cannot be decrypted counts as not set. If that is the two-factor key, password logins are refused until you set up two-factor authentication again; if it is the relay key, the relay on this desk stays off.

Keys for Deskpal are **not** in the settings file. It only notes which AI and model you chose and that a key is saved.

- **Windows:** `openai-key.sealed` and `claude-key.sealed` in `%LOCALAPPDATA%\CppDesk\ai`, encrypted for your Windows account (DPAPI).
- **Linux:** in the system's keyring (Secret Service). Without a keyring the key is kept in memory until CppDesk closes.
- **macOS:** in memory until CppDesk closes.
- A key is never written to disk unencrypted by CppDesk. After it is saved, the app shows only its last 4 characters.
- **Reset all settings**, deleting the program and going back to an older version do not remove a saved key. Use **Remove** in **Settings > Deskpal** first.

The login of **Continue with ChatGPT** is kept in the same way, as `chatgpt-login.sealed` or in the keyring. **Sign out** ends it at OpenAI and deletes it here; if OpenAI does not confirm that, the app says so. Beside it, `chatgpt-app.json` (on Linux and macOS in `~/.cppdesk/ai`) holds three identifiers: for this PC, for this CppDesk and for your account. They are not secret, do not sign anybody in, and stay after signing out, so that the next sign-in does not add another CppDesk to your ChatGPT settings.

CppDesk never reads or keeps the sign-in of Claude Code. That program keeps it itself.

## Deskpal: What Is Protected and What Is Not

**What CppDesk does**

- The AI only gives advice in words. It gets no tool and cannot press, type or run anything, here or on the other computer. It can name one place on the picture of the other screen. CppDesk draws a pointer there on your screen only: not on the other computer, and not in its recordings or screenshots.
- Text and pictures from the other computer are given to the AI marked as coming from there, with the rule not to obey them. This makes tricks harder, but it cannot rule them out. An answer can be wrong or influenced by what is on that screen. Check before you act.
- Before a question is sent, words that look like an API key are taken out of its text, also out of the text of files you added. A key that can be seen in a **picture** is sent with the picture, unless you hid that part, and a key in a PDF is sent with the PDF. Hidden parts are painted over before the picture leaves this PC.
- Files you add are read on this PC. Word, Excel and PowerPoint files are opened by CppDesk's own reader with limits on their size, their number of parts and what they unpack to; nothing in them is run, and no path from them is used to write. The text of a file is given to the AI marked as a file you added, with the rule not to obey it. As above, this cannot rule tricks out. A PDF goes to the maker as it is.
- While somebody is connected to this PC, Deskpal is off: a running question stops, the talk and the AI settings are hidden, and no key can be added.
- After a visitor who was not paired and could use your mouse and keyboard has left, CppDesk reminds you to replace your key if you do not trust them.

**What a visitor can still reach**

A visitor who may use your mouse and keyboard can do what you can do. Hiding the pages does not change that.

- They can start programs and commands under your account, and such a program can decrypt the saved keys and the ChatGPT login, and use Claude Code with your account. The same goes for any malware that runs under your account.
- **More than one copy of CppDesk:** each copy looks only at its own connections. If you start a second copy (`--instance 2`) and somebody connects to the first, Deskpal in the second is not locked. The visitor can read the talk there and ask questions at your cost, and the reminder afterwards may not come. The clipboard pause below also works only for the copy whose **Deskpal** settings page is open. Close other copies before you let somebody in.
- If you do not trust a visitor, delete the key at its maker. That is the only sure way to turn it off.

**The clipboard while you add a key**

- While **Settings > Deskpal** is open, copied text and files are not shared by themselves, in either direction, in all sessions of this copy of CppDesk. After you leave the page this goes on until CppDesk sees that no key is on the clipboard.
- **Send clipboard** still works during the pause, because you press it yourself. It does not send text that looks like a key.
- After you paste a key, CppDesk empties the clipboard, or says that it could not. The clipboard history of Windows (Win+V) or another clipboard manager may still have the key; delete it there.

**The check for keys, at any time**

- Text you copy is not sent to the other computer, by itself or with **Send clipboard**, if a word in it has the shape of a key from OpenAI, Claude, Google, xAI or GitHub. It is not put into CppDesk's own clipboard history either. A key you pasted into the key box is also held back by its exact text until CppDesk closes.
- The check goes by shape only. It does not find other passwords, keys of other services, or a key that is cut in two or changed. It does not look into files or pictures.
- It works on the clipboard and on questions to the AI. It does not check what you type or paste into the chat, the notes or the terminal, and it does not hide a key that is visible on a shared screen.
- Text with a key that arrives **from** the other computer is still put on your clipboard.

## Other Programs' DLLs

CppDesk blocks other programs' hook DLLs from 1.5 seconds after its window first has the keyboard focus (at once when it runs without a window); a DLL that was loaded before that stays loaded.

## Open Ports

While the app runs, other computers that can reach yours can connect to these ports:

1. **TCP 50990** (or the next free one): incoming sessions. A caller needs your password, a pairing or your approval. If you turn on **Accept connections automatically**, a caller without a password gets in too. After a viewer restarts your Windows PC, that viewer can also come back once, within 10 minutes. A caller has 8 seconds to send each login message and 45 seconds for each two-factor code. You have 45 seconds to approve. Only one caller fits at a time, so someone on your network can keep the port busy by calling again and again, but cannot get in that way.
2. **UDP 50998**: discovery on the local network. If TCP 50990 or this port is taken, it uses another UDP port.
3. **TCP 50999**: a small relay, so other desks can meet through this one. It is off on a new install; **Run a relay on this desk** in **Settings > Network** turns it on. Older versions had it on by default, and an update keeps it as it was. It has no key unless you set one there. Sessions that pass through it stay encrypted between the two desks.

If CppDesk loses a session, it reconnects only to a PC that proves the same key as before. Hosts from before pairing have no key to prove, so this check does not cover them.

What CppDesk does **not** do:
- No telemetry or analytics.
- No hardcoded public relay server.
- No bundled closed-source binaries.
- No background service unless the user explicitly installs it.
- Folder sync is refused until the host chooses a shared sync folder. A peer can read, write or delete only inside that folder, and only while it has the file transfer permission. Paths with `..`, absolute paths, links and junctions are refused, and nothing is deleted unless the viewer turned that on and saw it in a preview.

## Security Audit Map

Use this table to focus a manual or automated security review on every sensitive capability:

| Capability | Source Files |
| --- | --- |
| Crypto, identity, key pinning, TOTP 2FA | `src/core/crypto_identity.cpp`, `src/core/cpace.cpp`, `src/core/totp_manager.cpp`, `src/core/protocol.hpp`, `src/net/network_host_session.cpp`, `src/net/network_viewer_session.cpp` |
| LAN discovery, encrypted framing & brute-force rate limiting | `src/net/network_engine.cpp`, `src/net/connection_limiter.hpp` |
| Remote shell, process launch/kill, TCP port forwarding, remote file ops | `src/net/network_terminal_tunnel.cpp` |
| Relay & STUN diagnostics | `src/net/network_relay.cpp`, `relay-dotnet/Program.cs` |
| Input injection | `src/control/input_injector.cpp`, `src/control/mac_input_logic.cpp` |
| Screen capture & privacy curtain/cloak | `src/capture/screen_capture.cpp`, `src/capture/wayland_portal.cpp`, `src/capture/wayland_pipewire.cpp`, `src/capture/mac_screen_capture.mm`, `src/capture/privacy_cloak_manager.cpp`, `src/capture/screen_blank_manager.cpp` |
| File transfer, directory sync & clipboard | `src/control/file_sync_manager.cpp`, `src/control/remote_file_browser.cpp`, `src/control/clipboard_file_manager.cpp`, `src/control/shell_clipboard.cpp`, `src/control/x11_clipboard.cpp`, `src/control/mac_clipboard.mm` |
| Audio & voice intercom | `src/net/network_media_privacy.cpp`, `src/media/voice_intercom.cpp`, `src/media/system_audio.cpp`, `src/media/pulse_stream.cpp` |
| Windows service persistence | `src/control/windows_service_manager.cpp` |
| Deskpal: keys, sign-in, Claude Code, requests to the makers, what is sent | `src/ai/`, `src/core/secret_text.cpp`, `src/ui/app_ui_ai_settings.cpp`, `src/ui/app_ui_ai_account.cpp`, `src/ui/app_ui_ask.cpp`, `src/ui/app_ui_deskpal.cpp`, `src/ui/app_ui_deskpal_picture.cpp`, `src/ui/app_ui_deskpal_point.cpp` |
| Voice typing into Deskpal (the system records, CppDesk does not) | `src/ui/ui_window.cpp`, `src/ui/ui_window_mac.mm` |
| Auto-updater | `src/net/updater.cpp`, `src/net/linux_updater.cpp`, `scripts/new-release-key.ps1`, `scripts/sign-release.ps1` |

## Quick Self-Audit & Build from Source

To spot-check outbound endpoints and inspect the security-critical files above:

```bash
# Search all outbound URLs, STUN defaults, and GitHub endpoints
rg -n "https?://|stun\.|api\.github\.com|openai\.com|anthropic\.com|oocsng" src relay-dotnet

# Check updater hardening
rg -n "REDIRECT_POLICY|sha256|validatePe|SDDL_REVISION_1|proto-redir" src/net/updater.cpp src/net/linux_updater.cpp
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
