//
// Game Boy emulator core: Game Boy, Super Game Boy and Game Boy Color.
//
// Written from Pan Docs (https://gbdev.io/pandocs/, CC0) and checked against test roms that were
// verified on real consoles.
//
// How it works: every memory access of the cpu advances the clock by one machine cycle, and
// whatever else the console does (display, timer, sound sequencer, serial port, sprite dma) is an
// event with a time stamp. The cpu runs undisturbed until the next event is due. Sound is caught
// up when one of its registers is touched, and a line is drawn when it ends, or up to the current
// pixel when a register that changes the picture is written in the middle of it.
//

#ifndef _GB_H
#define _GB_H

#include "emusys.h"

class GbRom;

#define GB_SCREEN_WIDTH		160
#define GB_SCREEN_HEIGHT	144

// where the picture is in the 256x224 output frame
#define GB_FRAME_WIDTH		256
#define GB_FRAME_HEIGHT		224
#define GB_FRAME_X			48
#define GB_FRAME_Y			40

// time is counted in half dots (8.39 MHz)
#define GB_DOT				2
#define GB_MCYCLE			(4 * GB_DOT)		// at normal speed; a Game Boy Color can run at twice that
#define GB_LINECLOCKS		(456 * GB_DOT)
#define GB_FRAMELINES		154
#define GB_FRAMECLOCKS		(GB_FRAMELINES * GB_LINECLOCKS)
#define GB_CLOCKRATE		(4194304 * GB_DOT)
#define GB_NEVER			0x7FFFFFFF

// one frame in microseconds (59.73 Hz)
#define GB_FRAMEUS			16743
#define GB_FRAMERATE		59.7275

#define GB_MAXSAMPLES		4096
#define GB_MAXRAMBYTES		0x20000
#define GB_CLOCKBYTES		48			// clock data after the ram in a battery file

// colour sets for games without colour on a Game Boy Color
#define GBCGB_PALETTES		5

// four-shade palettes for original Game Boy games
#define GB_SHADES_NUM		8

enum GbModelE
{
	GBMODEL_GB,
	GBMODEL_SGB,		// Super Game Boy
	GBMODEL_GBC,		// Game Boy Color
};

enum GbIrqE
{
	GBIRQ_VBLANK = 0x01,
	GBIRQ_STAT   = 0x02,
	GBIRQ_TIMER  = 0x04,
	GBIRQ_SERIAL = 0x08,
	GBIRQ_JOYPAD = 0x10,
};

// registers, as offsets from 0xFF00
enum GbRegE
{
	GBREG_P1   = 0x00,
	GBREG_SB   = 0x01,
	GBREG_SC   = 0x02,
	GBREG_DIV  = 0x04,
	GBREG_TIMA = 0x05,
	GBREG_TMA  = 0x06,
	GBREG_TAC  = 0x07,
	GBREG_IF   = 0x0F,
	GBREG_NR10 = 0x10,
	GBREG_NR30 = 0x1A,
	GBREG_NR43 = 0x22,
	GBREG_NR50 = 0x24,
	GBREG_NR51 = 0x25,
	GBREG_NR52 = 0x26,
	GBREG_WAVE = 0x30,
	GBREG_LCDC = 0x40,
	GBREG_STAT = 0x41,
	GBREG_SCY  = 0x42,
	GBREG_SCX  = 0x43,
	GBREG_LY   = 0x44,
	GBREG_LYC  = 0x45,
	GBREG_DMA  = 0x46,
	GBREG_BGP  = 0x47,
	GBREG_OBP0 = 0x48,
	GBREG_OBP1 = 0x49,
	GBREG_WY   = 0x4A,
	GBREG_WX   = 0x4B,

	// Game Boy Color
	GBREG_KEY1 = 0x4D,		// speed
	GBREG_VBK  = 0x4F,		// video ram bank
	GBREG_VDMA = 0x51,		// video ram dma: source, target (high byte first), length
	GBREG_RP   = 0x56,		// infrared port
	GBREG_BCPS = 0x68,		// background palettes: index,
	GBREG_BCPD = 0x69,		// data
	GBREG_OCPS = 0x6A,		// sprite palettes
	GBREG_OCPD = 0x6B,
	GBREG_OPRI = 0x6C,		// sprite priority
	GBREG_SVBK = 0x70,		// work ram bank
	GBREG_FF72 = 0x72,		// (no known function)
	GBREG_FF75 = 0x75,
	GBREG_PCM12 = 0x76,		// output of the sound channels
	GBREG_PCM34 = 0x77,
};

