cmake_minimum_required(VERSION 3.20)
# ScreenCaptureKit (macOS host capture) needs 12.3; must be set before project().
set(CMAKE_OSX_DEPLOYMENT_TARGET "12.3" CACHE STRING "")
project(CppDesk VERSION 1.2.0 LANGUAGES C CXX)
if(NOT MSVC)
    enable_language(ASM)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Common core sources
set(CORE_SOURCES
    src/core/crypto_identity.cpp
    src/core/cpace.cpp
    src/core/profile.cpp
    src/core/secret_text.cpp
    src/core/totp_manager.cpp
    src/core/qr_matrix.cpp
    src/ai/secret_store.cpp
    src/ai/https_client.cpp
    src/ai/ai_service.cpp
    src/ai/attach.cpp
    src/ai/chatgpt_login.cpp
    src/ai/claude_api.cpp
    src/ai/claude_code.cpp
    src/ai/effort.cpp
    src/ai/json_text.cpp
    src/ai/openai_api.cpp
    src/ai/office.cpp
    src/ai/openai_plan.cpp
    src/ai/picture.cpp
    src/ai/plan_usage.cpp
    src/net/network_engine.cpp
    src/net/network_relay.cpp
    src/net/network_host_session.cpp
    src/net/network_viewer_session.cpp
    src/net/network_media_privacy.cpp
    src/net/network_terminal_tunnel.cpp
    src/net/fleet_manager.cpp
    src/net/updater.cpp
    src/capture/screen_capture.cpp
    src/capture/wgc_capture.cpp
    src/capture/avatar_image.cpp
    src/capture/display_manager.cpp
    src/capture/virtual_display_manager.cpp
    src/capture/screen_blank_manager.cpp
    src/capture/session_rewind_buffer.cpp
    src/capture/privacy_cloak_manager.cpp
    src/control/input_injector.cpp
    src/control/mac_input_logic.cpp
    src/capture/mac_frame.cpp
    src/capture/wayland_helpers.cpp
    src/ui/host_permissions.cpp
    src/control/shell_clipboard.cpp
    src/control/clipboard_file_manager.cpp
    src/control/remote_file_browser.cpp
    src/control/whiteboard_manager.cpp
    src/control/file_sync_manager.cpp
    src/control/session_tab_manager.cpp
    src/control/shortcut_manager.cpp
    src/control/scratchpad_manager.cpp
    src/control/command_palette.cpp
    src/media/session_recorder.cpp
    src/media/session_recording_player.cpp
    src/media/voice_intercom.cpp
    src/media/audio_convert.cpp
    src/media/system_audio.cpp
    src/ui/notification_manager.cpp
    src/ui/ui_platform.cpp
    src/ui/recording_canvas.cpp
    src/ui/app_ui.cpp
    src/ui/app_ui_help.cpp
    src/ui/help_places.cpp
    src/ui/app_ui_ai_settings.cpp
    src/ui/app_ui_ai_account.cpp
    src/ui/app_ui_ask.cpp
    src/ui/app_ui_deskpal.cpp
    src/ui/app_ui_deskpal_picture.cpp
    src/ui/app_ui_deskpal_point.cpp
    src/ui/theme.cpp
    src/ui/glide.cpp
)

include_directories(${CMAKE_CURRENT_SOURCE_DIR}/src)

# Release builds stop at a memory error instead of running on. The fuzzer has its sanitizers for that.
if(NOT CPPDESK_FUZZ)
    set(HARDENING -fstack-protector-strong -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3 -D_GLIBCXX_ASSERTIONS)
    if(UNIX AND NOT APPLE)
        include(CheckCXXCompilerFlag)
        check_cxx_compiler_flag(-fstack-clash-protection HAS_STACK_CLASH_PROTECTION)
        check_cxx_compiler_flag(-fcf-protection HAS_CF_PROTECTION)   # x86 only
        if(HAS_STACK_CLASH_PROTECTION)
            list(APPEND HARDENING -fstack-clash-protection)
        endif()
        if(HAS_CF_PROTECTION)
            list(APPEND HARDENING -fcf-protection)
        endif()
        include(CheckPIESupported)
        check_pie_supported(LANGUAGES CXX)
        set(CMAKE_POSITION_INDEPENDENT_CODE ON)
        add_link_options("$<$<CONFIG:Release>:LINKER:-z,relro,-z,now>")
    endif()
    add_compile_options("$<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:CXX,OBJCXX>>:${HARDENING}>")
