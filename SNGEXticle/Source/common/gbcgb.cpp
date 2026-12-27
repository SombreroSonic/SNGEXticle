//
// Game Boy Color: what it adds to the Game Boy.
//
// A colour game has eight background and eight sprite palettes, a second video ram bank with more
// tiles and an attribute for each place of the tile maps, more work ram, a cpu that can run at
// double speed, and a dma for video ram. The display itself is in gbppu.cpp.
//
// A game without colour runs as on a Game Boy, but its shades are looked up in three palettes: one
// for the background and two for the sprites. The console's start-up program picks them by the game's
// name; that table is not included here. The palettes to choose from are original.
//
// Written from Pan Docs (https://gbdev.io/pandocs/, CC0).
//

#include <stdlib.h>
#include <string.h>
#include "types.h"
#include "gb.h"
#include "gbrom.h"
#include "rendersurface.h"

#define GBCGB_MAGIC			0x31434247		// "GBC1"

// a block of 16 bytes keeps the cpu waiting for 32 dots, at either speed
#define GBCGB_BLOCKCLOCKS	(32 * GB_DOT)

// how long the cpu stops to change its speed, in periods of its new clock
#define GBCGB_SWITCHTICKS	0x20008

#define RGB15(_r, _g, _b)	((_r) | ((_g) << 5) | ((_b) << 10))

static const Uint16 _GbCgb_Palettes[GBCGB_PALETTES][GBLAYER_NUM][4] =
{
	{	// leafy background, red and blue sprites
		{RGB15(31, 31, 30), RGB15(17, 27, 14), RGB15( 5, 15, 12), RGB15( 1,  3,  5)},
		{RGB15(31, 31, 30), RGB15(31, 20, 15), RGB15(23,  6,  6), RGB15( 5,  1,  2)},
		{RGB15(31, 31, 30), RGB15(15, 21, 31), RGB15( 6,  9, 23), RGB15( 1,  1,  6)},
	},
	{	// sea
		{RGB15(30, 31, 31), RGB15(14, 24, 30), RGB15( 6, 12, 23), RGB15( 1,  2,  8)},
		{RGB15(31, 31, 29), RGB15(31, 24, 11), RGB15(24, 11,  3), RGB15( 6,  2,  0)},
		{RGB15(31, 31, 29), RGB15(18, 29, 13), RGB15( 4, 17,  7), RGB15( 0,  4,  2)},
	},
	{	// evening
		{RGB15(31, 30, 26), RGB15(30, 20, 10), RGB15(20,  8,  8), RGB15( 5,  1,  5)},
		{RGB15(31, 31, 29), RGB15(12, 25, 27), RGB15( 3, 12, 18), RGB15( 0,  2,  6)},
		{RGB15(31, 31, 29), RGB15(29, 16, 25), RGB15(17,  5, 16), RGB15( 4,  0,  5)},
	},
	{	// stone
		{RGB15(31, 30, 28), RGB15(23, 21, 18), RGB15(12, 11, 11), RGB15( 2,  2,  3)},
		{RGB15(31, 31, 29), RGB15(31, 18, 14), RGB15(22,  5,  5), RGB15( 5,  1,  1)},
		{RGB15(31, 31, 29), RGB15(16, 27, 14), RGB15( 4, 15,  7), RGB15( 0,  3,  2)},
	},
	{	// no colour
		{RGB15(31, 31, 31), RGB15(21, 21, 21), RGB15(10, 10, 10), RGB15( 0,  0,  0)},
		{RGB15(31, 31, 31), RGB15(21, 21, 21), RGB15(10, 10, 10), RGB15( 0,  0,  0)},
		{RGB15(31, 31, 31), RGB15(21, 21, 21), RGB15(10, 10, 10), RGB15( 0,  0,  0)},
	},
};

static const Char * const _GbCgb_PaletteNames[GBCGB_PALETTES] = {"leaves", "sea", "evening", "stone", "grey"};

//
// reset
//

// works out what depends on the registers
void GbSystem::CgbUpdate()
{
	m_uDouble     = (m_pCgb && m_pCgb->State.bDouble) ? 1 : 0;
	m_iCycle      = GB_MCYCLE >> m_uDouble;
	m_pVram       = (m_pCgb && m_pCgb->State.uVramBank) ? m_pCgb->State.Vram : m_State.Vram;
	// in colour games LCDC bit 0 has another meaning
	m_uWindowBits = HasColors() ? 0x20 : 0x21;
}

