# Upgrading a port to android32 v2

v2 adds a second way to ship a port: as a **32-bit NRO**. The old way, a
32-bit ExeFS that a 64-bit launcher NRO installs on a forwarder's icon,
still builds exactly as before (`./build.sh`). Nothing in a port has to
change to keep building.

## What is new

| | |
| --- | --- |
| `make nro` | The port as a 32-bit NRO (`<TARGET>.nro`). hbl32, the 32-bit homebrew loader in sphaira, starts it: from sphaira's Homebrew list, or from a forwarder sphaira makes. No launcher, no `exefs.nsp` override. |
| `PORT_GL = dkgl` | A renderer on deko3d (`gl_dkgl.c`), next to Mesa. It needs [dkgl32](https://github.com/aks796/dkgl32), which is experimental. Mesa stays the default. |
| SaltyNX | Status Monitor shows the port's FPS and resolution (`rt_saltynx.c`). Without SaltyNX it does nothing. `RT_SALTYNX 0` leaves it out. |
| `dcr32.ld` | C++ exceptions are caught again: the unwind table's bounds are inside `.ARM.exidx`. Rebuild any port whose game uses C++ exceptions. |
| Watchdog | `RT_LOG_FLUSH_SECONDS` (5): how often the log reaches the SD card during play. |
| `dcr_set_emulator()` | A test aid. Ryubing passes as hardware. A port can switch on the emulator-only paths before it loads its engine. |

## Updating the submodule

```sh
git -C runtime fetch
git -C runtime checkout v2.0.0
git add runtime
git commit -m "runtime: android32 v2.0.0"
./build.sh
```

The ExeFS and the launcher come out as before.

## Building the NRO

```sh
./build.sh nro
```

The NRO takes its name, author, version and icon from `launcher/Makefile`
(`APP_TITLE`, `APP_AUTHOR`, `APP_VERSION`) and `launcher/icon.jpg`. To set
them yourself, use these in the port's `Makefile`:

```make
PORT_NRO_TITLE   := Angry Birds Space
PORT_NRO_AUTHOR  := aks796, Rovio Entertainment
PORT_NRO_VERSION := 1.0.0
PORT_NRO_ICON    := launcher/icon.jpg
```

A launcher that carried extra files in its romfs (Labyrinth 2's iPad
assets, PvZ's English files, Crossy Road's DuckTales pack) gives them to
the game through `rt_setup_copy_from_nro()`. That function reads any NRO in
the game folder, including this one. Put those files in a folder, without
the `.nsp` and `.build`, and name it:

```make
PORT_NRO_ROMFS := nro_romfs
```

The NRO goes where the launcher NRO went: `sdmc:/switch/<game folder>/<TARGET>.nro`.

## What is different when the port runs as an NRO

`rt_is_nro()` is 1. The runtime then:

- uses the heap hbl32 gives it (about 963 MB for Angry Birds Space, 972 as
  an ExeFS: hbl32's stack is 8 MiB larger);
- does not check the icon (`rt_boot_check_title`), update itself from an
  NRO (`dcr_setup_update_from_nro`) or hand the icon back to a launcher
  (`rt_setup_restart_into_launcher` returns 0);
- ends by returning to hbl32: back to sphaira when started from sphaira,
  back to HOME when started from a forwarder. HOME > Close works as before.

**Leaving the game.** Homebrew is expected to have a way out. Holding **+
and - together for a second** closes the game the way HOME > Close does:
the game saves, then returns to hbl32. A plain + press stays the game's, so
its pause button still works. The runtime sets `rt_exit_requested()`, and
the port's loop must end on it, as a collection's game already does. A port
whose loop never checks it (a Unity game running its own loop) needs that
check before this works. `RT_HOLD_TO_CLOSE 0` in `port_config.h` turns the
hold off: a port that already uses + and - together (Dead Space: its own
settings) does that and offers its own way out with `rt_request_exit()`.

The port's launcher does not run. Whatever it does beyond installing the
program (asking which APK build to run, checking the game's files) the game
program has to do itself.

The NPDM is hbl32's. sphaira writes it when it starts the NRO or makes the
forwarder, so the port's `PORT_NPDM_*` settings do not apply:

| | ExeFS | NRO (hbl32) |
| --- | --- | --- |
| Main thread stack | `PORT_NPDM_MAIN_STACK` (8 MiB) | 16 MiB (hbl32 0.4.3) |
| Handles | 1023 | 1023 |
| Cores | 0-2 | sphaira's CPU Cores option (3 or 4) |
| Address space | `PORT_NPDM_ADDRSPACE` | 32-bit; a forwarder can choose 32-bit (no alias) |
| `PORT_BIG_HEAP` | 2688 MiB with Xenosphere | not available |
| Collections | yes | no |

A port with `PORT_NPDM_ADDRSPACE 2` (Asphalt 8 Retry) runs from a forwarder
made with **32-bit (no alias)**. sphaira's Homebrew list always uses plain
32-bit.

Port code that did something only the ExeFS needs (Asphalt 8 Retry's
`port_before_update` installing zips through the launcher) should check
`rt_is_nro()`.

## For players

Put this in the port's README:

1. Delete the old version in sphaira: Homebrew > the game > Options > Delete,
   and say yes to deleting its forwarder. That removes the old NRO, its
   `exefs.nsp` and its icon. The APK, the saves and `config.ini` stay where
   they are.
2. Copy the new `<TARGET>.nro` into the game folder.
3. Start it from sphaira's Homebrew list, or make an icon: sphaira >
   Homebrew > the game > Install Forwarder.
4. Hold + and - for a second to close the game and go back to sphaira.

It needs sphaira 1.1.3 or newer, opened from its own forwarder (not from the
Album or hbmenu).

If the new NRO was already copied over the old one, the old icon still starts
the old version. Delete its `exefs.nsp` in sphaira under Homebrew Options >
32-bit Programs, then install the forwarder again.
