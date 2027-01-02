//
// Game Boy system: clock, events, memory map, timer, serial port, cartridge mappers, saving.
//

#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "types.h"
#include "gb.h"
#include "gbsnes.h"
#include "gbrom.h"
#include "rendersurface.h"
#include "mixbuffer.h"

#define GBSTATE_MAGIC	0x31424753		// "SGB1"

// falling edges of these divider bits clock the timer: TAC selects one
static const Uint8 _Gb_TimerShift[4] = {10, 4, 6, 8};

// four-shade palettes for monochrome Game Boy games, lightest to darkest (0xRRGGBB)
static const Char * const _Gb_ShadeNames[GB_SHADES_NUM] =
{
	"GB Pocket",
	"DMG Pea Soup",
	"Warm Paper",
	"GB Light",
	"Cherry Blossom",
	"Virtual Boy",
	"Amber CRT",
	"Ice Blue",
};

static const Uint32 _Gb_ShadeColors[GB_SHADES_NUM][4] =
{
	{0xF8F8F8, 0xB0B0B0, 0x585858, 0x080808},	// GB Pocket (crisp greyscale)
	{0x9BBC0F, 0x769F22, 0x306230, 0x0F380F},	// DMG Pea Soup
	{0xF4E8CC, 0xC2A982, 0x75604A, 0x261C18},	// Warm Paper
	{0xBCECE0, 0x6BC4B8, 0x267B78, 0x0B2B2E},	// GB Light (teal)
	{0xFFE8EE, 0xEFA0B8, 0xAD4D6E, 0x361422},	// Cherry Blossom
	{0xFF1A1A, 0xA80000, 0x520000, 0x000000},	// Virtual Boy (red/black)
	{0xFFE082, 0xE09624, 0x8A4608, 0x1E0C02},	// Amber CRT
	{0xDCEEFF, 0x7EB0E8, 0x325E9E, 0x0C1A36},	// Ice Blue
};

const Char *GbSystem::GetShadeName(Int32 iPalette)
{
	if (iPalette < 0 || iPalette >= GB_SHADES_NUM) iPalette = 0;
	return _Gb_ShadeNames[iPalette];
}

const Uint32 *GbSystem::GetShadeColors(Int32 iPalette)
{
	if (iPalette < 0 || iPalette >= GB_SHADES_NUM) iPalette = 0;
	return _Gb_ShadeColors[iPalette];
}

GbSystem::GbSystem()
{
	m_pRom = NULL;
	m_pRam = NULL;
	m_uRamBytes = 0;
	m_pSerialFunc = NULL;
	m_pSgb = NULL;
	m_pCgb = NULL;
	m_bLcdColors = FALSE;
	m_iPalette = 0;
	m_iNextEvent = 0;
	m_iFrameEnd = GB_NEVER;
	m_bFrameDone = FALSE;
	m_bDraw = TRUE;
	m_nSamples = 0;
	m_uSampleScale = 0;
	memset(&m_State, 0, sizeof(m_State));
	memset(&m_Clock, 0, sizeof(m_Clock));
	memset(m_Delta, 0, sizeof(m_Delta));
	memset(m_pRead, 0, sizeof(m_pRead));
	memset(m_pWrite, 0, sizeof(m_pWrite));
	SetShades(_Gb_ShadeColors[0]);
	CgbUpdate();
}

GbSystem::~GbSystem()
{
	free(m_pRam);
	m_uHacks = 0;
	SetModel(GBMODEL_GB);
}

void GbSystem::SetShades(const Uint32 *pRgb)
{
	memcpy(m_ShadeRgb, pRgb, sizeof(m_ShadeRgb));
}

void GbSystem::SetRom(Emu::Rom *pRom)
{
	GbRom *pGbRom = (GbRom *)pRom;

	free(m_pRam);
	m_pRam = NULL;
	m_uRamBytes = 0;
	m_pRom = NULL;
	if (pGbRom && pGbRom->IsLoaded())
	{
		m_pRam = (Uint8 *)malloc(pGbRom->m_uRamBytes + GB_CLOCKBYTES);
		if (!m_pRam) return;
		m_pRom = pGbRom;
		m_uRamBytes = pGbRom->m_uRamBytes;
		m_State.uUnixTime = (Uint32)time(NULL);
	}
}

Char *GbSystem::GetString(StringE eString)
{
	switch (eString)
	{
	case STRING_SHORTNAME: return (Char *)(m_pSgb ? "SGB" : m_pCgb ? "GBC" : "GB");
	case STRING_FULLNAME:  return (Char *)(m_pSgb ? "Super Game Boy" : m_pCgb ? "Game Boy Color" : "Game Boy");
	case STRING_SRAMEXT:   return (Char *)"sav";
	case STRING_STATEEXT:  return (Char *)(m_pSgb ? "sgs" : m_pCgb ? "gcs" : "gst");
	}
	return (Char *)"";
}

Bool GbSystem::SetModel(GbModelE eModel)
{
	if (m_pSgb && eModel != GBMODEL_SGB)
	{
		GbSnes::Destroy(m_pSgb->pSnes);
		free(m_pSgb);
		m_pSgb = NULL;
	}
	if (m_pCgb && eModel != GBMODEL_GBC)
	{
		free(m_pCgb);
		m_pCgb = NULL;
	}
	if (eModel == GBMODEL_SGB && !m_pSgb) m_pSgb = (GbSgbT *)calloc(1, sizeof(GbSgbT));
	if (eModel == GBMODEL_GBC && !m_pCgb) m_pCgb = (GbCgbT *)calloc(1, sizeof(GbCgbT));
	CgbUpdate();
	return GetModel() == eModel;
}

//
// reset
//

void GbSystem::Reset()
{
	if (m_pRam) memset(m_pRam, 0xFF, m_uRamBytes);
	memset(&m_Clock, 0, sizeof(m_Clock));
	m_Clock.uTime = m_State.uUnixTime;
	SoftReset();
	StoreClock();
}

// the console's state when its boot rom hands over to the cartridge
void GbSystem::SoftReset()
{
	if (!m_pRom) return;
	if (m_pSgb) SgbReset();
	ResetConsole();
}

