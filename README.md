# sw2-nro-mounter

Mount homebrew NSOs and NROs as launchable Home Menu titles on Nintendo
Switch 2. Each file gets an icon and a name in the menu. An NSO is embedded
directly as the Program NCA's `main` and launched by the system like any
application. An NRO uses a generic stub NSO (embedded in the generated Program
NCA) that maps the target NRO into its own Application process through
`ldr:ro` and runs it. The loader replaces the stock RO title with an NSO RO
that serves `ldr:ro` and `ro:dmnt` and never registers `ro:1`; the stub
requires `ldr:ro` for that reason.

## Status

Both NSOs are implemented and build:

- `build/mounter.nso`: loader child that scans the SD card, builds three
  plaintext NCAs per `.nso` or `.nro` file, registers them through NCM/NS,
  intercepts application launches to patch their FS policy bit 63, removes a
  tile when its file leaves the directory, and unmounts every tile on a normal
  console shutdown.
- `build/stub.nso`: generic forwarder embedded in the Program NCA of NRO
  titles; it maps `/nro-mounter/<title-id>.nro` and calls its homebrew ABI
  entry point. NSO titles embed the NSO itself as `main` instead.

`make check`, `make test` (host format and sync tests) and `make` pass. Console
end-to-end qualification is still pending: the NCM/NS command path, the PM
hook and the runtime FS patches are built from the SeedSwap/Goldleaf/
CivSwitchNativeLoader references, not yet observed on the console.

## Prerequisites

- devkitPro with devkitA64
- libounce installed under `$DEVKITPRO/libounce` (default `/opt/devkitpro`)
- `elf2nso` under `$DEVKITPRO/tools/bin`
- An installed Switch 2 Application to borrow a donor NPDM and its signed
  `code_info` from, or a donor `main.npdm` plus `codeinfo.bin` on the SD card
  as a fallback (see below)

No CivSwitchNativeLoader checkout is needed to build. At runtime the mounter
expects to be started as a loader child, which performs the `ro:1` handshake
and provides the SM proxy, FS-memory endpoint and `DanseConfig`.

## Build and checks

```
make          # build/mounter.nso + build/stub.nso
make check    # syntax check both NSOs' C sources
make test     # host tests: NRO/NPDM parsers, NCA encoders, sync logic
make clean
```

The mounter embeds `build/stub.nso` as a read-only blob at build time.

## SD card layout

- `/nro-mounter/*.nso`: NSO0 files mounted directly as the Program NCA's
  `main`. An NSO has no NRO ASET section: its display name is the filename
  stem, author/version default to `Homebrew` / `1.0.0`, and the icon is the
  built-in default. It runs under the donor NPDM's permissions; the mounter's
  launch hook still sets FS policy bit 63 for SD card access.
- `/nro-mounter/*.nro`: NRO files mounted through the stub. A file with an
  arbitrary name is renamed to `<title-id>.nro`; an NSO is renamed to
  `<title-id>.nso`. A file already named with a 16-hex-digit title id in the
  donor range keeps its name. Files named with a pre-0x2000 id (inside the
  mounter range but not aligned to 0x2000) are treated as unnumbered and
  renamed to the first free title id; 16-hex names outside the range are
  ignored. NRO metadata and the icon come from the NRO ASET section (NACP
  name/author/version and a 256x256 baseline JPEG icon).
- `/nro-mounter/donor.npdm`: optional fallback Switch 2 Application
  `main.npdm` used as the template for every forwarder. A fallback donor also
  needs a `codeinfo.bin` sibling (the 0x1A4-byte signed CodeVerificationData),
  for example `/nro-mounter/codeinfo.bin`. At startup the mounter first reads
  `/main.npdm` and its signed `code_info` from an installed Application through
  `fsp-ldr` `OpenCodeFileSystem` and keeps both in RAM, so no donor file is
  needed when a suitable game is installed. If that fails, it looks in
  SeedSwap host folders (`/switch/seedswap/hosts/<tid>/main.npdm`) and the
  sw2-nro-forwarder fallbacks (`/switch/sw2-nro-forwarder/main.npdm`,
  `/switch/main.npdm`, `/main.npdm`), each with a sibling `codeinfo.bin`.
