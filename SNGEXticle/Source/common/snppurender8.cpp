#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "types.h"
#include "console.h"
#include "snppu.h"
#include "snppurender.h"
#include "snppublend_c.h"
#include "rendersurface.h"
#include "snmask.h"
#include "prof.h"

// 64-bit hosts move 8 pixels in one 64-bit word; 32-bit hosts (PSP, 32-bit x86/ARM)
// use two 32-bit halves, which gives identical results (-DSNPPURENDER_NATIVE64=0 to test that)
#if defined(SNPPURENDER_NATIVE64)
// set by the build
#elif defined(UINTPTR_MAX) && (UINTPTR_MAX > 0xFFFFFFFFu)
#define SNPPURENDER_NATIVE64 (TRUE)
#else
#define SNPPURENDER_NATIVE64 (FALSE)
#endif

// palette bits are the same in every pixel: a palette number times one of these
#define SNPPU_PAL2	0x04040404u
#define SNPPU_PAL4	0x10101010u
#define SNPPU_PALBG	0x20202020u		// mode 0: each background has 32 colors of its own
#define SNPPU_PALOBJ	0x80808080u


static void _MosaicBG8(Uint8 *pLine, Int32 nPixels, Uint32 uMosaic)
{
	Int32 nMosaic;

	PROF_ENTER("MosaicBG8");

	switch (uMosaic)
	{
	case 2:
		while (nPixels > 0)
		{
			Uint8 uData0, uData1, uData2, uData3;
			uData0 = pLine[0];
			uData1 = pLine[2];
			uData2 = pLine[4];
			uData3 = pLine[6];
			pLine[1] = uData0;
			pLine[3] = uData1;
			pLine[5] = uData2;
			pLine[7] = uData3;
			pLine+=8;
			nPixels-=8;
		}
		break;


	default:
		while (nPixels > 0)
		{
			Uint8 uData;

			uData = pLine[0];
			nMosaic = uMosaic;

			while (nPixels > 0 && nMosaic > 0)
			{
				pLine[0] = uData;
				pLine++;
				nPixels--;
				nMosaic--;
			}
		}
		break;

	}

	PROF_LEAVE("MosaicBG8");
}


static void _MosaicBGPlanar(Uint8 *pLine, Int32 nTotalPixels, Uint32 uMosaic)
{
	Int32 nMosaic;
	Int32 nPixels=0;

	PROF_ENTER("MosaicBGPlanar");

	switch (uMosaic)
	{
	case 2:
		while (nTotalPixels > 0)
		{
			Uint8 uData;
			uData = pLine[0];
			uData &= 0x55;
			uData|= uData << 1;
			pLine[0] = uData;
			nTotalPixels -= 8;
			pLine++;
		}
		break;

	default:
		while (nPixels < nTotalPixels)
		{
			Uint8 uData;

			uData = (pLine[nPixels/8]>>(nPixels&7)) & 1;
			nMosaic = uMosaic;

			if (uData)
			{
				while (nPixels < nTotalPixels && nMosaic > 0)
				{
					pLine[nPixels/8] |= 1<<(nPixels&7);
					nPixels++;
					nMosaic--;
				}
			} else
			{
				while (nPixels < nTotalPixels && nMosaic > 0)
				{
					pLine[nPixels/8] &= ~(1<<(nPixels&7));
					nPixels++;
					nMosaic--;
				}
			}
		}
	}
	PROF_LEAVE("MosaicBGPlanar");
}




static _INLINE Uint32 _ByteSwap32(Uint32 uVal)
{
#if defined(__GNUC__)
	return __builtin_bswap32(uVal);
#else
	return (uVal >> 24) | ((uVal >> 8) & 0xFF00) | ((uVal << 8) & 0xFF0000) | (uVal << 24);
#endif
}

// decodes all 8 rows of one tile into the tile cache (unflipped pixels and the
// OR of the planes, which the caller turns into the opacity mask)
static void _DecodeTile(const Uint16 *pVram, SnesTileCacheT *pCache, Uint32 uFmt, Uint32 uTile)
{
	static const Uint32 _nPlanePairs[SNPPU_TILEFMT_NUM] = {1, 2, 4};
	Uint32 nPairs = _nPlanePairs[uFmt];
	const Uint8 *pTile = (const Uint8 *)(pVram + uTile * 8 * nPairs);
	Uint32 *pPixels = pCache->pPixels[uFmt] + uTile * 16;
	Uint8 *pOpaque = pCache->pOpaque[uFmt] + uTile * 8;

	for (Uint32 uRow = 0; uRow < 8; uRow++)
	{
		Uint32 uLo = 0, uHi = 0, uOr = 0;
		for (Uint32 uPair = 0; uPair < nPairs; uPair++)
		{
			Uint32 uPlane0 = pTile[(uPair * 8 + uRow) * 2 + 0];
			Uint32 uPlane1 = pTile[(uPair * 8 + uRow) * 2 + 1];
			Uint32 uShift = uPair * 2;
			uLo |= (_SnesPPU_PlaneLookup[0][uPlane0][0] << uShift) | (_SnesPPU_PlaneLookup[0][uPlane1][0] << (uShift + 1));
			uHi |= (_SnesPPU_PlaneLookup[0][uPlane0][1] << uShift) | (_SnesPPU_PlaneLookup[0][uPlane1][1] << (uShift + 1));
			uOr |= uPlane0 | uPlane1;
		}
		pPixels[uRow * 2 + 0] = uLo;
		pPixels[uRow * 2 + 1] = uHi;
		pOpaque[uRow] = (Uint8)uOr;
	}
	pCache->pStale[uFmt][uTile] = 0;
}

// one row of a tile from the cache, in screen order; returns the mask of its opaque pixels
static _INLINE Uint32 _FetchTileRow(const Uint16 *pVram, SnesTileCacheT *pCache, Uint32 uFmt, Uint32 uTile, Uint32 uRow, Uint32 bHFlip, Uint32 *pPix)
{
	Uint32 uIndex = uTile * 8 + uRow;
	const Uint32 *pPixels = pCache->pPixels[uFmt] + uIndex * 2;

	if (pCache->pStale[uFmt][uTile])
	{
		_DecodeTile(pVram, pCache, uFmt, uTile);
	}
	if (bHFlip)
	{
		pPix[0] = _ByteSwap32(pPixels[1]);
		pPix[1] = _ByteSwap32(pPixels[0]);
		return pCache->pOpaque[uFmt][uIndex];
	}
	pPix[0] = pPixels[0];
	pPix[1] = pPixels[1];
	return _SnesPPU_HFlipLookup[1][pCache->pOpaque[uFmt][uIndex]];
}

