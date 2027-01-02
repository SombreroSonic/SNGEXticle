
//
// Super FX (GSU) coprocessor
//
// Original implementation written from public descriptions of the chip's
// registers and instruction set.
//
// Pipeline model: before an instruction executes, the opcode byte has
// already been fetched and R15 holds the address of the next byte. Operand
// bytes are fetched from R15. After the instruction, the next opcode byte is
// fetched from R15 even when the instruction jumped; the jump target only
// takes effect after that fetch. This gives the one-byte delay slot that
// follows every GSU jump and branch.
//

#include <string.h>
#include "types.h"
#include "sngsu.h"

// GSU cycles to fetch one byte from rom/ram (10.7MHz / 21.4MHz clock)
#define SNGSU_MEMCYCLES_SLOW	3
#define SNGSU_MEMCYCLES_FAST	5

// m_nCycles value that ends the Run loop after STOP
#define SNGSU_CYCLES_STOPPED	0x40000000

SNGsu::SNGsu()
{
	m_pRom = NULL;
	m_uRomBytes = 0;
	m_pRam = NULL;
	m_uRamMask = 0;
	Reset();
}

void SNGsu::SetMemory(const Uint8 *pRom, Uint32 uRomBytes, Uint8 *pRam, Uint32 uRamBytes)
{
	m_pRom      = pRom;
	m_uRomBytes = uRomBytes;
	m_pRam      = pRam;

	// ram size is a power of two (mirrored)
	Uint32 uSize = 1;
	while (uSize < uRamBytes) uSize <<= 1;
	m_uRamMask = uSize - 1;
	UpdateFetch();
}

// save states: the members from m_R to m_nCycles (plain values, declared together)
Uint32 SNGsu::GetStateSize()
{
	return (Uint32)((const Uint8 *)(&m_nCycles + 1) - (const Uint8 *)m_R);
}

void SNGsu::SaveState(Uint8 *pState)
{
	memcpy(pState, m_R, GetStateSize());
}

void SNGsu::RestoreState(const Uint8 *pState)
{
	memcpy(m_R, pState, GetStateSize());
	m_uAlt &= 3u;
	m_uSreg &= 0x0Fu;
	m_uDreg &= 0x0Fu;
	UpdateFetch();
	UpdatePlot();
}

void SNGsu::Reset()
{
	memset(m_R, 0, sizeof(m_R));
	m_uJumpTarget = 0;
	m_bJump = FALSE;
	m_bZ = m_bCY = m_bS = m_bOV = FALSE;
	m_bGo = FALSE;
	m_uAlt = m_uPad = 0;
	m_bB = FALSE;
	m_bIRQ = FALSE;
	m_uSreg = m_uDreg = 0;
	m_uPipe = 0x01;
	m_uLatch = 0;
	m_uPBR = m_uROMBR = m_uRAMBR = 0;
	m_uCBR = 0;
	m_uSCBR = m_uSCMR = m_uCFGR = m_uCLSR = m_uBRAMR = 0;
	m_uCOLR = m_uPOR = 0;
	m_uRamAddr = 0;
	memset(m_Cache, 0, sizeof(m_Cache));
	m_uCacheValid = 0;
	m_iBudget = 0;
	m_nCycles = 0;
	m_nStopCycles = 0;
	m_iStopOffset = 0;
	UpdateFetch();
	UpdatePlot();
}

//
// memory
//

Uint8 SNGsu::ReadRom(Uint32 uBank, Uint32 uAddr)
{
	Uint32 uOffset;

	if (m_uRomBytes == 0) return 0;

	if (uBank < 0x40)
	{
		// lorom: 32k per bank (the lower half mirrors the upper half)
		uOffset = ((uBank & 0x3F) << 15) | (uAddr & 0x7FFF);
	} else
	{
		// hirom: linear 64k banks
		uOffset = ((uBank & 0x1F) << 16) | (uAddr & 0xFFFF);
	}

	if (uOffset >= m_uRomBytes) uOffset %= m_uRomBytes;
	return m_pRom[uOffset];
}

Uint8 SNGsu::ReadBus(Uint32 uBank, Uint32 uAddr)
{
	uBank &= 0x7F;
	if (uBank < 0x60)
	{
		return ReadRom(uBank, uAddr);
	}
	if (uBank >= 0x70)
	{
		return ReadRam(((uBank & 1) << 16) | (uAddr & 0xFFFF));
	}
	return 0;
}

//
// instruction fetch (through the code cache)
//

void SNGsu::FlushCache(Uint16 uBase)
{
	m_uCBR = uBase & 0xFFF0;
	m_uCacheValid = 0;
}

// works out a direct pointer for program fetches outside the cache: the same
// mapping as ReadBus, for a program bank that lies wholly in rom or ram
void SNGsu::UpdateFetch()
{
	Uint32 uBank = m_uPBR & 0x7F;

	m_nMemCycles = (m_uCLSR & 1) ? SNGSU_MEMCYCLES_FAST : SNGSU_MEMCYCLES_SLOW;
	m_pFetch = NULL;
	m_uFetchMask = 0;

	if (uBank < 0x60)
	{
		Uint32 uBase, uSpan;
		if (uBank < 0x40)
		{
			uBase = (uBank & 0x3F) << 15;
			uSpan = 0x8000;
		} else
		{
			uBase = (uBank & 0x1F) << 16;
			uSpan = 0x10000;
		}
		if (m_pRom && uBase + uSpan <= m_uRomBytes)
		{
			m_pFetch = m_pRom + uBase;
			m_uFetchMask = uSpan - 1;
		}
	} else
	if (uBank >= 0x70 && m_pRam)
	{
		m_pFetch = m_pRam + (((uBank & 1) << 16) & m_uRamMask);
		m_uFetchMask = m_uRamMask & 0xFFFF;
	}
}

Uint8 SNGsu::FetchByteSlow()
{
	Uint16 uAddr = m_R[15];
	Uint8 uData;
	Uint32 uOffset = (Uint16)(uAddr - m_uCBR);

	m_R[15] = (Uint16)(uAddr + 1);

	if (uOffset < SNGSU_CACHE_SIZE)
	{
		Uint32 uIndex = uAddr & (SNGSU_CACHE_SIZE - 1);
		Uint32 uLine  = uIndex >> 4;

		if (m_uCacheValid & (1u << uLine))
		{
			m_nCycles += 1;
			return m_Cache[uIndex];
		}

		// load the whole line
		Uint16 uLineAddr = (Uint16)(uAddr & 0xFFF0);
		Uint32 uLineIndex = uIndex & ~15u;
		if (m_pFetch && m_uFetchMask >= 15)
		{
			// a line never crosses the end of the (16-byte aligned) mirror
			memcpy(&m_Cache[uLineIndex], m_pFetch + (uLineAddr & m_uFetchMask), 16);
		} else
		{
			for (Uint32 i = 0; i < 16; i++)
			{
				m_Cache[uLineIndex + i] = ReadBus(m_uPBR, (Uint16)(uLineAddr + i));
			}
		}
		m_uCacheValid |= 1u << uLine;
		uData = m_Cache[uIndex];
	} else
	{
		uData = ReadBus(m_uPBR, uAddr);
	}

	m_nCycles += m_nMemCycles;
	return uData;
}

void SNGsu::FetchPipe()
{
	m_uPipe = FetchByte();
}

void SNGsu::Start()
{
	m_bGo = TRUE;
	m_uAlt = 0;
	m_bB = FALSE;
	m_uSreg = m_uDreg = 0;
	m_bJump = FALSE;
	FetchPipe();
}

void SNGsu::Stop()
{
	m_bGo = FALSE;
	m_bIRQ = TRUE;
}

//
// registers and flags
//

void SNGsu::SetReg(Uint32 iReg, Uint16 uValue)
{
	if (iReg == 15)
	{
		m_uJumpTarget = uValue;
		m_bJump = TRUE;
	} else
	{
		m_R[iReg] = uValue;
	}
}

void SNGsu::SetSZ(Uint16 uValue)
{
	m_bS = (uValue & 0x8000) != 0;
	m_bZ = (uValue == 0);
}

void SNGsu::EndOp()
{
	m_uAlt = 0;
	m_bB = FALSE;
	m_uSreg = m_uDreg = 0;
}

//
// bitmap
//

void SNGsu::UpdatePlot()
{
	switch (m_uSCMR & 3)
	{
	case 0:  m_uPlotBpp = 2; break;
	case 3:  m_uPlotBpp = 8; break;
	default: m_uPlotBpp = 4; break;
	}
	m_uPlotHeight = ((m_uSCMR >> 2) & 1) | ((m_uSCMR >> 4) & 2);
	if (m_uPOR & 0x10) m_uPlotHeight = 3;
	m_uPlotBase = (Uint32)m_uSCBR << 10;
}

// returns the ram address of the plane 0/1 byte pair for the row containing pixel x,y
Uint32 SNGsu::PixelRowAddr(Uint32 x, Uint32 y, Uint32 *pBpp)
{
	Uint32 uBpp = m_uPlotBpp;
	Uint32 uTile;

	*pBpp = uBpp;

	switch (m_uPlotHeight)
	{
	case 0:  uTile = ((x >> 3) << 4) + (y >> 3); break;
	case 1:  uTile = (x >> 3) * 0x14 + (y >> 3); break;
	case 2:  uTile = (x >> 3) * 0x18 + (y >> 3); break;
	default: uTile = ((y & 0x80) << 2) + ((x & 0x80) << 1) + ((y & 0x78) << 1) + ((x >> 3) & 0xF); break;
	}

	return m_uPlotBase + uTile * (uBpp << 3) + ((y & 7) << 1);
}

