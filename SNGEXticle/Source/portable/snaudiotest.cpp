#include <stdio.h>
#include <string.h>
#include "types.h"
#include "mixbuffer.h"
#include "snspcdsp.h"
#include "snspcmix.h"
#include "snspcdefs.h"

struct Capture : CMixBuffer
{
	Int16 samples[256];
	int count, request;
	Uint32 rate;
	Capture(Uint32 hz = 32000) : count(0), rate(hz) {}
	void GetFormat(Uint32 *hz, Uint32 *bits, Uint32 *channels)
	{
		*hz = rate;
		*bits = 16;
		*channels = 2;
	}
	Int32 GetOutputSamples() {return request;}
	void OutputSamplesStereo(Int16 *left, Int16 *right, Int32 n)
	{
		for (int i = 0; i < n; ++i)
			samples[count++] = left[i] == right[i] ? left[i] : 0;
	}
};

struct Voice
{
	Uint8 ram[65536];
	SNSpcDsp dsp;
	SNSpcDspMixFull mix;
	Voice(bool loop = true)
	{
		memset(ram, 0, sizeof(ram));
		// Sample at address zero, directory at 0x100. Distinct values reveal phase errors.
		ram[0] = loop ? 0xA3 : 0xA1;
		for (int i = 1; i <= 8; ++i) ram[i] = 0x11 + (i % 7) * 0x11;
		dsp.Reset();
		dsp.SetMem(ram);
		dsp.SetMixer(0, &mix);
		mix.SetDsp(&dsp);
		mix.Reset();
		dsp.Write8(SNSPCDSP_REG_DIR, 1);
		dsp.Write8(SNSPCDSP_REG_VOLL, 64);
		dsp.Write8(SNSPCDSP_REG_VOLR, 64);
		dsp.Write8(SNSPCDSP_REG_MVOLL, 64);
		dsp.Write8(SNSPCDSP_REG_MVOLR, 64);
		dsp.Write8(SNSPCDSP_REG_GAIN, 100);
		dsp.Write8(SNSPCDSP_REG_PITCHHI, 16);
		dsp.EnqueueWrite(0, SNSPCDSP_REG_FLG, 0x20);
		dsp.EnqueueWrite(0, SNSPCDSP_REG_KON, 1);
	}
	void render(Capture &out, int n)
	{
		out.request = n;
		mix.Mix(&out);
	}
};

#define CHECK(expr) do {if (!(expr)) {fprintf(stderr, "failed at line %d: %s\n", __LINE__, #expr); return 1;}} while (0)

int main()
{
	const Uint32 tick = 32 * SNSPC_CYCLE;
	static Voice reference, timed, single(false), split(false);
	Capture a, b, c, d;
	reference.render(a, 100);
	CHECK(a.count == 100 && a.samples[2] != 0 && a.samples[17] != 0);
	timed.dsp.EnqueueWrite(5 * tick, SNSPCDSP_REG_FLG, 0x60);
	timed.dsp.EnqueueWrite(12 * tick, SNSPCDSP_REG_FLG, 0x20);
	timed.dsp.EnqueueWrite(23 * tick, SNSPCDSP_REG_GAIN, 0);
	timed.dsp.EnqueueWrite(32 * tick, SNSPCDSP_REG_GAIN, 100);
	timed.dsp.EnqueueWrite(69 * tick, SNSPCDSP_REG_KON, 1);
	timed.render(b, 100);
	CHECK(b.count == 100);
	for (int i = 0; i < 100; ++i)
	{
		bool silent = (i >= 5 && i < 12) || (i >= 23 && i < 32);
		CHECK(b.samples[i] == (silent ? 0 : a.samples[i >= 69 ? i - 69 : i]));
	}
	single.render(c, 80);
	for (int i = 0; i < 80; ++i) split.render(d, 1);
	CHECK(c.count == 80 && d.count == 80 && c.samples[17] != 0);
	CHECK(!memcmp(c.samples, d.samples, 80 * sizeof(Int16)));
	for (int i = 18; i < 80; ++i) CHECK(c.samples[i] == 0);

	static Voice resampled;
	Capture e(48000);
	resampled.dsp.EnqueueWrite(10 * tick, SNSPCDSP_REG_FLG, 0x60);
	resampled.render(e, 40);
	CHECK(e.count == 40 && e.samples[14] != 0 && e.samples[15] == 0);
	static Voice echo;
	echo.dsp.EnqueueWrite(0, SNSPCDSP_REG_FLG, 0);
	echo.dsp.Write8(SNSPCDSP_REG_EDL, 1);
	echo.dsp.Write8(SNSPCDSP_REG_EON, 1);
	echo.dsp.Write8(SNSPCDSP_REG_EVOLL, 64);
	echo.dsp.Write8(SNSPCDSP_REG_EVOLR, 64);
	echo.dsp.Write8(SNSPCDSP_REG_ECHOFIR0, 127);
	echo.dsp.Write8(SNSPCDSP_REG_MVOLL, 0);
	echo.dsp.Write8(SNSPCDSP_REG_MVOLR, 0);
	Capture delay;
	for (int i = 0; i < 4; ++i)
	{
		delay.count = 0;
		echo.render(delay, 128);
		CHECK(delay.samples[4] == 0);
	}
	echo.dsp.Write8(SNSPCDSP_REG_FLG, 0x20);
	delay.count = 0;
	echo.render(delay, 16);
	CHECK(delay.samples[4] != 0);
	puts("DSP timing, mute, gain, retrigger, BRR tail, resampling and echo passed");
	return 0;
}