void GbSystem::ResetConsole()
{
	GbStateT &S = m_State;
	Uint32 uUnixTime = S.uUnixTime, uNoise = 1;
	Int32 i;

	memset(&S, 0, sizeof(S));
	S.uUnixTime = uUnixTime;
	S.Cpu.A = 0x01; S.Cpu.F = 0x80;
	S.Cpu.B = 0x00; S.Cpu.C = 0x13;
	S.Cpu.D = 0x00; S.Cpu.E = 0xD8;
	S.Cpu.H = 0x01; S.Cpu.L = 0x4D;
	S.Cpu.SP = 0xFFFE;
	S.Cpu.PC = 0x0100;
	if (m_pRom->GetHeader(0x14D) != 0) S.Cpu.F |= 0x30;
	if (m_pSgb)
	{
		// Super Game Boy 2
		S.Cpu.A = 0xFF; S.Cpu.F = 0x00;
		S.Cpu.B = 0x00; S.Cpu.C = 0x14;
		S.Cpu.D = 0x00; S.Cpu.E = 0x00;
		S.Cpu.H = 0xC0; S.Cpu.L = 0x60;
	}

	// work ram is not cleared when the console is turned on. Games must not depend on what is in it;
	// any mixed pattern will do
	for (i = 0; i < (Int32)sizeof(S.Wram); i++)
	{
		uNoise = uNoise * 1664525 + 1013904223;
		S.Wram[i] = (Uint8)(uNoise >> 24);
	}

	S.uIF = GBIRQ_VBLANK;
	S.Io[GBREG_P1]   = 0x00;
	S.Io[GBREG_LCDC] = 0x91;
	S.Io[GBREG_BGP]  = 0xFC;
	S.Io[GBREG_OBP0] = 0xFF;
	S.Io[GBREG_OBP1] = 0xFF;
	S.Io[GBREG_DMA]  = 0xFF;

	S.iDivBase     = -0xABC8 * GB_DOT;
	if (m_pSgb)
	{
		S.Io[GBREG_P1] = 0x30;

		// the start-up program sends the cartridge's header to the SNES. A 1 bit takes less time
		Int32 nOnes = 0;
		for (i = 0x104; i < 0x150; i++)
		{
			for (Uint32 uBits = m_pRom->GetHeader(i); uBits; uBits >>= 1) nOnes += uBits & 1;
		}
		S.iDivBase = -(0xDC84 - nOnes * 4) * GB_DOT;
	}
	if (m_pCgb) CgbReset();
	S.iTimerSync   = 0;
	S.iTimerEvent  = GB_NEVER;
	S.iReloadTime  = -GB_FRAMECLOCKS;
	S.iSerialEvent = GB_NEVER;
	S.iDmaEvent    = GB_NEVER;
	m_iFrameEnd    = GB_NEVER;
	ScheduleSequence();

	// the last line of the vertical blank
	S.uPhase       = GBPHASE_LINE;
	S.uLine        = GB_FRAMELINES - 1;
	S.uMode        = 1;
	S.uIrqMode     = 1;
	S.bCompare     = TRUE;
	S.uCompareLine = 0;
	S.bLycLine     = TRUE;
	S.bBlank       = FALSE;
	S.iPpuEvent    = 60 * GB_DOT;
	S.iLineStart   = S.iPpuEvent - GB_LINECLOCKS;
	if (HasColors())
	{
		// in the first line of it
		S.uLine        = GB_SCREEN_HEIGHT;
		S.Io[GBREG_LY] = GB_SCREEN_HEIGHT;
		S.uCompareLine = GB_SCREEN_HEIGHT;
		S.bLycLine     = FALSE;
		S.iLineStart   = -164 * GB_DOT;
		S.iPpuEvent    = S.iLineStart + GB_LINECLOCKS;
	}

	S.Mapper.uRomBank = 1;
	ApuReset();
	DrawLogo();
	UpdateBanks();
	UpdateNextEvent();
}

// the boot rom leaves the cartridge's logo in video ram, and some games use it
void GbSystem::DrawLogo()
{
	Uint8 *pOut = m_State.Vram + 0x10;
	Int32 i, iBit;

	for (i = 0; i < 96; i++)
	{
		Uint32 uByte = m_pRom->GetHeader(0x104 + i / 2);
		Uint32 uNibble = (i & 1) ? (uByte & 15) : (uByte >> 4);
		Uint32 uRow = 0;
		for (iBit = 0; iBit < 4; iBit++) if (uNibble & (1 << iBit)) uRow |= 3 << (iBit * 2);
		pOut[0] = pOut[2] = (Uint8)uRow;
		pOut += 4;
	}
	for (i = 0; i < 12; i++)
	{
		m_State.Vram[0x1904 + i] = (Uint8)(1 + i);
		m_State.Vram[0x1924 + i] = (Uint8)(13 + i);
	}
}

//
// events
//

void GbSystem::UpdateNextEvent()
{
	GbStateT &S = m_State;
	Int32 iNext = m_iFrameEnd;
	if (S.iPpuEvent < iNext)      iNext = S.iPpuEvent;
	if (S.iTimerEvent < iNext)    iNext = S.iTimerEvent;
	if (S.iSequenceEvent < iNext) iNext = S.iSequenceEvent;
	if (S.iSerialEvent < iNext)   iNext = S.iSerialEvent;
	if (S.iDmaEvent < iNext)      iNext = S.iDmaEvent;
	m_iNextEvent = iNext;
}

void GbSystem::RunEvents()
{
	GbStateT &S = m_State;

	while (S.iNow >= m_iNextEvent)
	{
		Int32 iTime = m_iNextEvent;

		if (S.iPpuEvent == iTime)
		{
			PpuEvent();
		} else
		if (S.iTimerEvent == iTime)
		{
			TimerEvent();
		} else
		if (S.iSequenceEvent == iTime)
		{
			ScheduleSequence();
			ApuSequence(iTime);
		} else
		if (S.iDmaEvent == iTime)
		{
			DmaEvent();
		} else
		if (S.iSerialEvent == iTime)
		{
			// nothing is connected: only ones come in
			S.iSerialEvent = GB_NEVER;
			S.Io[GBREG_SB] = 0xFF;
			S.Io[GBREG_SC] &= 0x7F;
			S.uIF |= GBIRQ_SERIAL;
		} else
		{
			EndFrame();
		}
		UpdateNextEvent();
	}
}

static inline void _Shift(Int32 *pTime, Int32 iClocks)
{
	if (*pTime == GB_NEVER) return;
	*pTime -= iClocks;
	// times long past stay long past
	if (*pTime < -0x20000000) *pTime = -0x20000000;
}

