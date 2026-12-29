//
// SNGEXticle for PS2
//
// SNGEXTICLE.ELF holds everything the port needs. Put it into a folder of a USB drive with the folder
// ROMS next to it: ROMS/SNES (.sfc/.smc/.swc/.fig/.zip), ROMS/GB (.gb/.zip) and ROMS/GBC (.gbc/.zip).
// Any other folder works too. Battery saves and save states are written to the SAVES folder; settings
// to SETTINGS.TXT.
//
// Choosing a ROM: L1 / R1 = SNES, Game Boy or Game Boy Color    Cross = open
//                 Square = open a Game Boy game on a Super Game Boy
//
// Controls (SNES layout):  D-pad / left stick = D-pad    Cross = B    Circle = A
//                          Square = Y   Triangle = X  L1 / R1 = L / R
//                          Start / Select = Start / Select
//                          L2 + R2 = menu
//           (Game Boy)     Circle / Triangle = A    Cross / Square = B
// The controller in port 2 is the second player.
//
// Benchmark mode: if BENCH.TXT exists next to the ELF, each line
//     <rom path> <frames> [--hash] [--nodraw] [--sgb] [--gbc] [--shot N] [--input A-B:BUTTONS]...
// is run as fast as possible (no audio, no frame limit), and the results are printed and written to
// BENCH_RESULT.TXT. --hash prints a hash of every frame in the same form as the desktop snheadless
// runner, so the two can be compared.
//

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <kernel.h>
#include <string>
#include <vector>
#include <algorithm>
#include "types.h"
#include "dataio.h"
#include "ziprom.h"
#include "rendersurface.h"
#include "snes.h"
#include "snrom.h"
#include "gb.h"
#include "gbrom.h"
extern "C" {
#include "sncpu_c.h"
#include "snspc_c.h"
}
#include "snppucolor.h"
#include "ps2sys.h"
#include "ps2input.h"
#include "ps2video.h"
#include "ps2sound.h"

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

// both triggers together. (L1 and R1 are the L and R buttons of the SNES)
#define MENU_COMBO	(PS2BTN_L2 | PS2BTN_R2)

// menu colours
#define COLOR_TEXT		PS2RGB(220, 220, 220)
#define COLOR_DIM		PS2RGB(120, 120, 130)
#define COLOR_HILITE	PS2RGB(255, 210,  80)
#define COLOR_TITLE		PS2RGB(120, 180, 255)
#define COLOR_PANEL		PS2RGB( 16,  20,  40)
#define COLOR_GOOD		PS2RGB(120, 230, 120)
#define COLOR_BAD		PS2RGB(255, 100, 100)

//
// settings
//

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
	int		iMode;			// Ps2ModeE; -1: as the console's region has it
	int		iScale;			// Ps2ScaleE
	int		bFilter;
	int		iFrameSkip;		// -1 = auto, 0..5 fixed
	int		bSound;
	int		bShowFps;
	int		bVsync;
	int		bAnalog;		// left stick drives the d-pad
	int		iSlot;
	char	Dir[SYSTEM_NUM][256];	// the rom browser's folders
	int		iSystem;		// ... and page
	int		iGbColors;		// Game Boy shades: 0..GBCOLORS_NUM-1
	int		bSgbBorder;		// show the Super Game Boy's border
	int		iGbcPalette;	// Game Boy Color: the colours for games that have none
	int		bGbcScreen;		// ... and colours as on its screen, for games that have their own
};

#define GBCOLORS_NUM	3

static const char *_GbColorNames[GBCOLORS_NUM] = {"grey", "green", "warm"};
static const Uint32 _GbColors[GBCOLORS_NUM][4] =
{
	{0xFFFFFF, 0xAAAAAA, 0x555555, 0x000000},
	{0xD2E08C, 0x93B457, 0x47783C, 0x14331E},
	{0xF4E8CC, 0xC2A982, 0x75604A, 0x261C18},
};

static SettingsT _Settings =
{
	-1, PS2SCALE_FIT, 1, -1, 1, 0, 1, 1, 0, {"", "", ""}, SYSTEM_SNES, 0, 1, 0, 1
};

static std::string _AppDir;			// folder of the ELF, with a trailing slash
static std::string _DataDir;		// ... and of saves and settings
static Bool _bExitRequested;

//
// helpers
//

static std::string _BaseName(const std::string &Path)
{
	size_t uSlash = Path.find_last_of("/:");
	std::string Name = (uSlash == std::string::npos) ? Path : Path.substr(uSlash + 1);
	size_t uDot = Name.find_last_of('.');
	if (uDot != std::string::npos) Name.erase(uDot);
	return Name;
}

static Bool _IsMemoryCard(const std::string &Dir)
{
	return Dir.compare(0, 2, "mc") == 0 && Dir.size() > 3 && Dir[3] == ':';
}

//
// settings file (key=value lines)
//

static const char *_DirKeys[SYSTEM_NUM] = {"dirsnes", "dirgb", "dirgbc"};

// the settings that are plain numbers
struct SettingT
{
	const char	*pName;
	int			*pValue;
	int			iMin, iMax;
};

static const SettingT _SettingList[] =
{
	{"video",		&_Settings.iMode,		-1, PS2MODE_NUM - 1},
	{"scale",		&_Settings.iScale,		0, PS2SCALE_NUM - 1},
	{"filter",		&_Settings.bFilter,		0, 1},
	{"frameskip",	&_Settings.iFrameSkip,	-1, 5},
	{"sound",		&_Settings.bSound,		0, 1},
	{"showfps",		&_Settings.bShowFps,	0, 1},
	{"vsync",		&_Settings.bVsync,		0, 1},
	{"analog",		&_Settings.bAnalog,		0, 1},
	{"slot",		&_Settings.iSlot,		0, 9},
	{"gbcolors",	&_Settings.iGbColors,	0, GBCOLORS_NUM - 1},
	{"sgbborder",	&_Settings.bSgbBorder,	0, 1},
	{"gbcpalette",	&_Settings.iGbcPalette,	0, GBCGB_PALETTES - 1},
	{"gbcscreen",	&_Settings.bGbcScreen,	0, 1},
	{"system",		&_Settings.iSystem,		0, SYSTEM_NUM - 1},
};

#define SETTING_NUM		(sizeof(_SettingList) / sizeof(_SettingList[0]))

static void _LoadSettings()
{
	Uint32 nBytes = 0;
	Uint8 *pFile = Ps2LoadFile((_DataDir + "SETTINGS.TXT").c_str(), &nBytes);
	if (!pFile) return;
	std::string Text((const char *)pFile, nBytes);
	free(pFile);

	size_t uPos = 0;
	while (uPos < Text.size())
	{
		size_t uEnd = Text.find('\n', uPos);
		if (uEnd == std::string::npos) uEnd = Text.size();
		std::string Line = Text.substr(uPos, uEnd - uPos);
		uPos = uEnd + 1;
		if (!Line.empty() && Line[Line.size() - 1] == '\r') Line.erase(Line.size() - 1);
		size_t uEqual = Line.find('=');
		if (uEqual == std::string::npos) continue;
		std::string Key = Line.substr(0, uEqual), Value = Line.substr(uEqual + 1);

		for (size_t i = 0; i < SETTING_NUM; i++)
		{
			int iValue = atoi(Value.c_str());
			if (Key == _SettingList[i].pName && iValue >= _SettingList[i].iMin && iValue <= _SettingList[i].iMax) *_SettingList[i].pValue = iValue;
		}
		for (int i = 0; i < SYSTEM_NUM; i++)
		{
			if (Key == _DirKeys[i]) snprintf(_Settings.Dir[i], sizeof(_Settings.Dir[i]), "%s", Value.c_str());
		}
	}
}

