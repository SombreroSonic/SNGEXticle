//
// Game Boy sound.
//
// The channels are caught up whenever a register is written, or the sequencer steps. Each change
// of the output level is added to the output at its exact time, split between the two samples
// around it, so any output rate works and high notes do not alias much.
//

#include <string.h>
#include "types.h"
#include "gb.h"
#include "mixbuffer.h"

enum
{
	CH_PULSE1,
	CH_PULSE2,
	CH_WAVE,
	CH_NOISE,
};

// each channel has five registers, from NR10 on
#define CHREG(_chan, _reg)	(m_State.Io[GBREG_NR10 + (_chan) * 5 + (_reg)])

// bits that read as 1, from NR10 on
static const Uint8 _GbApu_ReadMask[GBREG_WAVE - GBREG_NR10] =
{
	0x80, 0x3F, 0x00, 0xFF, 0xBF,
	0xFF, 0x3F, 0x00, 0xFF, 0xBF,
	0x7F, 0xFF, 0x9F, 0xFF, 0xBF,
	0xFF, 0xFF, 0x00, 0x00, 0xBF,
	0x00, 0x00, 0x70,
	0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
};

// the pulse wave forms, one bit per step
static const Uint8 _GbApu_Duty[4] = {0x80, 0x81, 0xE1, 0x7E};

static inline Uint32 _PulseClocks(const GbChannelT &C) {return (2048 - C.uPeriod) * 4 * GB_DOT;}
static inline Uint32 _WaveClocks(const GbChannelT &C)  {return (2048 - C.uPeriod) * 2 * GB_DOT;}

static inline Uint32 _NoiseClocks(Uint32 uNr43)
{
	Uint32 uDivisor = (uNr43 & 7) ? (uNr43 & 7) * 16 : 8;
	return (uDivisor << (uNr43 >> 4)) * GB_DOT;
}

//
// output
//

// changes the output level by this much at this time
inline void GbSystem::ApuAdd(Int32 iTime, Int32 iLeft, Int32 iRight)
{
	if (iTime < 0) iTime = 0;
	Uint32 uPos  = (Uint32)(((Uint64)(Uint32)iTime * m_uSampleScale) >> 16);
	Uint32 uIdx  = uPos >> 8;
	Int32  iFrac = uPos & 0xFF;

	if (uIdx + 1 >= (Uint32)(sizeof(m_Delta[0]) / sizeof(m_Delta[0][0]))) return;
	m_Delta[0][uIdx]     += iLeft * (256 - iFrac);
	m_Delta[0][uIdx + 1] += iLeft * iFrac;
	m_Delta[1][uIdx]     += iRight * (256 - iFrac);
	m_Delta[1][uIdx + 1] += iRight * iFrac;
}

// works out the channel's output and passes on the change
void GbSystem::ApuOutput(Int32 iChan, Int32 iTime)
{
	GbChannelT &C = m_State.Apu.Chan[iChan];
	Uint32 uNr50 = m_State.Io[GBREG_NR50], uPan = m_State.Io[GBREG_NR51] >> iChan;
	Uint32 uDigital = 0;
	Int32 iLevel, iLeft, iRight;

	if (C.bOn)
	{
		switch (iChan)
		{
		case CH_PULSE1:
		case CH_PULSE2:
			// (the first step after the sound was turned on is silent)
			if (((_GbApu_Duty[CHREG(iChan, 1) >> 6] >> C.uStep) & 1) && !((m_State.Apu.uFresh >> iChan) & 1)) uDigital = C.uVolume;
			break;
		case CH_WAVE:
			{
				static const Uint8 _Shift[4] = {4, 0, 1, 2};
				uDigital = (C.uStep & 1) ? (m_State.Apu.uWaveByte & 15) : (m_State.Apu.uWaveByte >> 4);
				uDigital >>= _Shift[(CHREG(CH_WAVE, 2) >> 5) & 3];
			}
			break;
		case CH_NOISE:
			if (!(m_State.Apu.uLfsr & 1)) uDigital = C.uVolume;
			break;
		}
	}
	C.uDigital = (Uint8)uDigital;

	// the converter maps 0..15 to +1..-1; switched off, it gives 0
	iLevel = C.bDac ? 15 - 2 * (Int32)uDigital : 0;
	iLeft  = (uPan & 0x10) ? iLevel * (Int32)(((uNr50 >> 4) & 7) + 1) : 0;
	iRight = (uPan & 0x01) ? iLevel * (Int32)((uNr50 & 7) + 1) : 0;
	if (iLeft != C.iOut[0] || iRight != C.iOut[1])
	{
		ApuAdd(iTime, iLeft - C.iOut[0], iRight - C.iOut[1]);
		C.iOut[0] = iLeft;
		C.iOut[1] = iRight;
	}
}

