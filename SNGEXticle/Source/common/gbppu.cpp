//
// Game Boy display.
//
// The display runs as a few events per line. A line is drawn in one go when it ends; when the game
// writes a register that changes the picture while the line is being output, the pixels up to
// that moment are drawn first, with the old value.
//

#include <string.h>
#include "types.h"
#include "gb.h"

// four pixels of one bit plane, spread to bytes (the leftmost pixel, bit 3, in the first byte)
static const Uint32 _GbPpu_Spread[16] =
{
	0x00000000, 0x01000000, 0x00010000, 0x01010000,
	0x00000100, 0x01000100, 0x00010100, 0x01010100,
	0x00000001, 0x01000001, 0x00010001, 0x01010001,
	0x00000101, 0x01000101, 0x00010101, 0x01010101,
};

#define GBIRQMODE_NONE	0xFF

// sprite pixels: colour 1-3 in bits 0-1 (0: none), the palette in bits 2-4, and
#define GBOBJ_PALETTE	0x04
#define GBOBJ_BEHIND	0x80

// the same for background pixels of colour games, with
#define GBBG_FRONT		0x80

//
// interrupts
//

// the interrupt conditions share one line, and only its rising edge interrupts
void GbSystem::PpuUpdateStat()
{
	GbStateT &S = m_State;
	Uint32 uStat = S.Io[GBREG_STAT];
	Bool bLine;

	if (S.bCompare) S.bLycLine = (S.uCompareLine == S.Io[GBREG_LYC]);

	bLine = ((uStat & 0x40) && S.bLycLine) ||
	        ((uStat & 0x20) && S.uIrqMode == 2) ||
	        ((uStat & 0x10) && S.uIrqMode == 1) ||
	        ((uStat & 0x08) && S.uIrqMode == 0);
	if (bLine && !S.bStatLine) S.uIF |= GBIRQ_STAT;
	S.bStatLine = bLine;
}

//
// line timing
//

