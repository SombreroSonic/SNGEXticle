

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "types.h"
#include "console.h"
#include "snppu.h"
#include "snppurender.h"
#include "rendersurface.h"
#include "snmask.h"
#include "prof.h"



// width shift and height of the small and large sprites of each OBSEL size
struct SnesOBJSizeT
{
	Uint8	uShift;
	Uint8	uHeight;
};

static const SnesOBJSizeT _SnesPPU_OAMSize[8][2]=
{
	{{0,  8}, {1, 16}},	// 000  8x8   16x16
	{{0,  8}, {2, 32}},	// 001  8x8   32x32
	{{0,  8}, {3, 64}},	// 010  8x8   64x64
	{{1, 16}, {2, 32}},	// 011 16x16  32x32
	{{1, 16}, {3, 64}},	// 100 16x16  64x64
	{{2, 32}, {3, 64}},	// 101 32x32  64x64
	{{1, 32}, {2, 64}},	// 110 16x32  32x64
	{{1, 32}, {2, 32}},	// 111 16x32  32x32
};


static void _DecodeOBJEX(const Uint8 *pObjEx, SnesRenderObjT *pObjs, Int32 nObjs, const SnesOBJSizeT *pOAMSize)
{
	for (Int32 iObj = 0; iObj < nObjs; iObj++, pObjs++)
	{
		Uint32 uObjEx = pObjEx[iObj >> 2] >> ((iObj & 3) * 2);
		const SnesOBJSizeT *pSize = &pOAMSize[(uObjEx >> 1) & 1];

		pObjs->uPosX      = (uObjEx & 1) << 8;
		pObjs->uSizeShift = pSize->uShift;
		pObjs->uHeight    = pSize->uHeight;
	}
}


static void _DecodeOBJ(const SnesPPUOBJT *pPPUObj, SnesRenderObjT *pObjs, Int32 nObjs)
{
	// xxxxxxxx
	// yyyyyyyy
	// CCCCCCCC
	// vhppcccC
	while (nObjs > 0)
	{
		Uint8 uAttrib = pPPUObj->uAttrib;

		pObjs->uPosX |= pPPUObj->uX;
		pObjs->uPosY  = pPPUObj->uY + 1;
		pObjs->uPal   = (uAttrib >> 1) & 7;
		pObjs->uPri   = (uAttrib >> 4) & 3;
		pObjs->bHFlip = (uAttrib >> 6) & 1;
		pObjs->uSize  = 8 << pObjs->uSizeShift;
		// the rectangular sizes flip each square half in place, not the whole sprite
		pObjs->uVXOR  = (uAttrib & 0x80) ? pObjs->uSize - 1 : 0;
		pObjs->uTile  = pPPUObj->uTile | ((uAttrib & 1) << 8);

		// next obj
		pPPUObj++;
		pObjs++;
		nObjs--;
	}
}


// lists the (at most 32) sprites on every line, highest priority first
void SnesPPURender::UpdateOBJVisibility(Int32 iObj, Int32 nObjs, Bool bInterlace)
{
	memset(m_nObjLine, 0, sizeof(m_nObjLine));

	for (; nObjs > 0; iObj++, nObjs--)
	{
		iObj &= 0x7F;

		const SnesRenderObjT *pObj = &m_Objs[iObj];
		Int32 iPosX = (Int32)(pObj->uPosX & 0x1FF);
		if (iPosX >= 256) iPosX -= 512;

		// sprites entirely off the side of the screen do not count towards the limit of 32,
		// except at X = -256, which the hardware takes for on-screen
		if (iPosX <= -(Int32)pObj->uSize && iPosX != -256) continue;

		Uint32 uLine = pObj->uPosY;
		Uint32 nLines = bInterlace ? (pObj->uHeight >> 1) : pObj->uHeight;
		for (; nLines > 0; nLines--, uLine = (uLine + 1) & 0xFF)
		{
			if (uLine < SNPPU_MAXLINE && m_nObjLine[uLine] < SNPPU_MAXOBJ)
			{
				m_ObjLine[uLine][m_nObjLine[uLine]++] = (Uint8)iObj;
			}
		}
	}
}


void SnesPPURender::UpdateOBJ()
{
	SnesOAMT *pOAM = m_pPPU->GetOAM();
	const SnesPPURegsT *pRegs  = m_pPPU->GetRegs();

	// decode objs
	_DecodeOBJEX(pOAM->ObjEx, m_Objs, SNESPPU_OBJ_NUM, _SnesPPU_OAMSize[(pRegs->obsel >> 5) & 7]);
	_DecodeOBJ(pOAM->Objs, m_Objs, SNESPPU_OBJ_NUM);
	UpdateOBJVisibility(pRegs->oampri.w, SNESPPU_OBJ_NUM, (pRegs->setini & 2) ? TRUE : FALSE);
}