struct GbCpuRegsT
{
	Uint8	A, F, B, C, D, E, H, L;
	Uint16	SP, PC;
};

// one sound channel
struct GbChannelT
{
	Uint8	bOn;
	Uint8	bDac;
	Uint8	bLength;		// the length counter is enabled
	Uint8	uVolume;
	Uint8	uEnvTimer;
	Uint8	bEnvActive;
	Uint8	uStep;			// position in the wave form
	Uint8	uDigital;		// current output, 0-15
	Uint16	uLength;
	Uint16	uPeriod;		// 11-bit period register
	Int32	iNext;			// when the wave form advances
	Int32	iOut[2];		// what the channel adds to the left and right output
};

struct GbApuT
{
	GbChannelT	Chan[4];
	Uint8	uSequence;		// next step of the 512 Hz sequencer
	Uint8	uSweepTimer;
	Uint8	bSweepOn;
	Uint8	bSweepNegated;	// a decreasing sweep was computed since the trigger
	Uint16	uSweepShadow;
	Uint16	uLfsr;
	Uint8	uWaveByte;		// last byte read from wave ram
	Uint8	uFresh;			// pulse channels that have not advanced since the sound was turned on
	Uint8	uPad[2];
	Int32	iWaveRead;		// when that was
	Int32	iSync;			// the channels are computed up to here
	Int32	iLevel[2];		// sum of the output changes so far
	Int32	iBias[2];		// the output capacitors
	Int32	iCarry[2][2];	// changes that belong to the next frame
};

struct GbMapperT
{
	Uint8	bRamOn;
	Uint8	uMode;
	Uint8	uRamBank;		// MBC1: the 2-bit register
	Uint8	uLatch;			// MBC3: last value written to the latch register
	Uint16	uRomBank;
	Uint8	Latched[5];		// clock registers as latched
	Uint8	uPad[5];
};

// the clock's registers at a time; the current value is worked out from them
struct GbClockT
{
	Uint32	uTime;			// when Reg was valid: seconds since 1970,
	Uint32	uFrac;			// and clocks
	Uint32	uSub;			// clocks of the current second that had passed then
	Uint8	Reg[5];			// seconds, minutes, hours, days (low), days (high) and flags
	Uint8	uPad[3];
};

// everything that changes while a game runs, except the cartridge ram
struct GbStateT
{
	Uint32		uMagic;
	Uint32		uBytes;

	// cpu
	Int32		iNow;
	GbCpuRegsT	Cpu;
	Uint8		bIme;
	Uint8		bEiDelay;
	Uint8		bHalt;
	Uint8		bStop;
	Uint8		uIF;
	Uint8		uIE;

	// timer, serial port, sprite dma
	Uint8		uTima;
	Uint8		bReload;		// TIMA overflowed and is reloaded one machine cycle later
	Int32		iDivBase;		// when the divider was zero
	Int32		iTimerSync;		// TIMA is up to date to here
	Int32		iTimerEvent;
	Int32		iReloadTime;	// when TIMA was last reloaded
	Int32		iSequenceEvent;
	Int32		iSerialEvent;
	Int32		iDmaEvent;
	Uint8		uDmaState;
	Uint8		uDmaSource;
	Uint8		uButtons;		// held buttons: right left up down A B select start