// Fetches one row of nTiles background tiles through the tile cache. FMT is the format and SHIFT
// the tile size in words as a power of two (3, 4, 5 for 2, 4, 8 bits per pixel). pMask gets the
// opaque pixels of each tile, and SNPPU_BGPLANE_SIZE bytes on those of high priority.
template <Uint32 FMT, Uint32 SHIFT>
static void _FetchCHR(const Uint16 *pVram, SnesTileCacheT *pCache, Uint32 uBaseAddr, const SnesRenderTileT *pTiles, Int32 nTiles,
	Uint32 uScrollY, Uint8 *pDest, Uint8 *pMask, Uint32 uPalBase, Uint32 uPalMul)
{
	Uint32 uBaseTile = uBaseAddr >> SHIFT;	// the character base is a multiple of 4K words
	Uint32 *pDest32 = (Uint32 *)pDest;

	for (; nTiles > 0; nTiles--, pTiles++, pDest32 += 2, pMask++)
	{
		Uint32 uFlip = pTiles->uFlip;
		Uint32 uTile = (uBaseTile + pTiles->uTile) & (0x7FFF >> SHIFT);
		// the row is always 0..7: with FetchBGTiles uScrollY is 0, otherwise uOffsetY is 0
		Uint32 uRow = (uScrollY + pTiles->uOffsetY) ^ ((uFlip & 2) ? 7 : 0);
		Uint32 uPix[2];
		Uint32 uMask = _FetchTileRow(pVram, pCache, FMT, uTile, uRow, uFlip & 1, uPix);

		pMask[0] = (Uint8)uMask;
		pMask[SNPPU_BGPLANE_SIZE] = (pTiles->uPal & 8) ? (Uint8)uMask : 0;

		if (uMask)		// the pixels of an empty row are never looked at
		{
			Uint32 uPal = uPalBase + (pTiles->uPal & 7) * uPalMul;
			pDest32[0] = uPix[0] | uPal;
			pDest32[1] = uPix[1] | uPal;
		}
	}
}

// Modes 5 and 6: each tile map entry is two tiles side by side, 16 half pixels. The even ones go
// to the sub screen and the odd ones to the main screen.
static void _FetchCHRHires(const Uint16 *pVram, SnesTileCacheT *pCache, Uint32 uBitDepth, Uint32 uBaseAddr, const SnesRenderTileT *pTiles, Int32 nTiles,
	Uint8 *pMain, Uint8 *pMainMask, Uint8 *pSub, Uint8 *pSubMask)
{
	Uint32 uFmt     = (uBitDepth == 4) ? SNPPU_TILEFMT_4BPP : SNPPU_TILEFMT_2BPP;
	Uint32 uShift   = (uBitDepth == 4) ? 4 : 3;
	Uint32 uPalMul  = (uBitDepth == 4) ? 0x10 : 0x04;

	for (; nTiles > 0; nTiles--, pTiles++, pMainMask++, pSubMask++)
	{
		Uint32 uFlip = pTiles->uFlip;
		Uint32 uRow  = pTiles->uOffsetY ^ ((uFlip & 2) ? 7 : 0);
		Uint32 uPal  = (pTiles->uPal & 7) * uPalMul;
		Uint32 uMain = 0, uSub = 0;
		union {Uint32 u32[4]; Uint8 u8[16];} Pix;

		for (Uint32 i = 0; i < 2; i++)
		{
			Uint32 uTile = ((uBaseAddr >> uShift) + pTiles->uTile + (i ^ (uFlip & 1))) & (0x7FFF >> uShift);
			_FetchTileRow(pVram, pCache, uFmt, uTile, uRow, uFlip & 1, &Pix.u32[i * 2]);
		}
		for (Uint32 i = 0; i < 8; i++)
		{
			Uint8 uEven = Pix.u8[i * 2], uOdd = Pix.u8[i * 2 + 1];
			if (uEven) uSub  |= 1 << i;
			if (uOdd)  uMain |= 1 << i;
			*pSub++  = (Uint8)(uEven | uPal);
			*pMain++ = (Uint8)(uOdd | uPal);
		}
		pMainMask[0] = (Uint8)uMain;
		pSubMask[0]  = (Uint8)uSub;
		pMainMask[SNPPU_BGPLANE_SIZE] = (pTiles->uPal & 8) ? (Uint8)uMain : 0;
		pSubMask[SNPPU_BGPLANE_SIZE]  = (pTiles->uPal & 8) ? (Uint8)uSub : 0;
	}
}


// Copies the pixels of a background that are set in pBGMask to the line. FIRST: nothing is on the
// line yet, so the other pixels become 0.
template <Bool FIRST>
static void _RenderBGData(Uint8 *pLine8, const Uint8 *pSrc8, const SNMaskT *pBGMask, Uint32 uScrollX)
{
	const Uint8 *pMaskData = pBGMask->uMask8;
#if SNPPURENDER_NATIVE64
	pSrc8 += uScrollX & 7;
	for (Int32 i = 0; i < 256; i += 8)
	{
		Uint32 uMask = *pMaskData++;
		Uint64 uSrc, uDest, uBytes;

		if (uMask == 0)
		{
			if (FIRST) memset(pLine8 + i, 0, 8);
			continue;
		}
		memcpy(&uSrc, pSrc8 + i, 8);
		if (uMask != 0xFF)
		{
			memcpy(&uBytes, _SnesPPU_PlaneLookup[1][uMask], 8);
			uBytes *= 0xFF;
			uSrc &= uBytes;
			if (!FIRST)
			{
				memcpy(&uDest, pLine8 + i, 8);
				uSrc |= uDest & ~uBytes;
			}
		}
		memcpy(pLine8 + i, &uSrc, 8);
	}
#else
	const Uint32 *pSrc = (const Uint32 *)(pSrc8 + (uScrollX & 4));
	Uint32 *pLine = (Uint32 *)pLine8;
	Uint32 uShift = (uScrollX & 3) << 3;

	for (Int32 i = 0; i < 32; i++, pSrc += 2, pLine += 2)
	{
		Uint32 uMask = *pMaskData++;
		Uint32 t0, t1;

		if (uMask == 0)
		{
			if (FIRST) pLine[0] = pLine[1] = 0;
			continue;
		}
		t0 = pSrc[0];
		t1 = pSrc[1];
		if (uShift)
		{
			t0 = (t0 >> uShift) | (t1 << (32 - uShift));
			t1 = (t1 >> uShift) | (pSrc[2] << (32 - uShift));
		}
		if (uMask != 0xFF)
		{
			Uint32 m0 = _SnesPPU_PlaneLookup[1][uMask][0];
			Uint32 m1 = _SnesPPU_PlaneLookup[1][uMask][1];
			m0 = (m0 << 8) - m0;	// 1 -> 0xFF in every byte
			m1 = (m1 << 8) - m1;
			t0 &= m0;
			t1 &= m1;
			if (!FIRST)
			{
				t0 |= pLine[0] & ~m0;
				t1 |= pLine[1] & ~m1;
			}
		}
		pLine[0] = t0;
		pLine[1] = t1;
	}
#endif
}


