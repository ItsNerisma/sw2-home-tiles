<div align="center">

<img src="src/manager/icon.jpg" width="112" alt="Home Tiles icon">

# sw2-home-tiles

**Launch Switch 2 homebrew directly from the HOME Menu.**

[Everyday use](#everyday-use) · [Troubleshooting](#troubleshooting) · [Development](#development)

</div>

The kaiHEN plugin watches the `switch` folder on your SD card. Each supported app gets its own HOME tile. Select it to launch the app, like WebFile Manager below. The optional **Home Tiles** app, next to it, chooses which tiles appear.

![Switch 2 HOME Menu with the tiles of two homebrew, WebFile Manager and Home Tiles](docs/home-menu.jpg)

> [!WARNING]
> This experimental build targets firmware 23.0.1. It changes system behavior in memory and writes to the console's title database. Stopping the plugin does not undo all changes. Keep backups and do not run the legacy mounter alongside it.

## Install

You need a recent [kaiHEN](https://github.com/ouncebrew/kaihen) build on the console. This plugin needs cooperative plugin stop (`pluginServiceAcceptExit`) and protocol 14 (`henGetFilesystemProcess`); the `20261201.1` release predates the first.

1. Download `sw2-home-tiles.nso`, `sw2-tile-launcher.nro` and `sw2-tile-manager.nro` from the [latest release](https://github.com/ItsNerisma/sw2-home-tiles/releases/latest).
2. Put the plugin `sw2-home-tiles.nso` in `/kaihen/plugins/sw2-home-tiles/` on the SD card.
3. If you use the optional hbmenu proxy, also put the launcher `sw2-tile-launcher.nro` in `/kaihen/plugins/sw2-home-tiles/`. It is a helper for that proxy, not a homebrew to mount.
4. Put the homebrew NRO and NSO files you want as tiles in `/switch` or one folder below it. The plugin does not scan `/kaihen`.
5. Optional: to choose which tiles appear, put `sw2-tile-manager.nro` in `/switch/sw2-home-tiles/`. It gets its own tile, named **Home Tiles**.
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
| Hide a tile without moving the app | Open **Home Tiles**, select the app and press A. Press A again to show it. You can also delete the tile from the HOME Menu. |

### Choose which tiles appear

**Home Tiles** lists your homebrew with their icons, and dims the hidden ones. The HOME Menu follows within about five seconds while the plugin is running, or the next time it starts.

A tile deleted from the HOME Menu, like any other software, also appears there as hidden, so you can bring it back. The app's file stays on the SD card. Keep the plugin running for at least five seconds after deleting a tile, otherwise the tile returns the next time the plugin starts.

The app does not list itself. If you delete its own tile from the HOME Menu, delete its marker as described below to get it back.

<details>
<summary>Without the app, or if you used <code>hidden.txt</code></summary>

Each hidden tile has a file in `/switch/sw2-home-tiles/config/hidden/`, named after its 16-digit ID in `ids.txt`. Open these files to see which app each one hides, and delete one to bring its tile back.

You no longer need `hidden.txt`. The plugin still reads an existing one, and showing a listed app in **Home Tiles** clears its line. Files in `hidden/` named after a homebrew, such as `Example.nro`, still work too.

</details>

Hiding or removing a tile also deletes the content the plugin installed for it, and showing it again installs that content again. The app's file in `/switch` is never touched. With the hbmenu proxy, the installed content of an NRO stays on the console. Back up `ids.txt` before changing your setup so you keep the link between apps and tiles.

A normal console shutdown removes the tiles the plugin added. The installed content stays on the console, and the tiles return the next time the plugin starts.

## Troubleshooting

**One app is missing.** Check the folder depth. The plugin skips `/switch/Tools/Example/Example.nro` and does not support system modules. Close the app before replacing or removing it.

**No new tiles appear.** The plugin needs a compatible installed application to create new tiles. Finding an app in `ids.txt` only means the scanner saw it, not that installation succeeded.

**Tiles disappeared after a shutdown or plugin stop.** A normal shutdown or clean plugin stop removes the tiles it manages. They return the next time the plugin starts. Always close the running app before stopping or updating the plugin.

**Reporting a problem?** Include the firmware version, kaiHEN version, file type and a description of what happened. Do not upload raw logs from `/switch/sw2-home-tiles/logs/` or the contents of `config/`. They can contain private keys, license data and console-specific files.

## Development

The release ships the kaiHEN plugin, its launcher and the Home Tiles app. The legacy CivSwitchNativeLoader mounter remains the default `make` target. To build any of them, install devkitPro with devkitA64 and libounce, and check out [sw2-log-lib](https://github.com/ItsNerisma/sw2-log-lib) next to this repository.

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
- [stb](https://github.com/nothings/stb) (public domain or MIT): fonts and icons in the Home Tiles app.

## License

GPL-2.0-only
