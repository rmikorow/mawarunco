<p align="center">
  <img src=".github/assets/mawarunco-banner.svg" alt="Mawarunco - rollback netplay for Fate/unlimited codes" width="100%">
</p>

<p align="center">
  <a href="https://github.com/rmikorow/mawarunco/releases/latest"><b>Download for Windows and Linux</b></a>
  &nbsp;·&nbsp;
  <a href="https://rmikorow.github.io/mawarunco/">Website</a>
  &nbsp;·&nbsp;
  <a href="#security-and-transparency">Security</a>
  &nbsp;·&nbsp;
  <a href="#building-windows">Build it yourself</a>
</p>

**Mawarunco** brings rollback netplay to **Fate/unlimited codes** (PS2,
SLPM-55108). It is an unofficial fork of the PS2 emulator
[PCSX2](https://github.com/PCSX2/pcsx2) v2.8.2.

> Mawarunco is **not affiliated with or supported by the PCSX2 team**. Please
> do not report problems with it to the PCSX2 project. Fate/unlimited codes is
> a trademark of its owners; this project is not affiliated with Capcom,
> TYPE-MOON or cavia.

This repository contains **only source code**: no BIOS, no disc image, no game
executable and no game data. You need your own PS2 BIOS (Japan v1.00,
SCPH-10000) and your own copy of the game.

## Features

| | |
|---|---|
| **Rollback netplay** | Direct connection, no VPN. Through the room list usually no port forwarding (hole punching); a direct IP connection needs one UDP port forwarded on the host. The host decides input delay (0–8) and rollback depth (1–8). Built on [GGRS](https://github.com/gschup/ggrs). |
| **Rooms** | A list of open rooms in the start window: create a room (open or with a code), or join one with a click. No typing of IP addresses; the list never shows them. |
| **Spectators** | Up to 4 per match, also in a match that already runs: the spectator's game catches up at high speed, then shows the match live. Running matches are listed under the rooms. |
| **Low input latency** | Input-to-screen latency went from 33.6 ms to 10.6 ms: each frame is presented before the frame limiter sleeps, and 1 frame of run-ahead hides the game's internal lag. Run-ahead works offline and online. |
| **No shared savestates** | Each player boots their own copy, straight to the character select of *Vs. 2P* or *Practice*, with all characters unlocked. |
| **Your button config everywhere** | The game's own button config, set once in the start window: click an action, press the button. You keep your layout as player 1 or player 2. |
| **Player names** | Shown above the health bar next to the win counter, e.g. `MAWARU / 2WINS`. |
| **Start window** | Online, training, challenges, button config and display: 4:3 resolutions, window or fullscreen. |
| **Challenges** | Custom combo missions from YAML files, shown on the game's own combo bar (A / B / C notation), with demos and an editor that builds combos from each character's measured moves. |
| **Windows and Linux** | A Windows build and a Linux AppImage of the same version play with each other: both emulate the game exactly alike (tested: same memory checksums, no desync in a match between the two). |
| **Installer** | Per user, no admin rights. It asks for your BIOS and disc image, and updates keep your settings. |
| **Desync diagnostics** | Checksums every second; on a desync both sides log per-block memory hashes, so the cause can be found. |

## Getting started

1. Download **`Mawarunco-Setup-v<version>.exe`** from the
   [latest release](https://github.com/rmikorow/mawarunco/releases/latest) and
   run it. Choose your PS2 BIOS file (Japan v1.00, SCPH-10000) and your disc
   image of Fate/unlimited codes.
2. Start **Mawarunco**. Under *Button config*, set up your controller and
   buttons; under *Online*, enter your name.
3. Play, under *Online*:
   - **Rooms:** the list shows open rooms and running matches. Pick an open
     room and click *JOIN* (or double-click it). To open your own room, pick
     delay and rollback next to *HOST* (optionally a code) and click *HOST*.
   - **Watch:** pick a running match and click *SPECTATE* (or double-click it).
   - **Direct connect (IP):** the host clicks *HOST* there and tells the other
     player their public IP address; the other player enters it and clicks
     *JOIN IP* (or *SPECTATE* to watch).
   - Rooms usually need no port forwarding: the lobby tells the host where
     the other player and spectators come from, and the host's game opens
     the way through the router (UDP hole punching). If a connection still
     fails (some providers' networks), the host forwards UDP port 7000.
   - Direct (IP) hosting needs UDP port 7000 forwarded in the router.

Both players need the same Mawarunco version and the same BIOS: the Japanese
PS2 BIOS v1.00 (SCPH-10000). Another BIOS version boots into different memory
and timing, so the games would desync from the start; the start window accepts
only that BIOS and connections between different BIOS versions are refused.

Windows SmartScreen may warn because the files are not signed ("More info" →
"Run anyway"). Each release lists SHA-256 checksums for every file.

### Linux

1. Download **`Mawarunco-v<version>-x86_64.AppImage`** from the
   [latest release](https://github.com/rmikorow/mawarunco/releases/latest),
   make it executable (`chmod +x Mawarunco-*.AppImage`, or in the file
   manager's properties) and start it.
2. In the start window, choose your BIOS and your disc image with *Browse...*,
   or put them into `~/.config/Mawarunco/bios` and `~/.config/Mawarunco/game`.
3. Then as above: button config, name, *Online*.

Settings, challenges and logs live in `~/.config/Mawarunco` (a PCSX2
installed next to it keeps its own settings). For a new version the start
window opens the release page: download the new AppImage and replace the old
one. Linux and Windows players play with each other when they have the same
version. The AppImage is built on Ubuntu 22.04 and runs on most distributions
from that age on.

### Reporting bugs

Click **Report a bug** at the bottom of the start window, describe what
happened and click **Create zip**. Your description, recent logs, settings and
system information go into `logs/Mawarunco-bugreport-<date>-<time>.zip`, which
is then shown in Explorer. Send that file to the developer yourself (for
example in a Discord message); the program sends nothing. With a GitHub account
you can also attach it to an [issue](https://github.com/rmikorow/mawarunco/issues/new/choose).

- Before packing, IP addresses (replaced by `<ip1>`, `<ip2>`, ...), your Windows
  user folder, user and computer name, the last host address and secrets in the
  settings are removed. You can open the zip and read every file.
- The zip holds only text files, plus the newest crash dump (program memory at
  a crash) if you leave its box ticked.
- `manifest.txt` lists every file with size and SHA-256. The developer checks
  each received zip with
  [`tools/rollback/check-bugreport.py`](tools/rollback/check-bugreport.py):
  only the known file names, size limits, text only, matching manifest and
  time stamps that agree to the second.
  Anything else is rejected unopened, so a fake "bug report" cannot smuggle in
  a program.
- Code: [`pcsx2/Rollback/BugReport.cpp`](pcsx2/Rollback/BugReport.cpp).

## Security and transparency

This repository is public so that anyone can check what the program does.

- **Network:** two parts were added, netplay and the room list.
- **Netplay:**
  - Active only during an online session.
  - It opens one UDP port: 7000 on the host; when joining or watching
    through the room list 7000 too if free (else any free port), so the
    host's hole punching can reach it; any free port for direct joins.
  - Hole punching: while it waits, the host sends small packets (5 bytes,
    no content) to the address the lobby gave it for the joiner, and for
    30 seconds to each announced spectator. They only open the host's
    router for answers from that address.
  - STUN: many routers (carrier-grade NAT, common with cable and fibre)
    give the UDP port another public port number. To learn it, the game
    sends a standard STUN request (20 bytes, no content) to
    `stun.cloudflare.com` and `stun.l.google.com`, which answer with the
    address they see: when joining or watching through the room list, and
    every 15 seconds on the host while its room waits. Only the port number
    goes to the lobby. Code: [`stun.rs`](3rdparty/ggrs-capi/src/stun.rs).
  - Over it go a short handshake (program version, input delay, rollback
    depth) and then GGRS messages, which carry controller input (18 bytes
    per player and frame) and checksums.
  - Received input is only used as button and stick values. It never
    becomes a memory address, file name or command. Packets are decoded
    with a size limit; a host turns away connections from other versions
    or other programs and keeps waiting.
  - Spectators ask the host for the players' confirmed input (36 bytes per
    frame) and checksums on the same port. The host answers only after a
    small challenge, so a forged sender address cannot make it send data to
    someone else; at most 4 spectators, same program version only.
  - Code: [`3rdparty/ggrs-capi/src/lib.rs`](3rdparty/ggrs-capi/src/lib.rs)
    (socket, handshake), [`3rdparty/ggrs-capi/src/spectate.rs`](3rdparty/ggrs-capi/src/spectate.rs)
    (spectators), [`pcsx2/Rollback/Netplay.cpp`](pcsx2/Rollback/Netplay.cpp)
    (session, input handshake for button config and names).
- **Update check:** once per start, the start window asks GitHub
  (`api.github.com`) for the latest Mawarunco release; it sends only the
  program version (as user agent). With a newer release, *UPDATE TO ...*
  appears next to the version: it downloads the update from this repository's
  releases, checks its SHA-256 and lets PCSX2's updater replace the program
  files (settings, BIOS, game and own challenges stay). Turn the check off
  with `CheckForUpdates = false` under `[Launcher]` in `inis\PCSX2.ini`.
- **Room list (lobby):**
  - Used only while the online page is open or you host a room. HTTPS only,
    certificates are checked; the server refuses plain HTTP.
  - The launcher sends: program version, your player name, the country you
    chose (optional), input delay, rollback depth, port and a room code if
    you set one; when joining or watching, your UDP port. The lobby sees your IP address like any web server.
  - The list shows names and settings, never IP addresses. A host's address
    goes only to the one player who joins and to up to 4 spectators who
    click *SPECTATE* (with the right code, if set).
    The address is stored encrypted and deleted with the room, at the
    latest 30 seconds after the host leaves.
  - For hole punching, the joiner's and spectators' IP addresses and public
    ports go to the room's host only (it would see them with the first packet
    anyway). Stored encrypted as well: the joiner's with the room,
    spectators' for one minute.
  - Everything the lobby sends is checked against a fixed format; the
    launcher only uses names, numbers and one IPv4 address from it.
  - Code: [`pcsx2-qt/LobbyClient.cpp`](pcsx2-qt/LobbyClient.cpp) (client),
    [`tools/rollback/lobby/api.php`](tools/rollback/lobby/api.php) (server).
- **Nothing else is downloaded or started:** apart from an update you confirm,
  no other programs, no registry changes, no autostart. The PCSX2 auto updater is off
  ([`pcsx2-qt/AutoUpdaterDialog.cpp`](pcsx2-qt/AutoUpdaterDialog.cpp)).
  PINE, PCSX2's local memory-access interface, is off in the player
  package.
- **Files:** besides PCSX2's usual folders (settings, logs, memory cards),
  the program writes only diagnostic dumps and a performance report per
  session (`logs/perf-*.txt`: PC, timings, memory; no addresses, paths or
  names) into its own `logs` folder. **Report a bug** writes its zip there
  too; nothing is uploaded, you pass it on yourself.
  The start window copies the BIOS you choose into the `bios` folder.
- **Game memory changes:**
  - The boot shortcut and the game features write a few values into
    emulated PS2 memory: character unlock flags, the button config, and a
    small HUD routine for player names. That routine is MIPS code for the
    emulated PS2, not for your PC.
  - Code: [`BootShortcut.cpp`](pcsx2/Rollback/BootShortcut.cpp),
    [`FucButtons.cpp`](pcsx2/Rollback/FucButtons.cpp),
    [`FucNames.cpp`](pcsx2/Rollback/FucNames.cpp).
- **Releases:** every release is built from a tagged commit of this
  repository, and SHA-256 checksums are published with it.

## What changed compared with PCSX2

All changes are on the `rollback` branch, on top of PCSX2 v2.8.2. The commit
messages explain each one.

- [`pcsx2/Rollback/`](pcsx2/Rollback): rollback core, netplay, run-ahead,
  latency measurement, determinism self-test, boot shortcut, game features.
  - The rollback core takes in-memory snapshots in about 1.5 ms and restores
    them in about 2 ms, bit-identical on replay.
  - About a dozen determinism problems in emulation and savestates were
    fixed for that.
- [`3rdparty/ggrs-capi/`](3rdparty/ggrs-capi): small C wrapper around GGRS
  (Rust).
- [`pcsx2-qt/RollbackLauncher.*`](pcsx2-qt): the start window;
  [`pcsx2-qt/LobbyClient.*`](pcsx2-qt): its room list client.
- [`tools/rollback/lobby/`](tools/rollback/lobby): the lobby server (PHP).
- [`tools/rollback/`](tools/rollback): package, patch and installer scripts.
- The PCSX2 auto updater is disabled: it would replace this build with an
  official release.

## Building (Windows)

Same as PCSX2, plus a Rust toolchain:

1. Dependencies: `.github/workflows/scripts/windows/build-dependencies.bat`.
2. Rust: a normal [rustup](https://rustup.rs) install (`cargo` on PATH), or set
   `RollbackRustDir` in an untracked `3rdparty/ggrs-capi/ggrs-capi.local.props`.
3. `msbuild PCSX2_qt.sln "/p:Configuration=Release Clang" /p:Platform=x64`.
4. Package, patch and installer (Inno Setup 6 needed for the installer):
   `tools/rollback/make-netplay-package.ps1 -Update -Installer`.
5. Before a release, the soak test runs training and the netplay sync test
   for a few minutes each and fails on memory growth or slowing frames:
   `tools/rollback/perf-soak.ps1 -Iso <disc image>`.

The build is named `pcsx2-qtx64-clang.exe` like upstream; the package script
names it `Mawarunco.exe` for players. The command line also works for testing:

```
pcsx2-qtx64-clang.exe -batch -netplay "host=7000,delay=1,rollback=2,boot" -- game.iso
pcsx2-qtx64-clang.exe -batch -netplay "join=<host ip>:7000,delay=1,rollback=2,boot" -- game.iso
```

## Building (Linux AppImage)

In Ubuntu 22.04 (also WSL), like upstream's `linux_build_qt.yml`: the packages
listed there, the dependencies from
`.github/workflows/scripts/linux/build-dependencies-qt.sh ~/deps` and a rustup
install. Then `tools/rollback/linux/make-appimage.sh <Windows repo>`: it builds
with clang 17 and packs the AppImage with the settings of the last Windows
package (run `make-netplay-package.ps1` first) and the game patches.

## How it was made

Mawarunco was developed with the help of an AI coding assistant (Claude, by
Anthropic). Every commit made this way is marked "(AI-assisted)".

## License and credits

GPL-3.0-or-later, like PCSX2. All credit for the emulator goes to the
[PCSX2 team](https://github.com/PCSX2/pcsx2); their original README is kept
as [README-PCSX2.md](README-PCSX2.md). The GGRS wrapper in
`3rdparty/ggrs-capi` is MIT OR Apache-2.0, like GGRS.