endif()

if(WIN32)
    if((CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang") AND (CMAKE_SYSTEM_PROCESSOR MATCHES "AMD64|x86_64|x64"))
        list(APPEND CORE_SOURCES src/simd/simd_kernels.S src/ui/ui_font.S)
    else()
        message(FATAL_ERROR "Windows CMake builds require MinGW/Clang x86-64 (GNU assembler) for src/simd/simd_kernels.S")
    endif()
    list(APPEND CORE_SOURCES
        src/control/windows_service_manager.cpp
        src/ui/canvas_d2d.cpp
    )

    # Static: CppDesk.exe takes DLLs from System32 only, so it cannot start with the toolchain's DLLs
    find_library(LIB_ZSTD NAMES libzstd.a zstd REQUIRED)
    find_library(LIB_JPEG NAMES libjpeg.a jpeg REQUIRED)

    add_compile_definitions(
        NOMINMAX
        UNICODE
        _UNICODE
    )

    set(PLATFORM_LIBS
        ws2_32
        bcrypt
        crypt32
        d3d11
        dxgi
        d2d1
        dwrite
        gdiplus
        dwmapi
        ole32
        oleaut32
        uuid
        shlwapi
        windowscodecs
        comdlg32
        gdi32
        user32
        shell32
        advapi32
        winmm
        winhttp
        wintrust
        version
        psapi
        runtimeobject
        ${LIB_ZSTD}
        ${LIB_JPEG}
    )
elseif(APPLE)
    enable_language(OBJCXX)
    set(CMAKE_OBJCXX_STANDARD 20)
    set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)

    list(APPEND CORE_SOURCES
        src/simd/simd_fallback.cpp
        src/ui/canvas_cg.cpp
        src/ui/ui_font.S
        src/control/mac_clipboard.mm
        src/capture/mac_screen_capture.mm
        src/control/mac_permissions.mm
        src/ai/https_client_mac.mm
    )

    # Prefer static zstd so the macOS app bundle has no Homebrew runtime dependency.
    find_library(LIB_ZSTD NAMES libzstd.a zstd REQUIRED)
    find_path(ZSTD_INCLUDE_DIR zstd.h REQUIRED)   # Homebrew keeps headers outside the default search path
    include_directories(${ZSTD_INCLUDE_DIR})
    # Static, so the app has no Homebrew runtime dependency (macOS has no public AES-GCM, see crypto_identity.cpp).
    set(OPENSSL_USE_STATIC_LIBS ON)
    find_package(OpenSSL REQUIRED)
    find_library(COCOA_FRAMEWORK Cocoa REQUIRED)
    find_library(APPKIT_FRAMEWORK AppKit REQUIRED)
    find_library(QUARTZ_CORE QuartzCore REQUIRED)
    find_library(CORE_GRAPHICS CoreGraphics REQUIRED)
    find_library(CORE_TEXT CoreText REQUIRED)
    find_library(SCREEN_CAPTURE_KIT ScreenCaptureKit REQUIRED)
    find_library(CORE_MEDIA CoreMedia REQUIRED)
    find_library(CORE_VIDEO CoreVideo REQUIRED)
    find_library(APP_SERVICES ApplicationServices REQUIRED)
    find_library(AUDIO_TOOLBOX AudioToolbox REQUIRED)
    find_library(SECURITY_FRAMEWORK Security REQUIRED)
    find_library(CORE_FOUNDATION CoreFoundation REQUIRED)
    find_library(IMAGE_IO ImageIO REQUIRED)

    set(PLATFORM_LIBS
        ${CORE_GRAPHICS}
        ${CORE_TEXT}
        ${SCREEN_CAPTURE_KIT}
        ${CORE_MEDIA}
        ${CORE_VIDEO}
        ${APP_SERVICES}
        ${AUDIO_TOOLBOX}
        ${SECURITY_FRAMEWORK}
        ${CORE_FOUNDATION}
        ${IMAGE_IO}
        ${LIB_ZSTD}
        OpenSSL::Crypto
        pthread
    )
elseif(UNIX AND NOT APPLE)
    list(APPEND CORE_SOURCES
        src/simd/simd_fallback.cpp
    )

    find_package(X11 REQUIRED)
    find_package(JPEG QUIET)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(CAIRO REQUIRED IMPORTED_TARGET cairo)
    pkg_check_modules(PANGOCAIRO REQUIRED IMPORTED_TARGET pangocairo)
    pkg_check_modules(FONTCONFIG REQUIRED IMPORTED_TARGET fontconfig)
    # The desktop portals are reached over D-Bus with GDBus; gio-unix carries the file descriptor of the video connection.
    pkg_check_modules(GIO REQUIRED IMPORTED_TARGET gio-2.0 gio-unix-2.0)
    # Static and not exported: the AppImage would carry an old libcrypto.so.3, and the system's libcurl (loaded at run time, see
    # src/ai/https_client.cpp) does not load beside one that is older than its own.
    set(OPENSSL_USE_STATIC_LIBS ON)
    find_package(OpenSSL REQUIRED)
    find_library(LIB_ZSTD zstd REQUIRED)
    find_library(LIB_XTST Xtst)
    find_library(LIB_XRANDR Xrandr)
    find_library(LIB_XEXT Xext)

    list(APPEND CORE_SOURCES
        src/ui/canvas_cairo.cpp
        src/ui/ui_font.S
        src/control/x11_clipboard.cpp
        src/capture/wayland_portal.cpp
        src/capture/wayland_share.cpp
        src/capture/wayland_pipewire.cpp
        src/media/pulse_stream.cpp
        src/net/linux_updater.cpp
    )
    # PipeWire is never linked (it is loaded at run time); only its headers are needed, and only to build the video receiver.
    pkg_check_modules(PIPEWIRE QUIET libpipewire-0.3)
    if(PIPEWIRE_FOUND)
        include_directories(${PIPEWIRE_INCLUDE_DIRS})
        add_compile_definitions(CPPDESK_WAYLAND)
    else()
        message(STATUS "libpipewire-0.3 headers not found: screen sharing on Wayland is built without the video receiver")
    endif()
    # Likewise PulseAudio (also served by PipeWire): loaded at run time, headers only needed to build the sound code.
    pkg_check_modules(PULSE QUIET libpulse-simple)
    if(PULSE_FOUND)
        include_directories(${PULSE_INCLUDE_DIRS})
        add_compile_definitions(CPPDESK_PULSE)
    else()
        message(STATUS "libpulse headers not found: built without sound on Linux")
    endif()

    set(PLATFORM_LIBS
        ${LIB_ZSTD}
        OpenSSL::Crypto
        -Wl,--exclude-libs,libcrypto.a
        PkgConfig::CAIRO
        PkgConfig::PANGOCAIRO
        PkgConfig::FONTCONFIG
        PkgConfig::GIO
        pthread
        dl
    )
    if(X11_FOUND)
        list(APPEND PLATFORM_LIBS ${X11_LIBRARIES})
    endif()
    if(LIB_XEXT)
        list(APPEND PLATFORM_LIBS ${LIB_XEXT})
    endif()
    if(LIB_XTST)
        list(APPEND PLATFORM_LIBS ${LIB_XTST})
    endif()
    if(LIB_XRANDR)
        list(APPEND PLATFORM_LIBS ${LIB_XRANDR})
    endif()
    if(JPEG_FOUND)
        list(APPEND PLATFORM_LIBS ${JPEG_LIBRARIES})
    endif()
else()
    list(APPEND CORE_SOURCES
        src/simd/simd_fallback.cpp
    )
    find_library(LIB_ZSTD zstd REQUIRED)
    set(PLATFORM_LIBS
        ${LIB_ZSTD}
        pthread
    )
endif()

# The font built into the app
set_source_files_properties(src/ui/ui_font.S PROPERTIES
    COMPILE_DEFINITIONS "CPPDESK_UI_FONT=\"${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/InterVariable.ttf\""
    OBJECT_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/InterVariable.ttf)

# The app icon embedded in the window code of Linux and macOS (assets/icon.png as a byte array).
if(UNIX)
    file(READ ${CMAKE_CURRENT_SOURCE_DIR}/assets/icon.png ICON_HEX HEX)
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," ICON_BYTES "${ICON_HEX}")
    file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/generated/app_icon_png.cpp
        "#include <cstddef>\nextern const unsigned char kAppIconPng[] = {${ICON_BYTES}};\n"
        "extern const std::size_t kAppIconPngSize = sizeof(kAppIconPng);\n")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/assets/icon.png)
    set(APP_ICON_CPP ${CMAKE_CURRENT_BINARY_DIR}/generated/app_icon_png.cpp)
    if(NOT APPLE)
        set(LINUX_UI_SOURCES
            src/ui/ui_window_linux.cpp
            src/ui/x11_dnd.cpp
            src/ui/x11_tray.cpp
            ${APP_ICON_CPP}
        )
    endif()
