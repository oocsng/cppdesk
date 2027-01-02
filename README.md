<p align="center">
  <img src="assets/icon.png" width="96" height="96" alt="CppDesk App Icon"><br>
  <b>CppDesk</b><br>
  <span>Portable remote desktop for Windows, Linux and macOS. No server, no account, no installer.</span><br><br>
  <a href="https://oocsng.github.io/cppdesk/">Website</a> •
  <a href="#download">Download</a> •
  <a href="#features">Features</a> •
  <a href="#deskpal">Deskpal</a> •
  <a href="#quick-start">Quick start</a> •
  <a href="#building-from-source">Build</a> •
  <a href="#documentation">Docs</a> •
  <a href="#screenshots">Screenshots</a> •
  <a href="https://github.com/oocsng/cppdesk/issues">Issues</a>
</p>

<p align="center">
  <a href="https://github.com/oocsng/cppdesk/releases/latest">
    <img src="https://img.shields.io/github/v/release/oocsng/cppdesk?style=for-the-badge&color=D97757&label=DOWNLOAD%20CPPDESK&sort=semver&labelColor=262320" alt="Download CppDesk">
  </a>
  <a href="https://github.com/oocsng/cppdesk/actions/workflows/ci.yml">
    <img src="https://img.shields.io/github/actions/workflow/status/oocsng/cppdesk/ci.yml?branch=main&style=for-the-badge&label=CI&labelColor=262320" alt="CI status">
  </a>
  <a href="https://github.com/oocsng/cppdesk/blob/main/LICENSE">
    <img src="https://img.shields.io/badge/License-Apache%202.0-D97757?style=for-the-badge&labelColor=262320" alt="License: Apache 2.0">
  </a>
  <img src="https://img.shields.io/badge/Platform-Windows%20%7C%20Linux%20%7C%20macOS-D97757?style=for-the-badge&logo=linux&logoColor=white&labelColor=262320" alt="Platform: Windows | Linux | macOS">
</p>

<p align="center">
  <img src="assets/screenshot-home.png" alt="CppDesk home screen: a list of saved desks, with this desk's ID and session code at the bottom left" width="860">
</p>

<p align="center">
  <a href="https://oocsng.github.io/cppdesk/film.mp4"><b>▶ Watch the film (59 seconds, with music)</b></a>
</p>

CppDesk is a remote desktop client and host built with modern C++ and native rendering (Direct2D on Windows, CoreGraphics on macOS, Cairo/Pango on X11 on Linux). It runs standalone, with no installer, registry clutter or external runtime. Sessions authenticate with ephemeral or permanent keys and are end-to-end encrypted.

It is built for devices on the same network: two machines on one LAN connect directly, with no server and no account. A self-hosted relay can connect machines across networks, but it is optional.

