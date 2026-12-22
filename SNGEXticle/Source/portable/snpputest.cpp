//
// PPU renderer test: draws random screens with the emulator's line renderer and with a reference
// that works out one pixel at a time, straight from the documented behavior of the hardware, and
// compares every pixel. The reference shares no code with the renderer and is far too slow to play
// with, but it is short enough to check by reading.
//
//   snpputest [screens] [seed]
//
// Registers, VRAM, the palette and sprites are written through SnesPPU::Write8, as games do, and
// some of them also change between lines.
//

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "types.h"
#include "snppu.h"
#include "snppurender.h"
#include "snppucolor.h"
#include "rendersurface.h"

static SnesPPU			_PPU;
static SnesPPURender	_Render;

//
// random numbers (xorshift)
//

static Uint32 _uRandom = 1;

static Uint32 _Random()
{
	_uRandom ^= _uRandom << 13;
	_uRandom ^= _uRandom >> 17;
	_uRandom ^= _uRandom << 5;
	return _uRandom;
}

static Uint32 _Random(Uint32 n) {return (_Random() >> 8) % n;}
static Bool _Chance(Uint32 nOneIn) {return _Random(nOneIn) == 0;}

//
// the reference
//

struct RefT
{
	Uint8	r[0x40];		// last value written to $2100-$213F
	int		hofs[4], vofs[4], m7hofs, m7vofs, m7[6];
	int		uOfs1, uOfs2, uM7Latch;
	int		fixed[3];
	Uint16	vram[0x8000];
	Uint16	cg[256];
	Uint8	oam[544];
	int		field;
};

static RefT R;

struct PixelT
{
	Bool	bSet;
	int		iLayer;			// 0-3 BG, 4 OBJ, 5 backdrop
	int		iPal;			// sprite palette
	int		c[3];
};

static void _Color(int c15, int *c) {c[0] = c15 & 31; c[1] = (c15 >> 5) & 31; c[2] = (c15 >> 10) & 31;}

// value of a pixel of a tile (plane pairs of 8 words)
static int _TilePixel(int iWordAddr, int nBits, int x, int y)
{
	int v = 0;
	for (int p = 0; p < nBits; p += 2)
	{
		int w = R.vram[(iWordAddr + (p / 2) * 8 + y) & 0x7FFF];
		v |= ((w >> (7 - x)) & 1) << p;
		v |= ((w >> (15 - x)) & 1) << (p + 1);
	}
	return v;
}

static int _MapEntry(int iBG, int px, int py, int iTileW, int iTileH)
{
	int sc = R.r[0x07 + iBG];
	int tx = (px / iTileW) & 63, ty = (py / iTileH) & 63;
	int a = (sc & 0x7C) << 8;
	if ((sc & 1) && tx >= 32) a += 0x400;
	if ((sc & 2) && ty >= 32) a += (sc & 1) ? 0x800 : 0x400;
	return R.vram[(a + (ty & 31) * 32 + (tx & 31)) & 0x7FFF];
}

static int _Clip13(int v) {v &= 0x1FFF; return v >= 0x1000 ? v - 0x2000 : v;}
static int _Clip10(int v) {return (v & 0x2000) ? (v | ~1023) : (v & 1023);}

static int _Mode7Pixel(int x, int y)
{
	int a = R.m7[0], b = R.m7[1], c = R.m7[2], d = R.m7[3];
	int cx = _Clip13(R.m7[4]), cy = _Clip13(R.m7[5]);
	int sel = R.r[0x1A];
	if (sel & 1) x = 255 - x;
	if (sel & 2) y = 255 - y;
	int h = _Clip10(_Clip13(R.m7hofs) - cx), v = _Clip10(_Clip13(R.m7vofs) - cy);
	int px = ((a * h) & ~63) + ((b * v) & ~63) + ((b * y) & ~63) + a * x + cx * 256;
	int py = ((c * h) & ~63) + ((d * v) & ~63) + ((d * y) & ~63) + c * x + cy * 256;
	px >>= 8; py >>= 8;
	Bool bOut = px < 0 || px > 1023 || py < 0 || py > 1023;
	if (bOut && (sel >> 6) == 2) return 0;
	px &= 1023; py &= 1023;
	int tile = (bOut && (sel >> 6) == 3) ? 0 : (R.vram[(py / 8) * 128 + px / 8] & 0xFF);
	return R.vram[tile * 64 + (py & 7) * 8 + (px & 7)] >> 8;
}

