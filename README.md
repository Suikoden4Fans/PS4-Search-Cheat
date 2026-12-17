# Cheat Search for GoldHEN (a CWCheat style cheat finder for the PS4)

Hold a button combination while a game is running. A menu opens. Search the
game's memory for health, ammo, money, experience, items and other values,
change them, freeze them, and save what you find as cheats.

It runs completely on the console. No PC, no cheat database, no internet.

## Read this first

1. **It is a GoldHEN plugin, not a change inside GoldHEN.** The GoldHEN 2.3
   download holds only finished payload files (`goldhen_2.3_505.bin` and so on).
   The source code of GoldHEN is private, so nobody else can add a feature to it.
   GoldHEN has a plugin system for exactly this, so this is a plugin.
2. **The PS4 has no SELECT button.** The Share button is not usable: games do not
   receive it, and GoldHEN uses a long press on it for its own cheat menu.
   Default: hold **Touchpad + Options for 2 seconds**. You can change the buttons
   and the time in `cheat_search.ini`.
3. **It has not been run on a real PS4 yet.** The search engine (all the logic)
   is tested on a PC with more than 19,000 automatic checks. The console part
   (reading game memory, the menus, the buttons, the pause) is written against
   the OpenOrbis and GoldHEN headers. With the Makefile it compiles and links on a
   PC, using the OpenOrbis headers and stand-in libraries made from the
   function lists of the console's modules. It was not built with the complete
   toolchain, and nobody has run it on a console. Expect that something needs a
   fix. Test with a game where you do not mind losing progress, and keep your
   saves backed up.

## What you need

