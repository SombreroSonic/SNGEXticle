//
// PS2 video: the emulator's picture as a texture of the GS, and aspect-correct
// 4:3 text, panels and translucent overlays for the menus.
//

#include <string.h>
#include <kernel.h>
#include <gsKit.h>
#include <dmaKit.h>
#include "ps2video.h"

// ps2sdk's debug font: 256 characters of 8x8 pixels, a byte per row, the top bit on the left
extern "C" const Uint8 msx[];

// Printable ASCII (0x20..0x7F, 96 glyphs) upscaled 2x via Scale2x (16x16) into
// 20x20 padded cells (12 cols x 8 rows = 240x160 inside a 256x256 CT32 atlas).
// Transparent padding uses 0x00FFFFFF so linear filtering never creates dark halos
// or bleeds neighboring glyphs.
#define FONT_FIRST_CHAR	0x20
#define FONT_LAST_CHAR	0x7F
#define FONT_COLS		12
#define FONT_CELL		20
#define FONT_GLYPH		16
#define FONT_PAD		2
#define FONT_W			256
#define FONT_H			256

#define QUEUE_BYTES		(256 * 1024)

static GSGLOBAL *_pGs;
static Ps2ModeE _eMode, _eDefaultMode;
static Uint32 _ALIGN(64) _Texture[PS2VIDEO_TEX_W * PS2VIDEO_TEX_H];
static Uint32 _ALIGN(64) _FontPixels[FONT_W * FONT_H];
static GSTEXTURE _Picture, _Font;
static Int32 _iSrcX, _iSrcY, _iSrcW = PS2VIDEO_TEX_W, _iSrcH = 224;
static Int32 _nLineHeight = 1;			// scanline doubling factor for non-interlaced modes
static float _fScaleX = 1.0f, _fScaleY = 1.0f;

static inline float _PixX(Int32 iX)
{
	return (float)iX * _fScaleX;
}

static inline float _PixY(Int32 iY)
{
	return (float)iY * _fScaleY;
}

static inline u64 _Color(Uint32 uColor, Uint32 uAlpha)
{
	return GS_SETREG_RGBAQ(uColor & 0xFFu, (uColor >> 8) & 0xFFu, (uColor >> 16) & 0xFFu, uAlpha, 0);
}

// GS texture modulation treats 0x80 as 1.0; map 0..255 -> 0..128 accurately so
// pure white stays full brightness instead of clamping to 0x7F.
static inline u64 _ModColor(Uint32 uColor, Uint32 uAlpha)
{
	Uint32 r = uColor & 0xFFu;
	Uint32 g = (uColor >> 8) & 0xFFu;
	Uint32 b = (uColor >> 16) & 0xFFu;
	return GS_SETREG_RGBAQ(
		(r + ((r & 0x80u) >> 7)) >> 1,
		(g + ((g & 0x80u) >> 7)) >> 1,
		(b + ((b & 0x80u) >> 7)) >> 1,
		uAlpha, 0);
}

static inline int _MsxPixel(int iChar, int iX, int iY)
{
	if (iX < 0 || iX >= 8 || iY < 0 || iY >= 8) return 0;
	return (msx[iChar * 8 + iY] & (0x80 >> iX)) ? 1 : 0;
}

static void _BuildFontAtlas()
{
	// Transparent white everywhere so linear filtering stays fringe-free for any tint color
	for (int i = 0; i < FONT_W * FONT_H; i++) _FontPixels[i] = 0x00FFFFFFu;

	for (int iChar = FONT_FIRST_CHAR; iChar <= FONT_LAST_CHAR; iChar++)
	{
		int iIdx = iChar - FONT_FIRST_CHAR;
		int iCellX = (iIdx % FONT_COLS) * FONT_CELL + FONT_PAD;
		int iCellY = (iIdx / FONT_COLS) * FONT_CELL + FONT_PAD;

		// Scale2x (EPX) gives smooth diagonal strokes and thicker stems that resist 480i flicker
		for (int iY = 0; iY < 8; iY++)
		{
			for (int iX = 0; iX < 8; iX++)
			{
				int p = _MsxPixel(iChar, iX, iY);
				int a = _MsxPixel(iChar, iX, iY - 1);
				int b = _MsxPixel(iChar, iX + 1, iY);
				int c = _MsxPixel(iChar, iX - 1, iY);
				int d = _MsxPixel(iChar, iX, iY + 1);
				int e0, e1, e2, e3;

				if (a != d && c != b)
				{
					e0 = (a == c) ? a : p;
					e1 = (a == b) ? a : p;
					e2 = (d == c) ? d : p;
					e3 = (d == b) ? d : p;
				} else
				{
					e0 = e1 = e2 = e3 = p;
				}

				Uint32 *pRow0 = _FontPixels + (iCellY + iY * 2) * FONT_W + iCellX + iX * 2;
				Uint32 *pRow1 = pRow0 + FONT_W;
				if (e0) pRow0[0] = 0x80FFFFFFu;
				if (e1) pRow0[1] = 0x80FFFFFFu;
				if (e2) pRow1[0] = 0x80FFFFFFu;
				if (e3) pRow1[1] = 0x80FFFFFFu;
			}
		}
	}
}

