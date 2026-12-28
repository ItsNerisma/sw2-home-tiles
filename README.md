<div align="center">

# sw2-home-tiles

**Launch Switch 2 homebrew directly from the HOME Menu.**

[Everyday use](#everyday-use) · [Troubleshooting](#troubleshooting) · [Development](#development)

</div>

The kaiHEN plugin watches the `switch` folder on your SD card. Each supported app gets its own HOME tile. Select it to launch the app, just like WebFile Manager below.

![Switch 2 HOME Menu with the WebFile Manager homebrew tile selected](docs/home-menu.jpg)

> [!WARNING]
> This experimental build targets firmware 23.0.1. It changes system behavior in memory and writes to the console's title database. Stopping the plugin does not undo all changes. Keep backups and do not run the legacy mounter alongside it.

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
| Hide a tile without moving the app | Find its ID in `/switch/sw2-home-tiles/config/ids.txt`. Create an empty file named with that 16-digit ID inside `/switch/sw2-home-tiles/config/hidden/`. Delete the empty file to show the tile again. |

Removing an NRO hides its tile but leaves the installed content on the console. Removing an NSO also removes its installed content. Back up `ids.txt` before changing your setup so you keep the link between apps and tiles.

## Troubleshooting

**One app is missing.** Check the folder depth. The plugin skips `/switch/Tools/Example/Example.nro` and does not support system modules. Close the app before replacing or removing it.

**No new tiles appear.** The plugin needs a compatible installed application to create new tiles. Finding an app in `ids.txt` only means the scanner saw it, not that installation succeeded.

**Tiles disappeared after stopping the plugin.** A clean stop hides the tiles it manages. They can return the next time it starts. Always close the running app before stopping or updating the plugin.

**Reporting a problem?** Include the firmware version, kaiHEN version, file type and a description of what happened. Do not upload raw logs from `/switch/sw2-home-tiles/logs/` or the contents of `config/`. They can contain private keys, license data and console-specific files.

## Development

The kaiHEN plugin and the legacy CivSwitchNativeLoader mounter are separate builds. The default Make target is the legacy one. Both rely on the shared `sw2-log-lib` project, which is not included in this repository. The host tests simulate console services and cannot verify HOME behavior on hardware.

## Credits

- [sw2-nro-forwarder](https://github.com/ImDella/sw2-nro-forwarder) (GPL-2.0): Switch 2 file formats and NPDM handling.
- [CivSwitchNativeLoader](https://github.com/ItsNerisma/CivSwitchNativeLoader) (MIT): loader integration for the legacy build.

## License

GPL-2.0-only
