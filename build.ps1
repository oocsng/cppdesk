param(
    [switch]$Test,
    [switch]$Run,
    [switch]$BuildRelay,
    [switch]$Benchmark
)

$ErrorActionPreference = "Stop"

$Gpp = "C:\msys64\ucrt64\bin\g++.exe"
if (-not (Test-Path $Gpp)) {
    $Gpp = "g++"
}

$CoreSources = @(
    "src/simd/simd_kernels.S",
    "src/ui/ui_font.S",
    "src/core/crypto_identity.cpp",
    "src/core/cpace.cpp",
    "src/core/profile.cpp",
    "src/capture/screen_capture.cpp",
    "src/capture/wgc_capture.cpp",
    "src/capture/avatar_image.cpp",
    "src/control/input_injector.cpp",
    "src/control/shell_clipboard.cpp",
    "src/control/clipboard_file_manager.cpp",
    "src/control/whiteboard_manager.cpp",
    "src/control/file_sync_manager.cpp",
    "src/control/remote_file_browser.cpp",
    "src/net/network_engine.cpp",
    "src/net/network_relay.cpp",
    "src/net/network_host_session.cpp",
    "src/net/network_viewer_session.cpp",
    "src/net/network_media_privacy.cpp",
    "src/net/network_terminal_tunnel.cpp",
    "src/net/fleet_manager.cpp",
    "src/net/updater.cpp",
    "src/ui/notification_manager.cpp",
    "src/media/session_recorder.cpp",
    "src/media/session_recording_player.cpp",
    "src/media/voice_intercom.cpp",
    "src/media/audio_convert.cpp",
    "src/media/system_audio.cpp",
    "src/capture/display_manager.cpp",
    "src/capture/virtual_display_manager.cpp",
    "src/capture/screen_blank_manager.cpp",
    "src/control/session_tab_manager.cpp",
    "src/control/windows_service_manager.cpp",
    "src/control/shortcut_manager.cpp",
"src/control/mac_input_logic.cpp",
"src/capture/mac_frame.cpp",
"src/capture/wayland_helpers.cpp",
"src/ui/host_permissions.cpp",
    "src/core/secret_text.cpp",
    "src/core/totp_manager.cpp",
    "src/core/qr_matrix.cpp",
    "src/ai/secret_store.cpp",
    "src/ai/https_client.cpp",
    "src/ai/ai_service.cpp",
    "src/ai/attach.cpp",
    "src/ai/chatgpt_login.cpp",
    "src/ai/claude_api.cpp",
    "src/ai/claude_code.cpp",
    "src/ai/effort.cpp",
    "src/ai/json_text.cpp",
    "src/ai/office.cpp",
    "src/ai/openai_api.cpp",
    "src/ai/openai_plan.cpp",
    "src/ai/picture.cpp",
    "src/ai/plan_usage.cpp",
    "src/capture/session_rewind_buffer.cpp",
    "src/capture/privacy_cloak_manager.cpp",
    "src/control/scratchpad_manager.cpp",
    "src/control/command_palette.cpp",
    "src/ui/ui_platform.cpp",
    "src/ui/recording_canvas.cpp",
    "src/ui/app_ui.cpp",
    "src/ui/app_ui_help.cpp",
    "src/ui/help_places.cpp",
    "src/ui/app_ui_ai_settings.cpp",
    "src/ui/app_ui_ai_account.cpp",
    "src/ui/app_ui_ask.cpp",
    "src/ui/app_ui_deskpal.cpp",
    "src/ui/app_ui_deskpal_picture.cpp",
    "src/ui/app_ui_deskpal_point.cpp",
    "src/ui/canvas_d2d.cpp",
    "src/ui/theme.cpp",
    "src/ui/glide.cpp"
)

$AppSources = $CoreSources + @(
    "src/ui/ui_window.cpp",
    "src/main.cpp"
)

$TestSources = $CoreSources + @(
    "tests/test_suite.cpp"
)

$CommonFlags = @(
    "-std=c++20",
    "-O2",
    "-Wall",
    "-Wextra",
    "-fstack-protector-strong",
    "-U_FORTIFY_SOURCE",
    "-D_FORTIFY_SOURCE=3",
    "-D_GLIBCXX_ASSERTIONS",
    "-DNOMINMAX",
    "-DUNICODE",
    "-D_UNICODE",
    "-static"
)

$Libs = @(
    "-lzstd",
    "-ljpeg",
    "-ld3d11",
    "-ldxgi",
    "-ld2d1",
    "-ldwrite",
    "-lgdiplus",
    "-lws2_32",
    "-ldwmapi",
    "-lbcrypt",
    "-lcrypt32",
    "-lole32",
    "-loleaut32",
    "-luuid",
    "-lshlwapi",
    "-lcomdlg32",
    "-lgdi32",
    "-luser32",
    "-lshell32",
    "-ladvapi32",
    "-lwinmm",
    "-lwinhttp",
    "-lwintrust",
    "-lversion",
    "-lpsapi",
    "-lruntimeobject"
)

$Windres = "C:\msys64\ucrt64\bin\windres.exe"
if (-not (Test-Path $Windres)) {
    $Windres = "windres"
}

