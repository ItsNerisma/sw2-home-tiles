# sw2-home-tiles

Mount homebrew NSOs and NROs as launchable Home Menu titles on Nintendo
Switch 2. Each file gets an icon and a name in the menu. An NSO is embedded
directly as the Program NCA's `main` and launched by the system like any
application. For NRO titles, the mounter embeds `nro-host.nso` as `main`.
The NRO host maps the target NRO into its own Application process through
`ldr:ro` and runs it. The loader replaces the stock RO title with an NSO RO
that serves `ldr:ro` and `ro:dmnt` and never registers `ro:1`; the NRO host
requires `ldr:ro` for that reason.

## Status

Both NSOs are implemented and build:

- `build/sw2-home-tiles.nso`: loader child that mounts every `.nro` and `.nso` of
  `/switch`, builds three plaintext NCAs per file, registers them through
  NCM/NS with stable title ids recorded in `/switch/sw2-home-tiles/config/ids.txt`, intercepts
  application launches to patch their FS policy bit 63, removes a tile when its
  file disappears or the title is hidden, and unmounts every tile on a normal
  console shutdown.
- `build/nro-host.nso`: generic forwarder embedded in the Program NCA of NRO and
  sys module titles; it looks up its own program id in `/switch/sw2-home-tiles/config/ids.txt`,
  falling back to `ids.txt.tmp`. It maps an NRO and calls its homebrew ABI
  entry point, or sends a sys module NSO to the loader and exits. Application
  NSOs are embedded as `main` instead.

`make check`, `make test` (host format, title-file and sync tests) and `make`
pass. Console qualification on 2026-12-21 covers mounting, unmounting, launching
NRO and application NSO titles, unmounting on shutdown and remounting at
autostart, with the earlier `titles.txt` list. The `/switch` scan, hiding, sys
module launch and deletion detection are **not yet qualified on console**. The
NCM/NS command path, the PM hook and the runtime FS patches target firmware
23.0.1 exactly.

## Prerequisites

- devkitPro with devkitA64
- libounce installed under `$DEVKITPRO/libounce` (default `/opt/devkitpro`)
- `elf2nso` under `$DEVKITPRO/tools/bin`
- a `sw2-log-lib` checkout next to this one, or its path in `make SW2LOG=<path>`
- An installed Switch 2 Application to borrow a donor NPDM and its signed
  `code_info` from, or a donor `main.npdm` plus `codeinfo.bin` on the SD card
  as a fallback (see below)

No CivSwitchNativeLoader checkout is needed to build. At runtime the mounter
expects to be started as a loader child, which performs the `ro:1` handshake
and provides the SM proxy, FS-memory endpoint and `DanseConfig`.

## Build and checks

```
make          # build/sw2-home-tiles.nso + build/nro-host.nso
make check    # syntax check both NSOs' C sources
make test     # host tests: NRO/NPDM parsers, NCA encoders, title files, sync logic
make clean
```

The mounter embeds `build/nro-host.nso` as a read-only blob at build time.

## SD card layout

- `/switch/*.nro`, `/switch/*.nso` and the same files one folder below
  (`/switch/<folder>/`): the homebrew to mount. Deeper files and names starting
  with `.` are ignored. The directories are scanned every 5 seconds; a new or
  changed file is applied once two scans see the same size and mtime, so an
  upload is applied about 5 to 10 seconds after the last write. At startup the
  first scan applies immediately. A folder that cannot be listed keeps its
  titles. At most `MOUNTER_TITLE_ID_COUNT` (256) files are accepted, and
  paths may be at most 255 bytes long.
- `/switch/sw2-home-tiles/sw2-home-tiles.nso`: the recommended place for the
  mounter. If you rename an existing installation, update the path in the
  loader's autostart list as well. The mounter recognizes its own
  image and does not mount it as a title. It creates the `config/` folder next
  to it, which is too deep for the `/switch` scan.
- `/switch/sw2-home-tiles/config/hidden/<16 hex title id>`: a title that must not be mounted.
  The file's content (its path) is only informative. Create it to hide a title,
  delete it to show the title again with the same id. The mounter creates it
  when a tile is deleted from the Home Menu.
