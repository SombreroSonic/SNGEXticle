//
// PSP video: GU setup, presenting the emulator frame, and CPU text drawing
// into the frame buffer for the menus.
//

#include <string.h>
#include <pspkernel.h>
#include <pspdisplay.h>
#include <pspge.h>
#include <pspgu.h>
#include "pspvideo.h"
#include "snmask.h"
#include "rendersurface.h"
#include "snppurender.h"
#include "snppublend_c.h"
#include "pspme.h"

// frame buffers in VRAM (relative addresses), 512 pixels per line, 32 bits per pixel
#define FRAME_STRIDE	512
#define FRAME_BYTES		(FRAME_STRIDE * PSPVIDEO_SCREEN_H * 4)

// the 8x8 font from the PSP SDK's debug library (256 characters, one byte per row)
extern "C" unsigned char msx[];

static unsigned int _ALIGN(16) _GuList[64 * 1024];
static Uint32 _ALIGN(64) _Texture[PSPVIDEO_TEX_W * PSPVIDEO_TEX_H];
static Uint32 _uDrawOffset;		// VRAM offset of the back buffer
static Int32 _iSrcX = 0, _iSrcY = 0, _iSrcW = 256, _iSrcH = 224;	// the picture within the texture

// the finished frame, built by the GPU when some lines are 8-bit: after the two frame buffers
#define COMPOSE_OFFSET	(2 * FRAME_BYTES)
#define COMPOSE_STRIDE	PSPVIDEO_TEX_W

//
// GPU palette lookup
//

#define MAX_PALETTES	64			// palettes kept per frame; lines beyond that use the CPU

static Uint8 _ALIGN(64) _Texture8[PSPVIDEO_TEX_W * PSPVIDEO_TEX_H];		// 8-bit lines
static Uint32 _ALIGN(64) _Palettes[MAX_PALETTES][256];

// What the lines of the frame are, in cache lines of its own: whoever runs the PPU writes it, which
// may be the Media Engine (see PspMePpuUsingMe).
struct FrameLinesT
{
	Uint8	LinePalette[PSPVIDEO_TEX_H];	// 0: 32-bit line, n: 8-bit line with palette n-1
	Int32	nPalettes;
	Uint32	uPaletteSerial;
	Uint32	uPaletteIntensity;
	Bool	bAny8;							// some line of the frame is 8-bit
	Bool	bGpuPalette;					// plain lines may be 8-bit (set for each frame)
} __attribute__((aligned(64)));

static FrameLinesT _Lines;

class CPaletteLineSink : public ISNPPUPaletteLineSink
{
public:
	virtual Bool PaletteLine(Int32 iLine, const Uint8 *pIndex8, const Uint32 *pPalette32, Uint32 uPaletteSerial, Uint32 uIntensity);

	// color math lines go to the Media Engine
	virtual Bool MathLine(Uint32 *pOut, const Uint8 *pMain8, const Uint8 *pSub8, const Uint32 *pFull, const Uint32 *pSpread,
		const SNMaskT *pColorMask, Uint32 uFixed, Bool bAddSub, const Uint32 *pColors, Uint32 uIntensity, Uint32 uPaletteSerial)
	{
		if (PspMePpuUsingMe()) return FALSE;		// this is the Media Engine
		return PspMeBlendLine(pOut, pMain8, pSub8, pFull, pSpread, pColorMask, uFixed, bAddSub, pColors, uIntensity, uPaletteSerial);
	}
};

static CPaletteLineSink _PaletteLineSink;
static Bool _bGpuPalette;
static Bool _bDrawPending;

Bool CPaletteLineSink::PaletteLine(Int32 iLine, const Uint8 *pIndex8, const Uint32 *pPalette32, Uint32 uPaletteSerial, Uint32 uIntensity)
{
	if (!_Lines.bGpuPalette || (Uint32)iLine >= PSPVIDEO_TEX_H) return FALSE;
	if (_Lines.nPalettes == 0 || uPaletteSerial != _Lines.uPaletteSerial || uIntensity != _Lines.uPaletteIntensity)
	{
		// the palette or the brightness changed since the last 8-bit line: keep a copy of the
		// palette at this brightness
		if (_Lines.nPalettes >= MAX_PALETTES) return FALSE;
		Uint32 *pCopy = _Palettes[_Lines.nPalettes];
		if (uIntensity >= 15)
		{
			memcpy(pCopy, pPalette32, 256 * sizeof(Uint32));
		} else
		{
			for (Int32 i = 0; i < 256; i++) pCopy[i] = SNPPUBrightness32(pPalette32[i], uIntensity);
		}
		_Lines.nPalettes++;
		_Lines.uPaletteSerial = uPaletteSerial;
		_Lines.uPaletteIntensity = uIntensity;
	}
	memcpy(&_Texture8[iLine * PSPVIDEO_TEX_W], pIndex8, 256);
	_Lines.LinePalette[iLine] = (Uint8)_Lines.nPalettes;
	_Lines.bAny8 = TRUE;
	return TRUE;
}

