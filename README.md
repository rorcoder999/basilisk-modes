# BasiliskModes

A tiny tray app that replaces Razer Synapse for the **Razer Basilisk V3**: three modes, each with its own button functions, DPI, scroll wheel and lighting. It uses about **1 MB of RAM**; Synapse uses about 590 MB.

**Switch modes** with the **button underneath the mouse**, by left-clicking the tray icon, or from the tray menu. The tray icon shows the mode number in its color. A small popup and a flash of the mode color on the mouse confirm each switch.

## Your modes (converted from your Synapse profiles)

| | 1 · Default | 2 · Media | 3 · CAD |
|---|---|---|---|
| Back (rear thumb) | Paste (Ctrl+V) | Volume down (repeats) | hold Shift |
| Forward (front thumb) | Copy (Ctrl+C) | Volume up (repeats) | hold Ctrl |
| Sniper (side) | Task View (Win+Tab) | Task View (Win+Tab) | Task View (Win+Tab) |
| DPI button | cycle DPI | Play / Pause | cycle DPI |
| Lighting | wave, 90 % | spectrum, 100 % | static purple, 58 % |

All three modes use 1800 DPI, DPI stages 400 / 800 / 1600 / 3200 / 6400, 1000 Hz polling and a free-spin wheel. The button behind the wheel toggles between free-spin and tactile scrolling.

## Changing things

Open the tray menu, choose **Edit settings (modes.ini)**, save the file, then choose **Reload settings**. The available actions are listed at the top of `modes.ini`, for example `keys:ctrl+shift+t`, `media:next`, `dpi:clutch:400`, `run:C:\path\app.exe` and `mode:2`.

## How it works

- The app talks to the mouse directly over HID, using Razer's 90-byte feature-report protocol on interface 3. Synapse doesn't need to be running.
- While the app runs, it puts the mouse in "driver mode" (the same thing Synapse does), so the DPI, sniper, profile and wheel buttons report to the app instead of acting on their own.
- The thumb buttons and wheel tilt are caught with a low-level mouse hook.
- On **Exit**, it puts the mouse back in normal mode and saves the current lighting to the mouse, so the mouse keeps working on its own.
- **KeyPulse** sends its music lighting to this app (`WM_COPYDATA`). When the music stops, the mode's own lighting comes back.

Don't run Synapse at the same time: both apps would fight over the mouse.

## Build

Run `build.bat`. It needs the Visual Studio 2022 Build Tools and produces a single 160 KB `BasiliskModes.exe` with no other dependencies.

Set `Debug=1` in `[General]` to write `basilisk-modes.log`, which records raw button reports and any unmapped keys.
