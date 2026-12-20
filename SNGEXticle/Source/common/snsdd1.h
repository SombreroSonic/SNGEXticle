
#ifndef _SNSDD1_H
#define _SNSDD1_H

extern "C" {
#include "sncpu.h"
}

//
// S-DD1 data decompression chip (Star Ocean, Street Fighter Alpha 2).
//
// Written from the public hardware documentation (fullsnes). The chip maps
// four 1 MB windows of the ROM to banks C0-FF, and decompresses data on the
// fly for the DMA channels the game selects: such a DMA reads compressed data
// from its source address and transfers the decompressed bytes.
//

class SNSdd1
{
public:
	SNSdd1();

	void	SetMemory(const Uint8 *pRom, Uint32 uRomBytes, SNCpuT *pCpu);
	void	Reset();

	// save states: the registers and the decompressor
	Uint32	GetStateSize();
	void	SaveState(Uint8 *pState);
	void	RestoreState(const Uint8 *pState);

	// I/O ports 4800-4807
	Bool	IsIO(Uint32 uAddr) const	{return (uAddr & 0xFFF8) == 0x4800;}
	Uint8	ReadIO(Uint32 uAddr);
	void	WriteIO(Uint32 uAddr, Uint8 uData);

	// true if a DMA on this channel returns decompressed data
	Bool	IsDecompressing(Uint32 uChan) const	{return ((m_uEnable[0] & m_uEnable[1]) >> uChan) & 1;}

	// start decompressing at the 24-bit source address
	void	Begin(Uint32 uAddr);
	void	Decompress(Uint8 *pDest, Int32 nBytes);
	// the DMA on this channel has finished
	void	End(Uint32 uChan)			{m_uEnable[1] &= ~(1 << uChan);}

private:
	void	MapBanks();
	Uint8	ReadByte();
	Uint8	GetCodeword(Uint32 uCodeSize);
	Uint32	GetProbBit(Uint32 uContext);
	void	GetBit(Uint32 uPlane);

	const Uint8	*m_pRom;
	Uint32		m_uRomBytes;
	SNCpuT		*m_pCpu;

	Uint8		m_uEnable[2];		// 4800 (kept), 4801 (cleared after the DMA)
	Uint8		m_uUnknown[2];		// 4802-4803
	Uint8		m_uBank[4];			// 4804-4807: 1 MB ROM window for C0, D0, E0, F0

	// decompressor state
	Uint32		m_uSrc;				// next source address
	Uint32		m_uInput;			// 16-bit input shift register
	Int32		m_iValidBits;
	Uint32		m_nPlanes;			// 2, 4, 8, or 0 for 8 planes stored as whole bytes
	Uint32		m_uHighContextBits;
	Uint32		m_uLowContextBits;
	Uint8		m_uBitCount[8];
	Uint16		m_uPrevBits[8];
	Uint8		m_uContextState[32];
	Uint8		m_uContextMps[32];
	Uint32		m_uPlane;
	Uint32		m_uYLoc;
	Uint32		m_uRaw;
};

#endif
