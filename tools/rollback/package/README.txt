Mawarunco - Fate/unlimited codes online with rollback (test version)
===================================================================

This is a modified PCSX2 (PS2 emulator) with rollback netcode for
Fate/unlimited codes (PS2, SLPM-55108). Two players connect directly by IP
address. One hosts (player 1), the other joins (player 2).


1. One-time setup
-----------------

Easiest: run "Mawarunco-Setup-v<version>.exe". It installs without admin
rights, asks for your BIOS and your disc image, and creates shortcuts.
Running a newer setup later updates the program and keeps your settings.
With the zip package instead, do a) and b) below (or choose both files in
the start window with "Browse...").

a) BIOS: copy the BIOS file of your own PS2 (4 MB, usually .bin) into the
   "bios" folder. Only the Japanese BIOS v1.00 (SCPH-10000) works: all
   players need exactly the same BIOS.

b) Game: copy your disc image of Fate/unlimited codes (SLPM-55108, from your
   own disc) into the "game" folder. .iso, .chd, .cso and .bin/.cue work.
   The file name does not matter.

c) HOST only: set up port forwarding in your router:
   UDP port 7000 to the local IP address of your PC.
   The joining player needs no port forwarding.

The first time you play online, Windows Firewall asks whether PCSX2 may use
the network (for Mawarunco): choose "Allow" (private and public networks).

Windows SmartScreen may warn on the first start because the files are not
signed ("More info" > "Run anyway").


2. Starting
-----------

Run "Mawarunco.exe". The start window opens:

- BUTTON CONFIG:
    The game's button config, like its own CONTROLLER SETTINGS menu: click
    an action (L - ATTACK, REFLECT GUARD, SP ATTACK A, ...), then press the
    button for it on your controller. The selection then moves on to the
    next action. D-pad: move, hold right for a second: clear the action,
    Esc: stop. Set it once; it is saved and used for training and online,
    whether you are player 1 or player 2.
    Map controller: if a button is not recognized, first set which button of
    your controller is which PS2 button (controller port 1). An Xbox/XInput
    controller is usually detected automatically.

- ONLINE:
    Name: your player name (up to 20 characters), shown above your health
    bar in the character select and the fight together with your wins,
    e.g. "MAWARU / 2WINS". Long names are drawn narrower.
    Delay and Rollback are decided by the HOST for both players; when you
    join, the host's values are used. Both players need the same program
    version, otherwise a message says so when connecting.
    Rollback: how many frames the game may predict before it waits for
    the other player (2 is fine for normal ping; more helps on high ping
    but needs a faster PC).
    Delay: input delay, 1 frame recommended (0 to 3). A higher value helps
    against rollback stutter on high ping.
    Country: shown next to your name in the room list (taken from your
    Windows region; "(not shown)" hides it).
    The list in the middle: open rooms (players 1 / 2) and running matches
    (players 2 / 2, with their spectators); a lock marks a private room.
    Pick an open room and click "JOIN", or a running match and click
    "SPECTATE" - or just double-click it.
    "HOST" opens your own room with the delay and rollback next to it (and
    a room code if you enter one: only players who know it can join), then
    waits for a player. Rooms usually work without port forwarding; if the
    other player cannot connect, forward the port (1c). If the player who
    took your room does not connect within about 40 seconds, your room is
    listed again.
    DIRECT CONNECT (IP): the host clicks "HOST" in that row and tells the
    other player their public IP address (e.g. from whatismyipaddress.com);
    the other player enters it and clicks "JOIN IP" (or "WATCH" to spectate).
    "Show the ping in the game": the ping to the other player, top left,
    updated every 2 seconds.

- TRAINING: practice on your own, offline.

- CHALLENGES: combo challenges, offline. Pick a character and a
  challenge and click "START CHALLENGE": the game starts that character's
  combo mission with the challenge's combo, and the bar at the top shows
  each step (numpad notation, A / B / C = weak / medium / strong; 6AB is a
  throw) and your progress. "Play demo" shows a recorded clear (a demo
  never counts as cleared). "Edit" / "New in editor" open the challenge
  editor: click or drag the character's moves into the combo, test it in
  the game, save. Challenges are YAML files in the "challenges" folder:
  default.yaml comes with Mawarunco (updates replace it), your own go into
  other files there (the editor saves to custom.yaml) and are kept.
  F7 in the game shows the move log (the move IDs a combo used).

