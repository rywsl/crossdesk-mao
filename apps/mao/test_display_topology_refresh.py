import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]


class DisplayTopologyRefreshTest(unittest.TestCase):
    def test_vdd_creation_rebuilds_capture_backend_before_listing(self):
        display = (ROOT / "apps/mao/display_desktop.cpp").read_text(encoding="utf8")
        create = display[display.index("bool WindowsDesktop::CreateVirtualDisplay") :]
        self.assertIn("capturer_->RefreshIdleDisplays", create)
        self.assertLess(create.index("capturer_->RefreshIdleDisplays"),
                        create.index("RefreshDisplays();"))
        self.assertIn("without starting DXGI", create)
        self.assertIn("std::chrono::seconds(10)", create)
        self.assertIn("std::chrono::milliseconds(200)", create)
        self.assertIn("virtual_display_backend_refresh_failed", create)
        self.assertIn("item.kind == \"virtual\"", create)
        self.assertIn("virtual_display_.Release();", create)
        self.assertIn("failed create cleanup left the owner active", create)

    def test_vdd_destroy_releases_owned_device_and_waits_for_topology_removal(self):
        display = (ROOT / "apps/mao/display_desktop.cpp").read_text(encoding="utf8")
        destroy = display[display.index("bool WindowsDesktop::DestroyVirtualDisplay") :]
        self.assertIn("virtual_display_.Release()", destroy)
        self.assertIn("virtual_display_.NeedsRelease()", destroy)
        self.assertIn("capturer_->RefreshIdleDisplays", destroy)
        self.assertIn("idle GDI enumerator", destroy)
        self.assertIn("virtual_display_not_removed", destroy)
        self.assertIn('item.kind == "virtual"', destroy)
        self.assertIn("Do not force TARGET_PREFERRED_MODE here", destroy)
        self.assertNotIn("RestoreAttachedPhysicalDisplayModes", destroy)

    def test_virtual_display_key_is_stable_across_host_enumeration_order(self):
        display = (ROOT / "apps/mao/display_desktop.cpp").read_text(encoding="utf8")
        key = display[display.index("std::string WindowsDesktop::DisplayKey") : display.index("std::string WindowsDesktop::Base64")]
        self.assertIn('value << "session\\n" << session_key << \'\\n\' << display.name;', key)
        self.assertIn("ManagedVddKey(device)", key)
        self.assertIn('value << "managed\\n" << managed_key;', key)
        self.assertNotIn('<< index;', key)

    def test_virtual_display_key_does_not_depend_on_recycled_display_number(self):
        display = (ROOT / "apps/mao/display_desktop.cpp").read_text(encoding="utf8")
        key = display[display.index("std::string WindowsDesktop::DisplayKey") : display.index("std::string WindowsDesktop::Base64")]
        self.assertIn("managed_key", key)
        self.assertIn("CrossDeskVDD", (ROOT / "apps/desktop/src/platform/windows/virtual_display/virtual_display_policy.h").read_text(encoding="utf8"))

    def test_windows_backend_refresh_restarts_and_republishes_all_displays(self):
        backend = (
            ROOT
            / "apps/desktop/src/platform/windows/screen_capturer/screen_capturer_win.cpp"
        ).read_text(encoding="utf8")
        refresh = backend[backend.index("int ScreenCapturerWin::RefreshDisplayTopology") :]
        self.assertIn("Stop()", refresh)
        self.assertIn("Start(show_cursor)", refresh)
        self.assertIn("BuildCanonicalFromImpl(std::move(current))", refresh)
        self.assertIn("SwitchTo(next_monitor)", refresh)

    def test_vdd_topology_replays_physical_paths_from_interactive_client(self):
        display = (ROOT / "apps/desktop/src/platform/windows/virtual_display/vdd_display.cpp").read_text(
            encoding="utf8"
        )
        self.assertIn("CapturePhysicalTopology()", display)
        self.assertIn("QDC_ALL_PATHS | QDC_VIRTUAL_MODE_AWARE", display)
        self.assertIn("DISPLAYCONFIG_PATH_CLONE_GROUP_INVALID", display)
        self.assertIn("SetDisplayConfig(", display)
        self.assertIn("active_paths.size()", display)
        acquire = display[display.index("bool VddDisplay::Acquire") : display.index(
            "bool VddDisplay::Create"
        )]
        create = display[display.index("bool VddDisplay::Create") :]
        self.assertIn("const auto physical_topology", acquire)
        self.assertIn("ActivateIndependentVddPath(instance_, physical_topology, settings.mode", acquire)
        self.assertNotIn("ActivateIndependentVddPath", create)
        self.assertIn("arrived(instance_)", create)
        broker = (ROOT / "apps/desktop/src/platform/windows/virtual_display/vdd_broker.cpp").read_text(
            encoding="utf8"
        )
        remote = broker[broker.index("bool VddDisplay::AcquireRemote") :]
        self.assertIn("const auto physical_topology", remote)
        self.assertLess(remote.index("ActivateIndependentVddPath(instance_, physical_topology, settings.mode"),
                           remote.index("char ack = 1"))
        self.assertIn("vdd_physical_topology_verify_failed", display)

    def test_vdd_topology_guards_allow_changes_by_physical_snapshot(self):
        display = (ROOT / "apps/desktop/src/platform/windows/virtual_display/vdd_display.cpp").read_text(
            encoding="utf8"
        )
        activate = display[display.index("bool TryActivateIndependentVddPath") : display.index(
            "bool ActivateIndependentVddPath"
        )]
        self.assertIn("SDC_USE_SUPPLIED_DISPLAY_CONFIG", activate)
        self.assertIn("result = apply(SDC_ALLOW_CHANGES)", activate)
        self.assertEqual(activate.count("result = apply(SDC_ALLOW_CHANGES)"), 1)
        self.assertIn("PhysicalTopologyMatches(physical_topology)", activate)
        self.assertIn("vdd_physical_timing_verify_failed", activate)
        self.assertIn("ERROR_INVALID_PARAMETER", activate)

    def test_vdd_topology_replays_current_physical_refresh_timing(self):
        display = (ROOT / "apps/desktop/src/platform/windows/virtual_display/vdd_display.cpp").read_text(
            encoding="utf8"
        )
        snapshot = display[display.index("PhysicalTopologySnapshot CapturePhysicalTopology") : display.index(
            "bool TryActivateIndependentVddPath"
        )]
        activate = display[display.index("bool TryActivateIndependentVddPath") : display.index(
            "bool ActivateIndependentVddPath"
        )]
        self.assertIn("EnumDisplaySettingsExW", snapshot)
        self.assertIn("has_target_mode", snapshot)
        self.assertIn("targetVideoSignalInfo.vSyncFreq", activate)
        self.assertIn("found->second.refresh_rate", activate)

    def test_vdd_reassert_can_reactivate_an_inactive_target_after_hotplug(self):
        display = (ROOT / "apps/desktop/src/platform/windows/virtual_display/vdd_display.cpp").read_text(
            encoding="utf8"
        )
        activate = display[display.index("bool TryActivateIndependentVddPath") : display.index(
            "bool ActivateIndependentVddPath"
        )]
        self.assertIn("QDC_ALL_PATHS | QDC_VIRTUAL_MODE_AWARE", activate)
        self.assertIn("bool ReassertHeadlessDisplayTopology(const std::wstring& instance", display)
        self.assertIn("ReassertHeadlessDisplayTopology(instance_, error)", display)

    def test_vdd_reassert_resolves_inactive_pnp_identity_without_active_only_lookup(self):
        display = (ROOT / "apps/desktop/src/platform/windows/virtual_display/vdd_display.cpp").read_text(
            encoding="utf8"
        )
        sources = display[display.index("std::vector<std::wstring> VddSources") : display.index(
            "// Waits until |predicate| holds"
        )]
        self.assertIn("bool include_inactive = false", sources)
        self.assertIn("include_inactive ? QDC_ALL_PATHS : QDC_ONLY_ACTIVE_PATHS", sources)
        instance = display[display.index("std::wstring IndependentVddInstance") : display.index(
            "bool ApplyVddMode"
        )]
        self.assertIn("QDC_ALL_PATHS | QDC_VIRTUAL_MODE_AWARE", instance)
        overload = display[display.index("bool ReassertHeadlessDisplayTopology(std::string* error)") :]
        self.assertIn("QDC_ALL_PATHS | QDC_VIRTUAL_MODE_AWARE", overload)
        self.assertNotIn("FindVddDisplayDeviceName()", overload.split("return ReassertHeadlessDisplayTopology", 1)[0])

    def test_vdd_reassert_does_not_require_a_physical_display(self):
        display = (ROOT / "apps/desktop/src/platform/windows/virtual_display/vdd_display.cpp").read_text(
            encoding="utf8"
        )
        reassert = display[display.index("bool ReassertHeadlessDisplayTopology(const std::wstring& instance") :
                           display.index("bool ReassertHeadlessDisplayTopology(std::string* error)")]
        self.assertNotIn("vdd_physical_topology_unavailable", reassert)
        self.assertIn("TryActivateIndependentVddPath(instance, physical_topology, size, error)", reassert)

    def test_virtual_displays_are_classified_and_preview_waits_for_matching_frame(self):
        display = (ROOT / "apps/mao/display_desktop.cpp").read_text(encoding="utf8")
        self.assertIn("IsVddDisplayDevice", display)
        self.assertIn('descriptor.kind = IsVirtualDisplay(display) ? "virtual" : "physical"', display)
        preview = display[display.index("Json WindowsDesktop::Preview") :]
        self.assertIn("expected_width", preview)
        self.assertIn("capture_display_mismatch", preview)
        self.assertIn("std::chrono::milliseconds(50)", preview)

    def test_mao_preview_retains_session_vdd_when_temporary_backend_stops(self):
        display = (ROOT / "apps/mao/display_desktop.cpp").read_text(encoding="utf8")
        backend = (ROOT / "apps/desktop/src/platform/windows/screen_capturer/screen_capturer_win.cpp").read_text(encoding="utf8")
        header = (ROOT / "apps/desktop/src/screen_capturer/screen_capturer.h").read_text(encoding="utf8")
        self.assertIn("SetRetainVirtualDisplayOnStop(true)", display)
        self.assertIn("SetRetainVirtualDisplayOnStop(bool retain)", header)
        self.assertIn("!unattended_host_ && !retain_virtual_display_on_stop_", backend)

    def test_virtual_preview_keeps_capture_warm_and_close_fences_capture(self):
        display = (ROOT / "apps/mao/display_desktop.cpp").read_text(encoding="utf8")
        header = (ROOT / "apps/mao/display_desktop.h").read_text(encoding="utf8")
        preview = display[display.index("Json WindowsDesktop::Preview") : display.index("bool WindowsDesktop::CreateVirtualDisplay")]
        destroy = display[display.index("bool WindowsDesktop::DestroyVirtualDisplay") :]
        self.assertIn("int preview_index_ = -1;", header)
        self.assertIn("preview_index_ = index", preview)
        self.assertIn("const bool preserve_preview = keep_capture && previous < 0;", preview)
        self.assertIn("if (!preserve_preview) RestoreDisplay(previous);", preview)
        self.assertIn("const bool keep_capture = virtual_display_.active();", preview)
        self.assertIn("!keep_capture", preview)
        self.assertIn("if (running_)", destroy)
        self.assertLess(destroy.index("capturer_->Stop();"), destroy.index("virtual_display_.Release();"))

    def test_preview_releases_temporary_capture_backend(self):
        display = (ROOT / "apps/mao/display_desktop.cpp").read_text(encoding="utf8")
        preview = display[display.index("Json WindowsDesktop::Preview") :]
        self.assertIn("const bool was_running = running_;", preview)
        self.assertIn("if (!was_running && running_ && !keep_capture)", preview)
        self.assertIn("capturer_->Stop();", preview)
        self.assertIn("running_ = false;", preview)

    def test_display_refresh_updates_mouse_geometry_before_reusing_display_index(self):
        display = (ROOT / "apps/mao/display_desktop.cpp").read_text(encoding="utf8")
        rebuild = display[display.index("void WindowsDesktop::RebuildDisplays") :]
        self.assertIn("native_displays_ = capturer_->GetDisplayInfoList();", rebuild)
        self.assertIn("mouse_->UpdateDisplayInfoList(native_displays_)", rebuild)
        self.assertLess(
            rebuild.index("mouse_->UpdateDisplayInfoList(native_displays_)"),
            rebuild.index("displays_.clear()"),
        )

    def test_mao_fences_inventory_while_a_session_vdd_is_inactive(self):
        display = (ROOT / "apps/mao/display_desktop.cpp").read_text(encoding="utf8")
        rebuild = display[display.index("void WindowsDesktop::RebuildDisplays") :]
        self.assertIn("const bool preserve_virtual", rebuild)
        self.assertIn("virtual_display_.ReassertTopology(&error)", rebuild)
        self.assertIn("capturer_->RefreshDisplayTopology()", rebuild)
        self.assertIn("retaining the previous display inventory", rebuild)
        self.assertLess(rebuild.index("virtual_display_.ReassertTopology(&error)"),
                        rebuild.index("native_displays_ = capturer_->GetDisplayInfoList();"))

    def test_mao_input_uses_independent_pointer_without_clipping_physical_cursor(self):
        display = (ROOT / "apps/mao/display_desktop.cpp").read_text(encoding="utf8")
        mouse = (ROOT / "apps/desktop/src/platform/windows/input/mouse/mouse_controller.cpp").read_text(
            encoding="utf8"
        )
        dispatch = display[display.index("bool WindowsDesktop::Input(") : display.index("bool WindowsDesktop::Release()")]
        self.assertNotIn("ClipCursor(", dispatch)
        self.assertNotIn("SetCursorPos(", display)
        compact = "".join(dispatch.split())
        self.assertIn("constautoresult=mouse_->SendMouseCommandForDisplay(action,display_index_,true);", compact)
        self.assertIn('Require(result!=-2,"input_target_unavailable");', compact)
        self.assertIn("returnresult==0;", compact)
        self.assertNotIn("SendMouseCommand(", dispatch)
        route = mouse[mouse.index("int PlatformMouseController::SendMouseCommandForDisplay(") :
                      mouse.index("int PlatformMouseController::SendSyntheticMouseCommand(")]
        self.assertIn("if(independent_pointer)returnSendSyntheticMouseCommand(remote_action,display);",
                      "".join(route.split()))
        self.assertLess(route.index("return SendSyntheticMouseCommand"), route.index("SendInputOnUserDesktop"))
        window = mouse[mouse.index("struct PlatformMouseController::WindowRoute") :
                       mouse.index("int PlatformMouseController::Destroy()")]
        synthetic = mouse[mouse.index("int PlatformMouseController::SendSyntheticMouseCommand") :]
        for forbidden in ("SendInput", "PT_TOUCH", "create_touch", "inject_touch", "SetCursorPos(",
                          "SetCapture(", "ClipCursor(", "SetForegroundWindow(", "SetFocus("):
            self.assertNotIn(forbidden, window + synthetic)
        self.assertIn("MouseDisplayCoordinate(mouse.x, display.left, display.width)", synthetic)
        self.assertIn("MouseDisplayCoordinate(mouse.y, display.top, display.height)", synthetic)
        for event in ("WM_MOUSEMOVE", "WM_MOUSELEAVE", "WM_MOUSEWHEEL", "WM_MOUSEHWHEEL",
                      "WM_LBUTTONDOWN", "WM_LBUTTONUP", "WM_MBUTTONDOWN", "WM_MBUTTONUP",
                      "WM_RBUTTONDOWN", "WM_RBUTTONUP"):
            self.assertIn(event, window)
        for guard in ("GetDisplayLabel(monitor.szDevice) != target.display_name",
                      "GetAncestor(target.window, GA_ROOT) != target.root",
                      "GetWindowThreadProcessId(target.window, &pid) != target.thread",
                      "pid != target.pid", "MonitorFromWindow(window, MONITOR_DEFAULTTONULL) == monitor",
                      "ScreenToClient(target.window, &position)", "PostMessageW(target.window,"):
            self.assertIn(guard, window)
        self.assertIn("if (!route.Current(*clicked)) return nullptr;", synthetic)
        self.assertIn("GetAncestor(gui.hwndFocus, GA_ROOT) == clicked->root", synthetic)
        self.assertIn("WindowRoute::OnMonitor(gui.hwndFocus, clicked->monitor)", synthetic)
        self.assertNotIn("DISPLAY1", display)

    def test_cursor_bounds_follow_display_topology_and_never_web_takeover(self):
        display = (ROOT / "apps/mao/display_desktop.cpp").read_text(encoding="utf8")
        takeover = display[display.index("void WindowsDesktop::SetHumanControl(") :
                           display.index("void WindowsDesktop::RebuildDisplays()")]
        self.assertNotIn("ClipCursor(", takeover)
        self.assertNotIn("PhysicalMouseIsolation", takeover)
        self.assertNotIn("cursor_isolation", takeover)
        self.assertNotIn("SetCursorPos(", display)
        refresh = display[display.index("void WindowsDesktop::RebuildDisplays()") :
                          display.index("void WindowsDesktop::ConfigurePhysicalMouseIsolation()")]
        self.assertIn("ConfigurePhysicalMouseIsolation();", refresh)
        configure = display[display.index("void WindowsDesktop::ConfigurePhysicalMouseIsolation()") :
                            display.index("void WindowsDesktop::RestorePhysicalMouseIsolation()")]
        self.assertIn("PhysicalCursorBounds(displays_, point.x, point.y)", configure)
        self.assertIn("cursor_isolation.Update(this, bounds, cursor)", configure)
        self.assertIn("!bounds->Contains(point.x, point.y)", display)
        destructor = display[display.index("WindowsDesktop::~WindowsDesktop()") :
                             display.index("void WindowsDesktop::SetCaptureFrameRate(")]
        self.assertIn("RestorePhysicalMouseIsolation();", destructor)
        self.assertIn("cursor_isolation.Update(this, std::nullopt, cursor)", display)
        self.assertIn("ClipCursor(nullptr)", display)

    def test_display_switch_releases_physical_and_synthetic_buttons(self):
        display = (ROOT / "apps/mao/display_desktop.cpp").read_text(encoding="utf8")
        select = display[display.index("bool WindowsDesktop::Select") :]
        restore = display[display.index("void WindowsDesktop::RestoreDisplay") :]
        self.assertIn("mouse_->ReleasePressedButtons() != kAllMouseButtons", select)
        self.assertIn("mouse_->ReleasePressedButtons() != kAllMouseButtons", restore)


if __name__ == "__main__":
    unittest.main()
