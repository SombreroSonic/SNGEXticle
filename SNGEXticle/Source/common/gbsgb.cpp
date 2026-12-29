//
// Super Game Boy: the functions that the adapter's software on the SNES offers to a Game Boy game.
//
// A game sends command packets through the joypad register: colours for the four shades, which part
// of the screen uses which colours, a border, and input from up to four joypads. Larger data goes
// through the picture: the adapter reads it from a frame that shows the data as tiles.
//
// The commands are carried out directly here; there is no SNES behind them and none of the adapter's
// own software. So there are no sound effects or music from the SNES (SOUND, SOU_TRN) and none of its
// built-in borders. The speed is that of the Super Game Boy 2, which runs like a Game Boy.
//
// The exception are games that send a program for the SNES (DATA_TRN, JUMP): gbsnes.cpp runs it.
//
// Written from Pan Docs (https://gbdev.io/pandocs/, CC0).
//

#include <stdlib.h>
#include <string.h>
#include "types.h"
#include "gb.h"
#include "gbrom.h"
#include "gbsnes.h"
#include "mixbuffer.h"
#include "rendersurface.h"

#define GBSGB_MAGIC		0x32424753		// "SGB2"

enum GbSgbCommandE
{
	GBSGB_PAL01    = 0x00,
	GBSGB_PAL23    = 0x01,
	GBSGB_PAL03    = 0x02,
	GBSGB_PAL12    = 0x03,
	GBSGB_ATTR_BLK = 0x04,
	GBSGB_ATTR_LIN = 0x05,
	GBSGB_ATTR_DIV = 0x06,
	GBSGB_ATTR_CHR = 0x07,
	GBSGB_PAL_SET  = 0x0A,
	GBSGB_PAL_TRN  = 0x0B,
	GBSGB_ICON_EN  = 0x0E,
	GBSGB_DATA_SND = 0x0F,
	GBSGB_DATA_TRN = 0x10,
	GBSGB_MLT_REQ  = 0x11,
	GBSGB_JUMP     = 0x12,
	GBSGB_CHR_TRN  = 0x13,
	GBSGB_PCT_TRN  = 0x14,
	GBSGB_ATTR_TRN = 0x15,
	GBSGB_ATTR_SET = 0x16,
	GBSGB_MASK_EN  = 0x17,
};

enum GbSgbEnabledE
{
	GBSGBENABLED_NONE,
	GBSGBENABLED_ALL,
	GBSGBENABLED_PADS,			// the game has turned the commands off; reading more joypads still works
};

enum GbSgbMaskE
{
	GBSGBMASK_OFF,
	GBSGBMASK_FREEZE,
	GBSGBMASK_BLACK,
	GBSGBMASK_COLOR0,
};

// a pulse in the packet receiver: both lines high in between
#define GBSGB_IDLE		0xFF

static inline Uint16 _Get16(const Uint8 *pData)
{
	return (Uint16)(pData[0] | (pData[1] << 8));
}

Bool GbSystem::HasSgbBorder()
{
	return m_pSgb && m_pSgb->State.bBorder;
}

void GbSystem::SgbReset()
{
	GbSgbStateT &G = m_pSgb->State;

	GbSnes::Destroy(m_pSgb->pSnes);
	memset(m_pSgb, 0, sizeof(*m_pSgb));
	G.uMagic = GBSGB_MAGIC;
	G.uBit   = GBSGB_IDLE;
	// the functions are only there for cartridges that ask for them
	G.bEnabled = (m_pRom->GetHeader(0x146) == 0x03 && m_pRom->GetHeader(0x14B) == 0x33) ? GBSGBENABLED_ALL : GBSGBENABLED_NONE;
}

//
// packets
//