- `/switch/sw2-home-tiles/config/ids.txt`: the mounter-managed association file. It starts with
  a `#` comment and then has one line per title id:
  `<16 hex>\t<path>\t<name>\t<author>`. For an NRO, `<name>` and `<author>`
  are the NACP name and author (the author defaults to `Homebrew` when the
  NACP leaves it empty); for an NSO, or an NRO without a NACP name, they are
  the filename stem and an empty author. Tabs, CR and LF in the identity are
  written as spaces. Each association stays in the file even when its line
  disappears or is hidden, so the id remains reserved for that homebrew.
  To force a title id, edit the path on its line by hand (for example after
  moving a file) or bind a new path to an existing id; the mounter rereads
  `ids.txt` when its size or mtime changes. `ids.txt` is trusted only when it
  opens and reads completely and every record is valid: at least one
  association line, an id inside the donor range aligned to 0x2000, no
  duplicate id and no duplicate path (case-insensitive). If it is unreadable,
  has a malformed or too-long line, an invalid or duplicate id, a duplicate
  path or only its header, it is untrusted: the mounter keeps the associations
  already in memory (none at startup), mounts only files whose path is bound
  there, assigns no new or moved id, does not write the file and logs once to
  ask for a fix. The state is re-evaluated on the next size or mtime change.
  If `ids.txt` and a stale `ids.txt.tmp` coexist, `ids.txt` wins and the
  temporary file is removed and logged. The mounter writes the file only when
  an association changes: it writes `ids.txt.tmp`, checks flush, fsync, close
  and device commit, removes `ids.txt` if present (a failure other than ENOENT
  aborts), renames the temporary file and commits again. A failure before the
  replacement leaves `ids.txt` untouched; the associations stay in memory for
  the next poll. At load time, if `ids.txt` is absent but `ids.txt.tmp` exists,
  the mounter loads the temporary file and renames it to `ids.txt`; if that
  rename fails, the temporary file is never rewritten or truncated, writes and
  new or moved ids are frozen, and the rename is retried every poll.
- NSO files are of two kinds, detected from their code:
  - A **sys module** (loader child) loads the attach magic `SMH1` or `SMF1` of
    the loader handshake. Its tile runs the NRO host, which sends the file to the
    loader on `127.0.0.1:6767`; the loader must be running and each launch
    starts a new instance.
  - Any other NSO is an **application**, copied into the Program NCA as `main`.
    It runs under the donor NPDM's permissions; the launch hook still sets FS
    policy bit 63 for SD card access.

  The mounter's own image and the loader's (attach magic plus `mig:usr`) are
  never mounted. An NSO has no icon or name of its own: its name is the
  filename stem, or the folder name for `homebrew.nso` and `main.nso`, with the
  default icon, author `Homebrew` and version `1.0.0`.
- NRO files are mounted through the NRO host and are never renamed or moved. Their
  display name and icon come from the NRO ASET section (NACP
  name/author/version, with author defaulting to `Homebrew` and version to
  `1.0.0` when the NACP leaves them empty, and a 256x256 baseline JPEG icon);
  an NRO without a NACP name uses its filename stem and the default author.
- `/switch/sw2-home-tiles/config/donor.npdm`: optional fallback Switch 2 Application
  `main.npdm` used as the template for every forwarder. A fallback donor also
  needs a `codeinfo.bin` sibling (the 0x1A4-byte signed CodeVerificationData),
  for example `/switch/sw2-home-tiles/config/codeinfo.bin`. At startup the mounter first reads
  `/main.npdm` and its signed `code_info` from an installed Application through
  `fsp-ldr` `OpenCodeFileSystem` and keeps both in RAM, so no donor file is
  needed when a suitable game is installed. If that fails, it looks in
  SeedSwap host folders (`/switch/seedswap/hosts/<tid>/main.npdm`) and the
  sw2-nro-forwarder fallbacks (`/switch/sw2-nro-forwarder/main.npdm`,
  `/switch/main.npdm`, `/main.npdm`), each with a sibling `codeinfo.bin`.
- `/switch/sw2-home-tiles/logs/`: the mounter appends to `YYYY-MM-DD.log`
  and the NRO host to `YYYY-MM-DD-nro-host.log`. Both use UTC timestamps.

A donor NPDM is accepted when its ACID has Application memory region, its
ProgramIdMin/Max range covers the allocated title ids, and its SAC grants
`fsp-srv`. NRO titles additionally need `ldr:ro` in the donor SAC so the NRO host
can map the NRO (a donor that declares only `ro:1` is treated as lacking it),
and sys module titles need `bsd:u` or `bsd:s`. Files whose service is missing
are skipped. Title ids are
allocated from `0x0400F00000000000 + index * 0x2000`, re-based to the first
stride-aligned id in the donor ACID range when the preferred base is outside
it. Each tile owns `[id, id + 0x2000)`: the base id, its update id `id |
0x800`, and its DLC base `id + 0x1000`. Associations are persisted in
`ids.txt`; title ids of adopted installed tiles are never handed to a new
entry while they are installed.

