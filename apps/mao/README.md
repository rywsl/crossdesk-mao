# MAO local display library

The production integration artifact is a dynamic library loaded by MAO or MCU.
The JSON-lines executable remains a development and acceptance adapter only.

| Platform | Library |
| --- | --- |
| Windows | `mao-computer-use-runtime.dll` plus `mao-computer-use-runtime.lib` |
| macOS | `mao-computer-use-runtime.dylib` |
| Linux | `libmao-computer-use-runtime.so` |

This is the combined MAO computer-use runtime contract. Release builds link CrossDesk, MCU integration, the V1.4 INT8 model parameters, static ONNX Runtime and the signed Windows VDD resources into this same library so MAO keeps one native loading boundary. Development builds may still use the explicit dynamic-ORT path, but they are not production release candidates. Do not publish a separate CrossDesk DLL.

The library release includes `include/mao_computer_use_runtime.h`, a release manifest and
`SHA256SUMS`. GitHub Actions emits build-provenance attestations. Windows
Authenticode and macOS Developer ID signing run only when the repository
credentials are configured. An unsigned candidate remains explicitly marked
`unsigned` and is not a production-ready release.

Windows release DLLs embed the signed VDD INF, catalog and UMDF binaries as
resources and extract them into a protected ProgramData cache when Windows
installs the driver. MAO loads `mao-computer-use-runtime.dll` as the primary entry point.
Elevation uses the DLL's `MaoComputerUseRuntimeVddOwner` entrypoint through
the system `rundll32.exe`, so the package has no session-helper executable.

The C ABI is intentionally small. `mao_computer_use_runtime_create` accepts a trusted JSON
bind object, `mao_computer_use_runtime_request` accepts one bounded JSON operation, and
`mao_computer_use_runtime_free_response` plus `mao_computer_use_runtime_destroy` release library-owned
memory. No reply exposes HWND, PID, process titles or a window inventory.

When the bind response advertises `captureBgrx32: true`, the parent can call
`mao_computer_use_runtime_capture_bgrx32` for bounded Web projections. Supply
the usual `capture` request with session, target, epoch and integer viewport
bounds. Each dimension must be between 1 and 16,384 and their product must
not exceed 16,777,216. Pass a writable buffer of at least `width * height * 4`
bytes. The synchronous call writes packed top-down BGRX pixels, preserving the
display aspect ratio without enlarging it. On success, consume only the prefix
given by the returned width and height. Ignore the buffer on failure. Free
the JSON metadata with `mao_computer_use_runtime_free_response`. Windows also
returns `sourceSequence`, the native frame callback sequence for this handle.
The session's `frame` remains the value used for control checks. For older
libraries or requests with structure, use the original JSON operation.
A failed capture must not be replayed through a second transport.

Production staging is fail-closed for the single-DLL MCU build. The public
CrossDesk workflow never checks out MCU or ONNX Runtime source. It downloads a
platform-specific `tar.gz` bundle from the closed MCU release service and
validates its SHA-256 and `mcu-runtime.json` before linking. The bundle contains
only the precompiled MCU static archive, its link-safe Windows companion when
needed, the ORT/model digests, provider list and license notices. Its manifest
uses schema `mao.mcu.runtime/1`, declares `sourcePolicy: closed-binary-only`,
and records the `version`, `sha256`, `modelSha256`, `providers`, optional
`providerLibraries`, `platform`, `arch`, `staticLibrary` and `linkLibrary`
fields. ORT and the V1.4 INT8 model
are already statically linked into the MCU archive, then CrossDesk links that
archive into the final MAO DLL. `providerLibraries` lists only system import
libraries required by a compiled provider, such as DirectML and its Windows
graphics APIs. The final dependency receipt rejects an external ORT or model
bundle and does not silently add an unlisted provider.

Use `python apps/mao/fetch_mcu_runtime.py` to validate a bundle locally. The
CI workflow reads these repository variables for each matrix entry
`MCU_RUNTIME_BUNDLE_URL_<PLATFORM>_<ARCH>` and
`MCU_RUNTIME_BUNDLE_SHA256_<PLATFORM>_<ARCH>`, with an optional
`MCU_RUNTIME_BUNDLE_TOKEN` secret for a private binary endpoint. No MCU source,
model file or ORT build tree enters the CrossDesk checkout or its source
archive. The resulting dynamic library, import library, header and runtime
manifest are retained as release assets and as GitHub build artifacts.

