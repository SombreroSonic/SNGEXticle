//
// PS2 sound: the emulator's samples go to audsrv on the IOP, which converts them to the 48 kHz of
// the sound chip.
//

#ifndef _PS2SOUND_H
#define _PS2SOUND_H

#include "types.h"
#include "mixbuffer.h"

#define PS2SOUND_RATE		32000		// the SNES output rate
#define PS2SOUND_MAXFRAME	1024		// samples of one emulated frame at most

// collects the samples of a frame
class CPs2MixBuffer : public CMixBuffer
{
public:
	Int32	m_nFrameSamples;		// how many the emulator should make for this frame

	CPs2MixBuffer() : m_nFrameSamples(0), m_nSamples(0) {}
	virtual void GetFormat(Uint32 *puSampleRate, Uint32 *pnSampleBits, Uint32 *pnChannels);
	virtual Int32 GetOutputSamples() {return m_nFrameSamples;}
	virtual void OutputSamplesMono(Int16 *pSamples, Int32 nSamples);
	virtual void OutputSamplesStereo(Int16 *pLeft, Int16 *pRight, Int32 nSamples);

	// sends the frame's samples to the sound chip
	void Play();

private:
	Int32	m_nSamples;
	Int16	m_Samples[PS2SOUND_MAXFRAME * 2] _ALIGN(64);
};

void	Ps2SoundInit();
void	Ps2SoundShutdown();

// off: silence, and samples are dropped
void	Ps2SoundSetEnabled(Bool bEnabled);

// How many samples more (or fewer) than usual the next frame should have, so that the queue on the IOP
// neither runs empty nor full: the console's clock is not exactly the emulated one's
Int32	Ps2SoundAdjust();

#endif
