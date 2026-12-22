
#include <stdlib.h>
#include <string.h>
#include "types.h"
#include "prof.h"
#include "snmask.h"
#include "rendersurface.h"
#include "snppurender.h"
#include "snppublend_c.h"
#include "snppucolor.h"


// output pixels of all colors, for surfaces whose channels are not in the order of snppucolor.h's
static Uint32	*_pConverted;
static Uint32	_uConvertedShifts, _uConvertedSerial;

static const Uint32 *_GetColors(const PixelFormatT *pFormat)
{
	const Uint32 *pColors = SNPPUColorGetPalette();
	Uint32 uShifts = pFormat->uRedShift | (pFormat->uGreenShift << 8) | (pFormat->uBlueShift << 16);

	if (uShifts == (0 | (8 << 8) | (16 << 16))) return pColors;

	if (!_pConverted)
	{
		_pConverted = (Uint32 *)malloc(SNPPUCOLOR_NUM * sizeof(Uint32));
		if (!_pConverted) return pColors;		// wrong colors rather than none
		_uConvertedShifts = ~uShifts;
	}
	if (_uConvertedShifts != uShifts || _uConvertedSerial != SNPPUColorGetSerial())
	{
		for (Int32 i = 0; i < SNPPUCOLOR_NUM; i++)
		{
			_pConverted[i] = (((pColors[i] >>  0) & 0xFF) << pFormat->uRedShift) |
							 (((pColors[i] >>  8) & 0xFF) << pFormat->uGreenShift) |
							 (((pColors[i] >> 16) & 0xFF) << pFormat->uBlueShift);
		}
		_uConvertedShifts = uShifts;
		_uConvertedSerial = SNPPUColorGetSerial();
	}
	return _pConverted;
}


static Bool _MaskIsZero(const SNMaskT *pMask)
{
	return (pMask->uMask64[0] | pMask->uMask64[1] | pMask->uMask64[2] | pMask->uMask64[3]) == 0;
}

static Bool _MaskIsFull(const SNMaskT *pMask)
{
	return (pMask->uMask64[0] & pMask->uMask64[1] & pMask->uMask64[2] & pMask->uMask64[3]) == ~(Uint64)0;
}

// main screen only: a palette lookup, black where the main screen is masked
static void _PaletteLine32(Uint32 * __restrict pOut, const Uint8 * __restrict pMain8, const Uint32 * __restrict pFull, const SNMaskT *pMask)
{
	for (Int32 i = 0; i < 256; i += 8, pOut += 8, pMain8 += 8)
	{
		Uint32 uMask = pMask->uMask8[i >> 3];
		if (uMask == 0xFF)
		{
			pOut[0] = pFull[pMain8[0]];
			pOut[1] = pFull[pMain8[1]];
			pOut[2] = pFull[pMain8[2]];
			pOut[3] = pFull[pMain8[3]];
			pOut[4] = pFull[pMain8[4]];
			pOut[5] = pFull[pMain8[5]];
			pOut[6] = pFull[pMain8[6]];
			pOut[7] = pFull[pMain8[7]];
		} else
		{
			for (Int32 j = 0; j < 8; j++) pOut[j] = ((uMask >> j) & 1) ? pFull[pMain8[j]] : 0;
		}
	}
}

void SNPPUApplyBrightness(Uint32 *pLine, Int32 nPixels, Uint32 uIntensity)
{
	Int32 i;

	if (uIntensity == 0)
	{
		memset(pLine, 0, nPixels * sizeof(Uint32));
		return;
	}
	for (i = 0; i < nPixels; i++)
	{
		pLine[i] = SNPPUBrightness32(pLine[i], uIntensity);
	}
}

// 8 pixels which all have color math, with the main screen shown
template <Bool SUB, Bool HALF, Bool FIXED>
static _INLINE void _Math8(Uint32 * __restrict pOut, const Uint8 * __restrict pMain8, const Uint8 * __restrict pSub8,
	const Uint32 * __restrict pSpread, Uint32 uFixed, const Uint32 * __restrict pColors)
{
	for (Int32 j = 0; j < 8; j++)
	{
		Uint32 uSub = (!FIXED && pSub8[j]) ? pSpread[pSub8[j]] : uFixed;
		pOut[j] = pColors[SNPPUBlendUnspread(SNPPUBlendColor(pSpread[pMain8[j]], uSub, SUB, HALF))];
	}
}