// a write to the joypad register's two select lines
void GbSystem::SgbWriteLines(Uint8 uOld, Uint8 uNew)
{
	GbSgbStateT &G = m_pSgb->State;

	uOld &= 0x30;
	uNew &= 0x30;
	if (!G.bEnabled || uOld == uNew) return;

	// deselecting the buttons goes on to the next joypad
	if (!(uOld & 0x20) && (uNew & 0x20)) G.uPlayer = (G.uPlayer + 1) & G.uPlayers;
	if (G.bEnabled != GBSGBENABLED_ALL) return;

	switch (uNew)
	{
	case 0x00:
		G.uBit   = 0;
		G.bReady = FALSE;
		break;

	case 0x30:
		G.bReady = TRUE;
		break;

	default:
		if (G.uBit == GBSGB_IDLE || !G.bReady) break;
		G.bReady = FALSE;
		if (G.uBit < 128)
		{
			Uint8 *pByte = &G.Packet[G.nPackets * 16 + G.uBit / 8];
			*pByte = (Uint8)((*pByte >> 1) | ((uNew == 0x10) ? 0x80 : 0));
			G.uBit++;
			break;
		}

		// the stop bit
		G.uBit = GBSGB_IDLE;
		if (uNew != 0x20) {G.nPackets = 0; break;}
		if (m_pSgb->pSnes) m_pSgb->pSnes->SendPacket(&G.Packet[G.nPackets * 16]);
		G.nPackets++;
		if (G.nPackets >= (G.Packet[0] & 7))
		{
			SgbCommand();
			G.nPackets = 0;
		}
		break;
	}
}

// colours 1-3 of a palette
static void _SetColors(GbSgbStateT *pState, Uint32 uPalette, const Uint8 *pData)
{
	for (Int32 i = 1; i < 4; i++) pState->Palette[uPalette][i] = _Get16(pData + (i - 1) * 2) & 0x7FFF;
}

// The first colours of a game: palettes that it has not set yet are grey
static void _StartColors(GbSgbStateT *pState)
{
	static const Uint16 _Grey[4] = {0x7FFF, 0x56B5, 0x294A, 0x0000};
	if (pState->bColors) return;
	for (Int32 i = 0; i < 4; i++) memcpy(pState->Palette[i], _Grey, sizeof(_Grey));
	pState->bColors = TRUE;
}

static void _SetPalettes(GbSgbStateT *pState, Uint32 uFirst, Uint32 uSecond)
{
	const Uint8 *pData = pState->Packet + 1;
	_StartColors(pState);
	// colour 0 is the backdrop, which all palettes share
	pState->uBackdrop = _Get16(pData) & 0x7FFF;
	_SetColors(pState, uFirst, pData + 2);
	_SetColors(pState, uSecond, pData + 8);
}

static void _SetAttrFile(GbSgbStateT *pState, Uint32 uFile)
{
	const Uint8 *pData;
	Int32 i;
	if (uFile >= GBSGB_ATTRFILES) return;
	pData = pState->AttrFile[uFile];
	for (i = 0; i < GBSGB_CELLS; i++) pState->Attr[i] = (pData[i / 4] >> (6 - (i & 3) * 2)) & 3;
}

