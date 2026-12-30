set_project("crossdesk")
set_xmakever("3.1.1")
set_license("GPL-3.0-only")

local source_dir = os.getenv("CROSSDESK_SOURCE_DIR") or os.scriptdir()
local desktop_platform = is_plat("windows", "macosx", "linux") or
    (not is_plat("iphoneos", "android", "harmony") and is_host("windows", "macosx", "linux"))

add_rules("mode.release", "mode.debug")
set_languages("c++17")
set_encodings("utf-8")
if is_plat("windows") then
    -- Shared wire targets and third-party packages must use the same CRT as
    -- the native applications; a setting inside apps/cli does not reach them.
    set_runtimes("MT")
end
add_requires("nlohmann_json 3.11.3")

option("CROSSDESK_BUILD_DESKTOP")
    set_default(desktop_platform)
    set_showmenu(true)
    set_description("Build the desktop client")
option_end()

option("CROSSDESK_BUILD_CLI")
    set_default(false)
    set_showmenu(true)
    set_description("Build the terminal controller")
option_end()

option("CROSSDESK_BUILD_MAO")
    set_default(false)
    set_showmenu(true)
    set_description("Build the MAO local window host without the desktop GUI")
option_end()

-- The GUI can stay disabled for MAO, but macOS/Linux hosts reuse the native
-- capture and input object targets. Keep those platform objects available
-- without forcing the CrossDesk desktop binary itself to be built.
local build_desktop = desktop_platform and not is_config("CROSSDESK_BUILD_DESKTOP", false)
local build_mao_native = has_config("CROSSDESK_BUILD_MAO") and desktop_platform and not build_desktop
local build_cli = has_config("CROSSDESK_BUILD_CLI")
if build_cli and not desktop_platform then
    raise("CrossDesk CLI supports Windows, macOS and Linux")
end

if desktop_platform then
    includes(path.join(source_dir, "apps/desktop/xmake/options.lua"))
    setup_options_and_dependencies(build_desktop)
end

if build_desktop or build_mao_native then
    includes(path.join(source_dir, "apps/desktop/xmake/platform.lua"))
    includes(path.join(source_dir, "apps/desktop/xmake/rules/slint.lua"))
    includes(path.join(source_dir, "apps/desktop/xmake/rules/about_resources.lua"))
    includes(path.join(source_dir, "apps/desktop/xmake/rules/build_identity.lua"))
    includes(path.join(source_dir, "apps/desktop/xmake/targets.lua"))

    setup_platform_settings()
    if build_mao_native and is_plat("windows") then
        -- The GUI-free MAO targets still compile the Windows display backend,
        -- whose monitor labels use the wide Win32 API.
        add_defines("UNICODE", "_UNICODE")
    end
end

if build_mao_native then
    add_requires("spdlog 1.14.1", "openssl3 3.3.2", "libyuv 2025.8.14", "concurrentqueue 1.0.4", {system = false})
end

if build_desktop or build_cli or build_mao_native then
    local desktop_src = path.join(source_dir, "apps/desktop/src")
    target("path_manager")
        set_kind("object")
        if not build_desktop and is_mode("debug") then
            add_defines("CROSSDESK_DEBUG")
        end
        if is_config("CROSSDESK_PORTABLE", true) then
            add_defines("CROSSDESK_PORTABLE=1")
        end
        add_files(path.join(desktop_src, "path_manager/*.cpp"))
        if is_plat("windows") then
            add_files(path.join(desktop_src, "platform/windows/path_backend.cpp"))
            add_syslinks("Shell32", "Ole32", {public = true})
        elseif is_plat("macosx") then
            add_files(path.join(desktop_src, "platform/macos/path_backend.cpp"))
        elseif is_plat("linux") then
            add_files(path.join(desktop_src, "platform/linux/path_backend.cpp"))
        end
        add_includedirs(desktop_src, path.join(desktop_src, "path_manager"), {public = true})
    target_end()
end

local wire_dir = path.join(source_dir, "libs/wire")

target("crossdesk_wire")
    set_kind("static")
    add_packages("nlohmann_json", {public = true})
    add_files(path.join(wire_dir, "src/*.cpp"))
    add_headerfiles(path.join(wire_dir,
        "include/(*.h)"))
    add_includedirs(path.join(wire_dir, "include"), {public = true})
target_end()