void PspVideoSetGpuPalette(Bool bEnable)
{
	_bGpuPalette = bEnable;
	SNPPUBlendC::SetPaletteLineSink(&_PaletteLineSink);
}

Bool PspVideoGetGpuPalette()
{
	return _bGpuPalette;
}

void PspVideoBeginFrame()
{
	PspMeBlendFinish();
	if (_Lines.bAny8) memset(_Lines.LinePalette, 0, sizeof(_Lines.LinePalette));
	_Lines.nPalettes = 0;
	_Lines.bAny8 = FALSE;
	_Lines.bGpuPalette = _bGpuPalette;
	if (PspMePpuUsingMe()) sceKernelDcacheWritebackInvalidateRange(&_Lines, sizeof(_Lines));
}

struct TexVertexT
{
	Uint16	u, v;
	Int16	x, y, z;
};

struct ColorVertexT
{
	Uint32	color;
	Int16	x, y, z;
};

static Uint32 *_GetDrawBuffer()
{
	// uncached view of VRAM so CPU writes go straight to memory
	return (Uint32 *)(0x44000000 + _uDrawOffset);
}

void PspVideoInit()
{
	memset(_Texture, 0, sizeof(_Texture));
	sceKernelDcacheWritebackAll();

	sceGuInit();
	sceGuStart(GU_DIRECT, _GuList);
	sceGuDrawBuffer(GU_PSM_8888, (void *)0, FRAME_STRIDE);
	sceGuDispBuffer(PSPVIDEO_SCREEN_W, PSPVIDEO_SCREEN_H, (void *)FRAME_BYTES, FRAME_STRIDE);
	sceGuOffset(2048 - PSPVIDEO_SCREEN_W / 2, 2048 - PSPVIDEO_SCREEN_H / 2);
	sceGuViewport(2048, 2048, PSPVIDEO_SCREEN_W, PSPVIDEO_SCREEN_H);
	sceGuScissor(0, 0, PSPVIDEO_SCREEN_W, PSPVIDEO_SCREEN_H);
	sceGuEnable(GU_SCISSOR_TEST);
	sceGuDisable(GU_DEPTH_TEST);
	sceGuDisable(GU_BLEND);
	sceGuDisable(GU_ALPHA_TEST);
	sceGuShadeModel(GU_FLAT);
	sceGuClearColor(0xFF000000);
	sceGuClear(GU_COLOR_BUFFER_BIT);
	sceGuFinish();
	sceGuSync(GU_SYNC_FINISH, GU_SYNC_WHAT_DONE);
	sceDisplayWaitVblankStart();
	sceGuDisplay(GU_TRUE);

	_uDrawOffset = 0;
}

void PspVideoShutdown()
{
	sceGuTerm();
}

Uint32 *PspVideoGetTexture()
{
	return _Texture;
}

void PspVideoSetSource(Int32 iX, Int32 iY, Int32 iW, Int32 iH)
{
	_iSrcX = iX;
	_iSrcY = iY;
	_iSrcW = iW;
	_iSrcH = iH;
}

// smoothing mixes in the texels next to the picture's edges: make them equal to the edges
static void _ExtendEdges()
{
	Int32 iTop = _iSrcY, iBottom = _iSrcY + _iSrcH, y;

	if (_iSrcW == PSPVIDEO_TEX_W) return;
	for (y = iTop; y < iBottom; y++)
	{
		Uint32 *pLine = _Texture + y * PSPVIDEO_TEX_W + _iSrcX;
		pLine[-1] = pLine[0];
		pLine[_iSrcW] = pLine[_iSrcW - 1];
	}
	if (iTop > 0)
		memcpy(_Texture + (iTop - 1) * PSPVIDEO_TEX_W, _Texture + iTop * PSPVIDEO_TEX_W, PSPVIDEO_TEX_W * 4);
	if (iBottom < PSPVIDEO_TEX_H)
		memcpy(_Texture + iBottom * PSPVIDEO_TEX_W, _Texture + (iBottom - 1) * PSPVIDEO_TEX_W, PSPVIDEO_TEX_W * 4);
}