void GbSystem::SgbCommand()
{
	GbSgbStateT &G = m_pSgb->State;
	const Uint8 *pData = G.Packet + 1;
	Int32 nBytes = G.nPackets * 16 - 1;
	Uint32 uCommand = G.Packet[0] >> 3;
	Int32 i, x, y;

	switch (uCommand)
	{
	case GBSGB_PAL01: _SetPalettes(&G, 0, 1); break;
	case GBSGB_PAL23: _SetPalettes(&G, 2, 3); break;
	case GBSGB_PAL03: _SetPalettes(&G, 0, 3); break;
	case GBSGB_PAL12: _SetPalettes(&G, 1, 2); break;

	case GBSGB_PAL_SET:
		_StartColors(&G);
		for (i = 3; i >= 0; i--)
		{
			const Uint8 *pPalette = G.SysPalette[_Get16(pData + i * 2) & 0x1FF];
			G.uBackdrop = _Get16(pPalette) & 0x7FFF;
			_SetColors(&G, i, pPalette + 2);
		}
		if (pData[8] & 0x80) _SetAttrFile(&G, pData[8] & 0x3F);
		if (pData[8] & 0x40) G.uMask = GBSGBMASK_OFF;
		break;

	case GBSGB_ATTR_BLK:
		for (i = 0; i < pData[0] && 1 + (i + 1) * 6 <= nBytes; i++)
		{
			const Uint8 *pSet = pData + 1 + i * 6;
			Uint32 uParts = pSet[0] & 7;
			Uint32 uIn = pSet[1] & 3, uEdge = (pSet[1] >> 2) & 3, uOut = (pSet[1] >> 4) & 3;
			Int32 iX1 = pSet[2] & 31, iY1 = pSet[3] & 31, iX2 = pSet[4] & 31, iY2 = pSet[5] & 31;

			// with only the inside or only the outside, the edge gets the same colours
			if (uParts == 1) {uParts = 3; uEdge = uIn;}
			if (uParts == 4) {uParts = 6; uEdge = uOut;}
			for (y = 0; y < GBSGB_ROWS; y++)
			{
				for (x = 0; x < GBSGB_COLUMNS; x++)
				{
					Uint8 *pCell = &G.Attr[y * GBSGB_COLUMNS + x];
					if (x < iX1 || x > iX2 || y < iY1 || y > iY2)
					{
						if (uParts & 4) *pCell = (Uint8)uOut;
					} else
					if (x == iX1 || x == iX2 || y == iY1 || y == iY2)
					{
						if (uParts & 2) *pCell = (Uint8)uEdge;
					} else
					{
						if (uParts & 1) *pCell = (Uint8)uIn;
					}
				}
			}
		}
		break;

	case GBSGB_ATTR_LIN:
		for (i = 0; i < pData[0] && 1 + i < nBytes; i++)
		{
			Int32 iLine = pData[1 + i] & 31;
			Uint8 uPalette = (pData[1 + i] >> 5) & 3;
			if (pData[1 + i] & 0x80)
			{
				if (iLine < GBSGB_ROWS) memset(&G.Attr[iLine * GBSGB_COLUMNS], uPalette, GBSGB_COLUMNS);
			} else
			if (iLine < GBSGB_COLUMNS)
			{
				for (y = 0; y < GBSGB_ROWS; y++) G.Attr[y * GBSGB_COLUMNS + iLine] = uPalette;
			}
		}
		break;

	case GBSGB_ATTR_DIV:
		for (y = 0; y < GBSGB_ROWS; y++)
		{
			for (x = 0; x < GBSGB_COLUMNS; x++)
			{
				Int32 iPos = ((pData[0] & 0x40) ? y : x) - (pData[1] & 31);
				G.Attr[y * GBSGB_COLUMNS + x] = (pData[0] >> (iPos > 0 ? 0 : iPos < 0 ? 2 : 4)) & 3;
			}
		}
		break;

	case GBSGB_ATTR_CHR:
		{
			Int32 nCells = _Get16(pData + 2);
			x = pData[0];
			y = pData[1];
			if (x >= GBSGB_COLUMNS || y >= GBSGB_ROWS) break;
			for (i = 0; i < nCells && 5 + i / 4 < nBytes; i++)
			{
				G.Attr[y * GBSGB_COLUMNS + x] = (pData[5 + i / 4] >> (6 - (i & 3) * 2)) & 3;
				if (pData[4] & 1)
				{
					if (++y == GBSGB_ROWS) {y = 0; if (++x == GBSGB_COLUMNS) x = 0;}
				} else
				{
					if (++x == GBSGB_COLUMNS) {x = 0; if (++y == GBSGB_ROWS) y = 0;}
				}
			}
		}
		break;

	case GBSGB_ATTR_SET:
		_SetAttrFile(&G, pData[0] & 0x3F);
		if (pData[0] & 0x40) G.uMask = GBSGBMASK_OFF;
		break;

	case GBSGB_MASK_EN:
		if ((pData[0] & 3) == GBSGBMASK_FREEZE && G.uMask != GBSGBMASK_FREEZE)
		{
			memcpy(G.Frozen, m_State.Picture[m_State.uFront], sizeof(G.Frozen));
		}
		G.uMask = pData[0] & 3;
		break;

	case GBSGB_MLT_REQ:
		G.uPlayers = pData[0] & 3;
		if (G.uPlayers == 2) G.uPlayer++;		// (not a useful setting, but this is what it does)
		G.uPlayer &= G.uPlayers;
		break;

	case GBSGB_ICON_EN:
		// bit 2 ends all commands; the others are about the adapter's own menus
		if (pData[0] & 4) G.bEnabled = GBSGBENABLED_PADS;
		break;

	case GBSGB_DATA_SND:
		// kept for the case that the game starts a program. An older one for the same place is replaced
		if (m_pSgb->pSnes) break;
		{
			GbSgbSnesT &N = m_pSgb->Snes;
			for (i = 0; i < N.nSends; i++) if (!memcmp(N.Sends[i], G.Packet, 5)) break;
			if (i == N.nSends && N.nSends == GBSGB_MAXSENDS) i = 0;
			if (i < N.nSends)
			{
				N.nSends--;
				memmove(N.Sends[i], N.Sends[i + 1], (N.nSends - i) * sizeof(N.Sends[0]));
			}
			memcpy(N.Sends[N.nSends++], G.Packet, sizeof(N.Sends[0]));
		}
		break;

	case GBSGB_JUMP:
		SgbStartSnes();
		break;

	case GBSGB_DATA_TRN:
		if (!SgbStartSnes()) break;
		// fall through
	case GBSGB_PAL_TRN:
	case GBSGB_CHR_TRN:
	case GBSGB_PCT_TRN:
	case GBSGB_ATTR_TRN:
		// the data is in the first picture that starts after the command. If the display is off, or
		// was just turned on, that is the next one that is shown
		G.uTransfer     = (Uint8)uCommand;
		G.uTransferArg  = pData[0];
		G.nTransferWait = ((m_State.Io[GBREG_LCDC] & 0x80) && !m_State.bFirstFrame) ? 2 : 1;
		break;

	default:
		break;
	}
}

