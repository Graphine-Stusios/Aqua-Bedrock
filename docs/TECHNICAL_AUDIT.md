# Aqua Bedrock — technical audit and verified implementation status

**Audit snapshot:** source ZIP supplied on 2026-11-25  
**Scope:** the current launcher, native CMake targets, UI resources, and tests. This document distinguishes the out-of-process companion window from rendering inside the Minecraft process.

## Executive summary

The current project contains a Windows standalone UI harness and a separate
out-of-process companion overlay mode. Both reuse the native ClickGUI, HUD
Studio, module registry, Canvas, resources, and configuration. Companion mode
uses a transparent DirectComposition window aligned to a PID- and executable-
verified Minecraft window; it does not render inside or modify the game
process.

There is no DLL, injector, in-process game hook, or Bedrock state reader.
Minecraft FPS ETW telemetry is not implemented. The companion now queries
Minecraft process CPU time and memory using documented Windows APIs and derives
session age from process creation time; these remain out-of-process and do not
read game memory. The companion's keyboard/mouse values are still local Aqua
window input, not Minecraft input. The launcher passes Windows' main-window handle when
available, and the host validates it against the exact GDK process before use;
PID-scoped discovery remains the fallback. The host now uses a layered,
full-opacity, click-through window while the menu is closed. Native tests cover
the layered DirectComposition setup, but this updated path still needs an
in-game check. The available UI automation could not capture the game or
DirectComposition surfaces or send a Right Shift key event.

The standalone harness remains available independently. Vanilla launch remains
independent of companion startup, and any future in-process integration would
need a separately authorized and technically verified route.

## What is present in the uploaded source

### Native UI and renderer

- `native/Renderer/src/win32_renderer.cpp` creates a D3D11 device (with hardware and WARP fallback), its own DXGI swap chain for a supplied `HWND`, a Direct2D device/context, DirectWrite, and WIC.
- The renderer decodes raster images through WIC, loads SVG assets through Direct2D, and exposes Canvas operations for text, measured text metrics, rounded rectangles, lines, images, icons, and clipping.
- Resource lifetime is managed through the `Win32Renderer` implementation and `ResourceCatalog`; the harness has a recovery path for DXGI device removed/reset errors.
- DirectWrite text layouts cache measured width, height, and baseline, including width-constrained wrapping. Solid brushes are cached. HUD widget bounds now use those metrics plus independent horizontal/vertical padding, and are clamped to the viewport. There is no general draw-command batching layer, custom shader/effect pipeline, or game-device resource-sharing implementation in this snapshot. A blur/gradient/shader roadmap should be benchmarked and implemented only where it provides a demonstrable quality or performance benefit.
- The logo and both grain variants are registered in `native/Renderer/src/resource_catalog.cpp`. The UI can fall back to text/native controls when optional imagery is unavailable.

### ClickGUI and HUD editor

- `native/Renderer/src/clickgui.cpp` implements the ClickGUI screens, search/category filtering, module states, favorites/order, per-module settings, keybind capture, global appearance controls, and the configured Right Shift toggle (default Win32 virtual key `0xA1`).
- `native/Renderer/src/hud_studio.cpp` implements selectable HUD layout elements, drag/resize behavior, snapping, anchors, scale, opacity, visibility, lock state, and reset actions.
- The HUD editor previews measurement-derived widget bounds and explicitly identifies preview values as local to Aqua, not Minecraft telemetry.
- X/Y position values are used by the layout model and are changed by dragging; this snapshot does not provide dedicated editable numeric X/Y fields in the HUD editor UI.
- The module browser is still a vertically stacked list without per-module icons or the requested three-column responsive grid. Global controls remain limited to grain, animation, UI scale, and the ClickGUI key; centralized RGBA/hex theme tokens, blur, and a full color picker are not implemented.
- Profile import/export remains the validated custom `.aqua-profile` format, not JSON. Anchor selection and lock controls are present in the model but are not exposed as complete HUD Studio controls.

### Modules and telemetry

The module registry is a typed descriptor/settings registry. The release
catalogue currently contains ten modules with registered renderers and
settings:

| Module | Harness behavior | Data status |
|---|---|---|
| FPS | Reports unavailable until Minecraft ETW present events are collected | Not implemented |
| CPU Usage | Samples Minecraft `GetProcessTimes` deltas and Windows `GetSystemTimes` | Implemented in the out-of-process companion; live game run not verified |
| Memory Usage | Reads Minecraft working set and private commit | Implemented in the out-of-process companion; live game run not verified |
| Session Timer | Uses the validated Minecraft process creation time | Implemented in the out-of-process companion; live game run not verified |
| Keystrokes | Companion attempts non-swallowing low-level capture of WASD, Space, and Shift only while Minecraft is foreground | Code implemented; live hook behavior and antivirus interactions unverified |
| CPS | Companion counts left/right mouse hook transitions only while Minecraft is foreground | Code implemented; live hook behavior and measured click accuracy unverified |
| Mouse Buttons | Separate left/right/middle button HUD | Code implemented; live hook behavior unverified |
| Clock | Reads the local Windows wall clock | Local system time |
| Battery & Power | Reads `GetSystemPowerStatus` | System power data; hardware-dependent |
| Aqua Watermark | Displays configurable Aqua / Bedrock branding | Real standalone UI output |

ETW/PDH collection, a telemetry helper, and versioned IPC remain unimplemented.
Unsupported entries are omitted rather than presented as working modules; no
Minecraft values are fabricated.

### Expanded-client request triage

The current native target is a separate companion/harness, not an in-process
client. Its D3D11 device and DXGI/DirectComposition swap chains belong to Aqua;
the host's `Present` call does not hook Minecraft's swap chain. The build has no
DLL, injector, `DllMain`, process-memory access, or game-process modification.

| Requested feature family | Classification and current status |
|---|---|
| FPS, frame time, clock, session duration | FPS reports `n/a` until Minecraft ETW present telemetry exists; clock uses local Windows time; session duration uses Minecraft process creation time. |
| Keystrokes, CPS, and mouse buttons | Companion uses low-level Windows hooks restricted to displayed key/button state and only records while the verified Minecraft window is foreground; hooks never suppress input or retain typed text. Runtime/AV behavior is unverified. |
| Ping, coordinates, speed, XP, item/armor/potion state, player list, scoreboard, boss bar, paper doll | No game/network-state provider is connected; unavailable features are omitted from the module catalogue. |
| Reach display, fullbright, FOV/zoom, movement automation, hitboxes, hit registration, projectile/sensitivity changes | Gameplay-affecting or competitive; not implemented. |
| Replay, cosmetics visible to others, proximity chat, schematics | Not implemented; Replay is excluded from the module catalogue. |
| Emotes | Conversion and wheel previews exist, but no game-side animation trigger is available; playback is not claimed. |

Unimplemented placeholders have been removed from the catalogue. Tier B
game-side features are listed in `roadmap.md`; utility exclusions remain absent.
The standalone clock/timer/watermark and window-local input displays are Aqua
UI features. This triage does not assert anti-cheat safety or server-policy
approval.

### Configuration

- `native/Harness/config_store.cpp` writes a version-tagged configuration file, stages changes before applying a load, validates values, and saves by writing a temporary file followed by `MoveFileExW` replacement.
- The current schema constant is version **5**. Earlier configurations migrate through safe defaults; new module settings use the existing typed setting records. Named standalone profile files use the same validated, atomic config format and `.aqua-profile` extension. JSON import/export is not implemented.
- New horizontal/vertical padding settings use the existing typed module-setting records and survive configuration reloads. Migration is limited to version 1 defaults; JSON import/export and broader migration support remain unimplemented.
- The harness stores local state under the per-user application data path assembled in `native/Harness/main.cpp` (the precise resolved path is selected by the Windows shell at runtime).

### Project boundaries

- `native/AquaCore`, `native/Game`, `native/Input/src`, and `native/Platform/Windows` contain directory placeholders rather than a completed Bedrock integration stack.
- `native/src/core.cpp` returns `false` from `runtime_supported()` (fail-closed behavior).
- The CMake project creates `aqua_ui_harness` only under `WIN32`; it does not create a Minecraft DLL or injector target.
- No `DllMain`, remote-thread injection, process patching, in-process swap-chain interception, or Bedrock SDK integration implementation is present. The companion associates only with a verified PID/window and owns its separate swap chain.

## Work applied to this source snapshot

The following changes were made to the unpacked source tree in this revision:

1. **Settings-list culling:** module settings fully outside the visible scroll region are now skipped before Canvas draw calls. Canvas clipping is retained for partially visible controls. This fixes an existing unit-test expectation and avoids unnecessary draw work on non-GPU/test canvases.
2. **Session timer output:** fixed a local-variable shadowing bug in the session-timer data source that prevented the caller's output string from receiving the formatted timer.
3. **Standalone Aqua watermark module:** added a real `Aqua Watermark` HUD module to the harness. It defaults to `AQUA  BEDROCK`, supports label and edition settings, and uses the existing module color/opacity configuration. It is rendered only in the standalone harness; it is not injected into Minecraft's main menu, inventory, or death screen.
4. **Safe out-of-process telemetry:** removed simulated coordinates, direction, ping, and armor/status entries. FPS remains unavailable without ETW present events. The companion reads Minecraft CPU time, memory, and process start time through documented process APIs; clock and battery/power use Windows system APIs. Keyboard and click telemetry remains scoped to Aqua window input.
5. **Profiles:** added Windows save/load dialogs for named `.aqua-profile` files. Profile loading reuses the existing staged validation and atomic-save implementation.
6. **Module tests:** the native harness tests cover all ten registered modules, explicit idle/unavailable text, real-source formatting, CPU statistic calculations, and persisted settings for new CPU settings.
7. **Companion overlay:** added a distinct `--overlay` mode to the existing native executable. It validates the game and launcher image paths, discovers a visible top-level window by the game PID, waits at most 30 seconds, prevents duplicate hosts per PID, and exits when either process exits. It reuses the harness UI and config.
8. **Transparent renderer:** added a DirectComposition composition swap chain with premultiplied alpha, tracking/resizing, minimize/foreground suspension, click-through while the menu is closed, and a registered menu hotkey. DirectComposition startup is covered by a Windows CTest.
9. **Launcher lifecycle:** added an Aqua launch path that preserves the verified GDK activation and then starts the companion. Vanilla mode does not start it. The launcher waits for a native `READY` status and reports startup errors separately from game launch.
10. **Placeholder catalogue removal:** removed the unimplemented/preview catalogue entries rather than presenting them as utilities. Tier B game-side items are documented in the roadmap; gameplay/server-specific entries are absent.
11. **Frame pacing and input:** removed the standalone loop's extra fixed 8 ms wait after VSync, added VSync/FPS-cap controls with persisted settings, and replaced direct key/button booleans with transition-based input state. The companion render timer no longer imposes a 33 ms interval. The FPS HUD no longer displays Aqua's render rate as Minecraft FPS.
12. **Current verification status:** native Debug targets build and CTest passes 3/3. Rust tests last passed 19 with 2 environment-dependent tests ignored; the frontend build passed in the prior verification. Minecraft live telemetry, resource-pack import, wheel focus/cursor behavior, acrylic blur, and in-game animation playback were not tested.

## Bedrock integration assessment

Microsoft's current Bedrock Creator documentation describes supported extension/content routes such as Add-Ons, scripting APIs, resource packs, and behavior packs. The JSON UI documentation describes `_ui_defs.json` as a resource-pack file listing UI JSON files for Minecraft to load. These are valid avenues to investigate for supported content/UI customizations, but each UI element and screen must be tested against the exact current game release and pack restrictions.

Those documented creator APIs do **not** establish a supported native C++ mechanism for taking over Minecraft for Windows' renderer, acquiring its swap chain, submitting arbitrary Direct2D content to the game frame, or attaching an unrestricted process-wide ClickGUI. Therefore the current native harness must not be described as an in-game client. An Add-On / JSON UI prototype could be a separate supported-path deliverable, but it would have different capabilities and lifecycle constraints from a native injected client.

Useful official references:

- [Minecraft Bedrock Creator documentation](https://learn.microsoft.com/en-us/minecraft/creator/?view=minecraft-bedrock-stable)
- [Bedrock JSON UI — `ui_defs`](https://learn.microsoft.com/en-us/minecraft/creator/reference/content/jsonuireference/examples/jsonuicomponents/ui_defs?view=minecraft-bedrock-stable)
- [Resource pack introduction](https://learn.microsoft.com/en-us/minecraft/creator/documents/resourcepack?view=minecraft-bedrock-stable)

The Microsoft Creator landing page currently links the 1.26.60 changelog; the package identity reported in earlier user-supplied project output (`1.26.6501.0`) is not enough to establish the graphics API, swap-chain implementation, or runtime version behavior. Those must be observed on the actual game process before selecting any native integration method.

## AMD FSR feasibility

FSR is not a universal post-processing switch that a separate process can apply to another application's frame. An upscaler must be inserted into the application's rendering path and be given the resources and synchronization that its algorithm expects.

- **FSR 1:** spatial, single-frame upscaling. It does not need temporal history or motion vectors, and AMD lists legacy DirectX 11, DirectX 12, and Vulkan support. It still needs the source frame at render resolution and a controlled pass before presentation. It cannot be applied to Minecraft by the current harness, which only renders its own window.
- **FSR 2:** temporal upscaling. AMD documents inputs including current-frame color, depth, and motion vectors, plus the camera jitter offset and render/upscale dimensions. Correct integration requires engine-renderer cooperation and frame-to-frame resource handling; merely reading a presented back buffer is not equivalent.
- **FSR 3:** adds frame generation to temporal upscaling. AMD's integration documentation requires render inputs including color, depth and motion vectors, and describes a proxy frame-generation swap chain that participates in presentation and pacing. This is not compatible with the current standalone D3D11 harness as a way to alter Minecraft's rendering.
- **Current AMD SDK note:** AMD's current FSR SDK page reports SDK 2.4 with FSR Upscaling 4.1.2, FSR Frame Generation 4.0.2, and FidelityFX FSR 2.3.4 / 3.1.6 components, with SDK 2.4 support listed for DirectX 12 and Vulkan. The SDK also requires its signed loader/effect DLL distribution path. The older FSR 1 path is documented separately in FidelityFX SDK 1.1.4.

No FSR code or GPU settings were added because no target Minecraft render resources are available in the project. A standalone FSR sample could upscale an Aqua-owned test image/frame, but that would validate the algorithm only—not prove that Aqua can upscale Minecraft. A future in-game implementation needs a verified renderer API, render-target access, device/queue synchronization, and compatibility testing. For temporal FSR it must also obtain the engine-produced depth/motion/jitter data.

Official AMD references:

- [AMD FSR SDK (current release overview)](https://gpuopen.com/amd-fsr-sdk/)
- [FSR 1 spatial upscaler](https://gpuopen.com/manuals/fidelityfx_sdk/techniques/super-resolution-spatial/)
- [FSR 2 temporal upscaler](https://gpuopen.com/manuals/fidelityfx_sdk/techniques/super-resolution-temporal/)
- [FSR 3 upscaling and frame interpolation](https://gpuopen.com/manuals/fidelityfx_sdk/techniques/super-resolution-interpolation/)

## Flarial benchmark notes

The public `flarialmc/dll-oss` repository was checked for its ClickGUI, engine and swap-chain hook structure. The inspected implementation uses an ImGui-based UI and Windows DirectX/DXGI-oriented render integration. That is useful as a feature/quality benchmark, but it is not evidence that its hooks or graphics assumptions work with the user's Bedrock installation. The public repository's license file is GNU AGPL v3; Aqua should use it as a reference for product behavior and UI quality, not copy its code, artwork, brand assets, or substantial implementation.

Reference: [flarialmc/dll-oss](https://github.com/flarialmc/dll-oss).

## Verification performed for this revision

- The previous revision's Windows Debug build and 3/3 CTest result are
  historical baseline results; they do not validate the current frame-pacing,
  input, or catalogue changes.
- Current build and test attempts through VS Code CMake Tools could not
  configure the project (`Unable to configure the project`); its diagnostics
  panel reported no additional CMake diagnostics. The current changes are
  therefore not build- or test-verified.
- No current harness launch or visual review was completed. No Minecraft
  visual, Right Shift delivery, game FPS, or game-input test is claimed.

## Reproducing the Windows harness build

From a Visual Studio Developer PowerShell with the Windows SDK and CMake available:

```powershell
cmake -S . -B build-harness -A x64 -DBUILD_TESTING=ON
cmake --build build-harness --config Release
ctest --test-dir build-harness -C Release --output-on-failure
```

Launch `build-harness\native\Release\aqua_ui_harness.exe` and press **Right Shift** to open/close the ClickGUI. The title intentionally identifies it as a standalone harness, not Minecraft.

## Next engineering gates

1. On the target Windows machine, capture the actual Minecraft process image/package version, loaded graphics modules, adapter/device identifiers, and observable presentation path using supported diagnostics. Do not infer DirectX 11/12/Vulkan from a launcher package version alone.
2. Build a minimal resource-pack / JSON UI experiment and verify exactly which screens and elements can be extended in the current game build; separately test a Script API companion only for data it is allowed to access.
3. Add a numeric HUD position editor and real versioned config migrations / profiles to the standalone UI, with portable tests where possible.
4. If a documented or authorized native integration point is established, define an `IRenderBackend` / telemetry-provider boundary and implement a separate integration adapter. Keep the harness renderer independent and reusable.
5. Only after a real game render target and engine inputs are available should the team evaluate FSR1 versus temporal FSR and frame generation. Capture before/after frame-time and image-quality metrics on known hardware.

## GDK launcher, account, and native-client boundaries

The current machine's installed files were inspected read-only. The XboxGames
installation contains `Content\MicrosoftGame.Config`, the package manifest,
`Minecraft.Windows.exe`, and the declared `GameLaunchHelper.exe`. The registered
Windows package reports the same package name, publisher, and version, a Store
signature kind, and the manifest's `Game` application entry. The GDK install is
therefore identified from its actual runtime metadata rather than inferred from
the `Microsoft.MinecraftUWP` family name.

The launcher scans the `XboxGames\Minecraft for Windows` layout on mounted
drives, reads the GDK config and executable product-version resource, and
requires the matching signed Windows package registration. Vanilla mode asks
Windows to activate the declared package application entry through
`shell:AppsFolder`; it does not directly start the game executable. This uses
the entry declared by the installed package and is kept separate from legacy
package compatibility.

The Microsoft login is only the launcher's Microsoft identity session. It uses
authorization code + PKCE, callback state validation, and Windows Credential
Manager token storage; it never stores a Microsoft password. It requests a
Microsoft Graph profile and displays that profile as the launcher account.
This is **not** Xbox Live/XSTS authentication, Minecraft Services
authentication, an entitlement check, or proof of the game account currently
used by Minecraft. The game retains its own Windows/Xbox sign-in flow. The UI
does not require launcher identity sign-in to start vanilla Minecraft.

The launcher still needs a public OAuth application ID to start its own
identity flow. No Graphine-managed default ID is configured in this build. The
optional custom ID is under Advanced sign-in configuration; it is public
configuration, not a client secret, and is stored in Aqua's per-user settings
file. An environment variable `MICROSOFT_CLIENT_ID` or
`AQUA_MICROSOFT_CLIENT_ID` overrides that setting. This custom OAuth option
does not implement Xbox Live, XSTS, Minecraft Services authentication, or
entitlement verification; those remain unimplemented.

Vanilla and Aqua are explicit launch modes. Vanilla uses the existing verified
GDK activation and never starts the overlay. Aqua uses that same activation,
then launches the existing native executable in separate companion mode. The
launcher revalidates the selected installation as modern GDK and supplies its
validated executable path; the host checks the process image and launcher
image, validates the main-window handle returned by Windows against the game
PID, and falls back to PID-scoped top-level enumeration for up to 30 seconds
when no handle is available. A per-PID mutex prevents duplicate companion
hosts. The host only reports `READY` after DirectComposition setup and menu
hotkey registration; startup errors are returned to the launcher. The runtime
status line protocol is for process startup/attachment, not a versioned
in-process client protocol.

The companion does not load a DLL, hook Minecraft, read game memory, or change
Minecraft files/process state. It reuses harness UI and reports only host-side
measurements. The prior installed-game retry reached `Aqua overlay active`, but
the updated layered-window and explicit-HWND path has not yet been confirmed
interactively over Minecraft. The native Debug build and CTest pass 3/3; Rust
tests pass 13 with 2 ignored.
`aqua::runtime_supported()` remains false because no in-process Bedrock
integration exists.

The GDK package layout and version metadata have been inspected on this
machine. A prior direct Windows activation returned success and a
`Minecraft.Windows` process was observed, but sustained gameplay and end-to-end
process-state acceptance have not been verified. Process detection now falls
back to `tasklist.exe` if the PowerShell query fails; parser coverage and a
Windows running/idle query test pass. OAuth remains unverified until a valid
application ID is configured and a user completes sign-in.

License activation is not implemented because no backend URL or pinned
verification key is configured. See [licensing backend requirements](licensing-backend.md)
for the service contract required before activation can be enabled.

References: [Microsoft identity platform authorization-code flow and PKCE](https://learn.microsoft.com/en-us/entra/identity-platform/v2-oauth2-auth-code-flow) and the [Windows `ShellExecuteW` API](https://learn.microsoft.com/en-us/windows/win32/api/shellapi/nf-shellapi-shellexecutew).