// A channel with a tone that cannot be heard goes on without output: iLast is the time of its last
// step before iTime. Returns the number of steps
static inline Uint32 _SkipSteps(GbChannelT &C, Int32 iTime, Int32 iClocks, Int32 *piLast)
{
	Uint32 nSteps = (Uint32)(iTime - C.iNext) / (Uint32)iClocks + 1;
	*piLast  = C.iNext + (Int32)(nSteps - 1) * iClocks;
	C.iNext += (Int32)nSteps * iClocks;
	return nSteps;
}

// the periods from which on tones are above 14 kHz, with GBHACK_TONES
#define GBAPU_HIGHPULSE		2039
#define GBAPU_HIGHWAVE		2044

// computes the channels up to this time
void GbSystem::ApuSync(Int32 iTime)
{
	GbApuT &A = m_State.Apu;
	Int32 i;

	for (i = CH_PULSE1; i <= CH_PULSE2; i++)
	{
		GbChannelT &C = A.Chan[i];
		if (C.bOn && C.iNext <= iTime)
		{
			Uint32 uDuty = _GbApu_Duty[CHREG(i, 1) >> 6];
			Uint32 uLast = ((A.uFresh >> i) & 1) ? 0 : (uDuty >> C.uStep) & 1;
			A.uFresh &= ~(1 << i);
			if ((m_uHacks & GBHACK_TONES) && C.uPeriod >= GBAPU_HIGHPULSE)
			{
				Int32 iLast;
				C.uStep = (Uint8)((C.uStep + _SkipSteps(C, iTime, _PulseClocks(C), &iLast)) & 7);
				continue;
			}
			do
			{
				Uint32 uBit;
				C.uStep = (C.uStep + 1) & 7;
				uBit = (uDuty >> C.uStep) & 1;
				if (uBit != uLast)
				{
					ApuOutput(i, C.iNext);
					uLast = uBit;
				}
				C.iNext += _PulseClocks(C);
			} while (C.iNext <= iTime);
		}
	}

	{
		GbChannelT &C = A.Chan[CH_WAVE];
		if (C.bOn && C.iNext <= iTime)
		{
			Int32 iClocks = _WaveClocks(C);
			if ((m_uHacks & GBHACK_TONES) && C.uPeriod >= GBAPU_HIGHWAVE)
			{
				Int32 iLast;
				C.uStep = (Uint8)((C.uStep + _SkipSteps(C, iTime, iClocks, &iLast)) & 31);
				A.uWaveByte = m_State.Io[GBREG_WAVE + (C.uStep >> 1)];
				A.iWaveRead = iLast;
			} else
			do
			{
				C.uStep = (C.uStep + 1) & 31;
				A.uWaveByte = m_State.Io[GBREG_WAVE + (C.uStep >> 1)];
				A.iWaveRead = C.iNext;
				ApuOutput(CH_WAVE, C.iNext);
				C.iNext += iClocks;
			} while (C.iNext <= iTime);
		}
	}

	{
		GbChannelT &C = A.Chan[CH_NOISE];
		if (C.bOn && C.iNext <= iTime)
		{
			Uint32 uNr43 = CHREG(CH_NOISE, 3);
			Int32 iClocks = _NoiseClocks(uNr43);
			do
			{
				if (uNr43 < 0xE0)		// the slowest two settings give no clock at all
				{
					Uint32 uOld = A.uLfsr;
					Uint32 uBit = (uOld ^ (uOld >> 1)) & 1;
					Uint32 uNew = (uOld >> 1) | (uBit << 14);
					if (uNr43 & 8) uNew = (uNew & ~0x40) | (uBit << 6);
					A.uLfsr = (Uint16)uNew;
					if ((uOld ^ uNew) & 1) ApuOutput(CH_NOISE, C.iNext);
				}
				C.iNext += iClocks;
			} while (C.iNext <= iTime);
		}
	}

	A.iSync = iTime;
}