void SNGsu::Plot()
{
	Uint32 x = m_R[1] & 0xFF;
	Uint32 y = m_R[2] & 0xFF;
	Uint32 uBpp = m_uPlotBpp;
	Uint32 uColor = m_uCOLR;
	Uint32 uTest;

	m_R[1]++;
	m_nCycles += 1;

	if (uBpp != 8)
	{
		// dither: odd pixels use the high nibble
		if ((m_uPOR & 0x02) && ((x ^ y) & 1)) uColor >>= 4;
		uColor &= (uBpp == 2) ? 0x03 : 0x0F;
		uTest = uColor;
	} else
	{
		uTest = (m_uPOR & 0x08) ? (uColor & 0x0F) : uColor;
	}

	// transparent: color 0 is not plotted
	if (!(m_uPOR & 0x01) && uTest == 0)
	{
		return;
	}

	if (!m_pRam) return;

	Uint32 uTile;
	switch (m_uPlotHeight)
	{
	case 0:  uTile = ((x >> 3) << 4) + (y >> 3); break;
	case 1:  uTile = (x >> 3) * 0x14 + (y >> 3); break;
	case 2:  uTile = (x >> 3) * 0x18 + (y >> 3); break;
	default: uTile = ((y & 0x80) << 2) + ((x & 0x80) << 1) + ((y & 0x78) << 1) + ((x >> 3) & 0xF); break;
	}

	Uint32 uAddr = (m_uPlotBase + uTile * (uBpp << 3) + ((y & 7) << 1)) & m_uRamMask;
	Uint8 uBit = (Uint8)(0x80u >> (x & 7));
	Uint8 uInv = (Uint8)~uBit;

	if (m_uRamMask >= 0x3F)
	{
		Uint8 *p = m_pRam + uAddr;
		if (uBpp == 4)
		{
			p[0x00] = (Uint8)((p[0x00] & uInv) | ((uColor & 0x01) ? uBit : 0));
			p[0x01] = (Uint8)((p[0x01] & uInv) | ((uColor & 0x02) ? uBit : 0));
			p[0x10] = (Uint8)((p[0x10] & uInv) | ((uColor & 0x04) ? uBit : 0));
			p[0x11] = (Uint8)((p[0x11] & uInv) | ((uColor & 0x08) ? uBit : 0));
		} else
		if (uBpp == 8)
		{
			p[0x00] = (Uint8)((p[0x00] & uInv) | ((uColor & 0x01) ? uBit : 0));
			p[0x01] = (Uint8)((p[0x01] & uInv) | ((uColor & 0x02) ? uBit : 0));
			p[0x10] = (Uint8)((p[0x10] & uInv) | ((uColor & 0x04) ? uBit : 0));
			p[0x11] = (Uint8)((p[0x11] & uInv) | ((uColor & 0x08) ? uBit : 0));
			p[0x20] = (Uint8)((p[0x20] & uInv) | ((uColor & 0x10) ? uBit : 0));
			p[0x21] = (Uint8)((p[0x21] & uInv) | ((uColor & 0x20) ? uBit : 0));
			p[0x30] = (Uint8)((p[0x30] & uInv) | ((uColor & 0x40) ? uBit : 0));
			p[0x31] = (Uint8)((p[0x31] & uInv) | ((uColor & 0x80) ? uBit : 0));
		} else
		{
			p[0x00] = (Uint8)((p[0x00] & uInv) | ((uColor & 0x01) ? uBit : 0));
			p[0x01] = (Uint8)((p[0x01] & uInv) | ((uColor & 0x02) ? uBit : 0));
		}
		return;
	}

	for (Uint32 uPlane = 0; uPlane < uBpp; uPlane++)
	{
		Uint32 uByteAddr = uAddr + (uPlane >> 1) * 0x10 + (uPlane & 1);
		Uint8 uByte = ReadRam(uByteAddr);
		WriteRam(uByteAddr, (Uint8)((uByte & uInv) | ((uColor & (1u << uPlane)) ? uBit : 0)));
	}
}

Uint8 SNGsu::ReadPixel()
{
	Uint32 x = m_R[1] & 0xFF;
	Uint32 y = m_R[2] & 0xFF;
	Uint32 uBpp;
	Uint32 uAddr = PixelRowAddr(x, y, &uBpp);
	Uint32 uBit = 0x80 >> (x & 7);
	Uint32 uColor = 0;

	for (Uint32 uPlane = 0; uPlane < uBpp; uPlane++)
	{
		if (ReadRam(uAddr + (uPlane >> 1) * 0x10 + (uPlane & 1)) & uBit)
			uColor |= 1u << uPlane;
	}
	m_nCycles += 20;
	return (Uint8)uColor;
}

void SNGsu::SetColor(Uint8 uData)
{
	if (m_uPOR & 0x04)
	{
		// high nibble: replace the low nibble with the high nibble
		uData = (Uint8)((uData & 0xF0) | (uData >> 4));
	}
	if (m_uPOR & 0x08)
	{
		// freeze high: only the low nibble changes
		m_uCOLR = (Uint8)((m_uCOLR & 0xF0) | (uData & 0x0F));
	} else
	{
		m_uCOLR = uData;
	}
}

//
// execution
//

#if defined(__GNUC__) || defined(__clang__)
#define SNGSU_LIKELY(x)   __builtin_expect(!!(x), 1)
#define SNGSU_UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
#define SNGSU_LIKELY(x)   (x)
#define SNGSU_UNLIKELY(x) (x)
#endif

static inline Uint32 _GsuTileIndex(Uint32 uPlotHeight, Uint32 x, Uint32 y)
{
	switch (uPlotHeight)
	{
	case 0:  return ((x & 0xF8u) << 1) + (y >> 3);
	case 1:  return ((x & 0xF8u) << 1) + ((x & 0xF8u) >> 1) + (y >> 3);
	case 2:  return ((x & 0xF8u) << 1) + (x & 0xF8u) + (y >> 3);
	default: return ((y & 0x80u) << 2) + ((x & 0x80u) << 1) + ((y & 0x78u) << 1) + ((x >> 3) & 0x0Fu);
	}
}