//
// transfers through the picture
//

// a picture is complete
void GbSystem::SgbVBlank()
{
	GbSgbStateT &G = m_pSgb->State;
	const Uint8 *pPicture = (const Uint8 *)m_State.Picture[m_State.uFront];
	Uint8 Data[0x1000];
	Uint8 *pOut = Data;
	Int32 iTile, iRow, x;

	if (m_State.bBlank || !G.nTransferWait || --G.nTransferWait) return;

	// 256 tiles, 20 in a row; the shades are the tile data's two bit planes
	for (iTile = 0; iTile < 256; iTile++)
	{
		const Uint8 *pPixel = pPicture + (iTile / GBSGB_COLUMNS) * 8 * GB_SCREEN_WIDTH + (iTile % GBSGB_COLUMNS) * 8;
		for (iRow = 0; iRow < 8; iRow++, pPixel += GB_SCREEN_WIDTH)
		{
			Uint32 uLo = 0, uHi = 0;
			for (x = 0; x < 8; x++)
			{
				uLo = (uLo << 1) | (pPixel[x] & 1);
				uHi = (uHi << 1) | (pPixel[x] >> 1);
			}
			*pOut++ = (Uint8)uLo;
			*pOut++ = (Uint8)uHi;
		}
	}

	switch (G.uTransfer)
	{
	case GBSGB_DATA_TRN:
		if (m_pSgb->pSnes) m_pSgb->pSnes->SendTransfer(Data);
		break;
	case GBSGB_PAL_TRN:
		memcpy(G.SysPalette, Data, sizeof(G.SysPalette));
		break;
	case GBSGB_ATTR_TRN:
		memcpy(G.AttrFile, Data, sizeof(G.AttrFile));
		break;
	case GBSGB_CHR_TRN:
		memcpy(G.BorderTiles + (G.uTransferArg & 1) * 0x1000, Data, 0x1000);
		m_pSgb->bBorderDrawn = FALSE;
		break;
	case GBSGB_PCT_TRN:
		memcpy(G.BorderMap, Data, sizeof(G.BorderMap));
		memcpy(G.BorderPalette, Data + 0x800, sizeof(G.BorderPalette));
		G.bBorder = TRUE;
		m_pSgb->bBorderDrawn = FALSE;
		break;
	}
}

