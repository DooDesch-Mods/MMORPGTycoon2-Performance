# MT2 Performance

Less work for your processor in busy MMORPG Tycoon 2 worlds, and less load while the game is in the background.

> 🛟 **Need help or found a bug?** Get support at [support.doodesch.de/mmorpgtycoon2-performance](https://support.doodesch.de/mmorpgtycoon2-performance).

![MT2 Performance - Less work for your processor in busy worlds](assets/brand/banner.png)

[Download on Nexus Mods](https://www.nexusmods.com/mmorpgtycoon2/mods/35) - [GitHub releases](https://github.com/DooDesch-Mods/MMORPGTycoon2-Performance/releases)

## What it does

MMORPG Tycoon 2 does most of its work on one processor core. In a busy world that core is full while the graphics card waits.

- Characters outside your view are animated and updated less often. The game already does this for characters that are far away. The gain is largest when you are zoomed in on a busy place.
- Characters in view but far from the camera are updated every second or every fourth frame. At that distance they move less than about one pixel between two updates.
- While another window is active, the game draws at most 30 frames per second.

The graphics settings of the game stay as you set them, and the mod removes no objects or effects.

In a big test world (about 2,600 users online), the game thread needed 16 % less time per frame close to a busy town, because characters outside the view are updated less often. Zoomed out it needed 10 % less, because far characters are updated less often. This is computing time, not frames per second. It was measured in one world on one computer, so your gain can differ. Reports with your world size and frame rate help, see the support link above.

## Install

Requires Windows x64, MMORPG Tycoon 2 build 26719430 on Steam and [MT2 Mod Framework](https://www.nexusmods.com/mmorpgtycoon2/mods/25) 0.8.0 or later.

1. Install MT2 Mod Framework.
2. Install the Performance ZIP with the [Vortex extension](https://www.nexusmods.com/site/mods/2465), or put the folder `doodesch.performance` into `mods` in your Framework profile.
3. Start the game and load a world.

## Settings

The defaults are right for most computers. Change them in the in-game Mods window. They apply at once.

| Setting | Default | Meaning |
| --- | --- | --- |
| Highest frame rate | 0 | 0 is no limit. A limit keeps the computer cooler and quieter |
| In the background | 30 | Highest frame rate while another window is active. 0 is no limit |

## Co-op

In a co-op session all characters are updated as usual, so every player sees the same world. The frame rate limits stay on.

## Saves

The mod writes nothing into your saves. You can remove it at any time.

## Build

```powershell
cmake -S . -B build -A x64 -DMT2FW_SOURCE=<MT2 Mod Framework source>
cmake --build build --config Release
ctest --test-dir build -C Release
python tools/package_mod.py
```

## License

See [LICENSE.md](LICENSE.md) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). Unofficial mod, not affiliated with VectorStorm.