void SNGsu::Run(Int32 nCyclesBudget)
{
	if (!m_bGo)
	{
		m_iBudget = 0;
		return;
	}

	Int32 iCarry = m_iBudget;		// budget left over from the previous call
	m_iBudget += nCyclesBudget;

	Int32 iClockShift = (m_uCLSR & 1) ? 0 : 1;	// master clocks per gsu cycle: 2 at 10.7MHz

	if (m_iBudget <= 0) return;

	// m_nCycles counts gsu cycles across the whole slice; stop once they cover the
	// budget (rounded up to a whole gsu cycle). Every instruction that leaves the
	// gsu running fetches the next opcode, so each one adds at least one cycle.
	Int32 nTarget = (m_iBudget + (1 << iClockShift) - 1) >> iClockShift;

	// registerize hot GSU state (local R[] avoids aliasing reloads with pRam/pCache)
	Uint16 R[16];
	memcpy(R, m_R, sizeof(R));
	Uint32 r15 = R[15];
	Int32  nCycles = 0;
	Uint32 uPipe = m_uPipe;
	Uint32 uCBR = m_uCBR;
	Uint32 uCacheValid = m_uCacheValid;
	Uint8 * const pCache = m_Cache;
	const Uint8 *pLine = NULL;
	Uint32 uLineBase = 0xFFFFFFFFu;
	const Uint8 *pFetch = m_pFetch;
	Uint32 uFetchMask = m_uFetchMask;
	Int32  nMemCycles = m_nMemCycles;
	Uint8 * const pRam = m_pRam;
	const Uint32 uRamMask = m_uRamMask;

	Uint32 bZ = m_bZ, bCY = m_bCY, bS = m_bS, bOV = m_bOV;
	Uint32 uAlt = m_uAlt, bB = m_bB, uSreg = m_uSreg, uDreg = m_uDreg;
	Uint32 uJumpTarget = m_uJumpTarget;
	Bool   bJump = m_bJump;
	Uint32 uPBR = m_uPBR, uROMBR = m_uROMBR, uRAMBR = m_uRAMBR;
	Uint32 uRamAddr = m_uRamAddr;
	Uint32 uPOR = m_uPOR, uCOLR = m_uCOLR;
	Uint32 uPlotBase = m_uPlotBase, uPlotBpp = m_uPlotBpp, uPlotHeight = m_uPlotHeight;
	const Uint32 uMultExtra = (m_uCFGR & 0x20) ? 0 : 1;
	const Uint32 uFmultExtra = (m_uCFGR & 0x20) ? 3 : 7;

	// 1-row write cache for 4bpp PLOT (covers 100% of Star Fox and Vortex pixels)
	Uint8 *pPlotPtr = NULL;
	Uint32 uPlotKey = 0xFFFFFFFFu;
	Uint8  pb0 = 0, pb1 = 0, pb2 = 0, pb3 = 0;
	Bool   bPlotDirty = FALSE;

#define GSU_FLUSH_PLOT() \
	do { \
		if (SNGSU_UNLIKELY(bPlotDirty)) { \
			pPlotPtr[0x00] = pb0; pPlotPtr[0x01] = pb1; \
			pPlotPtr[0x10] = pb2; pPlotPtr[0x11] = pb3; \
			bPlotDirty = FALSE; \
		} \
	} while (0)

#define GSU_INVALIDATE_PLOT() \
	do { \
		GSU_FLUSH_PLOT(); \
		uPlotKey = 0xFFFFFFFFu; \
	} while (0)

#define GSU_SET_REG(_i, _v) \
	do { \
		Uint32 _ri = (_i); \
		Uint16 _rv = (Uint16)(_v); \
		if (SNGSU_UNLIKELY(_ri == 15)) { uJumpTarget = _rv; bJump = TRUE; } \
		else { R[_ri] = _rv; } \
	} while (0)

#define GSU_SET_SZ(_v) \
	do { Uint16 _sv = (Uint16)(_v); bS = (_sv & 0x8000u) != 0; bZ = (_sv == 0); } while (0)

#define GSU_READ_RAM(_addr, _out) \
	do { \
		GSU_FLUSH_PLOT(); \
		_out = pRam ? pRam[(_addr) & uRamMask] : 0; \
	} while (0)

#define GSU_READ_RAM_WORD(_addr, _out) \
	do { \
		GSU_FLUSH_PLOT(); \
		if (SNGSU_LIKELY(pRam != NULL && uRamMask >= 1)) { \
			Uint32 _ra = (_addr) & uRamMask; \
			const Uint8 *_rp = pRam + _ra; \
			_out = (Uint16)(_rp[0] | (_rp[(_ra & 1u) ? -1 : 1] << 8)); \
		} else { \
			_out = ReadRamWord(_addr); \
		} \
	} while (0)

#define GSU_WRITE_RAM(_addr, _val) \
	do { \
		GSU_INVALIDATE_PLOT(); \
		if (SNGSU_LIKELY(pRam != NULL)) pRam[(_addr) & uRamMask] = (Uint8)(_val); \
	} while (0)

#define GSU_WRITE_RAM_WORD(_addr, _val) \
	do { \
		GSU_INVALIDATE_PLOT(); \
		if (SNGSU_LIKELY(pRam != NULL && uRamMask >= 1)) { \
			Uint32 _wa = (_addr) & uRamMask; \
			Uint8 *_wp = pRam + _wa; \
			Uint16 _wv = (Uint16)(_val); \
			_wp[0] = (Uint8)_wv; \
			_wp[(_wa & 1u) ? -1 : 1] = (Uint8)(_wv >> 8); \
		} else { \
			WriteRamWord(_addr, (Uint16)(_val)); \
		} \
	} while (0)

#define GSU_FETCH_BYTE(_out) \
	do { \
		if (SNGSU_LIKELY((r15 & 0xFFF0u) == uLineBase)) { \
			_out = pLine[r15 & 15u]; \
			r15 = (Uint16)(r15 + 1); \
			nCycles += 1; \
		} else { \
			Uint32 _fu = (Uint16)(r15 - uCBR); \
			if (SNGSU_LIKELY(_fu < SNGSU_CACHE_SIZE)) { \
				Uint32 _fidx = r15 & (SNGSU_CACHE_SIZE - 1); \
				Uint32 _fln = _fidx >> 4; \
				if (SNGSU_LIKELY((uCacheValid & (1u << _fln)) != 0)) { \
					uLineBase = r15 & 0xFFF0u; \
					pLine = pCache + (_fidx & ~15u); \
					_out = pCache[_fidx]; \
					r15 = (Uint16)(r15 + 1); \
					nCycles += 1; \
				} else { \
					m_R[15] = (Uint16)r15; \
					m_uCBR = (Uint16)uCBR; \
					m_uCacheValid = uCacheValid; \
					m_uPBR = (Uint8)uPBR; \
					m_nCycles = nCycles; \
					GSU_FLUSH_PLOT(); \
					_out = FetchByteSlow(); \
					r15 = m_R[15]; \
					uCacheValid = m_uCacheValid; \
					nCycles = m_nCycles; \
					Uint16 _uFetchAddr = (Uint16)(r15 - 1); \
					uLineBase = _uFetchAddr & 0xFFF0u; \
					pLine = pCache + ((_uFetchAddr & (SNGSU_CACHE_SIZE - 1)) & ~15u); \
					if ((Uint16)(_uFetchAddr - uCBR) >= SNGSU_CACHE_SIZE || !(uCacheValid & (1u << ((_uFetchAddr & (SNGSU_CACHE_SIZE - 1)) >> 4)))) \
						uLineBase = 0xFFFFFFFFu; \
				} \
			} else if (SNGSU_LIKELY(pFetch != NULL)) { \
				_out = pFetch[r15 & uFetchMask]; \
				r15 = (Uint16)(r15 + 1); \
				nCycles += nMemCycles; \
			} else { \
				m_R[15] = (Uint16)r15; \
				m_uCBR = (Uint16)uCBR; \
				m_uCacheValid = uCacheValid; \
				m_uPBR = (Uint8)uPBR; \
				m_nCycles = nCycles; \
				GSU_FLUSH_PLOT(); \
				_out = FetchByteSlow(); \
				r15 = m_R[15]; \
				uCacheValid = m_uCacheValid; \
				nCycles = m_nCycles; \
			} \
		} \
	} while (0)

#if defined(__GNUC__) || defined(__clang__)
	static const void * const kGsuDispatch[256] = {
		&&op_stop, &&op_nop, &&op_cache, &&op_lsr, &&op_rol,
		&&op_br, &&op_br, &&op_br, &&op_br, &&op_br, &&op_br, &&op_br, &&op_br, &&op_br, &&op_br, &&op_br,
		&&op_1x, &&op_1x, &&op_1x, &&op_1x, &&op_1x, &&op_1x, &&op_1x, &&op_1x,
		&&op_1x, &&op_1x, &&op_1x, &&op_1x, &&op_1x, &&op_1x, &&op_1x, &&op_1x,
		&&op_2x, &&op_2x, &&op_2x, &&op_2x, &&op_2x, &&op_2x, &&op_2x, &&op_2x,
		&&op_2x, &&op_2x, &&op_2x, &&op_2x, &&op_2x, &&op_2x, &&op_2x, &&op_2x,
		&&op_st, &&op_st, &&op_st, &&op_st, &&op_st, &&op_st, &&op_st, &&op_st,
		&&op_st, &&op_st, &&op_st, &&op_st, &&op_loop, &&op_alt, &&op_alt, &&op_alt,
		&&op_ld, &&op_ld, &&op_ld, &&op_ld, &&op_ld, &&op_ld, &&op_ld, &&op_ld,
		&&op_ld, &&op_ld, &&op_ld, &&op_ld, &&op_plot, &&op_swap, &&op_color, &&op_not,
		&&op_5x, &&op_5x, &&op_5x, &&op_5x, &&op_5x, &&op_5x, &&op_5x, &&op_5x,
		&&op_5x, &&op_5x, &&op_5x, &&op_5x, &&op_5x, &&op_5x, &&op_5x, &&op_5x,
		&&op_6x, &&op_6x, &&op_6x, &&op_6x, &&op_6x, &&op_6x, &&op_6x, &&op_6x,
		&&op_6x, &&op_6x, &&op_6x, &&op_6x, &&op_6x, &&op_6x, &&op_6x, &&op_6x,
		&&op_merge, &&op_and, &&op_and, &&op_and, &&op_and, &&op_and, &&op_and, &&op_and,
		&&op_and, &&op_and, &&op_and, &&op_and, &&op_and, &&op_and, &&op_and, &&op_and,
		&&op_8x, &&op_8x, &&op_8x, &&op_8x, &&op_8x, &&op_8x, &&op_8x, &&op_8x,
		&&op_8x, &&op_8x, &&op_8x, &&op_8x, &&op_8x, &&op_8x, &&op_8x, &&op_8x,
		&&op_sbk, &&op_link, &&op_link, &&op_link, &&op_link, &&op_sex, &&op_asr, &&op_ror,
		&&op_jmp, &&op_jmp, &&op_jmp, &&op_jmp, &&op_jmp, &&op_jmp, &&op_lob, &&op_fmult,
		&&op_ax, &&op_ax, &&op_ax, &&op_ax, &&op_ax, &&op_ax, &&op_ax, &&op_ax,
		&&op_ax, &&op_ax, &&op_ax, &&op_ax, &&op_ax, &&op_ax, &&op_ax, &&op_ax,
		&&op_bx, &&op_bx, &&op_bx, &&op_bx, &&op_bx, &&op_bx, &&op_bx, &&op_bx,
		&&op_bx, &&op_bx, &&op_bx, &&op_bx, &&op_bx, &&op_bx, &&op_bx, &&op_bx,
		&&op_hib, &&op_or, &&op_or, &&op_or, &&op_or, &&op_or, &&op_or, &&op_or,
		&&op_or, &&op_or, &&op_or, &&op_or, &&op_or, &&op_or, &&op_or, &&op_or,
		&&op_inc, &&op_inc, &&op_inc, &&op_inc, &&op_inc, &&op_inc, &&op_inc, &&op_inc,
		&&op_inc, &&op_inc, &&op_inc, &&op_inc, &&op_inc, &&op_inc, &&op_inc, &&op_getc,
		&&op_dec, &&op_dec, &&op_dec, &&op_dec, &&op_dec, &&op_dec, &&op_dec, &&op_dec,
		&&op_dec, &&op_dec, &&op_dec, &&op_dec, &&op_dec, &&op_dec, &&op_dec, &&op_getb,
		&&op_fx, &&op_fx, &&op_fx, &&op_fx, &&op_fx, &&op_fx, &&op_fx, &&op_fx,
		&&op_fx, &&op_fx, &&op_fx, &&op_fx, &&op_fx, &&op_fx, &&op_fx, &&op_fx,
	};

	#define GSU_NEXT_PREFIX() \
		do { \
			if (SNGSU_LIKELY((r15 & 0xFFF0u) == uLineBase)) { \
				uPipe = pLine[r15 & 15u]; \
				r15 = (Uint16)(r15 + 1); \
				nCycles += 1; \
				if (SNGSU_UNLIKELY(nCycles >= nTarget)) goto done; \
				goto *kGsuDispatch[uPipe]; \
			} \
			goto pipe_miss_prefix; \
		} while (0)

	#define GSU_NEXT_PLAIN() \
		do { \
			uAlt = 0; bB = 0; uSreg = 0; uDreg = 0; \
			if (SNGSU_LIKELY((r15 & 0xFFF0u) == uLineBase)) { \
				uPipe = pLine[r15 & 15u]; \
				r15 = (Uint16)(r15 + 1); \
				nCycles += 1; \
				if (SNGSU_UNLIKELY(nCycles >= nTarget)) goto done; \
				goto *kGsuDispatch[uPipe]; \
			} \
			goto pipe_miss_prefix; \
		} while (0)

	#define GSU_NEXT_JUMP() \
		do { \
			uAlt = 0; bB = 0; uSreg = 0; uDreg = 0; \
			if (SNGSU_LIKELY((r15 & 0xFFF0u) == uLineBase)) { \
				uPipe = pLine[r15 & 15u]; \
				r15 = (Uint16)(r15 + 1); \
				nCycles += 1; \
				if (SNGSU_UNLIKELY(bJump)) { r15 = uJumpTarget; bJump = FALSE; } \
				if (SNGSU_UNLIKELY(nCycles >= nTarget)) goto done; \
				goto *kGsuDispatch[uPipe]; \
			} \
			goto pipe_miss_jump; \
		} while (0)

	#define GSU_NEXT_JUMP_PREFIX() \
		do { \
			if (SNGSU_LIKELY((r15 & 0xFFF0u) == uLineBase)) { \
				uPipe = pLine[r15 & 15u]; \
				r15 = (Uint16)(r15 + 1); \
				nCycles += 1; \
				if (SNGSU_UNLIKELY(bJump)) { r15 = uJumpTarget; bJump = FALSE; } \
				if (SNGSU_UNLIKELY(nCycles >= nTarget)) goto done; \
				goto *kGsuDispatch[uPipe]; \
			} \
			goto pipe_miss_jump; \
		} while (0)

	#define GSU_RS() ((uSreg == 15) ? (Uint16)r15 : R[uSreg])

	goto *kGsuDispatch[uPipe];

op_stop:
	GSU_FLUSH_PLOT();
	m_bGo = FALSE;
	m_bIRQ = TRUE;
	uAlt = 0; bB = 0; uSreg = 0; uDreg = 0;
	uPipe = ReadBus(uPBR, r15);
	r15 = (Uint16)(r15 + 1);
	m_nStopCycles = nCycles;
	goto stopped;

op_nop:
	GSU_NEXT_PLAIN();

op_cache:
	if (uCBR != (r15 & 0xFFF0u))
	{
		uCBR = r15 & 0xFFF0u;
		uCacheValid = 0;
		uLineBase = 0xFFFFFFFFu;
	}
	GSU_NEXT_PLAIN();

op_lsr:
	{
		Uint16 Rs = GSU_RS();
		Uint16 r = (Uint16)(Rs >> 1);
		bCY = (Rs & 1u) != 0;
		GSU_SET_REG(uDreg, r);
		GSU_SET_SZ(r);
	}
	GSU_NEXT_JUMP();

op_rol:
	{
		Uint16 Rs = GSU_RS();
		Uint16 r = (Uint16)((Rs << 1) | (bCY ? 1u : 0u));
		bCY = (Rs & 0x8000u) != 0;
		GSU_SET_REG(uDreg, r);
		GSU_SET_SZ(r);
	}
	GSU_NEXT_JUMP();

op_br:
	{
		Uint32 n = uPipe & 0x0Fu;
		Uint8 uOffByte;
		GSU_FETCH_BYTE(uOffByte);
		Int8 iOffset = (Int8)uOffByte;
		Bool bTake;
		switch (n)
		{
		case 0x5: bTake = TRUE; break;
		case 0x6: bTake = (bS == bOV); break;
		case 0x7: bTake = (bS != bOV); break;
		case 0x8: bTake = !bZ; break;
		case 0x9: bTake =  bZ; break;
		case 0xA: bTake = !bS; break;
		case 0xB: bTake =  bS; break;
		case 0xC: bTake = !bCY; break;
		case 0xD: bTake =  bCY; break;
		case 0xE: bTake = !bOV; break;
		default:  bTake =  bOV; break;
		}
		if (bTake) { uJumpTarget = (Uint16)(r15 + iOffset); bJump = TRUE; }
	}
	GSU_NEXT_JUMP_PREFIX();

op_1x:
	if (bB)
	{
		Uint32 n = uPipe & 0x0Fu;
		GSU_SET_REG(n, GSU_RS());
		GSU_NEXT_JUMP();
	}
	uDreg = uPipe & 0x0Fu;
	GSU_NEXT_PREFIX();

op_2x:
	uSreg = uDreg = uPipe & 0x0Fu;
	bB = 1;
	GSU_NEXT_PREFIX();

op_st:
	{
		Uint32 n = uPipe & 0x0Fu;
		Uint32 uAddr = (uRAMBR << 16) | R[n];
		Uint16 Rs = GSU_RS();
		if (uAlt & 1u)
		{
			GSU_WRITE_RAM(uAddr, (Uint8)Rs);
			nCycles += 1;
		} else
		{
			GSU_WRITE_RAM_WORD(uAddr, Rs);
			nCycles += 2;
		}
	}
	GSU_NEXT_PLAIN();

op_loop:
	{
		Uint16 r = (Uint16)(R[12] - 1);
		R[12] = r;
		bS = (r & 0x8000u) != 0;
		if (r != 0)
		{
			bZ = 0;
			uJumpTarget = R[13];
			bJump = TRUE;
			GSU_NEXT_JUMP();
		}
		bZ = 1;
	}
	GSU_NEXT_PLAIN();

op_alt:
	uAlt = (uPipe & 0x0Fu) - 0xCu;
	GSU_NEXT_PREFIX();

op_ld:
	{
		Uint32 n = uPipe & 0x0Fu;
		Uint32 uAddr = (uRAMBR << 16) | R[n];
		uRamAddr = R[n];
		if (uAlt & 1u)
		{
			Uint8 uVal;
			GSU_READ_RAM(uAddr, uVal);
			GSU_SET_REG(uDreg, uVal);
			nCycles += 3;
		} else
		{
			Uint16 uVal;
			GSU_READ_RAM_WORD(uAddr, uVal);
			GSU_SET_REG(uDreg, uVal);
			nCycles += 4;
		}
	}
	GSU_NEXT_JUMP();

op_plot:
	if (SNGSU_UNLIKELY(uAlt & 1u))
	{
		GSU_FLUSH_PLOT();
		m_R[1] = R[1];
		m_R[2] = R[2];
		m_uPlotBase = uPlotBase;
		m_uPlotBpp = uPlotBpp;
		m_uPlotHeight = uPlotHeight;
		m_nCycles = nCycles;
		Uint16 r = ReadPixel();
		nCycles = m_nCycles;
		GSU_SET_REG(uDreg, r);
		GSU_SET_SZ(r);
		GSU_NEXT_JUMP();
	}
	{
		Uint32 x = R[1] & 0xFFu;
		Uint32 y = R[2] & 0xFFu;
		Uint32 uColor = uCOLR;
		R[1]++;
		nCycles += 1;
		if (SNGSU_LIKELY(uPlotBpp == 4 && uRamMask >= 0x3Fu && pRam != NULL))
		{
			if ((uPOR & 0x02u) && ((x ^ y) & 1u)) uColor >>= 4;
			uColor &= 0x0Fu;
			if ((uPOR & 0x01u) || uColor != 0)
			{
				Uint32 uKey = (y << 5) | (x >> 3);
				if (uKey != uPlotKey)
				{
					GSU_FLUSH_PLOT();
					uPlotKey = uKey;
					Uint32 uTile = _GsuTileIndex(uPlotHeight, x, y);
					pPlotPtr = pRam + ((uPlotBase + (uTile << 5) + ((y & 7u) << 1)) & uRamMask);
					pb0 = pPlotPtr[0x00]; pb1 = pPlotPtr[0x01];
					pb2 = pPlotPtr[0x10]; pb3 = pPlotPtr[0x11];
				}
				Uint8 uBit = (Uint8)(0x80u >> (x & 7u));
				Uint8 uInv = (Uint8)~uBit;
				pb0 = (Uint8)((pb0 & uInv) | ((uColor & 0x01u) ? uBit : 0u));
				pb1 = (Uint8)((pb1 & uInv) | ((uColor & 0x02u) ? uBit : 0u));
				pb2 = (Uint8)((pb2 & uInv) | ((uColor & 0x04u) ? uBit : 0u));
				pb3 = (Uint8)((pb3 & uInv) | ((uColor & 0x08u) ? uBit : 0u));
				bPlotDirty = TRUE;
			}
		} else
		{
			Uint32 uTest;
			if (uPlotBpp != 8)
			{
				if ((uPOR & 0x02u) && ((x ^ y) & 1u)) uColor >>= 4;
				uColor &= (uPlotBpp == 2) ? 0x03u : 0x0Fu;
				uTest = uColor;
			} else
			{
				uTest = (uPOR & 0x08u) ? (uColor & 0x0Fu) : uColor;
			}
			if (((uPOR & 0x01u) || uTest != 0) && pRam != NULL)
			{
				GSU_INVALIDATE_PLOT();
				Uint32 uTile = _GsuTileIndex(uPlotHeight, x, y);
				Uint32 uAddr = (uPlotBase + uTile * (uPlotBpp << 3) + ((y & 7u) << 1)) & uRamMask;
				Uint8 uBit = (Uint8)(0x80u >> (x & 7u));
				Uint8 uInv = (Uint8)~uBit;
				if (uRamMask >= 0x3Fu)
				{
					Uint8 *p = pRam + uAddr;
					p[0x00] = (Uint8)((p[0x00] & uInv) | ((uColor & 0x01u) ? uBit : 0u));
					p[0x01] = (Uint8)((p[0x01] & uInv) | ((uColor & 0x02u) ? uBit : 0u));
					if (uPlotBpp == 8)
					{
						p[0x10] = (Uint8)((p[0x10] & uInv) | ((uColor & 0x04u) ? uBit : 0u));
						p[0x11] = (Uint8)((p[0x11] & uInv) | ((uColor & 0x08u) ? uBit : 0u));
						p[0x20] = (Uint8)((p[0x20] & uInv) | ((uColor & 0x10u) ? uBit : 0u));
						p[0x21] = (Uint8)((p[0x21] & uInv) | ((uColor & 0x20u) ? uBit : 0u));
						p[0x30] = (Uint8)((p[0x30] & uInv) | ((uColor & 0x40u) ? uBit : 0u));
						p[0x31] = (Uint8)((p[0x31] & uInv) | ((uColor & 0x80u) ? uBit : 0u));
					}
				} else
				{
					for (Uint32 uPlane = 0; uPlane < uPlotBpp; uPlane++)
					{
						Uint32 uByteAddr = uAddr + (uPlane >> 1) * 0x10u + (uPlane & 1u);
						Uint8 uByte = ReadRam(uByteAddr);
						WriteRam(uByteAddr, (Uint8)((uByte & uInv) | ((uColor & (1u << uPlane)) ? uBit : 0u)));
					}
				}
			}
		}
	}
	GSU_NEXT_PLAIN();

op_swap:
	{
		Uint16 Rs = GSU_RS();
		Uint16 r = (Uint16)((Rs >> 8) | (Rs << 8));
		GSU_SET_REG(uDreg, r);
		GSU_SET_SZ(r);
	}
	GSU_NEXT_JUMP();

op_color:
	{
		Uint16 Rs = GSU_RS();
		if (uAlt & 1u)
		{
			GSU_INVALIDATE_PLOT();
			uPOR = Rs & 0x1Fu;
			m_uPOR = (Uint8)uPOR;
			UpdatePlot();
			uPlotBase = m_uPlotBase;
			uPlotBpp = m_uPlotBpp;
			uPlotHeight = m_uPlotHeight;
		} else
		{
			Uint8 uData = (Uint8)Rs;
			if (uPOR & 0x04u) uData = (Uint8)((uData & 0xF0u) | (uData >> 4));
			uCOLR = (uPOR & 0x08u) ? ((uCOLR & 0xF0u) | (uData & 0x0Fu)) : uData;
		}
	}
	GSU_NEXT_PLAIN();

op_not:
	{
		Uint16 r = (Uint16)~GSU_RS();
		GSU_SET_REG(uDreg, r);
		GSU_SET_SZ(r);
	}
	GSU_NEXT_JUMP();

op_5x:
	{
		Uint32 n = uPipe & 0x0Fu;
		Uint16 Rs = GSU_RS();
		Uint32 uOp2 = (uAlt & 2u) ? n : ((n == 15) ? r15 : R[n]);
		Uint32 r = Rs + uOp2 + ((uAlt & 1u) && bCY ? 1u : 0u);
		bOV = ((~(Rs ^ uOp2) & (uOp2 ^ r)) & 0x8000u) != 0;
		bCY = r > 0xFFFFu;
		GSU_SET_REG(uDreg, (Uint16)r);
		GSU_SET_SZ((Uint16)r);
	}
	GSU_NEXT_JUMP();

op_6x:
	{
		Uint32 n = uPipe & 0x0Fu;
		Uint16 Rs = GSU_RS();
		Uint32 uOp2 = (uAlt == 2) ? n : ((n == 15) ? r15 : R[n]);
		Int32 r = (Int32)Rs - (Int32)uOp2 - ((uAlt == 1) && !bCY ? 1 : 0);
		bOV = (((Rs ^ uOp2) & (Rs ^ (Uint32)r)) & 0x8000u) != 0;
		bCY = r >= 0;
		GSU_SET_SZ((Uint16)r);
		if (uAlt != 3) GSU_SET_REG(uDreg, (Uint16)r);
	}
	GSU_NEXT_JUMP();

op_merge:
	{
		Uint16 r = (Uint16)((R[7] & 0xFF00u) | (R[8] >> 8));
		GSU_SET_REG(uDreg, r);
		bS  = (r & 0x8080u) != 0;
		bOV = (r & 0xC0C0u) != 0;
		bCY = (r & 0xE0E0u) != 0;
		bZ  = (r & 0xF0F0u) != 0;
	}
	GSU_NEXT_JUMP();

op_and:
	{
		Uint32 n = uPipe & 0x0Fu;
		Uint16 Rs = GSU_RS();
		Uint16 uOp2 = (Uint16)((uAlt & 2u) ? n : ((n == 15) ? r15 : R[n]));
		Uint16 r = (uAlt & 1u) ? (Uint16)(Rs & ~uOp2) : (Uint16)(Rs & uOp2);
		GSU_SET_REG(uDreg, r);
		GSU_SET_SZ(r);
	}
	GSU_NEXT_JUMP();

op_8x:
	{
		Uint32 n = uPipe & 0x0Fu;
		Uint16 Rs = GSU_RS();
		Uint16 uOp2 = (Uint16)((uAlt & 2u) ? n : ((n == 15) ? r15 : R[n]));
		Uint16 r = (uAlt & 1u) ? (Uint16)((Uint8)Rs * (Uint8)uOp2) : (Uint16)((Int8)Rs * (Int8)uOp2);
		GSU_SET_REG(uDreg, r);
		GSU_SET_SZ(r);
		nCycles += uMultExtra;
	}
	GSU_NEXT_JUMP();

op_sbk:
	GSU_WRITE_RAM_WORD((uRAMBR << 16) | uRamAddr, GSU_RS());
	nCycles += 2;
	GSU_NEXT_PLAIN();

op_link:
	R[11] = (Uint16)(r15 + (uPipe & 0x0Fu));
	GSU_NEXT_PLAIN();

op_sex:
	{
		Uint16 r = (Uint16)(Int16)(Int8)GSU_RS();
		GSU_SET_REG(uDreg, r);
		GSU_SET_SZ(r);
	}
	GSU_NEXT_JUMP();

op_asr:
	{
		Uint16 Rs = GSU_RS();
		bCY = (Rs & 1u) != 0;
		Uint16 r = ((uAlt & 1u) && Rs == 0xFFFFu) ? 0 : (Uint16)((Rs >> 1) | (Rs & 0x8000u));
		GSU_SET_REG(uDreg, r);
		GSU_SET_SZ(r);
	}
	GSU_NEXT_JUMP();

op_ror:
	{
		Uint16 Rs = GSU_RS();
		Uint16 r = (Uint16)((Rs >> 1) | (bCY ? 0x8000u : 0u));
		bCY = (Rs & 1u) != 0;
		GSU_SET_REG(uDreg, r);
		GSU_SET_SZ(r);
	}
	GSU_NEXT_JUMP();

op_jmp:
	{
		Uint32 n = uPipe & 0x0Fu;
		if (uAlt & 1u)
		{
			Uint16 Rs = GSU_RS();
			Uint8 uBank = (Uint8)(R[n] & 0x7Fu);
			uAlt = 0; bB = 0; uSreg = 0; uDreg = 0;
			GSU_FETCH_BYTE(uPipe);
			uPBR = uBank;
			m_uPBR = uBank;
			uCBR = Rs & 0xFFF0u;
			uCacheValid = 0;
			uLineBase = 0xFFFFFFFFu;
			UpdateFetch();
			pFetch = m_pFetch;
			uFetchMask = m_uFetchMask;
			nMemCycles = m_nMemCycles;
			r15 = Rs;
			if (SNGSU_UNLIKELY(nCycles >= nTarget)) goto done;
			goto *kGsuDispatch[uPipe];
		}
		uJumpTarget = R[n];
		bJump = TRUE;
	}
	GSU_NEXT_JUMP();

op_lob:
	{
		Uint16 r = (Uint16)(GSU_RS() & 0xFFu);
		GSU_SET_REG(uDreg, r);
		bS = (r & 0x80u) != 0;
		bZ = (r == 0);
	}
	GSU_NEXT_JUMP();

op_fmult:
	{
		Uint16 Rs = GSU_RS();
		Int32 iProduct = (Int32)(Int16)Rs * (Int32)(Int16)R[6];
		Uint16 uHi = (Uint16)((Uint32)iProduct >> 16);
		if (uAlt & 1u) R[4] = (Uint16)iProduct;
		GSU_SET_REG(uDreg, uHi);
		bCY = (((Uint32)iProduct >> 15) & 1u) != 0;
		GSU_SET_SZ(uHi);
		nCycles += uFmultExtra;
	}
	GSU_NEXT_JUMP();

op_ax:
	{
		Uint32 n = uPipe & 0x0Fu;
		Uint8 uImm;
		GSU_FETCH_BYTE(uImm);
		if (uAlt & 1u)
		{
			Uint16 uAddr = (Uint16)(uImm << 1);
			Uint16 uVal;
			uRamAddr = uAddr;
			GSU_READ_RAM_WORD((uRAMBR << 16) | uAddr, uVal);
			GSU_SET_REG(n, uVal);
			nCycles += 4;
		} else
		if (uAlt & 2u)
		{
			Uint16 uAddr = (Uint16)(uImm << 1);
			GSU_WRITE_RAM_WORD((uRAMBR << 16) | uAddr, (n == 15) ? (Uint16)r15 : R[n]);
			nCycles += 2;
		} else
		{
			GSU_SET_REG(n, (Uint16)(Int16)(Int8)uImm);
		}
	}
	GSU_NEXT_JUMP();

op_bx:
	if (bB)
	{
		Uint32 n = uPipe & 0x0Fu;
		Uint16 r = (n == 15) ? (Uint16)r15 : R[n];
		GSU_SET_REG(uDreg, r);
		bOV = (r & 0x80u) != 0;
		GSU_SET_SZ(r);
		GSU_NEXT_JUMP();
	}
	uSreg = uPipe & 0x0Fu;
	GSU_NEXT_PREFIX();

op_hib:
	{
		Uint16 r = (Uint16)(GSU_RS() >> 8);
		GSU_SET_REG(uDreg, r);
		bS = (r & 0x80u) != 0;
		bZ = (r == 0);
	}
	GSU_NEXT_JUMP();

op_or:
	{
		Uint32 n = uPipe & 0x0Fu;
		Uint16 Rs = GSU_RS();
		Uint16 uOp2 = (Uint16)((uAlt & 2u) ? n : ((n == 15) ? r15 : R[n]));
		Uint16 r = (uAlt & 1u) ? (Uint16)(Rs ^ uOp2) : (Uint16)(Rs | uOp2);
		GSU_SET_REG(uDreg, r);
		GSU_SET_SZ(r);
	}
	GSU_NEXT_JUMP();

op_inc:
	{
		Uint32 n = uPipe & 0x0Fu;
		Uint16 r = (Uint16)(R[n] + 1);
		R[n] = r;
		GSU_SET_SZ(r);
	}
	GSU_NEXT_PLAIN();

op_getc:
	{
		Uint16 Rs = GSU_RS();
		switch (uAlt)
		{
		case 2: uRAMBR = Rs & 0x01u; break;
		case 3: uROMBR = (Uint8)Rs; break;
		default:
			{
				if (uROMBR >= 0x70) GSU_FLUSH_PLOT();
				Uint8 uData = ReadBus(uROMBR, R[14]);
				if (uPOR & 0x04u) uData = (Uint8)((uData & 0xF0u) | (uData >> 4));
				uCOLR = (uPOR & 0x08u) ? ((uCOLR & 0xF0u) | (uData & 0x0Fu)) : uData;
				nCycles += 1;
			}
			break;
		}
	}
	GSU_NEXT_PLAIN();

op_dec:
	{
		Uint32 n = uPipe & 0x0Fu;
		Uint16 r = (Uint16)(R[n] - 1);
		R[n] = r;
		GSU_SET_SZ(r);
	}
	GSU_NEXT_PLAIN();

op_getb:
	{
		Uint16 Rs = GSU_RS();
		if (uROMBR >= 0x70) GSU_FLUSH_PLOT();
		Uint8 uByte = ReadBus(uROMBR, R[14]);
		nCycles += 1;
		switch (uAlt)
		{
		case 0: GSU_SET_REG(uDreg, uByte); break;
		case 1: GSU_SET_REG(uDreg, (Uint16)((Rs & 0x00FFu) | (uByte << 8))); break;
		case 2: GSU_SET_REG(uDreg, (Uint16)((Rs & 0xFF00u) | uByte)); break;
		default: GSU_SET_REG(uDreg, (Uint16)(Int16)(Int8)uByte); break;
		}
	}
	GSU_NEXT_JUMP();

op_fx:
	{
		Uint32 n = uPipe & 0x0Fu;
		Uint8 uLo, uHi;
		GSU_FETCH_BYTE(uLo);
		GSU_FETCH_BYTE(uHi);
		Uint16 uWord = (Uint16)(uLo | ((Uint16)uHi << 8));
		if (uAlt & 1u)
		{
			Uint16 uVal;
			uRamAddr = uWord;
			GSU_READ_RAM_WORD((uRAMBR << 16) | uWord, uVal);
			GSU_SET_REG(n, uVal);
			nCycles += 4;
		} else
		if (uAlt & 2u)
		{
			GSU_WRITE_RAM_WORD((uRAMBR << 16) | uWord, (n == 15) ? (Uint16)r15 : R[n]);
			nCycles += 2;
		} else
		{
			GSU_SET_REG(n, uWord);
		}
	}
	GSU_NEXT_JUMP();

#undef GSU_RS
#undef GSU_NEXT_JUMP_PREFIX
#undef GSU_NEXT_JUMP
#undef GSU_NEXT_PLAIN
#undef GSU_NEXT_PREFIX

pipe_miss_prefix:
	GSU_FETCH_BYTE(uPipe);
	if (SNGSU_UNLIKELY(nCycles >= nTarget)) goto done;
	goto *kGsuDispatch[uPipe];

pipe_miss_jump:
	GSU_FETCH_BYTE(uPipe);
	if (SNGSU_UNLIKELY(bJump)) { r15 = uJumpTarget; bJump = FALSE; }
	if (SNGSU_UNLIKELY(nCycles >= nTarget)) goto done;
	goto *kGsuDispatch[uPipe];

done:
	GSU_FLUSH_PLOT();
#else
	do
	{
		Uint32 uOp = uPipe;
		Uint32 n = uOp & 0x0Fu;
		Uint32 s = uSreg;
		Uint32 d = uDreg;
		Uint16 Rs = (s == 15) ? (Uint16)r15 : R[s];
		Bool bPrefix = FALSE;

		switch (uOp >> 4)
		{
		case 0x0:
			switch (n)
			{
			case 0x0: // STOP
				GSU_FLUSH_PLOT();
				m_bGo = FALSE;
				m_bIRQ = TRUE;
				uAlt = 0; bB = 0; uSreg = uDreg = 0;
				uPipe = ReadBus(uPBR, r15);
				r15 = (Uint16)(r15 + 1);
				m_nStopCycles = nCycles;
				goto stopped;
			case 0x1: // NOP
				break;
			case 0x2: // CACHE
				if (uCBR != (r15 & 0xFFF0u))
				{
					uCBR = r15 & 0xFFF0u;
					uCacheValid = 0;
					uLineBase = 0xFFFFFFFFu;
				}
				break;
			case 0x3: // LSR
				{
					Uint16 r = (Uint16)(Rs >> 1);
					bCY = (Rs & 1u) != 0;
					GSU_SET_REG(d, r);
					GSU_SET_SZ(r);
				}
				break;
			case 0x4: // ROL
				{
					Uint16 r = (Uint16)((Rs << 1) | (bCY ? 1u : 0u));
					bCY = (Rs & 0x8000u) != 0;
					GSU_SET_REG(d, r);
					GSU_SET_SZ(r);
				}
				break;
			default: // branches
				{
					Uint8 uOffByte;
					GSU_FETCH_BYTE(uOffByte);
					Int8 iOffset = (Int8)uOffByte;
					Bool bTake;
					switch (n)
					{
					case 0x5: bTake = TRUE; break;
					case 0x6: bTake = (bS == bOV); break;
					case 0x7: bTake = (bS != bOV); break;
					case 0x8: bTake = !bZ; break;
					case 0x9: bTake =  bZ; break;
					case 0xA: bTake = !bS; break;
					case 0xB: bTake =  bS; break;
					case 0xC: bTake = !bCY; break;
					case 0xD: bTake =  bCY; break;
					case 0xE: bTake = !bOV; break;
					default:  bTake =  bOV; break;
					}
					if (bTake) { uJumpTarget = (Uint16)(r15 + iOffset); bJump = TRUE; }
					bPrefix = TRUE;
				}
				break;
			}
			break;

		case 0x1:
			if (bB)
			{
				GSU_SET_REG(n, Rs);
			} else
			{
				uDreg = n;
				bPrefix = TRUE;
			}
			break;

		case 0x2: // WITH Rn
			uSreg = uDreg = n;
			bB = 1;
			bPrefix = TRUE;
			break;

		case 0x3:
			if (n < 12)
			{
				Uint32 uAddr = (uRAMBR << 16) | R[n];
				if (uAlt & 1u)
				{
					GSU_WRITE_RAM(uAddr, (Uint8)Rs);
					nCycles += 1;
				} else
				{
					GSU_WRITE_RAM_WORD(uAddr, Rs);
					nCycles += 2;
				}
			} else
			if (n == 12)
			{
				// LOOP
				Uint16 r = (Uint16)(R[12] - 1);
				R[12] = r;
				GSU_SET_SZ(r);
				if (r != 0) { uJumpTarget = R[13]; bJump = TRUE; }
			} else
			{
				// ALT1 / ALT2 / ALT3
				uAlt = n - 0xCu;
				bPrefix = TRUE;
			}
			break;

		case 0x4:
			if (n < 12)
			{
				Uint32 uAddr = (uRAMBR << 16) | R[n];
				uRamAddr = R[n];
				if (uAlt & 1u)
				{
					Uint8 uVal;
					GSU_READ_RAM(uAddr, uVal);
					GSU_SET_REG(d, uVal);
					nCycles += 3;
				} else
				{
					Uint16 uVal;
					GSU_READ_RAM_WORD(uAddr, uVal);
					GSU_SET_REG(d, uVal);
					nCycles += 4;
				}
			} else
			switch (n)
			{
			case 0xC:
				if (uAlt & 1u)
				{
					// RPIX
					GSU_FLUSH_PLOT();
					m_R[1] = R[1];
					m_R[2] = R[2];
					m_uPlotBase = uPlotBase;
					m_uPlotBpp = uPlotBpp;
					m_uPlotHeight = uPlotHeight;
					m_nCycles = nCycles;
					Uint16 r = ReadPixel();
					nCycles = m_nCycles;
					GSU_SET_REG(d, r);
					GSU_SET_SZ(r);
				} else
				{
					// PLOT
					Uint32 x = R[1] & 0xFFu;
					Uint32 y = R[2] & 0xFFu;
					Uint32 uColor = uCOLR;
					Uint32 uTest;

					R[1]++;
					nCycles += 1;

					if (SNGSU_LIKELY(uPlotBpp == 4 && uRamMask >= 0x3Fu && pRam != NULL))
					{
						if ((uPOR & 0x02u) && ((x ^ y) & 1u)) uColor >>= 4;
						uColor &= 0x0Fu;
						if ((uPOR & 0x01u) || uColor != 0)
						{
							Uint32 uKey = (y << 5) | (x >> 3);
							if (uKey != uPlotKey)
							{
								GSU_FLUSH_PLOT();
								uPlotKey = uKey;
								Uint32 uTile = _GsuTileIndex(uPlotHeight, x, y);
								pPlotPtr = pRam + ((uPlotBase + (uTile << 5) + ((y & 7u) << 1)) & uRamMask);
								pb0 = pPlotPtr[0x00]; pb1 = pPlotPtr[0x01];
								pb2 = pPlotPtr[0x10]; pb3 = pPlotPtr[0x11];
							}
							Uint8 uBit = (Uint8)(0x80u >> (x & 7u));
							Uint8 uInv = (Uint8)~uBit;
							pb0 = (Uint8)((pb0 & uInv) | ((uColor & 0x01u) ? uBit : 0u));
							pb1 = (Uint8)((pb1 & uInv) | ((uColor & 0x02u) ? uBit : 0u));
							pb2 = (Uint8)((pb2 & uInv) | ((uColor & 0x04u) ? uBit : 0u));
							pb3 = (Uint8)((pb3 & uInv) | ((uColor & 0x08u) ? uBit : 0u));
							bPlotDirty = TRUE;
						}
					} else
					{
						if (uPlotBpp != 8)
						{
							if ((uPOR & 0x02u) && ((x ^ y) & 1u)) uColor >>= 4;
							uColor &= (uPlotBpp == 2) ? 0x03u : 0x0Fu;
							uTest = uColor;
						} else
						{
							uTest = (uPOR & 0x08u) ? (uColor & 0x0Fu) : uColor;
						}
						if (((uPOR & 0x01u) || uTest != 0) && pRam != NULL)
						{
							GSU_INVALIDATE_PLOT();
							Uint32 uTile = _GsuTileIndex(uPlotHeight, x, y);
							Uint32 uAddr = (uPlotBase + uTile * (uPlotBpp << 3) + ((y & 7u) << 1)) & uRamMask;
							Uint8 uBit = (Uint8)(0x80u >> (x & 7u));
							Uint8 uInv = (Uint8)~uBit;
							if (uRamMask >= 0x3Fu)
							{
								Uint8 *p = pRam + uAddr;
								p[0x00] = (Uint8)((p[0x00] & uInv) | ((uColor & 0x01u) ? uBit : 0u));
								p[0x01] = (Uint8)((p[0x01] & uInv) | ((uColor & 0x02u) ? uBit : 0u));
								if (uPlotBpp == 8)
								{
									p[0x10] = (Uint8)((p[0x10] & uInv) | ((uColor & 0x04u) ? uBit : 0u));
									p[0x11] = (Uint8)((p[0x11] & uInv) | ((uColor & 0x08u) ? uBit : 0u));
									p[0x20] = (Uint8)((p[0x20] & uInv) | ((uColor & 0x10u) ? uBit : 0u));
									p[0x21] = (Uint8)((p[0x21] & uInv) | ((uColor & 0x20u) ? uBit : 0u));
									p[0x30] = (Uint8)((p[0x30] & uInv) | ((uColor & 0x40u) ? uBit : 0u));
									p[0x31] = (Uint8)((p[0x31] & uInv) | ((uColor & 0x80u) ? uBit : 0u));
								}
							} else
							{
								for (Uint32 uPlane = 0; uPlane < uPlotBpp; uPlane++)
								{
									Uint32 uByteAddr = uAddr + (uPlane >> 1) * 0x10u + (uPlane & 1u);
									Uint8 uByte = ReadRam(uByteAddr);
									WriteRam(uByteAddr, (Uint8)((uByte & uInv) | ((uColor & (1u << uPlane)) ? uBit : 0u)));
								}
							}
						}
					}
				}
				break;
			case 0xD: // SWAP
				{
					Uint16 r = (Uint16)((Rs >> 8) | (Rs << 8));
					GSU_SET_REG(d, r);
					GSU_SET_SZ(r);
				}
				break;
			case 0xE:
				if (uAlt & 1u)
				{
					GSU_INVALIDATE_PLOT();
					uPOR = Rs & 0x1Fu;
					m_uPOR = (Uint8)uPOR;
					UpdatePlot();
					uPlotBase = m_uPlotBase;
					uPlotBpp = m_uPlotBpp;
					uPlotHeight = m_uPlotHeight;
				} else
				{
					Uint8 uData = (Uint8)Rs;
					if (uPOR & 0x04u) uData = (Uint8)((uData & 0xF0u) | (uData >> 4));
					uCOLR = (uPOR & 0x08u) ? ((uCOLR & 0xF0u) | (uData & 0x0Fu)) : uData;
				}
				break;
			default: // NOT
				{
					Uint16 r = (Uint16)~Rs;
					GSU_SET_REG(d, r);
					GSU_SET_SZ(r);
				}
				break;
			}
			break;

		case 0x5: // ADD / ADC
			{
				Uint32 uOp2 = (uAlt & 2u) ? n : ((n == 15) ? r15 : R[n]);
				Uint32 r = Rs + uOp2 + ((uAlt & 1u) && bCY ? 1u : 0u);
				bOV = ((~(Rs ^ uOp2) & (uOp2 ^ r)) & 0x8000u) != 0;
				bCY = r > 0xFFFFu;
				GSU_SET_REG(d, (Uint16)r);
				GSU_SET_SZ((Uint16)r);
			}
			break;

		case 0x6: // SUB / SBC / CMP
			{
				Uint32 uOp2 = (uAlt == 2) ? n : ((n == 15) ? r15 : R[n]);
				Int32 r = (Int32)Rs - (Int32)uOp2 - ((uAlt == 1) && !bCY ? 1 : 0);
				bOV = (((Rs ^ uOp2) & (Rs ^ (Uint32)r)) & 0x8000u) != 0;
				bCY = r >= 0;
				GSU_SET_SZ((Uint16)r);
				if (uAlt != 3) GSU_SET_REG(d, (Uint16)r);
			}
			break;

		case 0x7:
			if (n == 0)
			{
				Uint16 r = (Uint16)((R[7] & 0xFF00u) | (R[8] >> 8));
				GSU_SET_REG(d, r);
				bS  = (r & 0x8080u) != 0;
				bOV = (r & 0xC0C0u) != 0;
				bCY = (r & 0xE0E0u) != 0;
				bZ  = (r & 0xF0F0u) != 0;
			} else
			{
				Uint16 uOp2 = (Uint16)((uAlt & 2u) ? n : ((n == 15) ? r15 : R[n]));
				Uint16 r = (uAlt & 1u) ? (Uint16)(Rs & ~uOp2) : (Uint16)(Rs & uOp2);
				GSU_SET_REG(d, r);
				GSU_SET_SZ(r);
			}
			break;

		case 0x8: // MULT / UMULT
			{
				Uint16 uOp2 = (Uint16)((uAlt & 2u) ? n : ((n == 15) ? r15 : R[n]));
				Uint16 r = (uAlt & 1u) ? (Uint16)((Uint8)Rs * (Uint8)uOp2) : (Uint16)((Int8)Rs * (Int8)uOp2);
				GSU_SET_REG(d, r);
				GSU_SET_SZ(r);
				nCycles += uMultExtra;
			}
			break;

		case 0x9:
			switch (n)
			{
			case 0x0: // SBK
				GSU_WRITE_RAM_WORD((uRAMBR << 16) | uRamAddr, Rs);
				nCycles += 2;
				break;
			case 0x1: case 0x2: case 0x3: case 0x4: // LINK #n
				R[11] = (Uint16)(r15 + n);
				break;
			case 0x5: // SEX
				{
					Uint16 r = (Uint16)(Int16)(Int8)Rs;
					GSU_SET_REG(d, r);
					GSU_SET_SZ(r);
				}
				break;
			case 0x6: // ASR / DIV2
				{
					bCY = (Rs & 1u) != 0;
					Uint16 r = ((uAlt & 1u) && Rs == 0xFFFFu) ? 0 : (Uint16)((Rs >> 1) | (Rs & 0x8000u));
					GSU_SET_REG(d, r);
					GSU_SET_SZ(r);
				}
				break;
			case 0x7: // ROR
				{
					Uint16 r = (Uint16)((Rs >> 1) | (bCY ? 0x8000u : 0u));
					bCY = (Rs & 1u) != 0;
					GSU_SET_REG(d, r);
					GSU_SET_SZ(r);
				}
				break;
			case 0x8: case 0x9: case 0xA: case 0xB: case 0xC: case 0xD:
				if (uAlt & 1u)
				{
					// LJMP
					Uint8 uBank = (Uint8)(R[n] & 0x7Fu);
					uAlt = 0; bB = 0; uSreg = uDreg = 0;
					GSU_FETCH_BYTE(uPipe);
					uPBR = uBank;
					m_uPBR = uBank;
					uCBR = Rs & 0xFFF0u;
					uCacheValid = 0;
					uLineBase = 0xFFFFFFFFu;
					UpdateFetch();
					pFetch = m_pFetch;
					uFetchMask = m_uFetchMask;
					nMemCycles = m_nMemCycles;
					r15 = Rs;
					continue;
				} else
				{
					uJumpTarget = R[n];
					bJump = TRUE;
				}
				break;
			case 0xE: // LOB
				{
					Uint16 r = (Uint16)(Rs & 0xFFu);
					GSU_SET_REG(d, r);
					bS = (r & 0x80u) != 0;
					bZ = (r == 0);
				}
				break;
			default: // FMULT / LMULT
				{
					Int32 iProduct = (Int32)(Int16)Rs * (Int32)(Int16)R[6];
					Uint16 uHi = (Uint16)((Uint32)iProduct >> 16);
					if (uAlt & 1u) R[4] = (Uint16)iProduct;
					GSU_SET_REG(d, uHi);
					bCY = (((Uint32)iProduct >> 15) & 1u) != 0;
					GSU_SET_SZ(uHi);
					nCycles += uFmultExtra;
				}
				break;
			}
			break;

		case 0xA:
			{
				Uint8 uImm;
				GSU_FETCH_BYTE(uImm);
				if (uAlt & 1u)
				{
					Uint16 uAddr = (Uint16)(uImm << 1);
					Uint16 uVal;
					uRamAddr = uAddr;
					GSU_READ_RAM_WORD((uRAMBR << 16) | uAddr, uVal);
					GSU_SET_REG(n, uVal);
					nCycles += 4;
				} else
				if (uAlt & 2u)
				{
					Uint16 uAddr = (Uint16)(uImm << 1);
					GSU_WRITE_RAM_WORD((uRAMBR << 16) | uAddr, (n == 15) ? (Uint16)r15 : R[n]);
					nCycles += 2;
				} else
				{
					GSU_SET_REG(n, (Uint16)(Int16)(Int8)uImm);
				}
			}
			break;

		case 0xB:
			if (bB)
			{
				Uint16 r = (n == 15) ? (Uint16)r15 : R[n];
				GSU_SET_REG(d, r);
				bOV = (r & 0x80u) != 0;
				GSU_SET_SZ(r);
			} else
			{
				uSreg = n;
				bPrefix = TRUE;
			}
			break;

		case 0xC:
			if (n == 0)
			{
				Uint16 r = (Uint16)(Rs >> 8);
				GSU_SET_REG(d, r);
				bS = (r & 0x80u) != 0;
				bZ = (r == 0);
			} else
			{
				Uint16 uOp2 = (Uint16)((uAlt & 2u) ? n : ((n == 15) ? r15 : R[n]));
				Uint16 r = (uAlt & 1u) ? (Uint16)(Rs ^ uOp2) : (Uint16)(Rs | uOp2);
				GSU_SET_REG(d, r);
				GSU_SET_SZ(r);
			}
			break;

		case 0xD:
			if (n < 15)
			{
				Uint16 r = (Uint16)(R[n] + 1);
				R[n] = r;
				GSU_SET_SZ(r);
			} else
			{
				switch (uAlt)
				{
				case 2: uRAMBR = Rs & 0x01u; break;
				case 3: uROMBR = (Uint8)Rs; break;
				default:
					{
						if (uROMBR >= 0x70) GSU_FLUSH_PLOT();
						Uint8 uData = ReadBus(uROMBR, R[14]);
						if (uPOR & 0x04u) uData = (Uint8)((uData & 0xF0u) | (uData >> 4));
						uCOLR = (uPOR & 0x08u) ? ((uCOLR & 0xF0u) | (uData & 0x0Fu)) : uData;
						nCycles += 1;
					}
					break;
				}
			}
			break;

		case 0xE:
			if (n < 15)
			{
				Uint16 r = (Uint16)(R[n] - 1);
				R[n] = r;
				GSU_SET_SZ(r);
			} else
			{
				if (uROMBR >= 0x70) GSU_FLUSH_PLOT();
				Uint8 uByte = ReadBus(uROMBR, R[14]);
				nCycles += 1;
				switch (uAlt)
				{
				case 0: GSU_SET_REG(d, uByte); break;
				case 1: GSU_SET_REG(d, (Uint16)((Rs & 0x00FFu) | (uByte << 8))); break;
				case 2: GSU_SET_REG(d, (Uint16)((Rs & 0xFF00u) | uByte)); break;
				default: GSU_SET_REG(d, (Uint16)(Int16)(Int8)uByte); break;
				}
			}
			break;

		default: // 0xF
			{
				Uint8 uLo, uHi;
				GSU_FETCH_BYTE(uLo);
				GSU_FETCH_BYTE(uHi);
				Uint16 uWord = (Uint16)(uLo | ((Uint16)uHi << 8));
				if (uAlt & 1u)
				{
					Uint16 uVal;
					uRamAddr = uWord;
					GSU_READ_RAM_WORD((uRAMBR << 16) | uWord, uVal);
					GSU_SET_REG(n, uVal);
					nCycles += 4;
				} else
				if (uAlt & 2u)
				{
					GSU_WRITE_RAM_WORD((uRAMBR << 16) | uWord, (n == 15) ? (Uint16)r15 : R[n]);
					nCycles += 2;
				} else
				{
					GSU_SET_REG(n, uWord);
				}
			}
			break;
		}

		if (!bPrefix)
		{
			uAlt = 0; bB = 0; uSreg = uDreg = 0;
		}

		GSU_FETCH_BYTE(uPipe);

		if (SNGSU_UNLIKELY(bJump))
		{
			r15 = uJumpTarget;
			bJump = FALSE;
		}
	} while (nCycles < nTarget);

	GSU_FLUSH_PLOT();
#endif

#undef GSU_FETCH_BYTE
#undef GSU_WRITE_RAM_WORD
#undef GSU_WRITE_RAM
#undef GSU_READ_RAM_WORD
#undef GSU_READ_RAM
#undef GSU_SET_SZ
#undef GSU_SET_REG
#undef GSU_INVALIDATE_PLOT
#undef GSU_FLUSH_PLOT

stopped:
	R[15] = (Uint16)r15;
	memcpy(m_R, R, sizeof(R));
	m_uPipe = (Uint8)uPipe;
	m_uCBR = (Uint16)uCBR;
	m_uCacheValid = uCacheValid;
	m_bZ = bZ; m_bCY = bCY; m_bS = bS; m_bOV = bOV;
	m_uAlt = (Uint8)uAlt; m_bB = bB; m_uSreg = (Uint8)uSreg; m_uDreg = (Uint8)uDreg;
	m_uJumpTarget = (Uint16)uJumpTarget; m_bJump = bJump;
	m_uPBR = (Uint8)uPBR; m_uROMBR = (Uint8)uROMBR; m_uRAMBR = (Uint8)uRAMBR;
	m_uRamAddr = (Uint16)uRamAddr;
	m_uPOR = (Uint8)uPOR; m_uCOLR = (Uint8)uCOLR;

	if (m_bGo)
	{
		m_iBudget -= nCycles << iClockShift;
	} else
	{
		// STOP ran once the cycles before it were less than the target, i.e. once
		// the budget exceeded them: carry + x > stop cycles in master clocks
		m_iStopOffset = (m_nStopCycles << iClockShift) - iCarry;
		m_iBudget = 0;
	}
	m_nCycles = 0;
}

