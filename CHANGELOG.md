<!--
Copyright (C) 2026 ItsJokerZz

This program is free software; you can redistribute it and/or modify it
under the terms of the GNU General Public License as published by the
Free Software Foundation; either version 3, or (at your option) any
later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; see the file COPYING. If not, see
<http://www.gnu.org/licenses/>.
-->

# Changelog

Every release, newest first. Changes apply to both consoles unless marked **PS4** or **PS5**.

## [1.04]

Cleanup and new maintenance tools for PS4.

- **Removed the redundant "Cooling / Fan Control" submenu.** The existing *Fan Target* slider (50-95 C) and *Reset Fan Target* already cover setting a target temperature and returning to stock, with more flexibility, so the preset submenu was duplicate functionality.
- **Backup Config to USB** (System Maintenance): copies RebornHen settings, plugins and payloads (not installed packages) to `RebornHen_ConfigBackup` on a USB drive, for migration or recovery.
- **Restore Config from USB** (System Maintenance): restores those settings from USB and fixes permissions (restart RebornHen to apply).
- **Last Crash Info** (System Maintenance): reports how many crash logs are in `/data/crash` and the most recent one.

## [1.03]

Recovery and boot-control switches for PS4.

- **kstuff disable switch:** create an empty `no_kstuff` file on USB (`/mnt/usb0/no_kstuff`) or in `/data/RebornHen/` to skip loading kstuff-ng at boot (fpkg/fself support is then unavailable). Useful for recovery or running your own kstuff.
- **Toolbox injection safety override:** create `/mnt/usb0/no_toolbox` to stop RebornHen injecting its Toolbox at boot, to recover if a bad injection is crashing ShellUI. (The persistent in-menu toggle already exists as `debug.inject_shellui`.)

Investigated but deferred (each needs its own focused, verified work rather than a partial bolt-on): App2USB (relocating installed apps to USB is a large data-moving subsystem with corruption risk), full Toolbox multi-language i18n (a large string refactor plus real translations), a native in-Toolbox game-dumper button (coupled to the external-app mount choreography), in-Toolbox account activation (needs an activation API not currently linked), and fpkg firmware spoofing (delicate, firmware-specific shellcore patching).

## [1.02]

A power, maintenance and save-management pack for PS4, built on the ShellUI <-> daemon IPC.

- **Rest Mode Support:** confirmed network services (FTP/WebSrv/klog/sh/rpc/gdb) are paused on suspend and revived on wake, and kstuff ShellCore patches are re-applied on resume; now the System Update Blocker overmount is also re-applied after waking, avoiding update staging slipping through.
- **Restore Saves from USB** (System Maintenance): reads `RebornHen_SaveBackup` from a USB drive and restores it to `/user/home/*/savedata`, fixing permissions afterwards.
- **Purge Pending Updates** (System Maintenance): clears stalled game updates from `/user/download` and `/user/patch`.
- **Sleep Timer** (System Maintenance): Off / 30 / 60 / 120 min; a daemon thread sends the console to Rest Mode when the timer elapses.
- **Storage & Health Check** (System Maintenance): notification with free/used space for the internal drive and USB, plus a quick read test.
- **Fix CMOS Clock** (System Maintenance): syncs the kernel clock from network time (no Sony servers), reusing the existing clock path.

Not included: LED & Buzzer control was deferred — the DS4 lightbar needs libScePad and there is no native buzzer path in the current SDK link set, so adding it would mean a new external dependency.

## [1.01]

New native PS4 utilities, built on the RebornHen ShellUI <-> daemon IPC.

- **Cooling / Fan Control** (Configuration > System): set a fan target temperature — Automatic, 65 C, 70 C or 75 C — applied through the existing `/dev/icc_fan` controller.
- **System Update Blocker** (Configuration > System): a persistent switch (`updates.blocked` in config) that overmounts the PS4 update path with a read-only empty filesystem so system updates cannot download or install. Reversible; re-applied on boot.
- **Backup Saves to USB** (System Maintenance): copies `/user/home/*/savedata` to `RebornHen_SaveBackup` on a connected USB drive, with a result notification.

## [1.00]