	// display
	Uint8		uPhase;			// GbPhaseE
	Uint8		uLine;
	Uint8		uMode;			// mode as STAT shows it
	Uint8		uIrqMode;		// mode as the interrupt logic sees it
	Uint8		bCompare;		// LY is being compared
	Uint8		uCompareLine;
	Uint8		bLycLine;
	Uint8		bStatLine;		// the interrupt line: only its rising edge interrupts
	Uint8		uOamLock;		// 1: reads, 2: writes
	Uint8		uVramLock;
	Uint8		bWindowY;		// WY has been reached in this frame
	Uint8		bWindowOn;		// the window has started in this line; 2: and was turned off again
	Uint8		uWindowLine;
	Uint8		bFirstFrame;	// the display was just turned on: this frame is not shown
	Uint8		bBlank;			// the display was off
	Uint8		uFront;			// which picture is complete
	Uint8		bFirstLine;		// the display was just turned on
	Uint8		nObjs;
	Uint8		ObjX[10];		// their positions, sorted
	Uint8		uDrawX;			// the line is drawn up to here
	Uint8		uWindowX;		// where the window started
	Uint8		uLineScroll;	// SCX & 7 at the start of the line
	Int32		iLineStart;
	Int32		iPpuEvent;
	Int32		iDrawStart;		// when the line's first pixel comes out

	GbMapperT	Mapper;
	GbApuT		Apu;
	Uint32		uUnixTime;		// the host's clock, advanced by emulated time
	Int32		iSecondFrac;

	Uint8		Io[0x80];
	Uint8		Hram[0x80];
	Uint8		Oam[0xA0];
	Uint8		ObjLine[GB_SCREEN_WIDTH + 16];	// sprite pixels of the line; [8] is the first
	Uint8		Wram[0x2000];
	Uint8		Vram[0x2000];
	Uint8		Picture[2][GB_SCREEN_HEIGHT][GB_SCREEN_WIDTH];	// shades 0-3; on a Color + 4 * GbLayerE
};

// Super Game Boy (gbsgb.cpp)
#define GBSGB_COLUMNS		20
#define GBSGB_ROWS			18
#define GBSGB_CELLS			(GBSGB_COLUMNS * GBSGB_ROWS)
#define GBSGB_MAXPACKETS	7
#define GBSGB_ATTRFILES		45

struct GbSgbStateT
{
	Uint32	uMagic;
	Uint8	bEnabled;			// the cartridge may use the functions (GbSgbEnabledE)
	Uint8	bReady;				// both lines were high since the last pulse
	Uint8	uBit;				// next bit of the packet; 0xFF: none is being received
	Uint8	nPackets;			// packets of the command that are complete
	Uint8	Packet[(GBSGB_MAXPACKETS + 1) * 16];
	Uint8	uPlayers;			// number of joypads - 1
	Uint8	uPlayer;			// which one is read
	Uint8	uMask;				// GbSgbMaskE
	Uint8	uTransfer;			// a command that waits for its data
	Uint8	uTransferArg;
	Uint8	nTransferWait;		// pictures until the data is there; 0: nothing to do
	Uint8	bColors;			// the game has set colours
	Uint8	bBorder;			// ... and a border
	Uint8	Buttons[4];			// the other joypads (from 1), as uButtons
	Uint16	uBackdrop;			// colour 0 of all palettes
	Uint16	Palette[4][4];
	Uint8	Attr[GBSGB_CELLS];	// palette of each 8x8 cell of the screen
	Uint8	SysPalette[512][8];
	Uint8	AttrFile[GBSGB_ATTRFILES][GBSGB_CELLS / 4];
	Uint8	BorderTiles[256 * 32];
	Uint8	BorderMap[32 * 28 * 2];
	Uint8	BorderPalette[4 * 16 * 2];
	Uint8	Frozen[GB_SCREEN_HEIGHT][GB_SCREEN_WIDTH];
};

#define GBSGB_MAXSENDS		48

// for programs on the SNES (see gbsnes.cpp)
struct GbSgbSnesT
{
	Uint8	bSnes;				// the SNES has been created; its state follows in states
	Uint8	nSends;
	Uint8	Sends[GBSGB_MAXSENDS][16];	// until then, the DATA_SND packets
};

struct GbSgbT
{
	GbSgbStateT	State;
	GbSgbSnesT	Snes;
	class GbSnes *pSnes;
	Bool	bHeld;				// the program holds the Game Boy in its reset state
	Bool	bBorderDrawn;		// what follows is up to date
	Uint8	bCovered[GB_FRAME_HEIGHT];		// lines where the border is in front of the screen
	Uint8	Border[GB_FRAME_HEIGHT][GB_FRAME_WIDTH];
};

// Game Boy Color (gbcgb.cpp)
#define GBCGB_WRAMBYTES		0x6000		// banks 2-7; 0 and 1 are GbStateT's
#define GBCGB_COLORS		32			// 8 palettes of 4

