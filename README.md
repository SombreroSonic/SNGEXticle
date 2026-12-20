# SNGEXticle

SNGEXticle is a Super Nintendo (SNES) emulator for Windows, Linux, macOS and the PSP. It is based on
SNESticle, written by Icer Addis between 1997 and 2004, by way of
[tmaul's fork](https://github.com/tmaul/SNESticle), which made the 2004 source build and run on
modern Windows.

Compared with SNESticle, SNGEXticle adds:

- the DSP-1, Super FX (GSU-1), SA-1, S-DD1 and OBC1 cartridge chips, so Super Mario Kart, Star Fox
  and Super Mario RPG run (see [Cartridge coprocessors](#cartridge-coprocessors));
- the master brightness (screen fades) and sound pitch modulation;
- faster 65816 memory access, colour math (with SSE2 or NEON where available) and DMA to VRAM, and
  a cache of decoded tiles, so tiles are decoded once instead of on every scanline;
- fixes for ROM over-reads, ROM header checks and undefined behaviour in the CPU and sound code;
- a portable CMake build with an SDL2 frontend, and a headless runner for testing and benchmarking;
- a PSP port that runs the sound mixer and the colour math on the PSP's second CPU, the Media Engine.

Pull requests welcome.

## Windows build

The Visual Studio 2019 project in [`SNGEXticle/Project/win32`](SNGEXticle/Project/win32) builds the
native Windows version (x86 and x64) with the free Community edition.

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
build/sngexticle game.sfc [--scale N] [--fullscreen] [--mute] [--fastrender]
```

| Key | SNES | Key | Function |
|---|---|---|---|
| Arrows | D-pad | Tab (hold) | Fast forward |
| Z / X | B / A | P | Pause |
| A / S | Y / X | F1 | Reset |
| Q / W | L / R | F2 / F4 | Save / load state |
| Enter | Start | Esc | Quit |
| Right Shift | Select | F6 | Fast rendering on / off |

The first game controller is mapped to pad 1. Battery RAM is saved to `<rom name>.srm` next to the ROM.

### snheadless (testing and benchmarking)

```bash
build/snheadless game.sfc 3000 --hash --shot 1000,2000 --input 400-405:S --wav
```

Runs a number of frames without a window and can print a hash of every frame, save PPM screenshots,
script joypad input and save the audio as WAV. It is useful for regression tests and for measuring speed.
`--hash` also prints a hash of all the audio, and `--detmode` emulates in the deterministic mode the
PSP build uses. `--softreset N` presses the reset button before frame N; `--savestate N` and
`--loadstate N` save a state before frame N and load it before a later frame. `--fastrender`
turns on fast rendering (see below).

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

Copy `build-psp/EBOOT.PBP` to `ms0:/PSP/GAME/SNGEXticle/` and put ROMs anywhere on the memory stick.
The XMB icon and background are in `SNGEXticle/Data/psp`.
On start-up a file browser lists folders and `.sfc` / `.smc` / `.swc` / `.fig` files.

| PSP | SNES | | |
|---|---|---|---|
| D-pad / analog stick | D-pad | L / R | L / R |
| Cross / Circle | B / A | Start / Select | Start / Select |
| Square / Triangle | Y / X | L + R + Select | Menu |

The menu has save states (10 slots), screen size (1x, fit, 4:3, full screen), smoothing, frame skip
(auto or 0-5), CPU clock (222-333 MHz), sound, an FPS counter, VSync, analog stick as D-pad, the
Media Engine (sound mixing and colour math; on or off), palette lookup (GPU or CPU), rendering
(accurate or fast) and reset / load ROM / exit.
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

**Sound mixing on the Media Engine.** The PSP's second CPU, the Media Engine, runs the SNES sound
mixer. The main CPU emulates in the core's deterministic mode, where the game only sees the
envelope-only mixer, and each frame hands the Media Engine the frame's DSP register writes (with
their cycle times), the sample address each key-on read, and the SPC RAM pages that changed. The
Media Engine replays them on its own copy of the DSP and mixes the frame while the main CPU
emulates the next one, so sound is one frame (17 ms) later; the samples are identical to mixing on
the main CPU. The Media Engine is
started with libmecore by mcidclan (MIT licence, see `licenses/libmecore-MIT.txt`), whose kernel
helper needs custom firmware; on first start it writes `kcall.prx` next to `EBOOT.PBP`. If the
Media Engine cannot be started, or stops answering, its work moves to the main CPU. In PPSSPP, turn
on Media Engine emulation (`--me-core` for the command-line builds).

**Colour math on the Media Engine.** The Media Engine also does the colour math (transparency and
similar effects). For each line that needs it, the main CPU hands the Media Engine the line's 8-bit
main and sub screen pixels, the colour window and the palette, and goes on to the next line while
the Media Engine blends this one into the frame. The frame is complete before it is drawn, and the
pixels are identical to blending on the main CPU.

**Benchmark mode.** If `BENCH.TXT` exists next to `EBOOT.PBP`, each line
`<rom> <frames> [--hash] [--nodraw] [--cpumix] [--cpumath] [--cpupalette] [--shot N] [--input A-B:BUTTONS]...`
is run as fast as possible and the results are written to `BENCH_RESULT.TXT`. `--hash` prints the
same per-frame hashes and audio hash as `snheadless --detmode`, so the PSP build can be compared
with a desktop build. For that line, `--cpumix` leaves the Media Engine off (sound mixing and colour
math on the main CPU), `--cpumath` does only the colour math on the main CPU, and `--cpupalette`
turns off the GPU palette lookup.

The PSP build produces bit-identical frames and sound to the desktop build (`snheadless
--detmode`) on all the games listed below, with and without the Media Engine, its colour math and
the GPU palette lookup (3000 frames each with scripted input, run in PPSSPP). Speed estimated in
PPSSPP at 333 MHz, drawing every frame, with no frame skip:

| Game | Estimated fps | Before the Media Engine and GPU work |
|---|---|---|
| EarthBound | 124 | - |
| The Legend of Zelda: A Link to the Past | 118 | 69 |
| ACME Animation Factory | 118 | - |
| Super Mario World | 111 | 67 |
| Final Fantasy III | 110 | 83 |
| Shin Megami Tensei if | 109 | 84 |
| ActRaiser | 107 | - |
| F-Zero | 103 | - |
| Super Mario Kart | 95 | 79 |
| Bubsy II | 87 | - |
| Super Mario RPG | 85 | 58 |
| Star Fox | 54 | 48 |

Part of the gain is in the core and helps every platform: lines where colour math is on but the
sub screen is empty and the fixed colour is black are now treated as plain lines (most of Zelda's
lines, and many of Super Mario RPG's). On CPUs without SSE2 or NEON, such as the PSP's, the colour
math is also done in one pass over the line. The decoded tile cache helps most where decoding bit
planes is expensive: on the PSP it adds 5-14%, on a 64-bit PC it breaks even.

PPSSPP counts roughly one cycle per instruction and does not model the PSP's cache misses, so real
hardware will be slower than these figures. Without drawing, the same games run at 150-290 fps
(Star Fox: 57), so the default automatic frame skip should keep most games at full speed.
Run the benchmark mode on a real PSP to measure it.

## Fast rendering

Fast rendering is an option for slow machines, in the style of the fast SNES renderers of the
1990s such as ZSNES's (written from scratch; no ZSNES code is used). It drops sub screen
transparency, the costliest part of drawing a line:

- The sub screen is not drawn. Its layers are drawn as solid layers of the main screen instead, in
  the usual priority order, so backgrounds that games put on the sub screen still appear.
- Colour math with an empty sub screen still works: the backdrop's colour math (sky gradients),
  fades, tints and the colour window are unchanged.
- Transparent overlays (water, fog, shadows, translucent window frames) are lost, and mosaic is
  ignored.

Only the picture changes; the emulation, save states and sound are identical. It is off by default:
`--fastrender` on the desktop (F6 toggles it while playing), the Rendering item in the PSP menu, or
`fastrender=1` in the PSP's `SETTINGS.TXT`. The gain is small, because lines without real
transparency already take a fast path: in PPSSPP, Final Fantasy III gains 5%, Super Mario World 3%,
Star Fox 2% and Super Mario RPG 2%, and the other test games 0-0.5%.

## Cartridge coprocessors

| Chip | Tested with | Notes |
|---|---|---|
| DSP-1 | Super Mario Kart | Other DSP-1 games are untested |
| Super FX (GSU-1) | Star Fox | GSU-2 games (Yoshi's Island, Doom) are untested |
| SA-1 | Super Mario RPG | Character conversion type 1 is not emulated |
| S-DD1 | Not yet tested | Star Ocean, Street Fighter Alpha 2 |
| OBC1 | Not yet tested | Metal Combat: Falcon's Revenge |

The coprocessor implementations are original code written from public hardware documentation.

## Credits

- SNESticle: Icer Addis, 1997-2004 ([source](https://github.com/iaddis/SNESticle)), MIT licence
  (see `LICENSE`).
- Modern Windows build: [tmaul](https://github.com/tmaul/SNESticle) and contributors.
- libmecore, used to run code on the PSP's Media Engine: mcidclan, MIT licence
  (see `licenses/libmecore-MIT.txt`).