// Draws a background over those already on the line. uPriority says how its two priorities rank
// against the other backgrounds, and thus which sprites the pixels hide: the bits LAYER0/LAYER1 of a
// pixel are 0 (hides none), 1, 2 or 3 as it hides sprites of priority 0, 0-1 or 0-2. In modes 2-7
// (4 and 5) LAYER1 is the high bit too.
static void _RenderBG8(Uint8 *pLine8, SNMaskT *pLine, SNMaskT *pBGPlane, SNMaskT *pWindow, Uint32 uBitDepth, SNMaskT *pAddSubMask, Uint8 bAddSubMask, SNMaskT *pBGPri, SNMaskT *pExtraMask, Uint32 uPriority, Bool &bRendered, Uint32 uScrollX, SNMaskT *pDrawn)
{
	if (uBitDepth!=0)
	{
		SNMaskT BGMask;		// bits of BG to render
		SNMaskT BGPri;      // bits of BG with high priority

		if (!pBGPri) pBGPri = &BGPri;

		// BGMask = mask & ~window
		// BGMask are the opaque pixels of the background that are not within the clip window
		if (pWindow)
		{
			SNMaskANDN(&BGMask, &pBGPlane[SNPPU_BGPLANE_OPAQUE], pWindow);
		} else
		{
			SNMaskCopy(&BGMask, &pBGPlane[SNPPU_BGPLANE_OPAQUE]);
		}

		if (pExtraMask)
		{
			// hide bg pixels
			SNMaskANDN(&BGMask, &BGMask, pExtraMask);
		}

		// BGPri  = mask  & ~window & bghipriority
		// these are the high priority pixels that need to be rendered
		// they overwrite the lo and hi priority pixels that have already been rendered
		SNMaskAND(pBGPri, &BGMask, &pBGPlane[SNPPU_BGPLANE_PRI]);

		switch (uPriority)
		{
		case 0:
			// lo = 00
			// hi = 01
			SNMaskBool(&pLine[SNPPU_BGPLANE_LAYER0], pBGPri, true);
			break;
		case 1:
			// lo = 00 (masked behind bg3hi unless bg2hi)
			SNMaskANDN(&BGMask, &BGMask, &pLine[SNPPU_BGPLANE_LAYER0]);
			SNMaskOR(&BGMask, &BGMask, pBGPri);

			// lo = 00
			// hi = 01
			SNMaskBool(&pLine[SNPPU_BGPLANE_LAYER0], pBGPri, true);
			break;
		case 2:
			// lo = 10
			SNMaskBool(&pLine[SNPPU_BGPLANE_LAYER0], &BGMask, false);
			SNMaskBool(&pLine[SNPPU_BGPLANE_LAYER1], &BGMask, true);
			// hi = 11
			SNMaskBool(&pLine[SNPPU_BGPLANE_LAYER0], pBGPri, true);
			break;
		case 3:
			{
				SNMaskT temp;
				// temp = bg2hi
				SNMaskAND(&temp, &pLine[SNPPU_BGPLANE_LAYER0], &pLine[SNPPU_BGPLANE_LAYER1]);
				// lo = 00 (masked behind bg2hi unless bg1hi)
				SNMaskANDN(&BGMask, &BGMask, &temp);
				SNMaskOR(&BGMask, &BGMask, pBGPri);
			}

			// lo = 10
			SNMaskBool(&pLine[SNPPU_BGPLANE_LAYER1], &BGMask, true);
			// hi = 11
			SNMaskBool(&pLine[SNPPU_BGPLANE_LAYER0], &BGMask, false);
			SNMaskBool(&pLine[SNPPU_BGPLANE_LAYER0], pBGPri, true);
			break;

		case 4:
			// lo = 00
			// hi = 10
			SNMaskClear(&pLine[SNPPU_BGPLANE_LAYER0]);
			SNMaskCopy(&pLine[SNPPU_BGPLANE_LAYER1], pBGPri);
			break;

		case 5:
			// lo = 01 
			SNMaskANDN(&BGMask, &BGMask, &pLine[SNPPU_BGPLANE_LAYER1]);
			SNMaskOR(&BGMask, &BGMask, pBGPri);

			SNMaskBool(&pLine[SNPPU_BGPLANE_LAYER0], &BGMask, true);

			// hi = 11
			SNMaskBool(&pLine[SNPPU_BGPLANE_LAYER1], &BGMask, false);
			SNMaskBool(&pLine[SNPPU_BGPLANE_LAYER1], pBGPri, true);
			break;

		}

		if (pAddSubMask)
		{
			// set or reset bits of AddSubMask based on pixels that were rendered
			SNMaskBool(pAddSubMask, &BGMask, bAddSubMask ? true : false);
		}


		if (pDrawn) SNMaskCopy(pDrawn, &BGMask);

		PROF_ENTER("_RenderBGData");
		if (!bRendered)
		{
			_RenderBGData<TRUE>(pLine8, (Uint8 *)pBGPlane, &BGMask, uScrollX);
			bRendered = TRUE;
		} else
		{
			_RenderBGData<FALSE>(pLine8, (Uint8 *)pBGPlane, &BGMask, uScrollX);
		}
		PROF_LEAVE("_RenderBGData");
	}
}


