# In-game client (aqua_bedrock.dll)

Aqua Bedrock now ships an in-process client in addition to the companion overlay host.

## What it is
- `native/Hook/` builds `aqua_bedrock.dll`. `native/Injector/` builds `aqua_injector.exe`.
- The launcher validates the Minecraft process identity, then runs the injector, which loads the DLL
  with a `LoadLibraryW` remote thread (it never injects twice and refuses a mismatched executable).
- The DLL detours `IDXGISwapChain::Present/Present1/ResizeBuffers` and
  `ID3D12CommandQueue::ExecuteCommandLists` (MinHook) and draws into the game's own swap chain with
  ImGui's DX11/DX12 backends. `ImGuiCanvas` implements `aqua::ui::Canvas`, so the existing ClickGUI,
  HUD widgets and HUD editor render unchanged. Icons are drawn as vectors (nanosvg), no textures.
- Data is real: FPS/frame time come from the game's own Present calls (no ETW, no admin prompt);
  keys and mouse buttons are polled with `GetAsyncKeyState` only while Minecraft is focused (no
  low-level hooks); CPS counts fresh presses.

## Input
- Right Shift (configurable) toggles the GUI. While open, keyboard, text, wheel and mouse messages are
  consumed by Aqua and never reach the game; raw input is passed to `DefWindowProc` for cleanup.
- Known limitation: some in-world states re-lock the cursor every frame. Aqua clips/shows the cursor
  each frame it is open, but a game-side "release mouse" call would be more robust.

## Not implemented (do not claim)
- Emotes: playing an emote needs a game-side animation/packet call. The wheel remains a preview and
  `UnsupportedEmoteTrigger` is still the only trigger.
- Screenshot module, logo/grain textures, Now Playing under MinGW (needs C++/WinRT, MSVC only).
- No game-state modules (coordinates, ping, armor, ...): they need reverse-engineered game offsets.
- Not verified against a running Minecraft build in CI; see the test checklist in the release notes.

## Build
`npm run native:build -- Release` builds `aqua_ui_harness`, `aqua_bedrock_hook`, `aqua_injector`
into `native/dist` (ImGui, MinHook and nanosvg are fetched by CMake at pinned versions).
If the DLL/injector are missing the launcher falls back to the companion overlay host.
