
//
// S-DD1 data decompression chip. See snsdd1.h.
//
// The decompressor follows the algorithm described in fullsnes: bit planes are
// coded with adaptive Golomb codes, with the probability state of each context
// (plane parity and the previously decoded bits of the plane) stepping through
// a fixed evolution table.
//
// The tables below are the contents of the chip as given in that document, not code: any decoder needs
// the same numbers. (The run table is 128 minus the index with its seven bits reversed.)
//

#include <string.h>
#include "types.h"
#include "snsdd1.h"

static const Uint8 _EvolutionCodeSize[33] =
{
	0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3,
	4, 4, 5, 5, 6, 6, 7, 7, 0, 1, 2, 3, 4, 5, 6, 7
};

static const Uint8 _EvolutionMpsNext[33] =
{
	25, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,15,16,17,
	18,19,20,21,22,23,24,24,26,27,28,29,30,31,32,24
};

static const Uint8 _EvolutionLpsNext[33] =
{
	25, 1, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,15,
	16,17,18,19,20,21,22,23, 1, 2, 4, 8,12,16,18,22
};

static const Uint8 _RunTable[128] =
{
	128, 64, 96, 32, 112, 48, 80, 16, 120, 56, 88, 24, 104, 40, 72, 8,
	124, 60, 92, 28, 108, 44, 76, 12, 116, 52, 84, 20, 100, 36, 68, 4,
	126, 62, 94, 30, 110, 46, 78, 14, 118, 54, 86, 22, 102, 38, 70, 6,
	122, 58, 90, 26, 106, 42, 74, 10, 114, 50, 82, 18,  98, 34, 66, 2,
	127, 63, 95, 31, 111, 47, 79, 15, 119, 55, 87, 23, 103, 39, 71, 7,
	123, 59, 91, 27, 107, 43, 75, 11, 115, 51, 83, 19,  99, 35, 67, 3,
	125, 61, 93, 29, 109, 45, 77, 13, 117, 53, 85, 21, 101, 37, 69, 5,
	121, 57, 89, 25, 105, 41, 73,  9, 113, 49, 81, 17,  97, 33, 65, 1
};

SNSdd1::SNSdd1()
{
	m_pRom = NULL;
	m_uRomBytes = 0;
	m_pCpu = NULL;
	Reset();
}

void SNSdd1::SetMemory(const Uint8 *pRom, Uint32 uRomBytes, SNCpuT *pCpu)
{
	m_pRom = pRom;
	m_uRomBytes = uRomBytes;
	m_pCpu = pCpu;
	Reset();
}

// the members from m_uEnable to m_uRaw (plain values, declared together)
Uint32 SNSdd1::GetStateSize()
{
	return (Uint32)((const Uint8 *)(&m_uRaw + 1) - (const Uint8 *)m_uEnable);
}

void SNSdd1::SaveState(Uint8 *pState)
{
	memcpy(pState, m_uEnable, GetStateSize());
}

void SNSdd1::RestoreState(const Uint8 *pState)
{
	memcpy(m_uEnable, pState, GetStateSize());
	if (m_iValidBits < 0) m_iValidBits = 0;
	else if (m_iValidBits > 32) m_iValidBits = 32;
	if (m_nPlanes != 0 && m_nPlanes != 2 && m_nPlanes != 4 && m_nPlanes != 8) m_nPlanes = 0;
	m_uPlane &= 7u;
	for (Uint32 i = 0; i < 32; i++)
	{
		if (m_uContextState[i] >= 33) m_uContextState[i] = 0;
		m_uContextMps[i] &= 1u;
	}
	MapBanks();
}