Uint8 *GbSystem::CgbWram(Uint32 uBank)
{
	return (uBank < 2) ? m_State.Wram + 0x1000 : m_pCgb->State.Wram + (uBank - 2) * 0x1000;
}

// called when the rest of the console has been reset
void GbSystem::CgbReset()
{
	GbStateT &S = m_State;
	GbCgbStateT &C = m_pCgb->State;
	Uint32 uNoise = 0x2545F491, i;

	memset(&C, 0, sizeof(C));
	C.uMagic      = GBCGB_MAGIC;
	C.bColor      = (m_pRom->GetHeader(0x143) & 0x80) != 0;
	C.uWramBank   = 1;
	C.uVdmaBlocks = 0x7F;
	C.iWake       = GB_NEVER;
	for (i = 0; i < sizeof(C.Wram); i++)
	{
		uNoise = uNoise * 1664525 + 1013904223;
		C.Wram[i] = (Uint8)(uNoise >> 24);
	}
	for (i = 0; i < GBCGB_COLORS; i++) C.BgColors[i] = C.ObjColors[i] = 0x7FFF;

	S.Cpu.A = 0x11; S.Cpu.F = 0x80;
	S.Cpu.B = 0x00; S.Cpu.C = 0x00;
	if (C.bColor)
	{
		S.Cpu.D = 0xFF; S.Cpu.E = 0x56;
		S.Cpu.H = 0x00; S.Cpu.L = 0x0D;
	} else
	{
		// for games of the console's maker, the sum of the title is left in B
		Uint8 uMaker = m_pRom->GetHeader(0x14B);
		if (uMaker == 0x01 || (uMaker == 0x33 && m_pRom->GetHeader(0x144) == '0' && m_pRom->GetHeader(0x145) == '1'))
		{
			for (i = 0x134; i <= 0x143; i++) S.Cpu.B = (Uint8)(S.Cpu.B + m_pRom->GetHeader(i));
		}
		S.Cpu.D = 0x00; S.Cpu.E = 0x08;
		S.Cpu.H = 0x00; S.Cpu.L = 0x7C;
		C.uPriority = 1;
	}
	S.Io[GBREG_DMA] = 0x00;
	S.iDivBase = -(C.bColor ? 0x1E9C : 0x2674) * GB_DOT;
	S.Io[GBREG_P1] = 0x30;

	CgbUpdate();
	SetPalette(m_iPalette);
	C.uBgIndex  = 0x88;			// behind what it has written
	C.uObjIndex = 0x90;
}

void GbSystem::SetPalette(Int32 iPalette)
{
	if (iPalette < 0 || iPalette >= GBCGB_PALETTES) iPalette = 0;
	m_iPalette = iPalette;
	if (!m_pCgb || m_pCgb->State.bColor) return;
	memcpy(m_pCgb->State.BgColors, _GbCgb_Palettes[iPalette][GBLAYER_BG], 4 * sizeof(Uint16));
	memcpy(m_pCgb->State.ObjColors, _GbCgb_Palettes[iPalette][GBLAYER_OBJ0], 8 * sizeof(Uint16));
}

const Char *GbSystem::GetPaletteName(Int32 iPalette)
{
	return (iPalette >= 0 && iPalette < GBCGB_PALETTES) ? _GbCgb_PaletteNames[iPalette] : "";
}

//
// video ram dma
//

// copies 16 bytes
void GbSystem::CgbVdmaCopy()
{
	GbCgbStateT &C = m_pCgb->State;
	Uint32 uSource = C.uVdmaSource, uTarget = C.uVdmaTarget, i;

	if (!(m_State.uVramLock & 2))
	{
		Uint8 *pOut = m_pVram + (uTarget & 0x1FF0);
		// it cannot read video ram, and what is above work ram reads as cartridge ram
		if (uSource >= 0xE000) uSource -= 0x4000;
		for (i = 0; i < 16; i++) pOut[i] = ((uSource >> 13) == 4) ? 0xFF : Peek(uSource + i);
	}
	C.uVdmaSource = (Uint16)(C.uVdmaSource + 16);
	C.uVdmaTarget = (Uint16)(uTarget + 16);

	C.uVdmaBlocks = (C.uVdmaBlocks - 1) & 0x7F;
}

// the transfer's block for this line, if there is one. The cpu waits meanwhile
void GbSystem::CgbHBlank()
{
	GbCgbStateT &C = m_pCgb->State;
	if (!C.bVdmaWaits) return;
	C.bVdmaWaits = FALSE;
	CgbVdmaCopy();
	if (C.uVdmaBlocks == 0x7F || !C.uVdmaTarget) C.bVdma = FALSE;
	m_State.iNow += GBCGB_BLOCKCLOCKS + (m_uDouble ? 2 : 4) * GB_DOT;
}

