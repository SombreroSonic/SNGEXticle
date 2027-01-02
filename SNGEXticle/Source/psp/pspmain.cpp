//
// SNGEXticle for PSP
//
// Copy EBOOT.PBP to ms0:/PSP/GAME/SNGEXticle/ and put ROMs into the folders ROMS/SNES
// (.sfc/.smc/.swc/.fig/.zip), ROMS/GB (.gb/.zip) and ROMS/GBC (.gbc/.zip) next to it; they are made at the first
// start. Any other folder works too. Battery saves and save states are written to the SAVES folder;
// settings to SETTINGS.TXT.
//
// Choosing a ROM: L / R = SNES, Game Boy or Game Boy Color    Cross = open
//                 Square = open a Game Boy game on a Super Game Boy
//
// Controls (SNES layout):  D-pad / analog = D-pad    Cross = B    Circle = A
//                          Square = Y   Triangle = X  L / R = L / R
//                          Start / Select = Start / Select
//                          L + R + Select = menu
//           (Game Boy)     Circle / Triangle = A    Cross / Square = B
//
// Benchmark mode: if BENCH.TXT exists next to EBOOT.PBP, each line
//     <rom path> <frames> [--hash] [--nodraw] [--input A-B:BUTTONS]...
// is run as fast as possible (no audio, no frame limit), and the results are
// printed and written to BENCH_RESULT.TXT. --hash prints a hash of every frame
// in the same form as the desktop snheadless runner, so the two can be compared.
// --cpumix, --cpupalette and --cpumath do that work on the main CPU instead of
// the Media Engine or the GPU. --meppu runs the whole PPU on the Media Engine.
// --sgb runs a Game Boy game on a Super Game Boy.
//
// The Media Engine needs kernel access, which custom firmware gives. Everything else runs in user
// mode: without the Media Engine its work is done on the main CPU. That is so on a PS Vita, after a
// start that did not survive starting the Media Engine, when L is held at the start, and in a build
// without libmecore (SNGEXTICLE_PSP_ME=OFF), which contains no kernel code at all.
//

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <ctype.h>
#include <string>
#include <vector>
#include <algorithm>
#include <pspkernel.h>
#include <pspctrl.h>
#include <psppower.h>
#include <psprtc.h>
#include "types.h"
#include "dataio.h"
#include "ziprom.h"
#include "rendersurface.h"
#include "snes.h"
#include "snrom.h"
#include "snppucolor.h"
#include "emuoptions.h"
#include "snhackfile.h"
#include "gb.h"
#include "gbrom.h"
extern "C" {
#include "sncpu_c.h"
#include "snspc_c.h"
}
#include "pspvideo.h"
#include "pspsound.h"
#include "pspme.h"
#include "snstate.h"

PSP_MODULE_INFO("SNGEXticle", PSP_MODULE_USER, 1, 0);
PSP_MAIN_THREAD_ATTR(PSP_THREAD_ATTR_USER | PSP_THREAD_ATTR_VFPU);
PSP_HEAP_THRESHOLD_SIZE_KB(1024);		// all free memory except 1 MB for the system
PSP_MAIN_THREAD_STACK_SIZE_KB(256);

#define SCREEN_LINES	224

// SNES joypad bits
#define PAD_B		0x8000
#define PAD_Y		0x4000
#define PAD_SELECT	0x2000
#define PAD_START	0x1000
#define PAD_UP		0x0800
#define PAD_DOWN	0x0400
#define PAD_LEFT	0x0200
#define PAD_RIGHT	0x0100
#define PAD_A		0x0080
#define PAD_X		0x0040
#define PAD_L		0x0020
#define PAD_R		0x0010

// menu colour themes (0 = SNES Classic default)
enum MenuThemeE
{
	MTHEME_SNES,
	MTHEME_AMBER,
	MTHEME_GBLIGHT,
	MTHEME_PHOSPHOR,
	MTHEME_SYNTHWAVE,
	MTHEME_CLASSIC,
	MTHEME_FOLLOW_GB,
	MTHEME_GBPOCKET,
	MTHEME_DMG,
	MTHEME_WARM,
	MTHEME_CHERRY,
	MTHEME_VBOY,
	MTHEME_ICEBLUE,
	MTHEME_FAMICOM,
	MTHEME_AURORA,
	MTHEME_GRAPE,
	MTHEME_HOTDOG,

	MENU_THEME_NUM
};

#define MENU_THEME_DEFAULT	MTHEME_SNES
#define MENU_THEME_FOLLOW	MTHEME_FOLLOW_GB

#define MENU_COMBO_NUM		5
#define MENU_PREVIEW_LIVE	0
#define MENU_PREVIEW_DIM	1
#define MENU_PREVIEW_OFF	2
#define MENU_PREVIEW_NUM	3

struct MenuThemeT
{
	Uint32	uBg;
	Uint32	uPanel;
	Uint32	uSlotBg;
	Uint32	uDivider;
	Uint32	uBorder;
	Uint32	uDim;
	Uint32	uText;
	Uint32	uHilite;
	Uint32	uTitle;
	Uint32	uGood;
	Uint32	uBad;
};

static MenuThemeT _Theme =
{
	PSPRGB(0x18, 0x17, 0x1C),	// SNES Classic default
	PSPRGB(0x22, 0x20, 0x2A),
	PSPRGB(0x3A, 0x33, 0x52),
	PSPRGB(0x4C, 0x45, 0x62),
	PSPRGB(0x84, 0x71, 0xC6),
	PSPRGB(0x9D, 0x97, 0xB0),
	PSPRGB(0xEA, 0xE8, 0xF0),
	PSPRGB(0xFF, 0xD8, 0x66),
	PSPRGB(0xB5, 0xA3, 0xFF),
	PSPRGB(120, 230, 128),
	PSPRGB(255, 104, 104),
};

#define COLOR_BG		(_Theme.uBg)
#define COLOR_TEXT		(_Theme.uText)
#define COLOR_DIM		(_Theme.uDim)
#define COLOR_HILITE	(_Theme.uHilite)
#define COLOR_TITLE		(_Theme.uTitle)
#define COLOR_PANEL		(_Theme.uPanel)
#define COLOR_BORDER	(_Theme.uBorder)
#define COLOR_DIVIDER	(_Theme.uDivider)
#define COLOR_SLOT_BG	(_Theme.uSlotBg)
#define COLOR_GOOD		(_Theme.uGood)
#define COLOR_BAD		(_Theme.uBad)

//
// settings
//

// what runs on the Media Engine
enum PspMediaEngineE
{
	PSPME_OFF,
	PSPME_SOUND,		// sound mixing and colour math
	PSPME_PICTURE,		// the PPU; the sound is mixed on the main CPU

	PSPME_NUM
};

// the pages of the rom browser
enum SystemE
{
	SYSTEM_SNES,
	SYSTEM_GB,
	SYSTEM_GBC,

	SYSTEM_NUM
};

struct SettingsT
{
	int		iScale;			// PspScaleE
	int		bFilter;
	int		iFrameSkip;		// -1 = auto, 0..5 fixed
	int		iCpuMhz;		// 222, 266, 300 or 333
	int		bSound;
	int		bShowFps;
	int		bVsync;
	int		bAnalog;		// analog stick drives the d-pad
	int		iSlot;
	char	Dir[SYSTEM_NUM][256];	// the rom browser's folders
	int		iSystem;		// ... and page
	int		iMediaEngine;	// PspMediaEngineE
	int		bGpuPalette;	// palette lookup of plain lines on the GPU
	int		iGbColors;		// Game Boy shades: 0..GB_SHADES_NUM-1
	int		bSgbBorder;		// show the Super Game Boy's border
	int		iGbcPalette;	// Game Boy Color: the colours for games that have none
	int		bGbcScreen;		// ... and colours as on its screen, for games that have their own
	int		iMenuTheme;		// 0=Default, 1=Follow GB, 2..=GB shade palette
	int		bSwapXO;		// 0=X OK / O Back, 1=O OK / X Back
	int		iMenuCombo;		// 0..MENU_COMBO_NUM-1
	int		bConfirmPopups;	// 1=show confirm popups on Load/Delete/Reset/Exit
	int		iMenuPreview;	// 0=Live, 1=Dimmed, 2=Off
	int		bShowBattery;	// 1=show Battery[...] in menu footer
	int		bMenuSound;		// 1=play click sound when navigating menus
	Uint32	uHacks[EMUOPTIONPAGE_NUM];	// speed hacks (see emuoptions.h)
};

static SettingsT _Settings =
{
	PSPSCALE_FIT, 1, -1, 333, 1, 0, 0, 1, 0, {"", "", ""}, SYSTEM_SNES, 1, 1, 0, 1, 0, 1,
	MENU_THEME_DEFAULT, 0, 0, 1, MENU_PREVIEW_LIVE, 1, 1, {SNESHACK_DEFAULT, 0, 0}
};

static Uint32 _BlendRgb(Uint32 uA, Uint32 uB, Uint32 uPctB)
{
	Uint32 uPctA = 100 - uPctB;
	Uint32 r = (((uA >> 16) & 0xFF) * uPctA + ((uB >> 16) & 0xFF) * uPctB) / 100;
	Uint32 g = (((uA >>  8) & 0xFF) * uPctA + ((uB >>  8) & 0xFF) * uPctB) / 100;
	Uint32 b = (((uA >>  0) & 0xFF) * uPctA + ((uB >>  0) & 0xFF) * uPctB) / 100;
	return PSPRGB(r, g, b);
}

static Uint32 _ScaleRgb(Uint32 uRgb, Uint32 uPct)
{
	Uint32 r = (((uRgb >> 16) & 0xFF) * uPct) / 100;
	Uint32 g = (((uRgb >>  8) & 0xFF) * uPct) / 100;
	Uint32 b = (((uRgb >>  0) & 0xFF) * uPct) / 100;
	return PSPRGB(r, g, b);
}

static const char * const _MenuThemeNames[MENU_THEME_NUM] =
{
	"SNES Classic",
	"Amber CRT",
	"GB Light (Teal)",
	"Phosphor",
	"Synthwave",
	"Classic Black",
	"Follow GB",
	"GB Pocket",
	"DMG Pea Soup",
	"Warm Paper",
	"Cherry Blossom",
	"Virtual Boy",
	"Ice Blue",
	"Famicom Red",
	"Aurora",
	"Atomic Grape",
	"Hot Dog Stand",
};

// Maps the non-custom GB-palette menu themes to gb.cpp's shade palette indices (or -1).
static Int32 _ThemeToGbPalette(Int32 iTheme)
{
	switch (iTheme)
	{
	case MTHEME_FOLLOW_GB: return _Settings.iGbColors;
	case MTHEME_GBPOCKET:  return 0;
	case MTHEME_DMG:       return 1;
	case MTHEME_WARM:      return 2;
	case MTHEME_CHERRY:    return 4;
	case MTHEME_VBOY:      return 5;
	case MTHEME_ICEBLUE:   return 7;
	default:               return -1;
	}
}

static const char *_MenuThemeName(Int32 iTheme)
{
	if (iTheme < 0 || iTheme >= MENU_THEME_NUM) iTheme = MENU_THEME_DEFAULT;
	return _MenuThemeNames[iTheme];
}

static void _UpdateTheme()
{
	switch (_Settings.iMenuTheme)
	{
	case MTHEME_SNES:
		_Theme = { PSPRGB(0x18,0x17,0x1C), PSPRGB(0x22,0x20,0x2A), PSPRGB(0x3A,0x33,0x52), PSPRGB(0x4C,0x45,0x62),
			PSPRGB(0x84,0x71,0xC6), PSPRGB(0x9D,0x97,0xB0), PSPRGB(0xEA,0xE8,0xF0), PSPRGB(0xFF,0xD8,0x66),
			PSPRGB(0xB5,0xA3,0xFF), PSPRGB(120,230,128), PSPRGB(255,104,104) };
		return;
	case MTHEME_AMBER:
		_Theme = { PSPRGB(0x0E,0x09,0x04), PSPRGB(0x18,0x10,0x06), PSPRGB(0x36,0x20,0x08), PSPRGB(0x4A,0x2B,0x0A),
			PSPRGB(0xD8,0x8A,0x24), PSPRGB(0xA8,0x72,0x2C), PSPRGB(0xFF,0xD4,0x66), PSPRGB(0xFF,0xF0,0xA8),
			PSPRGB(0xFF,0xAA,0x33), PSPRGB(120,230,128), PSPRGB(255,104,104) };
		return;
	case MTHEME_GBLIGHT:
		_Theme = { PSPRGB(0x06,0x18,0x1C), PSPRGB(0x0A,0x24,0x29), PSPRGB(0x12,0x3C,0x42), PSPRGB(0x1B,0x52,0x58),
			PSPRGB(0x4E,0xCB,0xC4), PSPRGB(0x5F,0x9E,0x9C), PSPRGB(0xD6,0xFF,0xF6), PSPRGB(0xFF,0xFF,0xFF),
			PSPRGB(0x72,0xE8,0xE0), PSPRGB(120,230,128), PSPRGB(255,104,104) };
		return;
	case MTHEME_PHOSPHOR:
		_Theme = { PSPRGB(0x00,0x00,0x00), PSPRGB(0x04,0x10,0x06), PSPRGB(0x0A,0x29,0x10), PSPRGB(0x12,0x40,0x19),
			PSPRGB(0x24,0x8A,0x34), PSPRGB(0x2E,0xA0,0x42), PSPRGB(0x5A,0xFF,0x6E), PSPRGB(0xC2,0xFF,0xC9),
			PSPRGB(0x3C,0xE8,0x54), PSPRGB(0x7E,0xFF,0x8E), PSPRGB(0xFF,0x68,0x68) };
		return;
	case MTHEME_SYNTHWAVE:
		_Theme = { PSPRGB(0x12,0x0A,0x26), PSPRGB(0x1B,0x0F,0x36), PSPRGB(0x3B,0x18,0x54), PSPRGB(0x52,0x20,0x6E),
			PSPRGB(0xE6,0x40,0xB0), PSPRGB(0xB0,0x78,0xB8), PSPRGB(0xFF,0xD6,0x99), PSPRGB(0xFF,0xF0,0x78),
			PSPRGB(0xFF,0x77,0xD4), PSPRGB(120,230,128), PSPRGB(255,104,120) };
		return;
	case MTHEME_CLASSIC:
		_Theme = { PSPRGB(  0,   0,   0), PSPRGB( 10,  12,  18), PSPRGB( 26,  38,  64), PSPRGB( 48,  54,  68),
			PSPRGB(132, 138, 150), PSPRGB(128, 134, 148), PSPRGB(232, 234, 240), PSPRGB(255, 224, 102),
			PSPRGB(104, 148, 255), PSPRGB(120, 230, 128), PSPRGB(255, 104, 104) };
		return;
	case MTHEME_FAMICOM:
		// wine red, cream and gold
		_Theme = { PSPRGB(0x2A,0x08,0x0E), PSPRGB(0x38,0x0C,0x14), PSPRGB(0x62,0x18,0x22), PSPRGB(0x74,0x24,0x2C),
			PSPRGB(0xD0,0xA4,0x50), PSPRGB(0xC0,0x94,0x88), PSPRGB(0xF6,0xEA,0xD2), PSPRGB(0xFF,0xCC,0x44),
			PSPRGB(0xF0,0xB8,0x78), PSPRGB(0x9C,0xE0,0x88), PSPRGB(0xFF,0x90,0x80) };
		return;
	case MTHEME_AURORA:
		// night sky, mint and violet
		_Theme = { PSPRGB(0x07,0x0D,0x22), PSPRGB(0x0C,0x15,0x32), PSPRGB(0x22,0x2C,0x62), PSPRGB(0x2A,0x3A,0x6C),
			PSPRGB(0x8C,0x74,0xF0), PSPRGB(0x84,0x94,0xC4), PSPRGB(0xDC,0xEA,0xFF), PSPRGB(0x66,0xFF,0xC0),
			PSPRGB(0xB4,0x9C,0xFF), PSPRGB(0x66,0xF0,0xA0), PSPRGB(0xFF,0x78,0x98) };
		return;
	case MTHEME_GRAPE:
		// clear purple plastic with lime
		_Theme = { PSPRGB(0x24,0x10,0x38), PSPRGB(0x30,0x18,0x4A), PSPRGB(0x50,0x2C,0x74), PSPRGB(0x5E,0x38,0x84),
			PSPRGB(0xA8,0x7C,0xDC), PSPRGB(0xB4,0x9A,0xCC), PSPRGB(0xF2,0xE8,0xFC), PSPRGB(0xC6,0xFF,0x4C),
			PSPRGB(0xE0,0xB0,0xFF), PSPRGB(0x98,0xF0,0x70), PSPRGB(0xFF,0x80,0x90) };
		return;
	case MTHEME_HOTDOG:
		// the colour scheme of Windows 3.1: red windows on a yellow desktop (see _DrawFrameChrome)
		_Theme = { PSPRGB(0xE0,0x00,0x00), PSPRGB(0xC0,0x00,0x00), PSPRGB(0x00,0x00,0x00), PSPRGB(0x00,0x00,0x00),
			PSPRGB(0x00,0x00,0x00), PSPRGB(0xFF,0xC8,0xB0), PSPRGB(0xFF,0xFF,0xFF), PSPRGB(0xFF,0xFF,0x00),
			PSPRGB(0xFF,0xFF,0x00), PSPRGB(0xFF,0xFF,0xFF), PSPRGB(0x00,0x00,0x00) };
		return;
	default:
		break;
	}
	Int32 iPal = _ThemeToGbPalette(_Settings.iMenuTheme);
	if (iPal < 0) iPal = _Settings.iGbColors;
	const Uint32 *p = GbSystem::GetShadeColors(iPal);
	_Theme.uBg      = _ScaleRgb(p[3], 35);
	_Theme.uPanel   = _ScaleRgb(p[3], 70);
	_Theme.uSlotBg  = _BlendRgb(p[3], p[2], 45);
	_Theme.uDivider = _BlendRgb(p[3], p[2], 72);
	_Theme.uBorder  = _ScaleRgb(p[1], 100);
	_Theme.uDim     = _BlendRgb(p[2], p[1], 55);
	_Theme.uText    = _BlendRgb(p[1], p[0], 78);
	_Theme.uHilite  = _ScaleRgb(p[0], 100);
	_Theme.uTitle   = _BlendRgb(p[1], p[0], 40);
	_Theme.uGood    = PSPRGB(120, 230, 128);
	_Theme.uBad     = PSPRGB(255, 104, 104);
}

