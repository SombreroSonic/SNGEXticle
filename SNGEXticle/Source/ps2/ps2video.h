//
// PS2 video: the emulator's picture as a texture of the GS, and aspect-correct
// 4:3 text, panels and translucent overlays for the menus.
//

#ifndef _PS2VIDEO_H
#define _PS2VIDEO_H

#include "types.h"

// Virtual 4:3 menu canvas, mapped to fill the full framebuffer of every video
// mode (480i, 240p, 480p, 576i, 288p) so text and panels keep their true 4:3
// proportions instead of stretching or leaving letterbox bars.
#define PS2VIDEO_W			640
#define PS2VIDEO_H			480
#define PS2VIDEO_CHAR_W		12
#define PS2VIDEO_CHAR_H		16
#define PS2VIDEO_TITLE_W	14
#define PS2VIDEO_TITLE_H	18

#define PS2VIDEO_TEX_W		256
#define PS2VIDEO_TEX_H		256

enum Ps2ModeE
{
	PS2MODE_480I,		// NTSC, 60 Hz
	PS2MODE_240P,		// NTSC without interlace, like the original consoles
	PS2MODE_480P,		// 60 Hz; component cable only
	PS2MODE_576I,		// PAL, 50 Hz
	PS2MODE_288P,		// PAL without interlace

	PS2MODE_NUM
};

enum Ps2ScaleE
{
	PS2SCALE_FIT,		// the whole height, square pixels
	PS2SCALE_FULL,		// the whole 4:3 screen
	PS2SCALE_SHARP,		// whole multiples of the pixels
	PS2SCALE_WIDE,		// the whole height, for a 16:9 television

	PS2SCALE_NUM
};

#define PS2RGB(_r, _g, _b)	((Uint32)(((_b) << 16) | ((_g) << 8) | (_r)))

// starts in the default mode: the one for the console's region
void		Ps2VideoInit();
Ps2ModeE	Ps2VideoDefaultMode();
void		Ps2VideoSetMode(Ps2ModeE eMode);
const char	*Ps2VideoGetModeName(Ps2ModeE eMode);

// microseconds from one picture of the television to the next
Uint32		Ps2VideoPeriodUs();

// the texture the emulator renders into (256x256, R,G,B,A bytes)
Uint32		*Ps2VideoGetTexture();

// the part of the texture that is the picture
void		Ps2VideoSetSource(Int32 iX, Int32 iY, Int32 iW, Int32 iH);

// uploads the texture. The GS keeps it, so that it can be drawn again behind a menu
void		Ps2VideoUpload();

void		Ps2VideoClear(Uint32 uColor);

// draws the picture; bDim: darker, as the background of a menu
void		Ps2VideoDrawPicture(Ps2ScaleE eScale, Bool bFilter, Bool bDim);

void		Ps2VideoFillRect(Int32 iX, Int32 iY, Int32 iW, Int32 iH, Uint32 uColor);
void		Ps2VideoFillRectAlpha(Int32 iX, Int32 iY, Int32 iW, Int32 iH, Uint32 uColor, Uint32 uAlpha);
void		Ps2VideoText(Int32 iX, Int32 iY, Uint32 uColor, const char *pText);
void		Ps2VideoTextEx(Int32 iX, Int32 iY, Int32 iCharW, Int32 iCharH, Uint32 uColor, const char *pText, Bool bShadow);
Int32		Ps2VideoTextWidth(const char *pText);
Int32		Ps2VideoTextWidthEx(const char *pText, Int32 iCharW);

// shows what was drawn. bWait: at the start of the television's next picture
void		Ps2VideoFlip(Bool bWait);

#endif