// Fetches the sprite tiles of a line, from the last sprite of the line's list to the first, until the
// limit of 34 is reached: when there are too many, the sprites of highest priority go missing.
static Int32 _FetchOBJ(const SnesRenderObjT *pObjBase, const Uint8 *pObjList, Int32 nObjList, SnesRenderObj8T *pObjLine, Int32 MaxObj8Line, Int32 iLine, Uint32 uBaseAddr, Uint32 uNameSelect, Bool bInterlace, Uint32 uField, const Uint16 *pVram, SnesTileCacheT *pCache)
{
	Int32 nObjLine = 0;

	while (--nObjList >= 0)
	{
		const SnesRenderObjT *pObj = pObjBase + pObjList[nObjList];
		Uint32 nTiles = pObj->uSize >> 3;
		Uint32 bHFlip = pObj->bHFlip;
		Uint32 uPal = SNPPU_PALOBJ + pObj->uPal * SNPPU_PAL4;
		Int32 ObjX, ObjY;
		Uint32 uTile, uTileAddr;
		Bool bCountAll;

		// get obj position
		ObjX = pObj->uPosX & 0x1FF;
		if (ObjX >= 256) ObjX -= 512;
		bCountAll = (ObjX == -256);		// off the screen, but not to the hardware
		ObjY = (iLine - pObj->uPosY) & 0xFF;
		if (bInterlace) ObjY = ObjY * 2 + uField;
		ObjY ^= pObj->uVXOR;
		ObjY &= pObj->uHeight - 1;

		// The tiles of a sprite are a rectangle in a table of 16 x 16: rows and columns wrap around
		// in it. The second table (tile bit 8) can be moved by the name select.
		uTile = pObj->uTile;
		uTile = (uTile & 0x10F) | ((uTile + ((ObjY >> 3) << 4)) & 0xF0);
		uTileAddr = uBaseAddr;
		if (uTile & 0x100) uTileAddr += uNameSelect;
		uTileAddr = (uTileAddr >> 4) + (uTile & 0x1F0);

		for (Uint32 iTile = 0; iTile < nTiles; iTile++, ObjX += 8)
		{
			if ((ObjX > -8 && ObjX < 256) || bCountAll)
			{
				Uint32 uColumn = bHFlip ? (nTiles - 1 - iTile) : iTile;
				Uint32 *pPix = (Uint32 *)pObjLine->uData;

				pObjLine->uData[SNPPU_BGPLANE_OPAQUE] = (Uint8)_FetchTileRow(pVram, pCache, SNPPU_TILEFMT_4BPP,
					(uTileAddr + ((uTile + uColumn) & 0xF)) & 0x7FF, ObjY & 7, bHFlip, pPix);
				pPix[0] |= uPal;
				pPix[1] |= uPal;

				// store objline
				pObjLine->uPri  = pObj->uPri;
				pObjLine->uPal  = pObj->uPal;
				pObjLine->iPosX = ObjX;
				pObjLine++;
				nObjLine++;
				if (nObjLine >= MaxObj8Line) return nObjLine;
			}
		}
	}

	return nObjLine;
}

#define OBJPIXEL(_x)	\
	if (uMask0 & (0x1<<_x)) {pDest8[_x] = pObj->uData[_x]; }

static void _RenderOBJ8(Uint8 *pLine8, SNMaskT *pLine,  const SnesRenderObj8T *pObjLine, Int32 nObjLine,  const SNMaskT *pWindow, SNMaskT *pMask, SNMaskT *pAddSubMask, Uint32 bAddSubMask, SNMaskT *pDirect)
{
	union { Uint32 u32[8 + 8]; SNMaskT m[2]; } ObjMaskBuf;
	Uint32 *ObjMask = ObjMaskBuf.u32;
	SNMaskT *pObjMask;	

	if (nObjLine <= 0 ) return;

	PROF_ENTER("_RenderOBJPlanar");

	// create objmask used for clipping
	ObjMask[ 0] = 0xFFFFFFFF;
	ObjMask[ 1] = 0xFFFFFFFF;
	ObjMask[ 2] = 0xFFFFFFFF;
	ObjMask[ 3] = 0xFFFFFFFF;
	ObjMask[12] = 0xFFFFFFFF;
	ObjMask[13] = 0xFFFFFFFF;
	ObjMask[14] = 0xFFFFFFFF;
	ObjMask[15] = 0xFFFFFFFF;

	// get pointer to objmask
	pObjMask = (SNMaskT *)&ObjMask[4];

	// OBJMask = mask & ~window
	// OBJmask are the pixels that are masked by the window
	if (pWindow)
	{
		SNMaskCopy(pObjMask, pWindow);
	} else
	{
		SNMaskClear(pObjMask);
	}

	if (pMask)
	{
		// mask visible obj pixels
		SNMaskOR(pObjMask, pObjMask, pMask);
	}

	while (--nObjLine >= 0)
	{
		const SnesRenderObj8T *pObj;
		Int32 iPosX;

		pObj = pObjLine + nObjLine;

		iPosX = pObj->iPosX;

		// clip OBJ
		if (iPosX > -8 && iPosX < 256 && pObj->uData[SNPPU_BGPLANE_OPAQUE]!=0)
//		if (pObj->uData[SNPPU_BGPLANE_OPAQUE]!=0)
		{
			Uint32 *pObjMask32;
			Uint8 *pDest8;
			Uint32 uShift, uInvShift;
			Uint32 uMask0, uMask1;
			Uint32 uObjMask0, uObjMask1;
			Int32 iWord = iPosX >> 5;
			Bool bW0 = (iWord >= 0 && iWord < 8);
			Bool bW1 = (iWord + 1 >= 0 && iWord + 1 < 8);

			pDest8    = pLine8 + iPosX;
			pObjMask32 = &ObjMask[4 + iWord];

			uShift    = iPosX & 0x1F;
			uInvShift = 32 - uShift;

			// get opacity bits from obj
			if (!uShift)
			{
				uMask0  = pObj->uData[SNPPU_BGPLANE_OPAQUE];
				uMask1  = 0;
			} else
			{
				uMask0  = 
				uMask1  = pObj->uData[SNPPU_BGPLANE_OPAQUE];
				uMask0 <<= uShift;
				uMask1 >>= uInvShift;
			}
			if (!bW0) uMask0 = 0;
			if (!bW1) uMask1 = 0;

			// get objmask window
			uObjMask0 = pObjMask32[0];
			uObjMask1 = pObjMask32[1];

			// prevent future lower priority obj from rendering, even if this obj is behind a bg!!
			pObjMask32[0] |= uMask0;
			pObjMask32[1] |= uMask1;

			
			// mask obj behind bg (guard word bounds for partially offscreen sprites)
			switch (pObj->uPri)
			{
			case 0:		// masked behind layer 1+2+3
				if (bW0) uObjMask0 |= pLine[SNPPU_BGPLANE_LAYER0].uMask32[iWord] | pLine[SNPPU_BGPLANE_LAYER1].uMask32[iWord];
				if (bW1) uObjMask1 |= pLine[SNPPU_BGPLANE_LAYER0].uMask32[iWord + 1] | pLine[SNPPU_BGPLANE_LAYER1].uMask32[iWord + 1];
				break;
			case 1:		// masked behind layer 2+3
				if (bW0) uObjMask0 |= pLine[SNPPU_BGPLANE_LAYER1].uMask32[iWord];
				if (bW1) uObjMask1 |= pLine[SNPPU_BGPLANE_LAYER1].uMask32[iWord + 1];
				break;
			case 2:		// masked behind layer 3 only
				if (bW0) uObjMask0 |= pLine[SNPPU_BGPLANE_LAYER0].uMask32[iWord] & pLine[SNPPU_BGPLANE_LAYER1].uMask32[iWord];
				if (bW1) uObjMask1 |= pLine[SNPPU_BGPLANE_LAYER0].uMask32[iWord + 1] & pLine[SNPPU_BGPLANE_LAYER1].uMask32[iWord + 1];
				break;
			case 3:		// in front of all layers
				break;
			}
			
			// mask obj
			uMask0 &= ~uObjMask0;
			uMask1 &= ~uObjMask1;

			if ((bAddSubMask&1) && ((pObj->uPal|bAddSubMask)&0x4))
			{
				if (bW0) pAddSubMask->uMask32[iWord]     |= uMask0;
				if (bW1) pAddSubMask->uMask32[iWord + 1] |= uMask1;
			} else
			{
				if (bW0) pAddSubMask->uMask32[iWord]     &= ~uMask0;
				if (bW1) pAddSubMask->uMask32[iWord + 1] &= ~uMask1;
			}

			if (pDirect)
			{
				// no longer pixels of BG1
				if (bW0) pDirect->uMask32[iWord]     &= ~uMask0;
				if (bW1) pDirect->uMask32[iWord + 1] &= ~uMask1;
			}

			if (uShift)
			{
				uMask0>>=uShift;
				uMask1<<=uInvShift;
				uMask0|=uMask1;
			}

			OBJPIXEL(0);
			OBJPIXEL(1);
			OBJPIXEL(2);
			OBJPIXEL(3);
			OBJPIXEL(4);
			OBJPIXEL(5);
			OBJPIXEL(6);
			OBJPIXEL(7);
		}
	}

	PROF_LEAVE("_RenderOBJPlanar");
}






