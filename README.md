# Playtime mod for Larp

This x64 Larp mod records how long the Larp process is running. It creates a summary as soon as it loads, refreshes it once a minute, and writes a CSV session row when Larp closes.

## Install

1. Close Larp.
2. Find the Larp installation you actually launch (the folder containing `bin`). Create a `mods` folder beside `bin`, then copy `playtime.dll` into it. The layout should be:

   ```text
   Larp folder/
   ├── bin/
   └── mods/
       └── playtime.dll
   ```

   On the machine where this mod was prepared, the active path is `C:\Users\AsTroNoMiK\Downloads\Larp\mods\playtime.dll`. Use your own Larp folder on another computer; `C:\Larp` is not used unless that is the folder you launch.

3. Start Larp with `series-s.cmd` or `series-x.cmd`.

Larp's `logs\play.log` should contain a line like `mod loaded mod_name=playtime path=...`. The mod writes its files beside the DLL:

- `playtime_summary.txt` — total and most recent session
- `playtime_total.dat` — cumulative total in seconds
- `playtime_history.csv` — completed sessions longer than five seconds

The counter measures the time from when Larp loads the mod until its process exits. It includes startup, menus, pauses, and time in the game.

## Build from source

Install Visual Studio 2022 or Build Tools with **Desktop development with C++** and the x64 Windows SDK. Double-click `build.cmd`; it builds an x64 `playtime.dll` from `playtime.cpp` and statically links the Microsoft C++ runtime so players do not need a separate Visual C++ runtime install.

## F10 menu

Larp's mod loader supports loading `.dll` and `.asi` files from `Larp\mods`. The current public mod interface does not document a way for a mod DLL to add rows to Larp's F10 settings menu. Adding a live playtime item there would require a change to Larp itself; this mod currently exposes the counter through the summary and CSV files.

## License

Licensed under GPL-3.0-or-later.
