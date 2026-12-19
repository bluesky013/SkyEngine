# platform Specification

## Purpose

Define SkyEngine's native OS platform abstraction across Windows, macOS, Linux, iOS, Android, and HarmonyOS: zero-SDL multi-window lifecycle, DPI/input/IME/hover-leave events, inactive vs non-blocking event pumping, monotonic clocks and counted worker synchronization, machine-local cache and `.pkg`-aware bundle filesystems, UIKit scene and Android `GameActivity` lifecycles, presentation-decoupled frame loops, and desktop child-process execution.

## Requirements

### Requirement: Native Desktop Windowing, Multi-Window Input & Hover-Leave Notifications

`Platform`, `NativeWindow`, and `NativeWindowManager` SHALL implement multi-window lifecycle, native RHI surface handles (`HWND` on Windows, `CAMetalLayer` on macOS for Metal and MoltenVK), per-display `GetDpiScale()` (`backingScaleFactor`/per-monitor DPI), title/geometry/cursor control, clipboard text, and desktop `RevealInFileExplorer` (no-op on mobile) directly on native OS APIs (Win32, Cocoa, X11) with zero SDL dependency. Window and input adapters SHALL broadcast `IWindowEvent` (`OnWindowResize`, `OnWindowClose` before destruction; closing main window quits while secondary windows do not), `IKeyboardEvent` (`OnKeyDown`/`OnKeyUp`, committed-only `OnTextInput` with macOS `NSTextInputClient` CJK IME dropping marked text on blur, pixel-to-point candidate rects, and Command-chord suppression), and `IMouseEvent` (framebuffer pixel coordinates, fractional trackpad/wheel delta with 120-unit discrete steps, and default-empty `OnMouseLeave(WindowID)` for Win32/Cocoa/X11 normal client departure without fabricating coords, altering capture/buttons, firing on X11 grab/child crossings, or accessing destroyed native responders).

#### Scenario: Native multi-window DPI, IME anchor conversion, and non-disruptive hover-leave

- **WHEN** a Retina Cocoa or Win32 window moves displays, receives fractional scrolling and IME input, or an uncaptured pointer exits the client view (or a retained native view fires after C++ window teardown)
- **THEN** `GetDpiScale()` updates dynamically, pixel coordinates and IME anchors match framebuffer space, `IMouseEvent::OnMouseLeave(WindowID)` fires without disturbing drag/capture state, and destroyed owners make delayed native callbacks inert

### Requirement: Portable Event Pumping, Monotonic Clock, Worker Semaphore & Cache Path

`PlatformBase::PollEvent` SHALL honor `EventPollMode::WAIT_IF_INACTIVE` (waiting with bounded service latency when all frame-producing windows are inactive while continuing native events, timers, restore, and cross-thread quit wakeups) and `EventPollMode::NON_BLOCKING` (draining queued events immediately without waiting). Every platform SHALL provide a nonzero monotonic clock frequency with per-instance precision-preserving frame delta subtraction, and Android worker synchronization SHALL provide a blocking counted semaphore retaining permits and draining queued closures before teardown. `Platform::GetCachePath()` SHALL return a writable, machine-local, non-roaming cache root distinct from user config and iCloud documents (`FOLDERID_LocalAppData\SkyEngine\Cache` on Windows, `NSCachesDirectory/SkyEngine` on macOS/iOS, `$XDG_CACHE_HOME/SkyEngine` or `$HOME/.cache/SkyEngine` on Linux, `<GetInternalPath()>/cache` on Android/HarmonyOS/fallback).

#### Scenario: Inactive Cocoa wait vs non-blocking drain, monotonic delta, and machine-local cache root

- **WHEN** all macOS windows minimize under `WAIT_IF_INACTIVE`, `NON_BLOCKING` drains shutdown events, variable 30/120 Hz frames run, or `GetCachePath()` is queried across desktop and mobile platforms
- **THEN** minimized polling sleeps until native work/restore/quit arrives, `NON_BLOCKING` returns immediately, frame deltas track true elapsed time, and `GetCachePath()` resolves to local non-roaming/OS-purgeable cache roots

### Requirement: UIKit Scene-Based Lifecycle, Native Text Dialogs & Apple Framework Linkage

iOS launchers and native regression hosts SHALL declare a launch screen and single application scene managed via `UIWindowSceneDelegate`, binding `NativeWindow` to the explicitly connected `UIWindowScene`, deriving geometry from scene UI, filtering lifecycle callbacks strictly by connected scene identity, preserving `WindowID` and once-per-process `GameApplication` across scene disconnect/reconnect (emitting handle loss/replacement notifications and resetting the frame epoch to exclude disconnected time), and stopping the display link on explicit exit. UIKit native text input dialogs (single-line/multiline/password) SHALL enforce committed Unicode scalar limits, exclude marked text from `CHANGED`, guarantee exactly one terminal event per accepted request on the owner thread (including main-window/scene teardown), and ignore stale controller callbacks. The `Framework` iOS target SHALL declare its Apple system frameworks (including `CoreGraphics`), and the UIKit native regression fixture SHALL build production `Core`/`Framework` targets with pinned SDK/arch-matched dependencies.