// makes samples of the frame's changes
void GbSystem::ApuEndFrame(Int32 iTime)
{
	GbApuT &A = m_State.Apu;
	Int32 n = m_nSamples, iSide, i;
	// the capacitor in the output lets constant levels through only briefly
	Int32 iCharge = n > 12 ? 12085 / n : 1000;

	ApuSync(iTime);

	for (iSide = 0; iSide < 2; iSide++)
	{
		Int32 *pDelta = m_Delta[iSide];
		Int16 *pOut   = m_Out[iSide];
		Int32 iLevel  = A.iLevel[iSide], iBias = A.iBias[iSide];
		Int32 iCarry0, iCarry1;

		for (i = 0; i < n; i++)
		{
			Int32 iSample;
			iLevel += pDelta[i];
			iSample = iLevel - (iBias >> 12);
			iBias  += iSample * iCharge;
			iSample = (iSample * 200) >> 10;
			if (iSample >  32767) iSample =  32767;
			if (iSample < -32768) iSample = -32768;
			pOut[i] = (Int16)iSample;
		}
		A.iLevel[iSide] = iLevel;
		A.iBias[iSide]  = iBias;

		// the second half of the last changes belongs to the next frame
		iCarry0 = pDelta[n];
		iCarry1 = pDelta[n + 1];
		memset(pDelta, 0, (n + 2) * sizeof(Int32));
		pDelta[0] = iCarry0;
		pDelta[1] = iCarry1;
	}
}

void GbSystem::ApuMix(CMixBuffer *pMixBuf)
{
	if (m_nSamples > 0) pMixBuf->OutputSamplesStereo(m_Out[0], m_Out[1], m_nSamples);
}

//
// the sequencer: length counters at 256 Hz, sweep at 128 Hz, envelopes at 64 Hz
//

void GbSystem::ApuStop(Int32 iChan, Int32 iTime)
{
	m_State.Apu.Chan[iChan].bOn = FALSE;
	ApuOutput(iChan, iTime);
}

void GbSystem::ApuClockLength(Int32 iChan, Int32 iTime)
{
	GbChannelT &C = m_State.Apu.Chan[iChan];
	if (C.bLength && C.uLength > 0)
	{
		C.uLength--;
		if (C.uLength == 0) ApuStop(iChan, iTime);
	}
}

// the sweep's next period; stops the channel if that is too high
Uint32 GbSystem::ApuSweep(Int32 iTime)
{
	GbApuT &A = m_State.Apu;
	Uint32 uNr10 = CHREG(CH_PULSE1, 0);
	Uint32 uStep = A.uSweepShadow >> (uNr10 & 7);
	Uint32 uNew;

	if (uNr10 & 8)
	{
		uNew = A.uSweepShadow - uStep;
		A.bSweepNegated = TRUE;
	} else
	{
		uNew = A.uSweepShadow + uStep;
	}
	if (uNew > 2047) ApuStop(CH_PULSE1, iTime);
	return uNew;
}