void GbSystem::PpuEvent()
{
	GbStateT &S = m_State;

	switch (S.uPhase)
	{
	case GBPHASE_LINE:
		S.iLineStart = S.iPpuEvent;
		S.uLine = (Uint8)((S.uLine + 1) % GB_FRAMELINES);
		S.Io[GBREG_LY] = S.uLine;
		if (S.uLine < GB_SCREEN_HEIGHT)
		{
			S.uMode = 0;
			S.uOamLock = 1;
			if (S.uLine == 0)
			{
				// LY has been 0 for most of the last line: nothing changes for the comparison
				S.bWindowY    = FALSE;
				S.uWindowLine = 0;
				S.uIrqMode    = GBIRQMODE_NONE;
				PpuUpdateStat();
			} else
			{
				// the interrupt is one machine cycle earlier than the mode in STAT
				S.bCompare = FALSE;
				S.uIrqMode = 2;
				PpuUpdateStat();
			}
			S.uPhase    = GBPHASE_OAM;
			S.iPpuEvent = S.iLineStart + 2 * GB_DOT;
		} else
		{
			S.bCompare = FALSE;
			if (S.uLine == GB_SCREEN_HEIGHT)
			{
				// the sprite search interrupt occurs once more
				S.uIrqMode = 2;
				PpuUpdateStat();
			}
			S.uPhase    = GBPHASE_VBLANK;
			S.iPpuEvent = S.iLineStart + 2 * GB_DOT;
		}
		break;

	case GBPHASE_OAM:
		S.uMode    = 2;
		S.uOamLock = 3;
		S.bCompare = TRUE;
		S.uCompareLine = S.uLine;
		if (S.uLine == 0) S.uIrqMode = 2;
		PpuUpdateStat();
		S.uIrqMode = GBIRQMODE_NONE;
		PpuUpdateStat();
		if (S.Io[GBREG_WY] == S.uLine) S.bWindowY = TRUE;
		S.uPhase    = GBPHASE_DRAW;
		S.iPpuEvent = S.iLineStart + 80 * GB_DOT;
		if (m_uHacks & GBHACK_COARSE)
		{
			// straight to mode 3
			S.uPhase    = GBPHASE_DRAWSTAT;
			S.iPpuEvent = S.iLineStart + 84 * GB_DOT;
		}
		break;

	case GBPHASE_DRAW:
		S.uOamLock    = 1;
		S.uVramLock   = 1;
		S.uPhase      = GBPHASE_DRAWSTAT;
		S.iPpuEvent   = S.iLineStart + 84 * GB_DOT;
		break;

	case GBPHASE_DRAWSTAT:
		{
			Int32 nDots;
			S.uMode       = 3;
			S.uOamLock    = 3;
			S.uVramLock   = 3;
			S.uDrawX      = 0;
			S.bWindowOn   = FALSE;
			S.uLineScroll = S.Io[GBREG_SCX] & 7;
			PpuScanObjs();
			nDots = (m_uHacks & GBHACK_COARSE) ? 172 : PpuMode3Dots();
			S.iDrawStart  = S.iLineStart + (84 + 11 + S.uLineScroll) * GB_DOT;
			S.uPhase      = GBPHASE_HBLANK;
			S.iPpuEvent   = S.iLineStart + (81 + nDots) * GB_DOT;
		}
		break;

	case GBPHASE_HBLANK:
		PpuDrawTo(GB_SCREEN_WIDTH);
		if (S.bWindowOn) S.uWindowLine++;
		S.uMode     = 0;
		S.uOamLock  = 0;
		S.uVramLock = 0;
		S.uPhase    = GBPHASE_HBLANKIRQ;
		S.iPpuEvent += GB_DOT;
		if (!(m_uHacks & GBHACK_COARSE)) break;
		// the interrupt at the same time
		// fall through

	case GBPHASE_HBLANKIRQ:
		S.uIrqMode  = 0;
		PpuUpdateStat();
		S.bFirstLine = FALSE;
		S.uPhase    = GBPHASE_LINE;
		S.iPpuEvent = S.iLineStart + GB_LINECLOCKS;
		if (m_pCgb && m_pCgb->State.bVdma)
		{
			// the cpu's access at this moment is still carried out
			m_pCgb->State.bVdmaWaits = TRUE;
			S.uPhase    = GBPHASE_VDMA;
			S.iPpuEvent = S.iNow + 1;
		}
		break;

	case GBPHASE_VDMA:
		S.uPhase    = GBPHASE_LINE;
		S.iPpuEvent = S.iLineStart + GB_LINECLOCKS;
		// not while the cpu stands still
		if (!S.bHalt && m_pCgb && m_pCgb->State.iWake == GB_NEVER) CgbHBlank();
		break;

	case GBPHASE_VBLANK:
		S.bCompare     = TRUE;
		S.uCompareLine = S.uLine;
		if (S.uLine == GB_SCREEN_HEIGHT)
		{
			S.uMode    = 1;
			S.uIrqMode = 1;
			S.uIF |= GBIRQ_VBLANK;

			// the picture is complete. The first one after turning the display on is not shown; a Super
			// Game Boy goes on showing the last one before it
			if (m_bDraw && !(m_pSgb && S.bFirstFrame)) S.uFront ^= 1;
			S.bBlank = S.bFirstFrame;
			S.bFirstFrame = FALSE;
			if (m_pSgb) SgbVBlank();
		}
		S.uPhase    = GBPHASE_LINE;
		S.iPpuEvent = S.iLineStart + GB_LINECLOCKS;
		if (S.uLine == GB_FRAMELINES - 1)
		{
			// the last line's number is only there for a moment
			S.Io[GBREG_LY] = 0;
			S.uPhase    = GBPHASE_LAST;
			S.iPpuEvent = S.iLineStart + 8 * GB_DOT;
		}
		PpuUpdateStat();
		break;

	case GBPHASE_LAST:
		S.bCompare  = FALSE;
		S.uPhase    = GBPHASE_LASTCOMPARE;
		S.iPpuEvent = S.iLineStart + 10 * GB_DOT;
		break;

	case GBPHASE_LASTCOMPARE:
		S.bCompare     = TRUE;
		S.uCompareLine = 0;
		PpuUpdateStat();
		S.uPhase    = GBPHASE_LINE;
		S.iPpuEvent = S.iLineStart + GB_LINECLOCKS;
		break;
	}
}