void SNGsu::Step()
{
	// Inlined and registerized inside SNGsu::Run(); retained for binary header stability.
}

//
// snes interface
//

Bool SNGsu::IsIO(Uint32 uAddr)
{
	uAddr &= 0xFFFF;
	return uAddr >= 0x3000 && uAddr < 0x3500;
}

Uint8 SNGsu::ReadIO(Uint32 uAddr)
{
	uAddr &= 0xFFFF;

	if (uAddr >= 0x3100 && uAddr < 0x3300)
	{
		return m_Cache[uAddr - 0x3100];
	}

	Uint32 uReg = uAddr & 0x3F;
	if (uReg < 0x20)
	{
		Uint16 r = m_R[uReg >> 1];
		return (uReg & 1) ? (Uint8)(r >> 8) : (Uint8)r;
	}

	switch (uReg)
	{
	case 0x30:	// SFR low
		return (Uint8)((m_bZ ? 0x02 : 0) | (m_bCY ? 0x04 : 0) | (m_bS ? 0x08 : 0) |
		               (m_bOV ? 0x10 : 0) | (m_bGo ? 0x20 : 0));
	case 0x31:	// SFR high: reading clears the irq flag
		{
			Uint8 uData = (Uint8)(m_uAlt |
			                      (m_bB ? 0x10 : 0) | (m_bIRQ ? 0x80 : 0));
			m_bIRQ = FALSE;
			return uData;
		}
	case 0x34: return m_uPBR;
	case 0x36: return m_uROMBR;
	case 0x3B: return (m_uRomBytes > 0x100000) ? 4 : 1;	// VCR
	case 0x3C: return m_uRAMBR;
	case 0x3E: return (Uint8)m_uCBR;
	case 0x3F: return (Uint8)(m_uCBR >> 8);
	default:
		return 0;
	}
}