// moves the origin of time forward
void GbSystem::Rebase(Int32 iClocks)
{
	GbStateT &S = m_State;
	Int32 i;

	S.iNow -= iClocks;
	// the divider has 16 bits
	S.iDivBase -= iClocks;
	while (S.iDivBase < -0x10000 * GB_DOT) S.iDivBase += 0x10000 * GB_DOT;
	_Shift(&S.iTimerSync, iClocks);
	_Shift(&S.iTimerEvent, iClocks);
	_Shift(&S.iReloadTime, iClocks);
	_Shift(&S.iSequenceEvent, iClocks);
	_Shift(&S.iSerialEvent, iClocks);
	_Shift(&S.iDmaEvent, iClocks);
	_Shift(&S.iLineStart, iClocks);
	_Shift(&S.iPpuEvent, iClocks);
	_Shift(&S.iDrawStart, iClocks);
	if (m_pCgb) _Shift(&m_pCgb->State.iWake, iClocks);
	_Shift(&S.Apu.iSync, iClocks);
	_Shift(&S.Apu.iWaveRead, iClocks);
	for (i = 0; i < 4; i++) _Shift(&S.Apu.Chan[i].iNext, iClocks);
}

void GbSystem::EndFrame()
{
	GbStateT &S = m_State;
	Int32 iClocks = m_iFrameEnd;

	SyncTimer(iClocks);
	ApuEndFrame(iClocks);
	Rebase(iClocks);

	S.iSecondFrac += iClocks;
	if (S.iSecondFrac >= GB_CLOCKRATE)
	{
		S.iSecondFrac -= GB_CLOCKRATE;
		S.uUnixTime++;
	}

	m_iFrameEnd = GB_NEVER;
	m_bFrameDone = TRUE;
}

void GbSystem::ExecuteFrame(Emu::SysInputT *pInput, CRenderSurface *pTarget, CMixBuffer *pMixBuf, ModeE eMode)
{
	if (!m_pRom) return;
	if (m_pSgb && m_pSgb->pSnes) SgbExecuteFrame(pInput, pTarget, pMixBuf, eMode);
	else RunFrame(pInput, pTarget, pMixBuf);
}

void GbSystem::RunFrame(Emu::SysInputT *pInput, CRenderSurface *pTarget, CMixBuffer *pMixBuf)
{
	GbStateT &S = m_State;
	Int32 iLength = GB_FRAMECLOCKS;
	Bool bAligned = TRUE;

	SetInput(pInput);

	// the output frame ends just after the picture is complete. Turning the display off and on
	// moves the picture's timing; catch up slowly, so that the sound's pitch does not change audibly
	if (S.Io[GBREG_LCDC] & 0x80)
	{
		Int32 iLines = (GB_SCREEN_HEIGHT + GB_FRAMELINES - S.uLine) % GB_FRAMELINES;
		Int32 iError = S.iLineStart + iLines * GB_LINECLOCKS + 16 * GB_DOT;

		iError %= GB_FRAMECLOCKS;
		if (iError >  GB_FRAMECLOCKS / 2) iError -= GB_FRAMECLOCKS;
		if (iError < -GB_FRAMECLOCKS / 2) iError += GB_FRAMECLOCKS;
		if (iError >  700) {iError =  700; bAligned = FALSE;}
		if (iError < -700) {iError = -700; bAligned = FALSE;}
		iLength += iError;
	}

	// a skipped frame is only left out if it is the whole picture
	m_bDraw = pTarget != NULL || !bAligned || (m_pSgb && m_pSgb->State.nTransferWait);

	m_nSamples = pMixBuf ? pMixBuf->GetOutputSamples() : 0;
	if (m_nSamples < 0) m_nSamples = 0;
	if (m_nSamples > GB_MAXSAMPLES) m_nSamples = GB_MAXSAMPLES;
	m_uSampleScale = (Uint32)(((Uint64)m_nSamples << 24) / (Uint32)iLength);

	m_iFrameEnd  = iLength;
	m_bFrameDone = FALSE;
	UpdateNextEvent();
	Execute();
	m_uFrame++;
	m_uLine = S.uLine;

	if (pMixBuf) ApuMix(pMixBuf);
	if (pTarget) Present(pTarget);
}

//
// picture
//

void GbSystem::Present(CRenderSurface *pTarget)
{
	GbStateT &S = m_State;
	PixelFormatT *pFormat;
	Uint32 Pixel[4];
	Int32 iLine, x, i;

	if (m_pSgb)
	{
		SgbPresent(pTarget);
		return;
	}
	if (m_pCgb)
	{
		CgbPresent(pTarget);
		return;
	}

	pTarget->Lock();
	pTarget->SetLineOffset(0);
	pFormat = pTarget->GetFormat();
	for (i = 0; i < 4; i++)
	{
		Uint32 uRgb = m_ShadeRgb[S.bBlank ? 0 : i];
		Pixel[i] = (((uRgb >> 16) & 0xFF) >> (8 - pFormat->uRedBits)   << pFormat->uRedShift) |
		           (((uRgb >>  8) & 0xFF) >> (8 - pFormat->uGreenBits) << pFormat->uGreenShift) |
		           (((uRgb >>  0) & 0xFF) >> (8 - pFormat->uBlueBits)  << pFormat->uBlueShift);
	}

	for (iLine = 0; iLine < GB_FRAME_HEIGHT; iLine++)
	{
		Uint8 *pLine = pTarget->GetLinePtr(iLine);
		const Uint8 *pSrc;

		if (!pLine) continue;
		if (iLine < GB_FRAME_Y || iLine >= GB_FRAME_Y + GB_SCREEN_HEIGHT)
		{
			memset(pLine, 0, GB_FRAME_WIDTH * pFormat->uBitDepth / 8);
			continue;
		}
		pSrc = S.Picture[S.uFront][iLine - GB_FRAME_Y];
		if (pFormat->uBitDepth == 32)
		{
			Uint32 *pOut = (Uint32 *)pLine;
			memset(pOut, 0, GB_FRAME_X * 4);
			pOut += GB_FRAME_X;
			for (x = 0; x < GB_SCREEN_WIDTH; x++) pOut[x] = Pixel[pSrc[x]];
			memset(pOut + GB_SCREEN_WIDTH, 0, (GB_FRAME_WIDTH - GB_FRAME_X - GB_SCREEN_WIDTH) * 4);
		} else
		if (pFormat->uBitDepth == 16)
		{
			Uint16 *pOut = (Uint16 *)pLine;
			memset(pOut, 0, GB_FRAME_X * 2);
			pOut += GB_FRAME_X;
			for (x = 0; x < GB_SCREEN_WIDTH; x++) pOut[x] = (Uint16)Pixel[pSrc[x]];
			memset(pOut + GB_SCREEN_WIDTH, 0, (GB_FRAME_WIDTH - GB_FRAME_X - GB_SCREEN_WIDTH) * 2);
		}
	}
	pTarget->Unlock();
}

//
// buttons
//