// a background's pixel; iHalf is the half pixel in modes 5 and 6. Returns the priority, or -1 if transparent
static int _BGPixel(int iBG, int x, int iLine, int iHalf, int *c)
{
	static const int _Bits[8][4] = {{2,2,2,2},{4,4,2,0},{4,4,0,0},{8,4,0,0},{8,2,0,0},{4,2,0,0},{4,0,0,0},{8,7,0,0}};
	int mode = R.r[5] & 7;
	int bits = _Bits[mode][iBG];
	int size = (R.r[6] >> 4) + 1;
	Bool bDirect = (R.r[0x30] & 1) && iBG == 0;
	Bool bMosaic = (R.r[6] >> iBG) & 1;
	int pal, v, y = iLine;

	if (!bits) return -1;
	if (mode == 7)
	{
		if (iBG == 1 && !(R.r[0x33] & 0x40)) return -1;
		if (bMosaic) x -= x % size;
		if (R.r[6] & 1) y -= (y - 1) % size;
		v = _Mode7Pixel(x, y);
		int pri = 0;
		if (iBG == 1) {pri = v >> 7; v &= 127;}
		if (!v) return -1;
		if (bDirect) {c[0] = (v & 7) * 4; c[1] = ((v >> 3) & 7) * 4; c[2] = (v >> 6) * 8;}
		else _Color(R.cg[v], c);
		return pri;
	}

	Bool bHires = mode == 5 || mode == 6;
	if (bMosaic) {x -= x % size; y -= (y - 1) % size;}
	if (bHires && (R.r[0x33] & 1)) y = y * 2 + R.field;

	int hofs = R.hofs[iBG], vofs = R.vofs[iBG];
	int column = (x + (hofs & 7)) / 8;		// tile column on the screen
	if ((mode == 2 || mode == 4 || mode == 6) && column > 0)
	{
		int s3 = (R.r[5] & 0x40) ? 16 : 8;
		int ex = (R.hofs[2] & ~7) + (column - 1) * 8;
		int eh = _MapEntry(2, ex, R.vofs[2], s3, s3);
		int ev = _MapEntry(2, ex, R.vofs[2] + 8, s3, s3);
		int bit = 0x2000 << iBG;
		if (mode == 4)
		{
			if (eh & bit) {if (eh & 0x8000) vofs = eh & 1023; else hofs = (eh & 1016) | (hofs & 7);}
		} else
		{
			if (eh & bit) hofs = (eh & 1016) | (hofs & 7);
			if (ev & bit) vofs = ev & 1023;
		}
	}

	Bool bBig = (R.r[5] >> (4 + iBG)) & 1;
	int px = x + hofs, py = y + vofs;
	int e, tx, ty = py & 7, tile;
	if (bHires)
	{
		int hx = px * 2 + iHalf;
		e = _MapEntry(iBG, hx, py, 16, bBig ? 16 : 8);
		hx &= 15;
		if (e & 0x4000) hx = 15 - hx;
		tile = (e & 1023) + (hx >> 3);
		tx = hx & 7;
	} else
	{
		int s = bBig ? 16 : 8;
		e = _MapEntry(iBG, px, py, s, s);
		int hx = px & (s - 1);
		if (e & 0x4000) hx = s - 1 - hx;
		tile = (e & 1023) + (hx >> 3);
		tx = hx & 7;
	}
	int hy = py & (bBig ? 15 : 7);
	if (e & 0x8000) hy = (bBig ? 15 : 7) - hy;
	tile += (hy >> 3) * 16;
	ty = hy & 7;

	int base = ((R.r[iBG < 2 ? 0x0B : 0x0C] >> ((iBG & 1) * 4)) & 15) << 12;
	v = _TilePixel(base + tile * bits * 4, bits, tx, ty);
	if (!v) return -1;
	pal = (e >> 10) & 7;
	if (bits == 8)
	{
		if (bDirect)
		{
			c[0] = (v & 7) * 4 + (pal & 1) * 2;
			c[1] = ((v >> 3) & 7) * 4 + ((pal >> 1) & 1) * 2;
			c[2] = (v >> 6) * 8 + (pal >> 2) * 4;
		} else _Color(R.cg[v], c);
	} else
	{
		int i = (pal << bits) + v;
		if (mode == 0) i += iBG * 32;
		_Color(R.cg[i & 255], c);
	}
	return (e >> 13) & 1;
}

