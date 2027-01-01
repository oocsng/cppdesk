# Contributing to CppDesk

Thank you for your interest in improving CppDesk. We welcome bug reports, documentation updates, and pull requests.

## Development Setup

### System Requirements

- Windows 10 or 11 (x64), macOS 12.3+, or Linux (X11 desktop; Wayland screen sharing is experimental)
- C++20 compliant compiler:
  - Windows: GCC 13+ (MSYS2 UCRT64 recommended) or MSVC 2022 v143+
  - macOS: Apple Clang 15+ or LLVM Clang 17+
  - Linux: GCC 11+ or Clang
- CMake 3.20 or newer
- .NET 10 SDK (only required if modifying `relay-dotnet`)

### Building and Testing

Run the automated test suite locally before submitting any changes:

```powershell
# Windows PowerShell build and full test suite
powershell -ExecutionPolicy Bypass -File .\build.ps1 -Test

# Windows standalone executable build
powershell -ExecutionPolicy Bypass -File .\build.ps1

# Optional standalone relay server build and self-test
powershell -ExecutionPolicy Bypass -File .\build.ps1 -BuildRelay
```

For cross-platform CMake builds:

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
./build/CppDeskTests
```

On Linux the tests need an X server (`xvfb-run -a ./build/CppDeskTests` on a headless machine); `./build.sh --test` builds and runs them. The Linux packages you need are listed in the README.

The whole test suite must pass with zero failures before you open a pull request; CI runs it on Windows, Linux (Ubuntu 22.04 and the latest) and macOS. If you change a screen, the UI golden files in `tests/ui_goldens/` change too: regenerate them with `CPPDESK_UPDATE_UI_GOLDENS=1 ./build/CppDeskTests` and review the diff.

### Faster Builds and Tests on Windows

With GCC from MSYS2 in `C:\msys64\ucrt64` and Python 3, these scripts compile only what changed and run the tests side by side. Everything goes to `build/dev`.

```powershell
python scripts/dev/build.py                 # the app and the test program
python scripts/dev/test.py                  # all tests
python scripts/dev/test.py testFixesK       # one group, or group/test
python scripts/dev/affected.py              # once: notes which test runs which function (a few minutes)
python scripts/dev/test.py affected         # only the tests that your change can touch
```

- Windows may ask about the firewall the first time the test program starts. **Cancel** is fine, because the tests only use this PC. While that question is open, the screen capture tests cannot run, and the result says `INCOMPLETE`.
- `affected` is for while you work. Run all tests before you open a pull request.

### Working on Deskpal

- The tests use stand-ins for OpenAI and Anthropic. Never put a real API key into the code, a test, a log or a screenshot.
- If you change what is sent, when it is sent or how long something is kept, change [docs/PRIVACY.md](docs/PRIVACY.md), and the Deskpal parts of [SECURITY.md](SECURITY.md), in the same pull request.
- The AI gives advice in words. Do not give it a way to press, type or run anything.

## Contribution Guidelines

1. **Keep diffs focused**: Make small, cohesive changes. Avoid mixing refactoring, formatting changes, and bug fixes into a single PR.
2. **Preserve existing style**: Follow modern C++20 conventions:
   - Use RAII for all system handles, sockets, and memory allocations.
   - Enforce bounds checks on all network deserializers and wire buffers.
   - Keep crypto operations failing closed with zero fallback keys.
3. **Add regression tests**: If fixing a bug or adding protocol fields, add a unit or integration test in `tests/` (`test_suite.cpp`, or the `.inc` file for that area).
4. **No broken platforms**: Code must compile cleanly on Windows (MSYS2/MSVC), Linux and macOS.
5. **Security problems go the private way**: Do not open a public pull request that reveals or fixes a serious security problem. Report it first, as described in [SECURITY.md](SECURITY.md).
6. **No binary bloat**: Do not commit build artifacts, temporary logs, or uncompressed media to git.

## Pull Request Workflow

1. Fork the repository and create a descriptive branch:
   ```bash
   git checkout -b fix/socket-reconnect-timeout
   ```
2. Implement your changes and verify that the whole test suite passes (`build.ps1 -Test` on Windows, `./build.sh --test` on Linux and macOS).
3. Commit with an imperative commit message (e.g., `fix: handle socket timeout on reconnect`).
4. Push your branch to your fork and submit a pull request against the `main` branch.
5. Provide a clear summary in the pull request template describing the problem and your verification steps.