static void _PlayMenuSfx()
{
	if (_Settings.bMenuSound) PspSoundPlayMenuSfx();
}

static Uint32 _BtnOk()   { return _Settings.bSwapXO ? PSP_CTRL_CIRCLE : PSP_CTRL_CROSS; }
static Uint32 _BtnBack() { return _Settings.bSwapXO ? PSP_CTRL_CROSS  : PSP_CTRL_CIRCLE; }
static const char *_OkKey()   { return _Settings.bSwapXO ? "O" : "X"; }
static const char *_BackKey() { return _Settings.bSwapXO ? "X" : "O"; }

static const char *_MenuComboNames[MENU_COMBO_NUM] = {"L+R+Select", "L+R+Start", "L+R", "L+Select", "R+Select"};
static const Uint32 _MenuComboMasks[MENU_COMBO_NUM] =
{
	PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER | PSP_CTRL_SELECT,
	PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER | PSP_CTRL_START,
	PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER,
	PSP_CTRL_LTRIGGER | PSP_CTRL_SELECT,
	PSP_CTRL_RTRIGGER | PSP_CTRL_SELECT,
};

static const char *_MenuPreviewNames[MENU_PREVIEW_NUM] = {"Live", "Dimmed", "Off"};

static std::string _AppDir;			// folder of EBOOT.PBP, with a trailing slash
static volatile Bool _bExitRequested;
static const char *_pNoMe;			// why the Media Engine cannot be used; NULL: it can be tried

//
// helpers
//

static Uint8 *_LoadFile(const char *pFileName, Uint32 *pSize)
{
	FILE *pFile = fopen(pFileName, "rb");
	Uint8 *pData;
	long nBytes;
	if (!pFile) return NULL;
	if (fseek(pFile, 0, SEEK_END) != 0) { fclose(pFile); return NULL; }
	nBytes = ftell(pFile);
	if (nBytes < 0 || fseek(pFile, 0, SEEK_SET) != 0) { fclose(pFile); return NULL; }
	pData = (Uint8 *)malloc(nBytes > 0 ? (size_t)nBytes : 1);
	if (pData && nBytes > 0 && fread(pData, 1, (size_t)nBytes, pFile) != (size_t)nBytes)
	{
		free(pData);
		pData = NULL;
	}
	fclose(pFile);
	if (pData) *pSize = (Uint32)nBytes;
	return pData;
}

static Bool _SaveFile(const std::string &FileName, const void *pData, Uint32 nBytes)
{
	FILE *pFile = fopen(FileName.c_str(), "wb");
	Bool bOk;
	if (!pFile) return FALSE;
	bOk = fwrite(pData, 1, nBytes, pFile) == nBytes;
	if (fflush(pFile) != 0) bOk = FALSE;
	if (fclose(pFile) != 0) bOk = FALSE;
	return bOk;
}

static Bool _FileExists(const std::string &FileName)
{
	SceIoStat Stat;
	return sceIoGetstat(FileName.c_str(), &Stat) >= 0;
}

static std::string _BaseName(const std::string &Path)
{
	size_t uSlash = Path.find_last_of("/:");
	std::string Name = (uSlash == std::string::npos) ? Path : Path.substr(uSlash + 1);
	size_t uDot = Name.find_last_of('.');
	if (uDot != std::string::npos) Name.erase(uDot);
	return Name;
}

static Uint64 _TimeUs()
{
	return sceKernelGetSystemTimeWide();
}

static void _SetCpuClock(int iMhz)
{
	if (iMhz < 222 || iMhz > 333) iMhz = 333;
	scePowerSetClockFrequency(iMhz, iMhz, iMhz / 2);
}

//
// settings file (key=value lines)
//

static const char *_HackKeys[EMUOPTIONPAGE_NUM] = {"hacks_snes", "hacks_gb", "hacks_gbc"};
static const char *_DirKeys[SYSTEM_NUM] = {"dirsnes", "dirgb", "dirgbc"};

static void _LoadSettings()
{
	FILE *pFile = fopen((_AppDir + "SETTINGS.TXT").c_str(), "r");
	char Line[300];
	if (!pFile) return;
	while (fgets(Line, sizeof(Line), pFile))
	{
		char *pValue = strchr(Line, '=');
		char *pEnd;
		if (!pValue) continue;
		*pValue++ = 0;
		pEnd = pValue + strlen(pValue);
		while (pEnd > pValue && (pEnd[-1] == '\n' || pEnd[-1] == '\r')) *--pEnd = 0;

		if (!strcmp(Line, "scale"))          _Settings.iScale = atoi(pValue);
		else if (!strcmp(Line, "filter"))    _Settings.bFilter = atoi(pValue);
		else if (!strcmp(Line, "frameskip")) _Settings.iFrameSkip = atoi(pValue);
		else if (!strcmp(Line, "cpu"))       _Settings.iCpuMhz = atoi(pValue);
		else if (!strcmp(Line, "sound"))     _Settings.bSound = atoi(pValue);
		else if (!strcmp(Line, "showfps"))   _Settings.bShowFps = atoi(pValue);
		else if (!strcmp(Line, "vsync"))     _Settings.bVsync = atoi(pValue);
		else if (!strcmp(Line, "analog"))    _Settings.bAnalog = atoi(pValue);
		else if (!strcmp(Line, "slot"))      _Settings.iSlot = atoi(pValue);
		else if (!strcmp(Line, "meaudio"))   _Settings.iMediaEngine = atoi(pValue);
		else if (!strcmp(Line, "gpupalette")) _Settings.bGpuPalette = atoi(pValue);
		else if (!strcmp(Line, "gbcolors")) _Settings.iGbColors = atoi(pValue);
		else if (!strcmp(Line, "sgbborder")) _Settings.bSgbBorder = atoi(pValue);
		else if (!strcmp(Line, "gbcpalette")) _Settings.iGbcPalette = atoi(pValue);
		else if (!strcmp(Line, "gbcscreen")) _Settings.bGbcScreen = atoi(pValue);
		else if (!strcmp(Line, "menutheme")) _Settings.iMenuTheme = atoi(pValue);
		else if (!strcmp(Line, "swapxo"))    _Settings.bSwapXO = atoi(pValue);
		else if (!strcmp(Line, "menucombo")) _Settings.iMenuCombo = atoi(pValue);
		else if (!strcmp(Line, "confirmpop")) _Settings.bConfirmPopups = atoi(pValue);
		else if (!strcmp(Line, "menupreview")) _Settings.iMenuPreview = atoi(pValue);
		else if (!strcmp(Line, "showbattery")) _Settings.bShowBattery = atoi(pValue);
		else if (!strcmp(Line, "menusound"))   _Settings.bMenuSound = atoi(pValue);
		else if (!strcmp(Line, "system")) _Settings.iSystem = atoi(pValue);
		else for (int i = 0; i < SYSTEM_NUM; i++)
		{
			if (!strcmp(Line, _HackKeys[i])) _Settings.uHacks[i] = (Uint32)strtoul(pValue, NULL, 0) & EmuOptionGetAll(i);
			if (!strcmp(Line, _DirKeys[i])) snprintf(_Settings.Dir[i], sizeof(_Settings.Dir[i]), "%s", pValue);
		}
	}
	fclose(pFile);

	if (_Settings.iScale < 0 || _Settings.iScale >= PSPSCALE_NUM) _Settings.iScale = PSPSCALE_FIT;
	if (_Settings.iFrameSkip < -1 || _Settings.iFrameSkip > 5) _Settings.iFrameSkip = -1;
	if (_Settings.iMediaEngine < 0 || _Settings.iMediaEngine >= PSPME_NUM) _Settings.iMediaEngine = PSPME_SOUND;
	if (_Settings.iGbColors < 0 || _Settings.iGbColors >= GB_SHADES_NUM) _Settings.iGbColors = 0;
	if (_Settings.iGbcPalette < 0 || _Settings.iGbcPalette >= GBCGB_PALETTES) _Settings.iGbcPalette = 0;
	if (_Settings.iMenuTheme < 0 || _Settings.iMenuTheme >= MENU_THEME_NUM) _Settings.iMenuTheme = MENU_THEME_DEFAULT;
	if (_Settings.iMenuCombo < 0 || _Settings.iMenuCombo >= MENU_COMBO_NUM) _Settings.iMenuCombo = 0;
	if (_Settings.iMenuPreview < 0 || _Settings.iMenuPreview >= MENU_PREVIEW_NUM) _Settings.iMenuPreview = MENU_PREVIEW_LIVE;
	_Settings.bSwapXO = _Settings.bSwapXO ? 1 : 0;
	_Settings.bConfirmPopups = _Settings.bConfirmPopups ? 1 : 0;
	_Settings.bShowBattery = _Settings.bShowBattery ? 1 : 0;
	_Settings.bMenuSound = _Settings.bMenuSound ? 1 : 0;
	_UpdateTheme();
	if (_Settings.iSlot < 0 || _Settings.iSlot > 9) _Settings.iSlot = 0;
	if (_Settings.iSystem < 0 || _Settings.iSystem >= SYSTEM_NUM) _Settings.iSystem = SYSTEM_SNES;
}

static void _SaveSettings()
{
	FILE *pFile = fopen((_AppDir + "SETTINGS.TXT").c_str(), "w");
	if (!pFile) return;
	fprintf(pFile, "scale=%d\nfilter=%d\nframeskip=%d\ncpu=%d\nsound=%d\nshowfps=%d\nvsync=%d\nanalog=%d\nslot=%d\nmeaudio=%d\ngpupalette=%d\ngbcolors=%d\nsgbborder=%d\ngbcpalette=%d\ngbcscreen=%d\nmenutheme=%d\nswapxo=%d\nmenucombo=%d\nconfirmpop=%d\nmenupreview=%d\nshowbattery=%d\nmenusound=%d\nsystem=%d\n",
		_Settings.iScale, _Settings.bFilter, _Settings.iFrameSkip, _Settings.iCpuMhz, _Settings.bSound,
		_Settings.bShowFps, _Settings.bVsync, _Settings.bAnalog, _Settings.iSlot, _Settings.iMediaEngine, _Settings.bGpuPalette, _Settings.iGbColors,
		_Settings.bSgbBorder, _Settings.iGbcPalette, _Settings.bGbcScreen,
		_Settings.iMenuTheme, _Settings.bSwapXO, _Settings.iMenuCombo, _Settings.bConfirmPopups, _Settings.iMenuPreview, _Settings.bShowBattery, _Settings.bMenuSound,
		_Settings.iSystem);
	for (int i = 0; i < EMUOPTIONPAGE_NUM; i++) fprintf(pFile, "%s=0x%x\n", _HackKeys[i], (unsigned)_Settings.uHacks[i]);
	for (int i = 0; i < SYSTEM_NUM; i++) fprintf(pFile, "%s=%s\n", _DirKeys[i], _Settings.Dir[i]);
	fclose(pFile);
}

//
// exit callback (HOME button -> "Quit game")
//

static int _ExitCallback(int arg1, int arg2, void *common)
{
	_bExitRequested = TRUE;
	return 0;
}

static int _CallbackThread(SceSize args, void *argp)
{
	int iCallback = sceKernelCreateCallback("exit", _ExitCallback, NULL);
	sceKernelRegisterExitCallback(iCallback);
	sceKernelSleepThreadCB();
	return 0;
}

static void _SetupCallbacks()
{
	int iThread = sceKernelCreateThread("callbacks", _CallbackThread, 0x11, 0x1000, 0, NULL);
	if (iThread >= 0) sceKernelStartThread(iThread, 0, NULL);
}

//
// input
//

static Uint32 _uPrevButtons;

// returns buttons held now; *puPressed gets those newly pressed since the last call
static Uint32 _ReadButtons(Uint32 *puPressed, SceCtrlData *pData)
{
	SceCtrlData Data;
	Uint32 uButtons;
	sceCtrlPeekBufferPositive(&Data, 1);
	uButtons = Data.Buttons;
	if (puPressed) *puPressed = uButtons & ~_uPrevButtons;
	_uPrevButtons = uButtons;
	if (pData) *pData = Data;
	return uButtons;
}

// menu-style input with key repeat for the d-pad
static Uint32 _ReadMenuButtons()
{
	static Uint32 _uHeldFrames;
	Uint32 uPressed, uHeld;
	const Uint32 uRepeatMask = PSP_CTRL_UP | PSP_CTRL_DOWN | PSP_CTRL_LEFT | PSP_CTRL_RIGHT | PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER;

	uHeld = _ReadButtons(&uPressed, NULL);
	if (uHeld & uRepeatMask)
	{
		_uHeldFrames++;
		if (_uHeldFrames > 20 && (_uHeldFrames & 3) == 0) uPressed |= uHeld & uRepeatMask;
	} else
	{
		_uHeldFrames = 0;
	}
	return uPressed;
}

static Uint16 _MapToSnes(Uint32 uButtons, const SceCtrlData &Data)
{
	Uint16 uPad = 0;
	if (uButtons & PSP_CTRL_UP)       uPad |= PAD_UP;
	if (uButtons & PSP_CTRL_DOWN)     uPad |= PAD_DOWN;
	if (uButtons & PSP_CTRL_LEFT)     uPad |= PAD_LEFT;
	if (uButtons & PSP_CTRL_RIGHT)    uPad |= PAD_RIGHT;
	if (uButtons & PSP_CTRL_CROSS)    uPad |= PAD_B;
	if (uButtons & PSP_CTRL_CIRCLE)   uPad |= PAD_A;
	if (uButtons & PSP_CTRL_SQUARE)   uPad |= PAD_Y;
	if (uButtons & PSP_CTRL_TRIANGLE) uPad |= PAD_X;
	if (uButtons & PSP_CTRL_LTRIGGER) uPad |= PAD_L;
	if (uButtons & PSP_CTRL_RTRIGGER) uPad |= PAD_R;
	if (uButtons & PSP_CTRL_START)    uPad |= PAD_START;
	if (uButtons & PSP_CTRL_SELECT)   uPad |= PAD_SELECT;

	if (_Settings.bAnalog)
	{
		if (Data.Lx <  64) uPad |= PAD_LEFT;
		if (Data.Lx > 192) uPad |= PAD_RIGHT;
		if (Data.Ly <  64) uPad |= PAD_UP;
		if (Data.Ly > 192) uPad |= PAD_DOWN;
	}

	// the SNES pad cannot press opposite directions; some games misbehave if it happens
	if ((uPad & (PAD_LEFT | PAD_RIGHT)) == (PAD_LEFT | PAD_RIGHT)) uPad &= ~(PAD_LEFT | PAD_RIGHT);
	if ((uPad & (PAD_UP | PAD_DOWN)) == (PAD_UP | PAD_DOWN)) uPad &= ~(PAD_UP | PAD_DOWN);
	return uPad;
}

//
// emulator state
//

static SnesRom _Rom;
static SnesSystem _Snes;
static GbRom _GbRom;
static GbSystem _Gb;
static Bool _bGb;					// the loaded game is for the Game Boy
static Emu::System *_pSystem = &_Snes;	// what runs the loaded game
static Emu::Rom *_pRom = &_Rom;
static CRenderSurface _Surface;
static CPspMixBuffer _MixBuffer;
static Bool _bAudioReady;
static SNPPUColorCalibT _ColorCalib = {0.9f, 15.0f, 0.2f};

static Uint8 *_pRomData;
static std::string _RomPath, _RomEntryName, _SramPath;
static std::string _SaveName;		// base name of the game's saves and states
static std::vector<Uint8> _SavedSram;
static Bool _bRomLoaded;
static Bool _bBenchMode;		// battery ram is neither loaded nor saved, so runs are repeatable

// 64-bit sceIo backend so MSU-1 .msu data files can exceed 2 GB on FAT32
static void *_PspMsuOpen(const char *pPath, void *pUser)
{
	(void)pUser;
	SceUID Fd = sceIoOpen(pPath, PSP_O_RDONLY, 0);
	return (Fd >= 0) ? (void *)(intptr_t)(Fd + 1) : NULL;
}

static void _PspMsuClose(void *pHandle, void *pUser)
{
	(void)pUser;
	if (pHandle) sceIoClose((SceUID)((intptr_t)pHandle - 1));
}

static Uint64 _PspMsuSize(void *pHandle, void *pUser)
{
	(void)pUser;
	if (!pHandle) return 0;
	SceUID Fd = (SceUID)((intptr_t)pHandle - 1);
	SceOff iCur = sceIoLseek(Fd, 0, PSP_SEEK_CUR);
	SceOff iEnd = sceIoLseek(Fd, 0, PSP_SEEK_END);
	sceIoLseek(Fd, iCur, PSP_SEEK_SET);
	return (iEnd >= 0) ? (Uint64)iEnd : 0;
}

static Bool _PspMsuSeek(void *pHandle, Uint64 uOffset, void *pUser)
{
	(void)pUser;
	if (!pHandle) return FALSE;
	SceUID Fd = (SceUID)((intptr_t)pHandle - 1);
	return sceIoLseek(Fd, (SceOff)uOffset, PSP_SEEK_SET) >= 0;
}

static Uint32 _PspMsuRead(void *pHandle, void *pBuf, Uint32 nBytes, void *pUser)
{
	(void)pUser;
	if (!pHandle || !pBuf || nBytes == 0) return 0;
	SceUID Fd = (SceUID)((intptr_t)pHandle - 1);
	int nRead = sceIoRead(Fd, pBuf, nBytes);
	return (nRead > 0) ? (Uint32)nRead : 0;
}

static const SNMsu1FileOpsT _PspMsu1Ops =
{
	_PspMsuOpen, _PspMsuClose, _PspMsuSize, _PspMsuSeek, _PspMsuRead, NULL
};

//
// speed hacks
//

static SNHackFile _HackFile;
static Bool _bHackFileRead;			// _HackFile is for the loaded game
static const char *_pHackFileError;

// reads the patches for the loaded game once they are needed
static void _ReadHackFile()
{
	Uint32 nBytes = 0;
	Uint8 *pText;

	if (_bHackFileRead) return;
	_bHackFileRead  = TRUE;
	_pHackFileError = NULL;
	pText = _LoadFile((_AppDir + "snesadvance.dat").c_str(), &nBytes);
	if (!pText) _pHackFileError = "snesadvance.dat not found";
	else if (!_HackFile.Load((const Char *)pText, nBytes, _Rom.GetData(), _Rom.GetBytes())) _pHackFileError = "No patches for this game";
	free(pText);
}