void GbSystem::ApuSequence(Int32 iTime)
{
	GbApuT &A = m_State.Apu;
	Uint32 uStep;
	Int32 i;

	if (!(m_State.Io[GBREG_NR52] & 0x80)) return;

	ApuSync(iTime);
	uStep = A.uSequence;
	A.uSequence = (Uint8)((uStep + 1) & 7);

	if (!(uStep & 1))
	{
		for (i = 0; i < 4; i++) ApuClockLength(i, iTime);
	}

	if ((uStep & 3) == 2 && --A.uSweepTimer == 0)
	{
		Uint32 uPace = (CHREG(CH_PULSE1, 0) >> 4) & 7;
		A.uSweepTimer = (Uint8)(uPace ? uPace : 8);
		if (A.bSweepOn && uPace)
		{
			Uint32 uNew = ApuSweep(iTime);
			if (uNew <= 2047 && (CHREG(CH_PULSE1, 0) & 7))
			{
				A.uSweepShadow = (Uint16)uNew;
				A.Chan[CH_PULSE1].uPeriod = (Uint16)uNew;
				ApuSweep(iTime);
			}
		}
	}

	if (uStep == 7)
	{
		for (i = 0; i < 4; i++)
		{
			GbChannelT &C = A.Chan[i];
			Uint32 uEnvelope = CHREG(i, 2);
			if (i == CH_WAVE || !C.bOn || --C.uEnvTimer != 0) continue;
			C.uEnvTimer = (Uint8)((uEnvelope & 7) ? (uEnvelope & 7) : 8);
			if (!(uEnvelope & 7) || !C.bEnvActive) continue;
			if ((uEnvelope & 8) && C.uVolume < 15) C.uVolume++;
			else if (!(uEnvelope & 8) && C.uVolume > 0) C.uVolume--;
			else C.bEnvActive = FALSE;
			ApuOutput(i, iTime);
		}
	}
}

//
// registers
//

void GbSystem::ApuTrigger(Int32 iChan, Int32 iTime)
{
	GbApuT &A = m_State.Apu;
	GbChannelT &C = A.Chan[iChan];
	Uint32 uEnvelope = CHREG(iChan, 2);
	Bool bWasOn = C.bOn;

	C.bOn = C.bDac;
	if (iChan != CH_WAVE)
	{
		C.uVolume    = (Uint8)(uEnvelope >> 4);
		C.uEnvTimer  = (Uint8)((uEnvelope & 7) ? (uEnvelope & 7) : 8);
		C.bEnvActive = TRUE;
		if (A.uSequence == 7) C.uEnvTimer++;
	}

	switch (iChan)
	{
	case CH_PULSE1:
		{
			Uint32 uNr10 = CHREG(CH_PULSE1, 0);
			A.uSweepShadow  = C.uPeriod;
			A.uSweepTimer   = (Uint8)((uNr10 & 0x70) ? (uNr10 >> 4) & 7 : 8);
			A.bSweepOn      = (uNr10 & 0x77) != 0;
			A.bSweepNegated = FALSE;
			if (uNr10 & 7) ApuSweep(iTime);
		}
		// fall through
	case CH_PULSE2:
		C.iNext = iTime + _PulseClocks(C) + (bWasOn ? 4 : 8) * GB_DOT;
		break;

	case CH_WAVE:
		if (bWasOn && !m_pCgb && C.iNext - iTime == 2 * GB_DOT)
		{
			// triggering it while it reads wave ram damages the start of the ram
			Uint8 *pWave = &m_State.Io[GBREG_WAVE];
			Uint32 uByte = ((C.uStep + 1) & 31) >> 1;
			if (uByte < 4) pWave[0] = pWave[uByte];
			else memcpy(pWave, pWave + (uByte & 12), 4);
		}
		C.uStep = 0;
		C.iNext = iTime + _WaveClocks(C) + 6 * GB_DOT;
		break;

	case CH_NOISE:
		A.uLfsr = 0x7FFF;
		C.iNext = iTime + _NoiseClocks(CHREG(CH_NOISE, 3)) + (bWasOn ? 8 : 4) * GB_DOT;
		break;

	default:
		return;
	}
	ApuOutput(iChan, iTime);
}