#### Scenario: UIKit scene reconnect, foreign-scene filtering, and single-terminal text dialog ownership

- **WHEN** a connected `UIWindowScene` disconnects and reconnects, a foreign scene posts lifecycle events, or an active UIKit text dialog commits IME text at the scalar limit or closes during teardown
- **THEN** foreign scene callbacks are ignored, `WindowID` and `GameApplication` survive reconnect with fresh frame timing, and every dialog request emits exactly one terminal event without stale callback interference

### Requirement: Android GameActivity Lifecycle, System Back Policy & Teardown Event Drain

Official `GameActivity` SHALL be the sole Android native Activity lifecycle owner, completing previous `NativeCode`, application teardown, and shared text-input ownership before replacement initialization and rejecting obsolete Activity callbacks without private wrappers. Android Back (tracked uncanceled legacy key-up and API 33+ callback unregistered on destroy) SHALL forward to the standard Back dispatcher and preserve OS background-vs-finish Activity policy (never forcing finish/kill on background). Explicit exit or failed initialization SHALL request finish and run `Shutdown` at most once while retaining live callback owners through native `DESTROY`. Polling SHALL use `WAIT` while paused/backgrounded (excluding background time on resume), `NON_BLOCKING` while renderer shutdown drains to `STOPPED` (consuming internal CPU completions without false-empty public polls before queued terminal events), and `WAIT(-1)` after shutdown until `DESTROY`. Same-process Activity recreation SHALL reuse process metadata and resident DLLs without clearing `Environment`. Mobile touch input SHALL use framebuffer pixels, track one primary contact, release on cancel/inactivity, and emit only committed UTF-8 soft-keyboard text.

#### Scenario: Android Back policy, NON_BLOCKING renderer teardown drain, and clean Activity replacement

- **WHEN** system Back backgrounds an Activity, an explicit exit drains renderer shutdown with internal completions ahead of a terminal event, or clear-task launches a replacement Activity during teardown
- **THEN** backgrounding pauses updates without forcing shutdown, `NON_BLOCKING` polling observes the terminal renderer event before final `WAIT(-1)` through `DESTROY`, and replacement initializes cleanly while reusing resident metadata

### Requirement: Package-Aware Bundle Filesystem, Config Precedence & Presentation-Decoupled Loop

`Platform::GetBundleFileSystem()` SHALL return a cached read-only `PackageFileSystem` whenever `resource.meta` or `shader.meta` exists at the platform bundle root (failing startup cleanly if a present manifest or volume is invalid) and the native bundle filesystem otherwise. Startup configuration SHALL prefer writable/project config over read-only packaged config (Android reading `configs/modules_game.json` directly from APK assets), failed initialization SHALL never start the tick loop, and unsupported mobile shell commands SHALL return explicit failure. Applications SHALL tick the active `World` before scene extraction even when renderer submission is `BUSY`, preserve logical camera projection so frame composition applies surface output transforms (such as rotated Android Vulkan surfaces) exactly once, and manage launcher scene sessions through single-owner host/generation tokens delivering `EntityDestroyed` and waiting for prior generation retirement on replacement.

#### Scenario: Package bundle mounting, config precedence, and simulation under renderer backpressure

- **WHEN** a packaged launcher starts beside `resource.meta`/`resourceNNN.pkg` (or fresh APK assets), or a rotated mobile surface experiences renderer `BUSY` backpressure
- **THEN** `GetBundleFileSystem()` serves validated `.pkg` volumes while preferring writable project configs, simulation continues ticking while pending render packets remain immutable, and output rotation applies exactly once

### Requirement: Headless Linux Backend & Native Desktop Child-Process Execution

The Linux backend (`PlatformType::Linux`) SHALL initialize headlessly without a display, derive internal/bundle paths from the running executable, and support environment lookup so `Core`, `Framework`, and stateless batch `AssetTool` execute deterministically on Linux. `IProcess` SHALL spawn child processes directly with explicit argument vector, environment, and working directory without a shell on Windows (Win32) and macOS/Linux (shared portable POSIX `posix_spawn`, `pipe`+`fcntl`, `waitpid`, `kill`, async-signal-safe `fork`+`exec` fallback if used), providing piped stdin/stdout/stderr handling partial I/O, wait with timeout, full process-group tree kill on teardown, fast failure on missing executables, and explicit unsupported errors on mobile (Android/iOS).

#### Scenario: Headless Linux AssetTool startup and portable desktop IProcess lifecycle

- **WHEN** Linux initializes without a display, or a desktop host spawns a child via `IProcess` with piped stdio, timeout waits, and kills a child with descendants (or requests `IProcess` on mobile)
- **THEN** Linux resolves executable-relative paths headlessly, desktop pipes transfer exact bytes and terminate the entire child process group on kill, and mobile platforms fail immediately with an explicit unsupported error
