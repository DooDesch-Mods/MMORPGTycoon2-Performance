# Changelog

## 0.2.1

- The Mods window of MT2 Mod Framework 0.10.0 and newer shows a game icon for Performance.
- Short explanations next to the settings in the Mods window.
- Marked as a mod that also runs in co-op sessions: the frame rate limits stay on there, and all characters are updated as usual.

## 0.2.0

- Characters in view but far from the camera are updated every second or every fourth frame. This saves the most when you look at a large part of a busy world.
- Removed the experimental option for repeated drawing calls. It made no difference in the test world.

## 0.1.0

### Added

- Characters outside the view are animated and updated less often, as the game does for characters that are far away.
- Limits for the frame rate, one for the game in front and one for the game in the background.
- Experimental, off by default: leave out calls to the graphics driver that would change nothing.