# Compiles the files side by side, one for each processor, and links them in the order given. Always all of them: a build for
# others never uses an object from before.
function Build-Program([string]$Exe, [string[]]$Flags, [string[]]$Sources, [string[]]$MoreObjects = @()) {
    $dir = "build/release/" + [IO.Path]::GetFileNameWithoutExtension($Exe)
    if (Test-Path $dir) { Remove-Item $dir -Recurse -Force }
    New-Item $dir -ItemType Directory -Force | Out-Null
    $objects = @($Sources | ForEach-Object { "$dir/" + ($_ -replace "/", "_") + ".o" })

    $order = @(0..($Sources.Count - 1) | Sort-Object { -(Get-Item $Sources[$_]).Length })   # the longest first, or they are waited for at the end
    $next = 0
    $running = @()
    $failed = @()
    while ($running.Count -or ($next -lt $order.Count -and -not $failed.Count)) {
        while ($next -lt $order.Count -and -not $failed.Count -and $running.Count -lt [Environment]::ProcessorCount) {
            $i = $order[$next++]
            $p = Start-Process $Gpp -ArgumentList ($Flags + @("-c", $Sources[$i], "-o", $objects[$i])) -PassThru -NoNewWindow -RedirectStandardError "$($objects[$i]).txt"
            $null = $p.Handle   # without this Windows PowerShell does not know the exit code later
            $running += [pscustomobject]@{ Process = $p; Source = $Sources[$i]; Said = "$($objects[$i]).txt" }
        }
        $ended = @($running | Where-Object { $_.Process.HasExited })
        if (-not $ended.Count) { Start-Sleep -Milliseconds 50; continue }
        $running = @($running | Where-Object { $ended -notcontains $_ })
        foreach ($e in $ended) {
            $e.Process.WaitForExit()
            Get-Content $e.Said | Write-Host
            if ($e.Process.ExitCode -ne 0) { $failed += $e.Source }
        }
    }
    if ($failed.Count) { throw "Failed to compile $Exe ($($failed -join ', '))" }
    & $Gpp @Flags @objects @MoreObjects -o $Exe @Libs
    if ($LASTEXITCODE -ne 0) { throw "Failed to link $Exe" }
}

Write-Host "[1/3] Compiling CppDesk.exe (C++20 + x86-64 AVX2 Assembly)..." -ForegroundColor Cyan
& $Windres "src/cppdesk.rc" -O coff -o "src/cppdesk_res.o"
if ($LASTEXITCODE -ne 0) {
    throw "Failed to compile Win32 icon resource src/cppdesk.rc"
}
try {
    Build-Program "CppDesk.exe" ($CommonFlags + "-mwindows") $AppSources @("src/cppdesk_res.o")
} finally {
    Remove-Item "src/cppdesk_res.o" -ErrorAction SilentlyContinue
}
Write-Host "  -> Built CppDesk.exe ($((Get-Item 'CppDesk.exe').Length / 1KB -as [int]) KB)" -ForegroundColor Green

$hasDotnetSdk = $false
try {
    $sdks = (& dotnet --list-sdks 2>$null)
    if ($sdks) { $hasDotnetSdk = $true }
} catch {}

if ($hasDotnetSdk -and ($BuildRelay -or $Test -or $Benchmark)) {
    Write-Host "[2/3] Building C# (.NET 10) Standalone Relay Server..." -ForegroundColor Cyan
    & dotnet build "relay-dotnet/CppDeskRelay.csproj" -c Release --nologo -v q
    if ($LASTEXITCODE -ne 0) {
        if ($BuildRelay -or $Test) {
            throw "Failed to build C# CppDeskRelay.csproj"
        } else {
            Write-Host "  -> Warning: Failed to build C# CppDeskRelay.csproj" -ForegroundColor Yellow
        }
    } else {
        Write-Host "  -> Verified C# .NET 10 Relay Server (--self-test)..." -ForegroundColor Green
        & dotnet "relay-dotnet/bin/Release/net10.0/CppDeskRelay.dll" --port 0 --self-test
        if ($LASTEXITCODE -ne 0) {
            throw "C# CppDeskRelay self-test failed"
        }
    }
} elseif ($BuildRelay) {
    throw "No .NET SDK found to compile C# Relay Server"
} else {
    Write-Host "[2/3] Skipping C# Relay Server build (no .NET SDK installed)..." -ForegroundColor Yellow
}

if ($Test) {
    Write-Host "[3/3] Compiling and running CppDeskTests.exe..." -ForegroundColor Cyan
    Build-Program "CppDeskTests.exe" ($CommonFlags + "-DCPPDESK_TESTS") $TestSources
    & .\CppDeskTests.exe
    if ($LASTEXITCODE -ne 0) {
        throw "CppDeskTests.exe reported test failures!"
    }
}

if ($Benchmark) {
    Write-Host "[Polyglot Benchmark] Running Python 3.14 Benchmark & Stress Suite..." -ForegroundColor Cyan
    & python "scripts/benchmark_suite.py"
    if ($LASTEXITCODE -ne 0) {
        throw "Python polyglot benchmark suite failed"
    }
}

if ($Run) {
    Start-Process ".\CppDesk.exe"
}
