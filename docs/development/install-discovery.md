# Minecraft installation discovery

Windows discovery checks the Xbox app's `XboxGames\Minecraft for Windows`
layout on every mounted drive letter. It does not assume the game is on C:.
The current GDK layout is identified from `Content\MicrosoftGame.Config` and
`Content\AppxManifest.xml`, not from a familiar package-family name alone.

A GDK candidate is launchable only when all of the following agree:

- The GDK config and app package manifest identify the same Minecraft package,
  publisher, and package version.
- The config declares a Windows PC game executable and title ID; the game
  executable and package-declared activation helper both exist.
- The executable's Windows file-version resource is read when available.
- Windows reports a matching Store-signed package identity and the matching
  application ID.

The package manifest's application entry identifies the Windows activation
helper. Aqua activates that registered entry through `shell:AppsFolder` rather
than starting the game executable directly. The package-family name is used
only after the GDK files, identity, version, signature kind, and application
entry have been validated.

Windows package registrations without GDK metadata are reported separately as
legacy package installations. They are not used as evidence that an install is
the current GDK runtime. Package files are read-only and are never modified.

Creator content uses the modern
`%APPDATA%\Minecraft Bedrock\games\com.mojang` root. Legacy
`LocalState\games\com.mojang` is checked only as a compatibility fallback when
the modern creator-data root is absent. Game content under the installed
package is not treated as the user's creator-data directory.

The status values are intentionally distinct:

- `not_found`: no directory exists at the saved path (or no installation was found).
- `directory_found`: a directory exists but its contents do not validate.
- `recognized`: Minecraft/GDK metadata exists, but its package registration
  or launch entry could not be fully validated.
- `validated_launchable`: Windows registration, package identity, and
  installation-specific launch metadata agree.

Saved paths are stored in `minecraft-installations.json` in Tauri's per-user
application-data directory. They are revalidated when loaded, so disconnected
drives remain visible with a not-found status and can be removed.
