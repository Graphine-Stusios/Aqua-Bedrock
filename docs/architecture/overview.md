# Aqua Bedrock architecture

The desktop launcher (React and Tauri) is separate from the native C++ runtime.
Rust owns Windows installation discovery, validation, and persisted launcher
state; React calls those operations through typed Tauri commands.

Minecraft for Windows is detected as a GDK installation only when its
`MicrosoftGame.Config`, package manifest, game executable, and matching signed
Windows package registration agree. Vanilla mode activates the package's
declared Windows application entry. Launcher Microsoft identity is separate
from the Xbox/Minecraft account session handled by the game.

The native project is split by responsibility:

- `AquaCore`: native runtime lifecycle.
- `Game`: game detection, version details, and verified game integration.
- `Renderer`: graphics and in-game UI rendering.
- `Input`: keyboard, mouse, and input management.
- `Modules`: native client module framework.
- `Platform/Windows`: Windows-specific implementation details.

Subsystem directories are intentionally foundations only. No renderer, game hook,
injector, or unsupported integration is implied. Select graphics and integration
approaches only after testing against supported Minecraft builds.

The launcher exposes an Aqua launch mode only as an explicit unavailable state
until a documented, authorized GDK integration is verified. It does not load a
DLL or alter the Minecraft process; successful vanilla activation is never
reported as Aqua initialization. A versioned launcher/native status protocol
must be added with, not ahead of, a real native integration endpoint.

The CMake interface targets (`aqua_runtime`, `aqua_game`, `aqua_renderer`,
`aqua_input`, `aqua_modules`, and `aqua_windows_platform`) establish subsystem
boundaries. `aqua_clickgui` builds the backend-neutral UI model; it is not a
concrete renderer.

The native ClickGUI currently adds a testable, backend-neutral structural
prototype. It does not render inside Minecraft or contain game hooks. See
[native ClickGUI](./native-clickgui.md) for its boundaries, HUD Studio behavior,
and integration gates.