static void _SetupTexture(GSTEXTURE *pTexture, Uint32 *pMem, Uint32 uW, Uint32 uH, Uint32 uFilter)
{
	memset(pTexture, 0, sizeof(*pTexture));
	pTexture->Width  = uW;
	pTexture->Height = uH;
	pTexture->PSM    = GS_PSM_CT32;
	pTexture->Mem    = (u32 *)pMem;
	pTexture->Filter = uFilter;
	pTexture->Vram   = gsKit_vram_alloc(_pGs, gsKit_texture_size(uW, uH, GS_PSM_CT32), GSKIT_ALLOC_USERBUFFER);
}

static void _Upload(GSTEXTURE *pTexture)
{
	SyncDCache(pTexture->Mem, pTexture->Mem + pTexture->Width * pTexture->Height);
	gsKit_texture_upload(_pGs, pTexture);
	// the memory is written to again soon
	dmaKit_wait(DMA_CHANNEL_GIF, 0);
}

// each of the two buffers has its own drawing context on the GS, with its own settings
static void _SetContext()
{
	gsKit_set_test(_pGs, GS_ZTEST_OFF);
	gsKit_set_primalpha(_pGs, GS_SETREG_ALPHA(0, 1, 0, 1, 0), 0);		// ordinary transparency
}

void Ps2VideoSetMode(Ps2ModeE eMode)
{
	Bool bPal = eMode == PS2MODE_576I || eMode == PS2MODE_288P;

	_eMode = eMode;
	_pGs->Mode      = bPal ? GS_MODE_PAL : GS_MODE_NTSC;
	_pGs->Interlace = GS_INTERLACED;
	_pGs->Field     = GS_FIELD;
	_pGs->Width     = PS2VIDEO_W;
	_pGs->Height    = bPal ? 512 : 448;
	if (eMode == PS2MODE_240P || eMode == PS2MODE_288P)
	{
		_pGs->Interlace = GS_NONINTERLACED;
		_pGs->Field     = GS_FRAME;
		_pGs->Height   /= 2;
	} else
	if (eMode == PS2MODE_480P)
	{
		_pGs->Mode      = GS_MODE_DTV_480P;
		_pGs->Interlace = GS_NONINTERLACED;
		_pGs->Field     = GS_FRAME;
		_pGs->Height    = 480;
	}
	_pGs->PSM  = GS_PSM_CT32;
	_pGs->PSMZ = GS_PSMZ_16S;
	_pGs->DoubleBuffering = GS_SETTING_ON;
	_pGs->ZBuffering      = GS_SETTING_OFF;
	_pGs->Dithering       = GS_SETTING_OFF;
	_pGs->PrimAlphaEnable = GS_SETTING_OFF;

	gsKit_vram_clear(_pGs);
	gsKit_init_screen(_pGs);
	gsKit_mode_switch(_pGs, GS_ONESHOT);
	_SetContext();

	// Map the virtual 640x480 4:3 menu canvas across the full framebuffer of every mode
	// (no dead PAL letterbox bars and consistent aspect ratio across 480i/240p/480p/576i/288p)
	_nLineHeight = (eMode == PS2MODE_240P || eMode == PS2MODE_288P) ? 2 : 1;
	_fScaleX = (float)_pGs->Width / (float)PS2VIDEO_W;
	_fScaleY = (float)_pGs->Height / (float)PS2VIDEO_H;

	// the buffers moved, and with them the textures (2.5 MB FBs + 256 KB pic + 256 KB font = 3.0 MB / 4.0 MB)
	_SetupTexture(&_Picture, _Texture, PS2VIDEO_TEX_W, PS2VIDEO_TEX_H, GS_FILTER_NEAREST);
	_SetupTexture(&_Font, _FontPixels, FONT_W, FONT_H, GS_FILTER_LINEAR);
	_Upload(&_Picture);
	_Upload(&_Font);

	// neither buffer has anything in it yet
	for (int i = 0; i < 2; i++)
	{
		Ps2VideoClear(0);
		Ps2VideoFlip(TRUE);
	}
}

