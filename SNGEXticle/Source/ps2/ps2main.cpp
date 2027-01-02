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
#include "emuoptions.h"
#include "snhackfile.h"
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

// menu colours (slate-blue 4:3 console UI)
#define COLOR_BG		PS2RGB( 10,  14,  24)
#define COLOR_SCRIM		PS2RGB(  6,  10,  22)
#define COLOR_PANEL		PS2RGB( 16,  22,  38)
#define COLOR_HEADER	PS2RGB( 22,  31,  54)
#define COLOR_ROW_SEL	PS2RGB( 36,  56,  94)
#define COLOR_BORDER	PS2RGB( 58,  82, 128)
#define COLOR_TEXT		PS2RGB(228, 232, 240)
#define COLOR_DIM		PS2RGB(132, 144, 168)
#define COLOR_HILITE	PS2RGB(255, 208,  76)
#define COLOR_TITLE		PS2RGB(116, 186, 255)
#define COLOR_GOOD		PS2RGB(118, 226, 148)
#define COLOR_BAD		PS2RGB(255, 108, 108)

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
	int		iGbColors;		// Game Boy shades: 0..GB_SHADES_NUM-1
	int		bSgbBorder;		// show the Super Game Boy's border
	int		iGbcPalette;	// Game Boy Color: the colours for games that have none
	int		bGbcScreen;		// ... and colours as on its screen, for games that have their own
	int		iHacks[EMUOPTIONPAGE_NUM];	// speed hacks (see emuoptions.h)
};