The local Windows build keeps the combined DLL and MCU link archives under
`build/mao/release/windows-amd64`. Reuse those verified artifacts rather than
recompiling them when iterating on MAO-only changes.

Build the MAO component separately from the desktop GUI. The target links the fork's existing CrossDesk wire implementation. It does not require Slint, a public directory, a listener or a saved profile. Windows, macOS and Linux use the existing CrossDesk screen-capture and input backends through a GUI-free host adapter. Display bindings always remain display-scoped. Windows also supports a separate, local, read-only binding to a single authorized application window.

```sh
xmake f --CROSSDESK_BUILD_DESKTOP=n --CROSSDESK_BUILD_CLI=n --CROSSDESK_BUILD_MAO=y
xmake build mao-crossdesk-host
xmake build mao-host-test
xmake build mao-window-fixture
```

Place the release host beside the test host so the verification script checks
its separate read-only binding before testing the legacy `MAO_TEST_WINDOW`
input adapter. Only the test build accepts fixture input. Run on an idle desktop because it compares
pointer, clipboard sequence and foreground window before and after the test.

```sh
python apps/mao/verify.py path/to/mao-host-test.exe path/to/mao-window-fixture.exe
```

The display inventory handshake is the production acceptance path and can be
checked with the release host.
It verifies the display-scoped bind response, opaque display key inventory,
read-only `preview_display` response and revoke path. Preview captures return
pixels without granting input or attaching an MCU writer. Windows hosts also
accept `create_virtual_display` with bounded width and height values. The
created CrossDesk VDD is owned by the current Host session and appears after
the next topology refresh. `destroy_virtual_display` accepts only a matching
virtual display key and revision, releases the VDD owned by the current Host
session, and returns the refreshed inventory. A physical display cannot be
destroyed through this operation. A display target is optional because the check
skips preview when the host reports no displays. Display discovery and preview
binding do not acquire a capture backend until a display surface is selected,
so a newly attached MCU surface does not race the inventory Host for the same
DXGI output.

```sh
python apps/mao/verify_web_selection.py path/to/mao-crossdesk-host.exe
```

For a standalone MinGW build, use the existing nlohmann_json 3.11.3 header under the include directory and run from the repository root.

```sh
g++ -std=c++17 -O1 -static -Ibuild/mao/include -Ilibs/wire/include apps/mao/host.cpp libs/wire/src/remote_action.cpp -o build/mao/mao-crossdesk-host.exe -lcrypt32 -lgdi32 -luser32 -lshell32
g++ -std=c++17 -O1 -static -DMAO_TEST_WINDOW -Ibuild/mao/include -Ilibs/wire/include apps/mao/host.cpp libs/wire/src/remote_action.cpp -o build/mao/mao-host-test.exe -lcrypt32 -lgdi32 -luser32 -lshell32
g++ -std=c++17 -static apps/mao/window_fixture.cpp -o build/mao/fixture.exe -luser32 -lgdi32
python apps/mao/verify.py build/mao/mao-host-test.exe build/mao/fixture.exe
```

## Release preflight

Run the production host with `--self-test` to check the wire decoder, initial watch state and revocation before activating an update. This check never starts a desktop session. It returns a single JSON record with probe version 1 and input disabled. A test build refuses this command. Require an independently authenticated manifest and matching binary digest before running preflight.

## Cross-platform candidate staging

Use the existing xmake and nlohmann_json build environment. Run the following from a committed checkout. The default and production artifact kind is `library`. Choose an unused version directory, a sequence above the current signed channel and a future UTC expiry.

```sh
python apps/mao/stage_release.py build/mao/releases --version 0.1.0-rc.1 --sequence 1 --expires 2027-01-31T00:00:00Z
```

On a target Windows, macOS or Linux host, the script uses the native `xmake` `mao-crossdesk-library` target. Windows MinGW remains a fallback only for the development `host` adapter when xmake is unavailable. A prebuilt matching dynamic library can still be supplied with `--binary`.