//
// picture
//

// the border as 8-bit pixels: 0 is transparent, else palette * 16 + colour
void GbSystem::SgbDrawBorder()
{
	GbSgbStateT &G = m_pSgb->State;
	Int32 iCell, y, x;

	memset(m_pSgb->bCovered, 0, sizeof(m_pSgb->bCovered));
	for (iCell = 0; iCell < 32 * 28; iCell++)
	{
		Uint32 uEntry = _Get16(G.BorderMap + iCell * 2);
		const Uint8 *pTile = G.BorderTiles + (uEntry & 0xFF) * 32;
		Uint32 uPalette = ((uEntry >> 10) & 3) << 4;
		Int32 iX = (iCell & 31) * 8, iY = (iCell >> 5) * 8;

		for (y = 0; y < 8; y++)
		{
			const Uint8 *pRow = pTile + ((uEntry & 0x8000) ? 7 - y : y) * 2;
			Uint8 *pOut = m_pSgb->Border[iY + y] + iX;
			for (x = 0; x < 8; x++)
			{
				Uint32 uBit = (uEntry & 0x4000) ? x : 7 - x;
				Uint32 uColor = ((pRow[0] >> uBit) & 1) | (((pRow[1] >> uBit) & 1) << 1) |
				                (((pRow[16] >> uBit) & 1) << 2) | (((pRow[17] >> uBit) & 1) << 3);
				pOut[x] = (Uint8)(uColor ? uColor | uPalette : 0);
				if (uColor && iX >= GB_FRAME_X && iX < GB_FRAME_X + GB_SCREEN_WIDTH) m_pSgb->bCovered[iY + y] = TRUE;
			}
		}
	}
	m_pSgb->bBorderDrawn = TRUE;
}

template<class PixelT> static void _LookUp(PixelT *pOut, const Uint8 *pIn, Int32 nPixels, const Uint32 *pColors)
{
	for (Int32 x = 0; x < nPixels; x++) pOut[x] = (PixelT)pColors[pIn[x]];
}

template<class PixelT> static void _DrawFrame(CRenderSurface *pTarget, const GbSgbT *pSgb, const Uint8 *pPicture, const Uint32 Screen[4][4], const Uint32 *pBorder)
{
	const Int32 iRight = GB_FRAME_X + GB_SCREEN_WIDTH;
	Int32 iLine, i, x;

	for (iLine = 0; iLine < GB_FRAME_HEIGHT; iLine++)
	{
		PixelT *pOut = (PixelT *)pTarget->GetLinePtr(iLine);
		const Uint8 *pEdge = pSgb->Border[iLine];
		Int32 iY = iLine - GB_FRAME_Y;

		if (!pOut) continue;
		if (iY < 0 || iY >= GB_SCREEN_HEIGHT)
		{
			_LookUp(pOut, pEdge, GB_FRAME_WIDTH, pBorder);
			continue;
		}
		_LookUp(pOut, pEdge, GB_FRAME_X, pBorder);
		_LookUp(pOut + iRight, pEdge + iRight, GB_FRAME_WIDTH - iRight, pBorder);

		const Uint8 *pAttr = pSgb->State.Attr + (iY >> 3) * GBSGB_COLUMNS;
		const Uint8 *pIn = pPicture + iY * GB_SCREEN_WIDTH;
		for (i = 0; i < GBSGB_COLUMNS; i++, pIn += 8) _LookUp(pOut + GB_FRAME_X + i * 8, pIn, 8, Screen[pAttr[i]]);

		if (pSgb->bCovered[iLine])
		{
			// parts of the border that are in front of the game
			for (x = GB_FRAME_X; x < iRight; x++) if (pEdge[x]) pOut[x] = (PixelT)pBorder[pEdge[x]];
		}
	}
}

