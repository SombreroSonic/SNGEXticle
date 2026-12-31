//
// PSP video: GU setup, presenting the emulator frame, and CPU text drawing
// into the frame buffer for the menus.
//

#ifndef _PSPVIDEO_H
#define _PSPVIDEO_H

#include "types.h"

#define PSPVIDEO_SCREEN_W	480
#define PSPVIDEO_SCREEN_H	272
#define PSPVIDEO_TEX_W		256
#define PSPVIDEO_TEX_H		256

enum PspScaleE
{
	PSPSCALE_1X,		// 256x224, pixel exact
	PSPSCALE_FIT,		// 310x272, square pixels (Game Boy: 302x272)
	PSPSCALE_ASPECT,	// 362x272, 4:3 like a television
	PSPSCALE_FULL,		// 480x272, stretched

	PSPSCALE_NUM
};

// RGBA colour as the frame buffer stores it (R in the low byte)
#define PSPRGB(_r, _g, _b)	(0xFF000000 | ((_b) << 16) | ((_g) << 8) | (_r))

void	PspVideoInit();
void	PspVideoShutdown();

// texture the emulator renders into (256x256, RGBA8, 64-byte aligned)
Uint32	*PspVideoGetTexture();

// GPU palette lookup: lines that are a plain palette lookup are kept as 8-bit pixels plus the
// palette, and the GPU converts them, instead of the CPU writing 32-bit pixels.
void	PspVideoSetGpuPalette(Bool bEnable);
Bool	PspVideoGetGpuPalette();

// the part of the texture that is the picture (default: 256x224 at 0,0). It is shown when a frame is
// drawn; whatever is around it is not
void	PspVideoSetSource(Int32 iX, Int32 iY, Int32 iW, Int32 iH);

// call before the emulator renders a frame that will be drawn
void	PspVideoBeginFrame();

// builds the finished frame in VRAM with the GPU, waits for it, and returns it for reading
// (256 pixels per line, RGBA8; uncached)
const Uint32 *PspVideoReadFrame(Int32 iLines);

// draws the emulator frame into the back buffer;
// bDim darkens it (used as the menu background)
void	PspVideoDrawFrame(PspScaleE eScale, Bool bFilter, Bool bDim);

// clears the back buffer and draws the emulator frame into a specific rectangle (used for the corner preview in the pause menu)
void	PspVideoDrawFrameInRect(Int32 iX, Int32 iY, Int32 iW, Int32 iH, Bool bFilter, Bool bDim);

// returns the aspect-correct rectangle for the current source image inside a bounding box
void	PspVideoFitSourceRect(Int32 iBoxX, Int32 iBoxY, Int32 iBoxW, Int32 iBoxH, PspScaleE eScale,
			Int32 *piX, Int32 *piY, Int32 *piW, Int32 *piH);

// clears the back buffer
void	PspVideoClear(Uint32 uColor);

// waits for the GPU, then gives the back buffer to the CPU for text drawing
void	PspVideoSync();

// shows the back buffer (optionally waiting for vertical blank)
void	PspVideoFlip(Bool bVsync);

// CPU drawing into the back buffer (call PspVideoSync first)
void	PspVideoFillRect(Int32 iX, Int32 iY, Int32 iW, Int32 iH, Uint32 uColor);
void	PspVideoText(Int32 iX, Int32 iY, Uint32 uColor, const char *pText);
Int32	PspVideoTextWidth(const char *pText);

#endif