//
// speed
//

// a stop instruction. Returns FALSE if it is not one that changes the speed
Bool GbSystem::CgbSwitchSpeed()
{
	GbStateT &S = m_State;
	GbCgbStateT &C = m_pCgb->State;

	if (C.iWake != GB_NEVER) return TRUE;		// it has changed already
	if (!C.bColor || !C.bArmed || (ReadJoypad() & 15) != 15) return FALSE;

	WriteTimer(GBREG_DIV, 0);
	C.bArmed   = FALSE;
	C.bDouble ^= 1;
	CgbUpdate();
	S.iDivBase   = S.iNow;
	S.iTimerSync = S.iNow;
	ScheduleTimer();
	ScheduleSequence();
	UpdateNextEvent();
	if (!(S.uIF & S.uIE)) C.iWake = S.iNow + (GBCGB_SWITCHTICKS << (1 - m_uDouble));
	return TRUE;
}

// the cpu waits after a speed change, or until an interrupt. Returns whether that is over; else it goes on
// in the next frame
Bool GbSystem::CgbPause()
{
	GbStateT &S = m_State;
	GbCgbStateT &C = m_pCgb->State;

	while (S.iNow < C.iWake && !m_bFrameDone && !(S.uIF & S.uIE))
	{
		Int32 iWait = ((m_iNextEvent < C.iWake) ? m_iNextEvent : C.iWake) - S.iNow;
		Tick(iWait > m_iCycle ? (iWait + m_iCycle - 1) & ~(m_iCycle - 1) : m_iCycle);
	}
	if (S.iNow < C.iWake && !(S.uIF & S.uIE)) return FALSE;
	C.iWake = GB_NEVER;
	CgbHBlank();
	Tick(0);
	return TRUE;
}

//
// registers
//

Uint8 GbSystem::CgbRead(Uint32 uReg)
{
	const GbCgbStateT &C = m_pCgb->State;

	// these exist for all games
	switch (uReg)
	{
	case GBREG_FF72:
	case GBREG_FF72 + 1:
		return C.Extra[uReg - GBREG_FF72];
	case GBREG_FF75:
		return C.Extra[3] | 0x8F;
	case GBREG_PCM12:
		ApuSync(m_State.iNow);
		return (Uint8)(m_State.Apu.Chan[0].uDigital | (m_State.Apu.Chan[1].uDigital << 4));
	case GBREG_PCM34:
		ApuSync(m_State.iNow);
		return (Uint8)(m_State.Apu.Chan[2].uDigital | (m_State.Apu.Chan[3].uDigital << 4));
	case GBREG_VBK:
		return C.uVramBank | 0xFE;
	case GBREG_BCPS:
		return C.uBgIndex | 0x40;
	case GBREG_OCPS:
		return C.uObjIndex | 0x40;
	}
	if (!C.bColor) return 0xFF;

	switch (uReg)
	{
	case GBREG_KEY1:     return (Uint8)((C.bDouble << 7) | 0x7E | C.bArmed);
	case GBREG_VDMA + 4: return (Uint8)((C.bVdma ? 0 : 0x80) | C.uVdmaBlocks);
	case GBREG_RP:       return C.uInfrared | 0x3E;		// (nothing is received)
	case GBREG_OPRI:     return C.uPriority | 0xFE;
	case GBREG_SVBK:     return C.uWramReg | 0xF8;
	case GBREG_FF72 + 2: return C.Extra[2];
	case GBREG_BCPD:
	case GBREG_OCPD:
		{
			Uint32 uIndex = (uReg == GBREG_BCPD) ? C.uBgIndex : C.uObjIndex;
			Uint32 uColor = ((uReg == GBREG_BCPD) ? C.BgColors : C.ObjColors)[(uIndex >> 1) & 31];
			if (m_State.uVramLock & 1) return 0xFF;
			return (Uint8)((uIndex & 1) ? uColor >> 8 : uColor);
		}
	}
	return 0xFF;
}