static void _GetRect(PspScaleE eScale, Int32 *piX, Int32 *piY, Int32 *piW, Int32 *piH)
{
	Int32 iW, iH;
	switch (eScale)
	{
	case PSPSCALE_1X:		iW = _iSrcW; iH = _iSrcH; break;
	case PSPSCALE_FIT:		iW = (_iSrcW * PSPVIDEO_SCREEN_H + _iSrcH / 2) / _iSrcH; iH = PSPVIDEO_SCREEN_H; break;
	case PSPSCALE_ASPECT:	iW = PSPVIDEO_SCREEN_H * 4 / 3; iH = PSPVIDEO_SCREEN_H; break;
	default:				iW = PSPVIDEO_SCREEN_W; iH = PSPVIDEO_SCREEN_H; break;
	}
	*piX = (PSPVIDEO_SCREEN_W - iW) / 2;
	*piY = (PSPVIDEO_SCREEN_H - iH) / 2;
	*piW = iW;
	*piH = iH;
}

// draws texture lines [iFirst, iEnd) 1:1 into the current draw buffer, in 64 texel wide strips
static void _DrawLines1to1(Int32 iFirst, Int32 iEnd)
{
	for (Int32 iSlice = 0; iSlice < 256; iSlice += 64)
	{
		TexVertexT *pV = (TexVertexT *)sceGuGetMemory(2 * sizeof(TexVertexT));
		pV[0].u = iSlice;
		pV[0].v = iFirst;
		pV[0].x = iSlice;
		pV[0].y = iFirst;
		pV[0].z = 0;
		pV[1].u = iSlice + 64;
		pV[1].v = iEnd;
		pV[1].x = iSlice + 64;
		pV[1].y = iEnd;
		pV[1].z = 0;
		sceGuDrawArray(GU_SPRITES, GU_TEXTURE_16BIT | GU_VERTEX_16BIT | GU_TRANSFORM_2D, 2, 0, pV);
	}
}

static Bool _Has32BitLines(Int32 iLines)
{
	if (!_Lines.bAny8) return TRUE;
	for (Int32 i = 0; i < iLines; i++)
	{
		if (_Lines.LinePalette[i] == 0) return TRUE;
	}
	return FALSE;
}

// adds to the open display list: builds the frame in VRAM from the CPU's 32-bit lines and the
// 8-bit lines, which the GPU looks up in their palettes (exact copies: nearest sampling, 1:1,
// no blending)
static void _Compose(Int32 iLines)
{
	Int32 iLine, iEnd;

	sceGuDrawBufferList(GU_PSM_8888, (void *)COMPOSE_OFFSET, COMPOSE_STRIDE);
	sceGuScissor(0, 0, PSPVIDEO_TEX_W, PSPVIDEO_TEX_H);
	sceGuEnable(GU_TEXTURE_2D);
	sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGBA);
	sceGuTexFilter(GU_NEAREST, GU_NEAREST);
	sceGuTexWrap(GU_CLAMP, GU_CLAMP);

	// 32-bit lines (skip entire pass if all visible lines are 8-bit GPU palette lines)
	if (_Has32BitLines(iLines))
	{
		sceGuTexMode(GU_PSM_8888, 0, 0, 0);
		sceGuTexImage(0, PSPVIDEO_TEX_W, PSPVIDEO_TEX_H, PSPVIDEO_TEX_W, _Texture);
		sceGuTexFlush();
		for (iLine = 0; iLine < iLines; iLine = iEnd)
		{
			for (iEnd = iLine + 1; iEnd < iLines && (_Lines.LinePalette[iEnd] == 0) == (_Lines.LinePalette[iLine] == 0); iEnd++) {}
			if (_Lines.LinePalette[iLine] == 0) _DrawLines1to1(iLine, iEnd);
		}
	}

	// 8-bit lines, in runs that share a palette
	sceGuClutMode(GU_PSM_8888, 0, 0xFF, 0);
	sceGuTexMode(GU_PSM_T8, 0, 0, 0);
	sceGuTexImage(0, PSPVIDEO_TEX_W, PSPVIDEO_TEX_H, PSPVIDEO_TEX_W, _Texture8);
	for (iLine = 0; iLine < iLines; iLine = iEnd)
	{
		Uint8 uPalette = _Lines.LinePalette[iLine];
		for (iEnd = iLine + 1; iEnd < iLines && _Lines.LinePalette[iEnd] == uPalette; iEnd++) {}
		if (uPalette != 0)
		{
			sceGuClutLoad(256 / 8, _Palettes[uPalette - 1]);
			sceGuTexFlush();
			_DrawLines1to1(iLine, iEnd);
		}
	}

	sceGuScissor(0, 0, PSPVIDEO_SCREEN_W, PSPVIDEO_SCREEN_H);
}