// JOYP as the game reads it: a pressed button is 0, in the rows that are selected
Uint8 GbSystem::ReadJoypad()
{
	Uint32 uSelect = m_State.Io[GBREG_P1] & 0x30;
	Uint32 uKeys = 0, uButtons = m_State.uButtons;
	if (m_pSgb)
	{
		if (m_pSgb->State.uPlayer)
		{
			uButtons = m_pSgb->State.Buttons[m_pSgb->State.uPlayer];
			if (uSelect == 0x30) uKeys = m_pSgb->State.uPlayer;		// which joypad it is
		}
		// a program on the SNES can send the game any buttons, also as an answer
		if (m_pSgb->pSnes && m_pSgb->pSnes->HasPads()) uButtons = m_pSgb->pSnes->GetButtons(m_pSgb->State.uPlayer);
	}
	if (!(uSelect & 0x10)) uKeys |= uButtons & 15;
	if (!(uSelect & 0x20)) uKeys |= uButtons >> 4;
	return (Uint8)(0xC0 | uSelect | (uKeys ^ 15));
}

static Uint8 _GetButtons(Uint16 uPad)
{
	Uint8 uButtons = 0;

	if (uPad == EMUSYS_DEVICE_DISCONNECTED) uPad = 0;
	if (uPad & 0x0100) uButtons |= 0x01;		// right
	if (uPad & 0x0200) uButtons |= 0x02;		// left
	if (uPad & 0x0800) uButtons |= 0x04;		// up
	if (uPad & 0x0400) uButtons |= 0x08;		// down
	if (uPad & 0x00C0) uButtons |= 0x10;		// A: A or X
	if (uPad & 0xC000) uButtons |= 0x20;		// B: B or Y
	if (uPad & 0x2000) uButtons |= 0x40;		// select
	if (uPad & 0x1000) uButtons |= 0x80;		// start
	// the pad cannot press opposite directions
	if ((uButtons & 0x03) == 0x03) uButtons &= ~0x03;
	if ((uButtons & 0x0C) == 0x0C) uButtons &= ~0x0C;
	return uButtons;
}

void GbSystem::SetInput(const Emu::SysInputT *pInput)
{
	Uint8 uOld = ReadJoypad();

	m_State.uButtons = pInput ? _GetButtons(pInput->uPad[0]) : 0;
	if (m_pSgb)
	{
		for (Int32 i = 1; i < 4; i++) m_pSgb->State.Buttons[i] = pInput ? _GetButtons(pInput->uPad[i]) : 0;
	}

	if (uOld & ~ReadJoypad() & 15)
	{
		m_State.uIF |= GBIRQ_JOYPAD;
		m_State.bStop = FALSE;
	}
}

//
// timer: TIMA counts falling edges of one divider bit
//

void GbSystem::SyncTimer(Int32 iTime)
{
	GbStateT &S = m_State;
	if (S.Io[GBREG_TAC] & 4)
	{
		Uint32 uShift = _Gb_TimerShift[S.Io[GBREG_TAC] & 3];
		S.uTima = (Uint8)(S.uTima + (DivCount(iTime) >> uShift) - (DivCount(S.iTimerSync) >> uShift));
	}
	S.iTimerSync = iTime;
}

void GbSystem::ScheduleTimer()
{
	GbStateT &S = m_State;

	if (S.bReload) return;			// already scheduled
	if (S.Io[GBREG_TAC] & 4)
	{
		Uint32 uShift = _Gb_TimerShift[S.Io[GBREG_TAC] & 3];
		Uint32 uCount = ((DivCount(S.iTimerSync) >> uShift) + 256 - S.uTima) << uShift;
		S.iTimerEvent = DivTime(uCount);
	} else
	{
		S.iTimerEvent = GB_NEVER;
	}
}

void GbSystem::TimerEvent()
{
	GbStateT &S = m_State;
	Int32 iTime = S.iTimerEvent;

	SyncTimer(iTime);
	if (S.bReload)
	{
		S.bReload = FALSE;
		S.uTima = S.Io[GBREG_TMA];
		S.uIF |= GBIRQ_TIMER;
		S.iReloadTime = iTime;
		ScheduleTimer();
	} else
	{
		// TIMA is 0 for a machine cycle before it is reloaded
		S.bReload = TRUE;
		S.iTimerEvent = iTime + m_iCycle;
	}
}

// an extra count, when a register write makes the selected bit fall
void GbSystem::IncTima(Int32 iTime)
{
	GbStateT &S = m_State;
	S.uTima++;
	if (S.uTima == 0 && !S.bReload)
	{
		S.bReload = TRUE;
		S.iTimerEvent = iTime + m_iCycle;
	}
}

void GbSystem::WriteTimer(Uint32 uReg, Uint8 uData)
{
	GbStateT &S = m_State;
	Int32 iNow = S.iNow;
	Uint32 uCount = DivCount(iNow);
	Uint32 uTac = S.Io[GBREG_TAC];
	Bool bOldBit = (uTac & 4) && ((uCount >> (_Gb_TimerShift[uTac & 3] - 1)) & 1);

	SyncTimer(iNow);
	switch (uReg)
	{
	case GBREG_DIV:
		S.iDivBase = iNow;
		if (bOldBit) IncTima(iNow);
		ScheduleSequence();
		if (uCount & (0x1000 << m_uDouble)) ApuSequence(iNow);
		break;

	case GBREG_TIMA:
		if (S.iReloadTime == iNow) break;		// the reload wins
		S.uTima = uData;
		S.bReload = FALSE;						// a write just before the reload prevents it
		break;

	case GBREG_TMA:
		S.Io[GBREG_TMA] = uData;
		if (S.iReloadTime == iNow) S.uTima = uData;
		break;

	case GBREG_TAC:
		S.Io[GBREG_TAC] = uData & 7;
		if (bOldBit && !((uData & 4) && ((uCount >> (_Gb_TimerShift[uData & 3] - 1)) & 1))) IncTima(iNow);
		break;
	}
	ScheduleTimer();
	UpdateNextEvent();
}

void GbSystem::ScheduleSequence()
{
	// the 512 Hz sound sequencer: falling edges of divider bit 12, or 13 at double speed
	Uint32 uShift = 13 + m_uDouble;
	m_State.iSequenceEvent = DivTime(((DivCount(m_State.iNow) >> uShift) + 1) << uShift);
}

//
// sprite dma. State: bit 0 = about to start, bit 1 = running
//

