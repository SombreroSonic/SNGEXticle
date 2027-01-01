//
// PSP Media Engine audio (see pspme.h).
//
// The Media Engine is started with libmecore by mcidclan
// (https://github.com/mcidclan/psp-media-engine-custom-core, MIT licence): its kernel helper
// module and its reset handler, which loads our code onto the Media Engine. Sony's Media Engine
// firmware is not used, so none of libmecore's firmware function tables are needed.
//
// Cache rules: the Media Engine's data cache is not coherent with the main CPU's.
//  - Data only the main CPU writes (the job, the write logs, the SPC RAM copy) is written back by
//    the main CPU before a job is handed over; the Media Engine invalidates its cache when it
//    starts a job.
//  - Data only the Media Engine writes (its DSP and mixer, the result) sits in whole cache lines of
//    its own; the Media Engine writes it back when it finishes a job, and the main CPU invalidates
//    the result before reading it.
//  - The handshake words are uncached.
//

#include <string.h>
#include <stdlib.h>
#include <malloc.h>
#include <new>
#include <pspkernel.h>
#include "types.h"
#include "mixbuffer.h"
#include "snes.h"
#include "snstate.h"
#include "snppublend_c.h"
#include "snppucolor.h"
#include "rendersurface.h"
#include "pspme.h"

#if PSP_HAVE_MECORE
#include <me-core-mapper/me-core.h>
#endif

#define ME_ALIGN			__attribute__((aligned(64)))
#define ME_MAXWRITES		8192		// DSP writes in one frame (the SPC can't make more than ~3000)
#define ME_MAXSAMPLES		1024		// samples in one frame (32000/50 plus the frontend's nudging)
#define ME_ALIVE			0x4D454F4B
#define ME_TIMEOUT_US		200000
#define ME_RESET_BITS		0x14		// the Media Engine's bits in HW_SYS_RESET_ENABLE (libmecore's SC_HW_RESET)
#define ME_MAXBLEND			256			// color math lines handed over and not yet done (a power of 2)
#define ME_MAXBLENDPAL		32			// palettes the color math lines of one frame use
#define ME_PPURING			0x40000		// bytes of PPU commands not yet done (a power of 2, and more than two of the largest)

enum
{
	MECMD_RESET   = 1,		// reset the DSP and mixer first
	MECMD_RESTORE = 2,		// then load the DSP registers and voices from the job's state
	MECMD_SAVE    = 4,		// afterwards, copy the voices into the result's state
	MECMD_REGS    = 8,		// load DSP registers only (keep mixer voices on write-log overflow)
	MECMD_FLUSH   = 16,		// writeback/invalidate _Me before halting the Media Engine
};

// written by the main CPU, read by whoever runs the job
struct MeJobT
{
	Uint32					uCmd;
	Int32					nSamples;
	Int32					nWrites;
	const SNQueueElementT	*pWrites;
	Uint32					uDirtyMask[8];	// 1 bit per 256-byte _Aram page updated this frame
	SNStateSPCDSPT			State;
} ME_ALIGN;

// written by whoever runs the job
struct MeResultT
{
	Int32					nSamples;
	Int16					Left[ME_MAXSAMPLES];
	Int16					Right[ME_MAXSAMPLES];
	SNStateSPCDSPT			State;
} ME_ALIGN;

static MeJobT		_Job;
static MeResultT	_Result;
static SNQueueElementT	_Log[2][ME_MAXWRITES] ME_ALIGN;
static Uint8		_Aram[SNSPC_MEM_SIZE] ME_ALIGN;		// the mixer's copy of SPC RAM

// receives the mixer's output
class CMeOut : public CMixBuffer
{
public:
	Int32	m_nSamples;

	virtual void GetFormat(Uint32 *puSampleRate, Uint32 *pnSampleBits, Uint32 *pnChannels)
	{
		*puSampleRate = 32000;
		*pnSampleBits = 16;
		*pnChannels   = 2;
	}
	virtual Int32 GetOutputSamples() {return m_nSamples;}
	virtual void OutputSamplesMono(Int16 *pSamples, Int32 nSamples)
	{
		OutputSamplesStereo(pSamples, pSamples, nSamples);
	}
	virtual void OutputSamplesStereo(Int16 *pLeft, Int16 *pRight, Int32 nSamples)
	{
		if (nSamples <= 0) return;
		if (_Result.nSamples + nSamples > ME_MAXSAMPLES) nSamples = ME_MAXSAMPLES - _Result.nSamples;
		if (nSamples <= 0) return;
		memcpy(&_Result.Left[_Result.nSamples], pLeft, nSamples * sizeof(Int16));
		memcpy(&_Result.Right[_Result.nSamples], pRight, nSamples * sizeof(Int16));
		_Result.nSamples += nSamples;
	}
	virtual void Flush() {}
};

// the mixer's own DSP: it replays the main DSP's writes
struct MeMixerT
{
	SNSpcDsp		Dsp;
	SNSpcDspMixFull	Mixer;
	CMeOut			Out;
} ME_ALIGN;

static MeMixerT		_Me;

// a color math line (written by the main CPU)
struct MeBlendJobT
{
	Uint8			Main8[256];
	Uint8			Sub8[256];
	SNMaskT			Mask[3];
	Uint32			*pOut;
	Uint32			uFixed;
	const Uint32	*pColors;			// output pixel of each color
	Uint32			bNewColors;			// the first line that uses pColors
	Uint32			bSub;				// FALSE: the sub screen is empty
	Uint32			bAddSub;
	Uint32			uIntensity;
	Int32			iPalette;
	Uint32			bNewPalette;		// the first line of the frame with this palette
} ME_ALIGN;

// a palette as output pixels and as SNPPUBlendSpread (written by the main CPU)
struct MeBlendPaletteT
{
	Uint32			Full[256];
	Uint32			Spread[256];
} ME_ALIGN;

static MeBlendJobT		_BlendJobs[ME_MAXBLEND];
static MeBlendPaletteT	_BlendPalettes[ME_MAXBLENDPAL];
static Int32			_nBlendPalettes;		// palettes copied this frame
static Uint32			_uBlendSerial;			// the palette serial of the last copy
static Bool				_bBlendEnabled = TRUE;

