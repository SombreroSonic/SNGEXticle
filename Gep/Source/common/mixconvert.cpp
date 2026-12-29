
#include <stdlib.h>
#include "types.h"
#include "mixconvert.h"

CMixConvert::CMixConvert()
{
	m_pOutput = NULL;
	m_nSampleRate = 0;
	m_nOutSampleRate = 0;
	m_nSampleBits = 0;
	m_nChannels = 0;
	m_nOutSamples = 0;
	m_iPrevSample[0] = 0;
	m_iPrevSample[1] = 0;
	m_iPhase[0] = 0;
	m_iPhase[1] = 0;
}
void CMixConvert::SetOutput(CMixBuffer *pOutput)
{
	m_pOutput = pOutput;
	if (m_pOutput)
		m_pOutput->GetFormat(&m_nOutSampleRate, &m_nSampleBits, &m_nChannels);
}

void CMixConvert::SetSampleRate(Uint32 nSampleRate)
{
	m_nSampleRate = nSampleRate;
}

void CMixConvert::GetFormat(Uint32 *puSampleRate, Uint32 *pnSampleBits, Uint32 *pnChannels)
{
	*puSampleRate = m_nSampleRate;
	*pnSampleBits = m_nSampleBits;
	*pnChannels   = m_nChannels;
}

Int32 CMixConvert::GetOutputSamples()
{
	if (!m_pOutput || m_nOutSampleRate == 0) return 0;

	// get number of samples desired by output
	m_nOutSamples = m_pOutput->GetOutputSamples();

	// calculate number of samples needed to be input
	return (Int32)(((Uint64)(Uint32)m_nOutSamples * m_nSampleRate) / m_nOutSampleRate);
}

void CMixConvert::OutputSamplesMono(Int16 *pSamples, Int32 nSamples)
{
	if (!pSamples || nSamples <= 0 || !m_pOutput) return;
	OutputSamplesStereo(pSamples, pSamples, nSamples);
}

static Int32 Filter(Int16 *pOut, Int16 **ppIn, Int32 nInSamples, Int32 nOutSamples, Int32 iPhase, Int32 iPhaseInc, Int32 *pPrevSample)
{
	Int16 *pIn = *ppIn;
	Int16 *pInEnd = pIn + nInSamples;
	Int32 iSample0 = *pPrevSample;
	Int32 iSample1 = (pIn < pInEnd) ? *pIn : iSample0;

	while (nOutSamples > 0)
	{
		Int32 iSample = iSample0 + (((iSample1 - iSample0) * iPhase) >> 16);
		if (iSample > 32767) iSample = 32767;
		else if (iSample < -32768) iSample = -32768;

		*pOut++ = (Int16)iSample;
		nOutSamples--;

		iPhase += iPhaseInc;
		while (iPhase >= 0x10000)
		{
			iSample0 = iSample1;
			if (pIn < pInEnd) pIn++;
			iSample1 = (pIn < pInEnd) ? *pIn : iSample0;
			iPhase -= 0x10000;
		}
	}

	*ppIn = pIn;
	*pPrevSample = iSample0;
	return iPhase;
}

#define MIXCONVERT_MAXSAMPLES (800 * 8)

void CMixConvert::OutputSamplesStereo(Int16 *pLeftSamples, Int16 *pRightSamples, Int32 nSamples)
{
	Int16 Buffer[2][MIXCONVERT_MAXSAMPLES];
	Int32 iPhaseInc;
	Int32 nOutSamples;
	Int16 *pInL = pLeftSamples;
	Int16 *pInR = pRightSamples;
	Int16 *pInLEnd = pLeftSamples + nSamples;
	Int16 *pInREnd = pRightSamples + nSamples;

	if (!m_pOutput || !pLeftSamples || !pRightSamples || nSamples <= 0 ||
	    m_nSampleRate == 0 || m_nOutSampleRate == 0)
		return;

	nOutSamples = (Int32)(((Uint64)(Uint32)nSamples * m_nOutSampleRate) / m_nSampleRate);

	// determine phase increment using 64-bit intermediate
	iPhaseInc = (Int32)(((Uint64)m_nSampleRate << 16) / m_nOutSampleRate);

	m_iPhase[0] &= 0xFFFF;
	m_iPhase[1] &= 0xFFFF;

	// convert nSamples -> nOutSamples
	while (nOutSamples > 0)
	{
		Int32 nOutBlockSamples = nOutSamples;
		if (nOutBlockSamples > MIXCONVERT_MAXSAMPLES) nOutBlockSamples = MIXCONVERT_MAXSAMPLES;

		m_iPhase[0] = Filter(Buffer[0], &pInL, (Int32)(pInLEnd - pInL), nOutBlockSamples, m_iPhase[0], iPhaseInc, &m_iPrevSample[0]);
		m_iPhase[1] = Filter(Buffer[1], &pInR, (Int32)(pInREnd - pInR), nOutBlockSamples, m_iPhase[1], iPhaseInc, &m_iPrevSample[1]);

		m_pOutput->OutputSamplesStereo(Buffer[0], Buffer[1], nOutBlockSamples);

		nOutSamples -= nOutBlockSamples;
	}
}