void GbSystem::DmaEvent()
{
	GbStateT &S = m_State;
	Uint32 i, uSource;

	if (S.uDmaState & 1)
	{
		uSource = S.uDmaSource << 8;
		if (uSource >= 0xE000) uSource -= 0x2000;		// echo ram
		for (i = 0; i < 0xA0; i++) S.Oam[i] = Peek(uSource + i);
		S.uDmaState = 2;
		S.iDmaEvent += 160 * m_iCycle;
	} else
	{
		S.uDmaState = 0;
		S.iDmaEvent = GB_NEVER;
	}
}

//
// memory
//

// memory as it is, without side effects or the display's locks
Uint8 GbSystem::Peek(Uint32 uAddr)
{
	uAddr &= 0xFFFF;
	if (uAddr >= 0x8000 && uAddr < 0xA000) return m_pVram[uAddr & 0x1FFF];
	if (m_pRead[uAddr >> 12]) return m_pRead[uAddr >> 12][uAddr & 0xFFF];
	if (uAddr < 0x8000) return 0xFF;
	if (uAddr < 0xC000) return ReadCartRam(uAddr);
	if (uAddr < 0xFE00) return m_pRead[13][uAddr & 0xFFF];
	if (uAddr < 0xFEA0) return m_State.Oam[uAddr & 0xFF];
	if (uAddr >= 0xFF80 && uAddr < 0xFFFF) return m_State.Hram[uAddr & 0x7F];
	return 0xFF;
}

Uint8 GbSystem::ReadSlow(Uint32 uAddr)
{
	GbStateT &S = m_State;

	if (uAddr >= 0xFF80) return (uAddr == 0xFFFF) ? S.uIE : S.Hram[uAddr & 0x7F];
	if (uAddr >= 0xFF00) return ReadIo(uAddr & 0x7F);
	if (uAddr >= 0xFE00)
	{
		if ((S.uOamLock & 1) || (S.uDmaState & 2)) return 0xFF;
		if (uAddr < 0xFEA0) return S.Oam[uAddr & 0xFF];
		return m_pCgb ? (Uint8)((uAddr & 0xF0) | ((uAddr >> 4) & 15)) : 0x00;
	}
	if (uAddr >= 0xC000) return m_pRead[13][uAddr & 0xFFF];		// echo of the second half
	if (uAddr >= 0xA000) return ReadCartRam(uAddr);
	if (uAddr >= 0x8000) return (S.uVramLock & 1) ? 0xFF : m_pVram[uAddr & 0x1FFF];
	return 0xFF;
}

void GbSystem::WriteSlow(Uint32 uAddr, Uint8 uData)
{
	GbStateT &S = m_State;

	if (uAddr >= 0xFF80)
	{
		if (uAddr == 0xFFFF) S.uIE = uData; else S.Hram[uAddr & 0x7F] = uData;
	} else
	if (uAddr >= 0xFF00)
	{
		WriteIo(uAddr & 0x7F, uData);
	} else
	if (uAddr >= 0xFE00)
	{
		if (uAddr < 0xFEA0 && !(S.uOamLock & 2) && !(S.uDmaState & 2)) S.Oam[uAddr & 0xFF] = uData;
	} else
	if (uAddr >= 0xC000)
	{
		m_pWrite[13][uAddr & 0xFFF] = uData;
	} else
	if (uAddr >= 0xA000)
	{
		WriteCartRam(uAddr, uData);
	} else
	if (uAddr >= 0x8000)
	{
		if (!(S.uVramLock & 2)) m_pVram[uAddr & 0x1FFF] = uData;
	} else
	{
		WriteMapper(uAddr, uData);
	}
}

Uint8 GbSystem::ReadIo(Uint32 uReg)
{
	GbStateT &S = m_State;

	switch (uReg)
	{
	case GBREG_P1:   return ReadJoypad();
	case GBREG_SB:   return S.Io[GBREG_SB];
	case GBREG_SC:   return S.Io[GBREG_SC] | (HasColors() ? 0x7C : 0x7E);
	case GBREG_DIV:  return (Uint8)(DivCount(S.iNow) >> 8);
	case GBREG_TIMA: SyncTimer(S.iNow); return S.uTima;
	case GBREG_TMA:  return S.Io[GBREG_TMA];
	case GBREG_TAC:  return S.Io[GBREG_TAC] | 0xF8;
	case GBREG_IF:   return S.uIF | 0xE0;
	case GBREG_STAT:
		return (Uint8)(0x80 | S.Io[GBREG_STAT] | S.uMode |
			((S.bCompare && S.bLycLine) ? 4 : 0));
	case GBREG_LCDC: case GBREG_SCY:  case GBREG_SCX:  case GBREG_LY:
	case GBREG_LYC:  case GBREG_DMA:  case GBREG_BGP:  case GBREG_OBP0:
	case GBREG_OBP1: case GBREG_WY:   case GBREG_WX:
		return S.Io[uReg];
	}
	if (uReg >= GBREG_NR10 && uReg < GBREG_LCDC) return ApuRead(uReg);
	return m_pCgb ? CgbRead(uReg) : 0xFF;
}

void GbSystem::WriteIo(Uint32 uReg, Uint8 uData)
{
	GbStateT &S = m_State;

	switch (uReg)
	{
	case GBREG_P1:
		{
			Uint8 uOld = ReadJoypad();
			if (m_pSgb) SgbWriteLines(S.Io[GBREG_P1], uData);
			S.Io[GBREG_P1] = uData & 0x30;
			if (uOld & ~ReadJoypad() & 15) S.uIF |= GBIRQ_JOYPAD;
		}
		break;

	case GBREG_SB:
		S.Io[GBREG_SB] = uData;
		break;

	case GBREG_SC:
		S.Io[GBREG_SC] = uData & (HasColors() ? 0x83 : 0x81);
		S.iSerialEvent = GB_NEVER;
		if ((uData & 0x81) == 0x81)
		{
			// eight periods of the 8192 Hz clock, which is a divider bit; the fast clock is another one
			Uint32 uShift = (S.Io[GBREG_SC] & 2) ? 4 : 9;
			S.iSerialEvent = DivTime(((DivCount(S.iNow) >> uShift) + 8) << uShift);
			if (m_pSerialFunc) m_pSerialFunc(S.Io[GBREG_SB]);
		}
		UpdateNextEvent();
		break;

	case GBREG_DIV: case GBREG_TIMA: case GBREG_TMA: case GBREG_TAC:
		WriteTimer(uReg, uData);
		break;

	case GBREG_IF:
		S.uIF = uData & 0x1F;
		break;

	case GBREG_DMA:
		S.Io[GBREG_DMA] = uData;
		S.uDmaSource = uData;
		// starts after one machine cycle; a transfer that is running goes on until then
		S.uDmaState |= 1;
		S.iDmaEvent = S.iNow + m_iCycle + 1;
		UpdateNextEvent();
		break;

	case GBREG_LCDC: case GBREG_STAT: case GBREG_SCY:  case GBREG_SCX:
	case GBREG_LYC:  case GBREG_BGP:  case GBREG_OBP0: case GBREG_OBP1:
	case GBREG_WY:   case GBREG_WX:
		PpuWrite(uReg, uData);
		break;

	default:
		if (uReg >= GBREG_NR10 && uReg < GBREG_LCDC) ApuWrite(uReg, uData);
		else if (m_pCgb) CgbWrite(uReg, uData);
		break;
	}
}