Ps2ModeE Ps2VideoDefaultMode()
{
	return _eDefaultMode;
}

const char *Ps2VideoGetModeName(Ps2ModeE eMode)
{
	static const char *_Names[PS2MODE_NUM] = {"480i (60 Hz)", "240p (60 Hz)", "480p (component)", "576i (50 Hz)", "288p (50 Hz)"};
	return _Names[eMode];
}

void Ps2VideoInit()
{
	_BuildFontAtlas();

	_pGs = gsKit_init_global_custom(QUEUE_BYTES, 4096);
	dmaKit_init(D_CTRL_RELE_OFF, D_CTRL_MFD_OFF, D_CTRL_STS_UNSPEC, D_CTRL_STD_OFF, D_CTRL_RCYC_8, 1 << DMA_CHANNEL_GIF);
	dmaKit_chan_init(DMA_CHANNEL_GIF);
	_eDefaultMode = (gsKit_check_rom() == GS_MODE_PAL) ? PS2MODE_576I : PS2MODE_480I;
	Ps2VideoSetMode(_eDefaultMode);
}

Uint32 Ps2VideoPeriodUs()
{
	return (_pGs->Mode == GS_MODE_PAL) ? 20000 : 16683;
}

Uint32 *Ps2VideoGetTexture()
{
	return _Texture;
}

void Ps2VideoSetSource(Int32 iX, Int32 iY, Int32 iW, Int32 iH)
{
	_iSrcX = iX;
	_iSrcY = iY;
	_iSrcW = iW;
	_iSrcH = iH;
}

void Ps2VideoUpload()
{
	_Upload(&_Picture);
}

void Ps2VideoClear(Uint32 uColor)
{
	gsKit_clear(_pGs, _Color(uColor, 0x80));
}

void Ps2VideoDrawPicture(Ps2ScaleE eScale, Bool bFilter, Bool bDim)
{
	float fW = (float)_pGs->Width, fH = (float)_pGs->Height;

	if (eScale == PS2SCALE_SHARP)
	{
		Int32 iLines = _nLineHeight;
		Int32 iZoom = 1;
		while (_iSrcW * (iZoom + 1) <= _pGs->Width && _iSrcH * (iZoom + 1) <= _pGs->Height * iLines) iZoom++;
		// (without interlace each line of the picture needs a whole number of lines)
		iZoom -= iZoom % iLines;
		if (iZoom < iLines) iZoom = iLines;
		fW = (float)(_iSrcW * iZoom);
		fH = (float)((_iSrcH * iZoom) / iLines);
	} else
	if (eScale != PS2SCALE_FULL)
	{
		// the screen is 4:3 (or 16:9) whatever its number of pixels
		fW = (float)_pGs->Width * _iSrcW * 3 / (_iSrcH * 4);
		if (eScale == PS2SCALE_WIDE) fW = fW * 3 / 4;
		if (fW > (float)_pGs->Width)
		{
			fH = fH * (float)_pGs->Width / fW;
			fW = (float)_pGs->Width;
		}
	}
	float fX = (float)(Int32)((_pGs->Width - fW) / 2), fY = (float)(Int32)((_pGs->Height - fH) / 2);

	// smoothing must not reach the pixels around the picture
	_pGs->Clamp->WMS  = _pGs->Clamp->WMT = GS_CMODE_REGION_CLAMP;
	_pGs->Clamp->MINU = _iSrcX;
	_pGs->Clamp->MAXU = _iSrcX + _iSrcW - 1;
	_pGs->Clamp->MINV = _iSrcY;
	_pGs->Clamp->MAXV = _iSrcY + _iSrcH - 1;
	gsKit_set_clamp(_pGs, GS_CMODE_REGION_CLAMP);

	_Picture.Filter = bFilter ? GS_FILTER_LINEAR : GS_FILTER_NEAREST;
	gsKit_prim_sprite_texture(_pGs, &_Picture,
		fX, fY, (float)_iSrcX, (float)_iSrcY,
		fX + fW, fY + fH, (float)(_iSrcX + _iSrcW), (float)(_iSrcY + _iSrcH),
		0, _Color(bDim ? PS2RGB(0x28, 0x28, 0x28) : PS2RGB(0x80, 0x80, 0x80), 0x80));
	gsKit_set_clamp(_pGs, GS_CMODE_RESET);
}