static void _SaveSettings()
{
	std::string Text;
	char Value[16];
	for (size_t i = 0; i < SETTING_NUM; i++)
	{
		snprintf(Value, sizeof(Value), "=%d\n", *_SettingList[i].pValue);
		Text += std::string(_SettingList[i].pName) + Value;
	}
	for (int i = 0; i < SYSTEM_NUM; i++) Text += std::string(_DirKeys[i]) + "=" + _Settings.Dir[i] + "\n";
	Ps2SaveFile((_DataDir + "SETTINGS.TXT").c_str(), Text.data(), (Uint32)Text.size());
}

//
// input
//

static Uint32 _uPrevButtons;

// Reads both controllers. Returns the buttons held now on either; *puPressed gets those newly pressed
// since the last call
static Uint32 _ReadButtons(Uint32 *puPressed, Ps2PadT *pPads = NULL)
{
	Ps2PadT Pads[PS2INPUT_PORTS];
	Uint32 uButtons = 0;
	if (!pPads) pPads = Pads;
	for (int iPort = 0; iPort < PS2INPUT_PORTS; iPort++)
	{
		Ps2InputRead(iPort, &pPads[iPort]);
		uButtons |= pPads[iPort].uButtons;
	}
	if (puPressed) *puPressed = uButtons & ~_uPrevButtons;
	_uPrevButtons = uButtons;
	return uButtons;
}