```sh
python apps/mao/stage_release.py build/mao/releases --version 0.1.0-rc.1 --sequence 1 \
  --platform win32 --arch x64 --binary build/mao/mao-computer-use-runtime.dll \
  --expires 2027-01-31T00:00:00Z --download-url https://github.com/example/crossdesk-mao/releases/download/mao-v0.1.0-rc.1/mao-computer-use-runtime.dll
```

The stage checks imports or native dependencies and includes corresponding source plus notices. A library candidate records its ABI and is validated by the CI smoke target `mao-crossdesk-library-smoke`. The development host adapter can still run its offline preflight when `--artifact-kind host` is selected. The test executable and credentials are excluded from the production artifact. The version directory contains the dynamic library, source-and-notices.zip, canonical manifest bytes, `publication.json` and an unsigned envelope template. `publication.json` records the S3/COS/HTTPS provider and explicit `signature.status` and `uploadReceipt.status` fields. An unsigned candidate keeps both states at `missing` and can never be `ready`. Keep signing and publication separate. If the binary receives an OS signature, recompute size and SHA-256 before signing the manifest. Use an Ed25519 signature over the final manifest, then provide MAO with the manifest object, Base64 signature and HTTPS download URL. The optional `--fallback` accepts an explicitly approved prior library digest. A candidate alone cannot authorize activation.

Verify a staged candidate independently before handing it to the signing and publication systems.

```sh
python apps/mao/release_verify.py build/mao/releases/0.1.0-rc.1
```

The verifier checks exact manifest fields, artifact size and digest, source archive receipt and license, envelope consistency, publication gaps and the host's offline `--self-test`. It never signs, uploads or marks an unsigned candidate ready.

All MAO verification and staging subprocesses use the shared Windows
`CREATE_NO_WINDOW` policy. `check_test_processes.py` is a source guard for the
test harness and fails when a future `subprocess.run` or `Popen` call omits that
policy, preventing transient simulation-console windows during tests.

### Credential-free publication

`publish_release.py` accepts a short-lived JSON plan containing pre-signed PUT
URLs and optional HEAD URLs for the artifact, manifest and source archive. It
uses no S3 or COS credentials. A HEAD URL is required to mark the upload
receipt as `verified`; without it the receipt remains `present`. The tool never
marks an unsigned candidate ready.

```sh
python apps/mao/publish_release.py build/mao/releases/0.1.0-rc.1 --plan presigned-plan.json
```

The plan must contain `provider`, `objectKey`, `putUrl` and, for full receipt
verification, `verifyUrl` for each of `artifact`, `manifest` and
`sourceArchive`. Keep the plan private because pre-signed URL query strings
authorize the upload.

For a local S3-compatible acceptance run, use the disposable RustFS harness.
It starts the official `rustfs/rustfs` container, creates a temporary bucket,
generates short-lived SigV4 URLs, runs the same publisher, checks PUT, HEAD and
GET bytes, and creates an ephemeral Ed25519 signature for the local receipt.
The ephemeral key is reported only in the staged receipt and is not a release
trust key. This local mode can therefore reach `ready: true` for a complete
mechanism test. Production still requires a release-owned signing key and a
public HTTPS download URL.

```sh
python apps/mao/verify_rustfs_publication.py build/mao/releases/0.1.0-rc.1
```

The harness removes its container and volume on completion. Add `--keep` when
debugging the local object store. This validates the S3-compatible publication
path only and does not represent a public S3/COS upload.

## Parent contract

Only use this build as a child of a trusted, user-authorized parent. It trusts the inherited pipes. It cannot authenticate an arbitrary parent, obtain OS privileges, switch the authorized target or manage enrollment. The MAO Web page owns the sharing indicator and revoke action. No credentials are required by the child.