// gives the loaded game its set of speed hacks
static void _SetHacks(const Uint32 *puHacks)
{
	if (_bGb)
	{
		_Gb.SetHacks(puHacks[_Gb.IsCgb() ? EMUOPTIONPAGE_GBC : EMUOPTIONPAGE_GB]);
		_Snes.SetHacks(SNESHACK_DEFAULT);		// (the Super Game Boy's SNES has none)
	} else
	{
		Uint32 uHacks = puHacks[EMUOPTIONPAGE_SNES];
		SNHackFileLevelE eLevel = (uHacks & SNESHACK_PATCHESALL) ? SNHACKFILE_ALL : (uHacks & SNESHACK_PATCHES) ? SNHACKFILE_SAFE : SNHACKFILE_OFF;

		if (eLevel != SNHACKFILE_OFF) _ReadHackFile();
		if (_bHackFileRead)
		{
			_HackFile.Apply(_Rom.GetData(), eLevel);
			sceKernelDcacheWritebackAll();
		}
		if (!_HackFile.GetMarkers()) uHacks &= ~(SNESHACK_PATCHES | SNESHACK_PATCHESALL);	// (the plain cpu core will do)
		_Snes.SetHacks(uHacks);
	}
}

static void _InitCore()
{
	SNCPUSetExecuteFunc(SNCPUExecute_C);
	SNSPCSetExecuteFunc(SNSPCExecute_C);
	SNPPUColorCalibrate(&_ColorCalib);
	_Snes.SetMsu1FileOps(&_PspMsu1Ops);

	// render straight into the GPU texture (RGBA8 is the PSP's native 32-bit layout)
	_Surface.Set((Uint8 *)PspVideoGetTexture(), PSPVIDEO_TEX_W, PSPVIDEO_TEX_H, PSPVIDEO_TEX_W * 4,
		PixelFormatGetByEnum(PIXELFORMAT_RGBA8));
}

static void _ApplyMediaEngine();

static void _WriteSram(Bool bForce)
{
	Int32 nBytes = _bRomLoaded ? _pSystem->GetSRAMBytes() : 0;
	if (nBytes <= 0 || _bBenchMode) return;
	if (bForce || _SavedSram.size() != (size_t)nBytes || memcmp(&_SavedSram[0], _pSystem->GetSRAMData(), nBytes) != 0)
	{
		if (_SaveFile(_SramPath, _pSystem->GetSRAMData(), nBytes))
			_SavedSram.assign(_pSystem->GetSRAMData(), _pSystem->GetSRAMData() + nBytes);
	}
}

static std::string _SaveDir()
{
	std::string Dir = _AppDir + "SAVES";
	sceIoMkdir(Dir.c_str(), 0777);
	return Dir + "/";
}

// the part of the output that is shown: a Super Game Boy's border only if there is one, but always the
// whole picture of a program on its SNES
static void _UpdateView()
{
	if (_bGb && !(_Settings.bSgbBorder && _Gb.HasSgbBorder()) && !_Gb.IsSnesPicture())
		PspVideoSetSource(GB_FRAME_X, GB_FRAME_Y, GB_SCREEN_WIDTH, GB_SCREEN_HEIGHT);
	else
		PspVideoSetSource(0, 0, 256, SCREEN_LINES);
}

static void _ApplyGbColors()
{
	// (the same colours in every benchmark)
	_Gb.SetShades(GbSystem::GetShadeColors(_bBenchMode ? 0 : _Settings.iGbColors));
	_Gb.SetPalette(_bBenchMode ? 0 : _Settings.iGbcPalette);
	_Gb.SetLcdColors(!_bBenchMode && _Settings.bGbcScreen);
}

static const Char * const _kRomExts[] = {"sfc", "smc", "swc", "fig", "bin", "gb", "gbc", "sgb", NULL};

// eModel: the console for a Game Boy game; iZipIndex >= 0 selects a specific entry in a ZIP archive
static Bool _LoadRom(const std::string &Path, GbModelE eModel, std::string *pError, Int32 iZipIndex = -1)
{
	Uint32 nBytes = 0;
	Uint8 *pData;

	if (_bRomLoaded) _WriteSram(FALSE);

	pData = _LoadFile(Path.c_str(), &nBytes);
	if (!pData)
	{
		*pError = "Cannot read the file (out of memory?)";
		return FALSE;
	}

	const char *pRomName = Path.c_str();
	Char ZipEntryName[256];
	ZipEntryName[0] = '\0';
	Uint32 nZipRoms = 0;
	if (ZipIsFileName(Path.c_str()) || ZipIsArchive(pData, nBytes))
	{
		Uint8 *pExtracted = NULL;
		Uint32 nExtracted = 0;
		const Char *pZipError = "Invalid ZIP archive";
		Bool bOk = (iZipIndex >= 0)
			? ZipExtractRomByIndex(pData, nBytes, (Uint32)iZipIndex, 16 * 1024 * 1024,
				&pExtracted, &nExtracted, ZipEntryName, sizeof(ZipEntryName), &pZipError)
			: ZipExtractRom(pData, nBytes, _kRomExts, 16 * 1024 * 1024,
				&pExtracted, &nExtracted, ZipEntryName, sizeof(ZipEntryName), &pZipError);
		ZipListRomEntries(pData, nBytes, _kRomExts, NULL, 0, NULL, &nZipRoms, NULL);
		if (!bOk)
		{
			free(pData);
			*pError = pZipError;
			return FALSE;
		}
		free(pData);
		pData = pExtracted;
		nBytes = nExtracted;
		pRomName = ZipEntryName;
	}

	CMemFileIO FileIO;
	FileIO.Open(pData, nBytes);
	Bool bGb = GbRom::IsGbFileName(pRomName) || GbRom::IsGbRom(pData, nBytes);
	_HackFile.Clear();			// (it is for the rom that is replaced now)
	_bHackFileRead = FALSE;
	if ((bGb ? _GbRom.LoadRom(&FileIO) : _Rom.LoadRom(&FileIO)) != Emu::Rom::LOADERROR_NONE)
	{
		free(pData);
		*pError = bGb ? "Not a valid Game Boy ROM, or an unknown cartridge" : "Not a valid SNES ROM";
		// the previous rom object was replaced; the old game cannot continue
		_bRomLoaded = FALSE;
		return FALSE;
	}
	FileIO.Close();
	free(_pRomData);
	_pRomData = pData;

	_bGb     = bGb;
	_pSystem = bGb ? (Emu::System *)&_Gb : (Emu::System *)&_Snes;
	_pRom    = bGb ? (Emu::Rom *)&_GbRom : (Emu::Rom *)&_Rom;
	// the other console's rom is not needed any more
	if (bGb) _Rom.Unload(); else _GbRom.Unload();
	_pSystem->SetRom(_pRom);
	if (!bGb) _Snes.OpenMsu1(Path.c_str(), ZipEntryName);
	else _Snes.CloseMsu1();
	// some games refuse to run on anything but a Color
	if (bGb && !_bBenchMode && _GbRom.IsColorOnly()) eModel = GBMODEL_GBC;
	if (!_Gb.SetModel(bGb ? eModel : GBMODEL_GB))
	{
		*pError = "Out of memory";
		_bRomLoaded = FALSE;
		return FALSE;
	}
	_ApplyGbColors();
	if (!_bBenchMode) _SetHacks(_Settings.uHacks);
	_pSystem->Reset();
	PspMeAudioReset();
	_UpdateView();
	if (!_bBenchMode) _ApplyMediaEngine();
	_RomPath = Path;
	_RomEntryName = ZipEntryName;
	// an archive with several games: each has its own saves
	_SaveName = _BaseName(nZipRoms > 1 ? std::string(ZipEntryName) : Path);
	_SramPath = _SaveDir() + _SaveName + (bGb ? ".sav" : ".srm");
	_bRomLoaded = TRUE;

	Int32 nSramBytes = _pSystem->GetSRAMBytes();
	_SavedSram.clear();
	if (nSramBytes > 0)
	{
		Uint32 nFileBytes = 0;
		Uint8 *pSram = _bBenchMode ? NULL : _LoadFile(_SramPath.c_str(), &nFileBytes);
		if (pSram)
		{
			memcpy(_pSystem->GetSRAMData(), pSram, (nFileBytes < (Uint32)nSramBytes) ? nFileBytes : nSramBytes);
			free(pSram);
			if (bGb) _Gb.LoadSRAM();		// the cartridge's clock
		}
		_SavedSram.assign(_pSystem->GetSRAMData(), _pSystem->GetSRAMData() + nSramBytes);
	}
	return TRUE;
}

static std::string _StatePath(int iSlot)
{
	char Ext[8];
	snprintf(Ext, sizeof(Ext), !_bGb ? ".st%d" : _Gb.IsSgb() ? ".ss%d" : _Gb.IsCgb() ? ".cs%d" : ".gs%d", iSlot);
	return _SaveDir() + _SaveName + Ext;
}

static Bool _SaveState(int iSlot)
{
	std::vector<Uint8> State(_pSystem->GetStateSize());
	_pSystem->SaveState(&State[0], (Int32)State.size());
	if (!_bGb) PspMeAudioPatchState((SnesStateT *)&State[0]);
	return _SaveFile(_StatePath(iSlot), &State[0], (Uint32)State.size());
}

static Bool _LoadState(int iSlot)
{
	Uint32 nBytes = 0;
	Uint8 *pState = _LoadFile(_StatePath(iSlot).c_str(), &nBytes);
	Bool bOk = FALSE;
	if (pState && _bGb && _Gb.IsStateSizeValid((Int32)nBytes))
	{
		_Gb.RestoreState(pState, (Int32)nBytes);
		bOk = TRUE;
	} else
	if (pState && !_bGb && _Snes.IsStateSizeValid((Int32)nBytes))
	{
		_Snes.RestoreState(pState, (Int32)nBytes);
		PspMeAudioRestore((SnesStateT *)pState);
		bOk = TRUE;
	}
	free(pState);
	return bOk;
}

static void _ApplyMediaEngine()
{
	int iUse = _pNoMe ? (int)PSPME_OFF : _Settings.iMediaEngine;
	PspMeAudioSetUseMe(iUse == PSPME_SOUND && !_bGb);
	// (the Game Boy core does not use the Media Engine)
	PspMePpuSetUseMe(iUse == PSPME_PICTURE && !_bGb, PspVideoGetTexture());
}

//
// ui drawing helpers (NesterJ-inspired layout)
//

static void _DrawRectBorder(Int32 iX, Int32 iY, Int32 iW, Int32 iH, Uint32 uColor)
{
	PspVideoFillRect(iX, iY, iW, 1, uColor);
	PspVideoFillRect(iX, iY + iH - 1, iW, 1, uColor);
	PspVideoFillRect(iX, iY, 1, iH, uColor);
	PspVideoFillRect(iX + iW - 1, iY, 1, iH, uColor);
}

static void _FormatBattery(char *pOut, size_t uOutSize)
{
	if (!scePowerIsBatteryExist())
	{
		snprintf(pOut, uOutSize, "Battery[AC]");
		return;
	}
	int iPct = scePowerGetBatteryLifePercent();
	int iMins = scePowerGetBatteryLifeTime();
	if (iPct < 0)
	{
		snprintf(pOut, uOutSize, "Battery[--%%]");
		return;
	}
	if (scePowerIsPowerOnline())
	{
		snprintf(pOut, uOutSize, "Battery[AC %d%%]", iPct);
		return;
	}
	if (iMins >= 0 && iMins < 6000)
	{
		snprintf(pOut, uOutSize, "Battery[%d%%(%d:%02d)]", iPct, iMins / 60, iMins % 60);
	} else
	{
		snprintf(pOut, uOutSize, "Battery[%d%%]", iPct);
	}
}

static void _DrawFrameChrome(const char *pStatus, Uint32 uStatusColor, const char *pHelp, const char *pBattery)
{
	Uint32 uBarColor = COLOR_DIM;
	if (_Settings.iMenuTheme == MTHEME_HOTDOG)
	{
		// everything outside of the frame is the yellow desktop, with black text
		const Uint32 uDesktop = PSPRGB(0xFF,0xFF,0x00);
		PspVideoFillRect(0, 0, 480, 18, uDesktop);
		PspVideoFillRect(0, 252, 480, 20, uDesktop);
		PspVideoFillRect(0, 18, 12, 234, uDesktop);
		PspVideoFillRect(468, 18, 12, 234, uDesktop);
		uBarColor = uStatusColor = PSPRGB(0, 0, 0);
	}

	// top bar: status left, square-flanked title right
	if (pStatus && pStatus[0]) PspVideoText(12, 5, uStatusColor, pStatus);
	const char *pApp = "SNGEXticle for PSP";
	Int32 iAppW = PspVideoTextWidth(pApp);
	Int32 iTitleX = 468 - 12 - iAppW;
	PspVideoFillRect(iTitleX - 12, 6, 6, 6, uBarColor);
	PspVideoText(iTitleX, 5, uBarColor, pApp);
	PspVideoFillRect(468 - 6, 6, 6, 6, uBarColor);

	// crisp thin outer border
	_DrawRectBorder(12, 18, 456, 234, COLOR_BORDER);

	// bottom bar: help left, battery status right (optional)
	if (pHelp && pHelp[0]) PspVideoText(12, 258, uBarColor, pHelp);
	if (!_Settings.bShowBattery || !pBattery || !pBattery[0]) return;
	// without its label if the help needs the room
	const char *pShort = strchr(pBattery, '[');
	if (pShort && pHelp && PspVideoTextWidth(pHelp) + PspVideoTextWidth(pBattery) + 8 > 456) pBattery = pShort;
	PspVideoText(468 - PspVideoTextWidth(pBattery), 258, uBarColor, pBattery);
}

static void _BeginUiFrame(Bool bGameBehind)
{
	_UpdateView();
	if (bGameBehind && _bRomLoaded)
		PspVideoDrawFrame((PspScaleE)_Settings.iScale, _Settings.bFilter, TRUE);
	else
		PspVideoClear(COLOR_BG);
	PspVideoSync();
}

static void _BeginMenuFrame(Bool bShowThumb, Int32 *piTx, Int32 *piTy, Int32 *piTw, Int32 *piTh)
{
	_UpdateView();
	if (bShowThumb && _bRomLoaded && _Settings.iMenuPreview != MENU_PREVIEW_OFF)
	{
		PspVideoFitSourceRect(284, 136, 170, 106, (PspScaleE)_Settings.iScale, piTx, piTy, piTw, piTh);
		PspVideoDrawFrameInRect(*piTx, *piTy, *piTw, *piTh, _Settings.bFilter, _Settings.iMenuPreview == MENU_PREVIEW_DIM);
		PspVideoSync();
		// tint the outer screen area to match the active menu theme when a non-black theme is chosen
		if (COLOR_BG != PSPRGB(0, 0, 0))
		{
			PspVideoFillRect(0, 0, 480, *piTy, COLOR_BG);
			PspVideoFillRect(0, *piTy + *piTh, 480, 272 - (*piTy + *piTh), COLOR_BG);
			PspVideoFillRect(0, *piTy, *piTx, *piTh, COLOR_BG);
			PspVideoFillRect(*piTx + *piTw, *piTy, 480 - (*piTx + *piTw), *piTh, COLOR_BG);
		}
	} else
	{
		*piTw = *piTh = 0;
		PspVideoClear(COLOR_BG);
		PspVideoSync();
	}
}

static void _EndUiFrame()
{
	PspVideoFlip(TRUE);
}

static void _DrawPopupBox(const char *pText, Uint32 uColor, const char *pSub)
{
	Int32 iTextW = PspVideoTextWidth(pText);
	Int32 iSubW = pSub ? PspVideoTextWidth(pSub) : 0;
	Int32 iW = (iTextW > iSubW ? iTextW : iSubW) + 40;
	if (iW < 248) iW = 248;
	if (iW > 420) iW = 420;
	Int32 iH = 62;
	Int32 iX = (480 - iW) / 2;
	Int32 iY = (272 - iH) / 2;
	PspVideoFillRect(iX, iY, iW, iH, COLOR_BG);
	_DrawRectBorder(iX, iY, iW, iH, COLOR_TEXT);
	PspVideoText(240 - iTextW / 2, iY + 15, uColor, pText);
	if (pSub) PspVideoText(240 - iSubW / 2, iY + 37, COLOR_TEXT, pSub);
}

static void _MessageBox(const char *pText, Uint32 uColor)
{
	// shown until a button is pressed
	_ReadButtons(NULL, NULL);
	while (!_bExitRequested)
	{
		Uint32 uPressed = _ReadMenuButtons();
		_BeginUiFrame(TRUE);
		_DrawPopupBox(pText, uColor, "Press any button");
		_EndUiFrame();
		if (uPressed) break;
	}
}

//
// rom browser
//

struct DirEntryT
{
	std::string	Name;
	Uint32		uSize;
	Bool		bDir;
};

static void _FormatSize(Uint32 uBytes, Bool bShort, char *pOut, size_t uOutSize)
{
	if (uBytes >= 1024u * 1024u)
	{
		Uint32 uTenths = (Uint32)(((Uint64)uBytes * 10u + 524288u) / (1024u * 1024u));
		snprintf(pOut, uOutSize, bShort ? "%u.%uM" : "%u.%u MB", (unsigned)(uTenths / 10u), (unsigned)(uTenths % 10u));
	} else
	{
		Uint32 uKb = (uBytes + 1023u) / 1024u;
		snprintf(pOut, uOutSize, bShort ? "%uK" : "%u KB", (unsigned)uKb);
	}
}

static void _DrawScrollbar(Int32 iX, Int32 iY, Int32 iW, Int32 iH, Int32 iTop, Int32 nVisible, Int32 nTotal)
{
	if (nTotal <= nVisible || nTotal <= 0) return;
	PspVideoFillRect(iX, iY, iW, iH, COLOR_PANEL);
	_DrawRectBorder(iX, iY, iW, iH, COLOR_DIVIDER);
	Int32 iThumbH = (iH * nVisible) / nTotal;
	if (iThumbH < 10) iThumbH = 10;
	if (iThumbH > iH) iThumbH = iH;
	Int32 iThumbY = iY + ((iH - iThumbH) * iTop) / (nTotal - nVisible);
	PspVideoFillRect(iX + 1, iThumbY, iW - 2, iThumbH, COLOR_BORDER);
}

static std::string _FileExtBadge(const std::string &Name)
{
	size_t uDot = Name.find_last_of('.');
	if (uDot == std::string::npos || uDot + 1 >= Name.size()) return "";
	std::string Ext = Name.substr(uDot + 1, 5);
	for (size_t i = 0; i < Ext.size(); i++) Ext[i] = (char)toupper((unsigned char)Ext[i]);
	return Ext;
}