//
// the PPU on the Media Engine
//

enum
{
	MEPPU_BEGIN,			// start of a frame
	MEPPU_LINE,				// render a line
	MEPPU_END,				// end of the frame: everything to memory
	MEPPU_SKIP,				// the rest of the ring is unused
};

// A command in the ring (written by the main CPU). After it, for MEPPU_LINE: the OAM if bOAM (in
// whole cache lines), nColors words (color << 16 | address), and nTiles 16-byte pieces of VRAM:
// first their numbers (16 bits each, padded to whole words), then the data.
struct MePpuCmdT
{
	Uint32			nBytes;				// with what follows, a multiple of 64
	Uint32			uCmd;
	Int32			iLine;
	Uint32			uUpdateFlags;		// for the renderer
	Uint32			bOAM;
	Uint32			nColors;
	Uint32			nTiles;
	SnesPPURegsT	Regs;
} ME_ALIGN;

#define MEPPU_OAMBYTES	((sizeof(SnesOAMT) + 63) & ~63)
#define MEPPU_TILES		(SNESPPU_VRAM_NUMWORDS / 8)

// the Media Engine's own PPU, surface and renderer
struct MePpuT
{
	SnesPPU			Ppu;
	SnesPPURender	Render;
	CRenderSurface	Surface;
} ME_ALIGN;

// Stands in for the main CPU's renderer: hands the lines over
class CMePpuSender : public ISnesPPURender
{
	Bool		m_bFrame;				// between BeginRender and EndRender, with a target
	Uint32		m_ColorDirty[8];		// palette entries written since the last line (a bit each)

public:
	void Resync();						// the Media Engine's copy is worthless: send everything
	virtual void BeginRender(CRenderSurface *pTarget);
	virtual void EndRender();
	virtual void RenderLine(Int32 iLine);
	virtual void UpdateCGRAM(Uint32 uAddr, Uint16 uData) {m_ColorDirty[(uAddr >> 5) & 7] |= 1u << (uAddr & 31);}
};

static Uint8		_PpuRing[ME_PPURING] ME_ALIGN;
static MePpuT		*_pMePpu;			// allocated on first use
static CMePpuSender	_PpuSender;

// handshake: [0] jobs submitted, [1] jobs done, [2] ME_ALIVE once the Media Engine runs,
// [3] set when the PSP resumes from sleep (by the system event handler), [4] color math lines
// submitted, [5] color math lines done, [6] bytes of PPU commands submitted, [7] bytes done
#if PSP_HAVE_MECORE
meLibSetSharedUncached32(16);
#else
static volatile Uint32 meLibSharedMemory[16];
#endif
#define _uSubmitted	(meLibSharedMemory[0])
#define _uDone		(meLibSharedMemory[1])
#define _uAlive		(meLibSharedMemory[2])
#define _uWoke		(meLibSharedMemory[3])
#define _uBlendSubmitted	(meLibSharedMemory[4])
#define _uBlendDone			(meLibSharedMemory[5])
#define _uPpuSubmitted		(meLibSharedMemory[6])
#define _uPpuDone			(meLibSharedMemory[7])

static SnesSystem	*_pSnes;
static Int32		_iLog;				// log the main DSP is writing into
static Uint32		_uPendingCmd;		// commands for the next job
static Bool			_bMeStarted;		// the Media Engine runs our loop
static Bool			_bUseMe;			// jobs go to the Media Engine
static Bool			_bPpuOnMe;			// the PPU is on the Media Engine
static Bool			_bPending;			// a job is on the Media Engine
#if PSP_HAVE_MECORE
static Bool			_bPrxLoaded;
#endif
static Uint32		_uWaitUs;			// time spent waiting for the Media Engine
static void			(*_pBootGuard)(Bool bStarting);

Bool PspMeSupported()
{
#if PSP_HAVE_MECORE
	return TRUE;
#else
	return FALSE;
#endif
}

void PspMeSetBootGuard(void (*pGuard)(Bool bStarting))
{
	_pBootGuard = pGuard;
}

//
// runs one job (on the Media Engine, or on the main CPU)
//

static void _RunJob()
{
	SNSpcDsp *pDsp = &_Me.Dsp;
	Int32 nWrites = _Job.nWrites;
	Int32 nBeforeMix = nWrites;
	Bool bFrameEnd = FALSE;
	Int32 i;

	if (_Job.uCmd & MECMD_RESET)
	{
		pDsp->Reset();
		_Me.Mixer.Reset();
	}
	if (_Job.uCmd & MECMD_RESTORE)
	{
		pDsp->RestoreState(&_Job.State);
		_Me.Mixer.RestoreState(&_Job.State);
	}
	if (_Job.uCmd & MECMD_REGS)
	{
		pDsp->RestoreState(&_Job.State);
	}

	// the frame's writes. Its final Sync() mark comes after the mix, as in SnesSystem::ExecuteFrame;
	// the key-ons logged after that mark are the ones the mix itself replays (see
	// SNSpcDsp::SetWriteLog), so they are skipped.
	i = nWrites;
	while (i > 0 && SNSPCDSP_LOG_ISKEYON(_Job.pWrites[i - 1].uAddr)) i--;
	if (i > 0 && _Job.pWrites[i - 1].uAddr == SNSPCDSP_LOG_FLUSH)
	{
		bFrameEnd = TRUE;
		nBeforeMix = i - 1;
	}
	for (i = 0; i < nBeforeMix; i++)
	{
		const SNQueueElementT *pWrite = &_Job.pWrites[i];
		if (pWrite->uAddr == SNSPCDSP_LOG_FLUSH)
		{
			pDsp->Sync();
		} else
		if (SNSPCDSP_LOG_ISKEYON(pWrite->uAddr))
		{
			// a key-on of the Sync() just replayed: use the sample address the main DSP read then
			_Me.Mixer.SetKeyOnAddr(pWrite->uAddr - SNSPCDSP_LOG_KEYON, (Uint16)pWrite->uCycle);
		} else
		{
			while (!pDsp->EnqueueWrite(pWrite->uCycle, pWrite->uAddr, pWrite->uData)) pDsp->Sync();
		}
	}

	_Result.nSamples = 0;
	if (_Job.nSamples > 0)
	{
		_Me.Out.m_nSamples = _Job.nSamples;
		_Me.Mixer.Mix(&_Me.Out);
	}
	if (bFrameEnd) pDsp->Sync();

	if (_Job.uCmd & MECMD_SAVE) _Me.Mixer.SaveState(&_Result.State);
}

