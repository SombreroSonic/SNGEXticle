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
// Interpreter:
//  - ALT1, ALT2 and the B flag of WITH are not tested by the instructions. They
//    select one of eight opcode tables, so every variant has its own handler.
//  - Code is read through a pointer to the current 16-byte line, which is in the
//    code cache, in rom or in ram. Only leaving the line looks at the memory map.
//  - PLOT collects the pixels of one 8-pixel tile row in two words (one byte per
//    bitplane) and writes the row when another one is needed, or something else
//    is about to use the ram.
//

#include <string.h>
#include "types.h"
#include "sngsu.h"

// GSU cycles to fetch one byte from rom/ram (10.7MHz / 21.4MHz clock)
#define SNGSU_MEMCYCLES_SLOW	3
#define SNGSU_MEMCYCLES_FAST	5

// no code line and no plot row
#define SNGSU_NONE				0xFFFFFFFFu

#if defined(__GNUC__)
#define SNGSU_THREADED		1
#define SNGSU_LIKELY(x)		__builtin_expect(!!(x), 1)
#define SNGSU_UNLIKELY(x)	__builtin_expect(!!(x), 0)
#define SNGSU_NOINLINE		__attribute__((noinline))
#else
#define SNGSU_THREADED		0
#define SNGSU_LIKELY(x)		(x)
#define SNGSU_UNLIKELY(x)	(x)
#define SNGSU_NOINLINE		__declspec(noinline)
#endif

// every instruction variant, in the order of the handlers
#define SNGSU_OPS(X) \
	X(STOP) X(NOP) X(CACHE) X(LSR) X(ROL) \
	X(BRA) X(BGE) X(BLT) X(BNE) X(BEQ) X(BPL) X(BMI) X(BCC) X(BCS) X(BVC) X(BVS) \
	X(TO) X(MOVE) X(WITH) X(STW) X(STB) X(LOOP) X(ALT1) X(ALT2) X(ALT3) \
	X(LDW) X(LDB) X(PLOT) X(RPIX) X(SWAP) X(COLOR) X(CMODE) X(NOT) \
	X(ADD) X(ADC) X(ADDI) X(ADCI) X(SUB) X(SBC) X(SUBI) X(CMP) \
	X(MERGE) X(AND) X(BIC) X(ANDI) X(BICI) X(MULT) X(UMULT) X(MULTI) X(UMULTI) \
	X(SBK) X(LINK) X(SEX) X(ASR) X(DIV2) X(ROR) X(JMP) X(LJMP) X(LOB) X(FMULT) X(LMULT) \
	X(IBT) X(LMS) X(SMS) X(FROM) X(MOVES) X(HIB) X(OR) X(XOR) X(ORI) X(XORI) \
	X(INC) X(GETC) X(RAMB) X(ROMB) X(DEC) X(GETB) X(GETBH) X(GETBL) X(GETBS) \
	X(IWT) X(LM) X(SM)

enum
{
#define SNGSU_ENUM(_n) GSUOP_##_n,
	SNGSU_OPS(SNGSU_ENUM)
#undef SNGSU_ENUM
	GSUOP_NUM
};

// opcode tables: state (ALT1 = 1, ALT2 = 2, B = 4) << 8 | opcode
static Uint8 _GsuOps[8 * 256];

// bit n of a colour to bit 7 of byte n
static const Uint32 _GsuSpread[16] =
{
	0x00000000, 0x00000080, 0x00008000, 0x00008080, 0x00800000, 0x00800080, 0x00808000, 0x00808080,
	0x80000000, 0x80000080, 0x80008000, 0x80008080, 0x80800000, 0x80800080, 0x80808000, 0x80808080,
};

