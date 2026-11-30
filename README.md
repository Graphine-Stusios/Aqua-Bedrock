# Aqua Bedrock — Phase 1 starter

Windows-first hybrid launcher foundation:

- Tauri 2 + React 19 + TypeScript + Vite
- Rust backend with a safe, read-only installation discovery command
- Separate C++23/CMake native workspace (no injector or game patching in Phase 1)
- Shared JSON protocol definitions

## Requirements

- Windows 10/11 x64
- Node.js 20.19+ (Node 24 is fine)
- Rust stable MSVC toolchain
- Visual Studio Build Tools: Desktop development with C++
- CMake 3.24+
- WebView2 Runtime

Tauri Windows prerequisites: https://v2.tauri.app/start/prerequisites/

## Start the launcher

```powershell
npm install
npm run tauri dev
```

Build an installer:

```powershell
npm run tauri build
```

## Native workspace

```powershell
cmake -S . -B build
cmake --build build --config Release
```

Or build the native subproject on its own:

```powershell
cmake -S native -B native/build -A x64
cmake --build native/build --config Release
```

The native C++ UI harness can run standalone or as Aqua's separate companion
overlay. In the launcher, select **Launch Aqua** to activate Minecraft and start
the overlay; **Launch Vanilla** does not start it. The overlay uses a separate
window and does not inject into, modify, or bypass protections in Minecraft.
Build and manual verification details are in
[`docs/architecture/native-clickgui.md`](./docs/architecture/native-clickgui.md).

## Installation discovery

The Rust backend checks `XboxGames\Minecraft for Windows` on each mounted Windows
drive and queries the Windows package registration for Minecraft for Windows and
Minecraft Preview. It validates package identity and known executable files without
recursively scanning drives or modifying protected package directories. Users can
add, revalidate, and remove locations from Settings; saved paths are kept in Aqua's
application-data directory and revalidated when loaded.

An executable-only XboxGames folder is recognized but is not treated as launchable.
Package registration and its application entry are required before the launcher
reports a validated, launchable installation. See
[`docs/development/install-discovery.md`](./docs/development/install-discovery.md).

## Rendering decision

Do not assume D3D11 or D3D12 based only on the presence of DirectX libraries.
Phase 1 records the environment and keeps the rendering backend abstract. Select an
overlay path only after testing supported game builds and graphics-device behavior.
Direct3D 11 remains a useful standalone prototype target; D3D12 support should be
added only if verified against the actual target runtime.

## Phase 1 acceptance checklist

- [ ] `npm install` completes
- [ ] `npm run tauri dev` opens the desktop shell
- [ ] `npm run tauri build` produces a Windows bundle
- [ ] CMake configures and builds `aqua_native_core`
- [ ] Installation scan returns structured results or a clear no-install result
- [ ] No protected game files are modified