- `/mounter/logs/YYYY-MM-DD.log` and `/stub/logs/YYYY-MM-DD.log`: daily
  runtime logs (UTC), appended across launches with a timestamp per line.

A donor NPDM is accepted when its ACID has Application memory region, its
ProgramIdMin/Max range covers the allocated title ids, and its SAC grants
`fsp-srv`. NRO titles additionally need `ldr:ro` in the donor SAC so the stub
can map the NRO; a donor that declares only `ro:1` is treated as lacking the
service, so NRO files are skipped while NSO files still mount. Title ids are
allocated from `0x0400F00000000000 + index * 0x2000`, re-based to the first
stride-aligned id in the donor ACID range when the preferred base is outside
it. Each tile owns `[id, id + 0x2000)`: the base id, its update id `id |
0x800`, and its DLC base `id + 0x1000`.

## Runtime flow

1. The mounter attaches to the loader (`ro:1`, SM proxy, FS-memory endpoint,
   optional FS process handle and `DanseConfig`) and mounts `sdmc:`. It then
   lists installed Applications through NCM, opens each candidate's CodeFS
   through `fsp-ldr` and reads its `/main.npdm` and signed `code_info`; the
   first valid Application donor stays in RAM. If none is found it falls back
   to the SD donor paths above. Finally it scans `/nro-mounter/`.
2. Before mounting titles, the mounter verifies the firmware 23.0.1 FS text
   sites and applies its in-memory patches to the FS process: the NCA header
   validation bypasses, the bypass of the AES-XTS header layer so plaintext
   NCA headers reach those checks, the mode-1/mode-0 reader fallback, a
   CodeVerificationData placement hook built from eleven zero code caves, and
   the external-key and mount-registry patches. Any mismatch aborts the mount;
   a partial failure on a fresh apply restores what that call changed.
3. For each file it builds a plaintext Program NCA (ExeFS PFS0 with `main` —
   the NSO itself for `.nso`, the stub NSO for `.nro` — and the patched donor
   NPDM, plus a placeholder RomFS), a Control NCA (IVFC RomFS with
   `control.nacp` and `icon_AmericanEnglish.dat`) and a Meta NCA (CNMT linking
   Program and Control). The Program NCA header is marked with the `IWasHere`
   marker: the donor code_info signature, code_info hash and a SHA-256 bound
   hash of the header body, matching what the FS hook expects.
4. It writes each NCA through the NCM placeholder flow, sets and commits the
   NCM content meta, and pushes the NS application record
   (`PushApplicationRecord`, cmd 16 on IApplicationManagerInterface). The
   SdCard storage is tried first, then BuiltInUser; an existing meta key is
   kept on its current storage when re-registered.
5. At startup, before the first directory scan, the mounter lists installed
   Application metas in its title id range (including pre-0x2000 ids) on
   SdCard then BuiltInUser and adopts only titles positively identified as
   mounter-authored: version 0, `Full` install, and a stored 0x60-byte meta
   whose fixed header, extended header and Meta/Program/Control ContentInfo
   layout exactly match `ncaBuildInstallMeta` for that id. Unknown titles are
   logged and left untouched; NCM list/read errors skip the title, and NS
   records are never used as evidence for deletion. Adopted titles are
   reconciled against the directory: unchanged NCAs re-register idempotently,
   changed content replaces the old registration, orphans and cross-storage
   duplicates are removed, and a same-id duplicate keeps the first storage.
6. A `pm:dmnt` hook intercepts application launches. When the program id is
   one of the mounter's mounted titles, it sets bit 63 in that PID's FS policy
   mask through the FS-memory endpoint, then calls `StartProcess` for every
   launch.
7. An NSO title starts directly as the Application process under the donor
   NPDM. An NRO title starts the stub, which reads its own program id, derives
   `sdmc:/nro-mounter/<title-id>.nro`, maps the NRO with `ldr:ro` and enters it
   with a homebrew ABI config list (heap override, argv, applet type, random
   seed, HOS version 23.0.1). The list also carries the initialized `ldr:ro`
   session as an `EntryType_OverrideService` entry, so the target resolves
   `ldr:ro` through `smGetServiceOverride` without a service-manager lookup.