// Mode 7 reads: the tile map is the low bytes of VRAM (128 x 128 tiles) and the tiles are the high
// bytes, both in one word array. OUTSIDE is what lies beyond the 1024 x 1024 pixel map.
enum
{
	SNPPU_M7_REPEAT,		// the map repeats
	SNPPU_M7_BLANK,			// nothing
	SNPPU_M7_TILE0			// tile 0
};

// STEP: 2 for every other pixel, which are then drawn twice as wide
template <Uint32 OUTSIDE, Int32 STEP>
static void _FetchMode7Pixels(Uint8 *pLine, const Uint8 *pVram, Int32 x, Int32 y, Int32 dx, Int32 dy)
{
	for (Int32 i = 0; i < 256; i += STEP, x += dx * STEP, y += dy * STEP)
	{
		Uint32 uTile;

		if (OUTSIDE != SNPPU_M7_REPEAT && (((Uint32)x | (Uint32)y) >> 18))
		{
			if (OUTSIDE == SNPPU_M7_BLANK)
			{
				pLine[i] = 0;
				if (STEP == 2) pLine[i + 1] = 0;
				continue;
			}
			uTile = 0;
		} else
		{
			uTile = pVram[(((y >> 4) & 0x3F80) | ((x >> 11) & 0x7F)) * 2];
		}
		pLine[i] = pVram[((uTile << 6) | ((y >> 5) & 0x38) | ((x >> 8) & 7)) * 2 + 1];
		if (STEP == 2) pLine[i + 1] = pLine[i];
	}
}

// packs bit 7 of 4 bytes into 4 bits
#define SNPPU_PACK4(_w) ((((_w) >> 7) * 0x10204080u) >> 28)

// mask of the bytes that are not zero (bit 7 of each)
#define SNPPU_NONZERO4(_w) (((_w) | (((_w) & 0x7F7F7F7Fu) + 0x7F7F7F7Fu)) & 0x80808080u)

// The hardware computes the offset from the center in 13 bits and then keeps 10 of them and the sign
static _INLINE Int32 _Mode7Clip(Int32 n)
{
	return (n & 0x2000) ? (n | ~0x3FF) : (n & 0x3FF);
}

static _INLINE Int32 _SignExtend13(Uint32 u)
{
	return (Int32)((u & 0x1FFF) ^ 0x1000) - 0x1000;
}