// the sprite pixels of a line: value (0 = none), palette and priority
static int _ObjV[256], _ObjPal[256], _ObjPri[256];

static void _ObjLine(int iLine, int iFirst)
{
	static const int _W[8][2] = {{8,16},{8,32},{8,64},{16,32},{16,64},{32,64},{16,32},{16,32}};
	static const int _H[8][2] = {{8,16},{8,32},{8,64},{16,32},{16,64},{32,64},{32,64},{32,32}};
	int List[32], n = 0, nTiles = 0;
	int obsel = R.r[1];
	int inter = (R.r[0x33] >> 1) & 1;

	memset(_ObjV, 0, sizeof(_ObjV));
	for (int k = 0; k < 128 && n < 32; k++)
	{
		int i = (iFirst + k) & 127;
		int ex = R.oam[512 + i / 4] >> ((i & 3) * 2);
		int w = _W[obsel >> 5][(ex >> 1) & 1], h = _H[obsel >> 5][(ex >> 1) & 1];
		int x = R.oam[i * 4] + (ex & 1) * 256;
		int dy = (iLine - 1 - R.oam[i * 4 + 1]) & 255;
		if (x > 256 && x + w <= 512) continue;
		if (dy < (h >> inter)) List[n++] = i;
	}
	for (int k = n - 1; k >= 0; k--)
	{
		int i = List[k];
		int ex = R.oam[512 + i / 4] >> ((i & 3) * 2);
		int w = _W[obsel >> 5][(ex >> 1) & 1], h = _H[obsel >> 5][(ex >> 1) & 1];
		int x = R.oam[i * 4] + (ex & 1) * 256;
		int attr = R.oam[i * 4 + 3], name = R.oam[i * 4 + 2];
		int dy = (iLine - 1 - R.oam[i * 4 + 1]) & 255;
		if (inter) dy = dy * 2 + R.field;
		if (attr & 0x80) dy = (dy < w) ? (w - 1 - dy) : (w + (w - 1) - (dy - w));
		(void)h;
		for (int t = 0; t < w / 8; t++)
		{
			int sx = (x + t * 8) & 511;
			// tiles off the screen do not count, except those of a sprite at X = -256
			if (x != 256 && sx >= 256 && sx + 7 < 512) continue;
			if (nTiles >= 34) return;
			nTiles++;
			int col = (attr & 0x40) ? (w / 8 - 1 - t) : t;
			int tile = (((name >> 4) + dy / 8) & 15) * 16 + ((name + col) & 15);
			int addr = ((obsel & 7) << 13) + tile * 16;
			if (attr & 1) addr += 0x1000 + (((obsel >> 3) & 3) << 12);
			for (int p = 0; p < 8; p++)
			{
				int dx = (sx + p) & 511;
				int v = _TilePixel(addr, 4, (attr & 0x40) ? 7 - p : p, dy & 7);
				if (dx < 256 && v)
				{
					// the list runs from low to high priority
					_ObjV[dx] = v;
					_ObjPal[dx] = (attr >> 1) & 7;
					_ObjPri[dx] = (attr >> 4) & 3;
				}
			}
		}
	}
}

static Bool _Window(int iLayer, int x)		// iLayer 5 = color window
{
	int sel = (R.r[0x23 + iLayer / 2] >> ((iLayer & 1) * 4)) & 15;
	int log = (iLayer < 4) ? (R.r[0x2A] >> (iLayer * 2)) & 3 : (R.r[0x2B] >> ((iLayer - 4) * 2)) & 3;
	Bool w1 = x >= R.r[0x26] && x <= R.r[0x27], w2 = x >= R.r[0x28] && x <= R.r[0x29];
	if (sel & 1) w1 = !w1;
	if (sel & 4) w2 = !w2;
	if (!(sel & 2)) return (sel & 8) ? w2 : FALSE;
	if (!(sel & 8)) return w1;
	switch (log) {case 0: return w1 || w2; case 1: return w1 && w2; case 2: return w1 != w2; default: return w1 == w2;}
}

