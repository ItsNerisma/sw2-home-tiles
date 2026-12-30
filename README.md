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

You need a recent [kaiHEN](https://github.com/ouncebrew/kaihen) `main` build. The `20261201.1` release is too old.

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

HOME keeps its usual order until you turn on **Custom order** in the companion.

| Button | Action |
| --- | --- |
| **−** | Toggle **Custom order**. Turning it off keeps your saved layout. |
| **X** | Pick up a tile. Move it with the D-pad or stick, then press **X** or **A** to save, or **B** to cancel. |
| **Y** | Toggle **Last app first**. Turn it off for a fixed order. |

**Last app first** starts on. The last app or game the plugin saw running stays first, followed by your homebrew tiles, then the remaining games. The plugin forgets the last app on restart and can miss apps closed between scans.

The companion saves your layout in `/switch/sw2-home-tiles/config/order.txt`. New homebrews appear before those on the list. Hidden tiles keep their place when you show them again.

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

**No new tiles appear.** The plugin needs a compatible installed application to create them.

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
| `make kaihen` | The plugin, `build/kaihen/plugins/sw2-home-tiles/sw2-home-tiles.nso` |
| `make manager` | The companion, `build/sw2-tile-manager.nro` |
| `make check test` | Syntax checks and host tests, which cannot verify HOME behavior on hardware |

`make kaihen` downloads a pinned [okaihen](https://github.com/HerXayah/okaihen/tree/f4997d13dc85d13e5b2ba3d7ca7634497fa5dbdb) library.

To publish a release, set `VERSION` in the `Makefile`, build, and attach `sw2-home-tiles.nso` and `sw2-tile-manager.nro` to the tag `v<VERSION>`. Companions with a lower version offer to install it. Keep both file names: the companion looks for them.

---

### Credits

- [sw2-nro-forwarder](https://github.com/ImDella/sw2-nro-forwarder) (GPL-2.0): Switch 2 file formats and NPDM handling.
- [switch-tools](https://github.com/TooTallNate/switch-tools) by TooTallNate (MIT): the [NACP field](https://github.com/TooTallNate/switch-tools/blob/66f3c95b87a099287d51dd711e4e596e9fe92ef1/packages/nacp/src/index.ts#L119) that skips user selection.
- [stb](https://github.com/nothings/stb) (public domain or MIT): fonts and icons in the companion NRO.

---

### License

GPL-2.0-only
