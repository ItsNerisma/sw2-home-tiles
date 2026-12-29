<div align="center">

<img src="src/manager/icon.jpg" width="112" alt="Home Tiles icon">

# sw2-home-tiles

**Launch Switch 2 homebrew directly from the HOME Menu.**

[Everyday use](#everyday-use) · [Troubleshooting](#troubleshooting) · [Development](#development)

</div>

The kaiHEN plugin watches the `switch` folder on your SD card. Each supported app gets its own HOME tile. Select it to launch the app, like WebFile Manager below. The optional companion NRO, **Home Tiles**, lets you hide or show them.

![Switch 2 HOME Menu with the tiles of two homebrew, WebFile Manager and Home Tiles](docs/home-menu.jpg)

> [!WARNING]
> This experimental build targets firmware 23.0.1. It changes system behavior in memory and writes to the console's title database. Stopping the plugin does not undo all changes. Keep backups and do not run the legacy mounter alongside it.

## Install

You need a recent [kaiHEN](https://github.com/ouncebrew/kaihen) build on the console. This plugin needs cooperative plugin stop (`pluginServiceAcceptExit`) and protocol 14 (`henGetFilesystemProcess`); the `20261201.1` release predates the first.

1. Download `sw2-home-tiles.nso`, `sw2-tile-launcher.nro` and `sw2-tile-manager.nro` from the [latest release](https://github.com/ItsNerisma/sw2-home-tiles/releases/latest).
2. Put the plugin `sw2-home-tiles.nso` in `/kaihen/plugins/sw2-home-tiles/` on the SD card.
3. If you use the optional hbmenu proxy, also put the launcher `sw2-tile-launcher.nro` in `/kaihen/plugins/sw2-home-tiles/`. It is a helper for that proxy, not a homebrew to mount.
4. Put the homebrew NRO and NSO files you want as tiles in `/switch` or one folder below it. The plugin does not scan `/kaihen`.
5. Optional: put the companion `sw2-tile-manager.nro` in `/switch/sw2-home-tiles/` to hide or show tiles from the console.
6. Back up `/switch/sw2-home-tiles/config/ids.txt` if it already exists.
7. Restart the console.

## Everyday use

With the plugin running, put an NRO or application NSO directly in `/switch` or one folder below it. For example:

```text
/switch/Example.nro
/switch/AnotherApp/AnotherApp.nro
```

The plugin scans at startup and every five seconds after that. It waits for two matching scans before accepting a new or changed file, so a transfer can finish before the tile appears.

| To… | Do this |
| --- | --- |
| Launch an app | Select its tile on HOME. Keep the NRO on the SD card. |
| Update an app | Close it, then replace the file at the same path. |
| Remove a tile | Close the app and move its file outside `/switch`. Move it back to restore the tile. |
| Hide a tile without moving the app | Select it in the companion NRO and press A, or delete the tile from the HOME Menu. |
| Show a hidden tile | Select it in the companion NRO and press A. |

HOME follows within about five seconds. After deleting a tile from the HOME Menu, keep the plugin running for that long, otherwise the tile comes back at the next start.

Without the companion, delete the tile's file in `/switch/sw2-home-tiles/config/hidden/` to show it again. Each file contains the path of the app it hides. This is also how to get the companion's own tile back. `hidden.txt` is no longer needed, but still works.

Hiding a tile never touches the app's file in `/switch`. Back up `ids.txt` before changing your setup so you keep the link between apps and tiles.

A normal console shutdown removes the tiles the plugin added. The installed content stays on the console, and the tiles return the next time the plugin starts.

## Troubleshooting

**One app is missing.** Check the folder depth. The plugin skips `/switch/Tools/Example/Example.nro` and does not support system modules. Close the app before replacing or removing it.

**No new tiles appear.** The plugin needs a compatible installed application to create new tiles. Finding an app in `ids.txt` only means the scanner saw it, not that installation succeeded.

**Tiles disappeared after a shutdown or plugin stop.** A normal shutdown or clean plugin stop removes the tiles it manages. They return the next time the plugin starts. Always close the running app before stopping or updating the plugin.

**Reporting a problem?** Include the firmware version, kaiHEN version, file type and a description of what happened. Do not upload raw logs from `/switch/sw2-home-tiles/logs/` or the contents of `config/`. They can contain private keys, license data and console-specific files.

## Development

The release ships the kaiHEN plugin, its launcher and the companion NRO. The legacy CivSwitchNativeLoader mounter remains the default `make` target. To build any of them, install devkitPro with devkitA64 and libounce, and check out [sw2-log-lib](https://github.com/ItsNerisma/sw2-log-lib) next to this repository.

```sh
make check test
```

```sh
make kaihen
```

```sh
make manager
```

`make manager` builds `build/sw2-tile-manager.nro` and needs [sw2-notify-lib](https://github.com/ItsNerisma/sw2-notify-lib) next to this repository too. `make kaihen` downloads the pinned [okaihen f4997d1](https://github.com/HerXayah/okaihen/tree/f4997d13dc85d13e5b2ba3d7ca7634497fa5dbdb) library and writes the plugin to `build/kaihen/plugins/sw2-home-tiles/`. The host tests simulate console services and cannot verify HOME behavior on hardware. Run `make` for the legacy build.

## Credits

- [sw2-nro-forwarder](https://github.com/ImDella/sw2-nro-forwarder) (GPL-2.0): Switch 2 file formats and NPDM handling.
- [stb](https://github.com/nothings/stb) (public domain or MIT): fonts and icons in the companion NRO.

## License

GPL-2.0-only