// the frontmost pixel of the main or sub screen
static PixelT _Screen(int x, int iLine, Bool bSub)
{
	// layers from front to back: "Op" sprites of priority p, "bp" background b, priority p
	static const char *_Order[] = {"O31121O21020O13141O03040", "O31121O21020O131O030", "O311O221O110O020", "O3O2O110O0", "O3O221O110O020", "31O31121O21020O1O030"};
	int mode = R.r[5] & 7;
	int en = R.r[bSub ? 0x2D : 0x2C], win = R.r[bSub ? 0x2F : 0x2E];
	const char *p = _Order[mode < 2 ? mode : mode < 7 ? 2 : (R.r[0x33] & 0x40) ? 4 : 3];
	if ((R.r[5] & 15) == 9) p = _Order[5];
	PixelT P;
	int pri[4], c[4][3];

	memset(&P, 0, sizeof(P));
	for (int b = 0; b < 4; b++)
	{
		pri[b] = -1;
		if (((en >> b) & 1) && !(((win >> b) & 1) && _Window(b, x))) pri[b] = _BGPixel(b, x, iLine, bSub ? 0 : 1, c[b]);
	}
	Bool bObj = (en & 16) && _ObjV[x] && !((win & 16) && _Window(4, x));
	for (; *p; p += 2)
	{
		if (p[0] == 'O')
		{
			if (bObj && _ObjPri[x] == p[1] - '0')
			{
				P.bSet = TRUE; P.iLayer = 4; P.iPal = _ObjPal[x];
				_Color(R.cg[128 + _ObjPal[x] * 16 + _ObjV[x]], P.c);
				return P;
			}
		} else
		{
			int b = p[0] - '1';
			if (pri[b] == p[1] - '0')
			{
				P.bSet = TRUE; P.iLayer = b;
				memcpy(P.c, c[b], sizeof(P.c));
				return P;
			}
		}
	}
	P.iLayer = 5;
	_Color(R.cg[0], P.c);
	return P;
}

static void _Math(const int *a, const int *b, Bool bHalf, int *o)
{
	for (int i = 0; i < 3; i++)
	{
		int v = (R.r[0x31] & 0x80) ? a[i] - b[i] : a[i] + b[i];
		if (v < 0) v = 0;
		if (bHalf) v >>= 1;
		if (v > 31) v = 31;
		o[i] = v;
	}
}

static Uint32 _Output(int x, int iLine)
{
	int bright = R.r[0] & 15;
	if ((R.r[0] & 0x80) || !bright) return 0;

	int mode = R.r[5] & 7;
	Bool bHires = mode == 5 || mode == 6 || (R.r[0x33] & 8);
	PixelT M = _Screen(x, iLine, FALSE), S = _Screen(x, iLine, TRUE);
	int ws = R.r[0x30], w = _Window(5, x);
	static const int _When[4][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};		// {outside, inside}
	Bool bBlack = _When[ws >> 6][w], bNoMath = _When[(ws >> 4) & 3][w];
	Bool bMath = !bNoMath && ((R.r[0x31] >> M.iLayer) & 1) && !(M.iLayer == 4 && M.iPal < 4);
	Bool bSubMode = (ws >> 1) & 1;
	Bool bHalf = (R.r[0x31] & 0x40) && !bBlack && !(bSubMode && !S.bSet);
	int m[3], o[3], e[3];

	for (int i = 0; i < 3; i++) o[i] = m[i] = bBlack ? 0 : M.c[i];
	if (bMath) _Math(m, (bSubMode && S.bSet) ? S.c : R.fixed, bHalf, o);
	if (bHires)
	{
		for (int i = 0; i < 3; i++) e[i] = bBlack ? 0 : S.c[i];
		if (bMath) _Math(e, bSubMode ? m : R.fixed, bHalf, e);
	}
	Uint32 u = 0;
	for (int i = 0; i < 3; i++)
	{
		int v = o[i] * 8 + o[i] / 4;
		if (bHires) v = (v + e[i] * 8 + e[i] / 4) / 2;
		v = v * (bright < 15 ? bright + 1 : 16) / 16;
		u |= v << (16 - i * 8);
	}
	return u;
}

//
// writes, to both
//