Exchange one JSON object per line. Bind once with protocol `mao.crossdesk.local/1`, an opaque session identifier, a target reference, and allowed writer roles. The default Windows display bind rejects caller-supplied window identity and returns `mode: "display_inventory"`, `targetScope: "display"`, `windowTargets: false`, an opaque `displayRevision`, and a bounded display list. Each entry contains only its opaque `key`, label, physical or virtual kind, primary marker, and geometry. Managed VDD outputs use their CrossDesk target identity for the key, so a Windows `DISPLAYn` renumber during a physical hotplug does not recreate the virtual surface. `list_displays` returns the same inventory and revision. `create_virtual_display` accepts bounded `width` and `height` values on Windows, creates a session-owned CrossDesk virtual display, and returns the refreshed inventory. `destroy_virtual_display` accepts a matching virtual display key and revision, releases the VDD owned by this Host session, and returns the refreshed inventory. Physical displays cannot be destroyed through this operation. `preview_display` accepts a display key and matching revision, returns read-only BGRX32 pixels with `mode: "display_preview"` and `readonly: true`, and never grants an input writer. MAO Web polls this preview about every 500 ms for a dynamic read-only view. During a physical hotplug, the Host reasserts an inactive but still-owned VDD path from its PnP identity before publishing a laptop-only inventory. `select_display` or `attach_display` accepts the same key and revision, then returns `mode: "watch"` for the selected display. In display mode the parent never supplies or receives an HWND, PID, process title, or window inventory. Stopping and resuming desktop control are handled by the MAO Web page. The legacy window fixture source is test-only and is never packaged for distribution. Each subsequent request carries session, target and epoch. Capture returns display pixels in top-down BGRX32 and a frame number. A preview is not an authorization to send input.

The shared library accepts `pause` on the inventory handle after a read-only preview,
even when no display is selected. This releases the warm capture backend before
another handle attaches to the output. The caller must use the returned epoch
for subsequent requests. Capture and input still require a selected display.
On an interactive Windows runner, run `mao-crossdesk-library-smoke.exe --inventory`
to check this handoff gate without creating a display or sending input.

On Windows, a DXGI pause waits up to 200 ms for background cleanup before
allowing a fallback backend to start. A new DXGI backend cannot start until the old
duplication retires. Final destruction joins the cleanup worker before the
parent may unload the library. Run `xmake run dxgi_retirement_test` to exercise
the slow-stop and fallback paths with a mock backend and no display access.

On Windows, the inventory handle and its display surfaces share one physical
cursor boundary while virtual outputs are present. The physical cursor can
leave the Web projection during takeover. Web input uses a synthetic pointer
and never changes that boundary. Physical screens remain reachable together
when their combined rectangle excludes all virtual outputs. If a virtual
output lies between them, the boundary follows the current physical screen.
The last user releases the boundary unless another application has taken it
over. The `windows_mouse_controller_safety_test` target exercises these cases
using a simulated cursor without moving the system pointer.

The independent Windows pointer maps Web coordinates to the selected display
and posts mouse messages to the window under that point. It does not inject
touch, activate windows, or move the system cursor. Drags keep their original
target until release. A physical hit inside both the selected output and the
window is valid even when the shell or app spans several monitors. Before
the first click, keyboard events can follow a delivered move after checking
that the same control is still at the hit point. After a click, keys go to
the validated control or its focused descendant at the point. A previously
focused sibling cannot receive those keys.
Missing or stale targets and rejected messages do not fall back to global
input. Applications that require foreground activation, raw input, or native
non-client gestures may not respond to window messages.

On Windows, controls with the double-click class style receive the matching
double-click message within the system distance and time thresholds. For a
taskbar or Start-menu left click, the DLL first looks for an actionable button
at that point on the selected output. If found, it rechecks the shell window,
monitor, bounds, automation ID and runtime ID on release. This display-bound
path is used for physical and virtual outputs alike. An application button
can expose only a scroll pattern. The DLL resolves its Shell app ID through
AppsFolder or verifies a running local executable in the same Windows logon.
When a verified local image is available, it requests a fresh process with
the selected monitor's work-area position, observes the new window and
confirms its monitor. Packaged apps without a local image use
AppUserModelId identity matching. Other actionable buttons use Invoke or
Toggle.
A failed virtual taskbar lookup cannot fall through to a second click.
Windows decides whether to show Start. A single-instance app may activate
a window it already owns.

