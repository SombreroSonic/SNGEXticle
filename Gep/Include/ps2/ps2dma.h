/*
	ps2dma.h (PlayStation 2 DMA stub interface)

	Placeholder header matching the DMA helpers referenced by the core under
	#if CODE_PLATFORM == CODE_PS2. Implement against ps2sdk (libdma / dmaKit)
	when bringing up the PS2 target.
*/

#ifndef _PS2DMA_H
#define _PS2DMA_H

void DmaSyncSprToRam(void);

#endif
