
#include "types.h"
#include "snspctimer.h"

//
//
//

void SNSpcTimerReset(SNSpcTimerT *pTimer, Uint32 uCyclesPerTick)
{
	pTimer->bEnabled		= FALSE;
	pTimer->uUpCounter		= 0;
	pTimer->uCompare		= 0;
	pTimer->uCyclesPerTick	= uCyclesPerTick;
	pTimer->iDivisor = pTimer->uCyclesPerTick * 0x100;
	pTimer->iCycleSync		= 0;
	pTimer->nElapsedCycles	= 0;
}


void SNSpcTimerSync(SNSpcTimerT *pTimer, Int32 nCycles)
{
	if (pTimer->bEnabled)
	{
		// unsigned subtraction, so that the counter can wrap; the result is signed, so that a
		// sync that is slightly behind the last one is not taken for four billion cycles
		Int32 iDelta = (Int32)((Uint32)nCycles - (Uint32)pTimer->iCycleSync);
		Int64 iElapsed = (Int64)pTimer->nElapsedCycles + iDelta;

		if (pTimer->iDivisor > 0 && iElapsed >= pTimer->iDivisor)
		{
			Int64 nCount = iElapsed / pTimer->iDivisor;
			iElapsed -= nCount * pTimer->iDivisor;
			pTimer->uUpCounter = (Uint8)(pTimer->uUpCounter + (Uint32)nCount);
		}
		pTimer->nElapsedCycles = (Int32)iElapsed;
	}


	// reset cycle sync time
	pTimer->iCycleSync = nCycles;
}

void SNSpcTimerSetEnable(SNSpcTimerT *pTimer, Int32 nCycles, Bool bEnable)
{
	if (bEnable!=pTimer->bEnabled)
	{
		SNSpcTimerSync(pTimer, nCycles);
		if (bEnable) 
		{
			// reset up counter
			pTimer->uUpCounter = 0;
		}
		pTimer->bEnabled = bEnable;
	}
}

void SNSpcTimerSetTimer(SNSpcTimerT *pTimer, Uint8 uValue)
{
	pTimer->uCompare = uValue;

	if (uValue!=0)
	{
		pTimer->iDivisor = pTimer->uCyclesPerTick * pTimer->uCompare;
	} else
	{
		pTimer->iDivisor = pTimer->uCyclesPerTick * 0x100;
	}
}

Uint8 SNSpcTimerGetCounter(SNSpcTimerT *pTimer, Int32 iCycle)
{
	Uint8 uUpCounter;

	SNSpcTimerSync(pTimer, iCycle);

	// get up counter
	uUpCounter = pTimer->uUpCounter;

	// reset up counter
	pTimer->uUpCounter = 0;

	// return
	return uUpCounter & 0xF;
}