static void _Write(int a, int v)
{
	v &= 255;
	_PPU.Write8(0x2100 + a, (Uint8)v);
	R.r[a] = (Uint8)v;
	if (a >= 0x0D && a <= 0x14)
	{
		int i = (a - 0x0D) >> 1;
		if (a == 0x0D) {R.m7hofs = v << 8 | R.uM7Latch; R.uM7Latch = v;}
		if (a == 0x0E) {R.m7vofs = v << 8 | R.uM7Latch; R.uM7Latch = v;}
		if (a & 1) {R.hofs[i] = (v << 8 | (R.uOfs1 & ~7) | (R.uOfs2 & 7)) & 1023; R.uOfs2 = v;}
		else        R.vofs[i] = (v << 8 | R.uOfs1) & 1023;
		R.uOfs1 = v;
	}
	if (a >= 0x1B && a <= 0x20) {R.m7[a - 0x1B] = (Int16)(v << 8 | R.uM7Latch); R.uM7Latch = v;}
	if (a == 0x32) for (int i = 0; i < 3; i++) if (v & (0x20 << i)) R.fixed[i] = v & 31;
}

static void _WriteVram(int iAddr, Uint16 w)
{
	_Write(0x15, 0x80); _Write(0x16, iAddr); _Write(0x17, iAddr >> 8);
	_Write(0x18, w); _Write(0x19, w >> 8);
	R.vram[iAddr & 0x7FFF] = w;
}

static void _WriteColor(int i, Uint16 c)
{
	_Write(0x21, i); _Write(0x22, c); _Write(0x22, c >> 8);
	R.cg[i] = c & 0x7FFF;
}

static int _RandomByte(int a)
{
	switch (a)
	{
	case 0x00: return _Chance(12) ? _Random(256) : _Chance(3) ? _Random(16) : 15;
	case 0x06: return _Chance(3) ? _Random(256) : 0;
	case 0x23: case 0x24: case 0x25: return _Chance(2) ? _Random(256) : 0;
	case 0x2C: case 0x2D: return _Random(32) | (_Chance(2) ? 16 : 0);
	case 0x2E: case 0x2F: return _Chance(2) ? _Random(32) : 0;
	case 0x30: return _Random(256) & (_Chance(2) ? 0x03 : 0xFF);
	case 0x33: return _Chance(2) ? _Random(256) & 0x4B : 0;		// no overscan
	default: return _Random(256);
	}
}

static void _RandomScroll(int a) {_Write(a, _Random(256)); _Write(a, _Random(256));}

static const char *_Describe()
{
	static char Text[256];
	int n = 0;
	for (int i = 0; i < 0x34 && n < 240; i++) if (i <= 0x0C || i == 0x1A || i >= 0x23) n += sprintf(Text + n, "%02X:%02X ", i, R.r[i]);
	return Text;
}