## Runtime flow

1. The mounter attaches to the loader (`ro:1`, SM proxy, FS-memory endpoint,
   optional FS process handle and `DanseConfig`) and mounts `sdmc:`. It then
   lists installed Applications through NCM, opens each candidate's CodeFS
   through `fsp-ldr` and reads its `/main.npdm` and signed `code_info`; the
   first valid Application donor stays in RAM. If none is found it falls back
   to the SD donor paths above. Finally it reads `/switch/sw2-home-tiles/config/ids.txt` (or
   `ids.txt.tmp` when `ids.txt` is absent).
2. Before mounting titles, the mounter verifies the firmware 23.0.1 FS text
   sites and applies its in-memory patches to the FS process: the NCA header
   validation bypasses, the bypass of the AES-XTS header layer so plaintext
   NCA headers reach those checks, the mode-1/mode-0 reader fallback, a
   CodeVerificationData placement hook built from eleven zero code caves, and
   the external-key and mount-registry patches. Any mismatch aborts the mount;
   a partial failure on a fresh apply restores what that call changed.
3. For each listed file whose path has a title id it builds a plaintext
   Program NCA (ExeFS PFS0 with `main` and the patched donor NPDM, plus a
   placeholder RomFS), a Control NCA (IVFC RomFS with `control.nacp` and
   `icon_AmericanEnglish.dat`) and a Meta NCA (CNMT linking Program and
   Control). `main` is the application NSO itself or `nro-host.nso` for NRO
   and sys module titles. The Program NCA header carries the `IWasHere` marker:
   the donor code_info signature, code_info hash and a SHA-256 bound hash of
   the header body, matching what the FS hook expects.
4. It writes each NCA through the NCM placeholder flow, sets and commits the
   NCM content meta, and pushes the NS application record
   (`PushApplicationRecord`, cmd 16 on IApplicationManagerInterface). The
   SdCard storage is tried first, then BuiltInUser; an existing meta key is
   kept on its current storage when re-registered.
5. At startup, before the first scan, the mounter lists installed
   Application metas in its title id range (including pre-0x2000 ids) on
   SdCard then BuiltInUser and adopts only titles positively identified as
   mounter-authored: version 0, `Full` install, and a stored 0x60-byte meta
   whose fixed header, extended header and Meta/Program/Control ContentInfo
   layout exactly match `ncaBuildInstallMeta` for that id. Unknown titles are
   logged and left untouched, and NS records are never used as evidence for
   deletion. A meta database that cannot be opened is treated as unavailable
   and does not disable id allocation. If listing, pagination or reading fails
   on an opened storage, or a listed title in the range cannot be read, its id
   is protected when known and new id allocation (rule 3) is disabled for the
   whole session, logged once. Adopted titles are reconciled against
   the files of `/switch`: unchanged NCAs re-register idempotently, changed content
   replaces the old registration, orphans (installed titles with no visible
   present entry) and cross-storage duplicates are removed, and a same-id
   duplicate keeps the first storage. Adopted title ids are protected from
   being allocated to a different listed entry.
6. A `pm:dmnt` hook intercepts application launches. When the program id is
   one of the mounter's mounted titles, it sets bit 63 in that PID's FS policy
   mask through the FS-memory endpoint, then calls `StartProcess` for every
   launch. The hook is armed before the first tile is mounted and runs on its
   own thread, so mounting never delays a launch. If that thread cannot be
   created, the main thread serves launches between two sync polls.
7. An application NSO title starts directly as the Application process under
   the donor NPDM. Other titles start the NRO host, which reads its own program id
   and looks up the path bound to that id in `sdmc:/switch/sw2-home-tiles/config/ids.txt`,
   falling back to `ids.txt.tmp`; the NRO host logs which files it read and each
   result. For a `.nso` path it sends the file to the loader, logs the answer
   and exits. For a `.nro` path it maps the NRO with `ldr:ro` and enters it
   with a homebrew ABI config list (heap override, argv, applet type, random
   seed, HOS version 23.0.1). The list carries the initialized `ldr:ro` session
   as an `EntryType_OverrideService` entry, so the target resolves `ldr:ro`
   through `smGetServiceOverride`. If the lookup fails, the NRO host logs the
   reason and exits through the normal applet exit path.
