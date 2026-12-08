# Playtime Mod for Larp (v2.0 — In-Game HUD Edition)

This x64 Larp mod tracks your session and total playtime, saves summary/CSV logs, and renders a **live in-game Direct3D 12 HUD overlay** directly inside the Larp window!

## Features

- **In-Game Live Overlay (D3D12 HUD)**:
  - Press **`F8`** in-game to cycle through 3 view modes:
    1. **Dashboard Card** — live ticking `HH:MM:SS` session clock, total hours, next-hour milestone progress bar, session count / longest / average stats, and a mini bar chart of your recent sessions.
    2. **Compact Pill** — minimal translucent corner badge (`RUN 00:14:52 | TOTAL 3.31h`) you can keep visible while playing.
    3. **Hidden** — zero clutter on screen while still tracking in the background.
  - Press **`F6`** in-game to move the overlay between all 4 corners of the screen (defaults to **Top-Right**, so it never overlaps Larp's `F9` performance overlay in the Top-Left or `F10` settings menu in the center).
  - Brief 4.5-second startup toast (`Playtime Tracker Ready • Press [F8] for HUD`) when the game begins rendering.
  - Supports both **SDR** and **HDR (`scRGB`)** output, borderless fullscreen, and window resizing.
- **Persistent Stats & Logs** (saved next to `playtime.dll` every 30 seconds and on exit):
  - `playtime_summary.txt` — human-readable total and most recent session
  - `playtime_total.dat` — cumulative total in seconds (preserved across updates!)
  - `playtime_history.csv` — completed sessions longer than 5 seconds
  - `playtime.ini` — auto-created settings file (supports live reload while the game is running!)

## Install

1. Close Larp.
2. Open your Larp installation folder (the folder containing `bin`, e.g. `C:\Users\<You>\Downloads\Larp`).
3. Copy `playtime.dll` into the `mods` folder beside `bin` (overwriting the older `playtime.dll` if updating; your existing `playtime_total.dat` and `playtime_history.csv` will be kept):

   ```text
   Larp folder/
   ├── bin/
   └── mods/
       └── playtime.dll
   ```

4. Start Larp normally (`series-s.cmd` or `series-x.cmd`).
5. Once in-game, press **`F8`** to toggle the live Playtime Dashboard / Compact Pill, and **`F6`** to change corner!

## Configuration (`playtime.ini`)

After launching Larp once with v2.0, `mods\playtime.ini` is created automatically. You can edit it anytime (even while the game is running—changes apply live within 1 second):

- `toggle_key = F8` (`F1`–`F12`, `INSERT`, `HOME`, `END`, `PAGEUP`, `PAGEDOWN`, `PAUSE`, `SCROLLLOCK`, or hex VK like `0x77`)
- `corner_key = F6`
- `start_mode = 0` (`0` = Hidden, `1` = Dashboard, `2` = Compact Pill)
- `corner = top-right` (`top-right`, `bottom-right`, `bottom-left`, `top-left`)
- `theme = cyan` (`cyan`, `emerald`, `violet`, `amber`, `crimson`)
- `opacity = 88` (`20`–`100`)
- `scale = 100` (`60`–`200`)
- `startup_toast = 1` (`1` = show brief startup banner, `0` = off)

## Build from Source

Install Visual Studio 2022 or Build Tools with **Desktop development with C++** and the x64 Windows SDK. Double-click or run `build.cmd` in the project directory to produce the standalone x64 `playtime.dll`.

## License

Mod source code is licensed under GPL-3.0-or-later (`LICENSE`). Bundles MinHook (`third_party/minhook/LICENSE.txt`, BSD-2-Clause).