void SnesPPURender::FetchMode7(Int32 iLine, SnesRender8pInfoT *pRenderInfo)
{
	const SnesPPURegsT *pRegs = m_pPPU->GetRegs();
	const Uint8 *pVram = (const Uint8 *)m_pPPU->GetVramPtr(0);
	Uint8 *pLine = (Uint8 *)pRenderInfo->BGPlanes[0];
	SNMaskT *pOpaque = &pRenderInfo->BGPlanes[0][SNPPU_BGPLANE_OPAQUE];
	const Uint32 *pLine32 = (const Uint32 *)pLine;
	const Uint32 uMosaic = pRenderInfo->BGInfo[0].uMosaic;
	Int32 a = (Int16)pRegs->m7a.w;
	Int32 b = (Int16)pRegs->m7b.w;
	Int32 c = (Int16)pRegs->m7c.w;
	Int32 d = (Int16)pRegs->m7d.w;
	Int32 cx = _SignExtend13(pRegs->m7x.w);
	Int32 cy = _SignExtend13(pRegs->m7y.w);
	// M7HOFS and M7VOFS: written with BG1HOFS and BG1VOFS, but the low byte has its own latch
	Int32 h = _Mode7Clip(_SignExtend13((pRegs->bg1hofs.w & 0xFF00) | pRegs->m7hofslo) - cx);
	Int32 v = _Mode7Clip(_SignExtend13((pRegs->bg1vofs.w & 0xFF00) | pRegs->m7vofslo) - cy);
	Int32 iY = (pRegs->m7sel & 2) ? 255 - iLine : iLine;
	Int32 x, y, dx = a, dy = c;

	// the partial products lose their low 6 bits
	x = ((a * h) & ~63) + ((b * v) & ~63) + ((b * iY) & ~63) + (cx * 256);
	y = ((c * h) & ~63) + ((d * v) & ~63) + ((d * iY) & ~63) + (cy * 256);
	if (pRegs->m7sel & 1)
	{
		// horizontal flip
		x += 255 * a;
		y += 255 * c;
		dx = -a;
		dy = -c;
	}

	Uint32 uOutside = pRegs->m7sel >> 6;
	if (uOutside >= 2 && (((Uint32)x | (Uint32)y | (Uint32)(x + 255 * dx) | (Uint32)(y + 255 * dy)) >> 18) == 0)
	{
		// both ends of the line are inside the map, and thus all of it
		uOutside = 0;
	}

	if (pRegs->setini & SNESPPU_SETINI_HALFM7)
	{
		switch (uOutside)
		{
		default: _FetchMode7Pixels<SNPPU_M7_REPEAT, 2>(pLine, pVram, x, y, dx, dy); break;
		case 2:  _FetchMode7Pixels<SNPPU_M7_BLANK, 2>(pLine, pVram, x, y, dx, dy); break;
		case 3:  _FetchMode7Pixels<SNPPU_M7_TILE0, 2>(pLine, pVram, x, y, dx, dy); break;
		}
	} else
	{
		switch (uOutside)
		{
		default: _FetchMode7Pixels<SNPPU_M7_REPEAT, 1>(pLine, pVram, x, y, dx, dy); break;
		case 2:  _FetchMode7Pixels<SNPPU_M7_BLANK, 1>(pLine, pVram, x, y, dx, dy); break;
		case 3:  _FetchMode7Pixels<SNPPU_M7_TILE0, 1>(pLine, pVram, x, y, dx, dy); break;
		}
	}

	if (pRegs->setini & 0x40)
	{
		// EXTBG: BG2 has the low 7 bits of the pixels, and bit 7 as their priority
		Uint32 *pLine2 = (Uint32 *)pRenderInfo->BGPlanes[1];
		SNMaskT *pOpaque2 = &pRenderInfo->BGPlanes[1][SNPPU_BGPLANE_OPAQUE];
		SNMaskT *pPri2 = &pRenderInfo->BGPlanes[1][SNPPU_BGPLANE_PRI];
		for (Int32 i = 0; i < 64; i++) pLine2[i] = pLine32[i];
		if (pRenderInfo->BGInfo[1].uMosaic > 0) _MosaicBG8((Uint8 *)pLine2, 256, pRenderInfo->BGInfo[1].uMosaic + 1);
		for (Int32 i = 0; i < 32; i++)
		{
			Uint32 w0 = pLine2[i * 2 + 0], w1 = pLine2[i * 2 + 1];
			Uint32 p0 = w0 & 0x80808080u, p1 = w1 & 0x80808080u;
			w0 ^= p0;
			w1 ^= p1;
			pLine2[i * 2 + 0] = w0;
			pLine2[i * 2 + 1] = w1;
			pPri2->uMask8[i] = (Uint8)(SNPPU_PACK4(p0) | (SNPPU_PACK4(p1) << 4));
			w0 = SNPPU_NONZERO4(w0);
			w1 = SNPPU_NONZERO4(w1);
			pOpaque2->uMask8[i] = (Uint8)(SNPPU_PACK4(w0) | (SNPPU_PACK4(w1) << 4));
		}
	}

	if (uMosaic > 0) _MosaicBG8(pLine, 256, uMosaic + 1);
	for (Int32 i = 0; i < 32; i++)
	{
		Uint32 w0 = SNPPU_NONZERO4(pLine32[i * 2 + 0]);
		Uint32 w1 = SNPPU_NONZERO4(pLine32[i * 2 + 1]);
		pOpaque->uMask8[i] = (Uint8)(SNPPU_PACK4(w0) | (SNPPU_PACK4(w1) << 4));
	}
	// BG1 has a single priority
	SNMaskClear(&pRenderInfo->BGPlanes[0][SNPPU_BGPLANE_PRI]);
}


// the masks of a line of tiles, shifted to the screen by the fine scroll, and mosaic
static void _FinishBGLine(SNMaskT *pPlanes, const Uint8 *pTempMask, const SnesBGInfoT *pBGInfo)
{
	// shift mask based on h-scroll of BG
	SNMaskSHL(&pPlanes[SNPPU_BGPLANE_OPAQUE], pTempMask, pBGInfo->uScrollX & 7);
	SNMaskSHL(&pPlanes[SNPPU_BGPLANE_PRI], pTempMask + SNPPU_BGPLANE_SIZE, pBGInfo->uScrollX & 7);

	if (pBGInfo->uMosaic > 0)
	{
		_MosaicBG8((Uint8 *)pPlanes + (pBGInfo->uScrollX & 7), 256, pBGInfo->uMosaic + 1);
		_MosaicBGPlanar((Uint8 *)&pPlanes[SNPPU_BGPLANE_OPAQUE], 256, pBGInfo->uMosaic + 1);
		_MosaicBGPlanar((Uint8 *)&pPlanes[SNPPU_BGPLANE_PRI], 256, pBGInfo->uMosaic + 1);
	}
}

// Fetches the pixels of a background for this line, unless that was done already (for the main
// screen) or they are those of the line before
void SnesPPURender::FetchBGLine(Int32 iBG, Int32 iLine, SnesRender8pInfoT *pRenderInfo)
{
	const SnesPPURegsT *pRegs = m_pPPU->GetRegs();
	Uint32 uMode = pRegs->bgmode & 7;
	SnesBGInfoT *pBGInfo = &pRenderInfo->BGInfo[iBG];
	SnesRenderTileT *pTiles = pRenderInfo->Tiles[iBG];
	const Uint16 *pVram = m_pPPU->GetVramPtr(0);
	SnesTileCacheT *pCache = m_pPPU->GetTileCache();
	Uint32 TempMask[4][SNPPU_BGPLANE_SIZE / 4];
	// SNMaskSHL reads 3 bytes past tile 32 when fine horizontal scroll is non-zero
	TempMask[0][8] = 0;
	TempMask[1][8] = 0;
	TempMask[2][8] = 0;
	TempMask[3][8] = 0;
	const Uint16 *pOffset = NULL;
	Uint32 uRow;
	Bool bHires = (uMode == 5 || uMode == 6);

	if (pRenderInfo->uBGFetched & (1 << iBG)) return;

	// blocks of mosaic start at the first line of the screen
	Int32 iMosaicLine = iLine - (iLine - 1) % (Int32)(pBGInfo->uMosaic + 1);

	if (uMode == 7)
	{
		// BG2 is made from BG1, and has the same mosaic vertically
		pRenderInfo->uBGFetched |= 3;
		FetchMode7(iLine - (iLine - 1) % (Int32)(pRenderInfo->BGInfo[0].uMosaic + 1), pRenderInfo);
		return;
	}
	pRenderInfo->uBGFetched |= 1 << iBG;

	if (uMode == 2 || uMode == 4 || uMode == 6)
	{
		if (FetchOffset(&pRenderInfo->BGInfo[2], pRenderInfo) & (0x2000 << iBG)) pOffset = pRenderInfo->BGOffset;
	}

	if (bHires || pOffset)
	{
		// with interlace, modes 5 and 6 have twice as many lines
		if (bHires && (pRegs->setini & 1)) iMosaicLine = iMosaicLine * 2 + (pRegs->stat78 >> 7);
		FetchBGTiles(pBGInfo, pTiles, 33, iMosaicLine, pOffset, 0x2000 << iBG, uMode == 4, bHires);
		pRenderInfo->uBGVramAddr[iBG] = 0xFFFFFFFF;
		uRow = 0;
	} else
	{
		if (!FetchBG(pBGInfo, pTiles, 33, iMosaicLine, pRenderInfo->uBGVramAddr[iBG])) return;
		uRow = (pBGInfo->uScrollY + iMosaicLine) & 7;
	}

	SNMaskT *pPlanes = pRenderInfo->BGPlanes[iBG];
	if (bHires)
	{
		SNMaskT *pSubPlanes = pRenderInfo->BGPlanes[iBG + 2];
		_FetchCHRHires(pVram, pCache, pBGInfo->uBitDepth, pBGInfo->uChrAddr, pTiles, 33,
			(Uint8 *)pPlanes, (Uint8 *)TempMask[0], (Uint8 *)pSubPlanes, (Uint8 *)TempMask[2]);
		_FinishBGLine(pSubPlanes, (Uint8 *)TempMask[2], pBGInfo);
	} else
	{
		switch (pBGInfo->uBitDepth)
		{
		case 2:
			_FetchCHR<SNPPU_TILEFMT_2BPP, 3>(pVram, pCache, pBGInfo->uChrAddr, pTiles, 33, uRow, (Uint8 *)pPlanes, (Uint8 *)TempMask[0], pBGInfo->uPalBase * SNPPU_PALBG, SNPPU_PAL2);
			break;
		case 4:
			_FetchCHR<SNPPU_TILEFMT_4BPP, 4>(pVram, pCache, pBGInfo->uChrAddr, pTiles, 33, uRow, (Uint8 *)pPlanes, (Uint8 *)TempMask[0], 0, SNPPU_PAL4);
			break;
		case 8:
			_FetchCHR<SNPPU_TILEFMT_8BPP, 5>(pVram, pCache, pBGInfo->uChrAddr, pTiles, 33, uRow, (Uint8 *)pPlanes, (Uint8 *)TempMask[0], 0, 0);
			break;
		}
	}
	_FinishBGLine(pPlanes, (Uint8 *)TempMask[0], pBGInfo);
}


