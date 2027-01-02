# SNGEXticle

SNGEXticle is a Super Nintendo (SNES) and Game Boy emulator for Windows, Linux, macOS, the PSP and the PS2. It is based on
SNESticle, written by Icer Addis between 1997 and 2004, by way of
[tmaul's fork](https://github.com/tmaul/SNESticle), which made the 2004 source build and run on
modern Windows.

Compared with SNESticle, SNGEXticle adds:

- the DSP-1, Super FX (GSU-1 and GSU-2), SA-1, S-DD1 and OBC1 cartridge chips, so Super Mario Kart,
  Star Fox, Yoshi's Island and Super Mario RPG run (see [Cartridge coprocessors](#cartridge-coprocessors));
- [MSU-1](#msu-1) data and CD quality music, for games that were changed to use it;
- the master brightness (screen fades) and sound pitch modulation;
- faster 65816 memory access, colour math (with SSE2 or NEON where available) and DMA to VRAM, and
  a cache of decoded tiles, so tiles are decoded once instead of on every scanline;
- fixes for ROM over-reads, ROM header checks and undefined behaviour in the CPU and sound code;
- a portable CMake build with an SDL2 frontend, and a headless runner for testing and benchmarking;
- a PSP port that runs the sound mixer and the colour math on the PSP's second CPU, the Media Engine;
- a [PS2 port](#ps2-build);
- optional [speed hacks](#emulator-settings-and-speed-hacks), each with a note on what it can break;
- the original [Game Boy](#game-boy), the [Super Game Boy](#super-game-boy) and the
  [Game Boy Color](#game-boy-color).

Pull requests welcome.

## Windows build

Open [`SNGEXticle/SNGEXticle.sln`](SNGEXticle/SNGEXticle.sln) in Visual Studio 2019 or later (the free
Community edition will do, with the "Desktop development with C++" workload) and build the
`Release` configuration for x86 or x64. The projects use whichever toolset that Visual Studio has.

## Portable build (Linux, macOS, Windows)

The emulator core also builds with CMake on any little-endian platform (x86, x86-64, ARM).
The `sngexticle` frontend needs SDL2; the `snheadless` test runner has no dependencies.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

Install SDL2 first to get the windowed frontend, for example `sudo apt install libsdl2-dev`
on Debian/Ubuntu or `brew install sdl2` on macOS.

### sngexticle (SDL2)

```bash
build/sngexticle game.sfc [--scale N] [--fullscreen] [--mute] [--gb | --sgb | --gbc]
```

| Key | SNES | Key | Function |
|---|---|---|---|
| Arrows | D-pad | Tab (hold) | Fast forward |
| Z / X | B / A | P | Pause |
| A / S | Y / X | F1 | Reset |
| Q / W | L / R | F2 / F4 | Save / load state |
| Enter | Start | Esc | Quit |
| Right Shift | Select | | |

The first game controller is mapped to pad 1. Battery RAM is saved to `<rom name>.srm` next to the ROM
(`.sav` for Game Boy games).

### snheadless (testing and benchmarking)

```bash
build/snheadless game.sfc 3000 --hash --shot 1000,2000 --input 400-405:S --wav
```

Runs a number of frames without a window and can print a hash of every frame, save PPM screenshots,
script joypad input and save the audio as WAV. It is useful for regression tests and for measuring speed.
`--hash` also prints a hash of all the audio, and `--detmode` emulates in the deterministic mode the
PSP build uses. `--softreset N` presses the reset button before frame N; `--savestate N` and
`--loadstate N` save a state before frame N and load it before a later frame.

`--rawcolors` writes screenshots with the console's own 5-bit colours, without the TV colour
calibration, for comparison with reference pictures. `--hacks LIST` turns on
[speed hacks](#emulator-settings-and-speed-hacks), and `--hackfile FILE` names the patch file for them.

### Results with SNES test ROMs

| Tests | Result | What is left |
| --- | --- | --- |
| [gilyon/snes-tests](https://github.com/gilyon/snes-tests) `cputest-basic` (65816) | 1106 of 1107 | An instruction that crosses the end of a bank does not go on at the start of the same bank |
| `cputest-full` (with emulation mode) | 1609 of 1610 | The same |
| `spctest` (SPC700) | 1368 of 1368 | |
| [PeterLemon/SNES](https://github.com/PeterLemon/SNES) (demos with a reference picture) | 112 of 148 match | Three Super FX demos start two lines lower than in the picture, as their display table says; the others are pictures taken at another moment of an animation or with other input, high resolution and interlace (drawn at 256 pixels, one field), MSU-1 (run without its data files) |

The test ROMs are not part of this repository.

### snpputest (picture accuracy)

```bash
build/snpputest 2000 1
```

Draws random screens (here 2000, with random seed 1) with the emulator's line renderer and with a
slow reference written straight from the documented behaviour of the PPU, one pixel at a time, and
compares every pixel. It covers all background modes, both screens, sprites and their limits,
windows, colour math, mosaic, offset-per-tile, direct colour, the high resolution modes and register
changes between lines. `ctest` runs it as well.

`ctest --test-dir build` also runs `snaudiotest` (timing of the sound chip's registers, the end of samples, echo),
`pspaudiotest` (the PSP's sound queue) and `snmsutest` (the MSU-1). None of them needs a ROM.

What the renderer does not do: the 512-pixel wide modes (5, 6 and pseudo high resolution) are shown
256 pixels wide, each pixel being the average of two, and interlaced pictures show one field at a
time; the picture is always 224 lines; changes in the middle of a line take effect on the next one;
VRAM and palette writes are not blocked while the picture is drawn; the sprite overflow flags of
$213E are not set.

## Tested on real hardware

Tested on a PSP-2000. These games run at 60 FPS with no frame skip:

- Super Mario World
- Shin Megami Tensei
- Final Fantasy VI (III)
- F-Zero
- Earthworm Jim 2

Super Mario Kart holds 60 FPS the majority of the time. The coin at the start of a race and the computer drivers cause a small
amount of frame skipping to keep full speed.

Games with demanding chips, such as Star Fox (Super FX) and Super Mario RPG (SA-1), have frame rate problems. On original
hardware, expect games without add-on chips to run at 60 FPS, and games with the more powerful chips to lag.

## PSP build

SNGEXticle runs on the PSP as homebrew (custom firmware or an emulator such as PPSSPP).
Install the [pspdev](https://github.com/pspdev/pspdev) toolchain, then:

```bash
export PSPDEV=/path/to/pspdev
export PATH=$PSPDEV/bin:$PATH
psp-cmake -S . -B build-psp
cmake --build build-psp
```

To run the sound mixer and the colour math on the Media Engine (see below), first build and install
mcidclan's [libmecore](https://github.com/mcidclan/psp-media-engine-custom-core) into the pspdev tree
as its README describes. `psp-cmake` finds it automatically; without it both run on the main CPU.
Add `-DSNGEXTICLE_PSP_ME=OFF` for a [user-mode build](#user-mode-ps-vita-and-psps-without-custom-firmware)
that leaves it out.

Copy `build-psp/EBOOT.PBP` to `ms0:/PSP/GAME/SNGEXticle/`. The XMB icon and background are in
`SNGEXticle/Data/psp`, with the video and the sound that play while the cursor is on the icon
(see [below](#the-video-on-the-xmb)). The first start makes three folders next to `EBOOT.PBP`, one for each page of
the file browser. L and R change the page:

| Page | Folder | Files | Buttons |
|---|---|---|---|
| SNES | `ROMS/SNES` | `.sfc` `.smc` `.swc` `.fig` `.bin` | Cross: open |
| Game Boy | `ROMS/GB` | `.gb` `.gbc` `.sgb` | Cross: Game Boy, Square: Super Game Boy |
| Game Boy Color | `ROMS/GBC` | `.gb` `.gbc` `.sgb` | Cross: open |

ROMs may be in ZIP files on every platform; if one holds several, the PSP and the PS2 show a list. Triangle goes up a folder, so ROMs can be anywhere on the memory stick; each page remembers its folder.

| PSP | SNES | | |
|---|---|---|---|
| D-pad / analog stick | D-pad | L / R | L / R |
| Cross / Circle | B / A | Start / Select | Start / Select |
| Square / Triangle | Y / X | L + R + Select | Menu |

The menu also opens with Select in the ROM browser. It has save states (10 slots with their dates; L and R change
the slot), screen size (1x, fit, 4:3, full screen), smoothing, sound, an FPS counter, VSync, analog stick as D-pad and
reset / ROM list / exit. "Emulator settings" has a page for each console (L and R change the page) with frame skip
(auto or 0-5), CPU clock (222-333 MHz), the Media Engine (sound: sound mixing and colour math; picture (test), see
below; or off), palette lookup (GPU or CPU), the Game Boy's colours and border, and the
[speed hacks](#emulator-settings-and-speed-hacks). "Menu settings" has 17 colour themes (the last one is Windows 3.1's Hot Dog Stand), the menu's sound, Cross and Circle swapped, the
buttons that open the menu (five combinations), the small picture of the game, the questions before
loading, deleting, resetting and leaving, and the battery display.
Battery saves and save states are written to `SAVES/` next to `EBOOT.PBP`; settings to `SETTINGS.TXT`.
Save states include the state of the cartridge's coprocessor (DSP-1, Super FX, SA-1 or S-DD1), on
every platform; states saved by earlier versions still load.

Video is drawn with the GPU from a texture the emulator renders into directly, and sound is played
at the SNES's native 32 kHz on a hardware channel, so no resampling is needed.

**GPU palette lookup.** Most scanlines are a plain palette lookup of the main screen (no colour
math, no colour window). For those the emulator keeps the 8-bit pixels and a copy of the palette,
and the GPU converts them with a 256-colour CLUT while building the frame in VRAM, instead of the
CPU writing 32-bit pixels. Lines dimmed by the master brightness use a dimmed copy of the palette.
Lines with colour math are blended by the Media Engine (see below) or the CPU. The result is
identical either way.

**Audio playback.** The PSP queues two 512-sample stereo blocks (32 ms at 32 kHz) before
starting playback. If the queue runs dry, the output fades to silence and waits for two blocks
again. The desktop build includes a queue regression test, run with
`ctest --test-dir build -R psp_audio_queue --output-on-failure`.

**Sound mixing on the Media Engine.** The PSP's second CPU, the Media Engine, runs the SNES sound
mixer. The main CPU emulates in the core's deterministic mode, where the game only sees the
envelope-only mixer, and each frame hands the Media Engine the frame's DSP register writes (with
their cycle times), the sample address each key-on read, and the SPC RAM pages that changed. The
Media Engine replays them on its own copy of the DSP and mixes the frame while the main CPU
emulates the next one. This adds one frame of latency. During MSU-1 streaming, the main CPU
waits for the current frame's mix so the two audio sources stay aligned. The Media Engine is
started with libmecore by mcidclan (MIT licence, see `licenses/libmecore-MIT.txt`), whose kernel
helper needs custom firmware; on first start it writes `kcall.prx` next to `EBOOT.PBP`. If the
Media Engine cannot be started, or stops answering, its work moves to the main CPU. In PPSSPP, turn
on Media Engine emulation (`--me-core` for the command-line builds).

**Colour math on the Media Engine.** The Media Engine also does the colour math (transparency and
similar effects). For each line that needs it, the main CPU hands the Media Engine the line's 8-bit
main and sub screen pixels, the colour window and the palette, and goes on to the next line while
the Media Engine blends this one into the frame. The frame is complete before it is drawn, and the
pixels are identical to blending on the main CPU.

**The picture on the Media Engine (a test).** With the menu's Media Engine option on "picture", the
Media Engine renders the whole picture and the main CPU mixes the sound. For each line, the main CPU
hands over the PPU's registers and whatever video memory changed; the Media Engine renders the line
from its own copy. The frame is finished before it is shown, so there is no added delay, and the
output is bit-identical. Estimated fps in PPSSPP, and how long the main CPU waits for the Media
Engine in each frame:

| Game | Sound (default) | Picture | Wait |
|---|---|---|---|
| Super Mario Kart | 102 | 122 | 3.1 ms |
| Zelda: A Link to the Past | 145 | 152 | 2.1 ms |
| Final Fantasy III | 112 | 131 | 2.4 ms |
| Super Mario World | 113 | 94 | 6.5 ms |
| Star Fox | 70 | 77 | 1.1 ms |
| EarthBound | 144 | 169 | 1.6 ms |

The Media Engine now has more to do than the main CPU, and Super Mario World is slower for it. PPSSPP
does not emulate the caches or the two CPUs competing for memory, and this mode moves more data
between them, so it stays off by default until it has been measured on a real PSP.

### User mode: PS Vita, and PSPs without custom firmware

Only the Media Engine needs kernel access. Everything else runs in user mode, and without the Media
Engine the main CPU does its work, with the same picture and sound. SNGEXticle does that by itself:

- on a PS Vita (Adrenaline), which it recognises by a system file that only the Vita's PSP emulator has;
- if the last start did not survive starting the Media Engine: a file, `MESTART.TMP`, is there while
  it is being started, and if it is still there at the next start, the Media Engine is turned off;
- if L is held while SNGEXticle starts.

The last two change the menu's Media Engine option to "off"; it can be turned on again there.

A build with `-DSNGEXTICLE_PSP_ME=OFF` contains no Media Engine or kernel code at all and imports only
user-mode libraries, which the official firmware requires. The official firmware also only starts
signed programs; the build does not sign `EBOOT.PBP`.

In PPSSPP at 333 MHz, frames per second with the frames of the benchmark below:

| Game | With the Media Engine | User mode |
|---|---|---|
| Super Mario Kart | 102 | 94 |
| Zelda: A Link to the Past | 145 | 121 |
| Final Fantasy III | 111 | 103 |
| Super Mario World | 113 | 85 |
| Star Fox | 70 | 66 |
| Super Mario RPG | 86 | 75 |
| Yoshi's Island | 69 | 61 |

This has not been tried on a PS Vita or on a PSP with official firmware.

**Benchmark mode.** If `BENCH.TXT` exists next to `EBOOT.PBP`, each line
`<rom> <frames> [--hash] [--nodraw] [--cpumix] [--cpumath] [--cpupalette] [--meppu] [--hacks LIST] [--sgb] [--shot N] [--input A-B:BUTTONS]...`
is run as fast as possible and the results are written to `BENCH_RESULT.TXT`. `--hash` prints the
same per-frame hashes and audio hash as `snheadless --detmode`, so the PSP build can be compared
with a desktop build. For that line, `--cpumix` leaves the Media Engine off (sound mixing and colour
math on the main CPU), `--cpumath` does only the colour math on the main CPU, and `--cpupalette`
turns off the GPU palette lookup. `--meppu` renders the picture on the Media Engine (add `--cpumix`
for what the menu's "picture" does).

The PSP build produces bit-identical frames and sound to the desktop build (`snheadless
--detmode`) on all the games listed below, with and without the Media Engine, its colour math and
the GPU palette lookup (3000 frames each with scripted input, run in PPSSPP). Speed estimated in
PPSSPP at 333 MHz, drawing every frame, with no frame skip:

| Game | Estimated fps | Before the Media Engine and GPU work |
|---|---|---|
| ACME Animation Factory | 145 | - |
| The Legend of Zelda: A Link to the Past | 145 | 69 |
| EarthBound | 144 | - |
| Shin Megami Tensei if | 136 | 84 |
| Super Mario World | 113 | 67 |
| F-Zero | 112 | - |
| Final Fantasy III | 112 | 83 |
| ActRaiser | 108 | - |
| Super Mario Kart | 102 | 79 |
| Bubsy II | 98 | - |
| Super Mario RPG | 86 | 58 |
| Star Fox | 79 | 48 |
| Super Mario World 2: Yoshi's Island | 77 | - |

Yoshi's Island was measured over 5000 frames, into the first level.

Part of the gain is in the core and helps every platform: lines where colour math is on but the
sub screen is empty and the fixed colour is black are now treated as plain lines (most of Zelda's
lines, and many of Super Mario RPG's). Backgrounds that are on neither screen are not fetched, and the sub
screen is only drawn where colour math uses it. Colour math works on the console's 15-bit colours,
as the hardware does, three components in one operation. The decoded tile cache helps most where decoding bit
planes is expensive: on the PSP it adds 5-14%, on a 64-bit PC it breaks even.

PPSSPP counts roughly one cycle per instruction and does not model the PSP's cache misses, so real
hardware will be slower than these figures. Without drawing, the same games run at 150-290 fps
(Star Fox: 90, Yoshi's Island: 110), so the default automatic frame skip should keep most games at full speed.
Run the benchmark mode on a real PSP to measure it.

### The video on the XMB

`ICON1.PMF` (144x80 pixels) and `SND0.AT3` are made from a video file by `Tools/xmb/mkxmb.py`, which needs
ffmpeg and numpy:

```bash
python3 Tools/xmb/mkxmb.py video.mp4 21.95 out
```

The PSP accepts at most 500 KB for the two files together. That is about 22 seconds, with sound at
105 kbit/s and video at 64 kbit/s; then both start again. The ATRAC3 encoder and the program that writes the movie
container are original and small. Their output has been checked with ffmpeg and with a test program in PPSSPP
that decodes the sound; it has not been tried on a PSP's XMB.

## PS2 build

SNGEXticle runs on a PS2 that can start homebrew. Install the [ps2dev](https://github.com/ps2dev/ps2dev)
toolchain with ps2sdk and gsKit, then:

```bash
export PS2DEV=/path/to/ps2dev PS2SDK=$PS2DEV/ps2sdk GSKIT=$PS2DEV/gsKit
export PATH=$PS2DEV/bin:$PS2DEV/ee/bin:$PS2DEV/iop/bin:$PS2SDK/bin:$PATH
cmake -S . -B build-ps2 -DCMAKE_TOOLCHAIN_FILE=$PS2SDK/ps2dev.cmake
cmake --build build-ps2
```

The result is one file, `build-ps2/SNGEXTICLE.ELF`. Put it on a USB drive (FAT32 or exFAT) with the folders
`ROMS/SNES`, `ROMS/GB` and `ROMS/GBC` next to it and start it with a launcher such as wLaunchELF. If
the folders are missing, they are made. The ROM browser is that of the PSP, with L1 and R1 to change the page
and Square for the Super Game Boy. Triangle goes up a folder, and from the top folder of a drive to the list of drives.

| PS2 | SNES | | |
|---|---|---|---|
| D-pad / left stick | D-pad | L1 / R1 | L / R |
| Cross / Circle | B / A | Start / Select | Start / Select |
| Square / Triangle | Y / X | L2 + R2 | Menu |

The controller in port 2 is the second player. The menu has three pages (game, video and options; L1 and R1
change the page), "Emulator settings" as on the PSP, and, in place of the PSP's hardware settings, the video output: 480i, 240p, 480p, 576i or 288p. A mode that is not confirmed within ten
seconds is undone. Holding Start while SNGEXticle starts goes back to the console's normal mode.

Saves, save states and `SETTINGS.TXT` go next to the ELF. An ELF started from a memory card saves there;
save states take 0.5 MB each. An ELF started from a disc reads games from USB and saves to
the first memory card.

`BENCH.TXT` works as on the PSP, with `--hash`, `--nodraw`, `--hacks`, `--sgb`, `--gbc`, `--shot` and `--input`.

The port has only been run in the PS2 emulator Play!. There, the 13 SNES games of the PSP's table and eight Game Boy
games (as Game Boy, Super Game Boy and Color) produce the same frames and sound as the desktop build, bit for bit, and the browser, the menu, saving and the video modes
work. It has not been run on a PS2: USB drives, SD cards in a memory card adapter (MX4SIO) and the
speed are untested. The main CPU's clock is lower than the PSP's (294 against 333 MHz) and the port does
not use the vector units, so expect frame skipping, above all in Super FX and SA-1 games.

## Emulator settings and speed hacks

The menus of the PSP and the PS2 have a page for each console under "Emulator settings". The menu shows for every option
what it does and what it can break. All speed hacks are off at first, except "GSU idle-loop skip", which was always part of
the emulator and does not change what games do. "Restore defaults" goes back to that. Save states are the same with and without them.

`snheadless` and `BENCH.TXT` take the names in the second column: `--hacks gsuidle,idle,patches`. `patches+` is
the speed hack file's "All", and `all` turns on everything.

| SNES | `--hacks` | What it does | What it can break |
|---|---|---|---|
| CPU idle-loop skip | `idle` | skips the rest of a loop that only waits for the next interrupt. In SA-1 games both CPUs: also loops in which they wait for each other | nothing known: same picture and sound in all tests |
| GSU idle-loop skip | `gsuidle` | the same for the loop that waits for the Super FX | nothing known |
| GSU batch execution | `gsubatch` | the Super FX runs its whole program at once, not in pieces between the steps of the CPU. The CPU still sees it stop at the right time | torn or flickering pictures, or hangs, in a game whose CPU uses the chip's RAM while it runs. Star Fox and Yoshi's Island stayed the same in all tests |
| Coarse-grain sync | `coarse` | the sound CPU, Super FX and SA-1 run in longer stretches | loading sound takes a different time, music can stutter, games can hang |
| Speed hack file | `patches` | patches from `snesadvance.dat`: marked wait loops (Safe), or everything (All) | black screens, hangs, missing sound. With All, Star Fox and F-Zero do not start |
| Ignore windows | `windows` | nothing is cut out by the windows | round fades, spotlights, text boxes |
| Ignore add/sub | `colormath` | no transparency | fog, water, shadows; black skies |

| Game Boy (and Color) | `--hacks` | What it does | What it can break |
|---|---|---|---|
| CPU idle-loop skip | `idle` | as for the SNES | nothing known |
| Skip inaudible tones | `tones` | tones above 14 kHz are not computed | very high effects; a pause in the music may click |
| No double speed (Color only) | `single` | the CPU stays at normal speed | games that use double speed slow down |

**The speed hack file.** `snesadvance.dat` is a text file with patches for several hundred games that other SNES emulators for
handhelds use. It does not come with SNGEXticle; put it next to `EBOOT.PBP` or the ELF. A game is found by its CRC32, and the
menu shows how many patches there are for it. Patches that do not fit the ROM are left out. The ROM file is never changed.

The PSP build in PPSSPP, each game for its first 900 frames, in fps:

| Game | No hacks | CPU idle | Coarse sync | Hack file (Safe) |
|---|---|---|---|---|
| Super Mario Kart | 111 | 122 | 116 | 134 |
| Zelda: A Link to the Past | 195 | 199 | 209 | 200 |
| Final Fantasy III | 119 | 123 | 132 | 132 |
| Super Mario World | 119 | 128 | 125 | 138 |
| Star Fox | 84 | 84 | 92 | 84 |
| Super Mario RPG | 98 | 107 | 108 | 115 |
| ActRaiser | 131 | 151 | 132 | 144 |
| EarthBound | 166 | 188 | 177 | 215 |
| F-Zero | 131 | 145 | 139 | 131 |
| Yoshi's Island | 129 | 137 | 136 | 152 |

The picture hacks only help games that use the feature (ignoring windows: Super Mario World from 119 to 159 fps);
elsewhere they cost about half a percent. In Game Boy games the idle-loop skip is worth up to 12 %
(Tetris) and costs 1 to 2 % in games without such loops. Skipping inaudible tones takes Frogger from 180 to 309 fps.
"No double speed" has not been tried with a game that uses double speed.

GSU batch execution makes Star Fox about 5 % faster (77 to 81 fps over 1500 frames in PPSSPP) and Yoshi's Island about 1 %.
The SA-1 also runs in batches, as part of "CPU idle-loop skip": while the main CPU waits for it, it goes on without a stop at
each of the main CPU's reads, as long as those would read the same. That gives less than 1 % and changes nothing in the games.

Decoding tiles lazily is not an option but always on: a tile is decoded when it is first drawn, and again only when a write
has really changed it. In the games above 98 to 100 % of what is decoded is also drawn.

Hacks that were tried and taken out again, since they gained too little for what they broke: cached ROM/RAM pointers,
ignoring palette and fixed colour writes, mode 7 at half the resolution, and a coarser display sync for the Game Boy.

## Game Boy

SNGEXticle runs games for the original Game Boy on every platform. Open a `.gb` file like any other
ROM; a Game Boy cartridge is recognised by its header if it has another name. The SNES's B and A
keys are the Game Boy's B and A (Cross and Circle on the PSP and PS2, Z and X in the SDL2 version, S and X in
the Windows version).

- The whole console is emulated in step: CPU, timers, sprite DMA, picture and all four sound
  channels, to a quarter of a CPU cycle where games can see the difference.
- Cartridges: no mapper, MBC1 (and its multi-game version), MBC2, MBC3 with its clock, MBC5 and HuC1.
- Battery saves go to `<rom name>.sav`. The cartridge's clock is saved behind the RAM and goes on
  while the emulator is closed.
- Save states: `.gst` files (`.gs0` to `.gs9` on the PSP), separate from the SNES's.
- The shades can be chosen in "Emulator settings" on the PSP and the PS2 ("Colours"): GB Pocket (grey, the
  default), DMG Pea Soup, Warm Paper, GB Light, Cherry Blossom, Virtual Boy, Amber CRT and Ice Blue. `snheadless`
  takes `--gbpalette 0` to `7`. The Media Engine is
  not used for Game Boy games. In PPSSPP at 333 MHz they run at about 150 to 330 fps.

What it does not do: the link cable. Without the console's boot ROM there is no start-up logo. Sprite memory is not
corrupted by the 16-bit increments that do so on the console. Register changes in the middle of a line
take effect close to, but not always at, the right pixel.

The emulator is original code, written from the public documentation
([Pan Docs](https://gbdev.io/pandocs/)) and the results of test ROMs. Donkey Kong, DuckTales, Frogger,
Kirby's Dream Land, Pokemon Yellow, Super Mario Land, Super Mario Land 2 and Tetris have been run for
half a minute each, up to the first level. Test ROMs:

| Tests | Passed | |
|---|---|---|
| Mooneye test suite (those for the original Game Boy) | 94 of 94 | |
| Blargg's tests | 33 of 39 | Five test the sprite memory corruption, one needs a Game Boy Color |
| gbmicrotest | 480 of 513 | Most of the others report no result |
| dmg-acid2 | Identical picture | |
| rtc3test | Identical pictures | |

`snheadless` runs Game Boy games too. `--serial` prints what the game sends to the link port, which is
how many test ROMs report their results, `--regs` prints the CPU's registers at the end,
`--sgb` and `--gbc` choose the console, `--peek ADDR,BYTES` prints memory, and `--time N` sets the cartridge clock's time of day.

### Super Game Boy

Game Boy games can run on a Super Game Boy, the SNES adapter. Games made for it then have colours and
a border around the picture; others look as they do on a Game Boy. On the PSP, open the game with Square
instead of Cross; on Windows, choose Emu, Game Boy Model (a running game starts again); with the SDL2
version and `snheadless`, add `--sgb`.

- Colours (all palette commands), which parts of the screen use them (all attribute commands),
  borders, and freezing or blanking the picture.
- The commands for two to four joypads work, but the frontends only have one.
- On the PSP the border is shown once the game has sent it. "SGB border" in the menu turns it off, so
  that the game fills the screen. It runs at 140 to 280 fps in PPSSPP at 333 MHz.
- Save states are separate from the Game Boy's: `.sgs`, or `.ss0` to `.ss9` on the PSP. Battery saves
  are shared.

The adapter's software is not emulated: its functions are written anew here, from Pan Docs, and no file
of the adapter is needed. So there are no sound effects or music that games play with the adapter's own
sounds, and none of its borders, colours or menus. The speed is that of the Super Game Boy 2, which is a
Game Boy's; the first Super Game Boy is 2.4% faster.

A game can also send a program for the SNES itself, with its own picture and music: the arcade mode of
Space Invaders does. The SNES then runs next to the Game Boy, with a small firmware written for
SNGEXticle in place of the adapter's (`gbsnes.cpp`). On the PSP this takes more time: 94 fps with the
Media Engine and 84 without, in PPSSPP at 333 MHz.

The commands were checked one by one against Pan Docs, with random data, down to the pixels of the border.
While a game has its display off, the last picture stays, as on the adapter. These commands do nothing: the
two for the adapter's own sounds, those about its menus and screen saver, and two that do nothing on the
console either.

Tested with Donkey Kong, Pokemon Yellow and Space Invaders. The two joypad tests of SameSuite pass, and 93 of 94 tests of
the Mooneye suite for this console: the other is for the first Super Game Boy.

### Game Boy Color

Colour games run on a Game Boy Color: on the PSP, those opened from the Game Boy Color page; elsewhere,
all games that have colours. To choose another console, use Emu, Game Boy Model on Windows, or `--gb`,
`--sgb` or `--gbc` with the SDL2 version. `snheadless` only uses it with `--gbc`. Games that run on nothing else
always get a Color, except in `snheadless`.

- Both CPU speeds, the video RAM DMA, all palettes, tile attributes and priorities, the second bank of video
  RAM, and the work RAM banks.
- Games without colour also run. The console has a table that picks colours for them by name; it is not
  included. Instead there are five sets of colours of our own to choose from: "GBC PALETTE" in the
  PSP's menu, "Game Boy colours" in the PS2's.
- Games with colour are shown in the softer colours of the Color's screen. "GBC SCREEN" in the PSP's menu ("Colours" on the PS2)
  switches to the full, bright ones.
- Save states are separate again: `.gcs`, or `.cs0` to `.cs9` on the PSP. Battery saves are shared.
- In PPSSPP at 333 MHz games run at 150 to 300 fps.

What it does not do: infrared and the link cable. The bus conflicts during sprite DMA are not emulated.

Of the commercial games only Pokemon Yellow has been tested in colour. Test ROMs:

| Tests | Passed | |
|---|---|---|
| cgb-acid2 | Identical picture | |
| cgb-acid-hell | 2 pixels differ | |
| Mooneye test suite (those for the Color) | 85 of 86 | |
| Blargg's `cgb_sound` | All | |
| SameSuite | 43 of 74 | Most of the others test the pulse channels to the clock cycle |
| Gambatte's tests (hexadecimal results) | 2112 of 3023 | About 290 of the others test bus conflicts |

## Cartridge coprocessors

| Chip | Tested with | Notes |
|---|---|---|
| DSP-1 | Super Mario Kart | Other DSP-1 games are untested |
| Super FX (GSU-1, GSU-2) | Star Fox, Yoshi's Island | Other Super FX games (Stunt Race FX, Doom) are untested |
| SA-1 | Super Mario RPG | Character conversion type 1 is not emulated |
| S-DD1 | Not yet tested | Star Ocean, Street Fighter Alpha 2 |
| OBC1 | Not yet tested | Metal Combat: Falcon's Revenge |

The coprocessor implementations are original code written from public hardware documentation.

Super FX games start the GSU and then spin on its status register until it stops. Once the CPU has
made two identical passes through such a loop, the passes left in the current slice are skipped:
the GSU is run forward, and the CPU clock moves on by whole passes to the first read that would see
the GSU stopped. The CPU reads the same values at the same times as without skipping, so the output
is unchanged; on the PSP this, together with a cheaper instruction fetch and less work per GSU
instruction, takes Star Fox from 54 to 65 fps.

## MSU-1

Games that were changed to use the MSU-1, a chip that never was in a cartridge, stream data and 44.1 kHz stereo
music from files next to the ROM. They work on every platform. The files have the ROM's name (or, for a ROM in a ZIP
file, the archive's name or that of the ROM in it):

- `game.msu`: the data, up to 4 GB. It may be missing if there are tracks;
- `game-1.pcm`, `game-2.pcm`, ...: the tracks.

Reading with the CPU and with DMA, volume, repeat with a loop point, and resuming a track (revision 2) are
emulated. Save states include the MSU-1's position; they also load without its files, and states saved without them
load with them. It has been tested with a small program of our own (`snmsutest`) on the desktop and in PPSSPP, not with
a game. Streaming from a memory stick or a USB drive on a console is untested.

## Credits

- SNESticle: Icer Addis, 1997-2004 ([source](https://github.com/iaddis/SNESticle)), MIT licence
  (see `LICENSE`).
- Modern Windows build: [tmaul](https://github.com/tmaul/SNESticle) and contributors.
- zlib 1.4 (the decompressor only), used to read ROMs in ZIP files: Jean-loup Gailly and Mark Adler, zlib licence (see
  `Gep/Source/common/zlib/zlib.h`).
- libmecore, used to run code on the PSP's Media Engine: mcidclan, MIT licence
  (see `licenses/libmecore-MIT.txt`).
- ps2sdk and gsKit, used by the PS2 version: the ps2dev contributors, Academic Free License 2.0
  (see `licenses/ps2sdk-gsKit-AFL-2.0.txt`).

Apart from SNESticle, on which it is based, SNGEXticle contains no code from other emulators, and it
contains no console firmware. The start-up program of the
sound CPU (`snspcrom.c`) and the Super Game Boy's firmware are our own, written to the documented
protocols. Tables that hardware documentation prescribes, such as those of the S-DD1, are necessarily the
same in every emulator.