template <Bool SUB, Bool FIXED>
static void _MathLine(Uint32 * __restrict pOut, const Uint8 * __restrict pMain8, const Uint8 * __restrict pSub8,
	const Uint32 * __restrict pFull, const Uint32 * __restrict pSpread,
	const SNMaskT * __restrict pColorMask, Uint32 uFixed, const Uint32 * __restrict pColors)
{
	for (Int32 i = 0; i < 256; i += 8, pOut += 8, pMain8 += 8)
	{
		Uint32 uMain = pColorMask[0].uMask8[i >> 3];
		Uint32 uMath = pColorMask[1].uMask8[i >> 3];
		Uint32 uHalf = pColorMask[2].uMask8[i >> 3];
		const Uint8 *pSub = FIXED ? NULL : pSub8 + i;

		if ((uMain & uMath) == 0xFF && (uHalf == 0 || uHalf == 0xFF))
		{
			if (uHalf) _Math8<SUB, TRUE, FIXED>(pOut, pMain8, pSub, pSpread, uFixed, pColors);
			else       _Math8<SUB, FALSE, FIXED>(pOut, pMain8, pSub, pSpread, uFixed, pColors);
			continue;
		}
		for (Int32 j = 0; j < 8; j++)
		{
			if (!((uMath >> j) & 1))
			{
				pOut[j] = ((uMain >> j) & 1) ? pFull[pMain8[j]] : 0;
			} else
			{
				Uint32 uMain32 = ((uMain >> j) & 1) ? pSpread[pMain8[j]] : 0;
				Uint32 uSub32  = (!FIXED && pSub[j]) ? pSpread[pSub[j]] : uFixed;
				pOut[j] = pColors[SNPPUBlendUnspread(SNPPUBlendColor(uMain32, uSub32, SUB, (uHalf >> j) & 1))];
			}
		}
	}
}

void SNPPUBlendMathLine(Uint32 *pOut, const Uint8 *pMain8, const Uint8 *pSub8, const Uint32 *pFull, const Uint32 *pSpread,
	const SNMaskT *pColorMask, Uint32 uFixed, Bool bAddSub, const Uint32 *pColors)
{
	if (pSub8)
	{
		if (bAddSub) _MathLine<TRUE, FALSE>(pOut, pMain8, pSub8, pFull, pSpread, pColorMask, uFixed, pColors);
		else         _MathLine<FALSE, FALSE>(pOut, pMain8, pSub8, pFull, pSpread, pColorMask, uFixed, pColors);
	} else
	{
		if (bAddSub) _MathLine<TRUE, TRUE>(pOut, pMain8, NULL, pFull, pSpread, pColorMask, uFixed, pColors);
		else         _MathLine<FALSE, TRUE>(pOut, pMain8, NULL, pFull, pSpread, pColorMask, uFixed, pColors);
	}
}

static void _ClearLine32(Uint32 *pPixels, Int32 nPixels, Uint32 uColor, Uint32 uBGMask)
{
	while (nPixels > 0)
	{
		pPixels[0] = uColor;

		pPixels++;
		nPixels--;
	}

}


ISNPPUPaletteLineSink	*SNPPUBlendC::m_pLineSink;
Uint32					SNPPUBlendC::m_uPaletteSerial;
const Uint32			*SNPPUBlendC::m_pColors;

void SNPPUBlendC::Begin(CRenderSurface *pTarget)
{
    m_pTarget = pTarget;
    m_pColors = _GetColors(pTarget->GetFormat());
}

void SNPPUBlendC::End()
{
    m_pTarget = NULL;
}


// The palette is kept at full brightness: Exec applies the master brightness (uIntensity) to each
// finished line, after color math, as the hardware does
void SNPPUBlendC::UpdatePalette(SNPPUBlendInfoT *pInfo, Uint16 *pCGRam, Uint32 uIntensity)
{
	for (Int32 iEntry = 0; iEntry < 256; iEntry++)
	{
		UpdatePaletteEntry(pInfo, iEntry, pCGRam[iEntry], uIntensity);
	}
}

void SNPPUBlendC::UpdatePaletteEntry(SNPPUBlendInfoT *pInfo, Uint32 uAddr, Uint32 uData, Uint32 uIntensity)
{
	if (m_pTarget)
	{
		m_uPaletteSerial++;
		pInfo->Full[uAddr]   = m_pColors[uData & 0x7FFF];
		pInfo->Spread[uAddr] = SNPPUBlendSpread(uData & 0x7FFF);
	}
}



// returns a pointer to write a finished 32-bit line to: the surface itself when possible
static Uint32 *_GetOutputLine(CRenderSurface *pTarget, Int32 iLine, Uint32 *pScratch)
{
	if (pTarget->GetFormat()->uBitDepth == 32)
	{
		return (Uint32 *)pTarget->GetLinePtr(iLine - pTarget->GetLineOffset());	// NULL if off-surface
	}
	return pScratch;
}

