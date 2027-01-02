//
// PSP sound: a ring buffer filled by the emulator and played by a thread on a
// 32 kHz hardware channel (the SNES output rate, so no resampling is needed).
//

#include <string.h>
#include <pspkernel.h>
#include <pspaudio.h>
#include "pspsound.h"
#include "pspmenusfx.h"

#include "pspsoundqueue.h"

#define CHUNK_FRAMES PspSoundQueue::Chunk

static PspSoundQueue _Queue;
static volatile Bool _bRunning, _bEnabled = TRUE;
static volatile Int32 _iSfxPos = -1;
static Int16 _MenuSfx[PSP_MENUSFX_FRAMES];
static SceUID _ThreadId = -1;
static Bool _bHaveChannel;

static inline Int16 _Clamp16(Int32 iVal)
{
	if (iVal > 32767) return 32767;
	if (iVal < -32768) return -32768;
	return (Int16)iVal;
}

static int _SoundThread(SceSize args, void *argp)
{
	static Uint32 _ALIGN(64) Chunk[2][CHUNK_FRAMES];
	int iBuffer = 0;

	while (_bRunning)
	{
		Uint32 *pOut = Chunk[iBuffer];
		Uint32 i;
		_Queue.Render(pOut, _bEnabled);

		// overlay one-shot menu navigation click (plays even while game audio is paused)
		Int32 iSfxStart = _iSfxPos;
		if (iSfxStart >= 0)
		{
			Int32 iSfx = iSfxStart;
			for (i = 0; i < CHUNK_FRAMES && iSfx < PSP_MENUSFX_FRAMES; i++, iSfx++)
			{
				Int32 iClick = _MenuSfx[iSfx];
				Int16 iL = _Clamp16((Int16)(pOut[i] & 0xFFFF) + iClick);
				Int16 iR = _Clamp16((Int16)(pOut[i] >> 16) + iClick);
				pOut[i] = (Uint16)iL | ((Uint32)(Uint16)iR << 16);
			}
			// only commit if PspSoundPlayMenuSfx() didn't restart us mid-chunk
			if (_iSfxPos == iSfxStart) _iSfxPos = (iSfx < PSP_MENUSFX_FRAMES) ? iSfx : -1;
		}

		sceKernelDcacheWritebackRange(pOut, sizeof(Chunk[0]));
		if (sceAudioSRCOutputBlocking(PSP_AUDIO_VOLUME_MAX, pOut) < 0)
		{
			// A failed blocking call may return immediately. Never starve the emulator.
			sceKernelDelayThread(16000);
			continue;
		}
		iBuffer ^= 1;
	}
	return 0;
}

Bool PspSoundInit()
{
	_Queue.Reset();
	_iSfxPos = -1;
	PspMenuSfxBuild(_MenuSfx);
	_bEnabled = FALSE;
	_bHaveChannel = sceAudioSRCChReserve(CHUNK_FRAMES, PSPSOUND_RATE, 2) >= 0;
	if (!_bHaveChannel) return FALSE;

	_bRunning = TRUE;
	// higher priority than the emulation thread (lower number) so output never starves
	_ThreadId = sceKernelCreateThread("sound", _SoundThread, 0x12, 0x4000, PSP_THREAD_ATTR_USER, NULL);
	if (_ThreadId >= 0 && sceKernelStartThread(_ThreadId, 0, NULL) >= 0) return TRUE;
	_bRunning = FALSE;
	if (_ThreadId >= 0) sceKernelDeleteThread(_ThreadId);
	_ThreadId = -1;
	sceAudioSRCChRelease();
	_bHaveChannel = FALSE;
	return FALSE;
}

void PspSoundShutdown()
{
	if (_ThreadId >= 0)
	{
		_bRunning = FALSE;
		sceKernelWaitThreadEnd(_ThreadId, NULL);
		sceKernelDeleteThread(_ThreadId);
		_ThreadId = -1;
	}
	if (_bHaveChannel)
	{
		sceKernelDelayThread(50000);	// let the last chunk finish playing
		sceAudioSRCChRelease();
		_bHaveChannel = FALSE;
	}
}

Int32 PspSoundQueued()
{
	return (Int32)_Queue.Queued();
}

void PspSoundFlush()
{
	_Queue.Flush();
}

void PspSoundSetEnabled(Bool bEnabled)
{
	_bEnabled = bEnabled && _bHaveChannel;
	if (!_bEnabled) _Queue.Flush();
}

void PspSoundPlayMenuSfx()
{
	if (!_bHaveChannel) return;
	_iSfxPos = 0;
}

void CPspMixBuffer::GetFormat(Uint32 *puSampleRate, Uint32 *pnSampleBits, Uint32 *pnChannels)
{
	*puSampleRate = PSPSOUND_RATE;
	*pnSampleBits = 16;
	*pnChannels   = 2;
}

void CPspMixBuffer::OutputSamplesMono(Int16 *pSamples, Int32 nSamples)
{
	if (_bEnabled) _Queue.Push(pSamples, pSamples, nSamples);
}

void CPspMixBuffer::OutputSamplesStereo(Int16 *pLeft, Int16 *pRight, Int32 nSamples)
{
	if (_bEnabled) _Queue.Push(pLeft, pRight, nSamples);
}
