
#ifndef _SNGSU_H
#define _SNGSU_H

#include "sncoproc.h"

//
// Super FX (GSU) coprocessor
//

#define SNGSU_CACHE_SIZE	512
#define SNGSU_CACHE_LINES	(SNGSU_CACHE_SIZE / 16)

class SNGsu : public SNCoproc
{
public:
	SNGsu();

	// rom and game pak ram as seen by the GSU
	void	SetMemory(const Uint8 *pRom, Uint32 uRomBytes, Uint8 *pRam, Uint32 uRamBytes);

	virtual void	Reset();
	virtual Bool	IsIO(Uint32 uAddr);
	virtual Uint8	ReadIO(Uint32 uAddr);
	virtual void	WriteIO(Uint32 uAddr, Uint8 uData);
	virtual void	Run(Int32 nCycles);
	virtual Bool	GetIRQ() {return m_bIRQ && !(m_uCFGR & 0x80);}

	virtual Uint32	GetStateSize();
	virtual void	SaveState(Uint8 *pState);
	virtual void	RestoreState(const Uint8 *pState);

	Bool	IsRunning() const {return m_bGo;}

	// for a caller that has run it to its STOP ahead of time: until then
	Uint8	ReadIOBusy(Uint32 uAddr);
	void	ClearIRQ() {m_bIRQ = FALSE;}

	// after a Run call in which the GSU stopped: how many of that call's master
	// cycles must pass before a read of SFR sees it stopped (a read at offset x
	// from the start of the call sees GO clear exactly when x > this value)
	Int32	GetStopOffset() const {return m_iStopOffset;}

private:
	// memory
	Uint8	ReadBus(Uint32 uBank, Uint32 uAddr);
	Uint8	ReadRom(Uint32 uBank, Uint32 uAddr);
	Uint8	ReadRam(Uint32 uAddr) {return m_pRam ? m_pRam[uAddr & m_uRamMask] : 0;}
	void	WriteRam(Uint32 uAddr, Uint8 uData) {if (m_pRam) m_pRam[uAddr & m_uRamMask] = uData;}
	Uint16	ReadRamWord(Uint32 uAddr) {return (Uint16)(ReadRam(uAddr) | (ReadRam(uAddr ^ 1) << 8));}
	void	WriteRamWord(Uint32 uAddr, Uint16 uData) {WriteRam(uAddr, (Uint8)uData); WriteRam(uAddr ^ 1, (Uint8)(uData >> 8));}

	// instruction fetch: a code cache hit or a read from the program bank outside
	// the cache is inlined, everything else goes to FetchByteSlow
#if defined(__GNUC__)
	__attribute__((always_inline)) inline
#endif
	Uint8	FetchByte()
	{
		Uint16 uAddr = m_R[15];
		Uint32 uIndex = uAddr & (SNGSU_CACHE_SIZE - 1);
		if ((Uint16)(uAddr - m_uCBR) < SNGSU_CACHE_SIZE)
		{
			if (m_uCacheValid & (1u << (uIndex >> 4)))
			{
				m_R[15] = (Uint16)(uAddr + 1);
				m_nCycles += 1;
				return m_Cache[uIndex];
			}
		} else
		if (m_pFetch)
		{
			m_R[15] = (Uint16)(uAddr + 1);
			m_nCycles += m_nMemCycles;
			return m_pFetch[uAddr & m_uFetchMask];
		}
		return FetchByteSlow();
	}
	Uint8	FetchByteSlow();
	void	UpdateFetch();
	void	UpdatePlot();
	void	FetchPipe();
	void	Start();
	void	Stop();
	void	FlushCache(Uint16 uBase);

	// execution
	void	Step();
	void	SetReg(Uint32 iReg, Uint16 uValue);
	void	SetSZ(Uint16 uValue);
	void	EndOp();

	// bitmap
	Uint32	PixelRowAddr(Uint32 x, Uint32 y, Uint32 *pBpp);
	void	Plot();
	Uint8	ReadPixel();
	void	SetColor(Uint8 uData);

	// registers
	Uint16	m_R[16];
	Uint16	m_uJumpTarget;
	Bool	m_bJump;

	// flags
	Bool	m_bZ, m_bCY, m_bS, m_bOV;
	Bool	m_bGo;
	// prefix state, cleared after every instruction (kept together so that
	// clearing it is a single 32-bit store)
	Uint8	m_uAlt;			// bit 0 = ALT1, bit 1 = ALT2
	Bool	m_bB;
	Uint8	m_uSreg, m_uDreg;
	Bool	m_bIRQ;
	Uint8	m_uPad;

	Uint8	m_uPipe;			// prefetched opcode byte
	Uint8	m_uLatch;			// low byte latch for snes writes to R0-R15

	Uint8	m_uPBR, m_uROMBR, m_uRAMBR;
	Uint16	m_uCBR;
	Uint8	m_uSCBR, m_uSCMR, m_uCFGR, m_uCLSR, m_uBRAMR;
	Uint8	m_uCOLR, m_uPOR;
	Uint16	m_uRamAddr;			// last ram address used by a load (for SBK)

	Uint8	m_Cache[SNGSU_CACHE_SIZE];
	Uint32	m_uCacheValid;		// one bit per 16-byte line

	Int32	m_iBudget;			// master cycles available
	Int32	m_nCycles;			// gsu cycles used by the current instruction

	const Uint8	*m_pRom;
	Uint32		m_uRomBytes;
	Uint8		*m_pRam;
	Uint32		m_uRamMask;

	// derived from PBR, CLSR and the memory map (not saved; see UpdateFetch)
	const Uint8	*m_pFetch;		// program bank base, or NULL when it needs ReadBus
	Uint32		m_uFetchMask;
	Int32		m_nMemCycles;	// gsu cycles for a rom/ram access at the current clock

	// derived from SCBR, SCMR and POR (not saved; see UpdatePlot)
	Uint32		m_uPlotBase;
	Uint32		m_uPlotBpp;		// 2, 4 or 8
	Uint32		m_uPlotHeight;	// 0..3

	Int32		m_nStopCycles;	// m_nCycles when STOP ran (within the current Run call)
	Int32		m_iStopOffset;	// see GetStopOffset
};

#endif