// a game without colour: which of three palettes a pixel uses
enum GbLayerE
{
	GBLAYER_BG,
	GBLAYER_OBJ0,
	GBLAYER_OBJ1,

	GBLAYER_NUM
};

struct GbCgbStateT
{
	Uint32	uMagic;
	Uint8	bColor;				// the game uses the functions of the Color; else it runs as on a Game Boy
	Uint8	bDouble;			// the cpu runs at double speed
	Uint8	bArmed;				// the next stop changes the speed
	Uint8	uVramBank;
	Uint8	uWramBank;			// 1-7
	Uint8	uBgIndex;			// palette index registers
	Uint8	uObjIndex;
	Uint8	uWramReg;			// registers as written
	Uint8	uPriority;
	Uint8	uInfrared;
	Uint8	Extra[4];			// FF72-FF75
	Uint8	bVdma;				// a transfer in the horizontal blanks is running
	Uint8	bVdmaWaits;			// ... and a block is due when the cpu leaves its halt
	Uint8	uVdmaBlocks;		// blocks left - 1
	Uint8	uPad[3];
	Int32	iWake;				// when the pause after a speed change ends; GB_NEVER: there is none
	Uint16	uVdmaSource;
	Uint16	uVdmaTarget;
	Uint16	BgColors[GBCGB_COLORS];		// 15 bits: blue, green, red
	Uint16	ObjColors[GBCGB_COLORS];
	Uint8	Wram[GBCGB_WRAMBYTES];
	Uint8	Vram[0x2000];				// bank 1
	Uint16	Picture[2][GB_SCREEN_HEIGHT][GB_SCREEN_WIDTH];
};

struct GbCgbT
{
	GbCgbStateT	State;
	Uint32	uTableKey;			// what Table was made for
	Uint32	Table[0x8000];		// the pixel for each colour (16-bit pixels: two in each entry)
};

// speed hacks (texts for menus are in emuoptions.cpp)
enum GbHackE
{
	GBHACK_IDLE    = 1,		// skip passes of wait loops (exact)
	GBHACK_COARSE  = 2,		// fewer steps in a line; changes within a line are not seen
	GBHACK_TONES   = 4,		// do not compute tones that are too high to hear
	GBHACK_SINGLE  = 8,		// Game Boy Color: the cpu stays at normal speed

	GBHACK_ALL     = 15
};

class GbSystem : public Emu::System
{
	GbRom		*m_pRom;

	Int32		m_iNextEvent;
	Bool		m_bFrameDone;
	Bool		m_bDraw;
	Int32		m_iFrameEnd;

	// 4 KB pages that can be accessed directly; NULL: through ReadSlow/WriteSlow
	const Uint8	*m_pRead[16];
	Uint8		*m_pWrite[16];

	GbStateT	m_State;

	Uint8		*m_pRam;			// cartridge ram, with the clock data behind it
	Uint32		m_uRamBytes;
	GbClockT	m_Clock;
	Uint32		m_ShadeRgb[4];		// 0xRRGGBB
	Int32		m_iPalette;			// see SetPalette

	// sound output of the frame: changes of the level, by sample
	Int32		m_nSamples;
	Uint32		m_uSampleScale;		// samples per clock, 8.24
	Int32		m_Delta[2][GB_MAXSAMPLES + 4];
	Int16		m_Out[2][GB_MAXSAMPLES];

	void		(*m_pSerialFunc)(Uint8 uData);

	GbSgbT		*m_pSgb;			// a Super Game Boy, or NULL
	GbCgbT		*m_pCgb;			// a Game Boy Color, or NULL

	// what follows from the Color's registers; constant on other models
	Int32		m_iCycle;			// a machine cycle
	Uint32		m_uDouble;			// 1 at double speed
	Uint8		*m_pVram;			// the video ram bank that the cpu sees
	Uint32		m_uWindowBits;		// LCDC bits that have to be set for the window
	Uint32		m_uHacks;			// GbHackE
	Bool		m_bLcdColors;		// show colours as the Color's screen does

private:
	// gbcpu.cpp
	void	Execute();
	template <Bool FAST> void	ExecuteCpu();