static SettingsT _Settings =
{
	-1, PS2SCALE_FIT, 1, -1, 1, 0, 1, 1, 0, {"", "", ""}, SYSTEM_SNES, 0, 1, 0, 1,
	{SNESHACK_DEFAULT, 0, 0}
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
	{"gbcolors",	&_Settings.iGbColors,	0, GB_SHADES_NUM - 1},
	{"sgbborder",	&_Settings.bSgbBorder,	0, 1},
	{"gbcpalette",	&_Settings.iGbcPalette,	0, GBCGB_PALETTES - 1},
	{"gbcscreen",	&_Settings.bGbcScreen,	0, 1},
	{"hacks_snes",	&_Settings.iHacks[EMUOPTIONPAGE_SNES],	0, 0xFFFF},	// (_SetHacks leaves out what does not exist)
	{"hacks_gb",	&_Settings.iHacks[EMUOPTIONPAGE_GB],	0, 0xFFFF},
	{"hacks_gbc",	&_Settings.iHacks[EMUOPTIONPAGE_GBC],	0, 0xFFFF},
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

static void *_Ps2MsuOpen(const char *pPath, void *pUser) { (void)pUser; return Ps2FileOpenRead(pPath); }
static void _Ps2MsuClose(void *pHandle, void *pUser) { (void)pUser; Ps2FileClose(pHandle); }
static Uint64 _Ps2MsuSize(void *pHandle, void *pUser) { (void)pUser; return Ps2FileSize(pHandle); }
static Bool _Ps2MsuSeek(void *pHandle, Uint64 uOffset, void *pUser) { (void)pUser; return Ps2FileSeek(pHandle, uOffset); }
static Uint32 _Ps2MsuRead(void *pHandle, void *pBuf, Uint32 nBytes, void *pUser) { (void)pUser; return Ps2FileRead(pHandle, pBuf, nBytes); }

static const SNMsu1FileOpsT _Ps2Msu1Ops =
{
	_Ps2MsuOpen, _Ps2MsuClose, _Ps2MsuSize, _Ps2MsuSeek, _Ps2MsuRead, NULL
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
	pText = Ps2LoadFile((_AppDir + "snesadvance.dat").c_str(), &nBytes);
	if (!pText) _pHackFileError = "snesadvance.dat not found";
	else if (!_HackFile.Load((const Char *)pText, nBytes, _Rom.GetData(), _Rom.GetBytes())) _pHackFileError = "No patches for this game";
	free(pText);
}

// gives the loaded game its set of speed hacks
static void _SetHacks(const int *piHacks)
{
	if (_bGb)
	{
		int iPage = _Gb.IsCgb() ? EMUOPTIONPAGE_GBC : EMUOPTIONPAGE_GB;
		_Gb.SetHacks((Uint32)piHacks[iPage] & EmuOptionGetAll(iPage));
		_Snes.SetHacks(SNESHACK_DEFAULT);		// (the Super Game Boy's SNES has none)
	} else
	{
		Uint32 uHacks = (Uint32)piHacks[EMUOPTIONPAGE_SNES] & EmuOptionGetAll(EMUOPTIONPAGE_SNES);
		SNHackFileLevelE eLevel = (uHacks & SNESHACK_PATCHESALL) ? SNHACKFILE_ALL : (uHacks & SNESHACK_PATCHES) ? SNHACKFILE_SAFE : SNHACKFILE_OFF;

		if (eLevel != SNHACKFILE_OFF) _ReadHackFile();
		if (_bHackFileRead) _HackFile.Apply(_Rom.GetData(), eLevel);
		if (!_HackFile.GetMarkers()) uHacks &= ~(SNESHACK_PATCHES | SNESHACK_PATCHESALL);	// (the plain cpu core will do)
		_Snes.SetHacks(uHacks);
	}
}

static void _InitCore()
{
	SNCPUSetExecuteFunc(SNCPUExecute_C);
	SNSPCSetExecuteFunc(SNSPCExecute_C);
	SNPPUColorCalibrate(&_ColorCalib);
	_Snes.SetMsu1FileOps(&_Ps2Msu1Ops);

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
	if (!_bBenchMode) _SetHacks(_Settings.iHacks);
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
// ui drawing helpers (virtual 640x480 4:3 grid with ~6% CRT overscan safe margins)
//

#define UI_X			36
#define UI_W			568
#define UI_RIGHT		(UI_X + UI_W)
#define UI_TOP			28
#define UI_BOTTOM		452
#define UI_LIST_Y		108
#define UI_LIST_H		302
#define UI_LIST_ROWS	11
#define UI_LIST_PITCH	26

static void _TextRightEx(Int32 iX, Int32 iY, Int32 iCharW, Int32 iCharH, Uint32 uColor, const char *pText, Bool bShadow)
{
	Ps2VideoTextEx(iX - Ps2VideoTextWidthEx(pText, iCharW), iY, iCharW, iCharH, uColor, pText, bShadow);
}

static void _TextRight(Int32 iX, Int32 iY, Uint32 uColor, const char *pText)
{
	_TextRightEx(iX, iY, PS2VIDEO_CHAR_W, PS2VIDEO_CHAR_H, uColor, pText, FALSE);
}

static void _TextCenterEx(Int32 iX, Int32 iY, Int32 iCharW, Int32 iCharH, Uint32 uColor, const char *pText, Bool bShadow)
{
	Ps2VideoTextEx(iX - Ps2VideoTextWidthEx(pText, iCharW) / 2, iY, iCharW, iCharH, uColor, pText, bShadow);
}

static void _TextCenter(Int32 iX, Int32 iY, Uint32 uColor, const char *pText)
{
	_TextCenterEx(iX, iY, PS2VIDEO_CHAR_W, PS2VIDEO_CHAR_H, uColor, pText, FALSE);
}

static void _DrawBox(Int32 iX, Int32 iY, Int32 iW, Int32 iH, Uint32 uFillColor, Uint32 uBorderColor, Uint32 uAlpha = 0x80)
{
	if (uAlpha < 0x80) Ps2VideoFillRectAlpha(iX, iY, iW, iH, uFillColor, uAlpha);
	else Ps2VideoFillRect(iX, iY, iW, iH, uFillColor);
	Ps2VideoFillRect(iX, iY, iW, 2, uBorderColor);
	Ps2VideoFillRect(iX, iY + iH - 2, iW, 2, uBorderColor);
	Ps2VideoFillRect(iX, iY, 2, iH, uBorderColor);
	Ps2VideoFillRect(iX + iW - 2, iY, 2, iH, uBorderColor);
}

static void _DrawScrollbar(Int32 iX, Int32 iY, Int32 iH, Int32 iTop, Int32 nVisible, Int32 nTotal)
{
	if (nTotal <= nVisible || nTotal <= 0) return;
	Int32 iThumbH = (iH * nVisible) / nTotal;
	if (iThumbH < 18) iThumbH = 18;
	Int32 iMaxTop = nTotal - nVisible;
	Int32 iThumbY = iY + ((iH - iThumbH) * iTop) / iMaxTop;
	Ps2VideoFillRect(iX, iY, 6, iH, COLOR_HEADER);
	Ps2VideoFillRect(iX, iThumbY, 6, iThumbH, COLOR_TITLE);
}

static void _DrawTabBar(Int32 iX, Int32 iY, Int32 iW, Int32 iH, const char * const *pNames, Int32 nTabs, Int32 iActive, Bool bTitleFont)
{
	const Int32 iBadgeW = 42;
	const Int32 iGap = 8;
	const Int32 iTabsX = iX + iBadgeW + 6;
	const Int32 iTabsW = iW - (iBadgeW + 6) * 2;
	const Int32 iTabW = (iTabsW - iGap * (nTabs - 1)) / nTabs;
	const Int32 iStart = iTabsX + (iTabsW - (iTabW * nTabs + iGap * (nTabs - 1))) / 2;
	const Int32 iCW = bTitleFont ? PS2VIDEO_TITLE_W : PS2VIDEO_CHAR_W;
	const Int32 iCH = bTitleFont ? PS2VIDEO_TITLE_H : PS2VIDEO_CHAR_H;

	_DrawBox(iX, iY, iBadgeW, iH, COLOR_HEADER, COLOR_BORDER);
	_TextCenter(iX + iBadgeW / 2, iY + (iH - PS2VIDEO_CHAR_H) / 2, COLOR_DIM, "L1");
	_DrawBox(iX + iW - iBadgeW, iY, iBadgeW, iH, COLOR_HEADER, COLOR_BORDER);
	_TextCenter(iX + iW - iBadgeW / 2, iY + (iH - PS2VIDEO_CHAR_H) / 2, COLOR_DIM, "R1");

	for (Int32 i = 0; i < nTabs; i++)
	{
		Int32 tx = iStart + i * (iTabW + iGap);
		Bool bAct = (i == iActive);
		_DrawBox(tx, iY, iTabW, iH, bAct ? COLOR_HEADER : COLOR_PANEL, bAct ? COLOR_HILITE : COLOR_BORDER);
		if (bAct) Ps2VideoFillRect(tx + 2, iY + iH - 4, iTabW - 4, 4, COLOR_HILITE);
		_TextCenterEx(tx + iTabW / 2, iY + (iH - iCH) / 2 - (bAct ? 1 : 0), iCW, iCH,
			bAct ? COLOR_HILITE : COLOR_DIM, pNames[i], bAct);
	}
}

static void _BeginUiFrame(Bool bGameBehind)
{
	Ps2VideoClear(COLOR_BG);
	if (bGameBehind && _bRomLoaded)
	{
		_UpdateView();
		Ps2VideoDrawPicture((Ps2ScaleE)_Settings.iScale, _Settings.bFilter, TRUE);
		Ps2VideoFillRectAlpha(0, 0, PS2VIDEO_W, PS2VIDEO_H, COLOR_SCRIM, 0x4C);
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
	_DrawBox(90, 198, 460, 84, COLOR_PANEL, COLOR_TITLE);
	Ps2VideoFillRect(92, 200, 456, 4, COLOR_TITLE);
	_TextCenterEx(PS2VIDEO_W / 2, 233, PS2VIDEO_TITLE_W, PS2VIDEO_TITLE_H, COLOR_TITLE, pText, TRUE);
	_EndUiFrame();
}

static void _MessageBox(const char *pText, Uint32 uColor)
{
	// Word-wrap across up to two centered lines so full error strings remain readable
	std::string Msg = pText ? pText : "";
	std::string Line1, Line2;
	const size_t uMaxLine = 38;
	if (Msg.size() <= uMaxLine)
	{
		Line1 = Msg;
	} else
	{
		size_t uSplit = Msg.rfind(' ', uMaxLine);
		if (uSplit == std::string::npos || uSplit == 0) uSplit = uMaxLine;
		Line1 = Msg.substr(0, uSplit);
		while (uSplit < Msg.size() && Msg[uSplit] == ' ') uSplit++;
		Line2 = Msg.substr(uSplit);
		if (Line2.size() > uMaxLine) Line2 = Line2.substr(0, uMaxLine - 3) + "...";
	}

	// shown until a button is pressed
	_ReadButtons(NULL);
	for (;;)
	{
		Uint32 uPressed = _ReadMenuButtons();
		_BeginUiFrame(TRUE);
		_DrawBox(70, 168, 500, 144, COLOR_PANEL, uColor, 0x78);
		Ps2VideoFillRect(72, 170, 496, 36, COLOR_HEADER);
		Ps2VideoFillRect(72, 206, 496, 2, uColor);
		_TextCenterEx(PS2VIDEO_W / 2, 179, PS2VIDEO_TITLE_W, PS2VIDEO_TITLE_H, uColor, "Notice", TRUE);
		if (Line2.empty())
		{
			_TextCenter(PS2VIDEO_W / 2, 230, COLOR_TEXT, Line1.c_str());
		} else
		{
			_TextCenter(PS2VIDEO_W / 2, 220, COLOR_TEXT, Line1.c_str());
			_TextCenter(PS2VIDEO_W / 2, 242, COLOR_TEXT, Line2.c_str());
		}
		_TextCenter(PS2VIDEO_W / 2, 276, COLOR_DIM, "Press any button");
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
		snprintf(Text, sizeof(Text), "X:Keep  O:Revert  (%d)", (int)((uEnd - Ps2TimeUs()) / 1000000) + 1);
		_BeginUiFrame(TRUE);
		_DrawBox(70, 174, 500, 132, COLOR_PANEL, COLOR_TITLE, 0x78);
		Ps2VideoFillRect(72, 176, 496, 36, COLOR_HEADER);
		Ps2VideoFillRect(72, 212, 496, 2, COLOR_TITLE);
		_TextCenterEx(PS2VIDEO_W / 2, 185, PS2VIDEO_TITLE_W, PS2VIDEO_TITLE_H, COLOR_TITLE, "Video Output", TRUE);
		_TextCenter(PS2VIDEO_W / 2, 230, COLOR_TEXT, "Can you read this clearly?");
		_TextCenter(PS2VIDEO_W / 2, 266, COLOR_HILITE, Text);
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

static const char *_SystemNames[SYSTEM_NUM] = {"SNES", "Game Boy", "GB Color"};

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
	const int nVisible = UI_LIST_ROWS;
	std::string ArchiveLabel = _BaseName(ZipPath) + ".zip";
	if (ArchiveLabel.size() > 28) ArchiveLabel = ArchiveLabel.substr(0, 25) + "...";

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
		// Header bar
		_DrawBox(UI_X, UI_TOP, UI_W, 38, COLOR_HEADER, COLOR_HILITE);
		Ps2VideoFillRect(UI_X + 2, UI_TOP + 34, UI_W - 4, 4, COLOR_HILITE);
		Ps2VideoTextEx(UI_X + 14, UI_TOP + 8, PS2VIDEO_TITLE_W, PS2VIDEO_TITLE_H, COLOR_HILITE, "ZIP Archive", TRUE);
		_TextRight(UI_RIGHT - 14, UI_TOP + 10, COLOR_TITLE, ArchiveLabel.c_str());

		// Info strip
		char Info[64];
		if (nTotal > nShown) snprintf(Info, sizeof(Info), "%u of %u ROMs shown", (unsigned)nShown, (unsigned)nTotal);
		else snprintf(Info, sizeof(Info), "%u ROMs in archive", (unsigned)nShown);
		_DrawBox(UI_X, 74, UI_W, 28, COLOR_PANEL, COLOR_BORDER);
		Ps2VideoText(UI_X + 12, 80, COLOR_TITLE, Info);
		char PosStr[24];
		snprintf(PosStr, sizeof(PosStr), "%d / %u", iSel + 1, (unsigned)nShown);
		_TextRight(UI_RIGHT - 12, 80, COLOR_DIM, PosStr);

		// Main list card
		_DrawBox(UI_X, UI_LIST_Y, UI_W, UI_LIST_H, COLOR_PANEL, COLOR_BORDER);
		Bool bBar = (int)nShown > nVisible;
		Int32 iRowRight = UI_RIGHT - (bBar ? 20 : 8);
		for (int i = 0; i < nVisible && iTop + i < (int)nShown; i++)
		{
			const ZipRomEntryT &E = Entries[iTop + i];
			Int32 iY = UI_LIST_Y + 8 + i * UI_LIST_PITCH;
			Bool bSel = (iTop + i == iSel);
			char SizeStr[20];
			Uint32 uKB = (E.uUncompBytes + 1023u) / 1024u;
			if (uKB >= 1024u) snprintf(SizeStr, sizeof(SizeStr), "%u.%u MB", (unsigned)(uKB / 1024u), (unsigned)(((uKB % 1024u) * 10u) / 1024u));
			else snprintf(SizeStr, sizeof(SizeStr), "%u KB", (unsigned)uKB);
			std::string Label = E.Name;
			size_t uSlash = Label.find_last_of("/\\");
			if (uSlash != std::string::npos) Label = Label.substr(uSlash + 1);
			Int32 iAvail = (iRowRight - (UI_X + 16) - Ps2VideoTextWidth(SizeStr) - 12) / PS2VIDEO_CHAR_W;
			if (iAvail > 3 && (Int32)Label.size() > iAvail) Label = Label.substr(0, (size_t)(iAvail - 3)) + "...";

			if (bSel)
			{
				Ps2VideoFillRect(UI_X + 6, iY - 1, iRowRight - (UI_X + 6), UI_LIST_PITCH - 2, COLOR_ROW_SEL);
				Ps2VideoFillRect(UI_X + 6, iY - 1, 4, UI_LIST_PITCH - 2, COLOR_HILITE);
			}
			Ps2VideoTextEx(UI_X + 16, iY + 3, PS2VIDEO_CHAR_W, PS2VIDEO_CHAR_H,
				bSel ? COLOR_HILITE : COLOR_TEXT, Label.c_str(), bSel);
			_TextRight(iRowRight - 8, iY + 3, bSel ? COLOR_HILITE : COLOR_DIM, SizeStr);
		}
		if (bBar) _DrawScrollbar(UI_RIGHT - 12, UI_LIST_Y + 8, UI_LIST_H - 16, iTop, nVisible, (int)nShown);

		// Footer bar
		_DrawBox(UI_X, 418, UI_W, 34, COLOR_HEADER, COLOR_BORDER);
		_TextCenter(PS2VIDEO_W / 2, 427, COLOR_DIM,
			(iSystem == SYSTEM_GB) ? "X:Open  Sq:SGB  L/R:Page  O:Back" : "X:Open  L/R:Page  O:Back");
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
	const int nVisible = UI_LIST_ROWS;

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
		// Symmetric 4:3 tab bar
		_DrawTabBar(UI_X, UI_TOP, UI_W, 38, _SystemNames, SYSTEM_NUM, iSystem, TRUE);

		// Path & count strip
		_DrawBox(UI_X, 74, UI_W, 28, COLOR_PANEL, COLOR_BORDER);
		{
			char CountStr[24];
			snprintf(CountStr, sizeof(CountStr), "%d items", nEntries);
			Int32 iMaxDir = (UI_W - 36 - Ps2VideoTextWidth(CountStr)) / PS2VIDEO_CHAR_W;
			std::string Label = Dir.empty() ? "Drives" : Dir;
			if (iMaxDir > 3 && (Int32)Label.size() > iMaxDir) Label = "..." + Label.substr(Label.size() - (size_t)(iMaxDir - 3));
			Ps2VideoText(UI_X + 12, 80, COLOR_TITLE, Label.c_str());
			_TextRight(UI_RIGHT - 12, 80, COLOR_DIM, CountStr);
		}

		// File list card
		_DrawBox(UI_X, UI_LIST_Y, UI_W, UI_LIST_H, COLOR_PANEL, COLOR_BORDER);
		Bool bBar = nEntries > nVisible;
		Int32 iRowRight = UI_RIGHT - (bBar ? 20 : 8);
		for (i = 0; i < nVisible && iTop + i < nEntries; i++)
		{
			const Ps2DirEntryT &E = Entries[iTop + i];
			Int32 iY = UI_LIST_Y + 8 + i * UI_LIST_PITCH;
			Bool bSel = (iTop + i == iSel);
			Bool bZip = !E.bDir && ZipIsFileName(E.Name.c_str());
			const char *pTag = E.bDir ? "[DIR]" : (bZip ? "[ZIP]" : NULL);
			Uint32 uTagColor = bSel ? COLOR_HILITE : (E.bDir ? COLOR_TITLE : COLOR_GOOD);
			Uint32 uColor = bSel ? COLOR_HILITE : (E.bDir ? COLOR_TITLE : (bZip ? COLOR_GOOD : COLOR_TEXT));
			Int32 iTextX = UI_X + 16 + (pTag ? 72 : 0);
			Int32 iAvail = (iRowRight - iTextX - 8) / PS2VIDEO_CHAR_W;
			std::string Label = E.Name;
			if (iAvail > 3 && (Int32)Label.size() > iAvail) Label = Label.substr(0, (size_t)(iAvail - 3)) + "...";

			if (bSel)
			{
				Ps2VideoFillRect(UI_X + 6, iY - 1, iRowRight - (UI_X + 6), UI_LIST_PITCH - 2, COLOR_ROW_SEL);
				Ps2VideoFillRect(UI_X + 6, iY - 1, 4, UI_LIST_PITCH - 2, COLOR_HILITE);
			}
			if (pTag) Ps2VideoTextEx(UI_X + 16, iY + 3, PS2VIDEO_CHAR_W, PS2VIDEO_CHAR_H, uTagColor, pTag, bSel);
			Ps2VideoTextEx(iTextX, iY + 3, PS2VIDEO_CHAR_W, PS2VIDEO_CHAR_H, uColor, Label.c_str(), bSel);
		}
		if (nEntries == 0 || (nEntries == 1 && Entries[0].Name == ".."))
		{
			char Text[80];
			if (Dir.empty()) snprintf(Text, sizeof(Text), "No drives found");
			else snprintf(Text, sizeof(Text), "Put your %s ROMs (.zip ok) here", _SystemNames[iSystem]);
			_TextCenter(PS2VIDEO_W / 2, UI_LIST_Y + UI_LIST_H / 2 - PS2VIDEO_CHAR_H / 2, COLOR_DIM, Text);
		}
		if (bBar) _DrawScrollbar(UI_RIGHT - 12, UI_LIST_Y + 8, UI_LIST_H - 16, iTop, nVisible, nEntries);

		// Footer bar
		_DrawBox(UI_X, 418, UI_W, 34, COLOR_HEADER, COLOR_BORDER);
		{
			std::string Help = (iSystem == SYSTEM_GB) ? "X:GB  Sq:SGB" : "X:Open";
			Help += "  L1/R1:Sys  Tri:Up";
			if (_bRomLoaded) Help += "  O:Back";
			_TextCenter(PS2VIDEO_W / 2, 427, COLOR_DIM, Help.c_str());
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
	MENU_MODE,
	MENU_SOUND,
	MENU_SHOWFPS,
	MENU_VSYNC,
	MENU_ANALOG,
	MENU_EMULATOR,
	MENU_RESET,
	MENU_LOADROM,
	MENU_EXIT,

	MENU_NUM
};

enum MenuTabE
{
	MENUTAB_GAME,
	MENUTAB_VIDEO,
	MENUTAB_OPTIONS,

	MENUTAB_NUM
};

static const char *_MenuTabNames[MENUTAB_NUM] = {"Game", "Video", "Options"};
static const char *_ScaleNames[PS2SCALE_NUM] = {"Square pixels", "Stretch 4:3", "Sharp integer", "16:9 wide"};

static int _MenuItemTab(int iItem)
{
	switch (iItem)
	{
	case MENU_SCALE:
	case MENU_FILTER:
	case MENU_MODE:
		return MENUTAB_VIDEO;
	case MENU_SOUND:
	case MENU_SHOWFPS:
	case MENU_VSYNC:
	case MENU_ANALOG:
		return MENUTAB_OPTIONS;
	default:
		return MENUTAB_GAME;
	}
}

static int _CollectTabItems(int iTab, int *pItems)
{
	int nCount = 0;
	for (int i = 0; i < MENU_NUM; i++)
	{
		if (_MenuItemTab(i) == iTab) pItems[nCount++] = i;
	}
	return nCount;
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

//
// emulator settings: a page for each console, with its speed hacks and what they can break
//

enum CoreItemE
{
	CORE_FRAMESKIP,
	CORE_GBCOLOR,			// Game Boy
	CORE_SGBBORDER,			// Game Boy
	CORE_GBCPALETTE,		// Game Boy Color
	CORE_GBCSCREEN,			// Game Boy Color
	CORE_DEFAULTS,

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
	{"Colours", "The four shades of Game Boy games.", "None. Games with their own Super Game Boy palette keep it."},
	{"SGB border", "Shows the border of Super Game Boy games.", "None. The game's picture is smaller."},
	{"GBC palette", "The colours for Game Boy games on a Game Boy Color.", "None."},
	{"GBC screen", "LCD: colours as on the console's screen. Bright: the plain values.", "None."},
	{"Restore defaults", "Turns all speed hacks of this page off. GSU idle-loop skip, which has no side effects, stays on.", ""},
};

// adds text with line breaks between words; returns the line after it
static Int32 _DrawWrapped(Int32 iX, Int32 iY, Int32 iW, Uint32 uColor, const char *pText)
{
	size_t nMax = (size_t)(iW / PS2VIDEO_CHAR_W);

	while (*pText)
	{
		size_t n = strlen(pText);
		if (n > nMax)
		{
			for (n = nMax; n > 0 && pText[n] != ' '; n--) {}
			if (!n) n = nMax;
		}
		Ps2VideoText(iX, iY, uColor, std::string(pText, n).c_str());
		iY += PS2VIDEO_CHAR_H + 1;
		pText += n;
		while (*pText == ' ') pText++;
	}
	return iY;
}

static const char *_CorePages[EMUOPTIONPAGE_NUM] = {"SNES", "Game Boy", "GB Color"};

#define CORE_MAXITEMS	20

// the rows of a page
static int _GetCoreItems(int iPage, int *piItems)
{
	int nItems = 0;

	piItems[nItems++] = CORE_FRAMESKIP;
	if (iPage == EMUOPTIONPAGE_GB)
	{
		piItems[nItems++] = CORE_GBCOLOR;
		piItems[nItems++] = CORE_SGBBORDER;
	} else
	if (iPage == EMUOPTIONPAGE_GBC)
	{
		piItems[nItems++] = CORE_GBCPALETTE;
		piItems[nItems++] = CORE_GBCSCREEN;
	}
	for (int i = 0; i < EmuOptionGetNum(); i++) if (EmuOptionGet(i)->uPage == iPage) piItems[nItems++] = CORE_HACK + i;
	piItems[nItems++] = CORE_DEFAULTS;
	return nItems;
}

static void _ChangeCoreItem(int iItem, int iPage, int iStep)
{
	switch (iItem)
	{
	case CORE_FRAMESKIP:
		_Settings.iFrameSkip += iStep;
		if (_Settings.iFrameSkip > 5) _Settings.iFrameSkip = -1;
		if (_Settings.iFrameSkip < -1) _Settings.iFrameSkip = 5;
		return;
	case CORE_GBCOLOR:
		_Settings.iGbColors = (_Settings.iGbColors + GB_SHADES_NUM + iStep) % GB_SHADES_NUM;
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
	case CORE_DEFAULTS:
		_Settings.iHacks[iPage] = (int)EmuOptionGetDefault(iPage);
		_SetHacks(_Settings.iHacks);
		return;
	default:
		_Settings.iHacks[iPage] = (int)EmuOptionStep(EmuOptionGet(iItem - CORE_HACK), (Uint32)_Settings.iHacks[iPage], iStep);
		_SetHacks(_Settings.iHacks);
		return;
	}
	// Game Boy colours
	_ApplyGbColors();
	if (_bGb)
	{
		_Gb.Present(&_Surface);
		Ps2VideoUpload();
	}
}

static std::string _GetCoreValue(int iItem, int iPage)
{
	char Text[16];

	switch (iItem)
	{
	case CORE_FRAMESKIP:
		if (_Settings.iFrameSkip < 0) return "Auto";
		snprintf(Text, sizeof(Text), "%d", _Settings.iFrameSkip);
		return Text;
	case CORE_GBCOLOR:    return GbSystem::GetShadeName(_Settings.iGbColors);
	case CORE_SGBBORDER:  return _Settings.bSgbBorder ? "On" : "Off";
	case CORE_GBCPALETTE: return GbSystem::GetPaletteName(_Settings.iGbcPalette);
	case CORE_GBCSCREEN:  return _Settings.bGbcScreen ? "LCD" : "Bright";
	case CORE_DEFAULTS:   return "";
	default:              return EmuOptionGetValue(EmuOptionGet(iItem - CORE_HACK), (Uint32)_Settings.iHacks[iPage]);
	}
}

static void _RunEmulatorSettings()
{
	static int _iRows[EMUOPTIONPAGE_NUM];
	const Int32 iBoxX = 48, iBoxY = 34, iBoxW = 544, iBoxH = 412, iPitch = 18;
	int iPage = !_bGb ? EMUOPTIONPAGE_SNES : _Gb.IsCgb() ? EMUOPTIONPAGE_GBC : EMUOPTIONPAGE_GB;
	int Items[CORE_MAXITEMS];

	_ReadButtons(NULL);
	while (!_bExitRequested)
	{
		Uint32 uPressed = _ReadMenuButtons();
		int nItems, iItem, iDelta = 0;

		if (uPressed & (PS2BTN_L1 | PS2BTN_R1)) iPage = (iPage + ((uPressed & PS2BTN_R1) ? 1 : EMUOPTIONPAGE_NUM - 1)) % EMUOPTIONPAGE_NUM;
		nItems = _GetCoreItems(iPage, Items);
		int &iRow = _iRows[iPage];
		if (uPressed & PS2BTN_UP)    iRow = (iRow + nItems - 1) % nItems;
		if (uPressed & PS2BTN_DOWN)  iRow = (iRow + 1) % nItems;
		if (uPressed & PS2BTN_LEFT)  iDelta = -1;
		if (uPressed & PS2BTN_RIGHT) iDelta = 1;
		if (uPressed & PS2BTN_CROSS) iDelta = 2;
		if (uPressed & (PS2BTN_CIRCLE | PS2BTN_SELECT)) break;

		iItem = Items[iRow];
		if (iDelta && (iItem != CORE_DEFAULTS || iDelta == 2)) _ChangeCoreItem(iItem, iPage, (iDelta < 0) ? -1 : 1);

		_BeginUiFrame(TRUE);
		_DrawBox(iBoxX, iBoxY, iBoxW, iBoxH, COLOR_PANEL, COLOR_BORDER, 0x76);
		_DrawTabBar(iBoxX + 14, iBoxY + 8, iBoxW - 28, 30, _CorePages, EMUOPTIONPAGE_NUM, iPage, FALSE);

		for (int i = 0; i < nItems; i++)
		{
			Int32 iY = iBoxY + 48 + i * iPitch;
			Bool bSel = (i == iRow);
			const EmuOptionT *pThis = (Items[i] >= CORE_HACK) ? EmuOptionGet(Items[i] - CORE_HACK) : NULL;
			Bool bOff = pThis && !((Uint32)_Settings.iHacks[iPage] & pThis->uMask);

			if (bSel)
			{
				Ps2VideoFillRect(iBoxX + 14, iY - 1, iBoxW - 28, iPitch - 1, COLOR_ROW_SEL);
				Ps2VideoFillRect(iBoxX + 14, iY - 1, 4, iPitch - 1, COLOR_HILITE);
			}
			Ps2VideoText(iBoxX + 28, iY, bSel ? COLOR_HILITE : COLOR_TEXT, pThis ? pThis->pName : _CoreTexts[Items[i]].pName);
			_TextRight(iBoxX + iBoxW - 24, iY, bSel ? COLOR_HILITE : bOff ? COLOR_DIM : COLOR_TITLE, _GetCoreValue(Items[i], iPage).c_str());
		}

		// what the option does and can break
		const EmuOptionT *pOption = (iItem >= CORE_HACK) ? EmuOptionGet(iItem - CORE_HACK) : NULL;
		Int32 iY = iBoxY + 48 + 12 * iPitch + 4;
		Ps2VideoFillRect(iBoxX + 14, iY, iBoxW - 28, 1, COLOR_BORDER);
		iY = _DrawWrapped(iBoxX + 18, iY + 4, iBoxW - 36, COLOR_TEXT, pOption ? pOption->pWhat : _CoreTexts[iItem].pWhat);
		std::string Risk = pOption ? pOption->pRisk : _CoreTexts[iItem].pRisk;
		if (!Risk.empty()) _DrawWrapped(iBoxX + 18, iY, iBoxW - 36, COLOR_HILITE, ((pOption && !pOption->bExact ? "Can break: " : "Side effects: ") + Risk).c_str());

		Ps2VideoFillRect(iBoxX + 2, iBoxY + iBoxH - 32, iBoxW - 4, 30, COLOR_HEADER);
		if (pOption && iPage == EMUOPTIONPAGE_SNES && (pOption->uMask & SNESHACK_PATCHES) && !_bGb && (_Settings.iHacks[iPage] & pOption->uMask))
		{
			char Text[64];
			if (_pHackFileError) snprintf(Text, sizeof(Text), "%s", _pHackFileError);
			else snprintf(Text, sizeof(Text), "File: %d loops, %d other patches", (int)_HackFile.GetMarkers(), (int)_HackFile.GetOthers());
			_TextCenter(PS2VIDEO_W / 2, iBoxY + iBoxH - 25, _pHackFileError ? COLOR_BAD : COLOR_GOOD, Text);
		} else
			_TextCenter(PS2VIDEO_W / 2, iBoxY + iBoxH - 25, COLOR_DIM, "L/R:Change  L1/R1:Console  O:Back");
		_EndUiFrame();
	}
}

// returns FALSE if the user chose to exit
static Bool _RunMenu()
{
	static int _iTab, _iRow;
	int TabItems[MENU_NUM];
	char Status[64] = "";
	int iStateSlot = -1;			// the slot that bHaveState is for
	Bool bHaveState = FALSE;
	Uint32 uStatusColor = COLOR_GOOD;

	Ps2SoundSetEnabled(FALSE);
	_WriteSram(FALSE);

	_ReadButtons(NULL);
	while (!_bExitRequested)
	{
		int nTabItems = _CollectTabItems(_iTab, TabItems);
		if (_iRow >= nTabItems) _iRow = nTabItems - 1;
		if (_iRow < 0) _iRow = 0;
		int iSel = TabItems[_iRow];

		Uint32 uPressed = _ReadMenuButtons();
		int iDelta = 0;

		// (looking for a file on a USB drive takes too long to do it in every frame)
		if (iStateSlot != _Settings.iSlot)
		{
			iStateSlot = _Settings.iSlot;
			bHaveState = Ps2FileExists(_StatePath(iStateSlot).c_str());
		}

		if (uPressed & (PS2BTN_L1 | PS2BTN_R1))
		{
			_iTab = (_iTab + ((uPressed & PS2BTN_R1) ? 1 : MENUTAB_NUM - 1)) % MENUTAB_NUM;
			_iRow = 0;
			Status[0] = '\0';
			continue;
		}
		if (uPressed & PS2BTN_UP)    _iRow = (_iRow + nTabItems - 1) % nTabItems;
		if (uPressed & PS2BTN_DOWN)  _iRow = (_iRow + 1) % nTabItems;
		if (uPressed & PS2BTN_LEFT)  iDelta = -1;
		if (uPressed & PS2BTN_RIGHT) iDelta = 1;
		if (uPressed & PS2BTN_CROSS) iDelta = 2;		// "activate" (or step forward for options)
		if (uPressed & (PS2BTN_CIRCLE | PS2BTN_SELECT)) break;

		if (iDelta)
		{
			int iStep = (iDelta < 0) ? -1 : 1;
			Status[0] = '\0';
			switch (iSel)
			{
			case MENU_RESUME:
				if (iDelta == 2) goto done;
				break;
			case MENU_SAVESTATE:
				if (iDelta == 2)
				{
					Bool bOk = _SaveState(_Settings.iSlot);
					snprintf(Status, sizeof(Status), bOk ? "State saved to slot %d" : "Could not save state", _Settings.iSlot);
					uStatusColor = bOk ? COLOR_GOOD : COLOR_BAD;
					iStateSlot = -1;
				}
				break;
			case MENU_LOADSTATE:
				if (iDelta == 2)
				{
					if (_LoadState(_Settings.iSlot)) goto done;
					snprintf(Status, sizeof(Status), "Slot %d is empty", _Settings.iSlot);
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
			case MENU_EMULATOR:
				if (iDelta == 2)
				{
					_RunEmulatorSettings();
					_ReadButtons(NULL);
				}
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

		// Recompute after any change (e.g. switching games)
		nTabItems = _CollectTabItems(_iTab, TabItems);
		if (_iRow >= nTabItems) _iRow = nTabItems - 1;
		if (_iRow < 0) _iRow = 0;

		const Int32 iBoxX = 48, iBoxY = 34, iBoxW = 544, iBoxH = 412;
		const Int32 iBoxR = iBoxX + iBoxW;

		_BeginUiFrame(TRUE);
		_DrawBox(iBoxX, iBoxY, iBoxW, iBoxH, COLOR_PANEL, COLOR_BORDER, 0x76);

		// Header bar
		Ps2VideoFillRect(iBoxX + 2, iBoxY + 2, iBoxW - 4, 38, COLOR_HEADER);
		Ps2VideoFillRect(iBoxX + 2, iBoxY + 40, iBoxW - 4, 2, COLOR_TITLE);
		Ps2VideoTextEx(iBoxX + 18, iBoxY + 12, PS2VIDEO_TITLE_W, PS2VIDEO_TITLE_H, COLOR_TITLE, "SNGEXticle", TRUE);
		{
			char GameTitle[32];
			const char *pTitle = _pRom->GetRomTitle();
			if (pTitle && pTitle[0]) snprintf(GameTitle, sizeof(GameTitle), "%.21s", pTitle);
			else snprintf(GameTitle, sizeof(GameTitle), "%.21s", _RomEntryName.c_str());
			_TextRight(iBoxR - 18, iBoxY + 13, COLOR_DIM, GameTitle);
		}

		// Category tab bar (Game | Video | Options)
		_DrawTabBar(iBoxX + 14, iBoxY + 50, iBoxW - 28, 32, _MenuTabNames, MENUTAB_NUM, _iTab, FALSE);

		// Spacious 2-column rows
		const Int32 iRowStartY = iBoxY + 98;
		const Int32 iRowPitch = (nTabItems >= 7) ? 33 : 36;
		for (int idx = 0; idx < nTabItems; idx++)
		{
			int iItem = TabItems[idx];
			Int32 iY = iRowStartY + idx * iRowPitch;
			Bool bSel = (idx == _iRow);
			const char *pLabel = "";
			char Value[48];
			Value[0] = '\0';

			switch (iItem)
			{
			case MENU_RESUME:    pLabel = "Resume game"; break;
			case MENU_SAVESTATE: pLabel = "Save state"; snprintf(Value, sizeof(Value), "Slot %d", _Settings.iSlot); break;
			case MENU_LOADSTATE: pLabel = "Load state"; snprintf(Value, sizeof(Value), bHaveState ? "Slot %d" : "Empty", _Settings.iSlot); break;
			case MENU_SLOT:      pLabel = "State slot"; snprintf(Value, sizeof(Value), "< %d >", _Settings.iSlot); break;
			case MENU_SCALE:     pLabel = "Screen size"; snprintf(Value, sizeof(Value), "< %s >", _ScaleNames[_Settings.iScale]); break;
			case MENU_FILTER:    pLabel = "Smoothing"; snprintf(Value, sizeof(Value), "< %s >", _Settings.bFilter ? "On" : "Off"); break;
			case MENU_MODE:      pLabel = "Video output"; snprintf(Value, sizeof(Value), "< %s >", Ps2VideoGetModeName(_GetMode())); break;
			case MENU_SOUND:     pLabel = "Sound"; snprintf(Value, sizeof(Value), "< %s >", _Settings.bSound ? "On" : "Off"); break;
			case MENU_SHOWFPS:   pLabel = "Show FPS"; snprintf(Value, sizeof(Value), "< %s >", _Settings.bShowFps ? "On" : "Off"); break;
			case MENU_VSYNC:     pLabel = "Wait for VSync"; snprintf(Value, sizeof(Value), "< %s >", _Settings.bVsync ? "On" : "Off"); break;
			case MENU_ANALOG:    pLabel = "Analog as D-pad"; snprintf(Value, sizeof(Value), "< %s >", _Settings.bAnalog ? "On" : "Off"); break;
			case MENU_EMULATOR:  pLabel = "Emulator settings >"; break;
			case MENU_RESET:     pLabel = "Reset game"; break;
			case MENU_LOADROM:   pLabel = "Load another ROM"; break;
			case MENU_EXIT:      pLabel = "Exit to PS2 browser"; break;
			}

			if (bSel)
			{
				Ps2VideoFillRect(iBoxX + 14, iY - 3, iBoxW - 28, iRowPitch - 5, COLOR_ROW_SEL);
				Ps2VideoFillRect(iBoxX + 14, iY - 3, 4, iRowPitch - 5, COLOR_HILITE);
			}
			Int32 iTextY = iY - 3 + ((iRowPitch - 5) - PS2VIDEO_CHAR_H) / 2;
			Ps2VideoTextEx(iBoxX + 28, iTextY, PS2VIDEO_CHAR_W, PS2VIDEO_CHAR_H,
				bSel ? COLOR_HILITE : COLOR_TEXT, pLabel, bSel);
			if (Value[0])
			{
				Uint32 uValColor = bSel ? COLOR_HILITE : ((iItem == MENU_LOADSTATE && !bHaveState) ? COLOR_DIM : COLOR_TITLE);
				_TextRightEx(iBoxR - 24, iTextY, PS2VIDEO_CHAR_W, PS2VIDEO_CHAR_H, uValColor, Value, bSel);
			}
		}

		// Dedicated status line (strictly above footer, zero overlap)
		if (Status[0]) _TextCenter(PS2VIDEO_W / 2, iBoxY + iBoxH - 64, uStatusColor, Status);

		// Footer bar
		Ps2VideoFillRect(iBoxX + 2, iBoxY + iBoxH - 38, iBoxW - 4, 2, COLOR_BORDER);
		Ps2VideoFillRect(iBoxX + 2, iBoxY + iBoxH - 36, iBoxW - 4, 34, COLOR_HEADER);
		_TextCenter(PS2VIDEO_W / 2, iBoxY + iBoxH - 27, COLOR_DIM, "X:Select  L/R:Change  L1/R1:Tab  O:Resume");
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
			if (_Settings.bShowFps && FpsText[0])
			{
				Ps2VideoFillRectAlpha(UI_X - 4, UI_TOP - 2, Ps2VideoTextWidth(FpsText) + 12, PS2VIDEO_CHAR_H + 8, COLOR_SCRIM, 0x58);
				Ps2VideoTextEx(UI_X + 2, UI_TOP + 2, PS2VIDEO_CHAR_W, PS2VIDEO_CHAR_H, COLOR_HILITE, FpsText, TRUE);
			}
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
		const char *pHacks = "none";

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
			_BenchOut(Text);
			continue;
		}
		snprintf(Text, sizeof(Text), "title: %.21s\n", _pRom->GetRomTitle() ? _pRom->GetRomTitle() : "?");
		_BenchOut(Text);
		{
			// (without --hacks: as when nothing is set)
			int iHacks[EMUOPTIONPAGE_NUM];
			for (int iPage = 0; iPage < EMUOPTIONPAGE_NUM; iPage++)
			{
				Uint32 uHacks;
				if (!strcmp(pHacks, "none") || !EmuOptionParse(iPage, pHacks, &uHacks)) uHacks = EmuOptionGetDefault(iPage);
				iHacks[iPage] = (int)uHacks;
			}
			_SetHacks(iHacks);
			snprintf(Text, sizeof(Text), "hacks: 0x%x\n", (unsigned)(_bGb ? _Gb.GetHacks() : _Snes.GetHacks()));
			_BenchOut(Text);
		}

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
