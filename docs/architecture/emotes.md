# Emotes

The Aqua launcher converts `.emotecraft` files bundled under `Media/Emotes` into a Bedrock resource pack, then sends the pack through the game pack importer. Until a purchase system exists, every successfully converted emote is included in the wheel regardless of legacy entitlement flags or local entitlement data.

The converter supports Emotecraft packet version 8 with legacy animation sub-packets `0x00` versions 1 and 2. A real-assets test converts 6 of 7 bundled files, including all three version-1 files (`blow kiss`, `Meditar`, and `Take The L`). `cinema.emotecraft` uses animation sub-packet `0x99` version 5, which requires the modern expression/varint decoder and is currently reported as unsupported; conversion continues for the other files. Bedrock sign conventions and the easing table have not been verified in game.

The native companion reads the generated catalog and uses its animation keyframes to drive a small preview rig. It can select and page through entries, but it has no game-side component capable of playing an animation on the local player. `UnsupportedEmoteTrigger` reports this limitation instead of claiming playback. The broadcast interface currently has a local loopback implementation; it publishes only after a trigger reports success, and therefore does not broadcast a selected-but-unplayed emote.

When the wheel opens, the companion attempts to foreground its own window, remove click-through, and capture normal window input. It restores Minecraft focus on an ordinary close. This avoids a global input hook, but focus, cursor behavior, gameplay input suppression, and the acrylic blur path still require manual testing against Bedrock. A dim overlay is drawn as the fallback when Windows acrylic composition is unavailable.

The importer accepts `.mcpack`, `.mcaddon`, `.mcworld`, and `.mctemplate` files, validates pack manifests, stages extraction with traversal and size checks, and skips an exact UUID/version duplicate without overwriting installed content. Different versions are kept side-by-side. Resource packs can be toggled through `global_resource_packs.json`; behavior packs can be toggled for a selected installed world through its `world_behavior_packs.json`. Pack archives can be installed without changing active configuration, while world/template import, activation, and deletion are blocked while Minecraft is running.

Importing or activating a resource pack does not make the unsupported player-animation trigger work. The current project has no game-side animation execution component or multiplayer emote-sync channel.