// runs one color math line (on the Media Engine, or on the main CPU)
static void _RunBlendJob(const MeBlendJobT *pJob)
{
	const MeBlendPaletteT *pPalette = &_BlendPalettes[pJob->iPalette];

	SNPPUBlendMathLine(pJob->pOut, pJob->Main8, pJob->bSub ? pJob->Sub8 : NULL, pPalette->Full, pPalette->Spread, pJob->Mask, pJob->uFixed, pJob->bAddSub, pJob->pColors);
	if (pJob->uIntensity < 15) SNPPUApplyBrightness(pJob->pOut, 256, pJob->uIntensity);
}

#if PSP_HAVE_MECORE

// runs one PPU command (on the Media Engine)
static void _RunPpuCmd(const MePpuCmdT *pCmd)
{
	MePpuT *pMe = _pMePpu;

	if (pCmd->uCmd == MEPPU_LINE)
	{
		SnesPPU *pPpu = &pMe->Ppu;
		const Uint8 *pData = (const Uint8 *)(pCmd + 1);
		Uint32 i;

		*(SnesPPURegsT *)pPpu->GetRegs() = pCmd->Regs;
		if (pCmd->bOAM)
		{
			memcpy(pPpu->GetOAM(), pData, sizeof(SnesOAMT));
			pData += MEPPU_OAMBYTES;
		}
		for (i = 0; i < pCmd->nColors; i++, pData += 4)
		{
			Uint32 uColor = *(const Uint32 *)pData;
			pPpu->GetCGData()[uColor & 0xFF] = (SnesColor16T)(uColor >> 16);
			// (UPDATE_PAL: the renderer takes the whole palette)
			if (!(pCmd->uUpdateFlags & SNESPPURENDER_UPDATE_PAL)) pMe->Render.UpdateCGRAM(uColor & 0xFF, (Uint16)(uColor >> 16));
		}
		if (pCmd->nTiles > 0)
		{
			const Uint16 *pTile = (const Uint16 *)pData;
			const Uint32 *pSrc  = (const Uint32 *)(pData + ((pCmd->nTiles * 2 + 3) & ~3));
			for (i = 0; i < pCmd->nTiles; i++, pSrc += 4)
			{
				Uint32 uAddr = pTile[i] * 8;
				Uint32 *pDest = (Uint32 *)pPpu->GetVramPtr(uAddr);
				pDest[0] = pSrc[0];
				pDest[1] = pSrc[1];
				pDest[2] = pSrc[2];
				pDest[3] = pSrc[3];
				pPpu->StaleTiles(uAddr);
			}
		}
		pMe->Render.SetUpdateFlags(pCmd->uUpdateFlags);
		pMe->Render.RenderLine(pCmd->iLine);
	} else
	if (pCmd->uCmd == MEPPU_BEGIN)
	{
		pMe->Render.BeginRender(&pMe->Surface);
	} else
	if (pCmd->uCmd == MEPPU_END)
	{
		pMe->Render.EndRender();
	}
}

//
// Media Engine side: no system calls and no C library state from here
//

static __attribute__((noinline)) void _MeLoop()
{
	Uint32 uLast = _uSubmitted;
	Uint32 uBlendDone = _uBlendDone;
	Uint32 uPpuDone = _uPpuDone;

	meLibDcacheWritebackInvalidateAll();
	_uAlive = ME_ALIVE;
	while (1)
	{
		// PPU lines first
		if (_uPpuSubmitted != uPpuDone)
		{
			MePpuCmdT *pCmd = (MePpuCmdT *)&_PpuRing[uPpuDone & (ME_PPURING - 1)];

			meLibDcacheInvalidateRange((u32)pCmd, sizeof(*pCmd));
			if (pCmd->nBytes > sizeof(*pCmd) && pCmd->uCmd == MEPPU_LINE)
			{
				meLibDcacheInvalidateRange((u32)(pCmd + 1), pCmd->nBytes - sizeof(*pCmd));
			}
			_RunPpuCmd(pCmd);
			uPpuDone += pCmd->nBytes;
			// the picture, and what PspVideo keeps about it, are only read when the frame is done
			if (pCmd->uCmd == MEPPU_END) meLibDcacheWritebackInvalidateAll();
			meLibSync();
			_uPpuDone = uPpuDone;
			continue;
		}

		// then color math lines: the main CPU waits for them before it shows the frame
		if (_uBlendSubmitted != uBlendDone)
		{
			MeBlendJobT *pJob = &_BlendJobs[uBlendDone & (ME_MAXBLEND - 1)];

			meLibDcacheInvalidateRange((u32)pJob, sizeof(*pJob));
			if (pJob->bNewColors) meLibDcacheInvalidateRange((u32)pJob->pColors, SNPPUCOLOR_NUM * sizeof(Uint32));
			if (pJob->bNewPalette) meLibDcacheInvalidateRange((u32)&_BlendPalettes[pJob->iPalette], sizeof(MeBlendPaletteT));
			_RunBlendJob(pJob);
			meLibDcacheWritebackInvalidateRange((u32)pJob->pOut, 256 * sizeof(Uint32));
			uBlendDone++;
			meLibSync();
			_uBlendDone = uBlendDone;
			continue;
		}

		Uint32 uJob = _uSubmitted;
		if (uJob != uLast)
		{
			// invalidate only inputs written by the main CPU so _Me.Dsp and _Me.Mixer stay hot in D-cache
			meLibDcacheInvalidateRange((u32)&_Job, sizeof(_Job));
			if (_Job.nWrites > 0)
			{
				meLibDcacheInvalidateRange((u32)_Job.pWrites, (_Job.nWrites * sizeof(SNQueueElementT) + 63) & ~63);
			}
			for (Int32 w = 0; w < 8; w++)
			{
				Uint32 uBits = _Job.uDirtyMask[w];
				while (uBits)
				{
					Int32 iBit = __builtin_ctz(uBits);
					Int32 iPage = (w << 5) + iBit;
					meLibDcacheInvalidateRange((u32)&_Aram[iPage << 8], 256);
					uBits &= uBits - 1;
				}
			}

			_RunJob();

			meLibDcacheWritebackInvalidateRange((u32)&_Result, sizeof(_Result));
			if (_Job.uCmd & MECMD_FLUSH)
			{
				meLibDcacheWritebackInvalidateRange((u32)&_Me, sizeof(_Me));
			}
			uLast = uJob;
			meLibSync();
			_uDone = uJob;
		}
		meLibDelayPipeline();
	}
}