//
// cartridge
//

void GbSystem::WriteMapper(Uint32 uAddr, Uint8 uData)
{
	GbMapperT &M = m_State.Mapper;

	switch (m_pRom->m_eMapper)
	{
	case GBMAPPER_MBC1:
	case GBMAPPER_MBC1M:
		switch (uAddr >> 13)
		{
		case 0: M.bRamOn = (uData & 15) == 10; break;
		case 1: M.uRomBank = (uData & 31) ? (uData & 31) : 1; break;
		case 2: M.uRamBank = uData & 3; break;
		case 3: M.uMode = uData & 1; break;
		}
		break;

	case GBMAPPER_MBC2:
		if (uAddr >= 0x4000) return;
		if (uAddr & 0x100) M.uRomBank = (uData & 15) ? (uData & 15) : 1;
		else M.bRamOn = (uData & 15) == 10;
		break;

	case GBMAPPER_MBC3:
		switch (uAddr >> 13)
		{
		case 0: M.bRamOn = (uData & 15) == 10; break;
		case 1: M.uRomBank = uData ? uData : 1; break;
		case 2: M.uRamBank = uData & 15; break;
		case 3:
			if (M.uLatch == 0 && uData == 1) {UpdateClock(); memcpy(M.Latched, m_Clock.Reg, 5);}
			M.uLatch = uData;
			break;
		}
		break;

	case GBMAPPER_MBC5:
		switch (uAddr >> 12)
		{
		case 0: case 1: M.bRamOn = (uData & 15) == 10; break;
		case 2: M.uRomBank = (M.uRomBank & 0x100) | uData; break;
		case 3: M.uRomBank = (M.uRomBank & 0xFF) | ((uData & 1) << 8); break;
		case 4: case 5:
			// on cartridges with rumble bit 3 is the motor
			M.uRamBank = uData & ((m_pRom->GetHeader(0x147) >= 0x1C) ? 7 : 15);
			break;
		}
		break;

	case GBMAPPER_HUC1:
		switch (uAddr >> 13)
		{
		case 0: M.bRamOn = uData != 14; break;			// 14 selects the infrared port
		case 1: M.uRomBank = (uData & 63) ? (uData & 63) : 1; break;
		case 2: M.uRamBank = uData & 3; break;
		}
		break;

	default:
		return;
	}
	UpdateBanks();
}

void GbSystem::UpdateBanks()
{
	GbStateT &S = m_State;
	const GbMapperT &M = S.Mapper;
	const Uint8 *pRom = m_pRom->GetData();
	Uint32 uMask = m_pRom->GetBytes() / GBROM_BANKBYTES - 1;
	Uint32 uLow = 0, uHigh = M.uRomBank, uRam = 0, i;
	Uint8 *pRam = NULL;

	switch (m_pRom->m_eMapper)
	{
	case GBMAPPER_NONE:
		uHigh = 1;
		break;
	case GBMAPPER_MBC1:
		uHigh = M.uRomBank | (M.uRamBank << 5);
		if (M.uMode) {uLow = M.uRamBank << 5; uRam = M.uRamBank;}
		break;
	case GBMAPPER_MBC1M:
		uHigh = (M.uRomBank & 15) | (M.uRamBank << 4);
		if (M.uMode) {uLow = M.uRamBank << 4; uRam = M.uRamBank;}
		break;
	case GBMAPPER_MBC3:
	case GBMAPPER_MBC5:
	case GBMAPPER_HUC1:
		uRam = M.uRamBank;
		break;
	default:
		break;
	}

	for (i = 0; i < 4; i++)
	{
		m_pRead[i]     = pRom + (uLow  & uMask) * GBROM_BANKBYTES + i * 0x1000;
		m_pRead[i + 4] = pRom + (uHigh & uMask) * GBROM_BANKBYTES + i * 0x1000;
	}

	// whole 8 KB banks are accessed directly; MBC2's ram and the clock are not
	if (m_uRamBytes >= 0x2000 && (M.bRamOn || m_pRom->m_eMapper == GBMAPPER_NONE) &&
		!(m_pRom->m_eMapper == GBMAPPER_MBC3 && M.uRamBank >= 8))
	{
		pRam = m_pRam + (uRam * 0x2000 & (m_uRamBytes - 1));
	}
	m_pRead[10] = m_pWrite[10] = pRam;
	m_pRead[11] = m_pWrite[11] = pRam ? pRam + 0x1000 : NULL;

	m_pRead[12] = m_pWrite[12] = S.Wram;
	m_pRead[13] = m_pWrite[13] = m_pCgb ? CgbWram(m_pCgb->State.uWramBank) : S.Wram + 0x1000;
	m_pRead[14] = m_pWrite[14] = S.Wram;
}

// cartridge ram that is not a plain 8 KB bank
Uint8 GbSystem::ReadCartRam(Uint32 uAddr)
{
	const GbMapperT &M = m_State.Mapper;
	if (M.bRamOn)
	{
		if (m_pRom->m_eMapper == GBMAPPER_MBC2) return m_pRam[uAddr & 0x1FF] | 0xF0;
		if (m_pRom->m_bClock && M.uRamBank >= 8 && M.uRamBank <= 12) return M.Latched[M.uRamBank - 8];
	}
	return 0xFF;
}

void GbSystem::WriteCartRam(Uint32 uAddr, Uint8 uData)
{
	const GbMapperT &M = m_State.Mapper;
	if (M.bRamOn)
	{
		if (m_pRom->m_eMapper == GBMAPPER_MBC2) m_pRam[uAddr & 0x1FF] = uData | 0xF0;
		if (m_pRom->m_bClock && M.uRamBank >= 8 && M.uRamBank <= 12) SetClockReg(M.uRamBank - 8, uData);
	}
}

//
// the cartridge's clock. Its registers are only brought up to date when the game looks at them or
// sets them; the time that has passed since is known from the time of day
//

static const Uint8 _Gb_ClockMask[5] = {0x3F, 0x3F, 0x1F, 0xFF, 0xC1};