int main(int argc, char **argv)
{
	int nScreens = argc > 1 ? atoi(argv[1]) : 400;
	int nBad = 0, nBadScreens = 0;
	int nMode[8] = {0}, nModeBad[8] = {0};
	CRenderSurface Surface;
	static Uint32 Colors[SNPPUCOLOR_NUM];

	_uRandom = (argc > 2 ? atoi(argv[2]) : 1) * 2654435761u | 1;
	for (int i = 0; i < SNPPUCOLOR_NUM; i++)
	{
		int c[3];
		_Color(i, c);
		for (int k = 0; k < 3; k++) Colors[i] |= (Uint32)(c[k] * 8 + c[k] / 4) << (k * 8);
	}
	SNPPUColorSetColors(Colors, SNPPUCOLOR_NUM);
	Surface.Alloc(256, 240, PixelFormatGetByEnum(PIXELFORMAT_BGRA8));
	_Render.SetPPU(&_PPU);
	_PPU.SetPPURender(&_Render);
	_PPU.Reset();

	for (int iScreen = 0; iScreen < nScreens; iScreen++)
	{
		int iMode = iScreen & 7;
		int iBad = 0;

		// Fill part of VRAM with noise of varying density, the rest with zeros. Sparse tiles leave
		// transparent pixels, so that all the layers can be seen.
		Uint32 uDensity = _Random(4);
		for (int i = 0; i < 0x8000; i++)
		{
			Uint16 w = (Uint16)_Random();
			for (Uint32 k = 0; k < uDensity; k++) w &= _Random();
			if (((i >> 4) * 2654435761u >> 29) < uDensity) w = 0;
			_WriteVram(i, w);
		}
		for (int i = 0; i < 256; i++) _WriteColor(i, (Uint16)_Random());

		int iFirstAddr = _Random(256);
		Bool bRotate = _Chance(2);
		_Write(0x02, 0); _Write(0x03, 0);
		int iSpread = _Chance(3) ? 40 : 224;		// crowded lines test the limits
		for (int i = 0; i < 544; i++)
		{
			Uint8 v = (Uint8)_Random();
			if (i < 512 && (i & 3) == 1) v = (Uint8)_Random(iSpread) - 8;
			R.oam[i] = v;
			_Write(0x04, v);
		}
		_Write(0x02, iFirstAddr); _Write(0x03, bRotate ? 0x80 : 0);

		for (int a = 0; a < 0x34; a++)
		{
			if ((a >= 0x02 && a <= 0x04) || (a >= 0x15 && a <= 0x19) || a == 0x21 || a == 0x22) continue;
			if (a == 0x05) _Write(a, (_Random(256) & 0xF8) | iMode);
			else if (a >= 0x0D && a <= 0x14) _RandomScroll(a);
			else if (a >= 0x1B && a <= 0x20) _RandomScroll(a);
			else _Write(a, _RandomByte(a));
		}
		if (_Chance(2))
		{
			// matrices near the usual ones, so that the map is on the screen
			for (int i = 0; i < 4; i++) {int v = (i == 0 || i == 3) ? 128 + _Random(256) : _Random(128) - 64; _Write(0x1B + i, v); _Write(0x1B + i, v >> 8);}
			for (int i = 0; i < 2; i++) {_Write(0x1F + i, _Random(256)); _Write(0x1F + i, _Random(4));}
			for (int i = 0; i < 2; i++) {_Write(0x0D + i, _Random(256)); _Write(0x0D + i, _Random(4));}
		}

		R.field = _PPU.GetRegs()->stat78 >> 7;
		_Render.BeginRender(&Surface);
		_PPU.BeginFrame();
		Bool bChanges = _Chance(2);
		for (int iLine = 1; iLine <= 224; iLine++)
		{
			if (bChanges && _Chance(4))
			{
				// changes between lines, as HDMA makes them
				switch (_Random(6))
				{
				case 0: _RandomScroll(0x0D + _Random(8)); break;
				case 1: _WriteVram(_Random(0x8000), (Uint16)_Random()); break;
				case 2: _WriteColor(_Random(256), (Uint16)_Random()); break;
				case 3: _Write(0x0D + _Random(8), _Random(256)); break;		// half of a write pair
				case 4: _Write(0x05, (_Random(256) & 0xF8) | (_Chance(4) ? _Random(8) : iMode)); break;
				default:
					{
						static const Uint8 _Regs[] = {0x00,0x01,0x06,0x07,0x08,0x09,0x0A,0x0B,0x0C,0x1A,0x1B,0x1C,0x1D,0x1E,0x1F,0x20,0x23,0x24,0x25,0x26,0x27,0x28,0x29,0x2A,0x2B,0x2C,0x2D,0x2E,0x2F,0x30,0x31,0x32,0x33};
						int a = _Regs[_Random(sizeof(_Regs))];
						_Write(a, _RandomByte(a));
					}
				}
			}

			_Render.RenderLine(iLine);
			_ObjLine(iLine, bRotate ? iFirstAddr / 2 : 0);
			const Uint32 *pLine = (const Uint32 *)Surface.GetLinePtr(iLine - 1);
			for (int x = 0; x < 256; x++)
			{
				Uint32 uRef = _Output(x, iLine), uGot = pLine[x] & 0xFFFFFF;
				if (uRef != uGot)
				{
					if (iBad++ == 0 && nBadScreens < 12) printf("screen %d (mode %d), x %d line %d: %06X, expected %06X  %s\n", iScreen, R.r[5] & 7, x, iLine, uGot, uRef, _Describe());
				}
			}
		}
		_PPU.EndFrame();
		_Render.EndRender();
		nMode[iMode]++;
		if (iBad) {nBad += iBad; nBadScreens++; nModeBad[iMode]++;}
	}

	for (int i = 0; i < 8; i++) printf("mode %d: %d of %d screens differ\n", i, nModeBad[i], nMode[i]);
	printf("%d of %d screens differ (%d pixels)\n", nBadScreens, nScreens, nBad);
	return nBad ? 1 : 0;
}