8. Every 5 seconds, or after 1 second while a new or changed file is settling
   (ten quick polls at most in a row), the mounter first checks that the NCM meta and contents of
   each mounted title still exist. A title that vanished was deleted from the
   Home Menu: its hidden marker is written and the leftover record removed. A
   storage that cannot be queried changes nothing. Deletions made while the
   mounter is not running are not detected. A title whose contents are already
   missing at startup was left by an interrupted removal: it is repaired, not
   hidden.

   It then reloads `ids.txt` if its size or mtime changed, scans `/switch`,
   assigns title ids, reads the hidden markers, flushes `ids.txt`, and removes
   and adds titles. A new or moved association whose write fails is not mounted
   until a later poll persists it. Each poll refreshes the Home Menu once,
   after all of its registrations and removals, rather than after every tile. Each file gets a title id by these rules: a
   path already bound in `ids.txt` keeps its id; otherwise an association with
   the same identity whose id no other current file uses is moved to the new
   path; otherwise the first free index allowed by the donor and not held by an
   adopted title gets a new association (in path order). A hidden title keeps
   its id and has no tile. A rebuild compares the three content ids with the
   existing registration: identical ids leave the tile untouched (a title
   adopted at startup is registered again once), changed content replaces it.
   A failed mount is retried after 5 seconds, 30 seconds, then every 5 minutes,
   or as soon as the file changes. A moved file is briefly unmounted until it is seen stable at
   its new path.
9. A `psc:m` power-management module receives PSC state requests. On
   `ReadyShutdown` it retracts every mounted title's Home Menu record before
   acknowledging, so a normal console shutdown leaves no tiles behind. The
   installed contents (meta and NCAs) are kept, so the next boot adopts them
   and re-registers each tile without rebuilding its NCAs. Sleep only
   acknowledges the request and keeps the tiles mounted.

## Known limits

- Donor extraction reads `/main.npdm` through CodeFS, not raw content
  storage: installed NCAs are still encrypted/opaque (`NHR0`), so no key or
  NCA decryption is involved. The CodeFS borrow was measured on system titles
  (storage 3); extracting from user-installed games (storage 4/5) is built but
  not yet console-qualified. If no installed Application yields a valid donor,
  the SD fallback (`sdmc:/switch/sw2-home-tiles/config/donor.npdm` plus its sibling
  `codeinfo.bin`) still applies.
- NCM/NS command ids, the PM FS-memory policy offsets and the FS runtime
  patch sites target firmware 23.0.1 exactly; the mounter refuses to patch
  any other FS text. These paths are console-qualified only on that firmware.
- PSC registration uses module id 706 with dependencies on NS and FS, and the
  NS deletion commands are assumed identical to the registration commands.
  The unmount path and PSC shutdown hook are console-qualified for the cases
  listed under Status as of 2026-12-21; a live Home Menu refresh after an
  unmount and sleep behavior remain unverified. Keeping a title's contents
  across a clean shutdown so the next boot re-registers it without rebuilding
  is new and not yet console-qualified: if the system drops the kept contents,
  adoption falls back to a full rebuild.
- The NRO host loads one NRO per launch and does not implement the homebrew
  `NextLoadPath` chain (so `envSetNextLoad` is unavailable inside the target).
- The RO server binds one `ldr:ro` session per PID and refuses a second
  `Initialize` on that session or a second session for the same PID. The NRO host
  passes its already-initialized session as an override, so a target that calls
  `ldrRoInitialize()` again fails; such NROs must use the override handle
  directly. `ro:1` is never served, so `ro1Initialize()` also fails, and the
  NSO RO's limited interface means kaiHEN HEN sessions, JIT commands and
  plugins are not supported.
- An NRO icon that is not a 256x256 baseline JPEG uses the built-in default
  icon instead of being converted.
- NROs without a NACP name use the filename stem as their display name and
  identity; NSO titles have no NACP or icon of their own: they use the
  filename stem, `Homebrew`, `1.0.0` and the default icon.
- NSO titles and NROs without a NACP name are identified by that display name
  (with an empty author). A different homebrew with the same name can therefore
  take over the id, and the hidden state, of a removed one.
- Associations are never recycled: after 256 distinct identities no new title
  gets an id until lines are removed from `ids.txt` by hand.
- Sys module detection depends on the loader handshake constants; a protocol
  change needs a matching update.
- Paths are limited to 255 bytes and may not contain tabs;
  identity fields are limited to the NACP sizes (511 bytes for the name, 255
  for the author). Manual edits to `ids.txt` are noticed when its size or mtime
  changes.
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