static Bool _EntryLess(const DirEntryT &A, const DirEntryT &B)
{
	if (A.bDir != B.bDir) return A.bDir;
	return strcasecmp(A.Name.c_str(), B.Name.c_str()) < 0;
}

static Bool _IsRomFile(const char *pName, int iSystem)
{
	const char *pDot = strrchr(pName, '.');
	if (!pDot) return FALSE;
	if (!strcasecmp(pDot, ".zip")) return TRUE;
	if (iSystem != SYSTEM_SNES) return GbRom::IsGbFileName(pName);
	return !strcasecmp(pDot, ".sfc") || !strcasecmp(pDot, ".smc") || !strcasecmp(pDot, ".swc") ||
	       !strcasecmp(pDot, ".fig") || !strcasecmp(pDot, ".bin");
}

// the root of a device (e.g. "ms0:/") has no parent folder
static Bool _IsDeviceRoot(const std::string &Dir)
{
	return Dir.size() < 2 || Dir[Dir.size() - 2] == ':';
}

static void _ReadDir(const std::string &Dir, int iSystem, std::vector<DirEntryT> *pEntries)
{
	SceUID Fd;
	SceIoDirent Entry;

	pEntries->clear();
	if (!_IsDeviceRoot(Dir))
	{
		DirEntryT Up = {"..", 0, TRUE};
		pEntries->push_back(Up);
	}

	Fd = sceIoDopen(Dir.c_str());
	if (Fd < 0) return;
	memset(&Entry, 0, sizeof(Entry));
	while (sceIoDread(Fd, &Entry) > 0)
	{
		DirEntryT E;
		if (Entry.d_name[0] == '.') continue;
		E.Name = Entry.d_name;
		E.uSize = (Entry.d_stat.st_size > 0 && Entry.d_stat.st_size < (SceOff)0xFFFFFFFFu) ? (Uint32)Entry.d_stat.st_size : 0;
		E.bDir = FIO_S_ISDIR(Entry.d_stat.st_mode);
		if (E.bDir || _IsRomFile(Entry.d_name, iSystem)) pEntries->push_back(E);
		memset(&Entry, 0, sizeof(Entry));
	}
	sceIoDclose(Fd);

	std::sort(pEntries->begin() + ((pEntries->size() && (*pEntries)[0].Name == "..") ? 1 : 0), pEntries->end(), _EntryLess);
}

static std::string _ParentDir(const std::string &Dir)
{
	// "ms0:/a/b/" -> "ms0:/a/"
	size_t uSlash = Dir.find_last_of('/', Dir.size() - 2);
	if (uSlash == std::string::npos) return Dir;
	return Dir.substr(0, uSlash + 1);
}

static const char *_SystemNames[SYSTEM_NUM] = {"SNES", "Game Boy", "Game Boy Color"};

// the system's folder next to EBOOT.PBP; made if needed
static std::string _SystemDir(int iSystem)
{
	static const char *_Dirs[SYSTEM_NUM] = {"SNES", "GB", "GBC"};
	std::string Dir = _AppDir + "ROMS";
	sceIoMkdir(Dir.c_str(), 0777);
	Dir += std::string("/") + _Dirs[iSystem];
	sceIoMkdir(Dir.c_str(), 0777);
	return Dir + "/";
}

// a page of the browser: the folder used last, or the system's own if there is nothing in it
static std::string _OpenPage(int iSystem, std::vector<DirEntryT> *pEntries)
{
	std::string Dir = _Settings.Dir[iSystem];
	if (!Dir.empty())
	{
		if (Dir[Dir.size() - 1] != '/') Dir += '/';
		_ReadDir(Dir, iSystem, pEntries);
		if (!pEntries->empty() && !(pEntries->size() == 1 && (*pEntries)[0].Name == "..")) return Dir;
	}
	Dir = _SystemDir(iSystem);
	_ReadDir(Dir, iSystem, pEntries);
	return Dir;
}

// where the cursor starts: after the entry for the parent folder
static int _FirstEntry(const std::vector<DirEntryT> &Entries)
{
	return (Entries.size() > 1 && Entries[0].Name == "..") ? 1 : 0;
}

// Opens a picker when a ZIP archive holds more than one supported ROM.
// Returns TRUE with *piZipIndex set if a ROM should be loaded, or FALSE if cancelled/failed.
static Bool _ChooseZipEntry(const std::string &ZipPath, int iSystem, GbModelE *peModel, Int32 *piZipIndex, std::string *pError)
{
	Uint32 nBytes = 0;
	Uint8 *pData = _LoadFile(ZipPath.c_str(), &nBytes);
	if (!pData)
	{
		*pError = "Cannot read the ZIP file (out of memory?)";
		return FALSE;
	}

	static ZipRomEntryT Entries[256];
	Uint32 nShown = 0, nTotal = 0;
	const Char *pZipError = "Invalid ZIP archive";
	Bool bOk = ZipListRomEntries(pData, nBytes, _kRomExts, Entries, 256, &nShown, &nTotal, &pZipError);
	free(pData);
	if (!bOk)
	{
		*pError = pZipError;
		return FALSE;
	}
	if (nShown == 0)
	{
		*pError = "No supported ROM found in ZIP archive";
		return FALSE;
	}
	if (nShown == 1)
	{
		*piZipIndex = (Int32)Entries[0].uIndex;
		return TRUE;
	}

	int iSel = 0, iTop = 0;
	const int nVisible = 16;
	char Battery[32];
	Uint32 uBatTick = 0;
	_FormatBattery(Battery, sizeof(Battery));

	std::string ArchiveLabel = _BaseName(ZipPath) + ".zip";
	if (ArchiveLabel.size() > 36) ArchiveLabel = ArchiveLabel.substr(0, 33) + "...";

	_ReadButtons(NULL, NULL);
	while (!_bExitRequested)
	{
		Uint32 uPressed = _ReadMenuButtons();
		Uint32 uOpen = _BtnOk() | PSP_CTRL_START | ((iSystem == SYSTEM_GB) ? PSP_CTRL_SQUARE : 0);
		if ((++uBatTick % 60) == 0) _FormatBattery(Battery, sizeof(Battery));

		if (uPressed & PSP_CTRL_UP)    { iSel--; _PlayMenuSfx(); }
		if (uPressed & PSP_CTRL_DOWN)  { iSel++; _PlayMenuSfx(); }
		if (uPressed & PSP_CTRL_LEFT)  { iSel -= nVisible; _PlayMenuSfx(); }
		if (uPressed & PSP_CTRL_RIGHT) { iSel += nVisible; _PlayMenuSfx(); }
		if (iSel >= (int)nShown) iSel = (int)nShown - 1;
		if (iSel < 0) iSel = 0;

		if (uPressed & uOpen)
		{
			_PlayMenuSfx();
			Bool bGbEntry = GbRom::IsGbFileName(Entries[iSel].Name);
			*piZipIndex = (Int32)Entries[iSel].uIndex;
			if (uPressed & PSP_CTRL_SQUARE) *peModel = GBMODEL_SGB;
			else if (iSystem == SYSTEM_GBC || (bGbEntry && *peModel == GBMODEL_GBC)) *peModel = GBMODEL_GBC;
			return TRUE;
		}
		if (uPressed & (_BtnBack() | PSP_CTRL_TRIANGLE))
		{
			_PlayMenuSfx();
			pError->clear();
			return FALSE;
		}

		if (iSel < iTop) iTop = iSel;
		if (iSel >= iTop + nVisible) iTop = iSel - nVisible + 1;

		_BeginUiFrame(FALSE);
		char Help[64];
		if (iSystem == SYSTEM_GB) snprintf(Help, sizeof(Help), "%s:GB  SQ:SGB  %s/TRI:BACK", _OkKey(), _BackKey());
		else snprintf(Help, sizeof(Help), "%s:OPEN  %s/TRI:BACK", _OkKey(), _BackKey());
		_DrawFrameChrome("ZIP Archive", COLOR_TITLE, Help, Battery);

		// header strip with archive name & ROM count
		PspVideoFillRect(13, 19, 454, 21, COLOR_PANEL);
		PspVideoFillRect(13, 40, 454, 1, COLOR_DIVIDER);
		PspVideoText(20, 26, COLOR_HILITE, ArchiveLabel.c_str());
		char CountInfo[32];
		if (nTotal > nShown) snprintf(CountInfo, sizeof(CountInfo), "%u / %u ROMs", (unsigned)nShown, (unsigned)nTotal);
		else snprintf(CountInfo, sizeof(CountInfo), "%u ROMs", (unsigned)nShown);
		PspVideoText(459 - PspVideoTextWidth(CountInfo), 26, COLOR_DIM, CountInfo);

		Bool bScroll = ((int)nShown > nVisible);
		Int32 iRowW = bScroll ? 436 : 446;
		Int32 iRightX = bScroll ? 448 : 458;

		for (int i = 0; i < nVisible && iTop + i < (int)nShown; i++)
		{
			const ZipRomEntryT &E = Entries[iTop + i];
			Int32 iY = 45 + i * 11;
			Bool bSel = (iTop + i == iSel);
			if (bSel)
			{
				PspVideoFillRect(16, iY - 1, iRowW, 10, COLOR_SLOT_BG);
				PspVideoFillRect(16, iY - 1, 2, 10, COLOR_HILITE);
				PspVideoText(21, iY, COLOR_HILITE, ">");
			}

			char SizeStr[16];
			_FormatSize(E.uUncompBytes, FALSE, SizeStr, sizeof(SizeStr));
			std::string Label = E.Name;
			size_t uSlash = Label.find_last_of("/\\");
			if (uSlash != std::string::npos) Label = Label.substr(uSlash + 1);
			if (Label.size() > 42) Label = Label.substr(0, 39) + "...";

			PspVideoText(32, iY, bSel ? COLOR_HILITE : COLOR_TEXT, Label.c_str());
			PspVideoText(iRightX - PspVideoTextWidth(SizeStr), iY, bSel ? COLOR_TEXT : COLOR_DIM, SizeStr);
		}
		_DrawScrollbar(456, 45, 5, 176, iTop, nVisible, (int)nShown);

		// bottom status strip inside frame
		PspVideoFillRect(13, 224, 454, 1, COLOR_DIVIDER);
		PspVideoFillRect(13, 225, 454, 26, COLOR_PANEL);
		{
			char FootLeft[64];
			const ZipRomEntryT &Cur = Entries[iSel];
			std::string Full = Cur.Name;
			size_t uSlash = Full.find_last_of("/\\");
			if (uSlash != std::string::npos)
			{
				std::string Sub = Full.substr(0, uSlash);
				if (Sub.size() > 26) Sub = "..." + Sub.substr(Sub.size() - 23);
				snprintf(FootLeft, sizeof(FootLeft), "Entry %d / %u  |  %s", iSel + 1, (unsigned)nShown, Sub.c_str());
			} else
			{
				snprintf(FootLeft, sizeof(FootLeft), "Entry %d / %u", iSel + 1, (unsigned)nShown);
			}
			PspVideoText(20, 234, COLOR_DIM, FootLeft);

			std::string Ext = _FileExtBadge(Cur.Name);
			if (!Ext.empty()) PspVideoText(459 - PspVideoTextWidth(Ext.c_str()), 234, COLOR_TITLE, Ext.c_str());
		}

		_EndUiFrame();
	}
	pError->clear();
	return FALSE;
}

enum MenuResultE
{
	MENURET_RESUME,
	MENURET_BROWSER,
	MENURET_EXIT
};

static MenuResultE _RunMenu(Bool bFromBrowser);

// Returns the chosen rom path, or an empty string if cancelled (only possible when a game is loaded).
// *peModel: the console for a Game Boy game; *piZipIndex: >= 0 if picked from a ZIP archive
static std::string _BrowseForRom(GbModelE *peModel, Int32 *piZipIndex)
{
	std::vector<DirEntryT> Entries;
	std::string Dir;
	int iSel = 0, iTop = 0, i;
	const int nVisible = 16;
	char Battery[32];
	Uint32 uBatTick = 0;

	_FormatBattery(Battery, sizeof(Battery));
	*peModel = GBMODEL_GB;
	*piZipIndex = -1;
	for (i = 0; i < SYSTEM_NUM; i++) _SystemDir(i);
	Dir = _OpenPage(_Settings.iSystem, &Entries);
	iSel = _FirstEntry(Entries);

	_ReadButtons(NULL, NULL);
	while (!_bExitRequested)
	{
		Uint32 uPressed = _ReadMenuButtons();
		int nEntries = (int)Entries.size();
		int iSystem = _Settings.iSystem;
		Uint32 uOpen = _BtnOk() | PSP_CTRL_START | ((iSystem == SYSTEM_GB) ? PSP_CTRL_SQUARE : 0);

		if ((++uBatTick % 60) == 0) _FormatBattery(Battery, sizeof(Battery));

		if (uPressed & PSP_CTRL_SELECT)
		{
			_PlayMenuSfx();
			MenuResultE eRes = _RunMenu(TRUE);
			_FormatBattery(Battery, sizeof(Battery));
			if (eRes == MENURET_EXIT)
			{
				_bExitRequested = TRUE;
				return "";
			}
			if (eRes == MENURET_RESUME && _bRomLoaded) return "";
			_ReadButtons(NULL, NULL);
			continue;
		}
		if (uPressed & (PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER))
		{
			_PlayMenuSfx();
			_Settings.iSystem = (iSystem + ((uPressed & PSP_CTRL_RTRIGGER) ? 1 : SYSTEM_NUM - 1)) % SYSTEM_NUM;
			Dir = _OpenPage(_Settings.iSystem, &Entries);
			iSel = _FirstEntry(Entries);
			iTop = 0;
			continue;
		}
		if (uPressed & PSP_CTRL_UP)       { iSel--; _PlayMenuSfx(); }
		if (uPressed & PSP_CTRL_DOWN)     { iSel++; _PlayMenuSfx(); }
		if (uPressed & PSP_CTRL_LEFT)     { iSel -= nVisible; _PlayMenuSfx(); }
		if (uPressed & PSP_CTRL_RIGHT)    { iSel += nVisible; _PlayMenuSfx(); }
		if (iSel >= nEntries) iSel = nEntries - 1;
		if (iSel < 0) iSel = 0;

		if ((uPressed & uOpen) && nEntries > 0)
		{
			const DirEntryT &E = Entries[iSel];
			_PlayMenuSfx();
			if (!E.bDir)
			{
				std::string Chosen = Dir + E.Name;
				*peModel = (iSystem == SYSTEM_GBC) ? GBMODEL_GBC : (uPressed & PSP_CTRL_SQUARE) ? GBMODEL_SGB : GBMODEL_GB;
				if (ZipIsFileName(E.Name.c_str()))
				{
					std::string ZipError;
					if (!_ChooseZipEntry(Chosen, iSystem, peModel, piZipIndex, &ZipError))
					{
						if (!ZipError.empty()) _MessageBox(ZipError.c_str(), COLOR_BAD);
						_ReadButtons(NULL, NULL);
						continue;
					}
				}
				return Chosen;
			}
			if (E.Name == "..") Dir = _ParentDir(Dir);
			else Dir += E.Name + "/";
		} else
		if ((uPressed & PSP_CTRL_TRIANGLE) && !_IsDeviceRoot(Dir))
		{
			_PlayMenuSfx();
			Dir = _ParentDir(Dir);
		} else
		{
			if ((uPressed & _BtnBack()) && _bRomLoaded) return "";
			uOpen = 0;
		}
		if (uOpen)
		{
			// another folder
			snprintf(_Settings.Dir[iSystem], sizeof(_Settings.Dir[iSystem]), "%s", Dir.c_str());
			_ReadDir(Dir, iSystem, &Entries);
			iSel = _FirstEntry(Entries);
			iTop = 0;
			continue;
		}

		if (iSel < iTop) iTop = iSel;
		if (iSel >= iTop + nVisible) iTop = iSel - nVisible + 1;

		_BeginUiFrame(FALSE);
		char Help[64];
		if (iSystem == SYSTEM_GB)
			snprintf(Help, sizeof(Help), "%s:GB  SQ:SGB  TRI:UP  SEL:MENU%s%s", _OkKey(), _bRomLoaded ? "  " : "", _bRomLoaded ? (std::string(_BackKey()) + ":GAME").c_str() : "");
		else
			snprintf(Help, sizeof(Help), "%s:OPEN  TRI:UP  SEL:MENU%s%s", _OkKey(), _bRomLoaded ? "  " : "", _bRomLoaded ? (std::string(_BackKey()) + ":GAME").c_str() : "");

		std::string PathLabel = Dir;
		if (PathLabel.size() > 34) PathLabel = "..." + PathLabel.substr(PathLabel.size() - 31);
		_DrawFrameChrome(PathLabel.c_str(), COLOR_DIM, Help, Battery);

		// integrated system tab strip inside frame
		PspVideoFillRect(13, 19, 454, 19, COLOR_PANEL);
		PspVideoFillRect(13, 37, 454, 1, COLOR_DIVIDER);
		PspVideoText(18, 25, COLOR_DIM, "L");
		PspVideoText(453, 25, COLOR_DIM, "R");
		for (i = 0; i < SYSTEM_NUM; i++)
		{
			Int32 iX = 34 + i * 139;
			Int32 iW = 134;
			Bool bAct = (i == iSystem);
			if (bAct)
			{
				PspVideoFillRect(iX, 21, iW, 17, COLOR_BG);
				PspVideoFillRect(iX, 21, iW, 1, COLOR_BORDER);
				PspVideoFillRect(iX, 21, 1, 17, COLOR_BORDER);
				PspVideoFillRect(iX + iW - 1, 21, 1, 17, COLOR_BORDER);
				// keep bottom open to flow seamlessly into the list pane
				PspVideoFillRect(iX + 1, 37, iW - 2, 1, COLOR_BG);
				PspVideoText(iX + (iW - PspVideoTextWidth(_SystemNames[i])) / 2, 26, COLOR_HILITE, _SystemNames[i]);
			} else
			{
				PspVideoFillRect(iX, 22, iW, 15, COLOR_PANEL);
				PspVideoFillRect(iX, 22, iW, 1, COLOR_DIVIDER);
				PspVideoFillRect(iX, 22, 1, 15, COLOR_DIVIDER);
				PspVideoFillRect(iX + iW - 1, 22, 1, 15, COLOR_DIVIDER);
				PspVideoText(iX + (iW - PspVideoTextWidth(_SystemNames[i])) / 2, 26, COLOR_DIM, _SystemNames[i]);
			}
		}

		Bool bEmpty = (nEntries == 0 || (nEntries == 1 && Entries[0].Name == ".."));
		Bool bScroll = (nEntries > nVisible);
		Int32 iRowW = bScroll ? 436 : 446;
		Int32 iRightX = bScroll ? 448 : 458;

		for (i = 0; i < nVisible && iTop + i < nEntries; i++)
		{
			const DirEntryT &E = Entries[iTop + i];
			Int32 iY = 43 + i * 11;
			Bool bSel = (iTop + i == iSel);
			Bool bZip = !E.bDir && ZipIsFileName(E.Name.c_str());

			if (bSel)
			{
				PspVideoFillRect(16, iY - 1, iRowW, 10, COLOR_SLOT_BG);
				PspVideoFillRect(16, iY - 1, 2, 10, COLOR_HILITE);
				PspVideoText(21, iY, COLOR_HILITE, ">");
			}

			std::string Label = E.bDir ? (E.Name == ".." ? ".." : E.Name + "/") : E.Name;
			if (Label.size() > 41) Label = Label.substr(0, 38) + "...";
			Uint32 uNameCol = bSel ? COLOR_HILITE : (E.bDir ? COLOR_TITLE : (bZip ? COLOR_TEXT : COLOR_TEXT));
			PspVideoText(32, iY, uNameCol, Label.c_str());

			char Badge[20];
			Uint32 uBadgeCol = COLOR_DIM;
			if (E.bDir)
			{
				snprintf(Badge, sizeof(Badge), "%s", E.Name == ".." ? "<UP>" : "<DIR>");
				uBadgeCol = bSel ? COLOR_TEXT : COLOR_TITLE;
			} else if (bZip)
			{
				char Sz[12];
				_FormatSize(E.uSize, TRUE, Sz, sizeof(Sz));
				snprintf(Badge, sizeof(Badge), "ZIP %s", Sz);
				uBadgeCol = bSel ? COLOR_HILITE : COLOR_GOOD;
			} else
			{
				_FormatSize(E.uSize, FALSE, Badge, sizeof(Badge));
				uBadgeCol = bSel ? COLOR_TEXT : COLOR_DIM;
			}
			PspVideoText(iRightX - PspVideoTextWidth(Badge), iY, uBadgeCol, Badge);
		}
		_DrawScrollbar(456, 43, 5, 176, iTop, nVisible, nEntries);

		if (bEmpty)
		{
			PspVideoFillRect(96, 98, 288, 66, COLOR_PANEL);
			_DrawRectBorder(96, 98, 288, 66, COLOR_DIVIDER);
			char Line1[48], Line2[48];
			snprintf(Line1, sizeof(Line1), "No %s ROMs found", _SystemNames[iSystem]);
			snprintf(Line2, sizeof(Line2), (iSystem == SYSTEM_SNES) ? "Copy .sfc/.smc/.zip here" : "Copy .gb/.gbc/.zip here");
			PspVideoText(240 - PspVideoTextWidth(Line1) / 2, 114, COLOR_TITLE, Line1);
			PspVideoText(240 - PspVideoTextWidth(Line2) / 2, 134, COLOR_DIM, Line2);
		}

		// bottom status strip inside frame
		PspVideoFillRect(13, 224, 454, 1, COLOR_DIVIDER);
		PspVideoFillRect(13, 225, 454, 26, COLOR_PANEL);
		{
			char FootLeft[64];
			if (nEntries == 0) snprintf(FootLeft, sizeof(FootLeft), "0 items");
			else if (_bRomLoaded)
			{
				const char *pT = _pRom->GetRomTitle();
				snprintf(FootLeft, sizeof(FootLeft), "%d/%d | %.16s", iSel + 1, nEntries, (pT && pT[0]) ? pT : "Paused");
			} else
			{
				snprintf(FootLeft, sizeof(FootLeft), "%d / %d items", iSel + 1, nEntries);
			}
			PspVideoText(20, 234, COLOR_DIM, FootLeft);

			const char *pTag = (iSystem == SYSTEM_GB) ? "ZIP OK | SQ=SGB" : "ZIP OK";
			PspVideoText(459 - PspVideoTextWidth(pTag), 234, COLOR_DIM, pTag);
		}
		_EndUiFrame();
	}
	return "";
}