- DISPLAY: resolution (common 4:3 sizes, 640 x 480 to 2880 x 2160) and
  window or fullscreen. The game is rendered at least as sharp as the
  chosen resolution; in a window it gets exactly that size (or the largest
  4:3 size that fits your screen).

The game boots automatically at high speed to the character select
(online: "Vs. 2P", training: "Practice"), all characters unlocked. This
takes a few seconds, without sound. Online, it then waits for the
connection: "Netplay: waiting for player 2 ..." counts the seconds in the
top left. That is normal. Once both are connected, "Netplay: connected"
appears and the game runs.

Fullscreen: Alt+Enter.
To end a game: close the game window; the start window comes back.


3. Good to know
---------------

- Both players boot the game from their own copy; no game data is sent. So
  both need the same BIOS and game. Another BIOS version boots into a
  slightly different game (memory and timing), and the two games would run
  apart from the first second. So the start window accepts only the
  Japanese BIOS v1.00 (SCPH-10000), and a connection between different
  BIOS versions is refused.
- Memory cards are off. That is intentional: online, both games must be
  exactly the same. Settings changed in the game's menus are therefore not
  saved; the button config in the start window is.
- Run-ahead is on: the game reacts about one frame faster to your input. If
  the PC is too slow for it, it switches itself off (message at the top) and
  the game keeps running normally.
- If "desync detected" appears at the top, the two games ran apart. Please
  report it.
- During an online game, do not press F1, F3, F4, Space or Tab (save states,
  pause, speed): they disturb the session.


4. Security
-----------

- The program downloads nothing, starts no other programs and changes
  nothing in Windows (no registry, no autostart).
- Over the network only the other player's controller input arrives (which
  buttons are pressed), and only during a session.
- The room list talks to the Mawarunco lobby over HTTPS, only while the
  online page is open or you host a room. It sends your name, the country you
  chose, the room settings and the program version. The list never shows
  IP addresses; a host's address goes only to the player who joins.
- Only accept the package from the organizer. A SHA-256 checksum
  (".sha256.txt" next to the zip) lets you check it.


5. After a test
---------------

Found a bug? Click "Report a bug" at the bottom of the start window,
describe what happened and click "Create zip". Your description and recent
logs go into logs\Mawarunco-bugreport-<date>-<time>.zip (IP addresses, your
user name and computer name removed; you can open it and check). Send that
file to the developer, e.g. in a Discord message. Nothing is sent by the
program.

The "Logs" button at the bottom of the start window opens the logs folder.

- Stutter, slowdown, the game getting slower over time: send the newest
  "perf-<date>-<time>.txt". It describes your PC (CPU, graphics card,
  memory) and how fast each part of the game ran; at the end it lists
  warnings in plain words. It contains no IP addresses, file paths or
  names, so you can share it as it is.
- Desync or connection problems: also send "emulog.txt" and the
  "emulog-<date>-<time>.txt" of the session. Those contain connection and
  desync details, including the other player's IP address and file paths
  from your PC.


License and source code
-----------------------

Mawarunco is an unofficial fork of PCSX2, licensed under the GNU GPL
version 3 (see docs\GPL.html). It is based on PCSX2 v2.8.2
(https://github.com/PCSX2/pcsx2, tag v2.8.2). The complete source code is
public in the Mawarunco repository; the changes are also in the "source"
folder as a patch. GGRS (rollback library) and the other Rust crates are
licensed under MIT/Apache-2.0 and similar licenses (docs\rust-licenses).
Other third-party licenses: docs\ThirdPartyLicenses.html.

Fate/unlimited codes is a trademark of its owners. This project is not
affiliated with Capcom, TYPE-MOON or cavia, nor with the PCSX2 team.