	// gb.cpp
	void	Tick(Int32 iClocks);
	void	RunEvents();
	void	UpdateNextEvent();
	void	EndFrame();
	void	ResetConsole();
	void	RunFrame(Emu::SysInputT *pInput, CRenderSurface *pTarget, CMixBuffer *pMixBuf);
	void	Rebase(Int32 iClocks);
	Uint8	ReadSlow(Uint32 uAddr);
	void	WriteSlow(Uint32 uAddr, Uint8 uData);
	Uint8	ReadIo(Uint32 uReg);
	void	WriteIo(Uint32 uReg, Uint8 uData);
	void	SetInput(const Emu::SysInputT *pInput);
	Uint8	ReadJoypad();
	void	DmaEvent();

	// the divider counts at the cpu's speed
	Uint32	DivCount(Int32 iTime) {return (Uint32)(iTime - m_State.iDivBase) >> (1 - m_uDouble);}
	Int32	DivTime(Uint32 uCount) {return m_State.iDivBase + (Int32)(uCount << (1 - m_uDouble));}
	void	SyncTimer(Int32 iTime);
	void	IncTima(Int32 iTime);
	void	ScheduleTimer();
	void	ScheduleSequence();
	void	TimerEvent();
	void	WriteTimer(Uint32 uReg, Uint8 uData);

	void	WriteMapper(Uint32 uAddr, Uint8 uData);
	void	UpdateBanks();
	Uint8	ReadCartRam(Uint32 uAddr);
	void	WriteCartRam(Uint32 uAddr, Uint8 uData);
	void	UpdateClock();
	void	SetClockReg(Uint32 uReg, Uint8 uData);
	void	LoadClock();
	void	StoreClock();
	Bool	IsStateValid(const GbStateT *pState);

	void	DrawLogo();

	// gbsgb.cpp
	void	SgbReset();
	void	SgbFree();
	Bool	SgbStartSnes();
	void	SgbExecuteFrame(Emu::SysInputT *pInput, CRenderSurface *pTarget, CMixBuffer *pMixBuf, ModeE eMode);
	Int32	GetBaseStateSize();
	Int32	SgbSnesStateSize();
	void	SgbSaveSnes(Uint8 *pState);
	Bool	SgbRestoreSnes(const Uint8 *pState, Int32 nBytes);
	void	SgbWriteLines(Uint8 uOld, Uint8 uNew);
	void	SgbCommand();
	void	SgbVBlank();
	void	SgbDrawBorder();
	void	SgbPresent(CRenderSurface *pTarget);
	Bool	IsSgbStateValid(const GbSgbStateT *pState);

	// gbcgb.cpp
	void	CgbReset();
	void	CgbUpdate();
	Uint8	*CgbWram(Uint32 uBank);
	Uint8	CgbRead(Uint32 uReg);
	void	CgbWrite(Uint32 uReg, Uint8 uData);
	void	CgbVdmaCopy();
	void	CgbHBlank();
	Bool	CgbSwitchSpeed();
	Bool	CgbPause();
	void	CgbPresent(CRenderSurface *pTarget);
	Bool	IsCgbStateValid(const GbCgbStateT *pState);

	// gbppu.cpp
	void	PpuEvent();
	void	PpuUpdateStat();
	void	PpuEnable();
	void	PpuDisable();
	void	PpuWrite(Uint32 uReg, Uint8 uData);
	void	PpuScanObjs();
	Int32	PpuMode3Dots();
	void	PpuCatchUp();
	void	PpuDrawTo(Int32 iEnd);
	void	PpuDrawTiles(Int32 iX, Int32 iEnd, Bool bWindow, Uint8 *pOut);
	void	PpuDrawColors(Int32 iX, Int32 iEnd, const Uint8 *pLine);

	// gbapu.cpp
	void	ApuReset();
	void	ApuSync(Int32 iTime);
	void	ApuSequence(Int32 iTime);
	Uint8	ApuRead(Uint32 uReg);
	void	ApuWrite(Uint32 uReg, Uint8 uData);
	void	ApuTrigger(Int32 iChan, Int32 iTime);
	void	ApuClockLength(Int32 iChan, Int32 iTime);
	void	ApuStop(Int32 iChan, Int32 iTime);
	void	ApuOutput(Int32 iChan, Int32 iTime);
	void	ApuAdd(Int32 iTime, Int32 iLeft, Int32 iRight);
	Uint32	ApuSweep(Int32 iTime);
	void	ApuEndFrame(Int32 iTime);
	void	ApuMix(class CMixBuffer *pMixBuf);

public:
	GbSystem();
	~GbSystem();