//
// in-game / pause menu (NesterJ-style layout with corner game preview & state list)
//

enum MenuItemE
{
	MENU_SLOT,
	MENU_SAVESTATE,
	MENU_LOADSTATE,
	MENU_DELETESTATE,
	MENU_SCALE,
	MENU_FILTER,
	MENU_SOUND,
	MENU_SHOWFPS,
	MENU_VSYNC,
	MENU_ANALOG,
	MENU_EMULATOR,
	MENU_OPTIONS,
	MENU_ABOUT,
	MENU_LOADROM,
	MENU_RESET,
	MENU_RESUME,
	MENU_EXIT,

	MENU_NUM
};

enum ConfirmActionE
{
	CONFIRM_NONE,
	CONFIRM_LOAD,
	CONFIRM_DELETE,
	CONFIRM_RESET,
	CONFIRM_EXIT
};

static const char *_ScaleNames[PSPSCALE_NUM] = {"1x", "Fit", "4:3", "Full"};
static const char *_MeNames[PSPME_NUM] = {"Off", "Sound", "Picture"};

static void _RefreshSlotList(Bool bExists[10], char Labels[10][28])
{
	for (int s = 0; s < 10; s++)
	{
		bExists[s] = FALSE;
		if (!_bRomLoaded)
		{
			snprintf(Labels[s], 28, "%d - Not exist", s);
			continue;
		}
		SceIoStat Stat;
		if (sceIoGetstat(_StatePath(s).c_str(), &Stat) >= 0)
		{
			bExists[s] = TRUE;
			snprintf(Labels[s], 28, "%d - %04u/%02u/%02u %02u:%02u",
				s,
				(unsigned)Stat.sce_st_mtime.year % 10000u,
				(unsigned)Stat.sce_st_mtime.month % 100u,
				(unsigned)Stat.sce_st_mtime.day % 100u,
				(unsigned)Stat.sce_st_mtime.hour % 100u,
				(unsigned)Stat.sce_st_mtime.minute % 100u);
		} else
		{
			snprintf(Labels[s], 28, "%d - Not exist", s);
		}
	}
}

static Int32 _MenuRowY(int iItem)
{
	if (iItem <= MENU_DELETESTATE) return 28 + iItem * 11;
	if (iItem <= MENU_ANALOG)      return 80 + (iItem - MENU_SCALE) * 11;
	if (iItem <= MENU_ABOUT)       return 154 + (iItem - MENU_EMULATOR) * 11;
	return 195 + (iItem - MENU_LOADROM) * 11;
}

static void _DrawSwatches4(Int32 iX, Int32 iY, Uint32 uC0, Uint32 uC1, Uint32 uC2, Uint32 uC3)
{
	Uint32 Cols[4] = {uC0, uC1, uC2, uC3};
	_DrawRectBorder(iX - 1, iY, 37, 8, COLOR_BORDER);
	for (int i = 0; i < 4; i++)
	{
		PspVideoFillRect(iX + i * 9, iY + 1, 8, 6, Cols[i]);
		if (i < 3) PspVideoFillRect(iX + i * 9 + 8, iY + 1, 1, 6, COLOR_BG);
	}
}

static void _DrawGbSwatches(Int32 iX, Int32 iY, Int32 iPalette)
{
	const Uint32 *pRgb = GbSystem::GetShadeColors(iPalette);
	_DrawSwatches4(iX, iY,
		PSPRGB((pRgb[0] >> 16) & 0xFF, (pRgb[0] >> 8) & 0xFF, pRgb[0] & 0xFF),
		PSPRGB((pRgb[1] >> 16) & 0xFF, (pRgb[1] >> 8) & 0xFF, pRgb[1] & 0xFF),
		PSPRGB((pRgb[2] >> 16) & 0xFF, (pRgb[2] >> 8) & 0xFF, pRgb[2] & 0xFF),
		PSPRGB((pRgb[3] >> 16) & 0xFF, (pRgb[3] >> 8) & 0xFF, pRgb[3] & 0xFF));
}

static void _DrawCornerBox(Int32 iTx, Int32 iTy, Int32 iTw, Int32 iTh)
{
	if (iTw > 0 && iTh > 0)
	{
		_DrawRectBorder(iTx - 1, iTy - 1, iTw + 2, iTh + 2, COLOR_BORDER);
	} else
	{
		_DrawRectBorder(288, 146, 160, 88, COLOR_DIVIDER);
		PspVideoText(368 - PspVideoTextWidth("SNGEXticle") / 2, 174, COLOR_DIM, "SNGEXticle");
		PspVideoText(368 - PspVideoTextWidth("SNES / GB / GBC") / 2, 194, COLOR_DIVIDER, "SNES / GB / GBC");
	}
}

enum MenuOptItemE
{
	MOPT_THEME,
	MOPT_MENUSOUND,
	MOPT_SWAPXO,
	MOPT_COMBO,
	MOPT_PREVIEW,
	MOPT_CONFIRM,
	MOPT_BATTERY,
	MOPT_BACK,

	MOPT_NUM
};

static void _RunMenuOptions()
{
	static int _iSel;
	char Battery[32];
	char Status[48];
	char Help[64];
	char Line[64];
	Uint32 uBatTick = 0;

	_FormatBattery(Battery, sizeof(Battery));
	snprintf(Status, sizeof(Status), "Menu Settings");
	_ReadButtons(NULL, NULL);

	while (!_bExitRequested)
	{
		Uint32 uPressed = _ReadMenuButtons();
		int iDelta = 0;
		if ((++uBatTick % 60) == 0) _FormatBattery(Battery, sizeof(Battery));

		if (uPressed & PSP_CTRL_UP)    { _iSel = (_iSel + MOPT_NUM - 1) % MOPT_NUM; _PlayMenuSfx(); }
		if (uPressed & PSP_CTRL_DOWN)  { _iSel = (_iSel + 1) % MOPT_NUM; _PlayMenuSfx(); }
		if (uPressed & PSP_CTRL_LEFT)  iDelta = -1;
		if (uPressed & PSP_CTRL_RIGHT) iDelta = 1;
		if (uPressed & _BtnOk())       iDelta = 2;
		if (uPressed & (_BtnBack() | PSP_CTRL_SELECT)) break;

		if (iDelta)
		{
			int iStep = (iDelta < 0) ? -1 : 1;
			switch (_iSel)
			{
			case MOPT_THEME:
				_Settings.iMenuTheme = (_Settings.iMenuTheme + MENU_THEME_NUM + iStep) % MENU_THEME_NUM;
				_UpdateTheme();
				_PlayMenuSfx();
				snprintf(Status, sizeof(Status), "Theme: %s", _MenuThemeName(_Settings.iMenuTheme));
				break;
			case MOPT_MENUSOUND:
				_Settings.bMenuSound = !_Settings.bMenuSound;
				if (_Settings.bMenuSound) PspSoundPlayMenuSfx();
				snprintf(Status, sizeof(Status), "Menu Sound: %s", _Settings.bMenuSound ? "On" : "Off");
				break;
			case MOPT_SWAPXO:
				_Settings.bSwapXO = !_Settings.bSwapXO;
				_PlayMenuSfx();
				snprintf(Status, sizeof(Status), "Confirm: %s  Back: %s", _OkKey(), _BackKey());
				break;
			case MOPT_COMBO:
				_Settings.iMenuCombo = (_Settings.iMenuCombo + MENU_COMBO_NUM + iStep) % MENU_COMBO_NUM;
				_PlayMenuSfx();
				snprintf(Status, sizeof(Status), "Menu Combo: %s", _MenuComboNames[_Settings.iMenuCombo]);
				break;
			case MOPT_PREVIEW:
				_Settings.iMenuPreview = (_Settings.iMenuPreview + MENU_PREVIEW_NUM + iStep) % MENU_PREVIEW_NUM;
				_PlayMenuSfx();
				snprintf(Status, sizeof(Status), "Corner View: %s", _MenuPreviewNames[_Settings.iMenuPreview]);
				break;
			case MOPT_CONFIRM:
				_Settings.bConfirmPopups = !_Settings.bConfirmPopups;
				_PlayMenuSfx();
				snprintf(Status, sizeof(Status), "Confirm Popups: %s", _Settings.bConfirmPopups ? "On" : "Off");
				break;
			case MOPT_BATTERY:
				_Settings.bShowBattery = !_Settings.bShowBattery;
				_PlayMenuSfx();
				snprintf(Status, sizeof(Status), "Show Battery: %s", _Settings.bShowBattery ? "On" : "Off");
				break;
			case MOPT_BACK:
				if (iDelta == 2) return;
				break;
			}
		}

		Int32 iTx = 0, iTy = 0, iTw = 0, iTh = 0;
		_BeginMenuFrame(TRUE, &iTx, &iTy, &iTw, &iTh);
		snprintf(Help, sizeof(Help), "%s:OK  LEFT/RIGHT:CHG  %s:BACK", _OkKey(), _BackKey());
		_DrawFrameChrome(Status, COLOR_TITLE, Help, Battery);
		PspVideoFillRect(272, 22, 1, 226, COLOR_DIVIDER);

		PspVideoText(28, 28, COLOR_TITLE, "Menu Settings");
		PspVideoFillRect(24, 39, 240, 1, COLOR_DIVIDER);

		for (int i = 0; i < MOPT_NUM; i++)
		{
			Int32 iY = 48 + i * 16 + (i == MOPT_BACK ? 8 : 0);
			Bool bSel = (i == _iSel);
			Uint32 uColor = bSel ? COLOR_HILITE : COLOR_TEXT;
			if (bSel) PspVideoText(18, iY, COLOR_TEXT, ">");
			switch (i)
			{
			case MOPT_THEME:
				PspVideoText(28, iY, uColor, "THEME:");
				PspVideoText(84, iY, uColor, _MenuThemeName(_Settings.iMenuTheme));
				_DrawSwatches4(222, iY, _Theme.uHilite, _Theme.uBorder, _Theme.uSlotBg, _Theme.uBg);
				break;
			case MOPT_MENUSOUND:
				snprintf(Line, sizeof(Line), "MENU SOUND  : %s", _Settings.bMenuSound ? "On" : "Off");
				PspVideoText(28, iY, uColor, Line);
				break;
			case MOPT_SWAPXO:
				snprintf(Line, sizeof(Line), "CONFIRM BTN : %s", _Settings.bSwapXO ? "Circle (O)" : "Cross (X)");
				PspVideoText(28, iY, uColor, Line);
				break;
			case MOPT_COMBO:
				snprintf(Line, sizeof(Line), "MENU COMBO  : %s", _MenuComboNames[_Settings.iMenuCombo]);
				PspVideoText(28, iY, uColor, Line);
				break;
			case MOPT_PREVIEW:
				snprintf(Line, sizeof(Line), "CORNER VIEW : %s", _MenuPreviewNames[_Settings.iMenuPreview]);
				PspVideoText(28, iY, uColor, Line);
				break;
			case MOPT_CONFIRM:
				snprintf(Line, sizeof(Line), "CONFIRM POP : %s", _Settings.bConfirmPopups ? "On" : "Off");
				PspVideoText(28, iY, uColor, Line);
				break;
			case MOPT_BATTERY:
				snprintf(Line, sizeof(Line), "SHOW BATT   : %s", _Settings.bShowBattery ? "On" : "Off");
				PspVideoText(28, iY, uColor, Line);
				break;
			case MOPT_BACK:
				PspVideoText(28, iY, uColor, "BACK");
				break;
			}
		}

		// short description for the highlighted option in the top-right panel
		PspVideoText(284, 28, COLOR_DIM, "Option Info");
		PspVideoFillRect(278, 39, 182, 1, COLOR_DIVIDER);
		const char *pDesc1 = "", *pDesc2 = "", *pDesc3 = "";
		switch (_iSel)
		{
		case MOPT_THEME:     pDesc1 = "Recolor the menu:"; pDesc2 = "17 colour schemes,"; pDesc3 = "Hot Dog Stand too."; break;
		case MOPT_MENUSOUND: pDesc1 = "Play click sound"; pDesc2 = "when moving through"; pDesc3 = "menus & browsers."; break;
		case MOPT_SWAPXO:    pDesc1 = "Swap Cross (X) and"; pDesc2 = "Circle (O) in all"; pDesc3 = "menus & browsers."; break;
		case MOPT_COMBO:     pDesc1 = "Button combo to"; pDesc2 = "open this menu"; pDesc3 = "while in a game."; break;
		case MOPT_PREVIEW:   pDesc1 = "Paused game screen"; pDesc2 = "in the corner box:"; pDesc3 = "Live, Dim, or Off."; break;
		case MOPT_CONFIRM:   pDesc1 = "Ask before loading,"; pDesc2 = "deleting, resetting"; pDesc3 = "or exiting to XMB."; break;
		case MOPT_BATTERY:   pDesc1 = "Show PSP battery"; pDesc2 = "percent & time in"; pDesc3 = "the bottom bar."; break;
		case MOPT_BACK:      pDesc1 = "Return to the"; pDesc2 = "main pause menu."; pDesc3 = ""; break;
		}
		PspVideoText(284, 52, COLOR_TEXT, pDesc1);
		PspVideoText(284, 64, COLOR_TEXT, pDesc2);
		PspVideoText(284, 76, COLOR_TEXT, pDesc3);

		PspVideoFillRect(278, 130, 182, 1, COLOR_DIVIDER);
		_DrawCornerBox(iTx, iTy, iTw, iTh);
		_EndUiFrame();
	}
}

//
// emulator settings: a page for each console, with its speed hacks and what they can break
//

enum CoreItemE
{
	CORE_FRAMESKIP,
	CORE_CPU,
	CORE_MEDIAENGINE,		// SNES
	CORE_GPUPALETTE,		// SNES
	CORE_GBCOLOR,			// Game Boy
	CORE_SGBBORDER,			// Game Boy
	CORE_GBCPALETTE,		// Game Boy Color
	CORE_GBCSCREEN,			// Game Boy Color

	CORE_DEFAULTS,
	CORE_BACK,

	CORE_HACK				// + the number of the option
};

struct CoreTextT
{
	const char	*pName;
	const char	*pWhat;
	const char	*pRisk;
};