Uint8 GbSystem::ApuRead(Uint32 uReg)
{
	GbStateT &S = m_State;

	if (uReg >= GBREG_WAVE)
	{
		if (S.Apu.Chan[CH_WAVE].bOn)
		{
			// the channel owns the ram; the cpu sees the byte only while the channel reads it, but
			// always on a Color
			ApuSync(S.iNow);
			if (!m_pCgb && S.iNow - S.Apu.iWaveRead >= GB_DOT) return 0xFF;
			return S.Io[GBREG_WAVE + (S.Apu.Chan[CH_WAVE].uStep >> 1)];
		}
		return S.Io[uReg];
	}
	if (uReg == GBREG_NR52)
	{
		Uint32 uData = S.Io[GBREG_NR52] | 0x70, i;
		for (i = 0; i < 4; i++) if (S.Apu.Chan[i].bOn) uData |= 1 << i;
		return (Uint8)uData;
	}
	return S.Io[uReg] | _GbApu_ReadMask[uReg - GBREG_NR10];
}

void GbSystem::ApuWrite(Uint32 uReg, Uint8 uData)
{
	GbStateT &S = m_State;
	GbApuT &A = S.Apu;
	Int32 iNow = S.iNow, iChan, i;
	Uint8 uOld;

	ApuSync(iNow);

	if (uReg >= GBREG_WAVE)
	{
		if (A.Chan[CH_WAVE].bOn)
		{
			if (!m_pCgb && iNow - A.iWaveRead >= GB_DOT) return;
			uReg = GBREG_WAVE + (A.Chan[CH_WAVE].uStep >> 1);
		}
		S.Io[uReg] = uData;
		return;
	}

	if (uReg == GBREG_NR52)
	{
		if (!(uData & 0x80) && (S.Io[GBREG_NR52] & 0x80))
		{
			// off: everything is cleared but wave ram, and the length counters (not on a Color)
			memset(&S.Io[GBREG_NR10], 0, GBREG_NR52 - GBREG_NR10);
			for (i = 0; i < 4; i++)
			{
				GbChannelT &C = A.Chan[i];
				C.bOn = C.bDac = C.bLength = FALSE;
				C.uPeriod = 0;
				C.uVolume = 0;
				if (m_pCgb) C.uLength = 0;
				ApuOutput(i, iNow);
			}
		} else
		if ((uData & 0x80) && !(S.Io[GBREG_NR52] & 0x80))
		{
			A.uSequence = 0;
			A.uWaveByte = 0;
			A.uFresh    = 3;
			for (i = 0; i < 4; i++) A.Chan[i].uStep = 0;
		}
		S.Io[GBREG_NR52] = uData & 0x80;
		return;
	}

	if (uReg > GBREG_NR52) return;
	iChan = (uReg - GBREG_NR10) / 5;

	if (!(S.Io[GBREG_NR52] & 0x80))
	{
		// while off, only the length counters can be written, and nothing on a Color
		if (m_pCgb || uReg >= GBREG_NR50 || (uReg - GBREG_NR10) % 5 != 1) return;
		if (iChan == CH_WAVE) A.Chan[iChan].uLength = 256 - uData;
		else A.Chan[iChan].uLength = 64 - (uData & 63);
		return;
	}

	uOld = S.Io[uReg];
	S.Io[uReg] = uData;
	if (uReg >= GBREG_NR50)
	{
		for (i = 0; i < 4; i++) ApuOutput(i, iNow);
		return;
	}

	if (iChan > CH_NOISE) return;
	GbChannelT &C = A.Chan[iChan];
	switch ((uReg - GBREG_NR10) % 5)
	{
	case 0:
		if (iChan == CH_PULSE1)
		{
			// switching from down to up after a down step was computed stops the channel
			if ((uOld & 8) && !(uData & 8) && A.bSweepNegated) ApuStop(iChan, iNow);
		} else
		if (iChan == CH_WAVE)
		{
			C.bDac = (uData & 0x80) != 0;
			if (!C.bDac) C.bOn = FALSE;
			ApuOutput(iChan, iNow);
		}
		break;

	case 1:
		if (iChan == CH_WAVE) C.uLength = 256 - uData;
		else C.uLength = 64 - (uData & 63);
		ApuOutput(iChan, iNow);
		break;

	case 2:
		if (iChan != CH_WAVE)
		{
			if (C.bOn)
			{
				// writing the envelope of a playing channel moves its volume
				if (!(uOld & 7) && C.bEnvActive) C.uVolume++;
				else if (!(uOld & 8)) C.uVolume += 2;
				if ((uOld ^ uData) & 8) C.uVolume = 16 - C.uVolume;
				C.uVolume &= 15;
			}
			C.bDac = (uData & 0xF8) != 0;
			if (!C.bDac) C.bOn = FALSE;
		}
		ApuOutput(iChan, iNow);
		break;

	case 3:
		if (iChan != CH_NOISE) C.uPeriod = (C.uPeriod & 0x700) | uData;
		break;

	case 4:
		{
			// the next sequencer step does not clock the length counters: enabling a counter
			// now clocks it once
			Bool bExtra = (A.uSequence & 1) != 0;
			Bool bWasEnabled = C.bLength;

			if (iChan != CH_NOISE) C.uPeriod = (C.uPeriod & 0xFF) | ((uData & 7) << 8);
			C.bLength = (uData & 0x40) != 0;
			if (bExtra && !bWasEnabled && C.bLength && C.uLength > 0)
			{
				C.uLength--;
				if (C.uLength == 0 && !(uData & 0x80)) ApuStop(iChan, iNow);
			}
			if (uData & 0x80)
			{
				if (C.uLength == 0)
				{
					C.uLength = (iChan == CH_WAVE) ? 256 : 64;
					if (bExtra && C.bLength) C.uLength--;
				}
				ApuTrigger(iChan, iNow);
			}
		}
		break;
	}
}

