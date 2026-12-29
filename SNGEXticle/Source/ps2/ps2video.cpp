//
// PS2 video: the emulator's picture as a texture of the GS, and text and boxes for the menus.
//

#include <string.h>
#include <kernel.h>
#include <gsKit.h>
#include <dmaKit.h>
#include "ps2video.h"

// ps2sdk's debug font: 256 characters of 8x8 pixels, a byte per row, the top bit on the left
extern "C" const Uint8 msx[];

#define FONT_W		128
#define FONT_H		128

#define QUEUE_BYTES	(256 * 1024)

static GSGLOBAL *_pGs;
static Ps2ModeE _eMode, _eDefaultMode;
static Uint32 _ALIGN(64) _Texture[PS2VIDEO_TEX_W * PS2VIDEO_TEX_H];
static Uint32 _ALIGN(64) _FontPixels[FONT_W * FONT_H];
static GSTEXTURE _Picture, _Font;
static Int32 _iSrcX, _iSrcY, _iSrcW = PS2VIDEO_TEX_W, _iSrcH = 224;
static Int32 _nLineHeight = 1;			// a line of the mode is this many pixels high
static float _fScaleY, _fOffsetY;		// menu coordinates to lines

static inline float _LineY(Int32 iY)
{
	return _fOffsetY + iY * _fScaleY;
}

static inline u64 _Color(Uint32 uColor, Uint32 uAlpha)
{
	return GS_SETREG_RGBAQ(uColor & 0xFF, (uColor >> 8) & 0xFF, (uColor >> 16) & 0xFF, uAlpha, 0);
}

static void _SetupTexture(GSTEXTURE *pTexture, Uint32 *pMem, Uint32 uW, Uint32 uH)
{
	memset(pTexture, 0, sizeof(*pTexture));
	pTexture->Width  = uW;
	pTexture->Height = uH;
	pTexture->PSM    = GS_PSM_CT32;
	pTexture->Mem    = (u32 *)pMem;
	pTexture->Filter = GS_FILTER_NEAREST;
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

	_nLineHeight = (eMode == PS2MODE_240P || eMode == PS2MODE_288P) ? 2 : 1;
	_fScaleY  = 1.0f / _nLineHeight;
	_fOffsetY = (_pGs->Height - PS2VIDEO_H * _fScaleY) / 2;

	// the buffers moved, and with them the textures
	_SetupTexture(&_Picture, _Texture, PS2VIDEO_TEX_W, PS2VIDEO_TEX_H);
	_SetupTexture(&_Font, _FontPixels, FONT_W, FONT_H);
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
	// white characters on nothing; the colour comes with the drawing
	for (int iChar = 0; iChar < 256; iChar++)
	{
		for (int iY = 0; iY < 8; iY++)
		{
			Uint32 *pLine = _FontPixels + ((iChar >> 4) * 8 + iY) * FONT_W + (iChar & 15) * 8;
			for (int iX = 0; iX < 8; iX++) pLine[iX] = (msx[iChar * 8 + iY] & (0x80 >> iX)) ? 0x80FFFFFF : 0;
		}
	}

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
	float fW = _pGs->Width, fH = _pGs->Height;

	if (eScale == PS2SCALE_SHARP)
	{
		Int32 iLines = _nLineHeight;
		Int32 iZoom = 1;
		while (_iSrcW * (iZoom + 1) <= PS2VIDEO_W && _iSrcH * (iZoom + 1) <= _pGs->Height * iLines) iZoom++;
		// (without interlace each line of the picture needs a whole number of lines)
		iZoom -= iZoom % iLines;
		if (iZoom < iLines) iZoom = iLines;
		fW = _iSrcW * iZoom;
		fH = (_iSrcH * iZoom) / iLines;
	} else
	if (eScale != PS2SCALE_FULL)
	{
		// the screen is 4:3 (or 16:9) whatever its number of pixels
		fW = (float)_pGs->Width * _iSrcW * 3 / (_iSrcH * 4);
		if (eScale == PS2SCALE_WIDE) fW = fW * 3 / 4;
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
	float fY1 = _LineY(iY), fY2 = _LineY(iY + iH);
	if (fY2 < fY1 + 1) fY2 = fY1 + 1;		// a thin line stays visible
	gsKit_prim_sprite(_pGs, iX, fY1, iX + iW, fY2, 0, _Color(uColor, 0x80));
}

void Ps2VideoText(Int32 iX, Int32 iY, Uint32 uColor, const char *pText)
{
	// the texture is multiplied by the colour, and 0x80 is 1
	Uint32 uHalf = (uColor >> 1) & 0x7F7F7F;
	u64 uGsColor = _Color(uHalf, 0x80);
	float fY1 = _LineY(iY), fY2 = _LineY(iY + PS2VIDEO_CHAR_H);

	_pGs->PrimAlphaEnable = GS_SETTING_ON;
	for (; *pText; pText++, iX += PS2VIDEO_CHAR_W)
	{
		Uint8 uChar = (Uint8)*pText;
		float fU = (float)((uChar & 15) * 8), fV = (float)((uChar >> 4) * 8);
		if (uChar == ' ') continue;
		gsKit_prim_sprite_texture(_pGs, &_Font, iX, fY1, fU, fV, iX + PS2VIDEO_CHAR_W, fY2, fU + 8, fV + 8, 0, uGsColor);
	}
	_pGs->PrimAlphaEnable = GS_SETTING_OFF;
}

Int32 Ps2VideoTextWidth(const char *pText)
{
	return (Int32)strlen(pText) * PS2VIDEO_CHAR_W;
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
