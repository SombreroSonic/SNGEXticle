//
// 32 kHz to 44.1 kHz, linear interpolation. The PSP's ordinary sound channels play at 44.1 kHz.
//

#ifndef PSPRESAMPLE_H
#define PSPRESAMPLE_H

#include "types.h"

// Source: void operator()(Uint32 *pBlock) fills a block of SOURCE packed stereo frames
template <Uint32 SOURCE>
class PspResampler
{
public:
	enum { InRate = 32000, OutRate = 44100 };

	void Reset()
	{
		pos = SOURCE;
		phase = 0;
		prev = next = 0;
	}

	template <class Source>
	void Render(Uint32 *pOut, Uint32 nFrames, Source &source)
	{
		for (Uint32 i = 0; i < nFrames; ++i)
		{
			Int32 frac = (Int32)((phase << 15) / OutRate);
			Int32 l0 = (Int16)prev, r0 = (Int16)(prev >> 16);
			Int32 l = l0 + ((((Int16)next - l0) * frac) >> 15);
			Int32 r = r0 + ((((Int16)(next >> 16) - r0) * frac) >> 15);
			pOut[i] = (Uint16)l | ((Uint32)(Uint16)r << 16);

			phase += InRate;
			if (phase >= OutRate)
			{
				phase -= OutRate;
				if (pos >= SOURCE)
				{
					source(block);
					pos = 0;
				}
				prev = next;
				next = block[pos++];
			}
		}
	}

private:
	Uint32 block[SOURCE];
	Uint32 pos, phase, prev, next;
};

#endif