// A line whose colors the renderer looked up itself. In high resolution, the main screen has the odd
// half pixels and the sub screen the even ones: the output is as wide as ever, so each pixel is the
// average of the two, which is also about what a television shows.
void SNPPUBlendC::ExecColors(const SNPPUBlendInfoT *pInfo, Uint32 *pOut, Uint32 uFixed, const SNMaskT *pColorMask, Bool bAddSub)
{
	for (Int32 i = 0; i < 256; i++)
	{
		Uint32 uBit   = 1u << (i & 7);
		Bool   bShow  = (pColorMask[0].uMask8[i >> 3] & uBit) ? TRUE : FALSE;
		Bool   bMath  = (pColorMask[1].uMask8[i >> 3] & uBit) ? TRUE : FALSE;
		Bool   bHalf  = (pColorMask[2].uMask8[i >> 3] & uBit) ? TRUE : FALSE;
		Uint32 uMain  = bShow ? pInfo->uMain32[i] : 0;
		Uint32 uSub   = pInfo->uSub32[i];
		Bool   bClear = (uSub == SNPPUBLEND_TRANSPARENT);
		Uint32 uColor = uMain;

		if (bMath) uColor = SNPPUBlendColor(uMain, (pInfo->bBlendSub && !bClear) ? uSub : uFixed, bAddSub, bHalf);
		uColor = m_pColors[SNPPUBlendUnspread(uColor)];

		if (pInfo->bHires)
		{
			// the even half pixel has color math where the odd one does, with the screens swapped
			Uint32 uEven = !bShow ? 0 : (bClear ? pInfo->Spread[0] : uSub);
			if (bMath) uEven = SNPPUBlendColor(uEven, pInfo->bBlendSub ? uMain : uFixed, bAddSub, bHalf);
			uEven = m_pColors[SNPPUBlendUnspread(uEven)];
			uColor = (uColor & uEven) + (((uColor ^ uEven) >> 1) & 0x7F7F7F7F);
		}
		pOut[i] = uColor;
	}
}

void SNPPUBlendC::Exec(SNPPUBlendInfoT *pInfo, Int32 iLine, Uint32 uFixedColor16, SNMaskT *pColorMask, Bool bAddSub, Uint32 uIntensity)
{
	Uint32 *pOut = _GetOutputLine(m_pTarget, iLine, pInfo->uLine32);
	Uint32 uFixed = SNPPUBlendSpread(uFixedColor16);

	if (!pOut)
	{
		return;
	}

	if (pInfo->bColors)
	{
		PROF_ENTER("ColorMath");
		ExecColors(pInfo, pOut, uFixed, pColorMask, bAddSub);
		PROF_LEAVE("ColorMath");
	}
	else
	// Games often leave color math on with an empty sub screen and a black fixed color: that is no
	// color math either, unless the result is halved
	if (_MaskIsZero(&pColorMask[1]) || (pInfo->bSubEmpty && uFixedColor16 == 0 && _MaskIsZero(&pColorMask[2])))
	{
		if (m_pLineSink && _MaskIsFull(&pColorMask[0]) &&
			m_pLineSink->PaletteLine(iLine - m_pTarget->GetLineOffset(), pInfo->uMain8, pInfo->Full, m_uPaletteSerial, uIntensity))
		{
			return;
		}

		PROF_ENTER("PaletteLine");
		_PaletteLine32(pOut, pInfo->uMain8, pInfo->Full, &pColorMask[0]);
		PROF_LEAVE("PaletteLine");
	}
	else
	{
		const Uint8 *pSub8 = pInfo->bSubEmpty ? NULL : pInfo->uSub8;

		// another processor may do the color math (the PSP's Media Engine)
		if (m_pLineSink && pOut != pInfo->uLine32 &&
			m_pLineSink->MathLine(pOut, pInfo->uMain8, pSub8, pInfo->Full, pInfo->Spread,
				pColorMask, uFixed, bAddSub, m_pColors, uIntensity, m_uPaletteSerial))
		{
			return;
		}

		PROF_ENTER("ColorMath");
		SNPPUBlendMathLine(pOut, pInfo->uMain8, pSub8, pInfo->Full, pInfo->Spread, pColorMask, uFixed, bAddSub, m_pColors);
		PROF_LEAVE("ColorMath");
	}

	if (uIntensity < 15)
	{
		SNPPUApplyBrightness(pOut, 256, uIntensity);
	}

	if (pOut == pInfo->uLine32)
	{
		// surface is not 32-bit: let it convert the line
		PROF_ENTER("SubmitLine");
		m_pTarget->RenderLine32(iLine, pInfo->uLine32, 256);
		PROF_LEAVE("SubmitLine");
	}
}



void SNPPUBlendC::Clear(SNPPUBlendInfoT *pInfo, Int32 iLine)
{
	Uint32 *pOut = _GetOutputLine(m_pTarget, iLine, pInfo->uLine32);
	if (!pOut)
	{
		return;
	}

	_ClearLine32(pOut, 256, 0x0000000, 0);

	if (pOut == pInfo->uLine32)
	{
		// submit line to surface
		PROF_ENTER("SubmitLine");
		m_pTarget->RenderLine32(iLine, pInfo->uLine32, 256);
		PROF_LEAVE("SubmitLine");
	}
}

