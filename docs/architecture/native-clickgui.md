# Native ClickGUI, standalone harness, and companion overlay

## Status

The native subsystem includes a backend-neutral UI model, a Windows standalone
renderer harness, and a separate companion-overlay mode. The standalone
harness keeps its ordinary Win32/DXGI swap chain and remains usable by itself.
Aqua launch starts the same executable in companion mode only after Windows
has activated Minecraft and the launcher has found its process.

The companion is a distinct topmost Win32 window targeted to the verified
Minecraft process's visible client window. It uses a DirectComposition
composition swap chain with premultiplied alpha; it does not acquire or hook
Minecraft's swap chain and does not run inside or modify the game process.
The launcher passes the process's Windows-reported main-window handle when
available. The companion validates that handle against the exact game PID and
visible top-level window requirements before use; PID-scoped enumeration is the
bounded fallback. Startup reports success only after it verifies both process
image paths and creates the composition renderer. While Minecraft or the
overlay is foreground, the host polls the configured menu key without consuming
Minecraft input.

While the ClickGUI is closed, the host uses a layered window with
`WS_EX_TRANSPARENT` and full window opacity so mouse input passes through to
Minecraft while the premultiplied-alpha HUD remains visible. Opening the GUI
removes the click-through/no-activate styles so its controls receive input.
Escape and the close button restore those styles and return focus to Minecraft;
the visual close fade continues without intercepting input.

The game process remains an ordinary Windows GDK activation. The companion
tracks client bounds and visibility, suspends rendering when Minecraft is
minimized or not foreground, and exits when either Minecraft or the launcher
exits. It is not expected to render over exclusive-fullscreen presentation;
borderless/fullscreen transitions and click-through behavior require manual
verification on the target game build.

The companion reads process CPU time and memory through documented Windows
process APIs, derives session age from the validated Minecraft process creation
time, and reads system power status through `GetSystemPowerStatus`. These
measurements run in the separate Aqua companion and do not read Minecraft
memory. Clock data is local Windows time. For keystrokes, CPS, and mouse
buttons, the companion attempts non-swallowing low-level keyboard and mouse
hooks. They accept only the displayed movement/modifier keys and button
transitions while Minecraft is foreground, ignore injected events, do not store
typed text, and clear state on focus loss. Hook installation failure is shown
as unavailable. These OS-level hooks can trigger antivirus/security-software
warnings and have not yet been verified in a live Minecraft session. FPS
reports unavailable until Minecraft present-event telemetry exists; there is
not yet a telemetry helper or ETW/PDH IPC path. DirectComposition startup tests
do not establish that the overlay is visually composited over Minecraft on
every driver or display mode.

The supplied Aqua logo and two grain textures are registered as optional UI
resources. The approved logo is drawn with aspect-preserving contain fit; if it
is unavailable, the interface falls back to the ordinary `Aqua` text label.
Grain is optional, uses a tile draw request, defaults to disabled, and can be
enabled up to 10%. The default panel is opaque black; user-selected opacity can
intentionally reveal the game beneath it. Controls remain native-drawn rather
than relying on decorative raster assets.

## Boundaries

- `native/Modules/include/aqua/module_registry.hpp` contains typed module and
  setting descriptors plus validation, mutation, and reset operations. The
  harness supplies its own module implementations; these do not invoke game
  behavior.
- `native/Input/include/aqua/input_event.hpp` defines normalized input events.
  `native/Input/include/aqua/input_state.hpp` tracks key and mouse transitions
  independently and prevents repeated down messages from becoming new presses.
  Focus/capture loss clears held states.
  `ClickGui::handle_event` returns whether the open UI consumed the event. The
  standalone harness routes input from its own window. Companion mode receives
  input only while its menu is open and owns focus; it does not synthesize or
  forward gameplay input.
- `native/Renderer/include/aqua/clickgui.hpp` defines the UI model and abstract
  `Canvas`. A future renderer supplies text, clipping, primitive drawing, and
  optional image/icon drawing. Text requests use the installed `Inter`
  family; no font files are bundled. Module logic is not implemented in the
  renderer.
- `native/Renderer/include/aqua/resource_catalog.hpp` defines stable IDs and
  relative resource metadata. The Windows renderer loads PNG and SVG resources
  from the packaged resource root and releases them at shutdown. Every current
  asset is optional, so load failures do not block the interface.
- `HudStudio` is separate from module browsing. Its element registry stores
  normalized positions and measurement-derived dimensions, per-widget padding,
  scale, visibility, and defaults. Drag, resize, snapping, selection, and reset
  operations do not require a graphics backend.