void meLibOnProcess()
{
	// the code is the main program's, compiled to reach small globals through $gp
	asm volatile("la $gp, _gp" ::: "memory");
	_MeLoop();
}

//
// main CPU side
//

// Called by the kernel's system event dispatcher, in kernel mode and with the kernel's $gp. It must
// not touch our small globals (the compiler reaches them through $gp), so it uses only the hardware
// register and the uncached shared words, whose addresses are absolute.
static int _MeEventHandler(int iEvent)
{
	if (iEvent == 0x00000402 || iEvent == 0x00010005)
	{
		// going to sleep, or back from it: keep the Media Engine in reset (as libmecore's suspend
		// handler does on sleep) until the main thread loads its code again
		HW_SYS_RESET_ENABLE |= ME_RESET_BITS;
		meLibSync();
		if (iEvent == 0x00010005) _uWoke = 1;
	}
	return 0;
}

// kcall'd: runs in kernel mode with the kernel's $gp, so no globals here either
static int _MeResetKernel()
{
	// copies libmecore's handler to the Media Engine's reset vector and resets it
	meLibReset();
	return 0;
}

static int _MeHoldResetKernel()
{
	HW_SYS_RESET_ENABLE |= ME_RESET_BITS;
	meLibSync();
	return 0;
}

// Holds the Media Engine in reset while it does not mix, so that it draws no power and cannot touch
// memory; _MeBoot starts it again.
static void _MeHalt()
{
	if (_bMeStarted) kcall(_MeHoldResetKernel, 0);
	_bMeStarted = FALSE;
}

static Bool _MeStartUp()
{
	if (!_bPrxLoaded)
	{
		if (meLibLoadPrx() < 0) return FALSE;
		if (kinit((void *)_MeEventHandler) < 0) return FALSE;
		_bPrxLoaded = TRUE;
	}

	_uAlive = 0;
	_uDone = _uSubmitted;
	_uBlendDone = _uBlendSubmitted;
	_uPpuDone = _uPpuSubmitted;
	sceKernelDcacheWritebackInvalidateAll();
	if (kcall(_MeResetKernel, 0) < 0) return FALSE;

	for (int i = 0; i < 100 && _uAlive != ME_ALIVE; i++) sceKernelDelayThread(1000);
	if (_uAlive == ME_ALIVE) return TRUE;

	// it did not start: keep it from running whatever it found
	kcall(_MeHoldResetKernel, 0);
	return FALSE;
}

static Bool _MeBoot()
{
	Bool bFirst = !_bPrxLoaded && _pBootGuard, bStarted;

	if (bFirst) _pBootGuard(TRUE);
	bStarted = _MeStartUp();
	if (bFirst) _pBootGuard(FALSE);
	return bStarted;
}

#else

static Bool _MeBoot()
{
	return FALSE;
}

static void _MeHalt()
{
	_bMeStarted = FALSE;
}

#endif

static void _MarkAllPagesDirty()
{
	memset(_pSnes->GetSpc()->DirtyPages, 1, sizeof(_pSnes->GetSpc()->DirtyPages));
}

// the Media Engine stopped answering, or the main CPU takes over: the mixer objects now belong to
// the main CPU, which must not use stale cache lines of them
static void _TakeBackFromMe()
{
	sceKernelDcacheInvalidateRange(&_Me, sizeof(_Me));
	sceKernelDcacheInvalidateRange(&_Result, sizeof(_Result));
}

// runs the color math lines the Media Engine has not done (it is held in reset, or lost)
static void _FinishBlendOnCpu()
{
	Uint32 uDone = _uBlendDone;
	Uint32 uSubmitted = _uBlendSubmitted;

	while (uDone != uSubmitted)
	{
		_RunBlendJob(&_BlendJobs[uDone & (ME_MAXBLEND - 1)]);
		uDone++;
	}
	_uBlendDone = uDone;
}

// the mixer's state was lost: start again from the main DSP's registers, with the voices silent
static void _ResyncSilent()
{
	_uPendingCmd |= MECMD_RESET | MECMD_RESTORE;
	_pSnes->GetSpcDsp()->SaveState(&_Job.State);
	memset(_Job.State.m_Channels, 0, sizeof(_Job.State.m_Channels));
	_MarkAllPagesDirty();
	_Result.nSamples = 0;
}

// the PPU goes back to the main CPU's own renderer, which has not seen the writes to VRAM
static void _TakeBackPpu()
{
	if (!_bPpuOnMe) return;
	_bPpuOnMe = FALSE;
	_uPpuDone = _uPpuSubmitted;
	_pSnes->SetPPURender(NULL);
	_pSnes->GetPPU()->StaleAllTiles();
}

// After sleep the Media Engine has lost its code (it is held in reset). If it was in use, it is
// started again and the job it was running, and what is left of the frame, are lost; if the main CPU
// does everything, nothing was lost.
static void _RestartAfterWake()
{
	Bool bMixing = _bUseMe;

	_uWoke = 0;
	_bMeStarted = FALSE;
	_FinishBlendOnCpu();
	if (!_bUseMe && !_bPpuOnMe) return;

	_bPending = FALSE;
	if (bMixing) _TakeBackFromMe();
	_bMeStarted = _MeBoot();
	if (_bMeStarted) _PpuSender.Resync(); else _TakeBackPpu();
	if (bMixing)
	{
		_bUseMe = _bMeStarted;
		_ResyncSilent();
	}
}