void GbSystem::UpdateClock()
{
	Uint64 uNow  = (Uint64)m_State.uUnixTime * GB_CLOCKRATE + (Uint32)(m_State.iSecondFrac + m_State.iNow);
	Uint64 uThen = (Uint64)m_Clock.uTime * GB_CLOCKRATE + m_Clock.uFrac;
	Uint32 uSeconds = 0, s = m_Clock.Reg[0], m = m_Clock.Reg[1], h = m_Clock.Reg[2];
	Uint32 uDays = m_Clock.Reg[3] | ((m_Clock.Reg[4] & 1) << 8);
	Uint32 uFlags = m_Clock.Reg[4] & 0xC0;

	if (!(uFlags & 0x40) && uNow > uThen)		// not stopped
	{
		Uint64 uPassed = uNow - uThen + m_Clock.uSub;
		uSeconds     = (Uint32)(uPassed / GB_CLOCKRATE);
		m_Clock.uSub = (Uint32)(uPassed % GB_CLOCKRATE);
	}
	m_Clock.uTime = (Uint32)(uNow / GB_CLOCKRATE);
	m_Clock.uFrac = (Uint32)(uNow % GB_CLOCKRATE);

	// a game can set values that do not exist, such as 61 seconds. They count up until the
	// register's bits overflow, and that does not reach the next register
	while (uSeconds > 0 && (s >= 60 || m >= 60 || h >= 24))
	{
		Uint32 uLeft = (s < 60 ? 60 : 64) - s;
		if (uSeconds < uLeft)
		{
			s += uSeconds;
			uSeconds = 0;
			break;
		}
		uSeconds -= uLeft;
		if (s < 60)
		{
			m++;
			if (m == 60)
			{
				m = 0;
				h++;
				if (h == 24) {h = 0; uDays++;}
				h &= 31;
			}
			m &= 63;
		}
		s = 0;
	}

	if (uSeconds > 0)
	{
		s += uSeconds;
		m += s / 60; s %= 60;
		h += m / 60; m %= 60;
		uDays += h / 24; h %= 24;
	}

	if (uDays > 511) uFlags |= 0x80;			// stays set until the game clears it
	m_Clock.Reg[0] = (Uint8)s;
	m_Clock.Reg[1] = (Uint8)m;
	m_Clock.Reg[2] = (Uint8)h;
	m_Clock.Reg[3] = (Uint8)uDays;
	m_Clock.Reg[4] = (Uint8)(uFlags | ((uDays >> 8) & 1));
}

void GbSystem::SetClockReg(Uint32 uReg, Uint8 uData)
{
	UpdateClock();
	m_Clock.Reg[uReg] = uData & _Gb_ClockMask[uReg];
	if (uReg == 0) m_Clock.uSub = 0;			// setting the seconds starts a new second
	StoreClock();
}

static void _Store32(Uint8 *pData, Uint32 uValue)
{
	pData[0] = (Uint8)uValue;
	pData[1] = (Uint8)(uValue >> 8);
	pData[2] = (Uint8)(uValue >> 16);
	pData[3] = (Uint8)(uValue >> 24);
}

// the clock behind the ram in the battery file: five registers and their latched values as
// 32-bit numbers, then the time as a 64-bit number
void GbSystem::StoreClock()
{
	Uint8 *pData = m_pRam + m_uRamBytes;
	Int32 i;
	if (!m_pRam) return;
	for (i = 0; i < 5; i++)
	{
		_Store32(pData + i * 4, m_Clock.Reg[i]);
		_Store32(pData + 20 + i * 4, m_Clock.Reg[i]);
	}
	_Store32(pData + 40, m_Clock.uTime);
	_Store32(pData + 44, 0);
}

void GbSystem::LoadClock()
{
	const Uint8 *pData = m_pRam + m_uRamBytes;
	Int32 i;
	for (i = 0; i < 5; i++) m_Clock.Reg[i] = pData[i * 4] & _Gb_ClockMask[i];
	m_Clock.uTime = pData[40] | (pData[41] << 8) | (pData[42] << 16) | ((Uint32)pData[43] << 24);
	// a time in the future: the host's clock was changed
	if (m_Clock.uTime > m_State.uUnixTime) m_Clock.uTime = m_State.uUnixTime;
	m_Clock.uFrac = 0;
	m_Clock.uSub  = 0;
}

Int32 GbSystem::GetSRAMBytes()
{
	if (!m_pRom || !m_pRam || !m_pRom->m_bBattery) return 0;
	return (Int32)(m_uRamBytes + (m_pRom->m_bClock ? GB_CLOCKBYTES : 0));
}

Uint8 *GbSystem::GetSRAMData()
{
	return (GetSRAMBytes() > 0) ? m_pRam : NULL;
}

void GbSystem::LoadSRAM()
{
	if (m_pRom && m_pRam && m_pRom->m_bClock) LoadClock();
}

//
// states: GbStateT, the cartridge's clock and its ram. For a Super Game Boy also GbSgbStateT,
// GbSgbSnesT, and GbSnesStateT if the game runs a program on the SNES. States from before there were
// such programs end with GbSgbStateT. For a Game Boy Color also GbCgbStateT
//

Int32 GbSystem::GetBaseStateSize()
{
	return (Int32)(sizeof(GbStateT) + sizeof(GbClockT) + m_uRamBytes + (m_pSgb ? sizeof(GbSgbStateT) : m_pCgb ? sizeof(GbCgbStateT) : 0));
}

Int32 GbSystem::GetStateSize()
{
	return GetBaseStateSize() + (m_pSgb ? SgbSnesStateSize() : 0);
}

Bool GbSystem::IsStateSizeValid(Int32 nStateBytes)
{
	Int32 nMore = nStateBytes - GetBaseStateSize();
	if (nMore == 0) return TRUE;
	return m_pSgb && (nMore == (Int32)sizeof(GbSgbSnesT) || nMore == (Int32)(sizeof(GbSgbSnesT) + sizeof(GbSnesStateT)));
}