static Uint8 _GsuDecode(Uint32 uState, Uint32 uOp)
{
	Uint32 n = uOp & 15;
	Uint32 uAlt = uState & 3;
	Bool bAlt1 = (uState & 1) != 0;
	Bool bB = (uState & 4) != 0;

	switch (uOp >> 4)
	{
	case 0x0: return (Uint8)(GSUOP_STOP + n);		// STOP, NOP, CACHE, LSR, ROL and the branches
	case 0x1: return bB ? GSUOP_MOVE : GSUOP_TO;
	case 0x2: return GSUOP_WITH;
	case 0x3:
		if (n < 12) return bAlt1 ? GSUOP_STB : GSUOP_STW;
		return (Uint8)(GSUOP_LOOP + (n - 12));		// LOOP, ALT1, ALT2, ALT3
	case 0x4:
		if (n < 12) return bAlt1 ? GSUOP_LDB : GSUOP_LDW;
		if (n == 12) return bAlt1 ? GSUOP_RPIX : GSUOP_PLOT;
		if (n == 13) return GSUOP_SWAP;
		if (n == 14) return bAlt1 ? GSUOP_CMODE : GSUOP_COLOR;
		return GSUOP_NOT;
	case 0x5: return (Uint8)(GSUOP_ADD + uAlt);
	case 0x6: return (Uint8)(GSUOP_SUB + uAlt);
	case 0x7: return (Uint8)(n ? GSUOP_AND + uAlt : GSUOP_MERGE);
	case 0x8: return (Uint8)(GSUOP_MULT + uAlt);
	case 0x9:
		if (n == 0) return GSUOP_SBK;
		if (n <= 4) return GSUOP_LINK;
		if (n == 5) return GSUOP_SEX;
		if (n == 6) return bAlt1 ? GSUOP_DIV2 : GSUOP_ASR;
		if (n == 7) return GSUOP_ROR;
		if (n <= 13) return bAlt1 ? GSUOP_LJMP : GSUOP_JMP;
		if (n == 14) return GSUOP_LOB;
		return bAlt1 ? GSUOP_LMULT : GSUOP_FMULT;
	case 0xA: return bAlt1 ? GSUOP_LMS : (uAlt & 2) ? GSUOP_SMS : GSUOP_IBT;
	case 0xB: return bB ? GSUOP_MOVES : GSUOP_FROM;
	case 0xC: return (Uint8)(n ? GSUOP_OR + uAlt : GSUOP_HIB);
	case 0xD:
		if (n < 15) return GSUOP_INC;
		return (uAlt == 2) ? GSUOP_RAMB : (uAlt == 3) ? GSUOP_ROMB : GSUOP_GETC;
	case 0xE:
		if (n < 15) return GSUOP_DEC;
		return (Uint8)(GSUOP_GETB + uAlt);
	default:  return bAlt1 ? GSUOP_LM : (uAlt & 2) ? GSUOP_SM : GSUOP_IWT;
	}
}