void SNSdd1::Reset()
{
	m_uEnable[0] = m_uEnable[1] = 0;
	m_uUnknown[0] = m_uUnknown[1] = 0;
	for (Uint32 i = 0; i < 4; i++)
	{
		m_uBank[i] = (Uint8)i;
	}
	MapBanks();

	// decompressor state until the first decompressing DMA
	m_uSrc = 0;
	m_uInput = 0;
	m_iValidBits = 0;
	m_nPlanes = 2;
	m_uHighContextBits = 0x01C0;
	m_uLowContextBits = 0x0001;
	memset(m_uBitCount, 0, sizeof(m_uBitCount));
	memset(m_uPrevBits, 0, sizeof(m_uPrevBits));
	memset(m_uContextState, 0, sizeof(m_uContextState));
	memset(m_uContextMps, 0, sizeof(m_uContextMps));
	m_uPlane = 0;
	m_uYLoc = 0;
	m_uRaw = 0;
}

// banks C0-FF: four 1 MB windows of the ROM, each mapped HiROM-style
void SNSdd1::MapBanks()
{
	if (!m_pCpu || !m_pRom || m_uRomBytes < 0x10000) return;

	for (Uint32 uBank = 0xC0; uBank <= 0xFF; uBank++)
	{
		Uint32 uBankIdx = m_uBank[(uBank >> 4) & 3] & 0x0F;
		// SHVC-LN3B-01 (Star Ocean): 4 MB mask ROM + 2 MB mask ROM; banks 6-7 mirror 4-5
		if (uBankIdx >= 4 && m_uRomBytes == 0x600000)
		{
			uBankIdx = 4 + (uBankIdx & 1);
		}
		Uint32 uOffset = uBankIdx * 0x100000 + (uBank & 0x0F) * 0x10000;
		uOffset %= m_uRomBytes;
		if (uOffset + 0x10000 > m_uRomBytes) uOffset = 0;
		SNCPUSetBank(m_pCpu, uBank << 16, 0x10000, (Uint8 *)m_pRom + uOffset, FALSE);
	}
}

Uint8 SNSdd1::ReadIO(Uint32 uAddr)
{
	switch (uAddr & 7)
	{
	case 0: return m_uEnable[0];
	case 1: return m_uEnable[1];
	case 2: return m_uUnknown[0];
	case 3: return m_uUnknown[1];
	default: return m_uBank[(uAddr & 7) - 4];
	}
}

void SNSdd1::WriteIO(Uint32 uAddr, Uint8 uData)
{
	switch (uAddr & 7)
	{
	case 0: m_uEnable[0] = uData; break;
	case 1: m_uEnable[1] = uData; break;
	case 2: m_uUnknown[0] = uData; break;
	case 3: m_uUnknown[1] = uData; break;
	default:
		if (m_uBank[(uAddr & 7) - 4] != uData)
		{
			m_uBank[(uAddr & 7) - 4] = uData;
			MapBanks();
		}
		break;
	}
}

// compressed data is read through the SNES memory map, so it follows the bank windows
Uint8 SNSdd1::ReadByte()
{
	Uint8 uData = m_pCpu ? SNCPURead8(m_pCpu, m_uSrc & 0xFFFFFF) : 0;
	m_uSrc++;
	return uData;
}

void SNSdd1::Begin(Uint32 uAddr)
{
	Uint32 uHeader;

	m_uSrc = uAddr;
	uHeader = ReadByte();

	switch (uHeader & 0xC0)
	{
	case 0x00: m_nPlanes = 2; break;
	case 0x40: m_nPlanes = 8; break;
	case 0x80: m_nPlanes = 4; break;
	default:   m_nPlanes = 0; break;
	}

	switch (uHeader & 0x30)
	{
	case 0x00: m_uHighContextBits = 0x01C0; m_uLowContextBits = 0x0001; break;
	case 0x10: m_uHighContextBits = 0x0180; m_uLowContextBits = 0x0001; break;
	case 0x20: m_uHighContextBits = 0x00C0; m_uLowContextBits = 0x0001; break;
	default:   m_uHighContextBits = 0x0180; m_uLowContextBits = 0x0003; break;
	}

	// the data bits start right after the 4 header bits
	m_uInput = ((uHeader << 11) | (ReadByte() << 3)) & 0xFFFF;
	m_iValidBits = 5;

	memset(m_uBitCount, 0, sizeof(m_uBitCount));
	memset(m_uPrevBits, 0, sizeof(m_uPrevBits));
	memset(m_uContextState, 0, sizeof(m_uContextState));
	memset(m_uContextMps, 0, sizeof(m_uContextMps));
	m_uPlane = 0;
	m_uYLoc = 0;
	m_uRaw = 0;
}

