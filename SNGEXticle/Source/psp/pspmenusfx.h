//
// The click of the PSP menus: two sine waves a fifth apart that die away within a few milliseconds.
// It is computed at the start; there is no recorded sound.
//

#ifndef _PSPMENUSFX_H
#define _PSPMENUSFX_H

#include <math.h>
#include "types.h"

#define PSP_MENUSFX_RATE	32000
#define PSP_MENUSFX_FRAMES	1280		// 40 ms

static inline void PspMenuSfxBuild(Int16 *pOut)
{
	const float fStep = 2.0f * 3.14159265f / PSP_MENUSFX_RATE;
	for (Int32 i = 0; i < PSP_MENUSFX_FRAMES; i++)
	{
		// starts within half a millisecond, loses a factor e in 5 ms, and ends at exactly 0
		float fAttack = (i < 16) ? i / 16.0f : 1.0f;
		float fLevel = fAttack * expf(-i / (0.005f * PSP_MENUSFX_RATE)) * (1.0f - (float)i / PSP_MENUSFX_FRAMES);
		float fWave = sinf(i * fStep * 1400.0f) + 0.5f * sinf(i * fStep * 2100.0f);
		pOut[i] = (Int16)(fLevel * fWave * 9000.0f);
	}
}

#endif