void GbSystem::PpuEnable()
{
	GbStateT &S = m_State;

	// the first line has no sprite search, and is a little shorter
	S.uLine        = 0;
	S.Io[GBREG_LY] = 0;
	S.uMode        = 0;
	S.uIrqMode     = GBIRQMODE_NONE;
	S.bCompare     = TRUE;
	S.uCompareLine = 0;
	S.bWindowY     = (S.Io[GBREG_WY] == 0);
	S.uWindowLine  = 0;
	S.bFirstFrame  = TRUE;
	S.bFirstLine   = TRUE;
	S.iLineStart   = S.iNow - 4 * GB_DOT;
	S.uPhase       = GBPHASE_DRAW;
	S.iPpuEvent    = S.iLineStart + 82 * GB_DOT;
	PpuUpdateStat();
}

void GbSystem::PpuDisable()
{
	GbStateT &S = m_State;

	S.uLine        = 0;
	S.Io[GBREG_LY] = 0;
	S.uMode        = 0;
	S.uIrqMode     = GBIRQMODE_NONE;
	S.uOamLock     = 0;
	S.uVramLock    = 0;
	S.uDrawX       = GB_SCREEN_WIDTH;
	S.bBlank       = TRUE;
	S.uPhase       = GBPHASE_LINE;
	S.iPpuEvent    = GB_NEVER;
}

void GbSystem::PpuWrite(Uint32 uReg, Uint8 uData)
{
	GbStateT &S = m_State;

	switch (uReg)
	{
	case GBREG_LCDC:
		{
			Uint8 uOld = S.Io[GBREG_LCDC];
			PpuCatchUp();
			S.Io[GBREG_LCDC] = uData;
			if ((uOld ^ uData) & 0x80)
			{
				if (uData & 0x80) PpuEnable(); else PpuDisable();
				UpdateNextEvent();
			}
		}
		break;

	case GBREG_STAT:
		// for a moment all conditions are enabled, except the sprite search. Not on a Color
		if (!m_pCgb && (S.Io[GBREG_LCDC] & 0x80) && !S.bStatLine && (S.uIrqMode < 2 || S.uPhase == GBPHASE_OAM || S.bLycLine))
		{
			S.uIF |= GBIRQ_STAT;
			S.bStatLine = TRUE;
		}
		S.Io[GBREG_STAT] = uData & 0x78;
		if (S.Io[GBREG_LCDC] & 0x80) PpuUpdateStat();
		break;

	case GBREG_LYC:
		S.Io[GBREG_LYC] = uData;
		if (S.Io[GBREG_LCDC] & 0x80) PpuUpdateStat();
		break;

	default:
		PpuCatchUp();
		S.Io[uReg] = uData;
		break;
	}
}

//
// sprites
//