endif()
if(APPLE)
    # AppKit code is written for ARC.
    set_source_files_properties(src/ui/ui_window_mac.mm src/control/mac_clipboard.mm src/capture/mac_screen_capture.mm src/control/mac_permissions.mm src/ai/https_client_mac.mm tests/mac_test_driver.mm
        PROPERTIES COMPILE_FLAGS "-fobjc-arc")
endif()

# Automated test suite target
if(WIN32)
    add_executable(CppDeskTests
        ${CORE_SOURCES}
        tests/test_suite.cpp
    )
    target_link_libraries(CppDeskTests PRIVATE ${PLATFORM_LIBS})
elseif(APPLE)
    add_executable(CppDeskTests
        ${CORE_SOURCES}
        src/ui/ui_window_mac.mm
        ${APP_ICON_CPP}
        tests/mac_test_driver.mm
        tests/test_suite.cpp
    )
    target_link_libraries(CppDeskTests PRIVATE ${PLATFORM_LIBS} ${COCOA_FRAMEWORK} ${APPKIT_FRAMEWORK} ${QUARTZ_CORE})
elseif(UNIX AND NOT APPLE)
    add_executable(CppDeskTests
        ${CORE_SOURCES}
        ${LINUX_UI_SOURCES}
        tests/fake_portal.cpp
        tests/test_suite.cpp
    )
    target_link_libraries(CppDeskTests PRIVATE ${PLATFORM_LIBS})