static const CoreTextT _CoreTexts[CORE_HACK] =
{
	{"Frame skip", "Frames that are computed but not drawn. Auto: as many as full speed needs. For all consoles.", "Motion is less smooth the more are skipped."},
	{"CPU clock", "Speed of the PSP's processor. For all consoles.", "More speed needs more battery power. Less than 333 MHz is too slow for many SNES games."},
	{"Media Engine", "What the PSP's second processor does. Sound: mixing and colour math. Picture: the whole picture.", "Needs custom firmware. With Picture the sound is mixed on the main CPU again."},
	{"GPU palette", "The graphics chip looks up the colours of plain lines.", "None known."},
	{"Colours", "The four shades of Game Boy games.", "None. Games with their own Super Game Boy palette keep it."},
	{"SGB border", "Shows the border of Super Game Boy games.", "None. The game's picture is smaller."},
	{"GBC palette", "The colours for Game Boy games on a Game Boy Color.", "None."},
	{"GBC screen", "LCD: colours as on the console's screen. Bright: the plain values.", "None."},
	{"Restore defaults", "Turns all speed hacks of this page off. GSU idle-loop skip, which has no side effects, stays on.", ""},
	{"Back", "Return to the main menu.", ""},
};

// adds text with line breaks between words; returns the line after it
static Int32 _DrawWrapped(Int32 iX, Int32 iY, Int32 iW, Uint32 uColor, const char *pText)
{
	char Line[64];

	while (*pText)
	{
		Int32 nFit = 0;
		for (Int32 n = 0; n < (Int32)sizeof(Line) - 1; n++)
		{
			if (pText[n] == ' ' || !pText[n])
			{
				memcpy(Line, pText, n);
				Line[n] = '\0';
				if (nFit && PspVideoTextWidth(Line) > iW) break;
				nFit = n;
			}
			if (!pText[n]) break;
		}
		if (!nFit) break;
		memcpy(Line, pText, nFit);
		Line[nFit] = '\0';
		PspVideoText(iX, iY, uColor, Line);
		iY += 9;
		pText += nFit;
		while (*pText == ' ') pText++;
	}
	return iY;
}

static const char *_CorePages[EMUOPTIONPAGE_NUM] = {"SNES", "Game Boy", "Game Boy Color"};

// the rows of a page
static Int32 _GetCoreItems(Int32 iPage, Int32 *piItems)
{
	Int32 nItems = 0;

	piItems[nItems++] = CORE_FRAMESKIP;
	piItems[nItems++] = CORE_CPU;
	switch (iPage)
	{
	case EMUOPTIONPAGE_SNES: piItems[nItems++] = CORE_MEDIAENGINE; piItems[nItems++] = CORE_GPUPALETTE; break;
	case EMUOPTIONPAGE_GB:   piItems[nItems++] = CORE_GBCOLOR;     piItems[nItems++] = CORE_SGBBORDER;  break;
	default:                 piItems[nItems++] = CORE_GBCPALETTE;  piItems[nItems++] = CORE_GBCSCREEN;  break;
	}
	for (Int32 i = 0; i < EmuOptionGetNum(); i++) if (EmuOptionGet(i)->uPage == iPage) piItems[nItems++] = CORE_HACK + i;
	piItems[nItems++] = CORE_DEFAULTS;
	piItems[nItems++] = CORE_BACK;
	return nItems;
}

#define CORE_MAXITEMS	20

static void _ChangeCoreItem(Int32 iItem, Int32 iPage, int iStep)
{
	static const int _Clocks[] = {222, 266, 300, 333};
	int i;

	switch (iItem)
	{
	case CORE_FRAMESKIP:
		_Settings.iFrameSkip += iStep;
		if (_Settings.iFrameSkip > 5) _Settings.iFrameSkip = -1;
		if (_Settings.iFrameSkip < -1) _Settings.iFrameSkip = 5;
		return;
	case CORE_CPU:
		for (i = 0; i < 4 && _Clocks[i] != _Settings.iCpuMhz; i++) {}
		_Settings.iCpuMhz = _Clocks[(i >= 4) ? 3 : (i + 4 + iStep) % 4];
		return;
	case CORE_MEDIAENGINE:
		if (_pNoMe) return;
		_Settings.iMediaEngine = (_Settings.iMediaEngine + PSPME_NUM + iStep) % PSPME_NUM;
		if (_bRomLoaded) _ApplyMediaEngine();
		return;
	case CORE_GPUPALETTE:
		_Settings.bGpuPalette = !_Settings.bGpuPalette;
		PspVideoSetGpuPalette(_Settings.bGpuPalette);
		return;
	case CORE_GBCOLOR:
		_Settings.iGbColors = (_Settings.iGbColors + GB_SHADES_NUM + iStep) % GB_SHADES_NUM;
		if (_Settings.iMenuTheme == MENU_THEME_FOLLOW) _UpdateTheme();
		break;
	case CORE_SGBBORDER:
		_Settings.bSgbBorder = !_Settings.bSgbBorder;
		break;
	case CORE_GBCPALETTE:
		_Settings.iGbcPalette = (_Settings.iGbcPalette + GBCGB_PALETTES + iStep) % GBCGB_PALETTES;
		break;
	case CORE_GBCSCREEN:
		_Settings.bGbcScreen = !_Settings.bGbcScreen;
		break;
	case CORE_BACK:
		return;
	case CORE_DEFAULTS:
		_Settings.uHacks[iPage] = EmuOptionGetDefault(iPage);
		if (_bRomLoaded) _SetHacks(_Settings.uHacks);
		return;
	default:
		_Settings.uHacks[iPage] = EmuOptionStep(EmuOptionGet(iItem - CORE_HACK), _Settings.uHacks[iPage], iStep);
		if (_bRomLoaded) _SetHacks(_Settings.uHacks);
		return;
	}
	// Game Boy colours
	_ApplyGbColors();
	if (_bGb && _bRomLoaded) _Gb.Present(&_Surface);
}

static void _GetCoreValue(Int32 iItem, Int32 iPage, char *pOut, size_t nBytes)
{
	const char *pValue = "";

	switch (iItem)
	{
	case CORE_FRAMESKIP:
		if (_Settings.iFrameSkip < 0) pValue = "Auto";
		else {snprintf(pOut, nBytes, "%d", _Settings.iFrameSkip); return;}
		break;
	case CORE_CPU:         snprintf(pOut, nBytes, "%d MHz", _Settings.iCpuMhz); return;
	case CORE_MEDIAENGINE:
		// (the engine is started once a game is loaded)
		if (_pNoMe) pValue = "Off";
		else if (!_bRomLoaded || _bGb) pValue = _MeNames[_Settings.iMediaEngine];
		else pValue = PspMePpuUsingMe() ? "Picture" : PspMeAudioUsingMe() ? "Sound" : (_Settings.iMediaEngine != PSPME_OFF) ? "Unavail" : "Off";
		break;
	case CORE_GPUPALETTE:  pValue = _Settings.bGpuPalette ? "On" : "Off"; break;
	case CORE_GBCOLOR:     pValue = GbSystem::GetShadeName(_Settings.iGbColors); break;
	case CORE_SGBBORDER:   pValue = _Settings.bSgbBorder ? "On" : "Off"; break;
	case CORE_GBCPALETTE:  pValue = GbSystem::GetPaletteName(_Settings.iGbcPalette); break;
	case CORE_GBCSCREEN:   pValue = _Settings.bGbcScreen ? "LCD" : "Bright"; break;
	case CORE_DEFAULTS:
	case CORE_BACK:        break;
	default:               pValue = EmuOptionGetValue(EmuOptionGet(iItem - CORE_HACK), _Settings.uHacks[iPage]); break;
	}
	snprintf(pOut, nBytes, "%s", pValue);
}

static void _RunEmulatorSettings()
{
	static int _iSels[EMUOPTIONPAGE_NUM];
	Int32 iPage = !_bRomLoaded ? _Settings.iSystem : !_bGb ? EMUOPTIONPAGE_SNES : _Gb.IsCgb() ? EMUOPTIONPAGE_GBC : EMUOPTIONPAGE_GB;
	Int32 Items[CORE_MAXITEMS];
	char Battery[32], Status[48], Help[64], Value[32];
	Uint32 uBatTick = 0;

	_FormatBattery(Battery, sizeof(Battery));
	_ReadButtons(NULL, NULL);

	while (!_bExitRequested)
	{
		Uint32 uPressed = _ReadMenuButtons();
		Int32 nItems = _GetCoreItems(iPage, Items);
		Int32 iItem;
		int iDelta = 0;

		if ((++uBatTick % 60) == 0) _FormatBattery(Battery, sizeof(Battery));
		if (uPressed & (PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER))
		{
			iPage  = (iPage + ((uPressed & PSP_CTRL_RTRIGGER) ? 1 : EMUOPTIONPAGE_NUM - 1)) % EMUOPTIONPAGE_NUM;
			nItems = _GetCoreItems(iPage, Items);
			_PlayMenuSfx();
		}
		int &iSel = _iSels[iPage];
		if (uPressed & PSP_CTRL_UP)    {iSel = (iSel + nItems - 1) % nItems; _PlayMenuSfx();}
		if (uPressed & PSP_CTRL_DOWN)  {iSel = (iSel + 1) % nItems; _PlayMenuSfx();}
		if (uPressed & PSP_CTRL_LEFT)  iDelta = -1;
		if (uPressed & PSP_CTRL_RIGHT) iDelta = 1;
		if (uPressed & _BtnOk())       iDelta = 2;
		if (uPressed & (_BtnBack() | PSP_CTRL_SELECT)) break;

		iItem = Items[iSel];
		if (iDelta == 2 && iItem == CORE_BACK) break;
		if (iDelta && (iItem != CORE_DEFAULTS || iDelta == 2))
		{
			_ChangeCoreItem(iItem, iPage, (iDelta < 0) ? -1 : 1);
			_PlayMenuSfx();
		}

		const EmuOptionT *pOption = (iItem >= CORE_HACK) ? EmuOptionGet(iItem - CORE_HACK) : NULL;
		snprintf(Status, sizeof(Status), "Emulator settings");
		if (pOption && pOption->uPage == EMUOPTIONPAGE_SNES && (pOption->uMask & SNESHACK_PATCHES) && _bRomLoaded && !_bGb && (_Settings.uHacks[iPage] & pOption->uMask))
		{
			if (_pHackFileError) snprintf(Status, sizeof(Status), "%s", _pHackFileError);
			else snprintf(Status, sizeof(Status), "File: %d loops, %d other patches", (int)_HackFile.GetMarkers(), (int)_HackFile.GetOthers());
		}

		Int32 iTx = 0, iTy = 0, iTw = 0, iTh = 0;
		_BeginMenuFrame(TRUE, &iTx, &iTy, &iTw, &iTh);
		snprintf(Help, sizeof(Help), "L/R:CONSOLE  LEFT/RIGHT:CHG  %s:BACK", _BackKey());
		_DrawFrameChrome(Status, COLOR_TITLE, Help, Battery);
		PspVideoFillRect(272, 22, 1, 226, COLOR_DIVIDER);

		// the consoles
		Int32 iX = 28;
		for (Int32 i = 0; i < EMUOPTIONPAGE_NUM; i++)
		{
			Int32 iW = PspVideoTextWidth(_CorePages[i]);
			if (i == iPage) PspVideoFillRect(iX - 4, 25, iW + 8, 12, COLOR_SLOT_BG);
			PspVideoText(iX, 27, (i == iPage) ? COLOR_HILITE : COLOR_DIM, _CorePages[i]);
			iX += iW + 14;
		}
		PspVideoFillRect(24, 39, 240, 1, COLOR_DIVIDER);

		for (Int32 i = 0, iY = 45; i < nItems; i++, iY += 12)
		{
			Int32 iThis = Items[i];
			const EmuOptionT *pThis = (iThis >= CORE_HACK) ? EmuOptionGet(iThis - CORE_HACK) : NULL;
			Bool bDisabled = (iThis == CORE_MEDIAENGINE && _pNoMe);
			Uint32 uColor = bDisabled ? COLOR_DIM : (i == iSel) ? COLOR_HILITE : COLOR_TEXT;

			// a gap before the speed hacks and behind them
			if (iThis == CORE_DEFAULTS || (pThis && Items[i - 1] < CORE_HACK)) iY += 5;
			if (i == iSel) PspVideoText(18, iY, COLOR_TEXT, ">");
			PspVideoText(28, iY, uColor, pThis ? pThis->pName : _CoreTexts[iThis].pName);
			_GetCoreValue(iThis, iPage, Value, sizeof(Value));
			if (pThis && (i != iSel) && !(_Settings.uHacks[iPage] & pThis->uMask)) uColor = COLOR_DIM;
			if (iThis == CORE_GBCOLOR)
			{
				PspVideoText(112, iY, uColor, Value);
				_DrawGbSwatches(226, iY, _Settings.iGbColors);
			} else
				PspVideoText(264 - PspVideoTextWidth(Value), iY, uColor, Value);
		}

		// what the option does and can break
		const char *pWhat = pOption ? pOption->pWhat : _CoreTexts[iItem].pWhat;
		const char *pRisk = pOption ? pOption->pRisk : _CoreTexts[iItem].pRisk;
		Int32 iY = _DrawWrapped(280, 26, 182, COLOR_TEXT, pWhat) + 3;
		if (iItem == CORE_MEDIAENGINE && _pNoMe) pRisk = _pNoMe;
		if (*pRisk)
		{
			PspVideoText(280, iY, COLOR_TITLE, pOption && !pOption->bExact ? "Can break:" : "Side effects:");
			_DrawWrapped(280, iY + 10, 182, COLOR_TEXT, pRisk);
		}
		PspVideoFillRect(278, 130, 182, 1, COLOR_DIVIDER);
		_DrawCornerBox(iTx, iTy, iTw, iTh);
		_EndUiFrame();
	}
}

static void _RunAbout()
{
	char Battery[32];
	char Help[64];
	char MeLine[48];
	Uint32 uBatTick = 0;

	_FormatBattery(Battery, sizeof(Battery));
	if (_pNoMe) snprintf(MeLine, sizeof(MeLine), "Media Engine: off (%s)", _pNoMe);
	else if (PspMeSupported()) snprintf(MeLine, sizeof(MeLine), "Media Engine: supported (CFW)");
	else snprintf(MeLine, sizeof(MeLine), "Media Engine: user-mode build");

	_ReadButtons(NULL, NULL);
	while (!_bExitRequested)
	{
		Uint32 uPressed = _ReadMenuButtons();
		if ((++uBatTick % 60) == 0) _FormatBattery(Battery, sizeof(Battery));
		if (uPressed & (_BtnBack() | _BtnOk() | PSP_CTRL_SELECT)) break;

		Int32 iTx = 0, iTy = 0, iTw = 0, iTh = 0;
		_BeginMenuFrame(FALSE, &iTx, &iTy, &iTw, &iTh);
		snprintf(Help, sizeof(Help), "%s/%s:BACK", _BackKey(), _OkKey());
		_DrawFrameChrome("About SNGEXticle", COLOR_TITLE, Help, Battery);

		const char *pTitle = "SNGEXticle for PSP";
		PspVideoText(240 - PspVideoTextWidth(pTitle) / 2, 34, COLOR_HILITE, pTitle);
		const char *pSub = "SNES / Game Boy / GBC / SGB Emulator";
		PspVideoText(240 - PspVideoTextWidth(pSub) / 2, 50, COLOR_TEXT, pSub);

		PspVideoFillRect(48, 68, 384, 1, COLOR_DIVIDER);

		const char *pHdr = "Chips & Features";
		PspVideoText(240 - PspVideoTextWidth(pHdr) / 2, 80, COLOR_TITLE, pHdr);
		const char *pC1 = "DSP-1, Super FX, SA-1, S-DD1, OBC1";
		const char *pC2 = "MSU-1 (Rev 2), ZIP ROMs, 8 GB Palettes";
		PspVideoText(240 - PspVideoTextWidth(pC1) / 2, 96, COLOR_TEXT, pC1);
		PspVideoText(240 - PspVideoTextWidth(pC2) / 2, 110, COLOR_TEXT, pC2);
		PspVideoText(240 - PspVideoTextWidth(MeLine) / 2, 128, COLOR_DIM, MeLine);

		PspVideoFillRect(48, 148, 384, 1, COLOR_DIVIDER);

		const char *pRepoHdr = "GitHub Repository";
		PspVideoText(240 - PspVideoTextWidth(pRepoHdr) / 2, 162, COLOR_TITLE, pRepoHdr);
		const char *pRepo = "github.com/SombreroSonic/SNGEXticle";
		PspVideoText(240 - PspVideoTextWidth(pRepo) / 2, 178, COLOR_HILITE, pRepo);

		const char *pUp = "Upstream: github.com/tmaul/SNESticle";
		PspVideoText(240 - PspVideoTextWidth(pUp) / 2, 200, COLOR_DIM, pUp);

		char Hint[48];
		snprintf(Hint, sizeof(Hint), "Press %s or %s to return", _OkKey(), _BackKey());
		PspVideoText(240 - PspVideoTextWidth(Hint) / 2, 226, COLOR_DIM, Hint);

		_EndUiFrame();
	}
}