If you want help along the way, [Deskpal](#deskpal) is an optional AI chat panel that can look at the other screen with you and tell you what to do. It stays off until you connect it to an AI: with your ChatGPT plan, with Claude Code on your PC, or with your own OpenAI or Claude API key.

Each machine has a 9-digit desk ID (`XXX XXX XXX`). Access is granted with a password or by interactive approval on the host.

> [!CAUTION]
> Only connect to computers you own or have permission to control. The developers do not condone or support unauthorised access, and are not responsible for misuse.

## Screenshots

| | |
| --- | --- |
| ![Home screen in the dark theme with a saved desk's menu open](assets/screenshot-home-dark.png)<br>Saved desks, dark theme | ![Controlling another computer: its screen fills the window under one thin bar](assets/screenshot-active-session.png)<br>Controlling another computer |
| ![Files panel with a drop area and a transfer list](assets/screenshot-files.png)<br>File transfer, explorer and folder sync | ![Picture and sound settings: presets, frame rate and scaling](assets/screenshot-settings.png)<br>Picture and sound settings |
| ![Deskpal, the AI chat panel, open beside the list of desks with an empty message box](assets/screenshot-deskpal.png)<br>Deskpal, the optional AI chat panel | ![Help with "send a file" typed in and four places to choose from, each with a Show me button](assets/screenshot-help.png)<br>Find in CppDesk: type what you want to do |

These are drawn by the app itself with sample data (`CppDesk.exe --ui-snapshot <folder>`); the other computer's screen is a sample picture.

## Download

Get the latest build from [Releases](https://github.com/oocsng/cppdesk/releases/latest).

| Platform | File | Notes |
| --- | --- | --- |
| Windows 10/11 (x64) | `CppDesk.exe` | Portable. Double-click it. |
| Linux, any distro | `CppDesk-x86_64.AppImage` | Allow it to run once (`chmod +x`), then double-click. |
| Ubuntu / Debian | `cppdesk_<version>_amd64.deb` | `sudo apt install ./cppdesk_*.deb`; CppDesk then appears in the app menu. |
| macOS 12.3+ | none yet | [Build from source](#building-from-source). |

On Windows and Linux, CppDesk can update itself: it tells you about a new version and installs it when you press the update button. Versions before v1.0.4 cannot do this on Linux, so download v1.0.4 by hand once. The .deb asks for your administrator password. On macOS the button opens the release page.

The Windows and Linux files are not code-signed, so Windows SmartScreen may warn about an unknown publisher. From the first release after v1.0.1, files are built in CI with GitHub build provenance attestations and `SHA256SUMS.txt`. See [SECURITY.md](SECURITY.md) for how to verify a download, what the app sends over the network, and which files to review.

## Platform status

| Platform | As host | As viewer | State |
| --- | --- | --- | --- |
| Windows | Yes | Yes | The reference platform. Curtain screen privacy and privacy cloak are Windows-host only. |
| Linux, X11 (XWayland too) | Yes | Yes | Full interface. |
| Linux, Wayland | Experimental | Yes | Tested against a stand-in for the desktop service, **not on a real GNOME or KDE yet**. |
| macOS | Yes | Yes | Built and tested in CI, **not run on a real Mac yet**; no download. |

## Features

- Screen streaming: Low-latency desktop capture using DXGI Desktop Duplication on Windows (Windows Graphics Capture, then GDI, where that is refused), ScreenCaptureKit / CoreGraphics on macOS, and MIT-SHM / X11 on Linux; multi-monitor selection, dynamic resolution matching, and 4 quality presets (Low bandwidth 15 FPS, Balanced 30 FPS, High 45 FPS, Very high 60 FPS).
- Guided tour: A welcome card on first start offers a short tour of the app, Deskpal included; Settings > General > About > Show tutorial plays it again.
- Multi-session management: Tabbed interface for controlling multiple remote machines at once. A tab shows the machine's name and, while it is not connected, its state (such as Connecting, Waiting or Ended); the open tab also shows the frame rate.
- Shortcuts: While you control a remote PC, `Ctrl+W`, `Ctrl+Tab`, `F11` and the like go to that PC; `Ctrl+Alt+Enter` switches full screen.
- File transfer and folder sync: Drag-and-drop file delivery with chunked progress tracking and SHA-256 integrity checks. Folder sync pushes, pulls or merges both ways, and shows every copy and delete in a preview before you start. It is off until the other desk chooses a shared sync folder under Settings > Access, and it needs CppDesk v1.0.3 or newer on both desks.
- Audio and voice intercom: Full-duplex microphone chat with live VU meters, device selection dropdowns, and remote system loopback sound streaming.
- Session recording and instant rewind: Record a session to a Motion JPEG AVI file with an integrated in-app player (a long recording continues in a new file every 4 GiB), or scrub backwards through a rolling frame cache without interrupting the connection.
- Terminal, process control, and command palette: Built-in remote command prompt, PowerShell / bash execution, live task manager with process killing, and an omnibar command palette (More > Commands, or `Ctrl+Shift+P` when you are not controlling).
- Security and privacy: ECDH (NIST P-256) key exchange, AES-256-GCM AEAD authenticated encryption, password login with CPace (nothing sent can be used to guess the password offline), optional TOTP 2FA (RFC 6238) with QR setup, brute-force rate limiting, and, on Windows hosts only, curtain screen privacy mode and privacy cloak redaction zones.
- Collaboration tools: In-session screen drawing tools (pens, highlighters, pointers), shared clipboard sync (what was copied before the session is not sent by itself; text up to 1 MB, or 64 KB if either desk is older than v1.0.4, and files: copy them on one computer and paste them on the other, where they are fetched when you paste), and a real-time collaborative scratchpad.
- Find in CppDesk: Press `F1` or open Help (in the menu at the bottom left) and type what you want to do, such as "send a file". **Show me** opens the right page and points at the button. This is a plain search on your computer, not an AI, and works without internet.
- Deskpal (optional): An AI chat panel at home and in a session, with your ChatGPT plan, Claude Code on your PC, or your own OpenAI or Claude API key. See [Deskpal](#deskpal).
- Built-in networking tools: Port forwarding presets (RDP, SSH, VNC, web), STUN and relay connection tests, and address book with quick tags.

## Deskpal

Deskpal is an AI chat panel beside the page, at home and in a session. Ask how something works in CppDesk, or what an error on the other computer means. It is optional: until you connect an AI, CppDesk works the same and sends nothing to one.

**Set it up**

1. Open **Settings > Deskpal** and choose one of these:
   - **Your ChatGPT plan:** press **Continue with ChatGPT** and sign in with your browser. Questions count against your plan. OpenAI decides which plans and countries can use this.
   - **Claude Code on this PC:** install [Claude Code](https://code.claude.com/docs) from Anthropic and sign in there. Then press **Check** beside **Run AI assistant on this PC**. CppDesk runs Claude Code with your own account and never sees your sign-in.
   - **An API key** from [OpenAI](https://platform.openai.com/api-keys) or [Claude](https://platform.claude.com/keys/api-keys): choose the AI, paste the key and press **Test and save**. You pay the maker for what you use, so set a spending limit there. For other people's screens this is the better choice.
2. Press **Deskpal** at the top of the side menu, or in the bar at the top of a session.

**What it can do**

- **See the other screen.** In a session a new picture of that screen goes along with each question. You see it in the message box and can cross it off.
- **Keep parts private.** Click the small picture to hide a part under a grey box before it leaves your PC, or to mark a spot and say what it is. With **+** you can send only a part of the screen.
- **Point.** It can show a place on the other screen with a pointer that only you see.
- **Read your files.** Add up to 10 with **+**, paste or drop: PDF, Word, Excel, PowerPoint, text files and up to 4 pictures.
- **Queue.** Type the next question while it answers, or press **Send now**.
- **Listen.** Speak your question with the microphone on Windows and macOS. CppDesk records nothing; Windows may send the sound to Microsoft.
- **Notes.** Copy an answer, make a note of it, or sum up the session.

**What it cannot do**

- It answers in words only. It cannot click, type or run anything, here or on the other computer.
- It is off while somebody is connected to your PC.
- AI answers can be wrong, and text on the other screen can mislead it. Check before you act.

Your key or ChatGPT login is encrypted for your Windows account, or kept in the keyring on Linux. On macOS, and on Linux without a keyring, CppDesk forgets it when it closes. Questions go straight to the maker you chose; the people who make CppDesk get nothing. What is sent, and how long the makers keep it, is in [Deskpal and your privacy](docs/PRIVACY.md).

Claude Code was tried with real answers. API keys and the ChatGPT sign-in were tested with stand-ins for both makers, **not with real answers yet**. CppDesk is not made or approved by OpenAI or Anthropic.

## Quick start

### 1. Run it
Start the file you downloaded:

```powershell
# Windows
.\CppDesk.exe

# Linux
./CppDesk-x86_64.AppImage
```

To test connections locally on a single machine, open two isolated instances:

```powershell
.\CppDesk.exe --instance 1
.\CppDesk.exe --instance 2
```

Headless Linux host / service mode:
```bash
./CppDesk --daemon              # Headless background host
./CppDesk --host-only           # Run host engine only without UI
```

### 2. Connect
1. On the host: Note your 9-digit ID and one-time session password (or set a permanent password in settings).
2. On the viewer: Enter the host's 9-digit ID, type the password (or leave blank to prompt the host user for approval), and click Connect.

Run the same CppDesk release on both machines. A host drops a viewer that speaks a different protocol version, and the viewer only sees that the connection failed.

### 3. Across networks (optional)
Two machines on one LAN need nothing more. To connect across networks you can run your own relay server (needs the .NET 10 SDK):

```bash
dotnet run --project relay-dotnet -c Release -- --port 50999 --auth-key <secret>
```

The key can also come from the `CPPDESK_RELAY_AUTH_KEY` environment variable. On each machine, open Settings > Network and enter the relay's address and the same key. There is no public relay.

## Building from source

### Requirements
- Windows 10 or 11 (x64), macOS 12.3+, or Linux (X11 desktop; Wayland screen sharing is experimental)
- C++20 compiler (such as MinGW-w64 from MSYS2, MSVC, Apple Clang, or GCC 11+)
- CMake 3.20+ (for cross-platform builds)

On Linux (Debian / Ubuntu / derivatives):
```bash
sudo apt install build-essential cmake libx11-dev libxext-dev libxtst-dev libxrandr-dev libzstd-dev libjpeg-dev libssl-dev libcairo2-dev libpango1.0-dev pkg-config
```

On macOS (Homebrew):
```bash
brew install cmake zstd openssl@3
cmake -B build -DCMAKE_BUILD_TYPE=Release -DOPENSSL_ROOT_DIR="$(brew --prefix openssl@3)"
cmake --build build
```

### Build commands

```powershell
# Build standalone CppDesk.exe via PowerShell (Windows)
powershell -ExecutionPolicy Bypass -File .\build.ps1

# Run the automated test suite (Windows)
powershell -ExecutionPolicy Bypass -File .\build.ps1 -Test

# Or build via CMake (Windows, macOS, Linux)
cmake -B build
cmake --build build --config Release

# Run the automated tests
./build/CppDeskTests
```

If you work on CppDesk on Windows, `scripts/dev` builds and tests much faster; see [CONTRIBUTING.md](CONTRIBUTING.md#faster-builds-and-tests-on-windows).

## Platform notes

<details>
<summary><b>Linux (X11)</b>: optional helper programs and the tray icon</summary>

The Linux app is the full interface on X11 (XWayland sessions included), drawn with Cairo and Pango. It uses these
programs when they are installed and works without them:
- `zenity` or `kdialog` for open-file and choose-folder dialogs
- `xdg-open` for links and "show in folder"
- `notify-send` for desktop notifications
- `libcurl` 7.66 or newer for Deskpal, and a keyring (Secret Service) to keep its key or login after CppDesk closes
- `fonts-noto-cjk` and `fonts-noto-color-emoji` to show Chinese, Japanese, Korean and emoji text

The tray icon needs a panel with a system tray. GNOME has none without the AppIndicator extension; there the
"minimize to tray" option is hidden and closing the window quits.

</details>

<details>
<summary><b>Sharing a Wayland desktop</b> (experimental)</summary>

Ubuntu and Fedora log in to Wayland by default, where an X11 program cannot see or control the real desktop. On a
Wayland session the host therefore uses the desktop's own screen-sharing permission, with the video coming through
PipeWire. When a viewer connects, the desktop asks once whether to share the screen and allow remote control; nothing is
shared until you allow it, and refusing ends the session: the viewer is disconnected with the reason, and you get a
message and a note in Settings. The same happens when the desktop stops the sharing later. Untick remote control in that question and the viewer can see the screen but not control it. A desktop with a
newer portal remembers the answer, so later sessions do not ask again (the desktop lists remembered permissions in its
own privacy settings, where they can be revoked; a viewer still has to pass CppDesk's own password or approval).

This has **not been run on a real Wayland desktop yet**: it is tested against a stand-in for the desktop's service, not
on GNOME or KDE. What to check by hand is in [docs/wayland-host-test-checklist.md](docs/wayland-host-test-checklist.md).
If the desktop has no screen-sharing service, or PipeWire is missing, the host falls back to the old X11 way, which shows
only X applications (log in with an Xorg session to share everything). Viewing other computers is not affected, and
clipboard sync on Wayland reaches only X applications. To build the video part you need the PipeWire headers
(`sudo apt install libpipewire-0.3-dev`; without them it is left out); at run time the app loads the system's PipeWire
only when a Wayland share starts, so it still starts on machines without it.

</details>

<details>
<summary><b>Sound</b>: voice intercom and host sound</summary>

The voice intercom (microphone and speaker) and the host's system sound work on Windows, Linux and macOS. The host's
sound is sent as plain 48 kHz stereo with no compression, which costs about 1.5 Mbit/s and suits a LAN. On Linux sound
goes through PulseAudio, or PipeWire's PulseAudio support, loaded only when needed, so the app still starts without it;
to build the sound part you need the PulseAudio headers (`sudo apt install libpulse-dev`; without them sound is left
out). A Mac host sends its sound on macOS 13 or later (macOS 12 shares the screen without sound). A Linux host sends
everything its speakers play, CppDesk's own playback included, so a viewer who talks to a Linux host hears their own
voice back about a quarter second late; a Mac host leaves its own sound out. When a viewer talks, the host's
microphone opens by itself, and the dashboard shows "Microphone is on. The other person can hear this room." while it is open.
A viewer's mute and volume apply at once and again after a reconnect. Not done: compression, choosing a sound device on
Linux (the system default is used) and echo cancellation, which would also remove that echo. The Linux sound is tested
against a test sound server and the Mac sound has **not been run on a real Mac**; what to check by hand is in
[docs/audio-test-checklist.md](docs/audio-test-checklist.md).

</details>

<details>
<summary><b>macOS</b>: trying the untested build</summary>

The macOS app is built and tested on every push, its screens are drawn offscreen and checked, and a Mac can now be
viewed and controlled as well as view others: it captures the screen with ScreenCaptureKit and takes mouse and keyboard
through CGEvent. It has **not been run on a real Mac yet** and there is no Mac download. To try it, open the latest
successful run of the CI workflow on GitHub, download the `CppDesk-mac-untested` artifact, unzip it, run
`xattr -dr com.apple.quarantine CppDesk.app`, open the app, and turn on Screen Recording and Accessibility when the
card on the dashboard asks. macOS asks again after every new build, because the build is only ad-hoc signed. A remote Ctrl
key acts as Command on the Mac (so Ctrl+C from a Windows machine copies) and the Windows key as Control; a Mac viewer
cannot send a real Control key. What to check by hand is in [docs/mac-host-test-checklist.md](docs/mac-host-test-checklist.md).

</details>

## Project structure

```text
├── CppDesk.exe                   # Windows build output of build.ps1 (not in git; download it from Releases)
├── build.ps1                     # Windows build and test automation script
├── build.sh                      # Linux and macOS build and test script
├── CMakeLists.txt                # Cross-platform CMake build configuration
├── src/
│   ├── ai/                       # Deskpal: keys, sign-in and requests to OpenAI and Anthropic
│   ├── capture/                  # Screen capture (DXGI, GDI, ScreenCaptureKit, X11 SHM), display management, rewind buffer
│   ├── control/                  # Input injection (SendInput, CGEvent, XTest), session tabs, whiteboard, scratchpad
│   ├── core/                     # Protocol definitions, crypto identity, and TOTP 2FA
│   ├── media/                    # Voice intercom, session recorder, and player
│   ├── net/                      # Socket engine, relay, and auto-updater
│   ├── simd/                     # Vectorized image conversion and diffing (AVX2 & scalar fallback)
│   └── ui/                       # Shared screens with Direct2D (Windows) and Cairo/X11 (Linux) backends; Cocoa (macOS)
├── relay-dotnet/                 # Optional self-hosted relay server (.NET 10)
├── scripts/                      # CI checks, packaging, release signing and benchmark; dev/ has the fast local build and tests
├── platform/                     # Linux desktop entry and packaging files, macOS Info.plist
├── docs/                         # Privacy page, and hand-test checklists for sound, Mac and Wayland hosts
├── site/                         # The landing page published to GitHub Pages
├── video/                        # The promo film, built and rendered by its own code; not part of the app
└── tests/                        # Automated unit and integration tests, and the UI golden files
```

## Documentation

- [CONTRIBUTING.md](CONTRIBUTING.md): build, test and pull request workflow
- [SECURITY.md](SECURITY.md): supported versions and how to report a vulnerability privately
- [docs/PRIVACY.md](docs/PRIVACY.md): what Deskpal sends, to whom, and how to stop
- [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md)
- Hand-test checklists for hardware CI cannot cover: [sound](docs/audio-test-checklist.md), [Mac host](docs/mac-host-test-checklist.md), [Wayland host](docs/wayland-host-test-checklist.md)

## Issues and support

If you hit a bug, a connection failure, or want to suggest an improvement, [open an issue](https://github.com/oocsng/cppdesk/issues/new/choose) or [browse open reports](https://github.com/oocsng/cppdesk/issues). Report security problems privately, as described in [SECURITY.md](SECURITY.md).

Include in your report:
- Operating system and version (for example, Windows 11 23H2 x64, macOS 14.5, Ubuntu 24.04 X11)
- CppDesk version (for example, v1.3.1; it is shown in Settings > General > About)
- Connection type (Direct LAN or Relay)
- Steps to reproduce, along with relevant log lines or status messages

## License

CppDesk is licensed under the [Apache License 2.0](LICENSE). Copyright (c) 2026 CppDesk.

The Windows build contains [libjpeg-turbo](https://libjpeg-turbo.org): this software is based in part on the work of the Independent JPEG Group.