// finds the sprites on the line and draws them into ObjLine
void GbSystem::PpuScanObjs()
{
	GbStateT &S = m_State;
	Uint32 uHeight = (S.Io[GBREG_LCDC] & 4) ? 16 : 8;
	const Uint8 *Found[10], *InOrder[10];
	const Uint8 * const *ppDraw = HasColors() ? InOrder : Found;
	const Uint8 *pObj = S.Oam;
	Int32 nFound = 0, i, j;

	for (i = 0; i < 40 && nFound < 10; i++, pObj += 4)
	{
		Uint32 uRow = (Uint32)S.uLine + 16 - pObj[0];
		if (uRow >= uHeight) continue;

		// keep them sorted: the leftmost is on top, then the first in memory
		for (j = nFound; j > 0 && Found[j - 1][1] > pObj[1]; j--) Found[j] = Found[j - 1];
		Found[j] = pObj;
		InOrder[nFound++] = pObj;
	}

	S.nObjs = (Uint8)nFound;
	for (i = 0; i < nFound; i++) S.ObjX[i] = Found[i][1];
	if (!nFound || !m_bDraw) return;

	memset(S.ObjLine, 0, sizeof(S.ObjLine));
	for (i = nFound - 1; i >= 0; i--)
	{
		const Uint8 *pDraw = ppDraw[i];		// in colour games the first in memory is on top
		Uint32 uX = pDraw[1], uTile = pDraw[2], uAttr = pDraw[3];
		Uint32 uRow = (Uint32)S.uLine + 16 - pDraw[0];
		Uint32 uLo, uHi, uFlags;
		const Uint8 *pTile;
		Uint8 *pOut;

		if (uX == 0 || uX >= GB_SCREEN_WIDTH + 8) continue;
		if (uAttr & 0x40) uRow = uHeight - 1 - uRow;
		if (uHeight == 16) uTile &= 0xFE;
		if (HasColors())
		{
			pTile  = (uAttr & 0x08) ? m_pCgb->State.Vram : S.Vram;
			uFlags = (uAttr & GBOBJ_BEHIND) | ((uAttr & 7) * GBOBJ_PALETTE);
		} else
		{
			pTile  = S.Vram;
			uFlags = (uAttr & GBOBJ_BEHIND) | ((uAttr & 0x10) ? GBOBJ_PALETTE : 0);
		}
		pTile += uTile * 16 + uRow * 2;
		uLo = pTile[0];
		uHi = pTile[1];
		pOut = S.ObjLine + uX;
		for (j = 0; j < 8; j++)
		{
			Uint32 uBit = (uAttr & 0x20) ? j : 7 - j;
			Uint32 uColor = ((uLo >> uBit) & 1) | (((uHi >> uBit) & 1) << 1);
			if (uColor) pOut[j] = (Uint8)(uColor | uFlags);
		}
	}
}

// the length of mode 3: whatever makes the pixel output wait is added
Int32 GbSystem::PpuMode3Dots()
{
	GbStateT &S = m_State;
	Uint32 uLcdc = S.Io[GBREG_LCDC];
	Int32 nDots = 172 + S.uLineScroll + (S.bFirstLine ? 2 : 0);
	Int32 iWindow = 1000;
	Uint32 uLastTile = ~0u;
	Int32 i;

	if ((uLcdc & m_uWindowBits) == m_uWindowBits && S.bWindowY && S.Io[GBREG_WX] < 167)
	{
		iWindow = S.Io[GBREG_WX] + 1;		// as a sprite position
		nDots += 6;
	}

	// (a Color looks for sprites even if they are turned off)
	if ((uLcdc & 2) || m_pCgb)
	{
		for (i = 0; i < S.nObjs; i++)
		{
			Int32 iX = S.ObjX[i];
			Uint32 uPixel, uTile;

			if (iX >= GB_SCREEN_WIDTH + 8) break;
			// where the sprite's left edge is within its background or window tile
			uPixel = (iX >= iWindow) ? (Uint32)(iX - iWindow) + 0x1000 : (Uint32)(iX + S.uLineScroll);
			uTile = uPixel >> 3;
			nDots += 6;
			// the first one in a tile waits for the tile
			if (uTile != uLastTile)
			{
				if (iX == 0) nDots += 5;
				else if ((uPixel & 7) < 5) nDots += 5 - (uPixel & 7);
			}
			uLastTile = uTile;
		}
	}
	return nDots;
}

//
// drawing
//

void GbSystem::PpuCatchUp()
{
	GbStateT &S = m_State;
	if (S.uPhase == GBPHASE_HBLANK && !(m_uHacks & GBHACK_COARSE))
	{
		Int32 iX = (S.iNow - S.iDrawStart) / GB_DOT;

		// a window that starts left of the picture is recognised before the first pixel
		if (S.uDrawX == 0 && !S.bWindowOn && S.bWindowY && S.Io[GBREG_WX] < 6 &&
			(S.Io[GBREG_LCDC] & m_uWindowBits) == m_uWindowBits && iX + 12 > (Int32)S.Io[GBREG_WX])
		{
			S.bWindowOn = TRUE;
			S.uWindowX  = S.Io[GBREG_WX];
		}
		PpuDrawTo(iX < GB_SCREEN_WIDTH ? iX : GB_SCREEN_WIDTH);
	}
}