void Ps2VideoFillRect(Int32 iX, Int32 iY, Int32 iW, Int32 iH, Uint32 uColor)
{
	float fX1 = _PixX(iX), fX2 = _PixX(iX + iW);
	float fY1 = _PixY(iY), fY2 = _PixY(iY + iH);
	if (fX2 < fX1 + 1.0f) fX2 = fX1 + 1.0f;
	if (fY2 < fY1 + 1.0f) fY2 = fY1 + 1.0f;
	gsKit_prim_sprite(_pGs, fX1, fY1, fX2, fY2, 0, _Color(uColor, 0x80));
}

void Ps2VideoFillRectAlpha(Int32 iX, Int32 iY, Int32 iW, Int32 iH, Uint32 uColor, Uint32 uAlpha)
{
	float fX1 = _PixX(iX), fX2 = _PixX(iX + iW);
	float fY1 = _PixY(iY), fY2 = _PixY(iY + iH);
	if (fX2 < fX1 + 1.0f) fX2 = fX1 + 1.0f;
	if (fY2 < fY1 + 1.0f) fY2 = fY1 + 1.0f;
	_pGs->PrimAlphaEnable = GS_SETTING_ON;
	gsKit_prim_sprite(_pGs, fX1, fY1, fX2, fY2, 0, _Color(uColor, uAlpha));
	_pGs->PrimAlphaEnable = GS_SETTING_OFF;
}

static void _DrawTextRun(Int32 iX, Int32 iY, Int32 iCharW, Int32 iCharH, u64 uGsColor, const char *pText)
{
	float fY1 = _PixY(iY), fY2 = _PixY(iY + iCharH);
	for (; *pText; pText++, iX += iCharW)
	{
		Uint8 uChar = (Uint8)*pText;
		if (uChar == ' ') continue;
		if (uChar < FONT_FIRST_CHAR || uChar > FONT_LAST_CHAR) uChar = '?';
		Int32 iIdx = uChar - FONT_FIRST_CHAR;
		float fU = (float)((iIdx % FONT_COLS) * FONT_CELL + FONT_PAD);
		float fV = (float)((iIdx / FONT_COLS) * FONT_CELL + FONT_PAD);
		gsKit_prim_sprite_texture(_pGs, &_Font,
			_PixX(iX), fY1, fU, fV,
			_PixX(iX + iCharW), fY2, fU + (float)FONT_GLYPH, fV + (float)FONT_GLYPH,
			0, uGsColor);
	}
}

void Ps2VideoTextEx(Int32 iX, Int32 iY, Int32 iCharW, Int32 iCharH, Uint32 uColor, const char *pText, Bool bShadow)
{
	_pGs->PrimAlphaEnable = GS_SETTING_ON;
	if (bShadow)
	{
		_DrawTextRun(iX + 1, iY + 1, iCharW, iCharH, GS_SETREG_RGBAQ(0, 0, 0, 0x54, 0), pText);
	}
	_DrawTextRun(iX, iY, iCharW, iCharH, _ModColor(uColor, 0x80), pText);
	_pGs->PrimAlphaEnable = GS_SETTING_OFF;
}

void Ps2VideoText(Int32 iX, Int32 iY, Uint32 uColor, const char *pText)
{
	Ps2VideoTextEx(iX, iY, PS2VIDEO_CHAR_W, PS2VIDEO_CHAR_H, uColor, pText, FALSE);
}

Int32 Ps2VideoTextWidthEx(const char *pText, Int32 iCharW)
{
	return (Int32)strlen(pText) * iCharW;
}

Int32 Ps2VideoTextWidth(const char *pText)
{
	return Ps2VideoTextWidthEx(pText, PS2VIDEO_CHAR_W);
}

void Ps2VideoFlip(Bool bWait)
{
	gsKit_queue_exec(_pGs);
	gsKit_finish();
	if (bWait) gsKit_vsync_wait();
	gsKit_display_buffer(_pGs);
	gsKit_switch_context(_pGs);
	_SetContext();
}