endif()
if(TARGET CppDeskTests)
    # The UI goldens live in the source tree; CMake builds run the tests from the build directory.
    # CPPDESK_TESTS: the AI helper's requests go to a server of the test's own, never to a maker (src/ai/https_client.hpp).
    target_compile_definitions(CppDeskTests PRIVATE CPPDESK_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}" CPPDESK_TESTS)
endif()

# Fuzzer for the parsers of untrusted input (tests/fuzz_packets.cpp)
option(CPPDESK_FUZZ "Build CppDeskFuzz, needs clang with libFuzzer" OFF)
if(CPPDESK_FUZZ)
    add_executable(CppDeskFuzz
        src/core/crypto_identity.cpp
        src/core/profile.cpp
        src/core/totp_manager.cpp
        src/net/updater.cpp
        src/net/linux_updater.cpp
        src/core/secret_text.cpp
        src/ai/ai_service.cpp
        src/ai/attach.cpp
        src/ai/chatgpt_login.cpp
        src/ai/claude_api.cpp
        src/ai/claude_code.cpp
        src/ai/effort.cpp
        src/ai/https_client.cpp
        src/ai/json_text.cpp
        src/ai/openai_api.cpp
        src/ai/office.cpp
        src/ai/openai_plan.cpp
        src/ai/picture.cpp
        src/ai/plan_usage.cpp
        src/ai/secret_store.cpp
        src/capture/privacy_cloak_manager.cpp
        src/capture/screen_capture.cpp
        src/capture/virtual_display_manager.cpp
        src/capture/wayland_helpers.cpp
        src/capture/wayland_pipewire.cpp
        src/capture/wayland_portal.cpp
        src/capture/wayland_share.cpp
        src/control/input_injector.cpp
        src/simd/simd_fallback.cpp
        tests/fuzz_packets.cpp
    )
    target_compile_options(CppDeskFuzz PRIVATE -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=undefined)
    target_link_options(CppDeskFuzz PRIVATE -fsanitize=fuzzer,address,undefined)
    target_link_libraries(CppDeskFuzz PRIVATE ${PLATFORM_LIBS})