static Uint32 _Pixel(const PixelFormatT *pFormat, Uint32 uR, Uint32 uG, Uint32 uB)
{
	return ((uR >> (8 - pFormat->uRedBits))   << pFormat->uRedShift) |
	       ((uG >> (8 - pFormat->uGreenBits)) << pFormat->uGreenShift) |
	       ((uB >> (8 - pFormat->uBlueBits))  << pFormat->uBlueShift);
}

static Uint32 _Pixel15(const PixelFormatT *pFormat, Uint32 uColor)
{
	Uint32 uR = uColor & 31, uG = (uColor >> 5) & 31, uB = (uColor >> 10) & 31;
	return _Pixel(pFormat, (uR << 3) | (uR >> 2), (uG << 3) | (uG >> 2), (uB << 3) | (uB >> 2));
}

// the 256x224 picture as the SNES shows it
void GbSystem::SgbPresent(CRenderSurface *pTarget)
{
	GbSgbStateT &G = m_pSgb->State;
	const PixelFormatT *pFormat;
	const Uint8 *pPicture = (const Uint8 *)m_State.Picture[m_State.uFront];
	Uint32 Screen[4][4], Border[64];
	Int32 i, j;

	if (IsSnesPicture()) return;		// it was drawn while its frame ran
	if (!m_pSgb->bBorderDrawn) SgbDrawBorder();

	pTarget->Lock();
	pTarget->SetLineOffset(0);
	pFormat = pTarget->GetFormat();

	for (i = 0; i < 4; i++)
	{
		for (j = 0; j < 4; j++)
		{
			if (G.bColors) Screen[i][j] = _Pixel15(pFormat, j ? G.Palette[i][j] : G.uBackdrop);
			else Screen[i][j] = _Pixel(pFormat, (m_ShadeRgb[j] >> 16) & 0xFF, (m_ShadeRgb[j] >> 8) & 0xFF, m_ShadeRgb[j] & 0xFF);
		}
	}
	for (i = 0; i < 64; i++) Border[i] = _Pixel15(pFormat, _Get16(G.BorderPalette + i * 2) & 0x7FFF);
	Border[0] = G.bBorder ? Screen[0][0] : 0;

	if (G.uMask == GBSGBMASK_FREEZE)
	{
		pPicture = (const Uint8 *)G.Frozen;
	} else
	if (G.uMask != GBSGBMASK_OFF)
	{
		Uint32 uPixel = (G.uMask == GBSGBMASK_BLACK) ? 0 : Screen[0][0];
		for (i = 0; i < 4; i++) for (j = 0; j < 4; j++) Screen[i][j] = uPixel;
	}

	if (pFormat->uBitDepth == 32)
	{
		_DrawFrame<Uint32>(pTarget, m_pSgb, pPicture, Screen, Border);
	} else
	if (pFormat->uBitDepth == 16)
	{
		_DrawFrame<Uint16>(pTarget, m_pSgb, pPicture, Screen, Border);
	}
	pTarget->Unlock();
}

//
// programs on the SNES
//

Bool GbSystem::IsSnesPicture()
{
	return m_pSgb && m_pSgb->pSnes && m_pSgb->pSnes->IsView();
}

