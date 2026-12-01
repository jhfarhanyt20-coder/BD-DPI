# BD DPI

Gaming-mouse style DPI stages, separate X/Y sensitivity and input-latency tuning
for **any** mouse and keyboard on Windows 10/11. Pure C++ / Win32 / GDI+:
~200 KB app, ~400 KB installer, no runtime or dependencies.

**Download:** [latest BD-DPI-Setup.exe](https://github.com/jhfarhanyt20-coder/BD-DPI/releases/latest/download/BD-DPI-Setup.exe)
· [all releases](https://github.com/jhfarhanyt20-coder/BD-DPI/releases)
· [website](https://bdcoderai.onrender.com/products)

## Install / uninstall

- Run `BD-DPI-Setup.exe` → **Install** (per-user, no admin needed).
  Installs to `%LOCALAPPDATA%\Programs\BD DPI`, adds Start menu / desktop
  shortcuts and (optionally) starts with Windows in the tray.
- Uninstall from **Settings → Apps → BD DPI**, or run `uninstall.exe` in the
  install folder. It removes the program, shortcuts, startup entry, uninstall
  entry and all settings (`%APPDATA%\BD DPI`), and restores Windows input settings.
- Silent: `BD-DPI-Setup.exe /silent`, `uninstall.exe /silent`.

## Using it

1. **DPI tab** – set **Native mouse DPI** to your mouse's real DPI (unknown?
   office mice are usually 800–1600; 1000 is a good guess). Then set up to
   4 stages. Drag the markers, click a stage card, or scroll over it (±50).
2. **Axis tab** – X / Y sensitivity 10–400 %. Turn off *Link X / Y* to set them
   separately.
3. **Latency tab** – Low latency mode (0.5 ms system timer + high-priority
   input thread), key repeat delay / rate, and *Instant keys* (turns off Filter
   Keys). **Apply gaming preset** sets all of them to the fastest values.

| Hotkey | Action |
| --- | --- |
| Ctrl + Alt + ↑ / ↓ | Next / previous DPI stage (on-screen popup) |
| Ctrl + Alt + 1 … 4 | Pick a stage |
| Ctrl + Alt + 0 | Engine on / off |

Closing the window hides it to the tray; exit from the tray icon menu.

## Updates

BD DPI checks its release page a few seconds after it starts and then every
6 hours.

- **One update behind:** an **UPDATE** button appears in the title bar and a
  tray note says a new version is out. Everything keeps working.
- **Two or more updates behind:** BD DPI pauses (the engine stops) and shows
  **Update required**. **Update now** downloads the newest installer, installs
  it silently and starts the new version. Your settings, desktop shortcut and
  start-with-Windows choice stay as they were.
- The last release list seen online is remembered, so the rule also applies
  offline. A PC that has never been online is never paused.

Versions go up one step at a time: 0.0.1, 0.0.2, 0.0.3 …

## How it works

A low-level mouse hook catches each hardware move, swallows it, multiplies it
by `stage DPI / native DPI × X% (or Y%)` with sub-pixel carry (so slow
movement stays smooth), and re-sends it with `SendInput`. While the engine is
on, Windows pointer speed is set to 10/20 (1:1) and *Enhance pointer precision*
is off, so the numbers are exact. Every Windows setting the app changes applies
to the current session only and is restored on disable, exit or uninstall.

## Limits

- Software can't change the mouse's hardware DPI or USB polling rate. That
  needs the mouse's own firmware. BD DPI scales the movement instead, which is
  what you feel in practice.
- For games that run as administrator, run BD DPI as administrator as well,
  because Windows blocks a normal app from affecting elevated windows.
- Some anti-cheat systems block injected input. If a game ignores the
  scaling, turn the engine off for that game.

## Build from source

Needs Visual Studio Build Tools (MSVC + Windows SDK). Run `build.bat` →
`build\BDDpi.exe` and `dist\BD-DPI-Setup.exe`; `test.bat` runs the update-rule
tests. `tools\make-icon.ps1` regenerates `src\bddpi.ico`. The version lives in
`src\version.h`; a release is the tag `v<version>` (GitHub Actions builds and
publishes it).

## License

© 2026 Jamil Hussain (JH Farhan), BDCoder AI. All rights reserved. See
[LICENSE](LICENSE).