void GbSystem::CgbWrite(Uint32 uReg, Uint8 uData)
{
	GbStateT &S = m_State;
	GbCgbStateT &C = m_pCgb->State;

	if (uReg == GBREG_FF72 || uReg == GBREG_FF72 + 1)
	{
		C.Extra[uReg - GBREG_FF72] = uData;
		return;
	}
	if (uReg == GBREG_FF75)
	{
		C.Extra[3] = uData & 0x70;
		return;
	}
	if (!C.bColor) return;

	switch (uReg)
	{
	case GBREG_KEY1:
		C.bArmed = uData & 1;
		break;

	case GBREG_VBK:
		C.uVramBank = uData & 1;
		CgbUpdate();
		break;

	case GBREG_SVBK:
		C.uWramReg  = uData & 7;
		C.uWramBank = C.uWramReg ? C.uWramReg : 1;
		m_pRead[13] = m_pWrite[13] = CgbWram(C.uWramBank);
		break;

	case GBREG_VDMA + 0: C.uVdmaSource = (Uint16)((C.uVdmaSource & 0x00F0) | (uData << 8)); break;
	case GBREG_VDMA + 1: C.uVdmaSource = (Uint16)((C.uVdmaSource & 0xFF00) | (uData & 0xF0)); break;
	case GBREG_VDMA + 2: C.uVdmaTarget = (Uint16)((C.uVdmaTarget & 0x00F0) | (uData << 8)); break;
	case GBREG_VDMA + 3: C.uVdmaTarget = (Uint16)((C.uVdmaTarget & 0xFF00) | (uData & 0xF0)); break;
	case GBREG_VDMA + 4:
		if (uData & 0x80)
		{
			// a block in each horizontal blank. If there is one now, or the display is off, the first
			// is copied at once
			C.uVdmaBlocks = uData & 0x7F;
			C.bVdma       = TRUE;
			C.bVdmaWaits  = !(S.Io[GBREG_LCDC] & 0x80) || (S.uMode == 0 && !S.uVramLock && S.uPhase != GBPHASE_OAM && S.uPhase != GBPHASE_VDMA);
			CgbHBlank();
			Tick(0);
		} else
		if (C.bVdma)
		{
			// ends a transfer that is running
			C.bVdma = FALSE;
		} else
		{
			// everything at once
			C.uVdmaBlocks = uData & 0x7F;
			do
			{
				CgbVdmaCopy();
				Tick(GBCGB_BLOCKCLOCKS);
			} while (C.uVdmaBlocks != 0x7F && C.uVdmaTarget);
			C.uVdmaBlocks = 0x7F;
			Tick((m_uDouble ? 2 : 8) * GB_DOT);
		}
		break;

	case GBREG_RP:
		C.uInfrared = uData & 0xC1;
		break;

	case GBREG_BCPS: C.uBgIndex  = uData & 0xBF; break;
	case GBREG_OCPS: C.uObjIndex = uData & 0xBF; break;
	case GBREG_BCPD:
	case GBREG_OCPD:
		{
			Uint8  *pIndex = (uReg == GBREG_BCPD) ? &C.uBgIndex : &C.uObjIndex;
			Uint16 *pColor = &((uReg == GBREG_BCPD) ? C.BgColors : C.ObjColors)[(*pIndex >> 1) & 31];
			if (!(S.uVramLock & 2))
			{
				if (*pIndex & 1) *pColor = (Uint16)((*pColor & 0x00FF) | (uData << 8));
				else *pColor = (Uint16)((*pColor & 0xFF00) | uData);
			}
			if (*pIndex & 0x80) *pIndex = 0x80 | ((*pIndex + 1) & 0x3F);
		}
		break;

	case GBREG_OPRI:
		C.uPriority = uData & 1;
		break;

	case GBREG_FF72 + 2:
		C.Extra[2] = uData;
		break;
	}
}

//
// picture
//

// the pixel for each colour
static void _MakeTable(Uint32 *pTable, const PixelFormatT *pFormat, Bool bLcd)
{
	for (Uint32 uColor = 0; uColor < 0x8000; uColor++)
	{
		Uint32 uR = uColor & 31, uG = (uColor >> 5) & 31, uB = (uColor >> 10) & 31;
		Uint32 uPixel;

		if (bLcd)
		{
			// the screen's colours are pale: each part also lets some light of the others through.
			// (The weights are out of 100)
			Uint32 uR2 = uR * 80 + uG * 15 + uB * 5;
			Uint32 uG2 = uR * 8  + uG * 76 + uB * 16;
			Uint32 uB2 = uR * 9  + uG * 17 + uB * 74;
			uR = uR2 * 255 / 3100;
			uG = uG2 * 255 / 3100;
			uB = uB2 * 255 / 3100;
		} else
		{
			uR = (uR << 3) | (uR >> 2);
			uG = (uG << 3) | (uG >> 2);
			uB = (uB << 3) | (uB >> 2);
		}
		uPixel = ((uR >> (8 - pFormat->uRedBits))   << pFormat->uRedShift) |
		         ((uG >> (8 - pFormat->uGreenBits)) << pFormat->uGreenShift) |
		         ((uB >> (8 - pFormat->uBlueBits))  << pFormat->uBlueShift);
		if (pFormat->uBitDepth == 16) ((Uint16 *)pTable)[uColor] = (Uint16)uPixel;
		else pTable[uColor] = uPixel;
	}
}