static MenuResultE _RunMenu(Bool bFromBrowser)
{
	static int _iSel = MENU_SAVESTATE;
	MenuResultE eResult = MENURET_RESUME;
	ConfirmActionE eConfirm = CONFIRM_NONE;
	Bool bSlotExists[10];
	char SlotLabels[10][28];
	char Status[48];
	char Battery[32];
	char Line[96];
	Uint32 uStatusColor = COLOR_DIM;
	Uint32 uBatTick = 0;

	if (!_bRomLoaded && _iSel <= MENU_DELETESTATE) _iSel = MENU_EMULATOR;

	// the menu does not need full speed
	scePowerSetClockFrequency(222, 222, 111);
	PspSoundSetEnabled(FALSE);
	if (_bRomLoaded && !_bGb) PspMeAudioFinish(NULL);
	_WriteSram(FALSE);
	_RefreshSlotList(bSlotExists, SlotLabels);
	_FormatBattery(Battery, sizeof(Battery));

	if (_bRomLoaded)
	{
		const char *pTitle = _pRom->GetRomTitle();
		if (pTitle && pTitle[0]) snprintf(Status, sizeof(Status), "%.21s", pTitle);
		else if (!_RomEntryName.empty()) snprintf(Status, sizeof(Status), "%.21s", _RomEntryName.c_str());
		else Status[0] = '\0';
	} else
	{
		snprintf(Status, sizeof(Status), "ROM Browser Menu");
	}

	_ReadButtons(NULL, NULL);
	while (!_bExitRequested)
	{
		Uint32 uPressed = _ReadMenuButtons();
		if ((++uBatTick % 60) == 0) _FormatBattery(Battery, sizeof(Battery));

		if (eConfirm != CONFIRM_NONE)
		{
			if (uPressed & _BtnOk())
			{
				ConfirmActionE eAct = eConfirm;
				eConfirm = CONFIRM_NONE;
				if (eAct == CONFIRM_LOAD)
				{
					if (_LoadState(_Settings.iSlot))
					{
						eResult = MENURET_RESUME;
						goto done;
					}
					snprintf(Status, sizeof(Status), "Could not load slot %d", _Settings.iSlot);
					uStatusColor = COLOR_BAD;
					_RefreshSlotList(bSlotExists, SlotLabels);
				} else if (eAct == CONFIRM_DELETE)
				{
					if (sceIoRemove(_StatePath(_Settings.iSlot).c_str()) >= 0)
					{
						snprintf(Status, sizeof(Status), "State Deleted Successfully");
						uStatusColor = COLOR_GOOD;
					} else
					{
						snprintf(Status, sizeof(Status), "Could not delete slot %d", _Settings.iSlot);
						uStatusColor = COLOR_BAD;
					}
					_RefreshSlotList(bSlotExists, SlotLabels);
				} else if (eAct == CONFIRM_RESET)
				{
					_pSystem->SoftReset();
					PspMeAudioReset();
					eResult = MENURET_RESUME;
					goto done;
				} else if (eAct == CONFIRM_EXIT)
				{
					eResult = MENURET_EXIT;
					goto done;
				}
			} else if (uPressed & (_BtnBack() | PSP_CTRL_SELECT))
			{
				eConfirm = CONFIRM_NONE;
			}
		} else
		{
			int iDelta = 0;

			if (uPressed & PSP_CTRL_UP)    { _iSel = (_iSel + MENU_NUM - 1) % MENU_NUM; _PlayMenuSfx(); }
			if (uPressed & PSP_CTRL_DOWN)  { _iSel = (_iSel + 1) % MENU_NUM; _PlayMenuSfx(); }
			if (uPressed & PSP_CTRL_LEFT)  { iDelta = -1; _PlayMenuSfx(); }
			if (uPressed & PSP_CTRL_RIGHT) { iDelta = 1; _PlayMenuSfx(); }
			if (uPressed & _BtnOk())       iDelta = 2;		// "activate" (or step forward for options)
			if (uPressed & PSP_CTRL_LTRIGGER) { _Settings.iSlot = (_Settings.iSlot + 9) % 10; _PlayMenuSfx(); }
			if (uPressed & PSP_CTRL_RTRIGGER) { _Settings.iSlot = (_Settings.iSlot + 1) % 10; _PlayMenuSfx(); }
			if (uPressed & (_BtnBack() | PSP_CTRL_SELECT))
			{
				eResult = bFromBrowser ? MENURET_BROWSER : MENURET_RESUME;
				goto done;
			}

			if (iDelta)
			{
				int iStep = (iDelta < 0) ? -1 : 1;
				switch (_iSel)
				{
				case MENU_SLOT:
					_Settings.iSlot = (_Settings.iSlot + 10 + iStep) % 10;
					break;
				case MENU_SAVESTATE:
					if (iDelta == 2 && _bRomLoaded)
					{
						Bool bOk = _SaveState(_Settings.iSlot);
						snprintf(Status, sizeof(Status), bOk ? "State Saved Successfully" : "Could not save state");
						uStatusColor = bOk ? COLOR_GOOD : COLOR_BAD;
						_RefreshSlotList(bSlotExists, SlotLabels);
					}
					break;
				case MENU_LOADSTATE:
					if (iDelta == 2 && _bRomLoaded && bSlotExists[_Settings.iSlot])
					{
						if (_Settings.bConfirmPopups) eConfirm = CONFIRM_LOAD;
						else if (_LoadState(_Settings.iSlot)) { eResult = MENURET_RESUME; goto done; }
						else { snprintf(Status, sizeof(Status), "Could not load slot %d", _Settings.iSlot); uStatusColor = COLOR_BAD; _RefreshSlotList(bSlotExists, SlotLabels); }
					}
					break;
				case MENU_DELETESTATE:
					if (iDelta == 2 && _bRomLoaded && bSlotExists[_Settings.iSlot])
					{
						if (_Settings.bConfirmPopups) eConfirm = CONFIRM_DELETE;
						else
						{
							if (sceIoRemove(_StatePath(_Settings.iSlot).c_str()) >= 0) { snprintf(Status, sizeof(Status), "State Deleted Successfully"); uStatusColor = COLOR_GOOD; }
							else { snprintf(Status, sizeof(Status), "Could not delete slot %d", _Settings.iSlot); uStatusColor = COLOR_BAD; }
							_RefreshSlotList(bSlotExists, SlotLabels);
						}
					}
					break;
				case MENU_SCALE:
					_Settings.iScale = (_Settings.iScale + PSPSCALE_NUM + iStep) % PSPSCALE_NUM;
					break;
				case MENU_FILTER:
					_Settings.bFilter = !_Settings.bFilter;
					break;
				case MENU_SOUND:
					_Settings.bSound = !_Settings.bSound;
					break;
				case MENU_SHOWFPS:
					_Settings.bShowFps = !_Settings.bShowFps;
					break;
				case MENU_VSYNC:
					_Settings.bVsync = !_Settings.bVsync;
					break;
				case MENU_ANALOG:
					_Settings.bAnalog = !_Settings.bAnalog;
					break;
				case MENU_EMULATOR:
					if (iDelta == 2)
					{
						_RunEmulatorSettings();
						_ReadButtons(NULL, NULL);
					}
					break;
				case MENU_OPTIONS:
					if (iDelta == 2)
					{
						_RunMenuOptions();
						_ReadButtons(NULL, NULL);
					}
					break;
				case MENU_ABOUT:
					if (iDelta == 2)
					{
						_RunAbout();
						_ReadButtons(NULL, NULL);
					}
					break;
				case MENU_LOADROM:
					if (iDelta == 2)
					{
						if (bFromBrowser)
						{
							eResult = MENURET_BROWSER;
							goto done;
						}
						GbModelE eModel;
						Int32 iZipIndex = -1;
						std::string Path = _BrowseForRom(&eModel, &iZipIndex);
						if (!Path.empty())
						{
							std::string Error;
							if (_LoadRom(Path, eModel, &Error, iZipIndex))
							{
								eResult = MENURET_RESUME;
								goto done;
							}
							_MessageBox(Error.c_str(), COLOR_BAD);
							if (!_bRomLoaded)
							{
								while (!_bRomLoaded && !_bExitRequested)
								{
									Path = _BrowseForRom(&eModel, &iZipIndex);
									if (!Path.empty() && !_LoadRom(Path, eModel, &Error, iZipIndex)) _MessageBox(Error.c_str(), COLOR_BAD);
								}
								eResult = MENURET_RESUME;
								goto done;
							}
						}
						// the browser was left without choosing another game: back to the one that is loaded
						eResult = MENURET_RESUME;
						goto done;
					}
					break;
				case MENU_RESET:
					if (iDelta == 2 && _bRomLoaded)
					{
						if (_Settings.bConfirmPopups) eConfirm = CONFIRM_RESET;
						else { _pSystem->SoftReset(); PspMeAudioReset(); eResult = MENURET_RESUME; goto done; }
					}
					break;
				case MENU_RESUME:
					if (iDelta == 2)
					{
						eResult = MENURET_RESUME;
						goto done;
					}
					break;
				case MENU_EXIT:
					if (iDelta == 2)
					{
						if (_Settings.bConfirmPopups) eConfirm = CONFIRM_EXIT;
						else { eResult = MENURET_EXIT; goto done; }
					}
					break;
				}
			}
		}

		Int32 iTx = 0, iTy = 0, iTw = 0, iTh = 0;
		_BeginMenuFrame(TRUE, &iTx, &iTy, &iTw, &iTh);

		char Help[64];
		if (eConfirm != CONFIRM_NONE) snprintf(Help, sizeof(Help), "%s:OK  %s:CANCEL", _OkKey(), _BackKey());
		else if (bFromBrowser) snprintf(Help, sizeof(Help), "%s:OK  L/R:SLOT  %s/SEL:BROWSER", _OkKey(), _BackKey());
		else snprintf(Help, sizeof(Help), "%s:OK  L/R:SLOT  %s/SEL:BACK", _OkKey(), _BackKey());
		_DrawFrameChrome(Status, uStatusColor, Help, Battery);

		// vertical separator between left options and right state list + corner preview
		PspVideoFillRect(272, 22, 1, 226, COLOR_DIVIDER);

		// left column items
		for (int i = 0; i < MENU_NUM; i++)
		{
			Int32 iY = _MenuRowY(i);
			Bool bDisabled = FALSE;
			Line[0] = '\0';

			switch (i)
			{
			case MENU_SLOT:
				snprintf(Line, sizeof(Line), "SAVE SLOT   : %d", _Settings.iSlot);
				bDisabled = !_bRomLoaded;
				break;
			case MENU_SAVESTATE:
				snprintf(Line, sizeof(Line), "STATE SAVE");
				bDisabled = !_bRomLoaded;
				break;
			case MENU_LOADSTATE:
				snprintf(Line, sizeof(Line), "STATE LOAD");
				bDisabled = !_bRomLoaded || !bSlotExists[_Settings.iSlot];
				break;
			case MENU_DELETESTATE:
				snprintf(Line, sizeof(Line), "STATE DELETE");
				bDisabled = !_bRomLoaded || !bSlotExists[_Settings.iSlot];
				break;
			case MENU_SCALE:
				snprintf(Line, sizeof(Line), "SCREEN SIZE : %s", _ScaleNames[_Settings.iScale]);
				break;
			case MENU_FILTER:
				snprintf(Line, sizeof(Line), "SMOOTHING   : %s", _Settings.bFilter ? "On" : "Off");
				break;
			case MENU_SOUND:
				snprintf(Line, sizeof(Line), "SOUND       : %s", _Settings.bSound ? "On" : "Off");
				break;
			case MENU_SHOWFPS:
				snprintf(Line, sizeof(Line), "SHOW FPS    : %s", _Settings.bShowFps ? "On" : "Off");
				break;
			case MENU_VSYNC:
				snprintf(Line, sizeof(Line), "WAIT VSYNC  : %s", _Settings.bVsync ? "On" : "Off");
				break;
			case MENU_ANALOG:
				snprintf(Line, sizeof(Line), "ANALOG PAD  : %s", _Settings.bAnalog ? "On" : "Off");
				break;
			case MENU_EMULATOR:
				snprintf(Line, sizeof(Line), "EMULATOR SETTINGS >");
				break;
			case MENU_OPTIONS:
				snprintf(Line, sizeof(Line), "MENU SETTINGS >");
				break;
			case MENU_ABOUT:
				snprintf(Line, sizeof(Line), "ABOUT >");
				break;
			case MENU_LOADROM:
				snprintf(Line, sizeof(Line), bFromBrowser ? "CLOSE MENU" : "BACK TO ROM LIST");
				break;
			case MENU_RESET:
				snprintf(Line, sizeof(Line), "RESET GAME");
				bDisabled = !_bRomLoaded;
				break;
			case MENU_RESUME:
				snprintf(Line, sizeof(Line), "RESUME GAME");
				bDisabled = !_bRomLoaded;
				break;
			case MENU_EXIT:
				snprintf(Line, sizeof(Line), "EXIT TO PSP MENU");
				break;
			}

			Bool bSel = (i == _iSel && eConfirm == CONFIRM_NONE);
			Uint32 uColor = bDisabled ? COLOR_DIM : (bSel ? COLOR_HILITE : COLOR_TEXT);
			if (bSel) PspVideoText(18, iY, COLOR_TEXT, ">");
			PspVideoText(28, iY, uColor, Line);
		}

		// right column top: State Save List (0..9)
		PspVideoText(308, 26, COLOR_DIM, "State Save List");
		if (_bRomLoaded)
		{
			for (int s = 0; s < 10; s++)
			{
				Int32 iSY = 38 + s * 9;
				Bool bCur = (s == _Settings.iSlot);
				if (bCur) PspVideoFillRect(278, iSY, 182, 8, COLOR_SLOT_BG);
				Uint32 uSC = bCur ? COLOR_TEXT : (bSlotExists[s] ? COLOR_TEXT : COLOR_DIM);
				PspVideoText(284, iSY, uSC, SlotLabels[s]);
			}
		} else
		{
			const char *pNoRom = "No ROM loaded";
			PspVideoText(368 - PspVideoTextWidth(pNoRom) / 2, 74, COLOR_DIM, pNoRom);
		}

		// right column bottom: divider + corner live game preview (or emblem if no ROM)
		PspVideoFillRect(278, 130, 182, 1, COLOR_DIVIDER);
		_DrawCornerBox(iTx, iTy, iTw, iTh);

		// centered confirm popup dialog (NesterJ style)
		if (eConfirm != CONFIRM_NONE)
		{
			char Prompt[48];
			char ConfirmSub[32];
			switch (eConfirm)
			{
			case CONFIRM_LOAD:   snprintf(Prompt, sizeof(Prompt), "Load state slot %d ?", _Settings.iSlot); break;
			case CONFIRM_DELETE: snprintf(Prompt, sizeof(Prompt), "Delete state slot %d ?", _Settings.iSlot); break;
			case CONFIRM_RESET:  snprintf(Prompt, sizeof(Prompt), "Reset current game ?"); break;
			case CONFIRM_EXIT:   snprintf(Prompt, sizeof(Prompt), "Exit to PSP menu ?"); break;
			default:             Prompt[0] = '\0'; break;
			}
			snprintf(ConfirmSub, sizeof(ConfirmSub), "%s: OK   %s: Cancel", _OkKey(), _BackKey());
			_DrawPopupBox(Prompt, COLOR_TITLE, ConfirmSub);
		}

		_EndUiFrame();
	}

done:
	_SaveSettings();
	_SetCpuClock(_Settings.iCpuMhz);
	PspSoundFlush();
	PspSoundSetEnabled(_Settings.bSound);
	_ReadButtons(NULL, NULL);
	if (_bExitRequested) return MENURET_EXIT;
	return eResult;
}

//
// game loop
//

// the samples of a frame are spread evenly: each frame adds uAdd, and gets a sample for every uDiv
struct FrameRateT
{
	Uint32	uAdd, uDiv;
	Uint32	uUs;			// one frame in microseconds
};

static FrameRateT _GetFrameRate()
{
	static const FrameRateT _Ntsc = {PSPSOUND_RATE, 60, 16639};		// 60.099 Hz
	static const FrameRateT _Pal  = {PSPSOUND_RATE, 50, 19997};		// 50.007 Hz
	static const FrameRateT _GameBoy = {PSPSOUND_RATE * 70224u, 4194304, GB_FRAMEUS};		// 59.728 Hz
	if (_bGb) return _GameBoy;
	return (_Rom.m_eVideoType == SNROM_VIDEO_PAL) ? _Pal : _Ntsc;
}

// The ME normally delivers audio one frame late. MSU-1 must mix against
// the current frame, otherwise Finish() pads the pipeline with extra samples.
static void _OutputSnesAudio(CMixBuffer *out, Int32 count)
{
	if (_Snes.IsMsu1Active() && _Snes.GetMsu1()->IsPlaying())
	{
		PspMeAudioFinish(out);
		CMsuMixBuffer msu(_Snes.GetMsu1(), out, count);
		PspMeAudioFrame(&msu, count);
		PspMeAudioFinish(&msu);
		msu.Finish();
	}
	else PspMeAudioFrame(out, count);
}

static void _RunGame()
{
	FrameRateT Rate = {0, 0, 0};
	const Int32 iTargetQueue = PSPSOUND_RATE / 20;		// 50 ms, excluding hardware buffers
	Uint64 uNextFrame = _TimeUs();
	Uint64 uFpsStart = uNextFrame;
	Uint32 uSampleFrac = 0;
	Int32 nSkipped = 0, nFpsFrames = 0, nFpsDrawn = 0;
	char FpsText[48] = "";
	Uint32 uFrame = 0;
	Bool bComboHeld = TRUE;		// the menu opens when the combination is pressed, not while held

	_SetCpuClock(_Settings.iCpuMhz);
	PspSoundFlush();
	PspSoundSetEnabled(_Settings.bSound);

	while (!_bExitRequested)
	{
		SceCtrlData Data;
		Uint32 uButtons = _ReadButtons(NULL, &Data);
		Emu::SysInputT Input;
		Bool bDraw;
		int i;

		// (leaving the menu with SELECT while still holding the combo must not open it again)
		Uint32 uComboMask = _MenuComboMasks[(_Settings.iMenuCombo >= 0 && _Settings.iMenuCombo < MENU_COMBO_NUM) ? _Settings.iMenuCombo : 0];
		Bool bCombo = (uButtons & uComboMask) == uComboMask;
		if (bCombo && !bComboHeld)
		{
			bComboHeld = TRUE;
			if (_RunMenu(FALSE) == MENURET_EXIT) break;
			uNextFrame = uFpsStart = _TimeUs();
			nFpsFrames = nFpsDrawn = 0;
			continue;
		}
		bComboHeld = bCombo;

		// the frame rate of the game (the menu can load a game for another console or region)
		FrameRateT NewRate = _GetFrameRate();
		if (Rate.uUs != NewRate.uUs)
		{
			Rate = NewRate;
			// Follow the actual frame deadline in gameplay. Benchmark mode keeps
			// the same integer 50/60 Hz sample counts as snheadless.
			if (!_bGb)
			{
				Rate.uAdd = PSPSOUND_RATE * Rate.uUs;
				Rate.uDiv = 1000000;
			}
			uSampleFrac = 0;
		}

		Input.uPad[0] = _MapToSnes(uButtons, Data);
		for (i = 1; i < EMUSYS_DEVICE_NUM; i++) Input.uPad[i] = EMUSYS_DEVICE_DISCONNECTED;

		// decide whether to draw this frame
		Uint64 uNow = _TimeUs();
		if (_Settings.iFrameSkip < 0)
		{
			// auto: skip drawing while behind schedule, but draw at least every 6th frame
			bDraw = (uNow <= uNextFrame + Rate.uUs) || nSkipped >= 5;
		} else
		{
			bDraw = nSkipped >= _Settings.iFrameSkip;
		}

		// audio samples for this frame, nudged to keep the queue near its target
		uSampleFrac += Rate.uAdd;
		_MixBuffer.m_nFrameSamples = uSampleFrac / Rate.uDiv;
		uSampleFrac %= Rate.uDiv;
		if (_Settings.bSound && _bAudioReady)
		{
			Int32 iQueued = PspSoundQueued();
			if (iQueued < iTargetQueue / 2) _MixBuffer.m_nFrameSamples += 4;
			else if (iQueued > iTargetQueue + iTargetQueue / 2) _MixBuffer.m_nFrameSamples -= 4;
		}

		// the game sees the deterministic envelope-only mixer; the full mixer is an output stage
		if (bDraw) PspVideoBeginFrame();
		if (_bGb)
		{
			_Gb.ExecuteFrame(&Input, bDraw ? &_Surface : NULL, &_MixBuffer, Emu::System::MODE_ACCURATEDETERMINISTIC);
		} else
		{
			_Snes.ExecuteFrame(&Input, bDraw ? &_Surface : NULL, NULL, Emu::System::MODE_ACCURATEDETERMINISTIC);
			_OutputSnesAudio(&_MixBuffer, _MixBuffer.m_nFrameSamples);
		}
		uFrame++;
		nFpsFrames++;

		if (bDraw)
		{
			nSkipped = 0;
			nFpsDrawn++;
			_UpdateView();
			PspVideoDrawFrame((PspScaleE)_Settings.iScale, _Settings.bFilter, FALSE);
			if (_Settings.bShowFps)
			{
				PspVideoSync();
				PspVideoText(4, 4, COLOR_HILITE, FpsText);
			}
			PspVideoFlip(_Settings.bVsync);
		} else
		{
			nSkipped++;
		}

		// fps counter, once a second
		uNow = _TimeUs();
		if (uNow - uFpsStart >= 1000000)
		{
			Uint32 uTenths = (Uint32)((Uint64)nFpsFrames * 10000000 / (uNow - uFpsStart));
			snprintf(FpsText, sizeof(FpsText), "%u.%u fps (%d drawn)", (unsigned)(uTenths / 10), (unsigned)(uTenths % 10), (int)nFpsDrawn);
			uFpsStart = uNow;
			nFpsFrames = nFpsDrawn = 0;
		}

		// pace to the console's frame rate
		uNextFrame += Rate.uUs;
		if (uNow < uNextFrame)
		{
			Uint32 uWait = (Uint32)(uNextFrame - uNow);
			if (uWait > 1000) sceKernelDelayThread(uWait - 500);
		} else
		if (uNow - uNextFrame > Rate.uUs * 8)
		{
			// far behind (too slow even with frame skip): don't try to catch up
			uNextFrame = uNow;
		}

		// battery ram is written when the game changes it (checked every few seconds)
		if ((uFrame & 255) == 0) _WriteSram(FALSE);
	}
}

