/*
	ps2mem.h (PlayStation 2 / Emotion Engine memory layout helpers)

	Placeholder header matching the PS2MEM_* symbols referenced by the core
	under #if CODE_PLATFORM == CODE_PS2.
*/

#ifndef _PS2MEM_H
#define _PS2MEM_H

#include "types.h"

// Emotion Engine 16 KB scratchpad RAM (fast local SPR).
#define PS2MEM_SCRATCHPAD		((Uint8 *)0x70000000u)
#define PS2MEM_SCRATCHPAD_SIZE	(16u * 1024u)

// EE physical/virtual segment helpers (cached, uncached, uncached accelerated).
#define PS2MEM_KSEG0_MASK		0x1FFFFFFFu
#define PS2MEM_UNCACHED(addr)	((void *)(((uintptr_t)(addr) & PS2MEM_KSEG0_MASK) | 0x20000000u))
#define PS2MEM_UCAB(addr)		((void *)(((uintptr_t)(addr) & PS2MEM_KSEG0_MASK) | 0x30000000u))

#endif