	virtual void	SetRom(class Emu::Rom *pRom);
	virtual void	Reset();
	virtual void	SoftReset();
	virtual void	ExecuteFrame(Emu::SysInputT *pInput, CRenderSurface *pTarget, CMixBuffer *pMixBuf, ModeE eMode);

	virtual Int32	GetStateSize();
	virtual void	SaveState(void *pState, Int32 nStateBytes);
	virtual void	RestoreState(void *pState, Int32 nStateBytes);
	Bool			IsStateSizeValid(Int32 nStateBytes);

	// battery ram, with the clock behind it. Call LoadSRAM after writing to the data
	virtual Int32	GetSRAMBytes();
	virtual Uint8	*GetSRAMData();
	void			LoadSRAM();

	virtual Char	*GetString(StringE eString);

	// the time of day for cartridges with a clock (seconds since 1970; set before Reset)
	void			SetUnixTime(Uint32 uTime) {m_State.uUnixTime = uTime;}

	// the screen's four shades, 0xRRGGBB, lightest first
	void			SetShades(const Uint32 *pRgb);
	static const Char	*GetShadeName(Int32 iPalette);
	static const Uint32	*GetShadeColors(Int32 iPalette);

	// which console it is (set before Reset). Returns FALSE if there is not enough memory; it is a
	// plain Game Boy then
	Bool			SetModel(GbModelE eModel);
	GbModelE		GetModel() {return m_pSgb ? GBMODEL_SGB : m_pCgb ? GBMODEL_GBC : GBMODEL_GB;}
	Bool			IsSgb() {return m_pSgb != NULL;}
	Bool			IsCgb() {return m_pCgb != NULL;}

	// Game Boy Color: colours as its screen showed them, or as they are in the game's data
	void			SetLcdColors(Bool bLcdColors) {m_bLcdColors = bLcdColors;}
	// ... the colours for games that have none (0 to GBCGB_PALETTES - 1)
	void			SetPalette(Int32 iPalette);
	static const Char *GetPaletteName(Int32 iPalette);
	// ... the game has its own colours
	Bool			HasColors() {return m_pCgb && m_pCgb->State.bColor;}
	// the game has sent a border: the whole 256x224 frame is the picture
	Bool			HasSgbBorder();
	// the picture is that of a program that the game runs on the SNES: also the whole frame
	Bool			IsSnesPicture();

	// writes the last finished picture again (ExecuteFrame does it for each frame)
	void			Present(CRenderSurface *pTarget);

	// speed hacks: a set of GbHackE. Not part of save states
	void			SetHacks(Uint32 uHacks) {m_uHacks = uHacks;}
	Uint32			GetHacks() {return m_uHacks;}

	// for testing
	GbCpuRegsT		*GetCpuRegs() {return &m_State.Cpu;}
	Uint8			Peek(Uint32 uAddr);
	void			SetSerialFunc(void (*pFunc)(Uint8 uData)) {m_pSerialFunc = pFunc;}
};

// what the display is doing, as steps with a time stamp
enum GbPhaseE
{
	GBPHASE_LINE,			// a line starts
	GBPHASE_OAM,			// sprite search is visible in STAT
	GBPHASE_DRAW,			// mode 3
	GBPHASE_DRAWSTAT,		// mode 3 is visible in STAT
	GBPHASE_HBLANK,			// mode 0
	GBPHASE_HBLANKIRQ,		// its interrupt
	GBPHASE_VBLANK,			// mode 1, or another line of it
	GBPHASE_LAST,			// last line: LY reads 0
	GBPHASE_LASTCOMPARE,	// ... and is compared
	GBPHASE_VDMA,			// mode 0, a block of the video ram dma (Game Boy Color)

	GBPHASE_NUM
};

inline void GbSystem::Tick(Int32 iClocks)
{
	m_State.iNow += iClocks;
	if (m_State.iNow >= m_iNextEvent) RunEvents();
}

#endif