// while the SNES must not see yet that it has stopped
Uint8 SNGsu::ReadIOBusy(Uint32 uAddr)
{
	Uint32 uReg = uAddr & 0xFF3F;
	Bool bIRQ = m_bIRQ;
	Uint8 uData;

	m_bIRQ = FALSE;
	uData  = ReadIO(uAddr);
	m_bIRQ = bIRQ;
	return (uReg == 0x3030) ? (uData | 0x20) : uData;
}

void SNGsu::WriteIO(Uint32 uAddr, Uint8 uData)
{
	uAddr &= 0xFFFF;

	if (uAddr >= 0x3100 && uAddr < 0x3300)
	{
		Uint32 uIndex = uAddr - 0x3100;
		m_Cache[uIndex] = uData;
		// writing the last byte of a line marks it as loaded
		if ((uIndex & 15) == 15) m_uCacheValid |= 1u << (uIndex >> 4);
		return;
	}

	Uint32 uReg = uAddr & 0x3F;
	if (uReg < 0x20)
	{
		if (!(uReg & 1))
		{
			m_uLatch = uData;
		} else
		{
			m_R[uReg >> 1] = (Uint16)(m_uLatch | (uData << 8));
			if (uReg == 0x1F)
			{
				// writing r15 msb starts the gsu
				Start();
			}
		}
		return;
	}

	switch (uReg)
	{
	case 0x30:	// SFR low
		{
			Bool bGo = (uData & 0x20) != 0;
			m_bZ  = (uData & 0x02) != 0;
			m_bCY = (uData & 0x04) != 0;
			m_bS  = (uData & 0x08) != 0;
			m_bOV = (uData & 0x10) != 0;
			if (!bGo)
			{
				m_bGo = FALSE;
				FlushCache(0);
			} else
			if (!m_bGo)
			{
				Start();
			}
		}
		break;
	case 0x31:	// SFR high
		m_uAlt = uData & 0x03;
		m_bB    = (uData & 0x10) != 0;
		break;
	case 0x33: m_uBRAMR = uData; break;
	case 0x34: m_uPBR = uData & 0x7F; FlushCache(m_uCBR); UpdateFetch(); break;
	case 0x37: m_uCFGR = uData; break;
	case 0x38: m_uSCBR = uData; UpdatePlot(); break;
	case 0x39: m_uCLSR = uData; UpdateFetch(); break;
	case 0x3A: m_uSCMR = uData; UpdatePlot(); break;
	default: break;
	}
}
