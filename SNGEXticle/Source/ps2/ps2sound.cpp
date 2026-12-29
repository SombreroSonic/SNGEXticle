//
// PS2 sound: the emulator's samples go to audsrv on the IOP, which converts them to the 48 kHz of
// the sound chip.
//

#include <stdio.h>
#include <tamtypes.h>
#include <audsrv.h>
#include "ps2sound.h"

#define SAMPLE_BYTES	4		// 16-bit stereo

static Bool _bHaveSound, _bEnabled;

void Ps2SoundInit()
{
	struct audsrv_fmt_t Format;
	Format.freq = PS2SOUND_RATE;
	Format.bits = 16;
	Format.channels = 2;
	_bHaveSound = audsrv_init() == 0 && audsrv_set_format(&Format) == 0;
	if (!_bHaveSound)
	{
		printf("no sound: %s\n", audsrv_get_error_string());
		return;
	}
	audsrv_set_volume(MAX_VOLUME);
}

void Ps2SoundShutdown()
{
	if (!_bHaveSound) return;
	audsrv_stop_audio();
	audsrv_quit();
	_bHaveSound = FALSE;
}

void Ps2SoundSetEnabled(Bool bEnabled)
{
	if (_bHaveSound && _bEnabled && !bEnabled) audsrv_stop_audio();
	_bEnabled = bEnabled;
}

Int32 Ps2SoundAdjust()
{
	if (!_bHaveSound || !_bEnabled) return 0;
	Int32 nQueued = audsrv_queued(), nFree = audsrv_available();
	if (nQueued < 0 || nFree < 0) return 0;
	if (nQueued < nFree / 2) return 8;			// under a third
	if (nFree < nQueued / 2) return -8;			// over two thirds
	return 0;
}

void CPs2MixBuffer::GetFormat(Uint32 *puSampleRate, Uint32 *pnSampleBits, Uint32 *pnChannels)
{
	*puSampleRate = PS2SOUND_RATE;
	*pnSampleBits = 16;
	*pnChannels   = 2;
}

void CPs2MixBuffer::OutputSamplesMono(Int16 *pSamples, Int32 nSamples)
{
	OutputSamplesStereo(pSamples, pSamples, nSamples);
}

void CPs2MixBuffer::OutputSamplesStereo(Int16 *pLeft, Int16 *pRight, Int32 nSamples)
{
	if (nSamples > PS2SOUND_MAXFRAME - m_nSamples) nSamples = PS2SOUND_MAXFRAME - m_nSamples;
	Int16 *pOut = m_Samples + m_nSamples * 2;
	for (Int32 i = 0; i < nSamples; i++)
	{
		pOut[i * 2]     = pLeft[i];
		pOut[i * 2 + 1] = pRight[i];
	}
	if (nSamples > 0) m_nSamples += nSamples;
}

void CPs2MixBuffer::Play()
{
	Int32 nBytes = m_nSamples * SAMPLE_BYTES;
	m_nSamples = 0;
	if (!_bHaveSound || !_bEnabled || nBytes <= 0) return;

	// what does not fit is dropped (emulation running ahead); waiting for room would stall the game
	Int32 nFree = audsrv_available();
	if (nBytes > nFree) nBytes = nFree & ~(SAMPLE_BYTES - 1);
	if (nBytes > 0) audsrv_play_audio((const char *)m_Samples, nBytes);
}