SNGsu::SNGsu()
{
	if (_GsuOps[1 << 8] == 0)
	{
		for (Uint32 i = 0; i < sizeof(_GsuOps); i++) _GsuOps[i] = _GsuDecode(i >> 8, i & 0xFF);
	}
	m_pRom = NULL;
	m_uRomBytes = 0;
	m_pRam = NULL;
	m_uRamMask = 0;
	m_uPlotBpp = m_uPlotHeight = 0;		// (no tables yet)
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
	m_iStopOffset = 0;
	m_pLine = NULL;
	m_uLine = SNGSU_NONE;
	m_nLineCost = 0;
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
		uOffset = (uBank << 15) | (uAddr & 0x7FFF);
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
// instruction fetch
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
			uBase = uBank << 15;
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

// fetches the byte at uAddr, which is not in the current line, and makes its
// line the current one if that has a pointer. Returns the byte and, in the
// upper bits, the cycles it took
SNGSU_NOINLINE Uint32 SNGsu::FetchLine(Uint32 uAddr)
{
	Uint32 uBase = uAddr & 0xFFF0;

	m_uLine = SNGSU_NONE;
	if ((Uint16)(uAddr - m_uCBR) < SNGSU_CACHE_SIZE)
	{
		Uint32 uIndex = uAddr & (SNGSU_CACHE_SIZE - 1);
		Uint32 uBit = 1u << (uIndex >> 4);
		Uint32 nCycles = 1;

		if (!(m_uCacheValid & uBit))
		{
			// load the whole line
			Uint8 *pDest = &m_Cache[uIndex & ~15u];
			if (m_pFetch && m_uFetchMask >= 15)
			{
				// a line never crosses the end of the (16-byte aligned) mirror
				memcpy(pDest, m_pFetch + (uBase & m_uFetchMask), 16);
			} else
			{
				for (Uint32 i = 0; i < 16; i++) pDest[i] = ReadBus(m_uPBR, uBase + i);
			}
			m_uCacheValid |= uBit;
			nCycles = m_nMemCycles;
		}
		m_uLine = uBase;
		m_pLine = &m_Cache[uIndex & ~15u];
		m_nLineCost = 1;
		return m_Cache[uIndex] | (nCycles << 8);
	}

	if (m_pFetch && m_uFetchMask >= 15)
	{
		m_uLine = uBase;
		m_pLine = m_pFetch + (uBase & m_uFetchMask);
		m_nLineCost = m_nMemCycles;
		return m_pLine[uAddr & 15] | ((Uint32)m_nMemCycles << 8);
	}
	return ReadBus(m_uPBR, uAddr) | ((Uint32)m_nMemCycles << 8);
}

void SNGsu::Start()
{
	m_bGo = TRUE;
	m_uAlt = 0;
	m_bB = FALSE;
	m_uSreg = m_uDreg = 0;
	m_bJump = FALSE;
	m_uPipe = (Uint8)FetchLine(m_R[15]);
	m_R[15]++;
}

//
// bitmap
//

// the layout of the screen in ram: the row of eight pixels at x,y starts at
// base + m_PlotX[x / 8] + m_PlotY[y]
void SNGsu::UpdatePlot()
{
	Uint32 uBpp, uHeight;

	switch (m_uSCMR & 3)
	{
	case 0:  uBpp = 2; break;
	case 3:  uBpp = 8; break;
	default: uBpp = 4; break;
	}
	uHeight = ((m_uSCMR >> 2) & 1) | ((m_uSCMR >> 4) & 2);
	if (m_uPOR & 0x10) uHeight = 3;
	m_uPlotBase = (Uint32)m_uSCBR << 10;

	if (uBpp == m_uPlotBpp && uHeight == m_uPlotHeight) return;
	m_uPlotBpp = uBpp;
	m_uPlotHeight = uHeight;

	Uint32 uTile = uBpp * 8;		// bytes
	Uint32 uColumn = (uHeight == 0) ? 16 : (uHeight == 1) ? 20 : 24;	// tiles
	for (Uint32 c = 0; c < 32; c++)
	{
		m_PlotX[c] = ((uHeight == 3) ? ((c & 16) << 4) + (c & 15) : c * uColumn) * uTile;
	}
	for (Uint32 y = 0; y < 256; y++)
	{
		m_PlotY[y] = ((uHeight == 3) ? ((y & 0x80) << 2) + ((y & 0x78) << 1) : y >> 3) * uTile + (y & 7) * 2;
	}
}

// writes the collected pixels (uMask) of a row: planes 0-3 in uLow, 4-7 in uHigh
SNGSU_NOINLINE void SNGsu::FlushPlot(Uint32 uAddr, Uint32 uLow, Uint32 uHigh, Uint32 uMask)
{
	for (Uint32 uPlane = 0; uPlane < m_uPlotBpp; uPlane += 2)
	{
		Uint32 uBits = ((uPlane < 4) ? uLow : uHigh) >> ((uPlane & 2) * 8);
		Uint32 uByte = (uAddr + uPlane * 8) & m_uRamMask;
		Uint32 uNext = (uAddr + uPlane * 8 + 1) & m_uRamMask;

		m_pRam[uByte] = (Uint8)((m_pRam[uByte] & ~uMask) | (uBits & uMask));
		m_pRam[uNext] = (Uint8)((m_pRam[uNext] & ~uMask) | ((uBits >> 8) & uMask));
	}
}

Uint8 SNGsu::ReadPixel()
{
	Uint32 x = m_R[1] & 0xFF;
	Uint32 y = m_R[2] & 0xFF;
	Uint32 uAddr = m_uPlotBase + m_PlotX[x >> 3] + m_PlotY[y];
	Uint32 uBit = 0x80 >> (x & 7);
	Uint32 uColor = 0;

	for (Uint32 uPlane = 0; uPlane < m_uPlotBpp; uPlane++)
	{
		if (ReadRam(uAddr + (uPlane >> 1) * 0x10 + (uPlane & 1)) & uBit)
			uColor |= 1u << uPlane;
	}
	return (Uint8)uColor;
}

void SNGsu::SetColor(Uint32 uData)
{
	uData &= 0xFF;
	if (m_uPOR & 0x04) uData = (uData & 0xF0) | (uData >> 4);			// high nibble
	if (m_uPOR & 0x08) uData = (m_uCOLR & 0xF0) | (uData & 0x0F);		// freeze high
	m_uCOLR = (Uint8)uData;
}

//
// execution
//

void SNGsu::Run(Int32 nCyclesBudget)
{
	if (!m_bGo)
	{
		m_iBudget = 0;
		return;
	}

	Int32 iCarry = m_iBudget;		// budget left over from the previous call
	m_iBudget += nCyclesBudget;

	if (m_iBudget <= 0) return;

	// master clocks per gsu cycle: 2 at 10.7MHz
	Int32 iClockShift = (m_uCLSR & 1) ? 0 : 1;

	// stop once the cycles cover the budget (rounded up to a whole gsu cycle).
	// Every instruction that leaves the gsu running fetches the next opcode, so
	// each one takes at least one cycle
	Int32 nTarget = (m_iBudget + (1 << iClockShift) - 1) >> iClockShift;

	Uint16 * const R = m_R;			// R15 always holds r15 between instructions
	Uint32 r15 = m_R[15];
	Int32  nLeft = nTarget;
	Uint32 uOp = m_uPipe;			// the prefetched opcode
	Uint32 uState = (Uint32)((m_uAlt & 3) | (m_bB ? 4 : 0)) << 8;
	Uint32 s = m_uSreg, d = m_uDreg;

	// flags: Z is set when vZ is 0, S and OV are bit 15 of vS and vOV
	Uint32 vZ = m_bZ ? 0 : 1, vS = m_bS ? 0x8000 : 0, vOV = m_bOV ? 0x8000 : 0;
	Uint32 uCY = m_bCY ? 1 : 0;

	// the code line
	const Uint8 *pLine = NULL;
	Uint32 uLine = SNGSU_NONE;
	Int32  nLineCost = 0;

	// the plot row
	Uint32 uRow = SNGSU_NONE, uRowLow = 0, uRowHigh = 0, uRowMask = 0;

	Uint32 uTemp, uValue;

#define GSU_FETCH(_out) \
	do { \
		if (SNGSU_LIKELY((r15 & 0xFFF0u) == uLine)) \
		{ \
			_out = pLine[r15 & 15]; \
			nLeft -= nLineCost; \
		} else \
		{ \
			/* code in ram may be what a plot row is about to change */ \
			if (SNGSU_UNLIKELY(m_uPBR >= 0x70)) GSU_FLUSH(); \
			Uint32 _uFetched = FetchLine(r15); \
			_out = _uFetched & 0xFF; \
			nLeft -= (Int32)(_uFetched >> 8); \
			pLine = m_pLine; uLine = m_uLine; nLineCost = m_nLineCost; \
		} \
		r15 = (r15 + 1) & 0xFFFF; \
		R[15] = (Uint16)r15; \
	} while (0)

#define GSU_FLUSH() \
	do { \
		if (SNGSU_UNLIKELY(uRowMask != 0)) { FlushPlot(uRow, uRowLow, uRowHigh, uRowMask); uRowMask = 0; } \
		uRow = SNGSU_NONE; \
	} while (0)

#if SNGSU_THREADED
#define GSU_LABEL(_n)	&&op_##_n,
	static const void * const kLabels[GSUOP_NUM] = { SNGSU_OPS(GSU_LABEL) };
#undef GSU_LABEL
#define GSU_CASE(_n)	op_##_n:
#define GSU_DISPATCH()	goto *kLabels[_GsuOps[uState | uOp]]
#else
#define GSU_CASE(_n)	case GSUOP_##_n:
#define GSU_DISPATCH()	goto dispatch
#endif

	// fetch the next opcode and go on; the prefix state stays
#define GSU_NEXT_PREFIXED() \
	do { \
		GSU_FETCH(uOp); \
		if (SNGSU_UNLIKELY(nLeft <= 0)) goto done; \
		GSU_DISPATCH(); \
	} while (0)

	// ... and the prefix state ends, as after every other instruction
#define GSU_NEXT() \
	do { \
		uState = 0; s = 0; d = 0; \
		GSU_NEXT_PREFIXED(); \
	} while (0)

	// ... after writing register _r, which may be a jump
#define GSU_NEXT_WROTE(_r) \
	do { \
		if (SNGSU_UNLIKELY((_r) == 15)) goto jump; \
		GSU_NEXT(); \
	} while (0)

#define GSU_RS			((Uint32)R[s])
#define GSU_RN			((Uint32)R[uOp & 15])
#define GSU_SZ(_v)		(vZ = (_v) & 0xFFFF, vS = (_v))
#define GSU_RAMADDR(_a)	(((Uint32)m_uRAMBR << 16) | (_a))

	// an instruction with result uValue in the destination register, and S and Z from it
#define GSU_RESULT(_v) \
	do { \
		uValue = (_v); \
		R[d] = (Uint16)uValue; \
		GSU_SZ(uValue); \
		GSU_NEXT_WROTE(d); \
	} while (0)

#define GSU_ADD(_op2, _carry) \
	do { \
		Uint32 _a = GSU_RS, _b = (_op2), _r = _a + _b + (_carry); \
		vOV = ~(_a ^ _b) & (_b ^ _r); \
		uCY = _r >> 16; \
		GSU_RESULT(_r); \
	} while (0)

#define GSU_SUB_FLAGS(_op2, _borrow) \
	Uint32 _a = GSU_RS, _b = (_op2), _r = _a - _b - (_borrow); \
	vOV = (_a ^ _b) & (_a ^ _r); \
	uCY = (_r >> 31) ^ 1;

#define GSU_SUB(_op2, _borrow) \
	do { GSU_SUB_FLAGS(_op2, _borrow) GSU_RESULT(_r); } while (0)

#define GSU_READ_WORD(_addr, _out) \
	do { \
		GSU_FLUSH(); \
		Uint32 _a = (_addr); \
		_out = m_pRam ? (Uint32)m_pRam[_a & m_uRamMask] | ((Uint32)m_pRam[(_a ^ 1) & m_uRamMask] << 8) : 0; \
	} while (0)

#define GSU_WRITE_WORD(_addr, _val) \
	do { \
		GSU_FLUSH(); \
		Uint32 _a = (_addr), _v = (_val); \
		if (m_pRam) { m_pRam[_a & m_uRamMask] = (Uint8)_v; m_pRam[(_a ^ 1) & m_uRamMask] = (Uint8)(_v >> 8); } \
	} while (0)

#define GSU_BRANCH(_n, _cond) \
	GSU_CASE(_n) \
	{ \
		GSU_FETCH(uTemp); \
		if (_cond) \
		{ \
			uValue = (r15 + (Uint32)(Int32)(Int8)uTemp) & 0xFFFF; \
			/* the delay slot; the prefix state stays */ \
			GSU_FETCH(uOp); \
			r15 = uValue; \
			R[15] = (Uint16)r15; \
			if (SNGSU_UNLIKELY(nLeft <= 0)) goto done; \
			GSU_DISPATCH(); \
		} \
		GSU_NEXT_PREFIXED(); \
	}

#if SNGSU_THREADED
	GSU_DISPATCH();
#else
dispatch:
	switch (_GsuOps[uState | uOp])
	{
#endif

	GSU_CASE(STOP)
		m_bGo = FALSE;
		m_bIRQ = TRUE;
		GSU_FLUSH();
		// STOP ran once the cycles before it were less than the target, i.e. once
		// the budget exceeded them: carry + x > stop cycles in master clocks
		m_iStopOffset = ((nTarget - nLeft) << iClockShift) - iCarry;
		uState = 0; s = 0; d = 0;
		uOp = ReadBus(m_uPBR, r15);
		r15 = (r15 + 1) & 0xFFFF;
		goto done;

	GSU_CASE(NOP)
		GSU_NEXT();

	GSU_CASE(CACHE)
		if (m_uCBR != (r15 & 0xFFF0u))
		{
			FlushCache((Uint16)r15);
			uLine = SNGSU_NONE;
		}
		GSU_NEXT();

	GSU_CASE(LSR)
		uTemp = GSU_RS;
		uCY = uTemp & 1;
		GSU_RESULT(uTemp >> 1);

	GSU_CASE(ROL)
		uTemp = (GSU_RS << 1) | uCY;
		uCY = uTemp >> 16;
		GSU_RESULT(uTemp);

	GSU_BRANCH(BRA, TRUE)
	GSU_BRANCH(BGE, !((vS ^ vOV) & 0x8000))
	GSU_BRANCH(BLT,  ((vS ^ vOV) & 0x8000))
	GSU_BRANCH(BNE, vZ != 0)
	GSU_BRANCH(BEQ, vZ == 0)
	GSU_BRANCH(BPL, !(vS & 0x8000))
	GSU_BRANCH(BMI,  (vS & 0x8000))
	GSU_BRANCH(BCC, !uCY)
	GSU_BRANCH(BCS,  uCY)
	GSU_BRANCH(BVC, !(vOV & 0x8000))
	GSU_BRANCH(BVS,  (vOV & 0x8000))

	// prefixes
	GSU_CASE(TO)
		d = uOp & 15;
		GSU_NEXT_PREFIXED();

	GSU_CASE(WITH)
		s = d = uOp & 15;
		uState |= 4 << 8;
		GSU_NEXT_PREFIXED();

	GSU_CASE(FROM)
		s = uOp & 15;
		GSU_NEXT_PREFIXED();

	GSU_CASE(ALT1)
		uState = (uState & (4 << 8)) | (1 << 8);
		GSU_NEXT_PREFIXED();

	GSU_CASE(ALT2)
		uState = (uState & (4 << 8)) | (2 << 8);
		GSU_NEXT_PREFIXED();

	GSU_CASE(ALT3)
		uState = (uState & (4 << 8)) | (3 << 8);
		GSU_NEXT_PREFIXED();

	GSU_CASE(MOVE)
		uTemp = uOp & 15;
		R[uTemp] = (Uint16)GSU_RS;
		GSU_NEXT_WROTE(uTemp);

	GSU_CASE(MOVES)
		uTemp = GSU_RN;
		vOV = uTemp << 8;		// OV is bit 7
		GSU_RESULT(uTemp);

	// memory
	GSU_CASE(STW)
		GSU_WRITE_WORD(GSU_RAMADDR(GSU_RN), GSU_RS);
		nLeft -= 2;
		GSU_NEXT();

	GSU_CASE(STB)
		GSU_FLUSH();
		if (m_pRam) m_pRam[GSU_RAMADDR(GSU_RN) & m_uRamMask] = (Uint8)GSU_RS;
		nLeft -= 1;
		GSU_NEXT();

	GSU_CASE(LDW)
		m_uRamAddr = (Uint16)GSU_RN;
		GSU_READ_WORD(GSU_RAMADDR(GSU_RN), uValue);
		R[d] = (Uint16)uValue;
		nLeft -= 4;
		GSU_NEXT_WROTE(d);

	GSU_CASE(LDB)
		m_uRamAddr = (Uint16)GSU_RN;
		GSU_FLUSH();
		R[d] = (Uint16)(m_pRam ? m_pRam[GSU_RAMADDR(GSU_RN) & m_uRamMask] : 0);
		nLeft -= 3;
		GSU_NEXT_WROTE(d);

	GSU_CASE(SBK)
		GSU_WRITE_WORD(GSU_RAMADDR(m_uRamAddr), GSU_RS);
		nLeft -= 2;
		GSU_NEXT();

	GSU_CASE(LMS)
		GSU_FETCH(uTemp);
		uTemp <<= 1;
		goto load_n;

	GSU_CASE(LM)
		GSU_FETCH(uTemp);
		GSU_FETCH(uValue);
		uTemp |= uValue << 8;
	load_n:
		m_uRamAddr = (Uint16)uTemp;
		GSU_READ_WORD(GSU_RAMADDR(uTemp), uValue);
		uTemp = uOp & 15;
		R[uTemp] = (Uint16)uValue;
		nLeft -= 4;
		GSU_NEXT_WROTE(uTemp);

	GSU_CASE(SMS)
		GSU_FETCH(uTemp);
		uTemp <<= 1;
		goto store_n;

	GSU_CASE(SM)
		GSU_FETCH(uTemp);
		GSU_FETCH(uValue);
		uTemp |= uValue << 8;
	store_n:
		GSU_WRITE_WORD(GSU_RAMADDR(uTemp), GSU_RN);
		nLeft -= 2;
		GSU_NEXT();

	GSU_CASE(IBT)
		GSU_FETCH(uValue);
		uTemp = uOp & 15;
		R[uTemp] = (Uint16)(Int32)(Int8)uValue;
		GSU_NEXT_WROTE(uTemp);

	GSU_CASE(IWT)
		GSU_FETCH(uTemp);
		GSU_FETCH(uValue);
		uValue = uTemp | (uValue << 8);
		uTemp = uOp & 15;
		R[uTemp] = (Uint16)uValue;
		GSU_NEXT_WROTE(uTemp);

	// flow
	GSU_CASE(LOOP)
		uValue = (R[12] - 1) & 0xFFFF;
		R[12] = (Uint16)uValue;
		GSU_SZ(uValue);
		if (SNGSU_LIKELY(uValue != 0))
		{
			R[15] = R[13];
			goto jump;
		}
		GSU_NEXT();

	GSU_CASE(LINK)
		R[11] = (Uint16)(r15 + (uOp & 15));
		GSU_NEXT();

	GSU_CASE(JMP)
		R[15] = R[uOp & 15];
		goto jump;

	GSU_CASE(LJMP)
		uTemp = GSU_RS;				// the address
		uValue = GSU_RN & 0x7F;		// the bank
		GSU_FETCH(uOp);				// the delay slot, from the old bank
		m_uPBR = (Uint8)uValue;
		FlushCache((Uint16)uTemp);
		UpdateFetch();
		uLine = SNGSU_NONE;
		r15 = uTemp;
		R[15] = (Uint16)r15;
		uState = 0; s = 0; d = 0;
		if (SNGSU_UNLIKELY(nLeft <= 0)) goto done;
		GSU_DISPATCH();

	// arithmetic
	GSU_CASE(ADD)	GSU_ADD(GSU_RN, 0);
	GSU_CASE(ADC)	GSU_ADD(GSU_RN, uCY);
	GSU_CASE(ADDI)	GSU_ADD(uOp & 15, 0);
	GSU_CASE(ADCI)	GSU_ADD(uOp & 15, uCY);
	GSU_CASE(SUB)	GSU_SUB(GSU_RN, 0);
	GSU_CASE(SBC)	GSU_SUB(GSU_RN, uCY ^ 1);
	GSU_CASE(SUBI)	GSU_SUB(uOp & 15, 0);
	GSU_CASE(CMP)
		{
			GSU_SUB_FLAGS(GSU_RN, 0)
			GSU_SZ(_r);
		}
		GSU_NEXT();

	GSU_CASE(MERGE)
		uValue = (R[7] & 0xFF00u) | (R[8] >> 8);
		R[d] = (Uint16)uValue;
		vS  = (uValue & 0x8080) ? 0x8000 : 0;
		vOV = (uValue & 0xC0C0) ? 0x8000 : 0;
		uCY = (uValue & 0xE0E0) ? 1 : 0;
		vZ  = (uValue & 0xF0F0) ? 0 : 1;
		GSU_NEXT_WROTE(d);

	GSU_CASE(AND)	GSU_RESULT(GSU_RS & GSU_RN);
	GSU_CASE(BIC)	GSU_RESULT(GSU_RS & ~GSU_RN & 0xFFFF);
	GSU_CASE(ANDI)	GSU_RESULT(GSU_RS & (uOp & 15));
	GSU_CASE(BICI)	GSU_RESULT(GSU_RS & ~(uOp & 15) & 0xFFFF);
	GSU_CASE(OR)	GSU_RESULT(GSU_RS | GSU_RN);
	GSU_CASE(XOR)	GSU_RESULT(GSU_RS ^ GSU_RN);
	GSU_CASE(ORI)	GSU_RESULT(GSU_RS | (uOp & 15));
	GSU_CASE(XORI)	GSU_RESULT(GSU_RS ^ (uOp & 15));

	// (the slow multiplier takes one more cycle, unless CFGR selects the fast one)
#define GSU_MULT(_v) \
	do { \
		uValue = (Uint32)(_v); \
		nLeft -= (m_uCFGR & 0x20) ? 0 : 1; \
		GSU_RESULT(uValue); \
	} while (0)

	GSU_CASE(MULT)		GSU_MULT((Int8)GSU_RS * (Int8)GSU_RN);
	GSU_CASE(UMULT)		GSU_MULT((Uint8)GSU_RS * (Uint8)GSU_RN);
	GSU_CASE(MULTI)		GSU_MULT((Int8)GSU_RS * (Int32)(uOp & 15));
	GSU_CASE(UMULTI)	GSU_MULT((Uint8)GSU_RS * (uOp & 15));

	GSU_CASE(LMULT)
		uTemp = (Uint32)((Int32)(Int16)GSU_RS * (Int32)(Int16)R[6]);
		R[4] = (Uint16)uTemp;
		goto product;

	GSU_CASE(FMULT)
		uTemp = (Uint32)((Int32)(Int16)GSU_RS * (Int32)(Int16)R[6]);
	product:
		uCY = (uTemp >> 15) & 1;
		nLeft -= (m_uCFGR & 0x20) ? 3 : 7;
		GSU_RESULT(uTemp >> 16);

	GSU_CASE(SWAP)
		uTemp = GSU_RS;
		GSU_RESULT(((uTemp >> 8) | (uTemp << 8)) & 0xFFFF);

	GSU_CASE(NOT)	GSU_RESULT(~GSU_RS & 0xFFFF);
	GSU_CASE(SEX)	GSU_RESULT((Uint32)(Int32)(Int8)GSU_RS & 0xFFFF);

	GSU_CASE(ASR)
		uTemp = GSU_RS;
		uCY = uTemp & 1;
		GSU_RESULT((uTemp >> 1) | (uTemp & 0x8000));

	GSU_CASE(DIV2)
		uTemp = GSU_RS;
		uCY = uTemp & 1;
		GSU_RESULT((uTemp == 0xFFFF) ? 0 : (uTemp >> 1) | (uTemp & 0x8000));

	GSU_CASE(ROR)
		uTemp = GSU_RS | (uCY << 16);
		uCY = uTemp & 1;
		GSU_RESULT(uTemp >> 1);

	// (S is bit 7 for these two)
	GSU_CASE(LOB)
		uValue = GSU_RS & 0xFF;
		goto byte_result;

	GSU_CASE(HIB)
		uValue = GSU_RS >> 8;
	byte_result:
		R[d] = (Uint16)uValue;
		vZ = uValue;
		vS = uValue << 8;
		GSU_NEXT_WROTE(d);

	GSU_CASE(INC)
		uValue = (GSU_RN + 1) & 0xFFFF;
		R[uOp & 15] = (Uint16)uValue;
		GSU_SZ(uValue);
		GSU_NEXT();

	GSU_CASE(DEC)
		uValue = (GSU_RN - 1) & 0xFFFF;
		R[uOp & 15] = (Uint16)uValue;
		GSU_SZ(uValue);
		GSU_NEXT();

	// rom data
	GSU_CASE(RAMB)
		m_uRAMBR = (Uint8)(GSU_RS & 1);
		GSU_NEXT();

	GSU_CASE(ROMB)
		m_uROMBR = (Uint8)GSU_RS;
		GSU_NEXT();

	GSU_CASE(GETC)
		if (m_uROMBR >= 0x70) GSU_FLUSH();
		SetColor(ReadBus(m_uROMBR, R[14]));
		nLeft -= 1;
		GSU_NEXT();

#define GSU_GETBYTE() \
	do { \
		if (m_uROMBR >= 0x70) GSU_FLUSH(); \
		uTemp = ReadBus(m_uROMBR, R[14]); \
		nLeft -= 1; \
	} while (0)

	GSU_CASE(GETB)
		GSU_GETBYTE();
		R[d] = (Uint16)uTemp;
		GSU_NEXT_WROTE(d);

	GSU_CASE(GETBH)
		GSU_GETBYTE();
		R[d] = (Uint16)((GSU_RS & 0x00FF) | (uTemp << 8));
		GSU_NEXT_WROTE(d);

	GSU_CASE(GETBL)
		GSU_GETBYTE();
		R[d] = (Uint16)((GSU_RS & 0xFF00) | uTemp);
		GSU_NEXT_WROTE(d);

	GSU_CASE(GETBS)
		GSU_GETBYTE();
		R[d] = (Uint16)(Int32)(Int8)uTemp;
		GSU_NEXT_WROTE(d);

	// bitmap
	GSU_CASE(COLOR)
		SetColor(GSU_RS);
		GSU_NEXT();

	GSU_CASE(CMODE)
		GSU_FLUSH();
		m_uPOR = (Uint8)(GSU_RS & 0x1F);
		UpdatePlot();
		GSU_NEXT();

	GSU_CASE(PLOT)
		{
			Uint32 x = R[1] & 0xFF;
			Uint32 y = R[2] & 0xFF;
			Uint32 uColor = m_uCOLR;
			Uint32 uTest;

			R[1]++;
			nLeft -= 1;

			if (SNGSU_LIKELY(m_uPlotBpp != 8))
			{
				// dither: odd pixels use the high nibble
				if ((m_uPOR & 0x02) && ((x ^ y) & 1)) uColor >>= 4;
				uColor &= (m_uPlotBpp == 2) ? 0x03 : 0x0F;
				uTest = uColor;
			} else
			{
				uTest = (m_uPOR & 0x08) ? (uColor & 0x0F) : uColor;
			}

			// transparent: color 0 is not plotted
			if ((uTest != 0 || (m_uPOR & 0x01)) && m_pRam)
			{
				Uint32 uAddr = m_uPlotBase + m_PlotX[x >> 3] + m_PlotY[y];
				Uint32 uShift = x & 7;
				Uint32 uBit = 0x80u >> uShift;
				Uint32 uKeep = ~(uBit * 0x01010101u);

				if (uAddr != uRow)
				{
					GSU_FLUSH();
					uRow = uAddr;
				}
				uRowMask |= uBit;
				uRowLow  = (uRowLow  & uKeep) | (_GsuSpread[uColor & 15] >> uShift);
				uRowHigh = (uRowHigh & uKeep) | (_GsuSpread[uColor >> 4] >> uShift);
			}
		}
		GSU_NEXT();

	GSU_CASE(RPIX)
		GSU_FLUSH();
		nLeft -= 20;
		GSU_RESULT(ReadPixel());

#if !SNGSU_THREADED
	}
#endif

	// the instruction wrote R15: fetch the delay slot, then go there
jump:
	uValue = R[15];
	uState = 0; s = 0; d = 0;
	GSU_FETCH(uOp);
	r15 = uValue;
	R[15] = (Uint16)r15;
	if (SNGSU_UNLIKELY(nLeft <= 0)) goto done;
	GSU_DISPATCH();

done:
	GSU_FLUSH();

	m_R[15] = (Uint16)r15;
	m_uPipe = (Uint8)uOp;
	m_bZ = (vZ == 0); m_bCY = (uCY != 0); m_bS = (vS & 0x8000) != 0; m_bOV = (vOV & 0x8000) != 0;
	m_uAlt = (Uint8)((uState >> 8) & 3); m_bB = (uState & (4 << 8)) != 0;
	m_uSreg = (Uint8)s; m_uDreg = (Uint8)d;
	m_bJump = FALSE;

	if (m_bGo)
	{
		m_iBudget -= (nTarget - nLeft) << iClockShift;
	} else
	{
		m_iBudget = 0;
	}
	m_nCycles = 0;

#undef GSU_GETBYTE
#undef GSU_MULT
#undef GSU_BRANCH
#undef GSU_WRITE_WORD
#undef GSU_READ_WORD
#undef GSU_SUB
#undef GSU_SUB_FLAGS
#undef GSU_ADD
#undef GSU_RESULT
#undef GSU_RAMADDR
#undef GSU_SZ
#undef GSU_RN
#undef GSU_RS
#undef GSU_NEXT_WROTE
#undef GSU_NEXT
#undef GSU_NEXT_PREFIXED
#undef GSU_DISPATCH
#undef GSU_CASE
#undef GSU_FLUSH
#undef GSU_FETCH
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