The virtual display controller snapshots existing top-level windows before
a verified launch or context command. The capture loop checks for a single
new, visible app window on consecutive polls. A returned process ID must
also match the process creation time. Without a process ID, the controller
checks the application identity or an app menu's source thread or direct
child process. Explorer handles unrelated launches, so its children alone
cannot establish ownership. Its Display and Personalize commands have a
known Settings target. Unknown shell extensions keep their native placement.

For **Open in Terminal** on the virtual desktop, the DLL verifies Explorer
and its accessibility provider. It recognizes the extension verb, or an
exact supported Chinese or English label when Explorer assigns a temporary
numeric ID. It invokes the original item once and never executes its label.
A new Windows Terminal or Terminal Preview window must match both the
package family and the window class. A running process can create that
window. If the app only adds a tab, the existing window stays where it was.
After an asynchronous move, the log distinguishes a queued request from
a confirmed position or an unconfirmed timeout.

Placement skips existing windows, ambiguous matches and active drags. It
prefers an unoccupied area of the selected display's work area and never
requests focus. A new click, control handoff, changed topology or timeout
cancels the observation. A native app can show briefly at its own initial
position or override placement. No global pointer action or display mode
change is needed. The log records placement outcomes without app IDs or
window titles.

For a WinUI or classic popup, the DLL searches the raw accessibility tree
of the popup under the virtual pointer. It can expand nested menu items
on hover or click, including submenus in a separate window. Hover never
invokes a leaf. A click rechecks the monitor, owner, process, thread, item
bounds and runtime ID before executing one available action. Menu positions
and transient command numbers never determine which program to launch.

The keyboard follows the visible menu opened at the context click or the
related submenu at the current pointer. WinUI can send its keys through
a focused input site belonging to the popup owner on the same thread.
When a command closes a menu, a late key release cannot reach the editor
underneath. Applications still need to expose usable accessibility patterns
or handle local window messages.

Run `xmake run taskbar_action_test` for simulated button and menu routing. To verify
discovery on a live virtual output, pass `--probe DISPLAYn x y` to the built
test binary with the actual device label and a button's physical screen
coordinates. Use `--probe-menu DISPLAYn x y` for a visible menu item and
its keyboard destination. Both probes cancel before activation.
The `windows_mouse_controller_safety_test` target covers spanning-window
geometry, hover, click targeting, drag and stale-window rejection.

On Windows, run `xmake run shell_launch_test` and `xmake run virtual_launch_test`
for dispatch validation, process attribution, exclusion of existing windows
and layout checks. Run `bun apps/mao/verify_windows_combo.ts <dll> <mcu-runtime.json>`
to compare the linked provider order and all seven embedded resource hashes
with their descriptors and the model receipt. These checks run before
packaging and require no desktop. They do not exercise inference.

For an interactive check, use a multi-instance test app with a stationary
physical-display reference window. From MAO's virtual display, click its
secondary taskbar button, then create a same-process window and a child
process from its context menu. Confirm each new window is visible in the
virtual work area and the original window retains its bounds. End control
and confirm the same virtual display remains viewable.

Repeat the taskbar launch in the opposite order. Open the application on the
virtual display first, select the physical display surface, and launch it
from the physical taskbar. Confirm the new window is on the physical monitor
and the virtual window remains in the virtual work area. Record applications
that only expose a single existing window separately because Windows may
activate that window instead of creating another instance.

Repeat with the real desktop **Open in Terminal** command before and after
a Terminal window exists. Check the projection and run the built
`virtual_launch_test.exe --probe-terminal DISPLAYn x y` with a physical pixel
inside the visible window on that virtual display. The probe verifies its
identity and bounds without reading terminal contents or sending input.
Compare the first window's geometry before and after the second launch.
Record a tab-only result separately from a successful new-window test.

The Windows DLL advertises `displayEvents: true` in its bind reply. Clients
must check the capability before allowing virtual-display input. The DLL
posts `WM_KEYDOWN`, `WM_KEYUP` and committed UTF-16 `WM_CHAR` messages
without changing the system keyboard state. Global shortcuts and controls
that depend on physical modifier state are unsupported. A rejected event
returns `input_target_unavailable` after consuming its sequence number and
leaves the lease and display available. A partially delivered text packet
returns `effect_unknown` and revokes the session. Never retry it automatically.
The headless library smoke test uses simulated destinations to check key
pairing, text, rejected delivery, and target changes.