// the emulator wrote the textures and palettes through the data cache
static void _WritebackFrame(Int32 iLines)
{
	if (PspMePpuUsingMe()) return;		// the Media Engine has written its own back
	if (_Has32BitLines(iLines))
	{
		sceKernelDcacheWritebackRange(_Texture, PSPVIDEO_TEX_W * iLines * 4);
	}
	if (_Lines.bAny8)
	{
		sceKernelDcacheWritebackRange(_Texture8, PSPVIDEO_TEX_W * iLines);
		sceKernelDcacheWritebackRange(_Palettes, _Lines.nPalettes * sizeof(_Palettes[0]));
	}
}

const Uint32 *PspVideoReadFrame(Int32 iLines)
{
	PspMeBlendFinish();
	_WritebackFrame(iLines);
	sceGuStart(GU_DIRECT, _GuList);
	_Compose(iLines);
	sceGuDisable(GU_TEXTURE_2D);
	sceGuFinish();
	sceGuSync(GU_SYNC_FINISH, GU_SYNC_WHAT_DONE);
	return (const Uint32 *)(0x44000000 + COMPOSE_OFFSET);
}

void PspVideoFitSourceRect(Int32 iBoxX, Int32 iBoxY, Int32 iBoxW, Int32 iBoxH, PspScaleE eScale,
	Int32 *piX, Int32 *piY, Int32 *piW, Int32 *piH)
{
	Int32 iW = iBoxW, iH = iBoxH;
	if (eScale == PSPSCALE_FULL)
	{
		iW = iBoxW;
		iH = iBoxH;
	} else if (eScale == PSPSCALE_ASPECT)
	{
		iW = (iBoxH * 4 + 1) / 3;
		iH = iBoxH;
		if (iW > iBoxW)
		{
			iW = iBoxW;
			iH = (iBoxW * 3 + 2) / 4;
		}
	} else
	{
		// square pixels (1x or Fit scaled to fit the bounding box)
		iW = (iBoxH * _iSrcW + _iSrcH / 2) / _iSrcH;
		iH = iBoxH;
		if (iW > iBoxW)
		{
			iW = iBoxW;
			iH = (iBoxW * _iSrcH + _iSrcW / 2) / _iSrcW;
		}
	}
	if (iW < 1) iW = 1;
	if (iH < 1) iH = 1;
	*piX = iBoxX + (iBoxW - iW) / 2;
	*piY = iBoxY + (iBoxH - iH) / 2;
	*piW = iW;
	*piH = iH;
}

void PspVideoDrawFrameInRect(Int32 iX, Int32 iY, Int32 iW, Int32 iH, Bool bFilter, Bool bDim)
{
	Int32 iSlice, iLines = _iSrcY + _iSrcH;

	PspMeBlendFinish();
	if (_iSrcX > 0)
	{
		_ExtendEdges();
		iLines++;
	}
	_WritebackFrame(iLines);

	sceGuStart(GU_DIRECT, _GuList);
	if (_Lines.bAny8) _Compose(iLines);

	sceGuDrawBufferList(GU_PSM_8888, (void *)_uDrawOffset, FRAME_STRIDE);
	sceGuClearColor(0xFF000000);
	sceGuClear(GU_COLOR_BUFFER_BIT);

	sceGuEnable(GU_TEXTURE_2D);
	sceGuTexMode(GU_PSM_8888, 0, 0, 0);
	if (_Lines.bAny8)
	{
		sceGuTexImage(0, PSPVIDEO_TEX_W, PSPVIDEO_TEX_H, COMPOSE_STRIDE, (Uint8 *)sceGeEdramGetAddr() + COMPOSE_OFFSET);
	} else
	{
		sceGuTexImage(0, PSPVIDEO_TEX_W, PSPVIDEO_TEX_H, PSPVIDEO_TEX_W, _Texture);
	}
	if (bDim)
	{
		sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGB);
		sceGuColor(0xFF505050);
	} else
	{
		sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGB);
		sceGuColor(0xFFFFFFFF);
	}
	sceGuTexFilter(bFilter ? GU_LINEAR : GU_NEAREST, bFilter ? GU_LINEAR : GU_NEAREST);
	sceGuTexWrap(GU_CLAMP, GU_CLAMP);
	sceGuTexFlush();

	// draw in 64 texel wide strips: much faster for the texture cache than one quad
	for (iSlice = 0; iSlice < _iSrcW; iSlice += 64)
	{
		Int32 iSliceEnd = (iSlice + 64 < _iSrcW) ? iSlice + 64 : _iSrcW;
		TexVertexT *pV = (TexVertexT *)sceGuGetMemory(2 * sizeof(TexVertexT));
		pV[0].u = _iSrcX + iSlice;
		pV[0].v = _iSrcY;
		pV[0].x = iX + (iSlice * iW) / _iSrcW;
		pV[0].y = iY;
		pV[0].z = 0;
		pV[1].u = _iSrcX + iSliceEnd;
		pV[1].v = _iSrcY + _iSrcH;
		pV[1].x = iX + (iSliceEnd * iW) / _iSrcW;
		pV[1].y = iY + iH;
		pV[1].z = 0;
		sceGuDrawArray(GU_SPRITES, GU_TEXTURE_16BIT | GU_VERTEX_16BIT | GU_TRANSFORM_2D, 2, 0, pV);
	}

	sceGuDisable(GU_TEXTURE_2D);
	sceGuFinish();
	_bDrawPending = TRUE;
}