endif()

# Application executable
if(WIN32)
    enable_language(RC)
    add_executable(CppDesk WIN32
        ${CORE_SOURCES}
        src/ui/ui_window.cpp
        src/main.cpp
        src/cppdesk.rc
    )
    target_link_libraries(CppDesk PRIVATE ${PLATFORM_LIBS})
    target_link_options(CppDesk PRIVATE -static)
elseif(APPLE)
    add_executable(CppDesk MACOSX_BUNDLE
        ${CORE_SOURCES}
        src/ui/ui_window_mac.mm
        ${APP_ICON_CPP}
        src/main.cpp
        assets/licenses/OpenSSL-LICENSE.txt   # it is built in
    )
    set_source_files_properties(assets/licenses/OpenSSL-LICENSE.txt PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    set_target_properties(CppDesk PROPERTIES
        MACOSX_BUNDLE_BUNDLE_NAME "CppDesk"
        MACOSX_BUNDLE_BUNDLE_IDENTIFIER "com.oocsng.cppdesk"
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/platform/macos/Info.plist"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
        MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
        MACOSX_BUNDLE_LONG_VERSION_STRING "${PROJECT_VERSION}"
    )
    target_link_libraries(CppDesk PRIVATE
        ${PLATFORM_LIBS}
        ${COCOA_FRAMEWORK}
        ${APPKIT_FRAMEWORK}
        ${QUARTZ_CORE}
    )
elseif(UNIX AND NOT APPLE)
    add_executable(CppDesk
        ${CORE_SOURCES}
        ${LINUX_UI_SOURCES}
        src/main.cpp
    )
    target_link_libraries(CppDesk PRIVATE ${PLATFORM_LIBS})

    # Installed layout, shared by the .deb (CPack) and the AppImage (scripts/package_linux.sh).
    install(PROGRAMS $<TARGET_FILE:CppDesk> DESTINATION bin RENAME cppdesk)
    install(FILES platform/linux/cppdesk.desktop DESTINATION share/applications)
    install(FILES assets/icon.png DESTINATION share/icons/hicolor/256x256/apps RENAME cppdesk.png)
    # For the built-in font and the built-in OpenSSL
    install(FILES assets/fonts/Inter-LICENSE.txt assets/licenses/OpenSSL-LICENSE.txt DESTINATION share/doc/cppdesk)

    set(CPACK_GENERATOR DEB)
    set(CPACK_PACKAGE_NAME cppdesk)
    set(CPACK_PACKAGE_VERSION ${PROJECT_VERSION})
    set(CPACK_PACKAGE_CONTACT "oocsng")
    set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Fast, secure remote desktop")
    set(CPACK_PACKAGING_INSTALL_PREFIX /usr)
    set(CPACK_DEBIAN_PACKAGE_SECTION net)
    set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
    set(CPACK_DEBIAN_PACKAGE_RECOMMENDS "zenity | kdialog, xdg-utils, libcurl4t64 | libcurl4, libnotify-bin, fonts-noto-cjk, fonts-noto-color-emoji")
    set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
    include(CPack)
endif()