The bind object may include an optional `applications` object for the host-side
application MCP broker. Each key is a registered application identifier and
each value contains `revision`, `generation` and a bounded `tools` array. A
tool contains `name`, `inputSchema`, and optional `description` and `effect`.
`application.catalog` returns only this registered catalog. The host rejects
unknown applications and tools, stale revisions or generations, oversized
inputs, and calls while a desktop writer is active. A trusted embedding can
call `InstallMaoApplicationProvider` before starting the host loop to install
the C++ application-provider callback for registered tools. The
standalone release host has no external URL, TCP, shell, or subprocess
fallback. Without an installed provider, catalog discovery succeeds and calls
fail closed with `application_provider_unavailable`.

Grant one writer against a fresh frame. The grant changes epoch and requires a fresh capture before input. Number heartbeat and input commands consecutively from one. Input contains a CrossDesk RemoteAction packet with normalized coordinates, a virtual key or committed text. A delivery acknowledgement does not certify an application effect. Pause drops the writer and releases held input before returning. Expiration after five seconds also releases input. Revoke ends the process. The parent must not retry an uncertain input and must not auto-resume after a disconnect.

### Read-only capture of a Windows application

The Windows library and pipe host accept an explicit private bind from the
trusted local parent after it authorizes a specific window. Supply the usual
`op: "bind"`, protocol, session and target plus `targetScope: "window"`,
`readonly: true`, optional `structure: true` and a `window` object containing
the numeric `hwnd`, numeric `pid` and `created` as the exact decimal process
creation FILETIME string. Never accept the identity from Web, relay or agents.
The DLL's first request repeats the identical bind. Only visible, non-minimized,
same-session top-level client windows compatible with PrintWindow are supported.
Protected or GPU-rendered windows can yield unavailable or blank content.
Coordinates use physical client pixels and the thread DPI context is restored.
The host supports JSON `capture`, `pause` (epoch fence) and `revoke` only.
There is no display fallback, retarget, writer grant, input or application broker.

The host checks the original process, UI thread and a per-host window property on each capture. Losing the property invalidates the target even when Windows reuses its handle in the same thread. A per-session Windows kernel object reserves the actual window for one host. A second host targeting it receives `window_in_use`, even under another Machine alias. Share the first host connection for additional viewers. After it exits, a new binding starts in watch mode. A malicious application in the same user context is outside this guarantee.

With agent sharing authorized, an explicit capture request with `structure: true` includes up to 256 visible, in-bounds child controls. The response contains a coarse role, client bounds and enabled flag. The collector skips password edits and reads no captions, values or handles into the response. The authorized pixel stream can still contain private content. A control rectangle alone grants no input authority.

### Windows fixture input (test builds only)

For a reviewed application configuration recipe, also request `checkboxes: true`. Eligible native Windows auto-checkboxes then report `role: "checkbox"` and a boolean `checked` state. The host only reads direct children in the original process and UI thread. Ordinary captures omit this state.

An authorized agent may send `enable_checkbox` with the observed `box`, current frame, epoch and next sequence number. The host checks the original control identity, geometry, enabled state and unchecked value again, sends one targeted click and reads the state back. This command cannot toggle an enabled setting off. Verify the setting with another capture and independently verify the application MCP identity before resuming work. An uncertain delivery revokes control. Never repeat it blindly.

On macOS and Linux the host captures the selected local display and routes normalized mouse, keyboard and committed text input through the platform backend. A display index can be supplied in the bind object as `display`; index zero is the default. The bind reply declares `targetScope=display` and `windowTargets=false`, and rejects a caller-supplied window identity with `window_selection_unsupported`. macOS requires Screen Recording and Accessibility permissions. Linux follows the available X11, Wayland portal and AT-SPI backend, so a missing permission or unavailable backend is reported as a stable error and does not fall back to a public listener.

The Windows adapter still covers compatible client windows only. The macOS and Linux adapters do not claim per-window capture or checkbox automation. None of the adapters implement remote transport. Do not distribute the test build as a signed release.
