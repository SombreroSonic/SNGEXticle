


#ifndef _SNPPUBLEND_H
#define _SNPPUBLEND_H

#include "palette.h"

#if CODE_PLATFORM == CODE_PS2

struct SNPPUBlendInfoT
{
    PaletteT    Pal[1] _ALIGN(16);
	Uint8	    uMain8[256] _ALIGN(64);
	Uint8	    uSub8[256] _ALIGN(16);
	Uint8	    uAttrib8[256] _ALIGN(64);
};
#else
struct SNPPUBlendInfoT
{
    Uint32      Full[256] _ALIGN(16);		// the palette, as output pixels (at full brightness)
    Uint32      Spread[256] _ALIGN(16);		// and as SNPPUBlendSpread, for color math

    // set by the renderer for each line
    Bool        bSubEmpty;					// nothing but the backdrop on the sub screen: uSub8 is not valid
    Bool        bColors;					// the colors are in uMain32/uSub32 (as SNPPUBlendSpread)
    Bool        bHires;						// the sub screen is the even half pixels (only with bColors)
    Bool        bBlendSub;					// color math is with the sub screen, not only the fixed color

    Uint32      uMain32[256] _ALIGN(16);
    Uint32      uSub32[256] _ALIGN(16);
    Uint32      uLine32[256] _ALIGN(16);

	Uint8	    uMain8[256] _ALIGN(64);
	Uint8	    uSub8[256] _ALIGN(16);
};


#endif

class ISNPPUBlend
{
protected:
    CRenderSurface *m_pTarget;

public:
    virtual void Begin(class CRenderSurface *pTarget)=0;
    virtual void Exec(SNPPUBlendInfoT *pInfo, Int32 iLine, Uint32 uFixedColor32, SNMaskT *pColorMask, Bool bAddSub, Uint32 uIntensity)=0;
    virtual void Clear(SNPPUBlendInfoT *pInfo, Int32 iLine)=0;
    virtual void End()=0;
    virtual void UpdatePalette(SNPPUBlendInfoT *pInfo, Uint16 *pCGRam, Uint32 uIntensity)=0;
    virtual void UpdatePaletteEntry(SNPPUBlendInfoT *pInfo, Uint32 uAddr, Uint32 uData, Uint32 uIntensity)=0;
};


#endif