8. Every 5 seconds the mounter rescans the directory: new files are mounted,
   removed files are unmounted (NS records deleted, NCM meta and NCAs removed,
   cached control data invalidated), and changed file sizes trigger a rebuild.
   A rebuild first builds the new NCA set and compares its three content ids
   with the existing registration: identical ids re-register in place; changed
   content replaces the old registration. To keep a file on the card without
   a tile, rename it so its name no longer ends in `.nro` or `.nso` (for
   example `0400f00000000000.nro.disabled`); renaming it back remounts the
   same title id.
9. A `psc:m` power-management module receives PSC state requests. On
   `ReadyShutdown` it unmounts every mounted title before acknowledging, so a
   normal console shutdown leaves no tiles behind; sleep only acknowledges the
   request and keeps the tiles mounted.

## Known limits

- Donor extraction reads `/main.npdm` through CodeFS, not raw content
  storage: installed NCAs are still encrypted/opaque (`NHR0`), so no key or
  NCA decryption is involved. The CodeFS borrow was measured on system titles
  (storage 3); extracting from user-installed games (storage 4/5) is built but
  not yet console-qualified. If no installed Application yields a valid donor,
  the SD fallback (`sdmc:/nro-mounter/donor.npdm` plus its sibling
  `codeinfo.bin`) still applies.
- NCM/NS command ids, the PM FS-memory policy offsets and the FS runtime
  patch sites target firmware 23.0.1 exactly; the mounter refuses to patch
  any other FS text and needs console confirmation.
- The unmount path and the PSC shutdown hook are not console-qualified yet.
  PSC registration uses module id 706 with dependencies on NS and FS, and the
  NS deletion commands are assumed identical to the registration commands. A
  live Home Menu refresh after an unmount is also unverified; a reboot shows
  the updated list.
- The stub loads one NRO per launch and does not implement the homebrew
  `NextLoadPath` chain (so `envSetNextLoad` is unavailable inside the target).
- The RO server binds one `ldr:ro` session per PID and refuses a second
  `Initialize` on that session or a second session for the same PID. The stub
  passes its already-initialized session as an override, so a target that calls
  `ldrRoInitialize()` again fails; such NROs must use the override handle
  directly. `ro:1` is never served, so `ro1Initialize()` also fails, and the
  NSO RO's limited interface means kaiHEN HEN sessions, JIT commands and
  plugins are not supported.
- An NRO icon that is not a 256x256 baseline JPEG uses the built-in default
  icon instead of being converted.
- NROs without a NACP name use the original filename stem for the first mount
  and `Homebrew` after a rename/reboot.
- NSO titles have no NACP or icon of their own: they use the filename stem,
  `Homebrew`, `1.0.0` and the default icon.
- A mounted NSO must be a standalone NSO0 application (not an NRO renamed). It
  runs with the donor NPDM's service access control; the loader's per-child
  SM proxy handshake (`ro:1`) is not available to a Home Menu application, so
  the donor must already declare the services the NSO opens.
- The mounter reserves a 32 MiB heap and builds each NCA in memory (about three
  times the NSO size at peak): NSOs larger than roughly 10 MiB fail to mount.
- The SD donor fallback requires a signed `codeinfo.bin` sibling; a donor
  NPDM alone is rejected before any title is mounted.

## Runtime dependency

This project produces NSOs intended to run as children of
[CivSwitchNativeLoader](https://github.com/ItsNerisma/CivSwitchNativeLoader),
which provides the TCP port 6767 loader and elevated privileges via kaiHEN on
firmware 23.0.1.

## Credits

- [sw2-nro-forwarder](https://github.com/ImDella/sw2-nro-forwarder) (GPL-2.0):
  plaintext Switch 2 NCA/PFS0/RomFS/CNMT layouts and NPDM handling.
- [CivSwitchNativeLoader](https://github.com/ItsNerisma/CivSwitchNativeLoader)
  (MIT): `ro:1` child handshake, FS-memory endpoint protocol and FS policy
  scan constants.

## License

GPL-2.0-only