// one Golomb codeword: a run of 2^code_size most probable bits (flagged with 80h),
// or a shorter run that ends with the least probable bit
Uint8 SNSdd1::GetCodeword(Uint32 uCodeSize)
{
	Uint32 uRun;

	if (m_iValidBits == 0)
	{
		m_uInput |= ReadByte();
		m_iValidBits = 8;
	}
	m_uInput = (m_uInput << 1) & 0xFFFF;
	m_iValidBits--;

	if (!(m_uInput & 0x8000))
	{
		return (Uint8)(0x80 + (1 << uCodeSize));
	}

	uRun = ((m_uInput >> 8) & 0x7F) | (0x7F >> uCodeSize);
	m_uInput = (m_uInput << uCodeSize) & 0xFFFF;
	m_iValidBits -= uCodeSize;
	if (m_iValidBits < 0)
	{
		m_uInput |= (Uint32)ReadByte() << (-m_iValidBits);
		m_uInput &= 0xFFFF;
		m_iValidBits += 8;
	}
	return _RunTable[uRun];
}

Uint32 SNSdd1::GetProbBit(Uint32 uContext)
{
	Uint32 uState = m_uContextState[uContext];
	Uint32 uCodeSize = _EvolutionCodeSize[uState];
	Uint32 uBit;

	if ((m_uBitCount[uCodeSize] & 0x7F) == 0)
	{
		m_uBitCount[uCodeSize] = GetCodeword(uCodeSize);
	}

	uBit = m_uContextMps[uContext];
	m_uBitCount[uCodeSize]--;

	if (m_uBitCount[uCodeSize] == 0x00)
	{
		// least probable bit: the run ended
		m_uContextState[uContext] = _EvolutionLpsNext[uState];
		uBit ^= 1;
		if (uState < 2)
		{
			m_uContextMps[uContext] = (Uint8)uBit;
		}
	}
	else if (m_uBitCount[uCodeSize] == 0x80)
	{
		// a full run of most probable bits
		m_uContextState[uContext] = _EvolutionMpsNext[uState];
	}
	return uBit;
}

void SNSdd1::GetBit(Uint32 uPlane)
{
	Uint32 uPrev = m_uPrevBits[uPlane];
	Uint32 uContext = (uPlane & 1) << 4;
	Uint32 uBit;

	uContext |= (uPrev & m_uHighContextBits) >> 5;
	uContext |= uPrev & m_uLowContextBits;

	uBit = GetProbBit(uContext);
	m_uPrevBits[uPlane] = (Uint16)((uPrev << 1) + uBit);
	if (m_nPlanes == 0)
	{
		m_uRaw = (m_uRaw >> 1) + (uBit << 7);
	}
}

void SNSdd1::Decompress(Uint8 *pDest, Int32 nBytes)
{
	while (nBytes-- > 0)
	{
		if (m_nPlanes == 0)
		{
			// 8 planes, output a byte per pixel
			for (Uint32 uPlane = 0; uPlane < 8; uPlane++)
			{
				GetBit(uPlane);
			}
			*pDest++ = (Uint8)m_uRaw;
		}
		else if ((m_uPlane & 1) == 0)
		{
			// a row of a plane pair: decode both planes, output the first
			for (Uint32 i = 0; i < 8; i++)
			{
				GetBit(m_uPlane + 0);
				GetBit(m_uPlane + 1);
			}
			*pDest++ = (Uint8)m_uPrevBits[m_uPlane];
			m_uPlane++;
		}
		else
		{
			// then the second plane of the pair; after 8 rows move to the next pair
			*pDest++ = (Uint8)m_uPrevBits[m_uPlane];
			m_uPlane--;
			if (++m_uYLoc == 8)
			{
				m_uYLoc = 0;
				m_uPlane = (m_uPlane + 2) & (m_nPlanes - 1);
			}
		}
	}
}
