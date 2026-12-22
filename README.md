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

- `build/mounter.nso`: loader child that reads `/nro-mounter/titles.txt`,
  builds three plaintext NCAs per listed `.nso` or `.nro` file, registers them
  through NCM/NS with stable title ids recorded in `/nro-mounter/ids.txt`,
  intercepts application launches to patch their FS policy bit 63, removes a
  tile when its line disappears or its file is missing, and unmounts every
  tile on a normal console shutdown.
- `build/stub.nso`: generic forwarder embedded in the Program NCA of NRO
  titles; it looks up its own program id in `/nro-mounter/ids.txt`, falling
  back to `ids.txt.tmp` when `ids.txt` is unreadable or does not list the id,
  maps that NRO and calls its homebrew ABI entry point. NSO titles embed the
  NSO itself as `main` instead.

`make check`, `make test` (host format, title-file and sync tests) and `make`
pass. Console qualification on 2026-12-21 covers adding listed titles,
unmounting by commenting a line, moving a file (rule 2), launching NRO and
NSO titles, unmounting on shutdown and remounting at autostart. The NCM/NS
command path, the PM hook and the runtime FS patches target firmware 23.0.1
exactly; other firmware, donor extraction from user-installed games
(storage 4/5) and a live Home Menu refresh after an unmount remain
unqualified.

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
make test     # host tests: NRO/NPDM parsers, NCA encoders, title files, sync logic
make clean
```

The mounter embeds `build/stub.nso` as a read-only blob at build time.

## SD card layout

- `/nro-mounter/titles.txt`: the user-edited list of homebrew to mount. One
  absolute SD path per line, starting with `/`, for example
  `/switch/webfile/webfile.nro`; the mounter adds `sdmc:` internally. An
  initial UTF-8 BOM is stripped. Leading and trailing spaces, tabs and CR are
  trimmed. Blank lines and lines whose first non-blank character is `#` are
  ignored. Paths must end in `.nro` or `.nso` (case-insensitive), must not
  contain a tab, and may be at most 255 bytes long. A path listed twice
  (compared case-insensitively, as FAT does) is ignored after its first
  occurrence. At most `NRO_MOUNTER_TITLE_ID_COUNT` (256) entries are accepted.
  The file is polled every 5 seconds. A missing file (ENOENT) means no
  entries: every listed tile is unmounted, keeping its id in `ids.txt`. A
  read error other than ENOENT keeps the previous list. A changed file is
  applied only when its size and mtime match the previous poll and stay
  unchanged between the stat before and after reading it, so an upload is
  applied about 5 to 10 seconds after the last write (one poll waits for a
  stable stat). The first poll at startup applies immediately when the stat
  stays stable during the read. Missing files and bad lines are logged once
  when they first appear. A listed path whose file is absent gets no tile and
  no new id; an existing association for that path keeps its id reserved. If
  stat fails with an error other than ENOENT or ENOTDIR, the entry keeps its
  previous state for that poll: it is neither unmounted, mounted nor rebuilt.
- `/nro-mounter/ids.txt`: the mounter-managed association file. It starts with
  a `#` comment and then has one line per title id:
  `<16 hex>\t<path>\t<name>\t<author>`. For an NRO, `<name>` and `<author>`
  are the NACP name and author (the author defaults to `Homebrew` when the
  NACP leaves it empty); for an NSO, or an NRO without a NACP name, they are
  the filename stem and an empty author. Tabs, CR and LF in the identity are
  written as spaces. Each association stays in the file even when its line
  disappears from `titles.txt`, so the id remains reserved for that homebrew.
  To force a title id, edit the path on its line by hand (for example after
  moving a file) or bind a new path to an existing id; the mounter rereads
  `ids.txt` when its size or mtime changes. `ids.txt` is trusted only when it
  opens and reads completely and every record is valid: at least one
  association line, an id inside the donor range aligned to 0x2000, no
  duplicate id and no duplicate path (case-insensitive). If it is unreadable,
  has a malformed or too-long line, an invalid or duplicate id, a duplicate
  path or only its header, it is untrusted: the mounter keeps the associations
  already in memory (none at startup), mounts only entries whose path is bound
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
- NSO files listed in `titles.txt`: NSO0 files mounted directly as the Program
  NCA's `main`. An NSO has no NRO ASET section: its display name is the
  filename stem, author/version default to `Homebrew` / `1.0.0`, and the icon
  is the built-in default. It runs under the donor NPDM's permissions; the
  mounter's launch hook still sets FS policy bit 63 for SD card access. The
  NSO bytes are copied into the Program NCA.