- A PS4 with GoldHEN 2.3 or newer. In GoldHEN's menu, switch on loading plugins.
- To build it (on a PC, once):
  - the [OpenOrbis PS4 Toolchain](https://github.com/OpenOrbis/OpenOrbis-PS4-Toolchain)
    (the GoldHEN plugin project builds with a release of
    [illusion0001's fork](https://github.com/illusion0001/OpenOrbis-PS4-Toolchain/releases/latest),
    file `toolchain.tar.gz`)
  - LLVM 10 or newer (`clang`, `lld`, `llvm-ar`)
  - [GoldHEN_Plugins_SDK](https://github.com/GoldHEN/GoldHEN_Plugins_SDK)
  - [GoldHEN_Plugins](https://github.com/GoldHEN/GoldHEN_Plugins)

## Build - the easy way: GitHub builds it for you

Nothing has to be installed on your PC. You need a free account on github.com.

1. On GitHub, make a new empty repository (private is fine).
2. Unzip this package. Upload **everything inside the folder `cheat_search`** to the
   repository: *Add file, Upload files*, drag it all in, *Commit changes*. Include the
   folder `.github`. If it did not upload, use *Add file, Create new file*, type
   `.github/workflows/build.yml` as the name, and paste the text of that file.
3. Open the **Actions** tab. On the left choose **Build cheat_search.prx**, then press
   **Run workflow**. Wait about five minutes for the green tick.
4. Open the finished run. At the bottom, under *Artifacts*, download **cheat_search_prx**.
   Unzip it. Inside is `cheat_search.prx`.

The build file follows the steps of the GoldHEN plugin project's own build file. I
could not run it on GitHub myself. If a step fails (red cross), open it and send me the
last lines of red text.

## Build - on your own PC (Linux, or Windows with WSL)

```sh
git clone https://github.com/GoldHEN/GoldHEN_Plugins_SDK
git clone https://github.com/GoldHEN/GoldHEN_Plugins

export OO_PS4_TOOLCHAIN=/path/to/OpenOrbis/PS4Toolchain
export GOLDHEN_SDK=/path/to/GoldHEN_Plugins_SDK

make -C $GOLDHEN_SDK PRINTF=1                  # builds the SDK library, once

cp -r cheat_search GoldHEN_Plugins/plugin_src/ # this folder
cd GoldHEN_Plugins/plugin_src/cheat_search
make
```

Keep the folder name `cheat_search`: the plugin file is named after the folder.

The plugin is `GoldHEN_Plugins/bin/plugins/prx_final/cheat_search.prx`.

If the link stops with `unable to find library -lSceImeDialog` (or another
`-lSce...` name), your toolchain build has no stub for that library. Use the
toolchain build named above, or remove the name from `LIBS` in the Makefile and
tell me which one, so the menus can be changed.

## Install

1. Copy `cheat_search.prx` to `/data/GoldHEN/plugins/` on the PS4.
2. Add it to `/data/GoldHEN/plugins.ini`. Putting it under the game's own title
   id is better than putting it under `[default]` (which loads it in every game, but is
   fine for a first test):

   ```ini
   [CUSA00001]
   /data/GoldHEN/plugins/cheat_search.prx
   ```

   Use the title id of your game instead of `CUSA00001`.
3. Start the game. After about 10 seconds a notice says:
   *Cheat Search is ready. Hold ... to open it.*
   No notice? Check three things: loading plugins is switched on in GoldHEN's menu,
   the path in `plugins.ini` is exactly `/data/GoldHEN/plugins/cheat_search.prx`, and the
   file is really in that folder.

To copy files to the PS4, use an FTP program (FileZilla, WinSCP). GoldHEN's FTP
server is on port 2121. From a PC over FTP, the folder `/data/GoldHEN` may be shown as
`/user/data/GoldHEN`. It is the same folder as far as I know. If you cannot find
`cheat_search.ini` or the cheat files, look in both places.

## Use it

Hold **Touchpad + Options for 2 seconds**. The game is held still (see Pause
below) and the menu opens.

The menus are the PS4's own message boxes, so they look the same in every game.
Every menu has two buttons:

- **[Select]** opens the line that has the `>` mark.
- **[Next]** moves the `>` mark one line down. After the last line it goes back
  to the top. Circle usually does the same as [Next].

Move between the two buttons with Left and Right, press Cross to choose.
Typing (numbers, names, addresses) uses the PS4's on-screen keyboard.

### Main menu

| Line | What it does |
| --- | --- |
| Search Cheat | Find values: known value, unknown value, then narrow down. |
| Cheat List | Your saved cheats. Select one to switch it ON or off. Edit, rename, delete, or make a new one. |
| Frozen Values | Everything that is held at a value right now. Unfreeze one or all. |
| Memory Viewer / Hex Editor | Look at the memory as hex and edit bytes or numbers. |
| Save and Export | Save now, or add your cheats to GoldHEN's own cheat menu. |
| Settings | Value size, decimal/hex, signed, aligned, search range, autosave, pause. |
| Close Menu (resume game) | Back to the game. |

### Example: money you can see

1. Search Cheat, New search - known value. Type the money you have, for example `1234`.
2. Close the menu. Spend or earn some money in the game. Open the menu again.
3. Search Cheat, Equal to a value. Type the new amount.
4. Do steps 2 and 3 again until only a few results are left.
5. View results, pick an address, then **Change value** (the game shows the new
   amount), **Freeze at current value**, or **Add to a cheat**.

### Example: a value you cannot see (health bar)

1. Search Cheat, New search - unknown value. The first search copies memory, so it
   can take a while. A progress box shows how far it is. You can cancel it.
2. Close the menu, get hit in the game, open the menu, pick **Decreased**.
3. Stay unharmed for a moment and pick **Unchanged**. Get hit again and pick
   **Decreased**. Repeat until only a few results are left.
4. Use **Changed** when the value went up or down and you do not know which way.

### Save it as a cheat

On an address, choose **Add to a cheat**, then **New cheat...** and give it a name.
In **Cheat List** the cheat is `[ON ]` or `[off]`. While it is ON the plugin keeps
writing the value. When you switch it off, it stops, and the game changes the value
again by itself. (An OFF value is written once when you switch off. By default it
is the same as the ON value. Change it in Edit a cheat, Addresses, Change OFF value
if you want something else.)

Your cheats are saved for each game and version, and loaded again the next time the
game starts. With *Autosave* on, every change is saved at once.

### Use the cheats in GoldHEN's own cheat menu

**Save and Export, Export to GoldHEN cheat menu** adds your cheats to GoldHEN's
cheat file for this game (`/data/GoldHEN/cheats/json/<titleid>_<version>.json`).
Then hold the Share button in the game: your cheats are in the list. If they are not,
restart the game, so GoldHEN reads the file again.

Only addresses inside the game program itself can be exported, because they are the
only ones that are the same every time the game starts. Addresses in the heap (most
values like health and money) change from one start to the next. Those cheats still
work inside this plugin, but after a restart they come back switched **off**, and the
address may be wrong. Search again, or use a cheat that is made of program addresses.

The export only adds. It never removes or changes anything that is already in the
file, and it keeps a copy of the original as `.bak` the first time.

## Settings file

On the first start the plugin writes `/data/GoldHEN/cheat_search.ini` with all
settings and short explanations. Change it on a PC or with any file manager and
restart the game.

| Setting | Default | Meaning |
| --- | --- | --- |
| `combo` | `TOUCHPAD+OPTIONS` | Buttons held together. Names: `L1 R1 L2 R2 L3 R3 OPTIONS TOUCHPAD UP DOWN LEFT RIGHT CROSS CIRCLE SQUARE TRIANGLE`. Pick buttons the game does not use. |
| `hold_ms` | `2000` | How long to hold them, in milliseconds (200 to 10000). |
| `autosave` | `1` | Save the cheat list after every change. |
| `hex` | `0` | Type numbers as hex by default. |
| `width` | `32` | Value size in bits: 8, 16 or 32. |
| `signed` | `0` | Compare numbers as signed numbers. |
| `aligned` | `1` | Only look at addresses that fit the value size. Faster, fewer false results. |
| `max_results` | `500000` | Most results kept as a list. |
| `max_snapshot_mb` | `128` | Most memory copied for an unknown value search. Lower it if a game runs out of memory. |
| `apply_delay_s` | `20` | Seconds after the game starts before your saved cheats are switched on. |
| `scan_all` | `0` | `1` = also search memory the game cannot write to. |
| `pause` | `1` | Hold the game still while the menu is open. |

Changes made in the in-game Settings menu last only until the game closes.

## Files

| File | What |
| --- | --- |
| `/data/GoldHEN/plugins/cheat_search.prx` | the plugin |
| `/data/GoldHEN/plugins.ini` | tells GoldHEN to load it |
| `/data/GoldHEN/cheat_search.ini` | settings |
| `/data/GoldHEN/cheat_search/<titleid>_<version>.cs` | your cheats for one game (plain text) |
| `/data/GoldHEN/cheats/json/<titleid>_<version>.json` | GoldHEN's cheat file, written by Export |

## What was asked for, and where it is

| Request | Status |
| --- | --- |
| Hold a button for a few seconds to open a menu in the game | Yes. Touchpad + Options, not SELECT (the PS4 has none). |
| "Search Cheat" option | Yes. |
| Search HP, MP, ammo, money, XP, items and other values | Yes. Any number in memory. |
| 8, 16 and 32 bit | Yes. |
| Decimal and hex | Yes. |
| Known and unknown value | Yes. |
| Equal, Increased, Decreased, Changed, Unchanged | Yes. |
| Several searches in a row to narrow down | Yes. |
| Edit values in real time | Yes. Change value, or Freeze. |
| Freeze and unfreeze | Yes. |
| Live RAM viewer and hex editor | Partly. It shows one page and reads it again when you press Refresh, change page or edit. A message box cannot redraw by itself. |
| Create, edit, delete, rename cheats | Yes. |
| Switch single cheats on and off | Yes. |
| Save automatically or by hand | Yes. |
| Detect the game id and load that game's cheats | Yes. Title id and version. |
| Pause and resume the game | Best effort. See below. |
| All compatible games | No game-specific code. Works wherever plugins load and memory can be read. |
| Works offline, no outside program | Yes. |
| Simple screen like the PSP CWCheat, full controller use | Controller only, yes. Simple, no: the menus are plain system message boxes. |

## Limits and honest notes

- **Pause.** The plugin stops the game's rendering thread right after it hands a
  frame to the screen. The picture stays where it was. The game's other threads
  (sound, loading, network) keep running, so music may go on, the game clock may
  jump when you resume, and a few games may not pause at all. If the menu does not
  show, or the game behaves strangely, set `pause=0`. A paused game is let go after
  10 minutes at the latest.
- **Games that check for cheating.** Writing into a game can get you banned online
  and spoils the game for other players. Use it in single player games.
- **False results.** The plugin keeps its own big buffers out of the search. A few
  small pieces of its own data can still show up as a result. They disappear after
  you narrow the search.
- **Memory.** An unknown value search copies memory. The default limit is 128 MB.
  When more would be needed, the search is refused with a message. Then use a known
  value search, or limit the memory range in Settings (Search range). Raise
  `max_snapshot_mb` only if the game has room.
- **Frozen values and in-game settings** are not saved. Cheats are.
- **Slow search.** The first search through hundreds of MB takes a while on the
  console's CPU.
- **Different firmwares.** The plugin uses the system's memory map to know what can
  be read. It was checked against the function lists of 5.05, 6.72 and 9.00, but not
  run on any of them.
- **A PC tool as a fallback.** If the plugin does not work for you, PS4CheaterNeo on
  a PC does similar searches.

## Tests (on a PC)

The engine has no console code in it, so it is tested on a PC:

```sh
make -C tests test
```

That builds the engine with a fake game memory and runs all checks, including
random searches compared with a slow reference, damaged cheat files, running out of
memory, and the GoldHEN JSON export. It needs `gcc` or `clang` and `make`.
`tests/verify_json.py` checks exported files with Python 3.

## Source

| Folder or file | What |
| --- | --- |
| `include/cs_core.h` | the engine's interface |
| `source/cs_util.c` `cs_scan.c` `cs_cheats.c` `cs_app.c` | the engine: values, search, cheats and files, menus |
| `source/ps4_mem.c` | reading and writing game memory, the memory map |
| `source/ps4_ui.c` | message boxes and keyboard |
| `source/plugin_main.c` | start-up, buttons, pause |
| `Makefile` | build (from the GoldHEN_Plugins template, with a few changes) |
| `.github/workflows/build.yml` | builds the plugin on GitHub (see the easy way above) |
| `tests/` | the PC tests |

## Licence

- The engine, `ps4_mem.c`, `ps4_ui.c`, `plugin_main.c` and the tests are under the
  MIT licence (`LICENSE`).
- The `Makefile` comes from the GoldHEN_Plugins template, and the build links
  `common/plugin_common.c` from that project. GoldHEN_Plugins is under the
  **GPL-3.0**. So treat the finished `cheat_search.prx` as GPL-3.0: if you give it to
  other people, give them this source folder too. (I am not a lawyer.)
- The GoldHEN Plugin SDK is MIT.