// the command that starts it is also its first packet
Bool GbSystem::SgbStartSnes()
{
	GbSgbSnesT &N = m_pSgb->Snes;
	Int32 i;

	if (m_pSgb->pSnes) return TRUE;
	m_pSgb->pSnes = GbSnes::Create();
	if (!m_pSgb->pSnes) return FALSE;
	for (i = 0; i < N.nSends; i++)
	{
		const Uint8 *pSend = N.Sends[i];
		m_pSgb->pSnes->WriteRam(pSend[1] | (pSend[2] << 8) | (pSend[3] << 16), pSend + 5, pSend[4] < 11 ? pSend[4] : 11);
	}
	N.nSends = 0;
	N.bSnes  = TRUE;
	m_pSgb->pSnes->SendPacket(m_pSgb->State.Packet);
	return TRUE;
}

// adds the sound of the two consoles
class CGbSnesMix : public CMixBuffer
{
	CMixBuffer	*m_pOut;
	Uint32		m_uSampleRate, m_nSampleBits, m_nChannels;
	Int32		m_nSamples;
	Int32		m_iPos;
	Int16		m_Mix[2][GB_MAXSAMPLES];

	void Add(Int16 *pMix, const Int16 *pIn, Int32 nSamples)
	{
		for (Int32 i = 0; i < nSamples; i++)
		{
			Int32 iSum = pMix[i] + pIn[i];
			pMix[i] = (Int16)(iSum > 32767 ? 32767 : iSum < -32768 ? -32768 : iSum);
		}
	}

public:
	CGbSnesMix(CMixBuffer *pOut)
	{
		m_pOut = pOut;
		m_iPos = 0;
		pOut->GetFormat(&m_uSampleRate, &m_nSampleBits, &m_nChannels);
		m_nSamples = pOut->GetOutputSamples();
		if (m_nSamples > GB_MAXSAMPLES) m_nSamples = GB_MAXSAMPLES;
		if (m_nSamples < 0) m_nSamples = 0;
		memset(m_Mix, 0, sizeof(m_Mix));
	}
	void Rewind() {m_iPos = 0;}
	void Send() {if (m_nSamples > 0) m_pOut->OutputSamplesStereo(m_Mix[0], m_Mix[1], m_nSamples);}

	virtual void GetFormat(Uint32 *puSampleRate, Uint32 *pnSampleBits, Uint32 *pnChannels)
	{
		*puSampleRate = m_uSampleRate;
		*pnSampleBits = m_nSampleBits;
		*pnChannels   = m_nChannels;
	}
	virtual Int32 GetOutputSamples() {return m_nSamples;}
	virtual void OutputSamplesMono(Int16 *pSamples, Int32 nSamples) {OutputSamplesStereo(pSamples, pSamples, nSamples);}
	virtual void OutputSamplesStereo(Int16 *pLeft, Int16 *pRight, Int32 nSamples)
	{
		if (nSamples > m_nSamples - m_iPos) nSamples = m_nSamples - m_iPos;
		if (nSamples <= 0) return;
		Add(m_Mix[0] + m_iPos, pLeft, nSamples);
		Add(m_Mix[1] + m_iPos, pRight, nSamples);
		m_iPos += nSamples;
	}
};

void GbSystem::SgbExecuteFrame(Emu::SysInputT *pInput, CRenderSurface *pTarget, CMixBuffer *pMixBuf, ModeE eMode)
{
	GbSnes *pSnes = m_pSgb->pSnes;
	Bool bView = pSnes->IsView();
	CMixBuffer Silence;
	CGbSnesMix Mix(pMixBuf ? pMixBuf : &Silence);
	CMixBuffer *pMix = pMixBuf ? &Mix : NULL;

	// the firmware asks for a picture that no command has announced
	if (pSnes->IsWaiting() && !m_pSgb->State.nTransferWait)
	{
		m_pSgb->State.uTransfer     = GBSGB_DATA_TRN;
		m_pSgb->State.nTransferWait = 1;
	}

	if (pSnes->IsGameHeld())
	{
		m_pSgb->bHeld = TRUE;
		m_uFrame++;
	} else
	{
		if (m_pSgb->bHeld) ResetConsole();
		m_pSgb->bHeld = FALSE;
		RunFrame(pInput, bView ? NULL : pTarget, pMix);
	}
	Mix.Rewind();
	pSnes->ExecuteFrame(pInput, (const Uint8 *)m_State.Picture[m_State.uFront], bView ? pTarget : NULL, pMix, eMode);
	if (pMix) Mix.Send();
}