First release of RebornHen, forked from nexHEN v1.05 by ItsJokerZz.

- Rebranded to **RebornHen**: console paths moved to `/data/RebornHen`, exported binaries named `RebornHen.elf` / `RebornHen-PS4.elf` / `RebornHen.bin`, and new RH logos.
- Added **System Maintenance -> Clean Cache** to the toolbox (clears the WebKit browser cache and the crash logs in `/data/crash`).
- GitHub Actions workflow builds both consoles and publishes the binaries as downloadable artifacts.

---

The entries below are the upstream nexHEN history this fork is based on.

## v1.05

Itemzflow now works on PS5, folders on PS5 are far more reliable, and packages no longer need a `pkgs` folder on your drive.

### Apps

- **PS5:** Itemzflow now works with nexHEN, including its game dumper.

### Folders (PS5)

- Opening a running game again from a folder no longer closes it.
- A running game's Play button inside a folder now reads "Close Game" (or "Close Media") on newer firmware.
- Pressing the PS button to go home now selects the folder that holds the running game.
- In the Game Library, a folder's button now reads "Open" and opens the folder, instead of failing with "Can't start the game or app."
- Folders whose games aren't on the home row can be renamed, edited and deleted again.
- If the keyboard doesn't open when you name a new folder, nexHEN asks again.
- A new folder now appears on the home screen only after you name it, with its name already set, instead of showing as "Folder 1" first.
- Folder icons now show for games on an external drive.
- The hidden Installed tab inside a folder can no longer be selected by accident.

### Home screen

- **PS5:** The home screen no longer stays blank after nexHEN loads on newer firmware.
- **PS5:** Creating or deleting a folder no longer leaves the home screen grey until you press Circle.
- **PS5:** Circle on the home screen selects the leftmost tile again, not the second one.
- **PS4:** With Title IDs on, each tile's title ID and version sit below the tile on a dark backing, as on PS5, and stay below the selected tile's Start bar while scrolling.
- **PS4:** New toolbox setting, Hide PSN Tiles on Home Screen, removes What's New, PlayStation Store and Live from PlayStation from the home row, Friends, Events, Messages and Party from the top bar, the "Sign in to PlayStation Network" message, Friends, Online Status, Broadcast, Party and Share Play from the quick menu, the account section and Purchased from the Library, and System Software Update, Notifications When Friends Go Online, Saved Data in Online Storage, Auto-Upload and Transfer Data from Another PS4 from Settings. Off by default.
- **PS4:** Delete Update is now the last entry in a game's Options menu.

### Packages

- Packages in the root of a USB or external drive now show up, not just those in its `pkgs` folder. Each drive's page in the Package Installer lists both.
- **PS4:** A failed install now clears its entry from the system Downloads list, so retrying the same package no longer fails with error 0x80990086.
- **PS4:** If a package is still stuck in the system Downloads list from an earlier attempt, the installer removes that entry and tries again instead of failing with 0x80990086.

### Payloads

- **PS5:** Payloads installed with Payload Manager now show up under Installed Payloads, and can be started, stopped and loaded at startup like any other payload.

### Plugins

- Fixed plugins copied with another FTP client or file manager being refused with 0x8002000d. The system only loads a module that has execute permission, so nexHEN now adds it before loading.

### Cheats

- Cheat Source is now on both consoles, with OnionHEN's cheats (the HEN Cheats Collection) as a third choice beside etaHEN and GoldHEN.
- **PS4:** Cheat downloads skip PS5 titles. The PS5 downloads cheats for both consoles.
- **PS4:** Cheats already in GoldHEN's `/data/GoldHEN/cheats` folder are used too, so they don't need downloading again.
- **PS4:** Fixed cheat and update downloads failing from every source when the system's network libraries were not set up for nexHEN.

### Overlay

- **PS4:** The FPS counter now works on every supported firmware, not just 11.00.
- When the FPS counter shows no reading, the logs now say why: the game and overlay settings seen, the step that failed, and the first reading.

### Updates

- Update nexHEN now downloads from the official nexHEN releases instead of the testing repository.
- nexHEN checks for a new release once per boot and shows a notification when one is out, so you can update from the toolbox.

## v1.00

- First public release.