The top navigation contains Modules, HUD Editor, Profiles, and Settings.
Modules uses an icon sidebar, a two-column module-card grid, and a right-side
settings drawer opened from a card. Active navigation and categories use the
accent underline; the default UI uses black surfaces, one shared corner radius,
and one accent color.
Panel open/close, module toggles, tab underline, drawer, and card hover transitions
are time-based. The interface animation switch and Windows reduced-motion
preference disable these transitions.
Search matches registered module IDs, names, and descriptions; category filters
are derived only from registered module descriptors. Release builds currently
show ten modules: FPS, CPU Usage, Memory Usage, Session Timer, Keystrokes, CPS,
Mouse Buttons, Clock, Battery & Power, and Aqua Watermark. CPU, memory, and session age query
the validated Minecraft process out of process; Battery & Power reads Windows
power status. FPS reports `n/a` because the native companion does not yet
collect Minecraft ETW present events. Registered entries marked not implemented
are omitted from module browsing; preview-only entries remain listed but cannot
be enabled.
Global UI settings and configuration persistence are functional in the harness.
The Settings page separates appearance from interface controls; accent, panel,
and text palettes preview immediately, alongside opacity, corner, border, and
grain controls. Blur is not offered because the companion cannot sample the
Minecraft frame. Named `.aqua-profile` files can be saved and loaded through
Windows file dialogs with Ctrl+Shift+S and Ctrl+Shift+O; profile files use the
validated versioned config format, not JSON. Version 4 persists theme tokens
and widget colors while migrating version 1 through 3 profiles and preserving
custom values.

Setting descriptors support toggles, bounded numeric sliders with text entry,
dropdown options, keybind capture, and a small palette-based color selector.
Each HUD module has independent foreground and background colors, opacity, and
horizontal and vertical padding settings, saved through the existing validated
configuration store. Planned settings cannot be mutated. Invalid values return
a structured error that the settings view can display. Color selection is
intentionally palette-based, not a full RGBA/hex color-picker implementation.

## HUD Studio behavior contract

HUD element `x` and `y` are normalized to the runtime viewport. Width and height
are refreshed from cached DirectWrite text metrics plus each widget's padding
and border; the position is clamped after text or viewport changes. The editor
scales those same measured bounds into an aspect-correct viewport preview,
letterboxed inside the editor when necessary. Selecting and dragging an
element updates its position; resizable elements can be resized from their
lower-right handle or scaled with the wheel. Positions snap to canvas edges and
center lines using an eight-pixel threshold, and the corresponding guide is
visible during the drag. The side panel exposes position and scale values,
anchor cycling, lock/unlock, enabled and visible state, reset-position, and
reset-all operations. Its element list can select hidden or locked elements so
they can be shown or adjusted again.

The editor uses registered layout elements and host telemetry; it labels the
preview as local to Aqua. Companion mode does not read Minecraft state or claim
that host input/session values are game telemetry. The HUD Studio remains a
top-level screen and is not mixed into ordinary module browsing.

## Rendering and performance

The UI model writes through the `Canvas` contract; the Windows backend caches
DirectWrite layouts and their measured width, height, and baseline, plus
brushes, PNG textures, and SVG documents. Width-constrained layouts support
long widget labels without per-frame text-layout allocation. It uses no blur
pass or decorative surface shadows/highlights; grain is optional. Open and
close transitions use a short delta-time ease, tab selection uses a moving
underline, and Windows reduced-motion settings disable transitions. The
harness recreates renderer resources on DXGI device removal/reset and performs
no game-thread work. UI transitions clamp large frame deltas. The standalone harness has optional
VSync and an FPS cap; the old extra 8 ms post-Present wait was removed. Frame
pacing does not feed the Minecraft FPS widget. The standalone harness renders its own window and is not a
Minecraft rendering backend.

The logical panel is clamped to the viewport and accepts a user scale. Native
UI tests verify generated geometry and dynamic widget bounds at 1280x720,
1920x1080, and 2560x1440. Windows renderer tests verify DirectWrite dimensions,
baseline reporting, and wrapping; harness tests cover telemetry labels,
padding persistence, configuration round-trips, and transactional rejection of
invalid config. They do not establish Minecraft rendering or game compatibility.

## Process and lifecycle boundaries

- **Launcher:** Tauri/React/Rust starts the verified GDK package through the
  existing Windows activation entry. Vanilla mode does not start the overlay.
- **Game:** Minecraft runs as its own Windows process. The overlay checks the
  process image against the executable path returned by the existing GDK
  validator, then enumerates top-level windows owned by that PID.
- **Standalone harness:** running `aqua_ui_harness.exe` without arguments
  creates the existing independent harness window.
- **Companion overlay:** `--overlay` starts the same UI and Canvas in a
  separate transparent window. It uses a named per-PID mutex, a bounded
  30-second game-window wait, a launcher/game process lifetime monitor, and a
  ready/error line protocol with the Tauri launcher.
- **Future in-process integration:** none is implemented. Any future route
  would require a separately authorized and technically verified design; the
  companion window is not an injected DLL or a substitute for one.