//
// benchmark mode
//

static Uint16 _ParseButtons(const char *pStr)
{
	Uint16 uPad = 0;
	for (; *pStr && !isspace((unsigned char)*pStr); pStr++)
	{
		switch (*pStr)
		{
		case 'B': uPad |= PAD_B; break;
		case 'Y': uPad |= PAD_Y; break;
		case 's': uPad |= PAD_SELECT; break;
		case 'S': uPad |= PAD_START; break;
		case 'U': uPad |= PAD_UP; break;
		case 'D': uPad |= PAD_DOWN; break;
		case 'L': uPad |= PAD_LEFT; break;
		case 'R': uPad |= PAD_RIGHT; break;
		case 'A': uPad |= PAD_A; break;
		case 'X': uPad |= PAD_X; break;
		case 'l': uPad |= PAD_L; break;
		case 'r': uPad |= PAD_R; break;
		}
	}
	return uPad;
}

struct BenchInputT
{
	int		iFirst, iLast;
	Uint16	uPad;
};

// hashes the benchmark's audio the way snheadless does (FNV-1a over little-endian L,R samples)
class CBenchMixBuffer : public CMixBuffer
{
public:
	Uint64	m_uHash;
	Int32	m_nFrameSamples;

	CBenchMixBuffer() : m_uHash(1469598103934665603ULL), m_nFrameSamples(0) {}
	void Hash(Int16 iSample)
	{
		m_uHash = (m_uHash ^ (Uint8)iSample) * 1099511628211ULL;
		m_uHash = (m_uHash ^ (Uint8)(iSample >> 8)) * 1099511628211ULL;
	}
	virtual void GetFormat(Uint32 *puSampleRate, Uint32 *pnSampleBits, Uint32 *pnChannels)
	{
		*puSampleRate = PSPSOUND_RATE;
		*pnSampleBits = 16;
		*pnChannels = 2;
	}
	virtual Int32 GetOutputSamples() {return m_nFrameSamples;}
	virtual void OutputSamplesMono(Int16 *pSamples, Int32 nSamples) {OutputSamplesStereo(pSamples, pSamples, nSamples);}
	virtual void OutputSamplesStereo(Int16 *pLeft, Int16 *pRight, Int32 nSamples)
	{
		for (Int32 i = 0; i < nSamples; i++)
		{
			Hash(pLeft[i]);
			Hash(pRight[i]);
		}
	}
};

static void _BenchOut(FILE *pFile, const char *pText)
{
	printf("%s", pText);
	if (pFile) fputs(pText, pFile);
}

static void _RunBenchmark(const std::string &ListFile)
{
	FILE *pList = fopen(ListFile.c_str(), "r");
	FILE *pOut = fopen((_AppDir + "BENCH_RESULT.TXT").c_str(), "w");
	char Line[2048], Text[256];

	if (!pList) return;
	_bBenchMode = TRUE;
	_SetCpuClock(_Settings.iCpuMhz);
	PspSoundSetEnabled(FALSE);

	snprintf(Text, sizeof(Text), "cpu %d MHz\n", scePowerGetCpuClockFrequency());
	_BenchOut(pOut, Text);

	while (fgets(Line, sizeof(Line), pList) && !_bExitRequested)
	{
		std::vector<std::string> Args;
		std::vector<BenchInputT> Inputs;
		std::vector<int> Shots;
		std::string Error;
		Bool bHash = FALSE, bDraw = TRUE, bCpuMix = FALSE, bCpuPalette = FALSE, bCpuMath = FALSE, bMePpu = FALSE;
		GbModelE eModel = GBMODEL_GB;
		int nFrames = 600;
		const char *pHacks = "none";
		char *p = Line;

		// split into words
		while (*p)
		{
			while (*p && isspace((unsigned char)*p)) p++;
			if (!*p) break;
			char *pStart = p;
			while (*p && !isspace((unsigned char)*p)) p++;
			Args.push_back(std::string(pStart, p - pStart));
		}
		if (Args.empty() || Args[0][0] == '#') continue;
		if (Args.size() > 1) nFrames = atoi(Args[1].c_str());
		for (size_t i = 2; i < Args.size(); i++)
		{
			if (Args[i] == "--hash") bHash = TRUE;
			else if (Args[i] == "--nodraw") bDraw = FALSE;
			else if (Args[i] == "--cpumix") bCpuMix = TRUE;
			else if (Args[i] == "--cpupalette") bCpuPalette = TRUE;
			else if (Args[i] == "--cpumath") bCpuMath = TRUE;
			else if (Args[i] == "--meppu") bMePpu = TRUE;
			else if (Args[i] == "--hacks" && i + 1 < Args.size()) pHacks = Args[++i].c_str();
			else if (Args[i] == "--sgb") eModel = GBMODEL_SGB;
			else if (Args[i] == "--gbc") eModel = GBMODEL_GBC;
			else if (Args[i] == "--shot" && i + 1 < Args.size()) Shots.push_back(atoi(Args[++i].c_str()));
			else if (Args[i] == "--input" && i + 1 < Args.size())
			{
				const char *pSpec = Args[++i].c_str();
				const char *pColon = strchr(pSpec, ':');
				const char *pDash = strchr(pSpec, '-');
				BenchInputT Event;
				if (!pColon) continue;
				Event.iFirst = atoi(pSpec);
				Event.iLast = (pDash && pDash < pColon) ? atoi(pDash + 1) : Event.iFirst;
				Event.uPad = _ParseButtons(pColon + 1);
				Inputs.push_back(Event);
			}
		}

		std::string RomPath = Args[0];
		if (RomPath.find(':') == std::string::npos) RomPath = _AppDir + RomPath;
		if (!_LoadRom(RomPath, eModel, &Error))
		{
			snprintf(Text, sizeof(Text), "%s: %s\n", RomPath.c_str(), Error.c_str());
			_BenchOut(pOut, Text);
			continue;
		}
		snprintf(Text, sizeof(Text), "title: %.21s\n", _pRom->GetRomTitle() ? _pRom->GetRomTitle() : "?");
		_BenchOut(pOut, Text);

		{
			// (without --hacks: as when nothing is set)
			Uint32 uHacks[EMUOPTIONPAGE_NUM];
			for (int iPage = 0; iPage < EMUOPTIONPAGE_NUM; iPage++)
			{
				if (!strcmp(pHacks, "none") || !EmuOptionParse(iPage, pHacks, &uHacks[iPage])) uHacks[iPage] = EmuOptionGetDefault(iPage);
			}
			_SetHacks(uHacks);
			snprintf(Text, sizeof(Text), "hacks: 0x%x\n", (unsigned)(_bGb ? _Gb.GetHacks() : _Snes.GetHacks()));
			_BenchOut(pOut, Text);
		}

		FrameRateT Rate = _GetFrameRate();
		Uint32 uSampleFrac = 0;
		CBenchMixBuffer BenchAudio;
		Bool bOnMe = PspMeAudioSetUseMe(!_bGb && !_pNoMe && _Settings.iMediaEngine != PSPME_OFF && !bCpuMix);
		PspVideoSetGpuPalette(_Settings.bGpuPalette && !bCpuPalette);
		PspMeBlendSetEnabled(!bCpuMath);
		PspMePpuSetUseMe(!_pNoMe && bMePpu && !_bGb, PspVideoGetTexture());
		snprintf(Text, sizeof(Text), "ppu: %s, mixer: %s, palette: %s, color math: %s\n", PspMePpuUsingMe() ? "media engine" : "main cpu", bOnMe ? "media engine" : "main cpu",
			PspVideoGetGpuPalette() ? "gpu" : "cpu", PspMeBlendUsingMe() ? "media engine" : "main cpu");
		_BenchOut(pOut, Text);
		PspMeGetWaitUs();
		Uint64 uStart = _TimeUs();

		for (int iFrame = 0; iFrame < nFrames && !_bExitRequested; iFrame++)
		{
			Emu::SysInputT Input;
			Input.uPad[0] = 0;
			for (size_t e = 0; e < Inputs.size(); e++)
			{
				if (iFrame >= Inputs[e].iFirst && iFrame <= Inputs[e].iLast) Input.uPad[0] |= Inputs[e].uPad;
			}
			for (int e = 1; e < EMUSYS_DEVICE_NUM; e++) Input.uPad[e] = EMUSYS_DEVICE_DISCONNECTED;

			uSampleFrac += Rate.uAdd;
			BenchAudio.m_nFrameSamples = uSampleFrac / Rate.uDiv;
			uSampleFrac %= Rate.uDiv;

			if (bDraw) PspVideoBeginFrame();
			if (_bGb)
			{
				_Gb.ExecuteFrame(&Input, bDraw ? &_Surface : NULL, &BenchAudio, Emu::System::MODE_ACCURATEDETERMINISTIC);
			} else
			{
				_Snes.ExecuteFrame(&Input, bDraw ? &_Surface : NULL, NULL, Emu::System::MODE_ACCURATEDETERMINISTIC);
				_OutputSnesAudio(&BenchAudio, BenchAudio.m_nFrameSamples);
			}

			// the finished frame as the GPU builds it (with GPU palette lookup, the emulator's own
			// surface lacks the 8-bit lines)
			const Uint8 *pFrame = NULL;
			Bool bShot = FALSE;
			for (size_t e = 0; e < Shots.size(); e++) if (Shots[e] == iFrame) bShot = TRUE;
			if (bDraw && (bHash || bShot)) pFrame = (const Uint8 *)PspVideoReadFrame(SCREEN_LINES);

			if (bDraw && bHash)
			{
				// same hash as snheadless, which renders B,G,R,A; this frame is R,G,B,A. The emulator
				// always outputs alpha 0, and the frame buffer's alpha byte is the GPU's stencil, so
				// 0 is hashed for it.
				Uint64 uHash = 1469598103934665603ULL;
				for (int y = 0; y < SCREEN_LINES; y++)
				{
					const Uint8 *pLine = pFrame + y * PSPVIDEO_TEX_W * 4;
					for (int x = 0; x < 256; x++, pLine += 4)
					{
						uHash = (uHash ^ pLine[2]) * 1099511628211ULL;
						uHash = (uHash ^ pLine[1]) * 1099511628211ULL;
						uHash = (uHash ^ pLine[0]) * 1099511628211ULL;
						uHash = (uHash ^ 0) * 1099511628211ULL;
					}
				}
				snprintf(Text, sizeof(Text), "frame %d %016llx\n", iFrame, (unsigned long long)uHash);
				_BenchOut(pOut, Text);
			}

			if (bDraw && bShot)
			{
				{
					// screenshot as a binary PPM next to EBOOT.PBP
					char Name[64];
					snprintf(Name, sizeof(Name), "SHOT_%05d.PPM", iFrame);
					FILE *pShot = fopen((_AppDir + Name).c_str(), "wb");
					if (pShot)
					{
						fprintf(pShot, "P6 256 %d 255\n", SCREEN_LINES);
						for (int y = 0; y < SCREEN_LINES; y++)
						{
							const Uint8 *pLine = pFrame + y * PSPVIDEO_TEX_W * 4;
							for (int x = 0; x < 256; x++) fwrite(pLine + x * 4, 1, 3, pShot);
						}
						fclose(pShot);
					}
				}
			}

			// show progress every 30 frames (excluded from the timing as far as possible)
			if (bDraw && (iFrame % 30) == 0)
			{
				_UpdateView();
				PspVideoDrawFrame(PSPSCALE_FIT, FALSE, FALSE);
				PspVideoFlip(FALSE);
			}
		}

		if (!_bGb) PspMeAudioFinish(&BenchAudio);
		Uint64 uUs = _TimeUs() - uStart;
		Uint32 uHundredths = uUs ? (Uint32)((Uint64)nFrames * 100000000ULL / uUs) : 0;
		snprintf(Text, sizeof(Text), "%d frames in %u.%03us = %u.%02u fps\n", nFrames,
			(unsigned)(uUs / 1000000), (unsigned)((uUs / 1000) % 1000), (unsigned)(uHundredths / 100), (unsigned)(uHundredths % 100));
		_BenchOut(pOut, Text);
		snprintf(Text, sizeof(Text), "main cpu waited %u us a frame for the media engine\n", (unsigned)(PspMeGetWaitUs() / (nFrames > 0 ? nFrames : 1)));
		_BenchOut(pOut, Text);
		if (bHash)
		{
			snprintf(Text, sizeof(Text), "audio %016llx\n", (unsigned long long)BenchAudio.m_uHash);
			_BenchOut(pOut, Text);
		}
		if (pOut) fflush(pOut);
	}

	fclose(pList);
	if (pOut) fclose(pOut);
}

//
// the Media Engine, or user mode
//

static std::string _MeMarkerPath()
{
	return _AppDir + "MESTART.TMP";
}

// a file is there while the Media Engine is being started. If the console crashes, it stays
static void _MeBootGuard(Bool bStarting)
{
	std::string Path = _MeMarkerPath();
	if (bStarting) _SaveFile(Path, "SNGEXticle was starting the Media Engine\n", 41);
	else sceIoRemove(Path.c_str());
	size_t uColon = Path.find(':');
	if (uColon != std::string::npos) sceIoSync(Path.substr(0, uColon + 1).c_str(), 0);
}

// Decides whether the Media Engine may be started. Returns a message for the user, or NULL
static const char *_CheckMediaEngine()
{
	SceCtrlData Data;

	if (!PspMeSupported())
	{
		_pNoMe = "user-mode build";
		return NULL;
	}
	// the module for the PSP emulator's own hardware in a PS Vita: there is no Media Engine to run code on
	if (_FileExists("flash0:/kd/kermit_idstorage.prx"))
	{
		_pNoMe = "PS Vita";
		return NULL;
	}
	if (_FileExists(_MeMarkerPath()))
	{
		sceIoRemove(_MeMarkerPath().c_str());
		_Settings.iMediaEngine = PSPME_OFF;
		_SaveSettings();
		return "Media Engine failed last time: now off";
	}
	sceCtrlReadBufferPositive(&Data, 1);
	if ((Data.Buttons & PSP_CTRL_LTRIGGER) && _Settings.iMediaEngine != PSPME_OFF)
	{
		_Settings.iMediaEngine = PSPME_OFF;
		_SaveSettings();
		return "L held: Media Engine is now off";
	}
	return NULL;
}

//
// main
//

int main(int argc, char **argv)
{
	_SetupCallbacks();
	sceCtrlSetSamplingCycle(0);
	sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);

	// folder of EBOOT.PBP
	_AppDir = (argc > 0 && argv[0]) ? argv[0] : "ms0:/PSP/GAME/SNGEXticle/";
	_AppDir = _AppDir.substr(0, _AppDir.find_last_of('/') + 1);
	if (_AppDir.empty()) _AppDir = "ms0:/PSP/GAME/SNGEXticle/";

	_LoadSettings();
	const char *pNotice = _CheckMediaEngine();
	PspMeSetBootGuard(_MeBootGuard);
	PspVideoInit();
	_InitCore();
	PspMeAudioInit(&_Snes, FALSE);
	PspVideoSetGpuPalette(_Settings.bGpuPalette);
	// _LoadRom selects the engine once the console is known.

	if (_FileExists(_AppDir + "BENCH.TXT"))
	{
		_RunBenchmark(_AppDir + "BENCH.TXT");
	} else
	{
		_bAudioReady = PspSoundInit();
		if (!_bAudioReady) _MessageBox("Audio unavailable. Continuing without sound.", COLOR_BAD);
		if (pNotice) _MessageBox(pNotice, COLOR_HILITE);
		while (!_bRomLoaded && !_bExitRequested)
		{
			GbModelE eModel;
			Int32 iZipIndex = -1;
			std::string Error, Path = _BrowseForRom(&eModel, &iZipIndex);
			if (!Path.empty() && !_LoadRom(Path, eModel, &Error, iZipIndex)) _MessageBox(Error.c_str(), COLOR_BAD);
		}
		_SaveSettings();
		if (_bRomLoaded) _RunGame();
		_WriteSram(FALSE);
		_SaveSettings();
		PspSoundShutdown();
	}

	PspMeAudioShutdown();
	PspVideoShutdown();
	sceKernelExitGame();
	return 0;
}