// the Media Engine stopped answering: the main CPU does everything from now on
static void _LoseMe()
{
	_MeHalt();
	_TakeBackPpu();
	_bPending = FALSE;
	if (!_bUseMe) return;
	_bUseMe = FALSE;
	_TakeBackFromMe();
	_FinishBlendOnCpu();
	_ResyncSilent();
}

static Bool _WaitMe()
{
	if (!_bPending) return TRUE;

	Uint32 uStart = sceKernelGetSystemTimeLow();
	while (_uDone != _uSubmitted)
	{
		if (_uWoke)
		{
			// slept while the job ran
			_RestartAfterWake();
			return FALSE;
		}
		if (sceKernelGetSystemTimeLow() - uStart > ME_TIMEOUT_US)
		{
			// lost (it should take about a millisecond)
			_LoseMe();
			return FALSE;
		}
	}
	_uWaitUs += sceKernelGetSystemTimeLow() - uStart;
	_bPending = FALSE;
	sceKernelDcacheInvalidateRange(&_Result, sizeof(_Result));
	return TRUE;
}

static void _OutputResult(CMixBuffer *pOut)
{
	if (pOut && _Result.nSamples > 0) pOut->OutputSamplesStereo(_Result.Left, _Result.Right, _Result.nSamples);
	_Result.nSamples = 0;
}

// fills in and runs (or submits) a job; the previous one must be finished
static void _StartJob(Int32 nSamples, Uint32 uCmd, Bool bWithFrame)
{
	SNSpcT *pSpc = _pSnes->GetSpc();
	SNSpcDsp *pDsp = _pSnes->GetSpcDsp();

	if (_bUseMe)
	{
		// SPC RAM pages written since the last job; pages 0, 1 and 0xFF are always sent (the I/O
		// ports, the stack and the IPL ROM area change without going through the dirty flags). The
		// mixer only reads its copy: its echo buffer is its own (SNSpcDspMixFull::FilterEcho).
		pSpc->DirtyPages[0x00] = pSpc->DirtyPages[0x01] = pSpc->DirtyPages[0xFF] = 1;
		memset(_Job.uDirtyMask, 0, sizeof(_Job.uDirtyMask));
		for (Int32 iPage = 0; iPage < (SNSPC_MEM_SIZE >> 8); iPage++)
		{
			if (pSpc->DirtyPages[iPage])
			{
				pSpc->DirtyPages[iPage] = 0;
				memcpy(&_Aram[iPage << 8], &pSpc->Mem[iPage << 8], 256);
				_Job.uDirtyMask[iPage >> 5] |= 1u << (iPage & 31);
				sceKernelDcacheWritebackRange(&_Aram[iPage << 8], 256);
			}
		}
	}

	_Job.uCmd = uCmd | _uPendingCmd;
	_uPendingCmd = 0;
	_Job.nSamples = nSamples > ME_MAXSAMPLES ? ME_MAXSAMPLES : nSamples;
	_Job.nWrites = 0;
	_Job.pWrites = _Log[_iLog];
	if (bWithFrame)
	{
		if (pDsp->GetWriteLogOverflow())
		{
			// cannot replay this frame exactly: take the registers as they are now, keeping ME voices
			_Job.uCmd |= MECMD_REGS;
			pDsp->SaveState(&_Job.State);
		} else
		{
			_Job.nWrites = pDsp->GetWriteLogCount();
		}
		// the next frame logs into the other buffer
		_iLog ^= 1;
		pDsp->SetWriteLog(_Log[_iLog], ME_MAXWRITES);
	}

	if (_bUseMe)
	{
		// the main CPU may have written the result while the Media Engine was idle
		sceKernelDcacheWritebackInvalidateRange(&_Result, sizeof(_Result));
		if (_Job.nWrites > 0) sceKernelDcacheWritebackRange(_Job.pWrites, (_Job.nWrites * sizeof(SNQueueElementT) + 63) & ~63);
		sceKernelDcacheWritebackRange(&_Job, sizeof(_Job));
		_bPending = TRUE;
		_uSubmitted = _uSubmitted + 1;
	} else
	{
		// Synchronous mixing cannot overlap SPC writes. Leave dirty flags intact
		// so switching back to the ME refreshes every page changed on the CPU.
		_Me.Dsp.SetMem(pSpc->Mem);
		_RunJob();
		_Me.Dsp.SetMem(_Aram);
	}
}

// Before a change of what the Media Engine does: finishes its work and halts it, so that everything
// is in memory and nothing in its cache.
static void _MeStop()
{
	PspMeBlendFinish();
	_WaitMe();
	if (_bMeStarted && _bUseMe)
	{
		// flush the ME's cached _Me state to RAM before halting it
		_StartJob(0, MECMD_FLUSH, FALSE);
		_WaitMe();
	}
	_MeHalt();
	if (_bUseMe) _TakeBackFromMe();
}

// starts it again (with the main CPU's latest copy of everything), if anything is to use it
static void _MeStart()
{
	if (!_bUseMe && !_bPpuOnMe) return;
	_bMeStarted = _MeBoot();
	if (_bMeStarted)
	{
		if (_bPpuOnMe) _PpuSender.Resync();
		return;
	}
	_bUseMe = FALSE;
	_TakeBackPpu();
}

void PspMeAudioInit(SnesSystem *pSnes, Bool bUseMe)
{
	_pSnes = pSnes;
	_iLog = 0;
	_pSnes->GetSpcDsp()->SetWriteLog(_Log[0], ME_MAXWRITES);
	_Me.Dsp.SetMem(_Aram);
	_Me.Dsp.SetMixer(0, &_Me.Mixer);
	_Me.Dsp.SetMixer(1, NULL);
	_Me.Mixer.SetDsp(&_Me.Dsp);
	_uPendingCmd = MECMD_RESET;
	_MarkAllPagesDirty();
	PspMeAudioSetUseMe(bUseMe);
}