static inline Uint32 _Mirror(Uint32 uByte)
{
	uByte = ((uByte & 0x0F) << 4) | (uByte >> 4);
	uByte = ((uByte & 0x33) << 2) | ((uByte >> 2) & 0x33);
	return ((uByte & 0x55) << 1) | ((uByte >> 1) & 0x55);
}

// colour numbers of background or window pixels iX to iEnd
void GbSystem::PpuDrawTiles(Int32 iX, Int32 iEnd, Bool bWindow, Uint8 *pOut)
{
	const GbStateT &S = m_State;
	Uint32 uLcdc = S.Io[GBREG_LCDC];
	Uint32 uSrcX, uSrcY, uCol, uFine;
	const Uint8 *pMap;
	Uint32 Pixels[2 * (GB_SCREEN_WIDTH / 8 + 2)];
	Uint32 *pPixels = Pixels;
	Int32 nPixels;
	Bool bColor = HasColors();

	if (bWindow)
	{
		uSrcX = (Uint32)(iX + 7 - S.uWindowX);
		uSrcY = S.uWindowLine;
		pMap  = S.Vram + ((uLcdc & 0x40) ? 0x1C00 : 0x1800);
	} else
	{
		uSrcX = (Uint32)iX + (S.Io[GBREG_SCX] & 0xF8) + S.uLineScroll;
		uSrcY = (S.uLine + S.Io[GBREG_SCY]) & 0xFF;
		pMap  = S.Vram + ((uLcdc & 0x08) ? 0x1C00 : 0x1800);
	}
	pMap += (uSrcY >> 3) * 32;
	uCol  = uSrcX >> 3;
	uFine = uSrcX & 7;

	for (nPixels = -(Int32)uFine; nPixels < iEnd - iX; nPixels += 8)
	{
		const Uint8 *pEntry = pMap + (uCol++ & 31);
		Uint32 uTile = *pEntry;
		const Uint8 *pTile;
		Uint32 uLo, uHi;

		if (!(uLcdc & 0x10)) uTile = 0x100 + (Uint32)(Int32)(Int8)uTile;	// tiles 0x080-0x17F
		pTile = S.Vram + uTile * 16 + (uSrcY & 7) * 2;
		if (bColor)
		{
			// the attributes are at the same place in the second bank
			Uint32 uAttr = m_pCgb->State.Vram[pEntry - S.Vram];
			Uint32 uFlags = ((uAttr & 7) * GBOBJ_PALETTE + (uAttr & GBBG_FRONT)) * 0x01010101;

			if (uAttr & 0x40) pTile += 14 - (Int32)(uSrcY & 7) * 4;
			if (uAttr & 0x08) pTile = m_pCgb->State.Vram + (pTile - S.Vram);
			uLo = pTile[0];
			uHi = pTile[1];
			if (uAttr & 0x20)
			{
				uLo = _Mirror(uLo);
				uHi = _Mirror(uHi);
			}
			pPixels[0] = _GbPpu_Spread[uLo >> 4] | (_GbPpu_Spread[uHi >> 4] << 1) | uFlags;
			pPixels[1] = _GbPpu_Spread[uLo & 15] | (_GbPpu_Spread[uHi & 15] << 1) | uFlags;
			pPixels += 2;
			continue;
		}
		uLo = pTile[0];
		uHi = pTile[1];
		pPixels[0] = _GbPpu_Spread[uLo >> 4] | (_GbPpu_Spread[uHi >> 4] << 1);
		pPixels[1] = _GbPpu_Spread[uLo & 15] | (_GbPpu_Spread[uHi & 15] << 1);
		pPixels += 2;
	}
	memcpy(pOut, (const Uint8 *)Pixels + uFine, iEnd - iX);
}

