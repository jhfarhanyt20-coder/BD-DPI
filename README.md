# BD DPI

Gaming-mouse style DPI stages, separate X/Y sensitivity and input-latency tuning
for **any** mouse and keyboard on Windows 10/11. Pure C++ / Win32 / GDI+:
~300 KB app, ~700 KB installer (with the game driver), no runtime or dependencies.

**Download:** [latest BD-DPI-Setup.exe](https://github.com/jhfarhanyt20-coder/BD-DPI/releases/latest/download/BD-DPI-Setup.exe)
· [all releases](https://github.com/jhfarhanyt20-coder/BD-DPI/releases)
· [website](https://bdcoderai.onrender.com/products)

## Install / uninstall

- Run `BD-DPI-Setup.exe` → **Install** (per-user, no admin needed for the app).
  Installs to `%LOCALAPPDATA%\Programs\BD DPI`, adds Start menu / desktop
  shortcuts and (optionally) starts with Windows in the tray.
- Right after that, Setup installs the **game driver** (see Game mode). Windows
  asks for admin once. Say **No** and BD DPI still installs and works on the
  desktop; you can install the driver later from the **GAME** tab.
- Uninstall from **Settings → Apps → BD DPI**, or run `uninstall.exe` in the
  install folder. It removes the program, shortcuts, startup entry, uninstall
  entry and all settings (`%APPDATA%\BD DPI`), and restores Windows input settings.
  The game driver is **kept** unless you switch on *Also remove the game
  driver*, because other software (Raw Accel) may use it too.
- Silent: `BD-DPI-Setup.exe /silent` (app only, never asks anything; this is
  what the in-app updater uses), `BD-DPI-Setup.exe /silent /gamedriver` (app
  and game driver), `uninstall.exe /silent` (keeps the game driver).

## Using it

1. **DPI tab** – set **Native mouse DPI** to your mouse's real DPI (unknown?
   office mice are usually 800–1600; 1000 is a good guess). Then pick one of
   7 stages (800, 1000, 1200, 1600, 2200, 3200, 6400). Click a stage card, scroll
   over the cards, or use Alt+Up/Down. The arrow keys fine-tune the DPI in
   use: 50 at a time (1200, 1250, 1300 ...), with Shift 10, with Ctrl 5. The 1600 stage keeps its 1600 DPI
   speed with a Linear acceleration curve on top (0.3, Gain off, Cap Output 1.033).
2. **Axis tab** – X / Y sensitivity 10–400 %. Turn off *Link X / Y* to set them
   separately.
3. **Latency tab** – Low latency mode (0.5 ms system timer + high-priority
   input thread), key repeat delay / rate, and *Instant keys* (turns off Filter
   Keys). **Apply gaming preset** sets all of them to the fastest values.
4. **Game tab** – game driver status, **Use game mode**, and install / remove
   buttons (see below).

| Hotkey | Action |
| --- | --- |
| Alt + ↑ / ↓ (or Ctrl + Alt + ↑ / ↓) | Next / previous DPI stage (on-screen popup and sound) |
| ← / → (or ↑ / ↓) in the DPI tab | DPI −/+ 50, with Shift 10, with Ctrl 5 |
| Ctrl + Alt + ← / → | DPI −/+ 50 from anywhere, also in a game |
| Ctrl + Alt + 1 … 7 | Pick a stage |
| Ctrl + Alt + F | Next 1600 filter |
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

## Game mode

Games and Android emulators (BlueStacks, MSI App Player) read **raw** mouse
input, which the desktop engine above cannot change. Game mode sends the same
numbers to a mouse filter driver that changes the raw input itself, so DPI
stages and X / Y sensitivity also work there.

- The driver is the Microsoft-signed **Raw Accel** filter driver (version
  1.7.0, from Raw Accel's tag v1.7.1, MIT license, see
  [THIRD-PARTY-NOTICES.txt](THIRD-PARTY-NOTICES.txt)). Its official signed
  files ship inside the installer, are checked against pinned SHA-256 values,
  and are copied to `<install folder>\driver`.
- Installing runs Raw Accel's own installer in one admin step, then restarts
  each mouse so the driver loads at once. **Your mouse pauses for a moment.**
  If a mouse can't restart that way (for example PS/2), Windows has to restart
  once: Setup offers **Restart now** / **Later** and the GAME tab shows
  *Restart Windows to finish*.
- BD DPI writes a **constant** sensitivity, no acceleration:
  output = `stage DPI / native DPI × X%`, and Y = X × `Y% / X%`.
- While game mode is on, the desktop hook does not scale, so nothing is scaled
  twice. Without the driver, or with *Use game mode* off, the desktop engine
  works as before.
- The driver is set back to off (plain pass-through) when the engine turns off
  and when BD DPI exits.
- BD DPI only talks to driver version 1.7.0. Any other version shows **Game
  driver version mismatch** and nothing is written; *Reinstall driver* puts
  1.7.0 back.

Honest limits:

- Needs admin once, and sometimes a Windows restart.
- The driver waits about **1 second** before each change, so a stage change
  takes about a second to apply. Quick stage changes are merged into one.
- While game mode is on it replaces any settings you made in Raw Accel's own
  app.
- Anti-cheat systems can't be guaranteed to allow a mouse filter driver. If a
  game refuses it, turn game mode off for that game.
- If BD DPI is killed (not closed), the last values stay in the driver until
  BD DPI starts again or Windows restarts.

## Limits

- Software can't change the mouse's hardware DPI or USB polling rate. That
  needs the mouse's own firmware. BD DPI scales the movement instead, which is
  what you feel in practice.
- For games that run as administrator, run BD DPI as administrator as well,
  because Windows blocks a normal app from affecting elevated windows (the
  game driver does not have this limit).
- Some anti-cheat systems block injected input. If a game ignores the
  scaling, turn the engine off for that game.

## Build from source

Needs Visual Studio Build Tools (MSVC + Windows SDK). Run `build.bat` →
`build\BDDpi.exe` and `dist\BD-DPI-Setup.exe` (it refuses to build if the
bundled Raw Accel files in `third_party\rawaccel` don't match their pinned
SHA-256); `test.bat` runs the update-rule and game-driver tests. The game
driver code is behind one small interface, `src\game_driver.h`;
`src\rawaccel\` holds Raw Accel's settings headers, unmodified. `tools\make-icon.ps1` regenerates `src\bddpi.ico`. The version lives in
`src\version.h`; a release is the tag `v<version>` (GitHub Actions builds and
publishes it).

## License

© 2026 Jamil Hussain (JH Farhan), BDCoder AI. All rights reserved. See
[LICENSE](LICENSE).

Third-party: Raw Accel (MIT, © 2020 a1xd) for game mode, see
[THIRD-PARTY-NOTICES.txt](THIRD-PARTY-NOTICES.txt). Raw Accel is not made by,
and does not endorse, BD DPI.