void PspMeAudioShutdown()
{
	PspMeBlendFinish();
	_WaitMe();
	_MeHalt();
	_pSnes->GetSpcDsp()->SetWriteLog(NULL, 0);
}

Bool PspMeAudioSetUseMe(Bool bUseMe)
{
	if (_uWoke) _RestartAfterWake();
	if (bUseMe == _bUseMe) return _bUseMe;

	_MeStop();
	_bUseMe = bUseMe;
	_MeStart();
	return _bUseMe;
}

Bool PspMeAudioUsingMe()
{
	return _bUseMe;
}

void PspMeAudioFrame(CMixBuffer *pOut, Int32 nSamples)
{
	if (_uWoke) _RestartAfterWake();

	// the previous frame's samples (on the Media Engine they are ready one frame later)
	_WaitMe();
	_OutputResult(pOut);

	_StartJob(nSamples, 0, TRUE);
	if (!_bUseMe) _OutputResult(pOut);
}

void PspMeAudioFinish(CMixBuffer *pOut)
{
	_WaitMe();
	_OutputResult(pOut);
}

void PspMeAudioReset()
{
	PspMeAudioFinish(NULL);
	_uPendingCmd = MECMD_RESET;
	_pSnes->GetSpcDsp()->ClearWriteLog();
	_MarkAllPagesDirty();
}

void PspMeAudioRestore(const SnesStateT *pState)
{
	PspMeAudioFinish(NULL);
	_uPendingCmd |= MECMD_RESTORE;		// after a reset still pending (a state loaded right after a ROM)
	_Job.State = pState->SPCDSP;
	_pSnes->GetSpcDsp()->ClearWriteLog();
	_MarkAllPagesDirty();
}

void PspMeAudioPatchState(SnesStateT *pState)
{
	// let the mixer finish the last frame, then ask it for its voices
	_WaitMe();
	Uint32 uCmd = _uPendingCmd;
	_uPendingCmd = 0;
	if (uCmd & MECMD_RESTORE)
	{
		// not mixed since a restore: the voices are the ones waiting to be loaded
		memcpy(pState->SPCDSP.m_Channels, _Job.State.m_Channels, sizeof(pState->SPCDSP.m_Channels));
		_uPendingCmd = uCmd;
		return;
	}
	SNStateSPCDSPT Keep = _Job.State;
	Int32 nKeepSamples = _Result.nSamples;
	if (nKeepSamples < 0) nKeepSamples = 0;
	if (nKeepSamples > ME_MAXSAMPLES) nKeepSamples = ME_MAXSAMPLES;
	Int16 KeepLeft[ME_MAXSAMPLES], KeepRight[ME_MAXSAMPLES];
	memcpy(KeepLeft, _Result.Left, nKeepSamples * sizeof(Int16));
	memcpy(KeepRight, _Result.Right, nKeepSamples * sizeof(Int16));

	_StartJob(0, uCmd | MECMD_SAVE, FALSE);
	if (!_WaitMe())
	{
		// the mixer was lost (see _WaitMe): it restarts with the voices silent
		memset(pState->SPCDSP.m_Channels, 0, sizeof(pState->SPCDSP.m_Channels));
		return;
	}
	memcpy(pState->SPCDSP.m_Channels, _Result.State.m_Channels, sizeof(pState->SPCDSP.m_Channels));

	// put back the frame's samples that were waiting to be output
	_Job.State = Keep;
	_Result.nSamples = nKeepSamples;
	memcpy(_Result.Left, KeepLeft, nKeepSamples * sizeof(Int16));
	memcpy(_Result.Right, KeepRight, nKeepSamples * sizeof(Int16));
}

//
// color math lines
//

void PspMeBlendSetEnabled(Bool bEnable)
{
	PspMeBlendFinish();
	_bBlendEnabled = bEnable;
}

Bool PspMeBlendUsingMe()
{
	return _bPpuOnMe || (_bBlendEnabled && _bUseMe);
}

Bool PspMeBlendLine(Uint32 *pOut, const Uint8 *pMain8, const Uint8 *pSub8, const Uint32 *pFull, const Uint32 *pSpread,
	const SNMaskT *pColorMask, Uint32 uFixed, Bool bAddSub, const Uint32 *pColors, Uint32 uIntensity, Uint32 uPaletteSerial)
{
	static Uint32 _uColorsSerial;
	static const Uint32 *_pColors;
	Uint32 uSubmitted = _uBlendSubmitted;
	Bool bNewPalette = FALSE;

	if (!_bBlendEnabled || !_bUseMe || _uWoke) return FALSE;
	if (uSubmitted - _uBlendDone >= ME_MAXBLEND) return FALSE;		// every slot is in use

	if (_nBlendPalettes == 0 || uPaletteSerial != _uBlendSerial)
	{
		// the palette changed since the last line: hand over a copy of it
		if (_nBlendPalettes >= ME_MAXBLENDPAL) return FALSE;
		MeBlendPaletteT *pPalette = &_BlendPalettes[_nBlendPalettes];
		memcpy(pPalette->Full, pFull, sizeof(pPalette->Full));
		memcpy(pPalette->Spread, pSpread, sizeof(pPalette->Spread));
		sceKernelDcacheWritebackRange(pPalette, sizeof(*pPalette));
		_nBlendPalettes++;
		_uBlendSerial = uPaletteSerial;
		bNewPalette = TRUE;
	}

	MeBlendJobT *pJob = &_BlendJobs[uSubmitted & (ME_MAXBLEND - 1)];
	memcpy(pJob->Main8, pMain8, sizeof(pJob->Main8));
	if (pSub8) memcpy(pJob->Sub8, pSub8, sizeof(pJob->Sub8));
	pJob->bSub        = pSub8 ? TRUE : FALSE;
	memcpy(pJob->Mask, pColorMask, sizeof(pJob->Mask));
	pJob->pOut        = pOut;
	pJob->uFixed      = uFixed;
	pJob->pColors     = pColors;
	pJob->bNewColors  = FALSE;
	if (_pColors != pColors || _uColorsSerial != SNPPUColorGetSerial())
	{
		// the color table was written by the main CPU: make sure it is in memory
		sceKernelDcacheWritebackRange(pColors, SNPPUCOLOR_NUM * sizeof(Uint32));
		_pColors = pColors;
		_uColorsSerial = SNPPUColorGetSerial();
		pJob->bNewColors = TRUE;
	}
	pJob->bAddSub     = bAddSub;
	pJob->uIntensity  = uIntensity;
	pJob->iPalette    = _nBlendPalettes - 1;
	pJob->bNewPalette = bNewPalette;
	// drop any dirty main-CPU cache lines for pOut so PspVideo's later writeback cannot clobber ME output
	sceKernelDcacheInvalidateRange(pOut, 256 * sizeof(Uint32));
	sceKernelDcacheWritebackRange(pJob, sizeof(*pJob));
	asm volatile("sync" ::: "memory");
	_uBlendSubmitted = uSubmitted + 1;
	return TRUE;
}