// the state after the boot rom's chime
void GbSystem::ApuReset()
{
	static const Uint8 _Regs[GBREG_NR52 - GBREG_NR10] =
	{
		0x80, 0xBF, 0xF3, 0xFF, 0xBF,
		0xFF, 0x3F, 0x00, 0xFF, 0xBF,
		0x7F, 0xFF, 0x9F, 0xFF, 0xBF,
		0xFF, 0xFF, 0x00, 0x00, 0xBF,
		0x77, 0xF3,
	};
	GbStateT &S = m_State;
	GbApuT &A = S.Apu;
	Int32 i;

	memset(&A, 0, sizeof(A));
	memset(m_Delta, 0, sizeof(m_Delta));
	memcpy(&S.Io[GBREG_NR10], _Regs, sizeof(_Regs));
	S.Io[GBREG_NR52] = 0x80;
	for (i = 0; i < 4; i++) A.Chan[i].uEnvTimer = 8;
	A.uSweepTimer = 8;
	A.uLfsr = 0x7FFF;
	A.Chan[CH_PULSE1].bOn  = !m_pSgb;		// (the sound of the start-up; none on a Super Game Boy)
	A.Chan[CH_PULSE1].bDac = TRUE;
	A.Chan[CH_PULSE1].uPeriod = 0x7C1;
	A.Chan[CH_PULSE1].iNext = _PulseClocks(A.Chan[CH_PULSE1]);
	A.iWaveRead = -GB_FRAMECLOCKS;

	// start with the output capacitors charged, so that there is no pop
	for (i = 0; i < 4; i++) ApuOutput(i, 0);
	for (i = 0; i < 2; i++)
	{
		A.iLevel[i] = m_Delta[i][0];
		A.iBias[i]  = A.iLevel[i] << 12;
	}
	memset(m_Delta, 0, sizeof(m_Delta));
}
