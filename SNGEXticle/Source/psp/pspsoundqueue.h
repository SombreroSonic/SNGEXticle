#ifndef PSPSOUNDQUEUE_H
#define PSPSOUNDQUEUE_H

#include <string.h>
#include <atomic>
#include "types.h"

// One producer and one higher-priority consumer on the PSP main CPU.
// The producer publishes complete blocks, the consumer alone advances read.
class PspSoundQueue
{
public:
	enum { Chunk = 512, Prime = 2 * Chunk, Capacity = 8192 };

	void Reset()
	{
		write = 0;
		read = 0;
		discardTo = 0;
		flushPending = false;
		priming = true;
		last = 0;
	}

	void Flush()
	{
		discardTo = write;
		Barrier();
		flushPending = true;
	}

	Uint32 Queued() const
	{
		return write - (flushPending ? discardTo : read);
	}

	void Push(const Int16 *left, const Int16 *right, Int32 count)
	{
		if (count <= 0) return;
		Uint32 pos = write;
		Uint32 space = Capacity - Queued();
		if ((Uint32)count > space) count = (Int32)space;
		for (Int32 i = 0; i < count; ++i)
			ring[(pos + i) & (Capacity - 1)] = (Uint16)left[i] | ((Uint32)(Uint16)right[i] << 16);
		Barrier();
		write = pos + count;
	}

	void Render(Uint32 *out, bool enabled)
	{
		if (flushPending)
		{
			read = discardTo;
			flushPending = false;
			priming = true;
			last = 0;
		}
		Uint32 pos = read;
		Uint32 available = write - pos;
		Barrier();
		if (!enabled || (priming && available < Prime))
		{
			memset(out, 0, Chunk * sizeof(*out));
			return;
		}

		Uint32 n = available < Chunk ? available : (Uint32)Chunk;
		Uint32 start = pos & (Capacity - 1);
		Uint32 first = n < Capacity - start ? n : Capacity - start;
		memcpy(out, ring + start, first * sizeof(*out));
		if (n > first) memcpy(out + first, ring, (n - first) * sizeof(*out));
		Barrier();
		read = pos + n;
		if (n) last = out[n - 1];
		priming = n < Chunk;
		if (!priming) return;

		// Fade each signed channel to zero instead of holding a DC offset.
		Uint32 fade = Chunk - n < 32 ? Chunk - n : 32;
		for (Uint32 i = 0; i < fade; ++i)
		{
			Int32 gain = (Int32)(fade - i - 1);
			Int16 l = (Int16)last * gain / (Int32)fade;
			Int16 r = (Int16)(last >> 16) * gain / (Int32)fade;
			out[n + i] = (Uint16)l | ((Uint32)(Uint16)r << 16);
		}
		memset(out + n + fade, 0, (Chunk - n - fade) * sizeof(*out));
		last = 0;
	}

private:
	static void Barrier() { std::atomic_signal_fence(std::memory_order_seq_cst); }
	Uint32 ring[Capacity];
	volatile Uint32 write, read, discardTo;
	volatile bool flushPending;
	bool priming;
	Uint32 last;
};

#endif