// menu-style input with key repeat for the d-pad
static Uint32 _ReadMenuButtons()
{
	static Uint32 _uHeldFrames;
	Uint32 uPressed, uHeld;
	const Uint32 uRepeatMask = PS2BTN_UP | PS2BTN_DOWN | PS2BTN_LEFT | PS2BTN_RIGHT | PS2BTN_L1 | PS2BTN_R1;

	uHeld = _ReadButtons(&uPressed);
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

static Uint16 _MapToSnes(const Ps2PadT &Pad)
{
	Uint32 uButtons = Pad.uButtons;
	Uint16 uPad = 0;
	if (uButtons & PS2BTN_UP)       uPad |= PAD_UP;
	if (uButtons & PS2BTN_DOWN)     uPad |= PAD_DOWN;
	if (uButtons & PS2BTN_LEFT)     uPad |= PAD_LEFT;
	if (uButtons & PS2BTN_RIGHT)    uPad |= PAD_RIGHT;
	if (uButtons & PS2BTN_CROSS)    uPad |= PAD_B;
	if (uButtons & PS2BTN_CIRCLE)   uPad |= PAD_A;
	if (uButtons & PS2BTN_SQUARE)   uPad |= PAD_Y;
	if (uButtons & PS2BTN_TRIANGLE) uPad |= PAD_X;
	if (uButtons & PS2BTN_L1) uPad |= PAD_L;
	if (uButtons & PS2BTN_R1) uPad |= PAD_R;
	if (uButtons & PS2BTN_START)    uPad |= PAD_START;
	if (uButtons & PS2BTN_SELECT)   uPad |= PAD_SELECT;

	if (_Settings.bAnalog)
	{
		if (Pad.uLeftX <  64) uPad |= PAD_LEFT;
		if (Pad.uLeftX > 192) uPad |= PAD_RIGHT;
		if (Pad.uLeftY <  64) uPad |= PAD_UP;
		if (Pad.uLeftY > 192) uPad |= PAD_DOWN;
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
static CPs2MixBuffer _MixBuffer;
static SNPPUColorCalibT _ColorCalib = {0.9f, 15.0f, 0.2f};

static Uint8 *_pRomData;
static std::string _RomPath, _RomEntryName, _SramPath;
static std::string _SaveName;		// base name of the game's saves and states
static std::vector<Uint8> _SavedSram;
static Bool _bRomLoaded;
static Bool _bBenchMode;		// battery ram is neither loaded nor saved, so runs are repeatable

static void _InitCore()
{
	SNCPUSetExecuteFunc(SNCPUExecute_C);
	SNSPCSetExecuteFunc(SNSPCExecute_C);
	SNPPUColorCalibrate(&_ColorCalib);

	// render straight into the texture (RGBA8 is the GS's native 32-bit layout)
	_Surface.Set((Uint8 *)Ps2VideoGetTexture(), PS2VIDEO_TEX_W, PS2VIDEO_TEX_H, PS2VIDEO_TEX_W * 4,
		PixelFormatGetByEnum(PIXELFORMAT_RGBA8));
}

static void _WriteSram(Bool bForce)
{
	Int32 nBytes = _bRomLoaded ? _pSystem->GetSRAMBytes() : 0;
	if (nBytes <= 0 || _bBenchMode) return;
	if (bForce || _SavedSram.size() != (size_t)nBytes || memcmp(&_SavedSram[0], _pSystem->GetSRAMData(), nBytes) != 0)
	{
		_SavedSram.assign(_pSystem->GetSRAMData(), _pSystem->GetSRAMData() + nBytes);
		Ps2SaveFile(_SramPath.c_str(), &_SavedSram[0], nBytes);
	}
}

static std::string _SaveDir()
{
	std::string Dir = _DataDir + "SAVES";
	Ps2MakeDir(Dir.c_str());
	return Dir + "/";
}

// The name of a game's saves. Names on a memory card have at most 31 characters: a long one is cut, and
// gets a number made from all of it, so that games with similar names do not share their saves
static std::string _MakeSaveName(const std::string &Name)
{
	if (!_IsMemoryCard(_DataDir) || Name.size() <= 27) return Name;
	Uint32 uHash = 2166136261u;
	char Number[12];
	for (size_t i = 0; i < Name.size(); i++) uHash = (uHash ^ (Uint8)Name[i]) * 16777619u;
	snprintf(Number, sizeof(Number), "~%08x", (unsigned)uHash);
	return Name.substr(0, 18) + Number;
}

// the part of the output that is shown: a Super Game Boy's border only if there is one, but always the
// whole picture of a program on its SNES
static void _UpdateView()
{
	if (_bGb && !(_Settings.bSgbBorder && _Gb.HasSgbBorder()) && !_Gb.IsSnesPicture())
		Ps2VideoSetSource(GB_FRAME_X, GB_FRAME_Y, GB_SCREEN_WIDTH, GB_SCREEN_HEIGHT);
	else
		Ps2VideoSetSource(0, 0, 256, SCREEN_LINES);
}

static void _ApplyGbColors()
{
	// (the same colours in every benchmark)
	_Gb.SetShades(_GbColors[_bBenchMode ? 0 : _Settings.iGbColors]);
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

	pData = Ps2LoadFile(Path.c_str(), &nBytes);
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
	// some games refuse to run on anything but a Color
	if (bGb && !_bBenchMode && _GbRom.IsColorOnly()) eModel = GBMODEL_GBC;
	if (!_Gb.SetModel(bGb ? eModel : GBMODEL_GB))
	{
		*pError = "Out of memory";
		_bRomLoaded = FALSE;
		return FALSE;
	}
	_ApplyGbColors();
	_pSystem->Reset();
	_UpdateView();
	_RomPath = Path;
	_RomEntryName = ZipEntryName;
	// an archive with several games: each has its own saves
	_SaveName = _MakeSaveName(_BaseName(nZipRoms > 1 ? std::string(ZipEntryName) : Path));
	_SramPath = _SaveDir() + _SaveName + (bGb ? ".sav" : ".srm");
	_bRomLoaded = TRUE;

	Int32 nSramBytes = _pSystem->GetSRAMBytes();
	_SavedSram.clear();
	if (nSramBytes > 0)
	{
		Uint32 nFileBytes = 0;
		Uint8 *pSram = _bBenchMode ? NULL : Ps2LoadFile(_SramPath.c_str(), &nFileBytes);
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
	return Ps2SaveFile(_StatePath(iSlot).c_str(), &State[0], (Uint32)State.size());
}

static Bool _LoadState(int iSlot)
{
	Uint32 nBytes = 0;
	Uint8 *pState = Ps2LoadFile(_StatePath(iSlot).c_str(), &nBytes);
	Bool bOk = FALSE;
	if (pState && _bGb && _Gb.IsStateSizeValid((Int32)nBytes))
	{
		_Gb.RestoreState(pState, (Int32)nBytes);
		bOk = TRUE;
	} else
	if (pState && !_bGb && _Snes.IsStateSizeValid((Int32)nBytes))
	{
		_Snes.RestoreState(pState, (Int32)nBytes);
		bOk = TRUE;
	}
	free(pState);
	return bOk;
}

//
// ui drawing helpers
//
// A television cuts off the edges of the picture: everything stays inside of UI_X..UI_X + UI_W
//

#define UI_X		40
#define UI_W		560
#define UI_RIGHT	(UI_X + UI_W)
#define UI_ROW		17

static void _TextRight(Int32 iX, Int32 iY, Uint32 uColor, const char *pText)
{
	Ps2VideoText(iX - Ps2VideoTextWidth(pText), iY, uColor, pText);
}

static void _TextCenter(Int32 iX, Int32 iY, Uint32 uColor, const char *pText)
{
	Ps2VideoText(iX - Ps2VideoTextWidth(pText) / 2, iY, uColor, pText);
}

static void _DrawBox(Int32 iX, Int32 iY, Int32 iW, Int32 iH, Uint32 uLineColor)
{
	Ps2VideoFillRect(iX, iY, iW, iH, COLOR_PANEL);
	Ps2VideoFillRect(iX, iY, iW, 2, uLineColor);
	Ps2VideoFillRect(iX, iY + iH - 2, iW, 2, uLineColor);
}

static void _BeginUiFrame(Bool bGameBehind)
{
	Ps2VideoClear(0);
	if (bGameBehind && _bRomLoaded)
	{
		_UpdateView();
		Ps2VideoDrawPicture((Ps2ScaleE)_Settings.iScale, _Settings.bFilter, TRUE);
	}
}

static void _EndUiFrame()
{
	Ps2VideoFlip(TRUE);
}

// a line of text for something that takes a moment
static void _DrawNotice(const char *pText)
{
	_BeginUiFrame(FALSE);
	_TextCenter(PS2VIDEO_W / 2, PS2VIDEO_H / 2 - 8, COLOR_TITLE, pText);
	_EndUiFrame();
}

static void _MessageBox(const char *pText, Uint32 uColor)
{
	// shown until a button is pressed
	_ReadButtons(NULL);
	for (;;)
	{
		Uint32 uPressed = _ReadMenuButtons();
		_BeginUiFrame(TRUE);
		_DrawBox(80, 180, 480, 80, uColor);
		_TextCenter(320, 198, uColor, pText);
		_TextCenter(320, 228, COLOR_DIM, "Press any button");
		_EndUiFrame();
		if (uPressed) break;
	}
}

static Ps2ModeE _GetMode()
{
	return (_Settings.iMode < 0) ? Ps2VideoDefaultMode() : (Ps2ModeE)_Settings.iMode;
}

// Tries another video mode. A television that cannot show it stays dark: without an answer the old mode
// comes back
static void _ChangeMode(int iMode)
{
	Ps2ModeE eOld = _GetMode();
	Uint64 uEnd;

	Ps2VideoSetMode((Ps2ModeE)iMode);
	_ReadButtons(NULL);
	uEnd = Ps2TimeUs() + 10000000;
	while (Ps2TimeUs() < uEnd)
	{
		char Text[64];
		Uint32 uPressed = _ReadMenuButtons();
		if (uPressed & PS2BTN_CROSS)
		{
			_Settings.iMode = iMode;
			return;
		}
		if (uPressed & PS2BTN_CIRCLE) break;
		snprintf(Text, sizeof(Text), "X:keep  O:back  (%d)", (int)((uEnd - Ps2TimeUs()) / 1000000) + 1);
		_BeginUiFrame(TRUE);
		_DrawBox(80, 180, 480, 80, COLOR_TITLE);
		_TextCenter(320, 198, COLOR_TEXT, "Can you read this?");
		_TextCenter(320, 228, COLOR_HILITE, Text);
		_EndUiFrame();
	}
	Ps2VideoSetMode(eOld);
}

//
// rom browser
//

static Bool _EntryLess(const Ps2DirEntryT &A, const Ps2DirEntryT &B)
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

// "mass0:/" or "host:". The folder above it, "", is the list of the drives
static Bool _IsDeviceRoot(const std::string &Dir)
{
	size_t uColon = Dir.find(':');
	return uColon == std::string::npos || uColon + 2 >= Dir.size();
}

static void _ReadDir(const std::string &Dir, int iSystem, std::vector<Ps2DirEntryT> *pEntries)
{
	std::vector<Ps2DirEntryT> All;
	Ps2DirEntryT E;

	pEntries->clear();
	if (Dir.empty())
	{
		static const char *_Devices[] = {"mass0:", "mass1:", "mass2:", "mass3:", "mass4:", "mc0:", "mc1:"};
		for (size_t i = 0; i < sizeof(_Devices) / sizeof(_Devices[0]); i++)
		{
			E.Name = _Devices[i];
			E.bDir = TRUE;
			if (Ps2ReadDir((E.Name + "/").c_str(), &All)) pEntries->push_back(E);
		}
		return;
	}
	E.Name = "..";
	E.bDir = TRUE;
	pEntries->push_back(E);

	Ps2ReadDir(Dir.c_str(), &All);
	for (size_t i = 0; i < All.size(); i++)
	{
		if (All[i].bDir || _IsRomFile(All[i].Name.c_str(), iSystem)) pEntries->push_back(All[i]);
	}
	std::sort(pEntries->begin() + 1, pEntries->end(), _EntryLess);
}

static std::string _ParentDir(const std::string &Dir)
{
	// "mass0:/a/b/" -> "mass0:/a/" -> "mass0:/" -> ""
	if (_IsDeviceRoot(Dir)) return "";
	size_t uSlash = Dir.find_last_of('/', Dir.size() - 2);
	if (uSlash == std::string::npos) return Dir.substr(0, Dir.find(':') + 1);
	return Dir.substr(0, uSlash + 1);
}

static const char *_SystemNames[SYSTEM_NUM] = {"SNES", "Game Boy", "Game Boy Color"};

// The folder ROMS: next to the ELF. An ELF on a memory card or disc has it on a USB drive
static std::string _RomsDir()
{
	std::vector<Ps2DirEntryT> Entries;
	if (_IsMemoryCard(_DataDir))
	{
		static const char *_Places[] = {"mass0:/ROMS", "mass0:/SNGEXticle/ROMS", "mass1:/ROMS", "mass1:/SNGEXticle/ROMS"};
		for (size_t i = 0; i < sizeof(_Places) / sizeof(_Places[0]); i++)
		{
			if (Ps2ReadDir(_Places[i], &Entries)) return _Places[i];
		}
	}
	return _AppDir + "ROMS";
}

static std::string _SystemDir(int iSystem)
{
	static const char *_Dirs[SYSTEM_NUM] = {"SNES", "GB", "GBC"};
	return _RomsDir() + "/" + _Dirs[iSystem] + "/";
}

// makes the folders if they are not there. (Not on a memory card: there is no room for games on it)
static void _MakeRomDirs()
{
	std::string Dir = _RomsDir();
	std::vector<Ps2DirEntryT> Entries;
	if (_IsMemoryCard(Dir)) return;
	if (!Ps2ReadDir(Dir.c_str(), &Entries)) Ps2MakeDir(Dir.c_str());
	for (int i = 0; i < SYSTEM_NUM; i++)
	{
		std::string System = _SystemDir(i);
		System.erase(System.size() - 1);
		if (!Ps2ReadDir(System.c_str(), &Entries)) Ps2MakeDir(System.c_str());
	}
}

// a page of the browser: the folder used last, or the system's own if there is nothing in it
static std::string _OpenPage(int iSystem, std::vector<Ps2DirEntryT> *pEntries)
{
	std::string Dir = _Settings.Dir[iSystem];
	if (!Dir.empty())
	{
		if (Dir[Dir.size() - 1] != '/' && Dir[Dir.size() - 1] != ':') Dir += '/';
		_ReadDir(Dir, iSystem, pEntries);
		if (!pEntries->empty() && !(pEntries->size() == 1 && (*pEntries)[0].Name == "..")) return Dir;
	}
	Dir = _SystemDir(iSystem);
	_ReadDir(Dir, iSystem, pEntries);
	return Dir;
}

// where the cursor starts: after the entry for the parent folder
static int _FirstEntry(const std::vector<Ps2DirEntryT> &Entries)
{
	return (Entries.size() > 1 && Entries[0].Name == "..") ? 1 : 0;
}

// Opens a picker when a ZIP archive holds more than one supported ROM.
// Returns TRUE with *piZipIndex set if a ROM should be loaded, or FALSE if cancelled/failed.
static Bool _ChooseZipEntry(const std::string &ZipPath, int iSystem, GbModelE *peModel, Int32 *piZipIndex, std::string *pError)
{
	Uint32 nBytes = 0;
	Uint8 *pData = Ps2LoadFile(ZipPath.c_str(), &nBytes);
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
	const int nVisible = 18;
	std::string ArchiveLabel = _BaseName(ZipPath) + ".zip";
	if (ArchiveLabel.size() > 50) ArchiveLabel = ArchiveLabel.substr(0, 47) + "...";

	_ReadButtons(NULL);
	for (;;)
	{
		Uint32 uPressed = _ReadMenuButtons();
		Uint32 uOpen = PS2BTN_CROSS | PS2BTN_START | ((iSystem == SYSTEM_GB) ? PS2BTN_SQUARE : 0);

		if (uPressed & PS2BTN_UP)    iSel--;
		if (uPressed & PS2BTN_DOWN)  iSel++;
		if (uPressed & PS2BTN_LEFT)  iSel -= nVisible;
		if (uPressed & PS2BTN_RIGHT) iSel += nVisible;
		if (iSel >= (int)nShown) iSel = (int)nShown - 1;
		if (iSel < 0) iSel = 0;

		if (uPressed & uOpen)
		{
			Bool bGbEntry = GbRom::IsGbFileName(Entries[iSel].Name);
			*piZipIndex = (Int32)Entries[iSel].uIndex;
			if (uPressed & PS2BTN_SQUARE) *peModel = GBMODEL_SGB;
			else if (iSystem == SYSTEM_GBC || (bGbEntry && *peModel == GBMODEL_GBC)) *peModel = GBMODEL_GBC;
			return TRUE;
		}
		if (uPressed & (PS2BTN_CIRCLE | PS2BTN_TRIANGLE))
		{
			pError->clear();
			return FALSE;
		}

		if (iSel < iTop) iTop = iSel;
		if (iSel >= iTop + nVisible) iTop = iSel - nVisible + 1;

		_BeginUiFrame(FALSE);
		_DrawBox(UI_X - 8, 24, UI_W + 16, 26, COLOR_PANEL);
		Ps2VideoFillRect(UI_X - 8, 48, UI_W + 16, 2, COLOR_HILITE);
		Ps2VideoText(UI_X, 29, COLOR_HILITE, "ZIP Archive");
		_TextRight(UI_RIGHT, 29, COLOR_TITLE, ArchiveLabel.c_str());

		char Info[64];
		if (nTotal > nShown) snprintf(Info, sizeof(Info), "%u of %u ROMs shown", (unsigned)nShown, (unsigned)nTotal);
		else snprintf(Info, sizeof(Info), "%u ROMs in archive", (unsigned)nShown);
		Ps2VideoText(UI_X, 56, COLOR_DIM, Info);

		for (int i = 0; i < nVisible && iTop + i < (int)nShown; i++)
		{
			const ZipRomEntryT &E = Entries[iTop + i];
			Int32 iY = 82 + i * UI_ROW;
			char SizeStr[16];
			snprintf(SizeStr, sizeof(SizeStr), "%u KB", (unsigned)((E.uUncompBytes + 1023u) / 1024u));
			std::string Label = E.Name;
			size_t uSlash = Label.find_last_of("/\\");
			if (uSlash != std::string::npos) Label = Label.substr(uSlash + 1);
			if (Label.size() > 56) Label = Label.substr(0, 53) + "...";
			if (iTop + i == iSel) Ps2VideoText(UI_X, iY, COLOR_HILITE, ">");
			Ps2VideoText(UI_X + 16, iY, (iTop + i == iSel) ? COLOR_HILITE : COLOR_TEXT, Label.c_str());
			_TextRight(UI_RIGHT, iY, COLOR_DIM, SizeStr);
		}
		Ps2VideoText(UI_X, 402, COLOR_DIM, (iSystem == SYSTEM_GB) ? "X:open  SQUARE:Super Game Boy  O:back" : "X:open  O:back");
		_EndUiFrame();
	}
}

// Returns the chosen rom path, or an empty string if cancelled (only possible when a game is loaded).
// *peModel: the console for a Game Boy game; *piZipIndex: >= 0 if picked from a ZIP archive
static std::string _BrowseForRom(GbModelE *peModel, Int32 *piZipIndex)
{
	std::vector<Ps2DirEntryT> Entries;
	std::string Dir;
	int iSel = 0, iTop = 0, i;
	const int nVisible = 18;

	*peModel = GBMODEL_GB;
	*piZipIndex = -1;
	_MakeRomDirs();
	Dir = _OpenPage(_Settings.iSystem, &Entries);
	iSel = _FirstEntry(Entries);

	_ReadButtons(NULL);
	for (;;)
	{
		Uint32 uPressed = _ReadMenuButtons();
		int nEntries = (int)Entries.size();
		int iSystem = _Settings.iSystem;
		Uint32 uOpen = PS2BTN_CROSS | PS2BTN_START | ((iSystem == SYSTEM_GB) ? PS2BTN_SQUARE : 0);

		if (uPressed & (PS2BTN_L1 | PS2BTN_R1))
		{
			_Settings.iSystem = (iSystem + ((uPressed & PS2BTN_R1) ? 1 : SYSTEM_NUM - 1)) % SYSTEM_NUM;
			Dir = _OpenPage(_Settings.iSystem, &Entries);
			iSel = _FirstEntry(Entries);
			iTop = 0;
			continue;
		}
		if (uPressed & PS2BTN_UP)       iSel--;
		if (uPressed & PS2BTN_DOWN)     iSel++;
		if (uPressed & PS2BTN_LEFT)     iSel -= nVisible;
		if (uPressed & PS2BTN_RIGHT)    iSel += nVisible;
		if (iSel >= nEntries) iSel = nEntries - 1;
		if (iSel < 0) iSel = 0;

		if ((uPressed & uOpen) && nEntries > 0)
		{
			const Ps2DirEntryT &E = Entries[iSel];
			if (!E.bDir)
			{
				std::string Chosen = Dir + E.Name;
				*peModel = (iSystem == SYSTEM_GBC) ? GBMODEL_GBC : (uPressed & PS2BTN_SQUARE) ? GBMODEL_SGB : GBMODEL_GB;
				if (ZipIsFileName(E.Name.c_str()))
				{
					std::string ZipError;
					if (!_ChooseZipEntry(Chosen, iSystem, peModel, piZipIndex, &ZipError))
					{
						if (!ZipError.empty()) _MessageBox(ZipError.c_str(), COLOR_BAD);
						_ReadButtons(NULL);
						continue;
					}
				}
				return Chosen;
			}
			if (E.Name == "..") Dir = _ParentDir(Dir);
			else Dir += E.Name + "/";
		} else
		if ((uPressed & PS2BTN_TRIANGLE) && !Dir.empty())
		{
			Dir = _ParentDir(Dir);
		} else
		{
			if ((uPressed & PS2BTN_CIRCLE) && _bRomLoaded) return "";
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
		Ps2VideoText(UI_X - 8, 29, COLOR_DIM, "L1");
		_TextRight(UI_RIGHT + 8, 29, COLOR_DIM, "R1");
		for (i = 0; i < SYSTEM_NUM; i++)
		{
			// three pages, side by side
			Int32 iX = 60 + i * 175;
			if (i == iSystem) Ps2VideoFillRect(iX, 24, 169, 24, COLOR_PANEL);
			Ps2VideoFillRect(iX, 48, 169, 2, (i == iSystem) ? COLOR_HILITE : COLOR_DIM);
			_TextCenter(iX + 84, 29, (i == iSystem) ? COLOR_HILITE : COLOR_DIM, _SystemNames[i]);
		}
		{
			std::string Label = Dir.empty() ? "Drives" : Dir;
			if (Label.size() > 70) Label = "..." + Label.substr(Label.size() - 67);
			Ps2VideoText(UI_X, 56, COLOR_DIM, Label.c_str());
		}
		for (i = 0; i < nVisible && iTop + i < nEntries; i++)
		{
			const Ps2DirEntryT &E = Entries[iTop + i];
			Int32 iY = 82 + i * UI_ROW;
			Bool bZip = !E.bDir && ZipIsFileName(E.Name.c_str());
			std::string Label = E.bDir ? "[" + E.Name + "]" : bZip ? "[ZIP] " + E.Name : E.Name;
			if (Label.size() > 68) Label = Label.substr(0, 65) + "...";
			Uint32 uColor = (iTop + i == iSel) ? COLOR_HILITE : (E.bDir ? COLOR_TITLE : (bZip ? COLOR_GOOD : COLOR_TEXT));
			if (iTop + i == iSel) Ps2VideoText(UI_X, iY, COLOR_HILITE, ">");
			Ps2VideoText(UI_X + 16, iY, uColor, Label.c_str());
		}
		if (nEntries == 0 || (nEntries == 1 && Entries[0].Name == ".."))
		{
			char Text[80];
			if (Dir.empty()) snprintf(Text, sizeof(Text), "No drives found");
			else snprintf(Text, sizeof(Text), "Put your %s ROMs (.zip ok) into this folder", _SystemNames[iSystem]);
			Ps2VideoText(UI_X + 16, 116, COLOR_DIM, Text);
		}
		{
			std::string Help = (iSystem == SYSTEM_GB) ? "X:Game Boy  SQUARE:Super Game Boy" : "X:open";
			Help += "  TRIANGLE:up";
			if (_bRomLoaded) Help += "  O:back";
			Ps2VideoText(UI_X, 402, COLOR_DIM, Help.c_str());
		}
		_EndUiFrame();
	}
}

//
// in-game menu
//

enum MenuItemE
{
	MENU_RESUME,
	MENU_SAVESTATE,
	MENU_LOADSTATE,
	MENU_SLOT,
	MENU_SCALE,
	MENU_FILTER,
	MENU_FRAMESKIP,
	MENU_MODE,
	MENU_SOUND,
	MENU_SHOWFPS,
	MENU_VSYNC,
	MENU_ANALOG,
	MENU_SGBBORDER,
	MENU_GBCOLORS,
	MENU_RESET,
	MENU_LOADROM,
	MENU_EXIT,

	MENU_NUM
};

static const char *_ScaleNames[PS2SCALE_NUM] = {"Fit (4:3 screen)", "Full screen", "Sharp (whole pixels)", "Fit (16:9 screen)"};

// some items are only for the Game Boy
static Bool _IsMenuItemShown(int iItem)
{
	if (iItem == MENU_SGBBORDER) return _bGb && _Gb.IsSgb();
	if (iItem == MENU_GBCOLORS) return _bGb;
	return TRUE;
}

// loads a rom from the browser. Returns FALSE if nothing was chosen or it cannot be loaded
static Bool _ChooseRom()
{
	GbModelE eModel;
	Int32 iZipIndex = -1;
	std::string Error, Path = _BrowseForRom(&eModel, &iZipIndex);
	if (Path.empty()) return FALSE;
	_DrawNotice("Loading...");
	if (_LoadRom(Path, eModel, &Error, iZipIndex)) return TRUE;
	_MessageBox(Error.c_str(), COLOR_BAD);
	return FALSE;
}

// returns FALSE if the user chose to exit
static Bool _RunMenu()
{
	static int _iSel;
	char Line[96];
	const char *pStatus = NULL;
	int iStateSlot = -1;			// the slot that bHaveState is for
	Bool bHaveState = FALSE;
	Uint32 uStatusColor = COLOR_GOOD;

	Ps2SoundSetEnabled(FALSE);
	_WriteSram(FALSE);

	while (!_IsMenuItemShown(_iSel)) _iSel--;		// (the game may be another one now)
	_ReadButtons(NULL);
	while (!_bExitRequested)
	{
		Uint32 uPressed = _ReadMenuButtons();
		int iDelta = 0;

		// (looking for a file on a USB drive takes too long to do it in every frame)
		if (iStateSlot != _Settings.iSlot)
		{
			iStateSlot = _Settings.iSlot;
			bHaveState = Ps2FileExists(_StatePath(iStateSlot).c_str());
		}

		if (uPressed & PS2BTN_UP)    do _iSel = (_iSel + MENU_NUM - 1) % MENU_NUM; while (!_IsMenuItemShown(_iSel));
		if (uPressed & PS2BTN_DOWN)  do _iSel = (_iSel + 1) % MENU_NUM; while (!_IsMenuItemShown(_iSel));
		if (uPressed & PS2BTN_LEFT)  iDelta = -1;
		if (uPressed & PS2BTN_RIGHT) iDelta = 1;
		if (uPressed & PS2BTN_CROSS) iDelta = 2;		// "activate" (or step forward for options)
		if (uPressed & (PS2BTN_CIRCLE | PS2BTN_SELECT)) break;

		if (iDelta)
		{
			int iStep = (iDelta < 0) ? -1 : 1;
			pStatus = NULL;
			switch (_iSel)
			{
			case MENU_RESUME:
				if (iDelta == 2) goto done;
				break;
			case MENU_SAVESTATE:
				if (iDelta == 2)
				{
					Bool bOk = _SaveState(_Settings.iSlot);
					pStatus = bOk ? "State saved" : "Could not save the state";
					uStatusColor = bOk ? COLOR_GOOD : COLOR_BAD;
					iStateSlot = -1;
				}
				break;
			case MENU_LOADSTATE:
				if (iDelta == 2)
				{
					if (_LoadState(_Settings.iSlot)) goto done;
					pStatus = "No state in this slot";
					uStatusColor = COLOR_BAD;
				}
				break;
			case MENU_SLOT:
				_Settings.iSlot = (_Settings.iSlot + 10 + iStep) % 10;
				break;
			case MENU_SCALE:
				_Settings.iScale = (_Settings.iScale + PS2SCALE_NUM + iStep) % PS2SCALE_NUM;
				break;
			case MENU_FILTER:
				_Settings.bFilter = !_Settings.bFilter;
				break;
			case MENU_FRAMESKIP:
				_Settings.iFrameSkip += iStep;
				if (_Settings.iFrameSkip > 5) _Settings.iFrameSkip = -1;
				if (_Settings.iFrameSkip < -1) _Settings.iFrameSkip = 5;
				break;
			case MENU_MODE:
				_ChangeMode((_GetMode() + PS2MODE_NUM + iStep) % PS2MODE_NUM);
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
			case MENU_SGBBORDER:
				_Settings.bSgbBorder = !_Settings.bSgbBorder;
				_Gb.Present(&_Surface);
				Ps2VideoUpload();
				break;
			case MENU_GBCOLORS:
				if (_Gb.HasColors()) _Settings.bGbcScreen = !_Settings.bGbcScreen;
				else if (_Gb.IsCgb()) _Settings.iGbcPalette = (_Settings.iGbcPalette + GBCGB_PALETTES + iStep) % GBCGB_PALETTES;
				else _Settings.iGbColors = (_Settings.iGbColors + GBCOLORS_NUM + iStep) % GBCOLORS_NUM;
				_ApplyGbColors();
				_Gb.Present(&_Surface);
				Ps2VideoUpload();
				break;
			case MENU_RESET:
				if (iDelta == 2)
				{
					_pSystem->SoftReset();
					goto done;
				}
				break;
			case MENU_LOADROM:
				if (iDelta == 2)
				{
					if (_ChooseRom()) goto done;
					// a rom that failed to load has replaced the old game: keep browsing until one loads
					if (!_bRomLoaded)
					{
						while (!_ChooseRom()) {}
						goto done;
					}
					_ReadButtons(NULL);
				}
				break;
			case MENU_EXIT:
				if (iDelta == 2) _bExitRequested = TRUE;
				break;
			}
		}

		_BeginUiFrame(TRUE);
		_DrawBox(60, 24, 520, 400, COLOR_TITLE);
		Ps2VideoText(80, 34, COLOR_TITLE, "SNGEXticle");
		Ps2VideoText(80, 402, COLOR_DIM, "X:select  LEFT/RIGHT:change  O:back");
		{
			const char *pTitle = _pRom->GetRomTitle();
			if (pTitle && pTitle[0]) snprintf(Line, sizeof(Line), "%.21s", pTitle);
			else snprintf(Line, sizeof(Line), "%.21s", _RomEntryName.c_str());
			_TextRight(560, 34, COLOR_DIM, Line);
		}

		Int32 iY = 60;
		for (int i = 0; i < MENU_NUM; i++)
		{
			if (!_IsMenuItemShown(i)) continue;
			if (i == MENU_SCALE || i == MENU_RESET) iY += 8;		// three groups
			Uint32 uColor = (i == _iSel) ? COLOR_HILITE : COLOR_TEXT;
			switch (i)
			{
			case MENU_RESUME:    snprintf(Line, sizeof(Line), "Resume game"); break;
			case MENU_SAVESTATE: snprintf(Line, sizeof(Line), "Save state"); break;
			case MENU_LOADSTATE: snprintf(Line, sizeof(Line), "Load state%s", bHaveState ? "" : "  (empty)"); break;
			case MENU_SLOT:      snprintf(Line, sizeof(Line), "State slot        %d", _Settings.iSlot); break;
			case MENU_SCALE:     snprintf(Line, sizeof(Line), "Screen size       %s", _ScaleNames[_Settings.iScale]); break;
			case MENU_FILTER:    snprintf(Line, sizeof(Line), "Smoothing         %s", _Settings.bFilter ? "on" : "off"); break;
			case MENU_FRAMESKIP:
				if (_Settings.iFrameSkip < 0) snprintf(Line, sizeof(Line), "Frame skip        auto");
				else snprintf(Line, sizeof(Line), "Frame skip        %d", _Settings.iFrameSkip);
				break;
			case MENU_MODE:      snprintf(Line, sizeof(Line), "Video output      %s", Ps2VideoGetModeName(_GetMode())); break;
			case MENU_SOUND:     snprintf(Line, sizeof(Line), "Sound             %s", _Settings.bSound ? "on" : "off"); break;
			case MENU_SHOWFPS:   snprintf(Line, sizeof(Line), "Show FPS          %s", _Settings.bShowFps ? "on" : "off"); break;
			case MENU_VSYNC:     snprintf(Line, sizeof(Line), "Wait for VSync    %s", _Settings.bVsync ? "on" : "off"); break;
			case MENU_ANALOG:    snprintf(Line, sizeof(Line), "Analog as D-pad   %s", _Settings.bAnalog ? "on" : "off"); break;
			case MENU_SGBBORDER: snprintf(Line, sizeof(Line), "SGB border        %s", !_Settings.bSgbBorder ? "off" : (_Gb.HasSgbBorder() ? "on" : "on (this game has none)")); break;
			case MENU_GBCOLORS:
				if (_Gb.HasColors()) snprintf(Line, sizeof(Line), "Colours           %s", _Settings.bGbcScreen ? "as on a Game Boy Color" : "bright");
				else if (_Gb.IsCgb()) snprintf(Line, sizeof(Line), "Game Boy colours  %s", GbSystem::GetPaletteName(_Settings.iGbcPalette));
				else snprintf(Line, sizeof(Line), "Game Boy colours  %s", _GbColorNames[_Settings.iGbColors]);
				break;
			case MENU_RESET:     snprintf(Line, sizeof(Line), "Reset game"); break;
			case MENU_LOADROM:   snprintf(Line, sizeof(Line), "Load another ROM"); break;
			case MENU_EXIT:      snprintf(Line, sizeof(Line), "Exit to the PS2 browser"); break;
			}
			if (i == _iSel) Ps2VideoText(80, iY, COLOR_HILITE, ">");
			Ps2VideoText(96, iY, uColor, Line);
			iY += UI_ROW + 1;
		}
		if (pStatus) _TextCenter(320, 384, uStatusColor, pStatus);
		_EndUiFrame();
	}

done:
	_SaveSettings();
	Ps2SoundSetEnabled(_Settings.bSound);
	_ReadButtons(NULL);
	return !_bExitRequested;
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
	static const FrameRateT _Ntsc = {PS2SOUND_RATE, 60, 16639};		// 60.099 Hz
	static const FrameRateT _Pal  = {PS2SOUND_RATE, 50, 19997};		// 50.007 Hz
	static const FrameRateT _GameBoy = {PS2SOUND_RATE * 70224u, 4194304, GB_FRAMEUS};		// 59.728 Hz
	if (_bGb) return _GameBoy;
	return (_Rom.m_eVideoType == SNROM_VIDEO_PAL) ? _Pal : _Ntsc;
}

static void _RunGame()
{
	FrameRateT Rate = {0, 0, 0};
	Uint64 uNextFrame = Ps2TimeUs();
	Uint64 uFpsStart = uNextFrame;
	Uint32 uSampleFrac = 0;
	Int32 nSkipped = 0, nFpsFrames = 0, nFpsDrawn = 0;
	char FpsText[48] = "";
	Uint32 uFrame = 0;
	Bool bComboHeld = TRUE;		// the menu opens when the triggers are pressed, not while held

	Ps2SoundSetEnabled(_Settings.bSound);

	while (!_bExitRequested)
	{
		Ps2PadT Pads[PS2INPUT_PORTS];
		Emu::SysInputT Input;
		Bool bDraw;
		int i;

		_ReadButtons(NULL, Pads);
		Bool bCombo = FALSE;
		for (i = 0; i < PS2INPUT_PORTS; i++) if ((Pads[i].uButtons & MENU_COMBO) == MENU_COMBO) bCombo = TRUE;
		if (bCombo && !bComboHeld)
		{
			bComboHeld = TRUE;
			if (!_RunMenu()) break;
			uNextFrame = uFpsStart = Ps2TimeUs();
			nFpsFrames = nFpsDrawn = 0;
			continue;
		}
		bComboHeld = bCombo;

		// the frame rate of the game (the menu can load a game for another console or region)
		FrameRateT NewRate = _GetFrameRate();
		if (Rate.uUs != NewRate.uUs)
		{
			Rate = NewRate;
			uSampleFrac = 0;
		}
		// A television that is nearly as fast as the console sets the pace: every picture is shown for
		// the same time. (The game then runs up to a few thousandths slower or faster)
		Uint32 uScreenUs = Ps2VideoPeriodUs();
		Uint32 uOff = (uScreenUs > Rate.uUs) ? (uScreenUs - Rate.uUs) : (Rate.uUs - uScreenUs);
		Bool bLocked = _Settings.bVsync && uOff < Rate.uUs / 50;
		Uint32 uFrameUs = bLocked ? uScreenUs : Rate.uUs;

		for (i = 0; i < EMUSYS_DEVICE_NUM; i++) Input.uPad[i] = EMUSYS_DEVICE_DISCONNECTED;
		Input.uPad[0] = _MapToSnes(Pads[0]);
		if (Pads[1].bConnected && !_bGb) Input.uPad[1] = _MapToSnes(Pads[1]);

		// decide whether to draw this frame
		Uint64 uNow = Ps2TimeUs();
		if (_Settings.iFrameSkip < 0)
		{
			// auto: skip drawing while behind schedule, but draw at least every 6th frame
			bDraw = (uNow <= uNextFrame + uFrameUs / 2) || nSkipped >= 5;
		} else
		{
			bDraw = nSkipped >= _Settings.iFrameSkip;
		}

		// audio samples for this frame, nudged to keep the queue near its target
		uSampleFrac += Rate.uAdd;
		_MixBuffer.m_nFrameSamples = uSampleFrac / Rate.uDiv + Ps2SoundAdjust();
		uSampleFrac %= Rate.uDiv;

		_pSystem->ExecuteFrame(&Input, bDraw ? &_Surface : NULL, &_MixBuffer, Emu::System::MODE_ACCURATENONDETERMINISTIC);
		_MixBuffer.Play();
		uFrame++;
		nFpsFrames++;

		if (bDraw)
		{
			nSkipped = 0;
			nFpsDrawn++;
			_UpdateView();
			Ps2VideoUpload();
			Ps2VideoClear(0);
			Ps2VideoDrawPicture((Ps2ScaleE)_Settings.iScale, _Settings.bFilter, FALSE);
			if (_Settings.bShowFps) Ps2VideoText(UI_X, 24, COLOR_HILITE, FpsText);
			Ps2VideoFlip(_Settings.bVsync);
		} else
		{
			nSkipped++;
		}

		// fps counter, once a second
		uNow = Ps2TimeUs();
		if (uNow - uFpsStart >= 1000000)
		{
			Uint32 uTenths = (Uint32)((Uint64)nFpsFrames * 10000000 / (uNow - uFpsStart));
			snprintf(FpsText, sizeof(FpsText), "%u.%u fps (%d drawn)", (unsigned)(uTenths / 10), (unsigned)(uTenths % 10), (int)nFpsDrawn);
			uFpsStart = uNow;
			nFpsFrames = nFpsDrawn = 0;
		}

		// pace to the console's frame rate
		uNextFrame += uFrameUs;
		if (uNow < uNextFrame)
		{
			// the television has done the waiting if it sets the pace
			if (bLocked && bDraw) uNextFrame = uNow;
			else Ps2DelayUs((Uint32)(uNextFrame - uNow));
		} else
		if (uNow - uNextFrame > uFrameUs * 8)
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
		*puSampleRate = PS2SOUND_RATE;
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

static std::string _BenchText;

static void _BenchOut(const char *pText)
{
	printf("%s", pText);
	_BenchText += pText;
}

static void _RunBenchmark(const std::string &ListFile)
{
	Uint32 nBytes = 0;
	Uint8 *pList = Ps2LoadFile(ListFile.c_str(), &nBytes);
	char Text[256];
	size_t uPos = 0;

	if (!pList) return;
	std::string List((const char *)pList, nBytes);
	free(pList);
	_bBenchMode = TRUE;

	while (uPos < List.size())
	{
		size_t uEnd = List.find('\n', uPos);
		if (uEnd == std::string::npos) uEnd = List.size();
		std::string LineText = List.substr(uPos, uEnd - uPos);
		const char *p = LineText.c_str();
		uPos = uEnd + 1;

		std::vector<std::string> Args;
		std::vector<BenchInputT> Inputs;
		std::vector<int> Shots;
		std::string Error;
		Bool bHash = FALSE, bDraw = TRUE;
		GbModelE eModel = GBMODEL_GB;
		int nFrames = 600;

		// split into words
		while (*p)
		{
			while (*p && isspace((unsigned char)*p)) p++;
			if (!*p) break;
			const char *pStart = p;
			while (*p && !isspace((unsigned char)*p)) p++;
			Args.push_back(std::string(pStart, p - pStart));
		}
		if (Args.empty() || Args[0][0] == '#') continue;
		if (Args.size() > 1) nFrames = atoi(Args[1].c_str());
		for (size_t i = 2; i < Args.size(); i++)
		{
			if (Args[i] == "--hash") bHash = TRUE;
			else if (Args[i] == "--nodraw") bDraw = FALSE;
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
			_BenchOut(Text);
			continue;
		}
		snprintf(Text, sizeof(Text), "title: %.21s\n", _pRom->GetRomTitle() ? _pRom->GetRomTitle() : "?");
		_BenchOut(Text);

		FrameRateT Rate = _GetFrameRate();
		Uint32 uSampleFrac = 0;
		CBenchMixBuffer BenchAudio;
		Uint64 uStart = Ps2TimeUs();

		for (int iFrame = 0; iFrame < nFrames; iFrame++)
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

			_pSystem->ExecuteFrame(&Input, bDraw ? &_Surface : NULL, &BenchAudio, Emu::System::MODE_ACCURATENONDETERMINISTIC);

			const Uint8 *pFrame = (const Uint8 *)Ps2VideoGetTexture();
			Bool bShot = FALSE;
			for (size_t e = 0; e < Shots.size(); e++) if (Shots[e] == iFrame) bShot = TRUE;

			if (bDraw && bHash)
			{
				// same hash as snheadless, which renders B,G,R,A; this frame is R,G,B,A
				Uint64 uHash = 1469598103934665603ULL;
				for (int y = 0; y < SCREEN_LINES; y++)
				{
					const Uint8 *pLine = pFrame + y * PS2VIDEO_TEX_W * 4;
					for (int x = 0; x < 256; x++, pLine += 4)
					{
						uHash = (uHash ^ pLine[2]) * 1099511628211ULL;
						uHash = (uHash ^ pLine[1]) * 1099511628211ULL;
						uHash = (uHash ^ pLine[0]) * 1099511628211ULL;
						uHash = (uHash ^ pLine[3]) * 1099511628211ULL;
					}
				}
				snprintf(Text, sizeof(Text), "frame %d %016llx\n", iFrame, (unsigned long long)uHash);
				_BenchOut(Text);
			}

			if (bDraw && bShot)
			{
				// screenshot as a binary PPM next to the ELF
				char Name[64];
				std::string Shot;
				snprintf(Name, sizeof(Name), "P6 256 %d 255\n", SCREEN_LINES);
				Shot = Name;
				for (int i = 0; i < SCREEN_LINES * 256; i++) Shot.append((const char *)pFrame + i * 4, 3);
				snprintf(Name, sizeof(Name), "SHOT_%05d.PPM", iFrame);
				Ps2SaveFile((_DataDir + Name).c_str(), Shot.data(), (Uint32)Shot.size());
			}

			// show progress every 30 frames (excluded from the timing as far as possible)
			if (bDraw && (iFrame % 30) == 0)
			{
				_UpdateView();
				Ps2VideoUpload();
				Ps2VideoClear(0);
				Ps2VideoDrawPicture(PS2SCALE_FIT, FALSE, FALSE);
				Ps2VideoFlip(FALSE);
			}
		}

		Uint64 uUs = Ps2TimeUs() - uStart;
		Uint32 uHundredths = uUs ? (Uint32)((Uint64)nFrames * 100000000ULL / uUs) : 0;
		snprintf(Text, sizeof(Text), "%d frames in %u.%03us = %u.%02u fps\n", nFrames,
			(unsigned)(uUs / 1000000), (unsigned)((uUs / 1000) % 1000), (unsigned)(uHundredths / 100), (unsigned)(uHundredths % 100));
		_BenchOut(Text);
		if (bHash)
		{
			snprintf(Text, sizeof(Text), "audio %016llx\n", (unsigned long long)BenchAudio.m_uHash);
			_BenchOut(Text);
		}
		Ps2SaveFile((_DataDir + "BENCH_RESULT.TXT").c_str(), _BenchText.data(), (Uint32)_BenchText.size());
	}
}

//
// main
//

static void _WaitForDrive()
{
	_DrawNotice("Looking for the drive...");
}

int main(int argc, char **argv)
{
	Ps2VideoInit();
	_DrawNotice("SNGEXticle");
	Ps2SysInit((argc > 0) ? argv[0] : NULL, &_AppDir, &_DataDir, _WaitForDrive);
	Ps2InputInit();
	Ps2SoundInit();
	_LoadSettings();
	_InitCore();

	if (Ps2FileExists((_AppDir + "BENCH.TXT").c_str()))
	{
		_RunBenchmark(_AppDir + "BENCH.TXT");
		_DrawNotice("Benchmark finished");
		for (;;) SleepThread();
	}

	// START held: the console's own video mode, for a television that cannot show the chosen one
	{
		Uint64 uEnd = Ps2TimeUs() + 500000;		// (a controller needs a moment)
		while (Ps2TimeUs() < uEnd) if (_ReadButtons(NULL) & PS2BTN_START) _Settings.iMode = -1;
	}
	if (_GetMode() != Ps2VideoDefaultMode()) Ps2VideoSetMode(_GetMode());

	while (!_ChooseRom()) {}
	_SaveSettings();
	_RunGame();

	_WriteSram(FALSE);
	Ps2SoundShutdown();
	// back to the browser
	LoadExecPS2("rom0:OSDSYS", 0, NULL);
	return 0;
}