Int32 GbSystem::SgbSnesStateSize()
{
	return (Int32)(sizeof(GbSgbSnesT) + (m_pSgb->pSnes ? sizeof(GbSnesStateT) : 0));
}

void GbSystem::SgbSaveSnes(Uint8 *pState)
{
	memcpy(pState, &m_pSgb->Snes, sizeof(GbSgbSnesT));
	if (m_pSgb->pSnes)
	{
		// (copied: the ram before it may have any size)
		GbSnesStateT *pCopy = (GbSnesStateT *)calloc(1, sizeof(GbSnesStateT));
		if (!pCopy) {pState[0] = FALSE; return;}
		m_pSgb->pSnes->SaveState(pCopy);
		memcpy(pState + sizeof(GbSgbSnesT), pCopy, sizeof(GbSnesStateT));
		free(pCopy);
	}
}

// changes nothing if the state is not valid
Bool GbSystem::SgbRestoreSnes(const Uint8 *pState, Int32 nBytes)
{
	GbSgbSnesT Snes;
	GbSnes *pSnes = NULL;

	memset(&Snes, 0, sizeof(Snes));
	if (nBytes > 0)
	{
		if (nBytes < (Int32)sizeof(Snes)) return FALSE;
		memcpy(&Snes, pState, sizeof(Snes));
		if (Snes.nSends > GBSGB_MAXSENDS) return FALSE;
		if (!Snes.bSnes != (nBytes == (Int32)sizeof(Snes))) return FALSE;
	}
	if (Snes.bSnes)
	{
		GbSnesStateT *pCopy = (GbSnesStateT *)malloc(sizeof(GbSnesStateT));
		Bool bValid = FALSE;
		pSnes = GbSnes::Create();
		if (pCopy && pSnes)
		{
			memcpy(pCopy, pState + sizeof(Snes), sizeof(GbSnesStateT));
			bValid = pSnes->RestoreState(pCopy);
		}
		free(pCopy);
		if (!bValid)
		{
			GbSnes::Destroy(pSnes);
			return FALSE;
		}
	}
	GbSnes::Destroy(m_pSgb->pSnes);
	m_pSgb->pSnes = pSnes;
	m_pSgb->Snes  = Snes;
	m_pSgb->bHeld = pSnes && pSnes->IsGameHeld();
	return TRUE;
}

//
// states
//

// everything used as an index must be in range
Bool GbSystem::IsSgbStateValid(const GbSgbStateT *pState)
{
	const GbSgbStateT &G = *pState;
	const Uint8 *pFrozen = (const Uint8 *)G.Frozen;
	Int32 i;

	if (G.uMagic != GBSGB_MAGIC) return FALSE;
	if ((G.uBit > 128 && G.uBit != GBSGB_IDLE) || G.nPackets >= GBSGB_MAXPACKETS) return FALSE;
	if (G.bEnabled > GBSGBENABLED_PADS || G.uPlayers > 3 || G.uPlayer > 3 || G.uMask > 3) return FALSE;
	for (i = 0; i < GBSGB_CELLS; i++) if (G.Attr[i] > 3) return FALSE;
	for (i = 0; i < (Int32)sizeof(G.Frozen); i++) if (pFrozen[i] > 3) return FALSE;
	return TRUE;
}