void PspVideoDrawFrame(PspScaleE eScale, Bool bFilter, Bool bDim)
{
	Int32 iX, iY, iW, iH;
	_GetRect(eScale, &iX, &iY, &iW, &iH);
	PspVideoDrawFrameInRect(iX, iY, iW, iH, bFilter, bDim);
}

void PspVideoClear(Uint32 uColor)
{
	sceGuStart(GU_DIRECT, _GuList);
	sceGuDrawBufferList(GU_PSM_8888, (void *)_uDrawOffset, FRAME_STRIDE);
	sceGuClearColor(uColor);
	sceGuClear(GU_COLOR_BUFFER_BIT);
	sceGuFinish();
	_bDrawPending = TRUE;
}

void PspVideoSync()
{
	// Menu and FPS overlays already wait before drawing text on the CPU.
	if (!_bDrawPending) return;
	sceGuSync(GU_SYNC_FINISH, GU_SYNC_WHAT_DONE);
	_bDrawPending = FALSE;
}

void PspVideoFlip(Bool bVsync)
{
	PspVideoSync();
	if (bVsync) sceDisplayWaitVblankStart();
	_uDrawOffset = (Uint32)sceGuSwapBuffers();
}

void PspVideoFillRect(Int32 iX, Int32 iY, Int32 iW, Int32 iH, Uint32 uColor)
{
	Uint32 *pBuffer = _GetDrawBuffer();
	Int32 x, y;

	if (iX < 0) {iW += iX; iX = 0;}
	if (iY < 0) {iH += iY; iY = 0;}
	if (iX + iW > PSPVIDEO_SCREEN_W) iW = PSPVIDEO_SCREEN_W - iX;
	if (iY + iH > PSPVIDEO_SCREEN_H) iH = PSPVIDEO_SCREEN_H - iY;

	for (y = 0; y < iH; y++)
	{
		Uint32 *pLine = pBuffer + (iY + y) * FRAME_STRIDE + iX;
		for (x = 0; x < iW; x++) pLine[x] = uColor;
	}
}

Int32 PspVideoTextWidth(const char *pText)
{
	return (Int32)strlen(pText) * 8;
}

void PspVideoText(Int32 iX, Int32 iY, Uint32 uColor, const char *pText)
{
	Uint32 *pBuffer = _GetDrawBuffer();
	Uint32 uShadow = 0xFF000000;

	for (; *pText; pText++, iX += 8)
	{
		const Uint8 *pGlyph = &msx[(Uint8)*pText * 8];
		Int32 x, y;

		if (iX < 0 || iX + 9 > PSPVIDEO_SCREEN_W || iY < 0 || iY + 9 > PSPVIDEO_SCREEN_H) continue;

		// drop shadow first (for readability over the game picture), then the glyph
		for (y = 0; y < 8; y++)
		{
			Uint32 *pLine = pBuffer + (iY + y + 1) * FRAME_STRIDE + iX + 1;
			for (x = 0; x < 8; x++) if (pGlyph[y] & (0x80 >> x)) pLine[x] = uShadow;
		}
		for (y = 0; y < 8; y++)
		{
			Uint32 *pLine = pBuffer + (iY + y) * FRAME_STRIDE + iX;
			for (x = 0; x < 8; x++) if (pGlyph[y] & (0x80 >> x)) pLine[x] = uColor;
		}
	}
}