// Renders the main or sub screen of a line: its pixels to BlendInfo.uMain8/uSub8, 0 where there is
// only the backdrop, and to pAddSubMask which of them take part in color math (main screen) or
// are not the backdrop (sub screen).
void SnesPPURender::RenderScreen(Int32 iLine, SnesRender8pInfoT *pRenderInfo, Bool bSub, Uint32 uLayers, Uint32 uWindows,
	const SnesRenderObj8T *pObjLine, Int32 nObjLine, SNMaskT *pAddSubMask)
{
	const SnesPPURegsT *pRegs = m_pPPU->GetRegs();
	Uint32 uMode = pRegs->bgmode & 7;
	Uint32 uMath = bSub ? 0x1F : pRegs->cgadsub;
	Uint8 *pLine8 = bSub ? pRenderInfo->BlendInfo.uSub8 : pRenderInfo->BlendInfo.uMain8;
	SNMaskT *pLine = bSub ? pRenderInfo->Sub : pRenderInfo->Main;
	SNMaskT *pBGWindow = pRenderInfo->BGWindow;
	SNMaskT *pDirect = NULL;
	SNMaskT BG3Pri;
	Int32 iPlanes = (bSub && (uMode == 5 || uMode == 6)) ? 2 : 0;
	Bool bRendered = FALSE;

	// in mode 1, the high priority tiles of BG3 can go in front of everything
	Bool bBG3Pri = (pRegs->bgmode & 0xF) == 9 && (uLayers & SNESPPU_MASK_BG3);

	if ((pRegs->cgwsel & 1) && (uMode == 3 || uMode == 4 || uMode == 7))
	{
		// the 8-bit pixels of BG1 are colors, not palette entries
		pDirect = &pRenderInfo->DirectMask[bSub ? 1 : 0];
		SNMaskClear(pDirect);
	}

	SNMaskClear(&pLine[SNPPU_BGPLANE_LAYER0]);
	SNMaskClear(&pLine[SNPPU_BGPLANE_LAYER1]);

	for (Int32 iBG = 3; iBG >= 0; iBG--)
	{
		const SnesBGInfoT *pBGInfo = &pRenderInfo->BGInfo[iBG];
		if (!(uLayers & (1 << iBG)) || !pBGInfo->uBitDepth) continue;

		FetchBGLine(iBG, iLine, pRenderInfo);
		_RenderBG8(pLine8, pLine, pRenderInfo->BGPlanes[iBG + iPlanes], (uWindows & (1 << iBG)) ? &pBGWindow[iBG] : NULL,
			pBGInfo->uBitDepth, pAddSubMask, (uMath >> iBG) & 1, (iBG == 2) ? &BG3Pri : NULL, (bBG3Pri && iBG < 2) ? &BG3Pri : NULL,
			pBGInfo->Priority, bRendered, pBGInfo->uScrollX, (iBG == 0) ? pDirect : NULL);
	}
	if (!bRendered) memset(pLine8, 0, 256);

	if (uLayers & SNESPPU_MASK_OBJ)
	{
		// on the main screen only the sprites with palettes 4-7 take part in color math
		_RenderOBJ8(pLine8, pLine, pObjLine, nObjLine, (uWindows & SNESPPU_MASK_OBJ) ? &pBGWindow[SNPPU_BGWINDOW_OBJ] : NULL,
			bBG3Pri ? &BG3Pri : NULL, pAddSubMask, bSub ? (4 | 1) : ((uMath >> 4) & 1), pDirect);
	}
}


static Bool _MaskIsZero(const SNMaskT *pMask)
{
	return (pMask->uMask64[0] | pMask->uMask64[1] | pMask->uMask64[2] | pMask->uMask64[3]) == 0;
}