static void _PpuFinish();

void PspMeBlendFinish()
{
	_PpuFinish();

	Uint32 uLastDone = _uBlendDone;
	Uint32 uStart = sceKernelGetSystemTimeLow();
	Uint32 uFirst = uStart;

	while (_uBlendDone != _uBlendSubmitted)
	{
		Uint32 uDone = _uBlendDone;
		if (_uWoke)
		{
			// slept: the lines are done on the main CPU
			_RestartAfterWake();
			break;
		}
		if (uDone != uLastDone)
		{
			uLastDone = uDone;
			uStart = sceKernelGetSystemTimeLow();
		} else
		if (sceKernelGetSystemTimeLow() - uStart > ME_TIMEOUT_US)
		{
			_LoseMe();
			break;
		}
	}
	_uWaitUs += sceKernelGetSystemTimeLow() - uFirst;
	_nBlendPalettes = 0;
}

//
// the PPU on the Media Engine: main CPU side
//

// waits until fewer than nBytes of commands are left; FALSE if the Media Engine was lost or restarted
static Bool _PpuWait(Uint32 nBytes)
{
	Uint32 uLastDone = _uPpuDone;
	Uint32 uStart, uFirst;

	if (_uPpuSubmitted - uLastDone < nBytes) return TRUE;
	uStart = uFirst = sceKernelGetSystemTimeLow();
	while (1)
	{
		Uint32 uDone = _uPpuDone;
		if (_uPpuSubmitted - uDone < nBytes)
		{
			_uWaitUs += sceKernelGetSystemTimeLow() - uFirst;
			return TRUE;
		}
		if (_uWoke)
		{
			_RestartAfterWake();
			return FALSE;
		}
		if (uDone != uLastDone)
		{
			uLastDone = uDone;
			uStart = sceKernelGetSystemTimeLow();
		} else
		if (sceKernelGetSystemTimeLow() - uStart > ME_TIMEOUT_US)
		{
			_LoseMe();
			return FALSE;
		}
	}
}

static void _PpuFinish()
{
	if (_bPpuOnMe) _PpuWait(1);
}

// room for a command of nBytes in all (NULL: the Media Engine was lost or restarted)
static MePpuCmdT *_PpuAlloc(Uint32 uCmd, Uint32 nBytes)
{
	nBytes = (nBytes + 63) & ~63;
	while (1)
	{
		Uint32 uPos = _uPpuSubmitted & (ME_PPURING - 1);
		Bool bSkip = (uPos + nBytes > ME_PPURING);
		MePpuCmdT *pCmd = (MePpuCmdT *)&_PpuRing[uPos];
		Uint32 nNeed = bSkip ? ME_PPURING - uPos : nBytes;

		if (!_PpuWait(ME_PPURING - nNeed + 1)) return NULL;
		pCmd->nBytes = nNeed;
		pCmd->uCmd   = bSkip ? (Uint32)MEPPU_SKIP : uCmd;
		if (!bSkip) return pCmd;
		sceKernelDcacheWritebackRange(pCmd, sizeof(*pCmd));
		asm volatile("sync" ::: "memory");
		_uPpuSubmitted = _uPpuSubmitted + nNeed;
	}
}

static void _PpuSubmit(MePpuCmdT *pCmd)
{
	sceKernelDcacheWritebackRange(pCmd, pCmd->nBytes);
	asm volatile("sync" ::: "memory");
	_uPpuSubmitted = _uPpuSubmitted + pCmd->nBytes;
}

void CMePpuSender::Resync()
{
	m_bFrame = FALSE;		// what is left of this frame is dropped
	m_UpdateFlags = SNESPPURENDER_UPDATE_ALL;
	memset(m_ColorDirty, 0, sizeof(m_ColorDirty));
	m_pPPU->StaleAllTiles();
}

void CMePpuSender::BeginRender(CRenderSurface *pTarget)
{
	MePpuCmdT *pCmd;

	m_bFrame = FALSE;
	// as in SnesPPURender::BeginRender: some changes between frames (a state loaded) set no flags
	SetUpdateFlags(SNESPPURENDER_UPDATE_ALL);
	if (!pTarget) return;
	pCmd = _PpuAlloc(MEPPU_BEGIN, sizeof(*pCmd));
	if (!pCmd) return;
	_PpuSubmit(pCmd);
	m_bFrame = TRUE;
}

void CMePpuSender::EndRender()
{
	if (!m_bFrame) return;
	m_bFrame = FALSE;
	MePpuCmdT *pCmd = _PpuAlloc(MEPPU_END, sizeof(*pCmd));
	if (pCmd) _PpuSubmit(pCmd);
}

