# Native development

The native C++ project requires CMake 3.24 or newer and a C++23 compiler. It can
be configured from the repository root or built independently:

```powershell
cmake -S . -B build
cmake --build build --config Release
```

```powershell
cmake -S native -B native/build
cmake --build native/build --config Release
```

On Windows, the native build produces `native\dist\aqua_ui_harness.exe`. It can
run as a standalone UI harness or as a separate companion overlay started by the
launcher with **Launch Aqua**. The overlay is out of process and does not inject
into or modify Minecraft. **Launch Vanilla** does not start the overlay.

The launcher builds this target before development and packaging, and bundles
`native\dist` as a resource directory. See
[`../architecture/native-clickgui.md`](../architecture/native-clickgui.md) for
the launcher flow, runtime boundaries, and manual verification limits.
