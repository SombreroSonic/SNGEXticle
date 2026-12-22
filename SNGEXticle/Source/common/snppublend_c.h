
#ifndef _SNPPUBLEND_C_H
#define _SNPPUBLEND_C_H


#include "snmask.h"
#include "snppublend.h"

// The master brightness (INIDISP bits 0-3) applied to a finished pixel. The PPU scales its output
// after color math: 0 is black, and N = 1..15 scales every channel by (N+1)/16. Each 8-bit channel
// times 16 fits in 12 bits, so two channels 16 bits apart are scaled with one multiply.
static _INLINE Uint32 SNPPUBrightness32(Uint32 uPixel, Uint32 uIntensity)
{
	Uint32 uMul  = uIntensity + 1;
	Uint32 uEven = (((uPixel & 0x00FF00FF) * uMul) >> 4) & 0x00FF00FF;
	Uint32 uOdd  = ((((uPixel >> 8) & 0x00FF00FF) * uMul) >> 4) & 0x00FF00FF;
	return uIntensity ? (uEven | (uOdd << 8)) : 0;
}

// applies the master brightness to a finished line (see SNPPUBrightness32)
void SNPPUApplyBrightness(Uint32 *pLine, Int32 nPixels, Uint32 uIntensity);

// Color math is done on the console's 15-bit colors. A spread color has the 5 bits of red at bit 0,
// of blue at bit 10 and of green at bit 21, so that there is room for a carry above each of them
// and one 32-bit operation does all three.
#define SNPPUBLEND_SPREADMASK	0x03E07C1Fu
#define SNPPUBLEND_CARRYMASK	0x04008020u
#define SNPPUBLEND_TRANSPARENT	0x80000000u		// in uSub32: only the backdrop

static _INLINE Uint32 SNPPUBlendSpread(Uint32 uColor15)
{
	return (uColor15 | (uColor15 << 16)) & SNPPUBLEND_SPREADMASK;
}

static _INLINE Uint32 SNPPUBlendUnspread(Uint32 uSpread)
{
	return (uSpread | (uSpread >> 16)) & 0x7FFF;
}

// adds or subtracts two spread colors, halves the result if bHalf, or else saturates it
static _INLINE Uint32 SNPPUBlendColor(Uint32 uMain, Uint32 uSub, Bool bSub, Bool bHalf)
{
	Uint32 uResult, uCarry;
	if (bSub)
	{
		// the carry bits stay set where nothing is borrowed; the others become 0
		uResult = (uMain | SNPPUBLEND_CARRYMASK) - uSub;
		uCarry  = uResult & SNPPUBLEND_CARRYMASK;
		uResult &= uCarry - (uCarry >> 5);
		return bHalf ? ((uResult >> 1) & SNPPUBLEND_SPREADMASK) : uResult;
	}
	uResult = uMain + uSub;
	if (bHalf) return (uResult >> 1) & SNPPUBLEND_SPREADMASK;
	uCarry = uResult & SNPPUBLEND_CARRYMASK;
	return (uResult | (uCarry - (uCarry >> 5))) & SNPPUBLEND_SPREADMASK;
}

// The color math of a line: pFull and pSpread are the palette (see SNPPUBlendInfoT), pSub8 is NULL
// if the sub screen is empty, uFixed the fixed color (spread), pColorMask the main screen, color
// math and half masks, and pColors the output pixel of each of the 32768 colors. Keeps no state, so
// that another processor can run it (the PSP's Media Engine). The master brightness is not applied.
void SNPPUBlendMathLine(Uint32 *pOut, const Uint8 *pMain8, const Uint8 *pSub8, const Uint32 *pFull, const Uint32 *pSpread,
	const SNMaskT *pColorMask, Uint32 uFixed, Bool bAddSub, const Uint32 *pColors);

// Receives the lines whose output is a plain lookup of the main screen's 8-bit pixels in a
// 256-entry palette (no color math, no color window, nothing halved), so that a GPU can do the
// lookup instead (the PSP frontend). uPaletteSerial changes whenever the palette may have
// changed. uIntensity (1..15) is the master brightness: each output pixel is
// SNPPUBrightness32(pPalette32[index], uIntensity). Returns TRUE if it takes the line: the
// blender then leaves that surface line alone.
class ISNPPUPaletteLineSink
{
public:
	virtual Bool PaletteLine(Int32 iSurfaceLine, const Uint8 *pIndex8, const Uint32 *pPalette32, Uint32 uPaletteSerial, Uint32 uIntensity) = 0;

	// A line with color math, to be written to pOut (the surface line): if the sink takes it, it
	// writes SNPPUBlendMathLine's result with SNPPUApplyBrightness itself, before the frame is
	// shown. The inputs are only valid during the call, except pColors, which stays as it is until
	// the frontend changes the colors.
	virtual Bool MathLine(Uint32 *pOut, const Uint8 *pMain8, const Uint8 *pSub8, const Uint32 *pFull, const Uint32 *pSpread,
		const SNMaskT *pColorMask, Uint32 uFixed, Bool bAddSub, const Uint32 *pColors, Uint32 uIntensity, Uint32 uPaletteSerial) {return FALSE;}
};

class SNPPUBlendC : public ISNPPUBlend
{
	static ISNPPUPaletteLineSink	*m_pLineSink;
	Uint32							m_uPaletteSerial;
	const Uint32					*m_pColors;		// output pixel of each 15-bit color

	void ExecColors(const SNPPUBlendInfoT *pInfo, Uint32 *pOut, Uint32 uFixed, const SNMaskT *pColorMask, Bool bAddSub);

public:
	SNPPUBlendC() : m_uPaletteSerial(0), m_pColors(NULL) {}

	// NULL (the default) renders every line on the CPU
	static void SetPaletteLineSink(ISNPPUPaletteLineSink *pSink) {m_pLineSink = pSink;}

    virtual void Begin(class CRenderSurface *pTarget);
    virtual void Exec(SNPPUBlendInfoT *pInfo, Int32 iLine, Uint32 uFixedColor32, SNMaskT *pColorMask, Bool bAddSub, Uint32 uIntensity);
    virtual void Clear(SNPPUBlendInfoT *pInfo, Int32 iLine);
    virtual void End();
    virtual void UpdatePalette(SNPPUBlendInfoT *pInfo, Uint16 *pCGRam, Uint32 uIntensity);
    virtual void UpdatePaletteEntry(SNPPUBlendInfoT *pInfo, Uint32 uAddr, Uint32 uData, Uint32 uIntensity);
} _ALIGN(64);	// whole cache lines, for the PSP's Media Engine



#endif
