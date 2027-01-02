<div align="center">

<img src="src/manager/icon.jpg" width="112" alt="Home Tiles icon">

# sw2-home-tiles

**Launch Switch 2 homebrew directly from the HOME Menu.**

[Install](#install) · [Everyday use](#everyday-use) · [Tile order](#tile-order) · [Updates](#updates) · [Troubleshooting](#troubleshooting) · [Development](#development)

</div>

This kaiHEN plugin gives each homebrew in your `switch` folder its own HOME tile. Use the optional companion to hide, show or reorder tiles, delete an app, or [update Home Tiles](#updates) without leaving the console.

![Switch 2 HOME Menu with the tiles of two homebrew, WebFile Manager and Home Tiles](docs/home-menu.jpg)

> [!WARNING]
> Experimental, for firmware 23.0.1 only. The plugin patches the system in memory and writes to the console's title database. Keep backups.

---

### Install

You need [kaiHEN 1.0.0](https://github.com/ouncebrew/kaihen/releases/tag/1.0.0). Older releases are too old, and `main` builds since 30 December 2026 refuse plugins made for 1.0.0.

1. Download the files from the [latest release](https://github.com/ItsNerisma/sw2-home-tiles/releases/latest) and copy them to the SD card:

   | File | Folder |
   | --- | --- |
   | `sw2-home-tiles.nso`, the plugin | `/kaihen/plugins/sw2-home-tiles/` |
   | `sw2-tile-manager.nro`, the companion (optional) | `/switch/sw2-home-tiles/` |

2. Put your homebrew in `/switch` or one folder below it.
3. Restart the console.

With the companion installed, you only do this once: later versions are [installed from the app](#updates).

---

### Everyday use

| To… | Do this |
| --- | --- |
| Add a tile | Put the NRO or application NSO in `/switch` or one folder below it. |
| Update an app | Close it, then replace its file. |
| Hide a tile | Press A on it in the companion, or delete it from the HOME Menu. |
| Show a hidden tile | Press A on it in the companion. |
| Remove a tile | Close the app and move its file out of `/switch`. |
| Delete an app | Press + on it in the companion, then A to confirm. |
| Update Home Tiles | Press R in the companion when it offers a newer version. |

HOME updates within a few seconds. Hiding a tile never deletes the app's file. Deleting an app removes its file for good but keeps the other files in its folder, such as saves and settings; a folder left empty is removed. Without the companion, remove the tile's marker from `/switch/sw2-home-tiles/config/hidden/` to show it again. Older `hidden.txt` lists still work.

---

### Tile order

HOME keeps its usual order until you move a tile in the companion. Restarting the plugin or the console does not change that order. Homebrews and games share one list. Games can only be moved: the companion never hides or deletes them.

To move a tile, press **X**, move it with the D-pad or stick, then press **A** to save or **B** to cancel. **ZL** and **ZR** send it to the start or the end. Saving turns on **Custom order**.

The companion shows 12 tiles per screen, as many as the HOME row. The next ones are in All Software on HOME. Hidden tiles come last.

Press **−** for the settings:

| Setting | Effect |
| --- | --- |
| **Custom order** | HOME follows your list. Turning it off keeps the list and turns **Keep the last played tile first** back on. |
| **Keep the last played tile first** | The app or game you just played stays in front, as on a standard HOME Menu, and the other tiles follow your list. When it is off, the tile goes back to its place in your list. On by default. |
| **Reset the order** | Sorts the tiles by last played, turns off **Custom order** and forgets your list. Tiles that were never opened come last. |

The same screen has **Bypass user selection**, described [below](#user-selection).

The plugin checks every five seconds, so it can miss an app that you close right after opening it.

The companion saves your layout in `/switch/sw2-home-tiles/config/order.txt`. New homebrews and games appear before those on the list. Hidden tiles and uninstalled games keep their place for when they come back.

A layout saved by version 0.4.0 or earlier lists only homebrews. They stay in front of the games until you move a tile and save. If **Custom order** was off, the first start after the update puts the games in front, because those versions did not save the order of HOME.

---

### User selection

By default, homebrew tiles start right away, without asking who is playing. They then get no user, which some homebrews need, for example nx2-flow to start certain games.

If such a homebrew does not work, press **−** in the companion and turn off **Bypass user selection**. HOME then asks who is playing when you open a homebrew tile, and passes the user on.

- The setting applies to every homebrew tile.
- The tiles are reinstalled within a few seconds, without a restart. The tile of a running app, the companion included, changes once you close it.
- If the console has a single user, the tiles always get that user and the setting is grayed out.

Without the companion, create an empty file named `ask-user` in `/switch/sw2-home-tiles/config/` to turn the bypass off, and delete it to turn it back on.

---

### Updates

You can update Home Tiles from the companion, with the console online:

1. Open **Home Tiles**. The top right corner shows the installed version, and the newer one when there is one.
2. Press **R**. The companion downloads the new files from the [latest release](https://github.com/ItsNerisma/sw2-home-tiles/releases/latest), checks their SHA-256, replaces the plugin and itself, restarts the plugin and reopens.

Nothing is replaced if a download fails. The previous plugin stays next to the new one as `sw2-home-tiles.nso.bak`, and is put back if the new one does not start. If a later crash leaves you without tiles, rename it to `sw2-home-tiles.nso` yourself.

Version 0.3.0 and older cannot do this: [copy the new files](#install) by hand once.

---

### Troubleshooting

**An app is missing.** Its file must be at most one folder below `/switch`. System modules are not supported.

**No new tiles appear.** Open the companion, from a homebrew menu if it has no tile: the top of the screen says **Donor ready** or **No donor**. To create tiles, the plugin needs a Switch 2 donor once: a native Switch 2 game or app, installed or on a game card, or a compatible donor file from SeedSwap or sw2-nro-forwarder. A Switch 2 Edition cartridge can also provide the Switch 2 program it carries. A plain Switch 1 game or cartridge cannot serve as donor.

Without a donor, install or insert a Switch 2 game or a Switch 2 Edition cartridge, close any running app, the companion included, and wait on HOME. The plugin looks for a new donor every five seconds. If the companion still says **No donor** after a minute, restart the console with the game installed or inserted. The `donor:` lines of the plugin log, in `/switch/sw2-home-tiles/logs/`, say why each game was refused.

The plugin saves the donor as `donor.npdm` and `codeinfo.bin` in `/switch/sw2-home-tiles/config/`. You can then remove the game, cartridge or file it came from. Keep these two files when you change SD card.

**Tiles disappeared after a shutdown.** This is normal: they return when the plugin starts.

**A deleted tile came back.** Keep the plugin running for at least five seconds after deleting it.

**Tiles do not come back or do not start after an update?** Restart the console.

**Updating by hand?** Close the running app first, and back up `/switch/sw2-home-tiles/config/ids.txt`, which links apps to their tiles.

**Reporting a problem?** Include the firmware and kaiHEN versions, the file type and what happened. Do not upload raw logs or the contents of `config/`: they can contain private keys and license data.

---

### Development

Install devkitPro with devkitA64 and libounce, and clone [sw2-log-lib](https://github.com/ItsNerisma/sw2-log-lib) next to this repository. The companion also needs [sw2-notify-lib](https://github.com/ItsNerisma/sw2-notify-lib) there.

| Command | Result |
| --- | --- |
| `make` | The plugin and the companion |
| `make kaihen` | The plugin, `build/sw2-home-tiles.nso` |
| `make manager` | The companion, `build/sw2-tile-manager.nro` |
| `make check test` | Syntax checks and host tests, which cannot verify HOME behavior on hardware |

`make kaihen` downloads the plugin library of [kaiHEN 1.0.0](https://github.com/ouncebrew/kaihen/tree/1.0.0).

To publish a release, set `VERSION` in the `Makefile`, build, and attach `sw2-home-tiles.nso` and `sw2-tile-manager.nro` to the tag `v<VERSION>`. Companions with a lower version offer to install it. Keep both file names: the companion looks for them.

---

### Credits

- [sw2-nro-forwarder](https://github.com/ImDella/sw2-nro-forwarder) (GPL-2.0): Switch 2 file formats and NPDM handling.
- [switch-tools](https://github.com/TooTallNate/switch-tools) by TooTallNate (MIT): the [NACP field](https://github.com/TooTallNate/switch-tools/blob/66f3c95b87a099287d51dd711e4e596e9fe92ef1/packages/nacp/src/index.ts#L119) that skips user selection.
- [stb](https://github.com/nothings/stb) (public domain or MIT): fonts and icons in the companion NRO.

---

### License

GPL-2.0-only