-- iOS packages this controller helper alongside the wire and MiniRTC archives.
-- Keep crypto headers out of the Objective-C++ bridge's public include paths.
if is_plat("iphoneos") then
    includes(path.join(source_dir, "deps/submodules/minirtc/thirdparty/openssl"))
    add_requires("openssl3 3.3.2", {system = false, configs = {shared = false}})
    -- MiniRTC patches the TLS socket layout. Both static archives must use its recipe.
    includes(path.join(source_dir, "deps/submodules/minirtc/thirdparty/websocketpp"))
    includes(path.join(source_dir, "libs/controller/mobile_direct.lua"))
    add_requires("asio 1.32.0", "websocketpp 0.8.2", {system = false})
    target("crossdesk_mobile_trust")
        add_mobile_direct_connection(source_dir)
        set_kind("static")
        add_packages("nlohmann_json", "openssl3")
        add_includedirs(path.join(source_dir, "libs/controller/include"), path.join(wire_dir, "include"))
        add_files(path.join(source_dir, "libs/controller/src/mobile_device_trust.cpp"))
        add_files(path.join(source_dir, "libs/controller/src/mobile_game_layout.cpp"))
        add_files(path.join(source_dir, "libs/controller/src/mobile_keyboard_mapping.cpp"))
        add_files(path.join(source_dir, "libs/controller/src/mobile_file_browser.cpp"))
        add_files(path.join(source_dir, "apps/desktop/src/gui/runtime/cursor_image_decode.cpp"), {defines = "CROSSDESK_MOBILE_CURSOR_DECODER"})
    target_end()
end

target("crossdesk_file_browser")
    set_kind("static")
    set_languages("c++20")
    add_deps("crossdesk_wire")
    add_includedirs(path.join(source_dir, "libs/controller/include"), {public = true})
    add_files(path.join(source_dir, "libs/controller/src/file_browser.cpp"))
target_end()

-- CLI source packages omit tests; full checkouts retain these existing targets.
if os.isdir(path.join(wire_dir, "tests")) then
    target("crossdesk_wire_test")
        set_kind("binary")
        set_default(false)
        add_deps("crossdesk_wire")
        add_files(path.join(wire_dir, "tests/wire_test.cpp"))
    target_end()

    target("keyboard_state_wire_test")
        set_kind("binary")
        set_default(false)
        add_deps("crossdesk_wire")
        add_files(path.join(wire_dir,
            "tests/keyboard_state_wire_test.cpp"))
    target_end()
end

if build_desktop then
    includes(path.join(source_dir, "deps/submodules"),
        path.join(source_dir, "deps/thirdparty"))
    setup_targets()
elseif build_mao_native then
    -- The GUI-free MAO host still reuses the native capture, MiniRTC and
    -- platform packages. Load the same recipes as the desktop target so the
    -- standalone host can be configured and built on every supported OS.
    includes(path.join(source_dir, "deps/submodules"),
        path.join(source_dir, "deps/thirdparty"))
    setup_targets()
end

if build_cli then
    -- Desktop setup already includes MiniRTC and the shared OpenSSL recipe.
    if not build_desktop then
        add_requireconfs("**.openssl", "**.openssl3",
            {version = "3.3.2", system = false, override = true})
        includes(path.join(source_dir, "deps/thirdparty/openssl"))
        includes(path.join(source_dir, "deps/submodules/minirtc"))
    end
    includes(path.join(source_dir, "apps/cli/xmake.lua"))
end

