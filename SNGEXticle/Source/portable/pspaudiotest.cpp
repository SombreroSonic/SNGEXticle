#include <stdio.h>
#include "../psp/pspsoundqueue.h"

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "failed at line %d: %s\n", __LINE__, #expr); return 1; } } while (0)

int main()
{
	static PspSoundQueue q;
	static Int16 left[PspSoundQueue::Capacity], right[PspSoundQueue::Capacity];
	Uint32 out[PspSoundQueue::Chunk];
	for (int i = 0; i < PspSoundQueue::Capacity; ++i)
	{
		left[i] = (Int16)(1000 + i);
		right[i] = -left[i];
	}
	q.Reset();
	q.Push(left, right, 533);
	q.Render(out, true);
	CHECK(q.Queued() == 533);
	for (Uint32 v : out) CHECK(v == 0);
	q.Push(left + 533, right + 533, 533);
	for (int block = 0; block < 2; ++block)
	{
		q.Render(out, true);
		for (int i = 0; i < q.Chunk; ++i)
		{
			int n = block * q.Chunk + i;
			CHECK((Int16)out[i] == left[n] && (Int16)(out[i] >> 16) == right[n]);
		}
	}
	CHECK(q.Queued() == 42);
	q.Render(out, true);
	CHECK(q.Queued() == 0 && (Int16)out[41] == left[1065]);
	CHECK((Int16)out[42] > 0 && (Int16)out[42] < left[1065]);
	CHECK((Int16)(out[42] >> 16) == -(Int16)out[42]);
	for (int i = 73; i < q.Chunk; ++i) CHECK(out[i] == 0);
	q.Push(left, right, 600);
	q.Render(out, true);
	CHECK(q.Queued() == 600);
	for (Uint32 v : out) CHECK(v == 0);

	// Leave the counters unaligned and force multiple physical ring wraps.
	q.Flush();
	for (int pass = 0; pass < 4; ++pass)
	{
		q.Push(left, right, q.Capacity);
		q.Push(left, right, 300);
		CHECK(q.Queued() == q.Capacity);
		for (int base = 0; base < q.Capacity; base += q.Chunk)
		{
			q.Render(out, true);
			for (int i = 0; i < q.Chunk; ++i)
				CHECK((Int16)out[i] == left[base + i] && (Int16)(out[i] >> 16) == right[base + i]);
		}
		CHECK(q.Queued() == 0);
	}
	q.Push(left, right, q.Capacity);
	q.Flush();
	q.Render(out, false);
	CHECK(q.Queued() == 0);
	for (Uint32 v : out) CHECK(v == 0);
	q.Push(right, right, q.Prime);
	q.Render(out, true);
	CHECK((Int16)out[0] == right[0] && (Int16)(out[0] >> 16) == right[0]);
	puts("PSP prefill, stereo, starvation, re-prime, overflow, wrap and flush passed");
	return 0;
}