## Verification gates

Windows CTest covers process-image matching, PID-owned window discovery,
window movement/resizing, DirectComposition initialization on a layered
window, transparent-frame submission, and renderer shutdown. It does not
simulate Minecraft focus, Right Shift delivery, click-through over a different
process, exclusive fullscreen, or game-exit behavior. These require the manual
GDK acceptance test documented in the technical audit. The latest installed-
game attempt reached the native attachment handshake before the layered-window
change; the updated host and HWND validation build, but visual click-through/
input behavior has not yet been confirmed in-game.

## Standalone harness

Build and run on Windows with a Visual Studio C++23 toolchain and CMake:

```powershell
cmake -S native -B native\build-overlay -DBUILD_TESTING=ON
cmake --build native\build-overlay --config Debug
ctest --test-dir native\build-overlay -C Debug --output-on-failure
.\native\dist\aqua_ui_harness.exe
```

The harness opens with the FPS status slot, session timer, keystrokes, local
clock, and watermark enabled. Right Shift
opens or closes the ClickGUI; Escape closes it or backs out of nested screens.
Mouse and keyboard events are handled by the harness window. Default
configuration is stored in `%LOCALAPPDATA%\AquaBedrock\standalone-harness.cfg`;
profiles are saved under its `profiles` subdirectory by default and revalidated
when loaded. Resource load failures are logged and fall back to text and native
drawn controls.

The launcher builds the companion executable before Tauri development/build
and bundles `native\dist` as a resource directory. Select **Launch Aqua** to
activate Minecraft through the existing GDK route and then start the companion.
**Launch Vanilla** never starts it. Right Shift opens the menu while Minecraft
is focused; closing the menu returns focus to Minecraft. A startup failure is
reported as an overlay error without converting a successful game launch into
a failed Minecraft launch.

## Emote conversion and wheel

The launcher bundles the source files in `Media/Emotes` and offers
**Build & install emote pack** in Settings. Its Rust converter reads each
`.emotecraft` file independently, writes Bedrock animation JSON and metadata,
packages the generated resource pack, and passes it to the existing pack
importer. Conversion failures are listed without stopping other files.
Importing does not activate the pack; enable it from the launcher's Add-ons
library before expecting Minecraft to load it.

The inspected source directory contains seven files. The converter currently
supports version 8 named-bone layout 2: the real-file test and full-directory
conversion produce three animations, while four other layout variants are
reported as unsupported. No `emotecraft2bedrock.py` reference file was present
in the workspace. The default rotation signs, position signs, scale, and
easing-ID mapping are configurable in
`%LOCALAPPDATA%\\AquaBedrock\\emotes\\conversion-config.json`; their visual
correctness has not been verified in Bedrock.

The first successfully converted emote alphabetically is marked as free unless
`freeEmoteId` is configured. Until purchases exist, every successfully
converted emote appears in the wheel; legacy entitlement flags and local
entitlement files do not lock entries.

The companion reads the generated catalog and copied icon files
from the same `emotes` directory. The wheel defaults to **U**, can be rebound
in native ClickGUI Settings, and supports hold-to-open/release-to-select or
press-to-toggle. It pages with the mouse wheel and accepts optional number-key
selection. Converted bone keyframes drive a small rig preview; the embedded
emote icon is used if a preview has no usable keyframes. This preview is local
UI only and does not animate the Minecraft player.

No game-side animation trigger, Bedrock animation API, or authorized in-game
component exists in this project. The `EmoteTrigger` boundary therefore uses
an explicit unsupported implementation: selecting an emote reports that
playback is unavailable and does not pretend to trigger it. Actual playback
requires a supported game-side component or official API; no injection or
hook was added.

## Registered UI assets

The resource root is the directory containing `branding/`, `textures/`, and
`icons/`; CMake copies it beside the standalone harness executable.

| Resource | Path relative to resource root | Format | Use |
|---|---|---|---|
| Aqua logo | `branding/logo.png` | PNG, 1920×1920 | Navigation branding; optional, contain-fit |
| Grain | `textures/aqua-grain.png` | PNG, 1024×1024 | Optional tiled panel texture |
| Soft grain | `textures/aqua-grain-soft.png` | PNG, 1024×1024 | Default optional tiled panel texture |
| Navigation icons | `icons/nav-*.svg` | SVG | Modules, HUD Editor, Profiles, Settings |
| Category icons | `icons/cat-*.svg` | SVG | Utility, Info, Input, Interface |
| Module icons | `icons/module-*.svg` | SVG | Module cards and categories |
| Control icons | `icons/control-*.svg` | SVG | Search, close, dropdown, reset, keybind, palette, visibility |

SVG icons are original Aqua assets. Switches, sliders, cards, buttons, and
backgrounds continue to use native draw primitives; no extra PNGs or font files
are required.