- NRO files listed in `titles.txt`: NRO files mounted through the stub. The
  file is never renamed or moved. Its display name and icon come from the NRO
  ASET section (NACP name/author/version, with author defaulting to `Homebrew`
  and version to `1.0.0` when the NACP leaves them empty, and a 256x256
  baseline JPEG icon); an NRO without a NACP name uses its filename stem and
  the default author. For matching, an NRO without a NACP name uses the
  filename stem with an empty author as identity.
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
0x800`, and its DLC base `id + 0x1000`. Associations are persisted in
`ids.txt`; title ids of adopted installed tiles are never handed to a new
entry while they are installed.

## Runtime flow

1. The mounter attaches to the loader (`ro:1`, SM proxy, FS-memory endpoint,
   optional FS process handle and `DanseConfig`) and mounts `sdmc:`. It then
   lists installed Applications through NCM, opens each candidate's CodeFS
   through `fsp-ldr` and reads its `/main.npdm` and signed `code_info`; the
   first valid Application donor stays in RAM. If none is found it falls back
   to the SD donor paths above. Finally it reads `/nro-mounter/ids.txt` (or
   `ids.txt.tmp` when `ids.txt` is absent).
2. Before mounting titles, the mounter verifies the firmware 23.0.1 FS text
   sites and applies its in-memory patches to the FS process: the NCA header
   validation bypasses, the bypass of the AES-XTS header layer so plaintext
   NCA headers reach those checks, the mode-1/mode-0 reader fallback, a
   CodeVerificationData placement hook built from eleven zero code caves, and
   the external-key and mount-registry patches. Any mismatch aborts the mount;
   a partial failure on a fresh apply restores what that call changed.
3. For each listed file whose path has a title id it builds a plaintext
   Program NCA (ExeFS PFS0 with `main` — the NSO itself for `.nso`, the stub
   NSO for `.nro` — and the patched donor NPDM, plus a placeholder RomFS), a
   Control NCA (IVFC RomFS with `control.nacp` and `icon_AmericanEnglish.dat`)
   and a Meta NCA (CNMT linking Program and Control). The Program NCA header is
   marked with the `IWasHere` marker: the donor code_info signature, code_info
   hash and a SHA-256 bound hash of the header body, matching what the FS hook
   expects.
4. It writes each NCA through the NCM placeholder flow, sets and commits the
   NCM content meta, and pushes the NS application record
   (`PushApplicationRecord`, cmd 16 on IApplicationManagerInterface). The
   SdCard storage is tried first, then BuiltInUser; an existing meta key is
   kept on its current storage when re-registered.
5. At startup, before the first `titles.txt` poll, the mounter lists installed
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
   `titles.txt`: unchanged NCAs re-register idempotently, changed content
   replaces the old registration, orphans (installed titles with no listed
   present entry) and cross-storage duplicates are removed, and a same-id
   duplicate keeps the first storage. Adopted title ids are protected from
   being allocated to a different listed entry.
6. A `pm:dmnt` hook intercepts application launches. When the program id is
   one of the mounter's mounted titles, it sets bit 63 in that PID's FS policy
   mask through the FS-memory endpoint, then calls `StartProcess` for every
   launch.
7. An NSO title starts directly as the Application process under the donor
   NPDM. An NRO title starts the stub, which reads its own program id, looks
   up the path bound to that id in `sdmc:/nro-mounter/ids.txt`, falling back to
   `ids.txt.tmp` when `ids.txt` is unreadable or does not list the id; the
   stub logs which files it actually read and each result. It requires the
   path to end in `.nro`, maps the NRO with `ldr:ro` and enters it with a
   homebrew ABI config list (heap override, argv, applet type, random seed,
   HOS version 23.0.1). If the lookup fails or the path is not an NRO, the
   stub logs the reason and exits through the normal applet exit path. The
   list also carries the initialized `ldr:ro` session as an
   `EntryType_OverrideService` entry, so the target resolves `ldr:ro` through
   `smGetServiceOverride` without a service-manager lookup.
8. Every 5 seconds the mounter polls `titles.txt` and reloads `ids.txt` if
   its size or mtime changed outside the mounter. In each poll it assigns
   title ids, flushes `ids.txt`, then removes and adds titles. A new or moved
   association whose write to `ids.txt` fails is not mounted until a later
   poll persists it, so no tile is registered in NCM under an id missing from
   the SD file; an external reload that drops an unpersisted association
   therefore has no tile to remove. Untrusted `ids.txt` keeps only in-memory
   associations, mounts their bound paths and assigns no new or moved ids.
   Each valid entry gets a title id by these rules: a path already bound in
   `ids.txt` keeps its id (and updates its identity when the tile is rebuilt
   even if the NACP name changed); otherwise an association with the same
   identity whose id no other current entry uses is moved to the new path and
   logged as `ids: <id> moved to <path>` (an identity with an empty name never
   matches this rule); otherwise the first free index allowed by the donor and
   not held by an adopted title gets a new association (a full list logs and
   ignores the entry). Only an NRO whose path is unknown is read for its NACP
   identity; mounted entries are not reread every poll.
   A listed present file with a title id is mounted when not registered, or
   rebuilt when its size or mtime changed. A rebuild first builds the new NCA
   set and compares its three content ids with the existing registration:
   identical ids re-register in place; changed content replaces the old
   registration. Moving an NRO without changing its size or mtime needs no
   rebuild because the stub reads the path from `ids.txt`; an NSO embeds its
   contents in the NCA, so it is rebuilt only when its size or mtime changed.
   An entry whose line disappears from `titles.txt` or whose file is missing is
   unmounted (NS records deleted, NCM meta and NCAs removed, cached control
   data invalidated) while its association stays in `ids.txt`. Files are
   mounted only when listed in `titles.txt`; to hide a tile, remove or comment
   its line, and adding it back remounts the same id. Moving an NRO keeps its
   id through its NACP identity; moving and renaming an NSO (or changing the
   NRO NACP name) creates a new identity and thus a new id while the old
   association stays reserved. Listing the same homebrew at two paths gives
   two distinct ids.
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
  any other FS text. These paths are console-qualified only on that firmware.
- PSC registration uses module id 706 with dependencies on NS and FS, and the
  NS deletion commands are assumed identical to the registration commands.
  The unmount path and PSC shutdown hook are console-qualified for the cases
  listed under Status as of 2026-12-21; a live Home Menu refresh after an
  unmount and sleep behavior remain unverified.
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
- NROs without a NACP name use the filename stem as their display name and
  identity; NSO titles have no NACP or icon of their own: they use the
  filename stem, `Homebrew`, `1.0.0` and the default icon.
- NSO titles and NROs without a NACP name are identified by filename stem
  (with an empty author for the identity). Two different homebrew with the
  same filename therefore share an id when one replaces the other in
  `titles.txt`. An identity with an empty name never matches rule 2.
- `titles.txt` paths are limited to 255 bytes and may not contain tabs;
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