// draws the line up to (not including) pixel iEnd
void GbSystem::PpuDrawTo(Int32 iEnd)
{
	GbStateT &S = m_State;
	Uint32 uLcdc = S.Io[GBREG_LCDC];
	Int32 iX = S.uDrawX, iWindow = iEnd, x;
	Uint8 Line[GB_SCREEN_WIDTH];
	Uint8 *pOut;
	Uint8 Shade[4];
	Uint32 uBgp = S.Io[GBREG_BGP];

	if (iEnd <= iX || S.uLine >= GB_SCREEN_HEIGHT) return;

	// where the window starts, or goes on
	if ((uLcdc & m_uWindowBits) != m_uWindowBits)
	{
		// turned off within the line: it only comes back where it starts again
		if (S.bWindowOn) S.bWindowOn = 2;
	} else
	{
		if (S.bWindowOn == 1)
		{
			iWindow = iX;
		} else
		if (S.bWindowY)
		{
			Int32 iStart = (Int32)S.Io[GBREG_WX] - 7;
			if (iStart < 0 && iX == 0) iStart = 0;
			if (iStart >= iX && iStart < iEnd)
			{
				iWindow     = iStart;
				if (S.bWindowOn == 2) S.uWindowLine++;
				S.bWindowOn = 1;
				S.uWindowX  = S.Io[GBREG_WX];
			}
		}
	}

	S.uDrawX = (Uint8)iEnd;
	if (!m_bDraw) return;

	if ((uLcdc & 1) || HasColors())
	{
		if (iWindow > iX)   PpuDrawTiles(iX, iWindow, FALSE, Line);
		if (iWindow < iEnd) PpuDrawTiles(iWindow, iEnd, TRUE, Line + (iWindow - iX));
	} else
	{
		memset(Line, 0, iEnd - iX);
	}

	if (HasColors())
	{
		PpuDrawColors(iX, iEnd, Line);
		return;
	}

	for (x = 0; x < 4; x++) Shade[x] = (uBgp >> (x * 2)) & 3;
	if (!(uLcdc & 1)) Shade[0] = 0;
	pOut = S.Picture[S.uFront ^ 1][S.uLine];

	if (S.nObjs && (uLcdc & 2))
	{
		const Uint8 *pObj = S.ObjLine + 8;
		Uint32 uLayer0 = m_pCgb ? GBLAYER_OBJ0 * 4 : 0, uLayer1 = m_pCgb ? GBLAYER_OBJ1 * 4 : 0;
		for (x = iX; x < iEnd; x++)
		{
			Uint32 uColor = Line[x - iX], uObj = pObj[x];
			if (uObj && !((uObj & GBOBJ_BEHIND) && uColor))
			{
				Uint32 uPalette = S.Io[(uObj & GBOBJ_PALETTE) ? GBREG_OBP1 : GBREG_OBP0];
				pOut[x] = (Uint8)(((uPalette >> ((uObj & 3) * 2)) & 3) | ((uObj & GBOBJ_PALETTE) ? uLayer1 : uLayer0));
			} else
			{
				pOut[x] = Shade[uColor];
			}
		}
	} else
	{
		for (x = iX; x < iEnd; x++) pOut[x] = Shade[Line[x - iX]];
	}
}

// the pixels of a colour game
void GbSystem::PpuDrawColors(Int32 iX, Int32 iEnd, const Uint8 *pLine)
{
	const GbStateT &S = m_State;
	const GbCgbStateT &C = m_pCgb->State;
	Uint16 *pOut = m_pCgb->State.Picture[S.uFront ^ 1][S.uLine];
	Uint32 uLcdc = S.Io[GBREG_LCDC];
	Int32 x;

	if (S.nObjs && (uLcdc & 2))
	{
		const Uint8 *pObj = S.ObjLine + 8;
		// without LCDC bit 0, sprites are always in front
		Uint32 uBehind = (uLcdc & 1) ? 0x80 : 0;
		for (x = iX; x < iEnd; x++)
		{
			Uint32 uColor = *pLine++, uObj = pObj[x];
			if (uObj && !((uColor & 3) && ((uColor | uObj) & uBehind))) pOut[x] = C.ObjColors[uObj & 31];
			else pOut[x] = C.BgColors[uColor & 31];
		}
	} else
	{
		for (x = iX; x < iEnd; x++) pOut[x] = C.BgColors[*pLine++ & 31];
	}
}