void CMePpuSender::RenderLine(Int32 iLine)
{
	static Uint16 Tiles[MEPPU_TILES];
	const SnesPPURegsT *pRegs = m_pPPU->GetRegs();
	Uint32 uFlags = 0;
	Uint32 nColors = 0, nTiles = 0;
	Uint32 i;

	if (!m_bFrame) return;

	// nothing is needed for a black line: what was written stays for the next one
	if (!(pRegs->inidisp & 0x80) && (pRegs->inidisp & 0x0F) != 0)
	{
		uFlags = m_UpdateFlags;
		if (uFlags & SNESPPURENDER_UPDATE_PAL) memset(m_ColorDirty, 0xFF, sizeof(m_ColorDirty));
		for (i = 0; i < 8; i++) if (m_ColorDirty[i]) nColors += __builtin_popcount(m_ColorDirty[i]);

		if (uFlags & SNESPPURENDER_UPDATE_VRAM)
		{
			// the tiles written since they were last sent: nothing else uses the main CPU's tile
			// cache now
			Uint32 *pStale = (Uint32 *)m_pPPU->GetTileCache()->pStale[SNPPU_TILEFMT_2BPP];
			for (i = 0; i < MEPPU_TILES; i += 4, pStale++)
			{
				Uint32 uStale = *pStale;
				if (!uStale) continue;
				*pStale = 0;
				if (uStale & 0x000000FF) Tiles[nTiles++] = (Uint16)(i + 0);
				if (uStale & 0x0000FF00) Tiles[nTiles++] = (Uint16)(i + 1);
				if (uStale & 0x00FF0000) Tiles[nTiles++] = (Uint16)(i + 2);
				if (uStale & 0xFF000000) Tiles[nTiles++] = (Uint16)(i + 3);
			}
		}
	}

	Bool bOAM = (uFlags & SNESPPURENDER_UPDATE_OBJ) ? TRUE : FALSE;
	Uint32 nTileList = (nTiles * 2 + 3) & ~3;
	MePpuCmdT *pCmd = _PpuAlloc(MEPPU_LINE, sizeof(*pCmd) + (bOAM ? MEPPU_OAMBYTES : 0) + nColors * 4 + nTileList + nTiles * 16);
	if (!pCmd) return;		// (Resync or _TakeBackPpu made up for the flags cleared above)
	if (uFlags) m_UpdateFlags = 0;

	pCmd->iLine        = iLine;
	pCmd->uUpdateFlags = uFlags;
	pCmd->bOAM         = bOAM;
	pCmd->nColors      = nColors;
	pCmd->nTiles       = nTiles;
	pCmd->Regs         = *pRegs;

	Uint8 *pData = (Uint8 *)(pCmd + 1);
	if (bOAM)
	{
		memcpy(pData, m_pPPU->GetOAM(), sizeof(SnesOAMT));
		pData += MEPPU_OAMBYTES;
	}
	if (nColors > 0)
	{
		for (i = 0; i < 256; i++)
		{
			if (!(m_ColorDirty[i >> 5] & (1u << (i & 31)))) continue;
			*(Uint32 *)pData = i | ((Uint32)m_pPPU->GetCG(i) << 16);
			pData += 4;
		}
		memset(m_ColorDirty, 0, sizeof(m_ColorDirty));
	}
	if (nTiles > 0)
	{
		memcpy(pData, Tiles, nTiles * 2);
		Uint32 *pDest = (Uint32 *)(pData + nTileList);
		for (i = 0; i < nTiles; i++, pDest += 4)
		{
			const Uint32 *pSrc = (const Uint32 *)m_pPPU->GetVramPtr(Tiles[i] * 8);
			pDest[0] = pSrc[0];
			pDest[1] = pSrc[1];
			pDest[2] = pSrc[2];
			pDest[3] = pSrc[3];
		}
	}
	_PpuSubmit(pCmd);
}

// The tile cache in whole cache lines: the Media Engine writes it, so it must not share any with
// what the main CPU allocates.
static Bool _AlignTileCache(SnesTileCacheT *pCache)
{
	for (Uint32 uFmt = 0; uFmt < SNPPU_TILEFMT_NUM; uFmt++)
	{
		Uint32 nTiles = MEPPU_TILES >> uFmt;
		Uint8  *pStale  = (Uint8 *)memalign(64, nTiles);
		Uint32 *pPixels = (Uint32 *)memalign(64, nTiles * 64);
		Uint8  *pOpaque = (Uint8 *)memalign(64, nTiles * 8);
		if (!pStale || !pPixels || !pOpaque)
		{
			free(pStale);
			free(pPixels);
			free(pOpaque);
			return FALSE;
		}
		free(pCache->pStale[uFmt]);
		free(pCache->pPixels[uFmt]);
		free(pCache->pOpaque[uFmt]);
		pCache->pStale[uFmt]  = pStale;
		pCache->pPixels[uFmt] = pPixels;
		pCache->pOpaque[uFmt] = pOpaque;
	}
	return TRUE;
}

static Bool _PpuCreate(Uint32 *pTexture)
{
	if (!_pMePpu)
	{
		// never freed: the Media Engine may have it
		void *pMem = memalign(64, sizeof(MePpuT));
		if (!pMem) return FALSE;
		MePpuT *pMe = new (pMem) MePpuT;
		if (!_AlignTileCache(pMe->Ppu.GetTileCache()))
		{
			pMe->~MePpuT();
			free(pMem);
			return FALSE;
		}
		pMe->Ppu.SetPPURender(&pMe->Render);
		pMe->Render.SetPPU(&pMe->Ppu);
		pMe->Ppu.Reset();
		// builds the renderer's tables here
		pMe->Render.BeginRender(NULL);
		pMe->Render.EndRender();
		_pMePpu = pMe;
	}
	_pMePpu->Surface.Set((Uint8 *)pTexture, 256, 256, 256 * 4, PixelFormatGetByEnum(PIXELFORMAT_RGBA8));
	return TRUE;
}

Bool PspMePpuSetUseMe(Bool bUseMe, Uint32 *pTexture)
{
	if (_uWoke) _RestartAfterWake();
	if (bUseMe == _bPpuOnMe) return _bPpuOnMe;

	_MeStop();
	if (!bUseMe)
	{
		_TakeBackPpu();
	} else
	if (_PpuCreate(pTexture))
	{
		_pSnes->SetPPURender(&_PpuSender);
		_bPpuOnMe = TRUE;
	}
	_MeStart();
	return _bPpuOnMe;
}

Bool PspMePpuUsingMe()
{
	return _bPpuOnMe;
}

Uint32 PspMeGetWaitUs()
{
	Uint32 uWaitUs = _uWaitUs;
	_uWaitUs = 0;
	return uWaitUs;
}