void GbSystem::SaveState(void *pState, Int32 nStateBytes)
{
	if (!m_pRom || nStateBytes < GetStateSize()) return;
	m_State.uMagic = GBSTATE_MAGIC;
	m_State.uBytes = sizeof(GbStateT);
	memcpy(m_State.Apu.iCarry[0], m_Delta[0], sizeof(m_State.Apu.iCarry[0]));
	memcpy(m_State.Apu.iCarry[1], m_Delta[1], sizeof(m_State.Apu.iCarry[1]));
	memcpy(pState, &m_State, sizeof(GbStateT));
	UpdateClock();
	memcpy((Uint8 *)pState + sizeof(GbStateT), &m_Clock, sizeof(GbClockT));
	memcpy((Uint8 *)pState + sizeof(GbStateT) + sizeof(GbClockT), m_pRam, m_uRamBytes);
	if (m_pSgb)
	{
		Uint8 *pEnd = (Uint8 *)pState + GetBaseStateSize();
		memcpy(pEnd - sizeof(GbSgbStateT), &m_pSgb->State, sizeof(GbSgbStateT));
		SgbSaveSnes(pEnd);
	}
	if (m_pCgb) memcpy((Uint8 *)pState + GetBaseStateSize() - sizeof(GbCgbStateT), &m_pCgb->State, sizeof(GbCgbStateT));
}

// a state file may be damaged: everything used as an index or a loop's limit must be in range
Bool GbSystem::IsStateValid(const GbStateT *pState)
{
	const GbStateT &S = *pState;
	const Uint8 *pPicture = (const Uint8 *)S.Picture;
	Int32 i, j;

	if (S.uMagic != GBSTATE_MAGIC || S.uBytes != sizeof(GbStateT)) return FALSE;
	if (S.iNow < 0 || S.iNow >= GB_FRAMECLOCKS) return FALSE;
	if (S.iSecondFrac < 0 || S.iSecondFrac >= GB_CLOCKRATE) return FALSE;
	if (S.iDivBase > S.iNow || S.iDivBase < -0x10000 * GB_DOT) return FALSE;
	if (S.iTimerSync > S.iNow || S.iTimerSync < S.iDivBase) return FALSE;
	if (S.iTimerEvent < 0 || S.iSequenceEvent < 0 || S.iSerialEvent < 0 || S.iDmaEvent < 0 || S.iPpuEvent < 0) return FALSE;
	if (S.iPpuEvent != GB_NEVER && (S.iLineStart > S.iNow || S.iLineStart < -GB_FRAMECLOCKS)) return FALSE;
	if (S.uPhase >= GBPHASE_NUM || S.uLine >= GB_FRAMELINES || S.uFront > 1) return FALSE;
	if (S.uDrawX > GB_SCREEN_WIDTH || S.bWindowOn > 2 || S.uMode > 3 || S.nObjs > 10 || S.uIF > 0x1F) return FALSE;
	if (S.Apu.uSequence > 7 || S.Apu.iSync > S.iNow || S.Apu.iSync < -GB_FRAMECLOCKS) return FALSE;
	for (i = 0; i < 4; i++)
	{
		const GbChannelT &C = S.Apu.Chan[i];
		if (C.uPeriod > 0x7FF || C.uStep > 31 || C.uVolume > 15 || C.uDigital > 15) return FALSE;
		if (C.bOn && (C.iNext < 0 || C.iNext < S.Apu.iSync)) return FALSE;
	}
	for (i = 0; i < 2; i++)
	{
		Int32 iLevel = 0;
		if (S.Apu.iBias[i] < -0x20000000 || S.Apu.iBias[i] > 0x20000000) return FALSE;
		for (j = 0; j < 4; j++)
		{
			if (S.Apu.Chan[j].iOut[i] < -120 || S.Apu.Chan[j].iOut[i] > 120) return FALSE;
			iLevel += S.Apu.Chan[j].iOut[i] * 256;
		}
		for (j = 0; j < (Int32)(sizeof(S.Apu.iCarry[0]) / sizeof(S.Apu.iCarry[0][0])); j++)
		{
			if (S.Apu.iCarry[i][j] < -0x40000 || S.Apu.iCarry[i][j] > 0x40000) return FALSE;
			iLevel -= S.Apu.iCarry[i][j];
		}
		// the changes that are still to come lead to the channels' present output
		if (S.Apu.iLevel[i] != iLevel) return FALSE;
	}
	for (i = 0; i < (Int32)sizeof(S.Picture); i++) if (pPicture[i] >= (m_pCgb ? GBLAYER_NUM * 4 : 4)) return FALSE;
	return TRUE;
}

void GbSystem::RestoreState(void *pState, Int32 nStateBytes)
{
	Uint32 uUnixTime = m_State.uUnixTime;
	GbClockT Clock;
	Int32 i;

	if (!m_pRom || !IsStateSizeValid(nStateBytes) || !IsStateValid((const GbStateT *)pState)) return;
	if (m_pSgb)
	{
		// (copied first: the ram before it may have any size)
		GbSgbStateT *pNew = (GbSgbStateT *)malloc(sizeof(GbSgbStateT));
		const Uint8 *pEnd = (const Uint8 *)pState + GetBaseStateSize();
		Bool bValid = FALSE;
		if (pNew)
		{
			memcpy(pNew, pEnd - sizeof(GbSgbStateT), sizeof(GbSgbStateT));
			bValid = IsSgbStateValid(pNew) && SgbRestoreSnes(pEnd, nStateBytes - GetBaseStateSize());
			if (bValid) m_pSgb->State = *pNew;
			free(pNew);
		}
		if (!bValid) return;
		m_pSgb->bBorderDrawn = FALSE;
	}
	if (m_pCgb)
	{
		GbCgbStateT *pNew = (GbCgbStateT *)malloc(sizeof(GbCgbStateT));
		Bool bValid = FALSE;
		if (pNew)
		{
			memcpy(pNew, (const Uint8 *)pState + nStateBytes - sizeof(GbCgbStateT), sizeof(GbCgbStateT));
			bValid = IsCgbStateValid(pNew);
			if (bValid) m_pCgb->State = *pNew;
			free(pNew);
		}
		if (!bValid) return;
		CgbUpdate();
	}
	memcpy(&m_State, pState, sizeof(GbStateT));
	memcpy(&Clock, (const Uint8 *)pState + sizeof(GbStateT), sizeof(GbClockT));
	memcpy(m_pRam, (const Uint8 *)pState + sizeof(GbStateT) + sizeof(GbClockT), m_uRamBytes);
	m_State.uUnixTime = uUnixTime;		// the time of day goes on
	if (Clock.uFrac < GB_CLOCKRATE && Clock.uSub < GB_CLOCKRATE)
	{
		for (i = 0; i < 5; i++) Clock.Reg[i] &= _Gb_ClockMask[i];
		m_Clock = Clock;
		StoreClock();
	}
	memset(m_Delta, 0, sizeof(m_Delta));
	memcpy(m_Delta[0], m_State.Apu.iCarry[0], sizeof(m_State.Apu.iCarry[0]));
	memcpy(m_Delta[1], m_State.Apu.iCarry[1], sizeof(m_State.Apu.iCarry[1]));
	UpdateBanks();
	UpdateNextEvent();
}