// Renders both screens of a line, with their pixels to BlendInfo, and works out where the blender
// has to do what (1 = yes): pColorMask[0] is where the main screen is not blacked out, [1] where
// color math applies, and [2] where its result is halved.
void SnesPPURender::RenderLine8(Int32 iLine, SnesRender8pInfoT *pRenderInfo, SNMaskT *pColorMask)
{
	const SnesPPURegsT *pRegs = m_pPPU->GetRegs();
	SNPPUBlendInfoT *pBlendInfo = &pRenderInfo->BlendInfo;
	SnesRenderObj8T ObjLine[SNPPU_MAXOBJCHR];
	Int32 nObjLine = 0;
	Uint32 uMode = pRegs->bgmode & 7;
	Uint32 tm = pRegs->tm & _tm;
	Uint32 ts = pRegs->ts & _ts;
	SNMaskT *pMainAddSubMask = &pRenderInfo->MainAddSubMask;
	SNMaskT *pSubAddSubMask = &pRenderInfo->SubAddSubMask;
	const SNMaskT *pColorWindow = &pRenderInfo->BGWindow[SNPPU_BGWINDOW_COLOR];
	Bool bHires = uMode == 5 || uMode == 6 || (pRegs->setini & 8);
	Bool bDirect = (pRegs->cgwsel & 1) && (uMode == 3 || uMode == 4 || uMode == 7);

	DecodeBGInfo(pRenderInfo->BGInfo);
	pRenderInfo->uBGFetched = 0;

	// fetch obj chr for visible objs
	if ((tm | ts) & SNESPPU_MASK_OBJ)
	{
		PROF_ENTER("FetchOBJ");
		nObjLine = _FetchOBJ(m_Objs, m_ObjLine[iLine], m_nObjLine[iLine], ObjLine, SNPPU_MAXOBJCHR, iLine,
			(pRegs->obsel & 7) << 13, ((pRegs->obsel >> 3) & 3) << 12, (pRegs->setini & 2) ? TRUE : FALSE, pRegs->stat78 >> 7,
			m_pPPU->GetVramPtr(0), m_pPPU->GetTileCache());
		PROF_LEAVE("FetchOBJ");
	}

	// the main screen, whose backdrop can take part in color math as well
	if (pRegs->cgadsub & 0x20) SNMaskSet(pMainAddSubMask);
	else                       SNMaskClear(pMainAddSubMask);

	PROF_ENTER("RenderMain");
	RenderScreen(iLine, pRenderInfo, FALSE, tm, pRegs->tmw & _tmw, ObjLine, nObjLine, pMainAddSubMask);
	PROF_LEAVE("RenderMain");

	// is the main screen blacked out?
	switch (pRegs->cgwsel >> 6)
	{
	case 0:	 SNMaskSet(&pColorMask[0]); break;					// nowhere
	case 1:  SNMaskCopy(&pColorMask[0], pColorWindow); break;	// outside the color window
	case 2:	 SNMaskNOT(&pColorMask[0], pColorWindow); break;	// inside
	default: SNMaskClear(&pColorMask[0]); break;				// everywhere
	}

	// where does color math apply, among the pixels of the layers it is on for?
	switch ((pRegs->cgwsel >> 4) & 3)
	{
	case 0:	 SNMaskCopy(&pColorMask[1], pMainAddSubMask); break;				// everywhere
	case 1:  SNMaskAND(&pColorMask[1], pMainAddSubMask, pColorWindow); break;	// inside the color window
	case 2:	 SNMaskANDN(&pColorMask[1], pMainAddSubMask, pColorWindow); break;	// outside
	default: SNMaskClear(&pColorMask[1]); break;								// nowhere
	}

	// The sub screen: only needed for color math, or for the high resolution modes, which show it
	Bool bBlendSub = (pRegs->cgwsel & 2) ? TRUE : FALSE;
	pBlendInfo->bSubEmpty = TRUE;
	SNMaskClear(pSubAddSubMask);
	if (bHires || (bBlendSub && ts && !_MaskIsZero(&pColorMask[1])))
	{
		PROF_ENTER("RenderSub");
		RenderScreen(iLine, pRenderInfo, TRUE, ts, pRegs->tsw & _tsw, ObjLine, nObjLine, pSubAddSubMask);
		PROF_LEAVE("RenderSub");
		pBlendInfo->bSubEmpty = FALSE;
	}

	// The result is halved, except where the main screen is blacked out, and where the sub screen
	// has only its backdrop: the fixed color is used there instead
	if (pRegs->cgadsub & 0x40)
	{
		SNMaskAND(&pColorMask[2], &pColorMask[1], &pColorMask[0]);
		if (bBlendSub) SNMaskAND(&pColorMask[2], &pColorMask[2], pSubAddSubMask);
	} else
	{
		SNMaskClear(&pColorMask[2]);
	}

	pBlendInfo->bHires    = bHires;
	pBlendInfo->bBlendSub = bBlendSub;
	pBlendInfo->bColors   = bHires || bDirect;
	if (pBlendInfo->bColors)
	{
		// the pixels are not all palette entries, or are blended otherwise: hand over colors
		ResolveColors(pRenderInfo, FALSE);
		if (!pBlendInfo->bSubEmpty) ResolveColors(pRenderInfo, TRUE);
		else for (Int32 i = 0; i < 256; i++) pBlendInfo->uSub32[i] = SNPPUBLEND_TRANSPARENT;
	}
}

// Looks up the colors of the main or sub screen, to BlendInfo.uMain32/uSub32 (as SNPPUBlendSpread)
void SnesPPURender::ResolveColors(SnesRender8pInfoT *pRenderInfo, Bool bSub)
{
	const SnesPPURegsT *pRegs = m_pPPU->GetRegs();
	const SnesBGInfoT *pBGInfo = &pRenderInfo->BGInfo[0];
	Uint32 uMode = pRegs->bgmode & 7;
	const Uint8 *pLine8 = bSub ? pRenderInfo->BlendInfo.uSub8 : pRenderInfo->BlendInfo.uMain8;
	Uint32 *pOut = bSub ? pRenderInfo->BlendInfo.uSub32 : pRenderInfo->BlendInfo.uMain32;
	const Uint8 *pDirect = pRenderInfo->DirectMask[bSub ? 1 : 0].uMask8;
	Bool bDirect = (pRegs->cgwsel & 1) && (uMode == 3 || uMode == 4 || uMode == 7);

	for (Int32 i = 0; i < 256; i++)
	{
		Uint32 uPixel = pLine8[i];

		if (bDirect && ((pDirect[i >> 3] >> (i & 7)) & 1))
		{
			// the pixel is BBGGGRRR, and the tile's palette bits bgr are one more bit of each
			Uint32 uPal = 0;
			if (uMode != 7)
			{
				Uint32 uX = i - i % (pBGInfo->uMosaic + 1) + (pBGInfo->uScrollX & 7);
				uPal = pRenderInfo->Tiles[0][uX >> 3].uPal;
			}
			pOut[i] = SNPPUBlendSpread(
				((uPixel & 0x07) <<  2) | ((uPal & 1) <<  1) |
				((uPixel & 0x38) <<  4) | ((uPal & 2) <<  5) |
				((uPixel & 0xC0) <<  7) | ((uPal & 4) << 10));
		} else
		if (bSub && uPixel == 0)
		{
			pOut[i] = SNPPUBLEND_TRANSPARENT;
		} else
		{
			pOut[i] = pRenderInfo->BlendInfo.Spread[uPixel];
		}
	}
}