if has_config("CROSSDESK_BUILD_MAO") then
    local mcu_runtime_static_lib = os.getenv("MCU_RUNTIME_STATIC_LIB")
    local mcu_provider_libs = os.getenv("MCU_ORT_PROVIDER_LIBS")
    target("mao-crossdesk-library")
        set_kind("shared")
        set_basename("mao-computer-use-runtime")
        add_defines("MAO_COMPUTER_USE_RUNTIME_BUILD")
        if mcu_runtime_static_lib and #mcu_runtime_static_lib > 0 then
            if not os.isfile(mcu_runtime_static_lib) then
                raise("MCU_RUNTIME_STATIC_LIB does not exist: " .. mcu_runtime_static_lib)
            end
            if mcu_provider_libs and #mcu_provider_libs > 0 then
                local links = {}
                for name in mcu_provider_libs:gmatch("[^;,]+") do
                    table.insert(links, name)
                end
                if #links > 0 then add_syslinks(table.unpack(links)) end
            end
            add_defines("MAO_COMPUTER_USE_RUNTIME_HAS_MCU=1")
            add_linkdirs(path.directory(mcu_runtime_static_lib))
            local mcu_link = path.basename(mcu_runtime_static_lib):gsub("^lib", "")
            mcu_link = mcu_link:gsub("%.lib$", ""):gsub("%.a$", "")
            -- The Rust staticlib contains the MCU core, ORT adapter and the
            -- embedded model resources in separate archive members. Force the
            -- complete archive into the combined runtime so release linking
            -- cannot dead-strip the model or inference core merely because
            -- MAO's metadata path is the first consumer.
            if is_plat("windows") then
                add_shflags("/WHOLEARCHIVE:" .. path.absolute(mcu_runtime_static_lib), {force = true})
            elseif is_plat("macosx") then
                add_links(mcu_link)
                add_shflags("-Wl,-force_load," .. path.absolute(mcu_runtime_static_lib), {force = true})
            else
                add_shflags("-Wl,--whole-archive", path.absolute(mcu_runtime_static_lib),
                    "-Wl,--no-whole-archive", {force = true})
            end
        elseif os.getenv("MAO_COMPUTER_USE_RUNTIME_REQUIRE_MCU") == "1" then
            raise("MAO_COMPUTER_USE_RUNTIME_REQUIRE_MCU=1 requires MCU_RUNTIME_STATIC_LIB")
        end
        add_deps("crossdesk_wire", "screen_capturer", "device_controller")
        add_packages("libyuv")
        add_files(path.join(source_dir, "apps/mao/mao_computer_use_runtime.cpp"))
        if is_plat("windows") then
            add_cxflags("/MT", {force = true})
            add_files(path.join(source_dir, "apps/mao/mao_computer_use_runtime_vdd.rc"))
            add_files(path.join(source_dir, "apps/mao/display_desktop.cpp"))
            add_includedirs(path.join(source_dir, "apps/desktop/src/device_controller"),
                path.join(source_dir, "apps/desktop/src/screen_capturer"))
            add_syslinks("user32", "gdi32", "crypt32", "shell32", "userenv")
        else
            add_files(path.join(source_dir, "apps/mao/posix_desktop.cpp"))
            add_includedirs(path.join(source_dir, "apps/desktop/src/device_controller"),
                path.join(source_dir, "apps/desktop/src/screen_capturer"))
        end
        add_includedirs(path.join(source_dir, "include"), {public = true})
        add_headerfiles(path.join(source_dir, "include/mao_computer_use_runtime.h"), {install = false})
        if is_plat("windows") then
            add_shflags("/DEF:" .. path.join(source_dir, "apps/mao/mao_computer_use_runtime.def"), {force = true})
        elseif is_plat("linux", "macosx") then
            add_cxflags("-fvisibility=hidden", "-fvisibility-inlines-hidden")
        end
    target_end()
    target("mao-crossdesk-library-smoke")
        set_default(false)
        set_kind("binary")
        add_deps("mao-crossdesk-library")
        if is_plat("windows") then add_syslinks("user32") end
        add_packages("libyuv")
        add_files(path.join(source_dir, "apps/mao/mao_computer_use_runtime_smoke.cpp"))
        add_includedirs(path.join(source_dir, "include"))
    target_end()
    target("mao-crossdesk-host")
        set_kind("binary")
        add_deps("crossdesk_wire")
        add_files(path.join(source_dir, "apps/mao/host.cpp"))
        if is_plat("windows") then
            add_deps("screen_capturer", "device_controller")
            add_packages("libyuv")
            add_files(path.join(source_dir, "apps/mao/display_desktop.cpp"))
            add_includedirs(path.join(source_dir, "apps/desktop/src/device_controller"),
                path.join(source_dir, "apps/desktop/src/screen_capturer"))
            add_syslinks("user32", "gdi32", "crypt32", "shell32", "userenv")
        else
            add_deps("screen_capturer", "device_controller")
            add_packages("libyuv")
            add_files(path.join(source_dir, "apps/mao/posix_desktop.cpp"))
            add_includedirs(path.join(source_dir, "apps/desktop/src/device_controller"),
                path.join(source_dir, "apps/desktop/src/screen_capturer"))
        end
    target_end()
    if is_plat("windows") then
        target("mao-host-test")
            set_default(false)
            set_kind("binary")
            add_deps("crossdesk_wire")
            add_defines("MAO_TEST_WINDOW")
            add_files(path.join(source_dir, "apps/mao/host.cpp"))
            add_syslinks("user32", "gdi32", "crypt32", "shell32")
        target_end()
        target("mao-window-fixture")
            set_default(false)
            set_kind("binary")
            add_files(path.join(source_dir, "apps/mao/window_fixture.cpp"))
            add_syslinks("user32", "gdi32")
        target_end()
    end
end