template<class PixelT> static void _DrawLine(PixelT *pOut, const PixelT *pTable, const Uint16 *pColors, const Uint8 *pShades, const Uint16 *pLayers)
{
	Int32 x;

	memset(pOut, 0, GB_FRAME_X * sizeof(PixelT));
	pOut += GB_FRAME_X;
	if (pColors)
	{
		for (x = 0; x < GB_SCREEN_WIDTH; x++) pOut[x] = pTable[pColors[x] & 0x7FFF];
	} else
	{
		for (x = 0; x < GB_SCREEN_WIDTH; x++) pOut[x] = pTable[pLayers[pShades[x]] & 0x7FFF];
	}
	memset(pOut + GB_SCREEN_WIDTH, 0, (GB_FRAME_WIDTH - GB_FRAME_X - GB_SCREEN_WIDTH) * sizeof(PixelT));
}

void GbSystem::CgbPresent(CRenderSurface *pTarget)
{
	const GbStateT &S = m_State;
	const GbCgbStateT &C = m_pCgb->State;
	static const Uint8 _NoShades[GB_SCREEN_WIDTH] = {0};
	const PixelFormatT *pFormat;
	Uint16 Layers[GBLAYER_NUM * 4];
	Uint32 uKey;
	Int32 iLine;

	pTarget->Lock();
	pTarget->SetLineOffset(0);
	pFormat = pTarget->GetFormat();

	uKey = 0x80000000 | (m_bLcdColors ? 0x40000000 : 0) | (pFormat->uBitDepth << 15) | (pFormat->uRedShift << 10) |
	       (pFormat->uGreenShift << 5) | pFormat->uBlueShift;
	if (m_pCgb->uTableKey != uKey)
	{
		_MakeTable(m_pCgb->Table, pFormat, m_bLcdColors);
		m_pCgb->uTableKey = uKey;
	}

	memcpy(Layers + GBLAYER_BG * 4, C.BgColors, 4 * sizeof(Uint16));
	memcpy(Layers + GBLAYER_OBJ0 * 4, C.ObjColors, 8 * sizeof(Uint16));
	if (S.bBlank) Layers[0] = C.bColor ? 0x7FFF : C.BgColors[0];

	for (iLine = 0; iLine < GB_FRAME_HEIGHT; iLine++)
	{
		Uint8 *pLine = pTarget->GetLinePtr(iLine);
		Int32 iY = iLine - GB_FRAME_Y;
		const Uint16 *pColors = NULL;
		const Uint8 *pShades = _NoShades;

		if (!pLine) continue;
		if (iY < 0 || iY >= GB_SCREEN_HEIGHT)
		{
			memset(pLine, 0, GB_FRAME_WIDTH * pFormat->uBitDepth / 8);
			continue;
		}
		if (!S.bBlank)
		{
			if (C.bColor) pColors = C.Picture[S.uFront][iY];
			else pShades = S.Picture[S.uFront][iY];
		}
		if (pFormat->uBitDepth == 32) _DrawLine((Uint32 *)pLine, m_pCgb->Table, pColors, pShades, Layers);
		else if (pFormat->uBitDepth == 16) _DrawLine((Uint16 *)pLine, (const Uint16 *)m_pCgb->Table, pColors, pShades, Layers);
	}
	pTarget->Unlock();
}

//
// states
//

Bool GbSystem::IsCgbStateValid(const GbCgbStateT *pState)
{
	const GbCgbStateT &C = *pState;
	if (C.uMagic != GBCGB_MAGIC || C.bColor != ((m_pRom->GetHeader(0x143) & 0x80) != 0)) return FALSE;
	if (C.bDouble > 1 || C.bArmed > 1 || C.uVramBank > 1 || C.uPriority > 1) return FALSE;
	if (C.iWake < 0) return FALSE;
	if (C.uWramBank < 1 || C.uWramBank > 7 || C.uWramReg > 7 || C.uVdmaBlocks > 0x7F) return FALSE;
	return TRUE;
}
