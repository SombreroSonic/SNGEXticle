//
// Game Boy cpu (SM83).
//
// Every memory access and every internal delay advances the clock by one machine cycle before it
// takes effect, so reads and writes happen at the right moment within an instruction.
//

#include <stdlib.h>
#include "types.h"
#include "gb.h"

// the flags are kept apart: uZero is a value that is 0 when Z is set, the others are 0 or 1
#define GBF_PACK()		((uZero ? 0 : 0x80) | (uSub << 6) | (uHalf << 5) | (uCarry << 4))
#define GBF_UNPACK(_f)	{uZero = ((_f) & 0x80) ^ 0x80; uSub = ((_f) >> 6) & 1; uHalf = ((_f) >> 5) & 1; uCarry = ((_f) >> 4) & 1;}

#define IDLE()			Tick(iCycle)

#define READ8(_dst, _addr)									\
	{														\
		Uint32 _a = (_addr);								\
		const Uint8 *_p;									\
		Tick(iCycle);									\
		_p = m_pRead[_a >> 12];								\
		if (FAST && !_p && !_IsSteady(_a)) uIdlePC = ~0u;	\
		_dst = _p ? _p[_a & 0xFFF] : ReadSlow(_a);			\
	}

#define WRITE8(_addr, _data)								\
	{														\
		Uint32 _a = (_addr);								\
		Uint8 _d = (Uint8)(_data);							\
		Uint8 *_p;											\
		Tick(iCycle);									\
		_p = m_pWrite[_a >> 12];							\
		if (FAST && !(_p && _p[_a & 0xFFF] == _d)) uIdlePC = ~0u;	\
		if (_p) _p[_a & 0xFFF] = _d; else WriteSlow(_a, _d);	\
	}

#define FETCH8(_dst)	{READ8(_dst, uPC); uPC = (uPC + 1) & 0xFFFF;}
#define FETCH16(_dst)	{Uint32 _lo, _hi; FETCH8(_lo); FETCH8(_hi); _dst = _lo | (_hi << 8);}

#define PUSH16(_hi, _lo)									\
	{														\
		uSP = (uSP - 1) & 0xFFFF; WRITE8(uSP, _hi);			\
		uSP = (uSP - 1) & 0xFFFF; WRITE8(uSP, _lo);			\
	}
#define POP16(_hi, _lo)										\
	{														\
		READ8(_lo, uSP); uSP = (uSP + 1) & 0xFFFF;			\
		READ8(_hi, uSP); uSP = (uSP + 1) & 0xFFFF;			\
	}

// Idle loops (only with GBHACK_IDLE): if nothing in memory and no register differs from one pass of a
// loop to the next, every following pass is the same too, until the next event. uIdlePC is the start
// of the loop that is being watched; whatever may make the next pass different clears it.
#define IDLELOOP(_back)										\
	if (FAST && bIdle && (_back))							\
	{														\
		Uint32 _regs = uA | (uB << 8) | (uC << 16) | (uD << 24), _regs2 = uE | (uH << 8) | (uL << 16);	\
		Uint32 _flags = uZero | (uSub << 8) | (uHalf << 9) | (uCarry << 10) | (uSP << 16);		\
		if (uPC == uIdlePC && _regs == uIdleRegs && _regs2 == uIdleRegs2 && _flags == uIdleFlags && m_iNextEvent == iIdleEvent)	\
		{													\
			Int32 _period = S.iNow - iIdleTime, _left = m_iNextEvent - 1 - S.iNow;	\
			if (_left >= _period && _period > 0) S.iNow += _left / _period * _period;	\
		}													\
		uIdlePC = uPC; uIdleRegs = _regs; uIdleRegs2 = _regs2; uIdleFlags = _flags; iIdleTime = S.iNow; iIdleEvent = m_iNextEvent;	\
	}

#define BC()			((uB << 8) | uC)
#define DE()			((uD << 8) | uE)
#define HL()			((uH << 8) | uL)
#define SETHL(_v)		{uH = ((_v) >> 8) & 0xFF; uL = (_v) & 0xFF;}

// 8-bit arithmetic with the accumulator
#define ADD8(_v, _c)										\
	{														\
		Uint32 _x = (_v), _cy = (_c);						\
		Uint32 _r = uA + _x + _cy;							\
		uHalf  = ((uA ^ _x ^ _r) >> 4) & 1;					\
		uCarry = _r >> 8;									\
		uSub = 0; uA = uZero = _r & 0xFF;					\
	}
#define SUBTRACT(_v, _c)									\
		Uint32 _x = (_v), _cy = (_c);						\
		Uint32 _r = uA - _x - _cy;							\
		uHalf  = ((uA ^ _x ^ _r) >> 4) & 1;					\
		uCarry = (_r >> 8) & 1;								\
		uSub = 1; uZero = _r & 0xFF;
#define SUB8(_v, _c)	{SUBTRACT(_v, _c); uA = uZero;}
#define CP8(_v)			{SUBTRACT(_v, 0);}
#define AND8(_v)		{uA &= (_v); uZero = uA; uSub = 0; uHalf = 1; uCarry = 0;}
#define XOR8(_v)		{uA ^= (_v); uZero = uA; uSub = uHalf = uCarry = 0;}
#define OR8(_v)			{uA |= (_v); uZero = uA; uSub = uHalf = uCarry = 0;}
#define INC8(_r)		{_r = (_r + 1) & 0xFF; uZero = _r; uSub = 0; uHalf = (_r & 15) == 0;}
#define DEC8(_r)		{_r = (_r - 1) & 0xFF; uZero = _r; uSub = 1; uHalf = (_r & 15) == 15;}

#define ADDHL(_v)											\
	{														\
		Uint32 _x = (_v), _hl = HL(), _r = _hl + _x;		\
		uHalf  = ((_hl ^ _x ^ _r) >> 12) & 1;				\
		uCarry = _r >> 16;									\
		uSub = 0; SETHL(_r); IDLE();						\
	}
// SP + signed byte: the flags come from the low byte
#define ADDSP(_dst)											\
	{														\
		Uint32 _x;											\
		FETCH8(_x);											\
		uHalf  = ((uSP & 0x0F) + (_x & 0x0F)) >> 4;			\
		uCarry = ((uSP & 0xFF) + _x) >> 8;					\
		uZero = 1; uSub = 0;								\
		_dst = (uSP + (Uint32)(Int32)(Int8)_x) & 0xFFFF;	\
	}

#define INC16(_hi, _lo)	{Uint32 _r = ((_hi << 8) | _lo) + 1; _hi = (_r >> 8) & 0xFF; _lo = _r & 0xFF; IDLE();}
#define DEC16(_hi, _lo)	{Uint32 _r = ((_hi << 8) | _lo) - 1; _hi = (_r >> 8) & 0xFF; _lo = _r & 0xFF; IDLE();}

#define JR(_cond)	{Uint32 _x; FETCH8(_x); if (_cond) {uPC = (uPC + (Uint32)(Int32)(Int8)_x) & 0xFFFF; IDLE(); IDLELOOP(_x & 0x80);}}
#define JP(_cond)	{Uint32 _x; FETCH16(_x); if (_cond) {Uint32 _back = uPC - _x; uPC = _x; IDLE(); IDLELOOP(_back < 128);}}
#define CALL(_cond)	{Uint32 _x; FETCH16(_x); if (_cond) {IDLE(); PUSH16(uPC >> 8, uPC & 0xFF); uPC = _x;}}
#define RET()		{Uint32 _lo, _hi; POP16(_hi, _lo); uPC = (_hi << 8) | _lo; IDLE();}
#define RETCC(_cond) {IDLE(); if (_cond) RET();}
#define RST(_addr)	{IDLE(); PUSH16(uPC >> 8, uPC & 0xFF); uPC = _addr;}

#define LDROW(_op, _dst)									\
	case _op + 0: _dst = uB; break;							\
	case _op + 1: _dst = uC; break;							\
	case _op + 2: _dst = uD; break;							\
	case _op + 3: _dst = uE; break;							\
	case _op + 4: _dst = uH; break;							\
	case _op + 5: _dst = uL; break;							\
	case _op + 6: READ8(_dst, HL()); break;					\
	case _op + 7: _dst = uA; break;

#define ALUROW(_op, _imm, _do)								\
	case _op + 0: _do(uB); break;							\
	case _op + 1: _do(uC); break;							\
	case _op + 2: _do(uD); break;							\
	case _op + 3: _do(uE); break;							\
	case _op + 4: _do(uH); break;							\
	case _op + 5: _do(uL); break;							\
	case _op + 6: {Uint32 _m; READ8(_m, HL()); _do(_m);} break;	\
	case _op + 7: _do(uA); break;							\
	case _imm:    {Uint32 _m; FETCH8(_m); _do(_m);} break;

#define DO_ADD(_v)	ADD8(_v, 0)
#define DO_ADC(_v)	ADD8(_v, uCarry)
#define DO_SUB(_v)	SUB8(_v, 0)
#define DO_SBC(_v)	SUB8(_v, uCarry)

// reads that give the same value until the next event, apart from memory with a pointer: video and
// sprite ram, the display's and the interrupt registers, and the high ram
static inline Bool _IsSteady(Uint32 uAddr)
{
	return uAddr >= 0xFF80 || (uAddr >= 0xFF40 && uAddr <= 0xFF4B) || uAddr == 0xFF0F || (uAddr >= 0x8000 && uAddr < 0xA000);
}

void GbSystem::Execute()
{
	if (m_uHacks & (GBHACK_IDLE | GBHACK_SINGLE)) ExecuteCpu<TRUE>(); else ExecuteCpu<FALSE>();
}

// FAST: with GBHACK_IDLE and GBHACK_SINGLE
template <Bool FAST> void GbSystem::ExecuteCpu()
{
	GbStateT &S = m_State;
	Uint32 uA = S.Cpu.A, uB = S.Cpu.B, uC = S.Cpu.C, uD = S.Cpu.D, uE = S.Cpu.E, uH = S.Cpu.H, uL = S.Cpu.L;
	Uint32 uSP = S.Cpu.SP, uPC = S.Cpu.PC;
	Uint32 uZero, uSub, uHalf, uCarry;
	Uint32 uOp;
	Bool bSingle = FAST && (m_uHacks & GBHACK_SINGLE);
	Bool bIdle = FAST && (m_uHacks & GBHACK_IDLE);
	Int32 iCycle = bSingle ? GB_MCYCLE : m_iCycle;		// a machine cycle; shorter at double speed
	Uint32 uIdlePC = ~0u, uIdleRegs = 0, uIdleRegs2 = 0, uIdleFlags = 0;
	Int32 iIdleTime = 0, iIdleEvent = 0;

	GBF_UNPACK(S.Cpu.F);

	while (!m_bFrameDone)
	{
		if (S.bHalt)
		{
			if (FAST) uIdlePC = ~0u;
			// a stopped cpu looks at the interrupts half a machine cycle earlier than a running one,
			// so its time is kept behind by that much
			if (S.bHalt == 1)
			{
				S.bHalt = 2;
				Tick(iCycle - iCycle / 2);
			}
			// nothing happens until the next event: go straight to it
			while (!(S.uIF & S.uIE) && !m_bFrameDone)
			{
				Int32 iWait = m_iNextEvent - S.iNow;
				Tick(iWait > iCycle ? (iWait + iCycle - 1) & ~(iCycle - 1) : iCycle);
			}
			if (!(S.uIF & S.uIE)) break;
			S.bHalt = FALSE;
			Tick(iCycle / 2);
			if (m_pCgb)
			{
				CgbHBlank();
				Tick(0);
			}
		} else
		{
			// fetching the opcode
			Tick(iCycle);
		}

		if (S.uIF & S.uIE)
		{
			if (S.bIme && !S.bEiDelay)
			{
				Uint32 uIrq, uBit;

				// the opcode that was just fetched is dropped
				S.bIme = FALSE;
				IDLE();
				uSP = (uSP - 1) & 0xFFFF;
				WRITE8(uSP, uPC >> 8);
				// the interrupt is chosen now: the write may have changed the enable register
				uIrq = S.uIF & S.uIE;
				uSP = (uSP - 1) & 0xFFFF;
				WRITE8(uSP, uPC & 0xFF);
				uPC = 0;
				for (uBit = 0; uBit < 5; uBit++)
				{
					if (uIrq & (1 << uBit))
					{
						S.uIF &= ~(1 << uBit);
						uPC = 0x40 + uBit * 8;
						break;
					}
				}
				IDLE();
				continue;
			}
		}
		S.bEiDelay = FALSE;

		{
			const Uint8 *pPage = m_pRead[uPC >> 12];
			uOp = pPage ? pPage[uPC & 0xFFF] : ReadSlow(uPC);
			uPC = (uPC + 1) & 0xFFFF;
		}
	decode:
		switch (uOp)
		{
		case 0x00: break;

		// 16-bit loads
		case 0x01: FETCH8(uC); FETCH8(uB); break;
		case 0x11: FETCH8(uE); FETCH8(uD); break;
		case 0x21: FETCH8(uL); FETCH8(uH); break;
		case 0x31: FETCH16(uSP); break;
		case 0x08:
			{
				Uint32 uAddr;
				FETCH16(uAddr);
				WRITE8(uAddr, uSP & 0xFF);
				WRITE8((uAddr + 1) & 0xFFFF, uSP >> 8);
			}
			break;
		case 0xF9: uSP = HL(); IDLE(); break;
		case 0xF8: {Uint32 uSum; ADDSP(uSum); SETHL(uSum); IDLE();} break;
		case 0xE8: {Uint32 uSum; ADDSP(uSum); uSP = uSum; IDLE(); IDLE();} break;

		// loads through register pairs
		case 0x02: WRITE8(BC(), uA); break;
		case 0x12: WRITE8(DE(), uA); break;
		case 0x22: {Uint32 uAddr = HL(); WRITE8(uAddr, uA); uAddr++; SETHL(uAddr);} break;
		case 0x32: {Uint32 uAddr = HL(); WRITE8(uAddr, uA); uAddr--; SETHL(uAddr);} break;
		case 0x0A: READ8(uA, BC()); break;
		case 0x1A: READ8(uA, DE()); break;
		case 0x2A: {Uint32 uAddr = HL(); READ8(uA, uAddr); uAddr++; SETHL(uAddr);} break;
		case 0x3A: {Uint32 uAddr = HL(); READ8(uA, uAddr); uAddr--; SETHL(uAddr);} break;

		// 16-bit arithmetic
		case 0x03: INC16(uB, uC); break;
		case 0x13: INC16(uD, uE); break;
		case 0x23: INC16(uH, uL); break;
		case 0x33: uSP = (uSP + 1) & 0xFFFF; IDLE(); break;
		case 0x0B: DEC16(uB, uC); break;
		case 0x1B: DEC16(uD, uE); break;
		case 0x2B: DEC16(uH, uL); break;
		case 0x3B: uSP = (uSP - 1) & 0xFFFF; IDLE(); break;
		case 0x09: ADDHL(BC()); break;
		case 0x19: ADDHL(DE()); break;
		case 0x29: ADDHL(HL()); break;
		case 0x39: ADDHL(uSP); break;

		// 8-bit increment, decrement, immediate load
		case 0x04: INC8(uB); break;
		case 0x0C: INC8(uC); break;
		case 0x14: INC8(uD); break;
		case 0x1C: INC8(uE); break;
		case 0x24: INC8(uH); break;
		case 0x2C: INC8(uL); break;
		case 0x3C: INC8(uA); break;
		case 0x34: {Uint32 uData; READ8(uData, HL()); INC8(uData); WRITE8(HL(), uData);} break;
		case 0x05: DEC8(uB); break;
		case 0x0D: DEC8(uC); break;
		case 0x15: DEC8(uD); break;
		case 0x1D: DEC8(uE); break;
		case 0x25: DEC8(uH); break;
		case 0x2D: DEC8(uL); break;
		case 0x3D: DEC8(uA); break;
		case 0x35: {Uint32 uData; READ8(uData, HL()); DEC8(uData); WRITE8(HL(), uData);} break;
		case 0x06: FETCH8(uB); break;
		case 0x0E: FETCH8(uC); break;
		case 0x16: FETCH8(uD); break;
		case 0x1E: FETCH8(uE); break;
		case 0x26: FETCH8(uH); break;
		case 0x2E: FETCH8(uL); break;
		case 0x3E: FETCH8(uA); break;
		case 0x36: {Uint32 uData; FETCH8(uData); WRITE8(HL(), uData);} break;

		// rotates of the accumulator (Z is always cleared)
		case 0x07: uCarry = uA >> 7; uA = ((uA << 1) | uCarry) & 0xFF; uZero = 1; uSub = uHalf = 0; break;
		case 0x0F: uCarry = uA & 1; uA = (uA >> 1) | (uCarry << 7); uZero = 1; uSub = uHalf = 0; break;
		case 0x17: {Uint32 uIn = uCarry; uCarry = uA >> 7; uA = ((uA << 1) | uIn) & 0xFF; uZero = 1; uSub = uHalf = 0;} break;
		case 0x1F: {Uint32 uIn = uCarry; uCarry = uA & 1; uA = (uA >> 1) | (uIn << 7); uZero = 1; uSub = uHalf = 0;} break;

		case 0x27:	// decimal adjust
			{
				Uint32 uAdjust = 0;
				if (uHalf || (!uSub && (uA & 15) > 9)) uAdjust = 0x06;
				if (uCarry || (!uSub && uA > 0x99)) {uAdjust |= 0x60; uCarry = 1;}
				uA = (uSub ? uA - uAdjust : uA + uAdjust) & 0xFF;
				uZero = uA;
				uHalf = 0;
			}
			break;
		case 0x2F: uA ^= 0xFF; uSub = uHalf = 1; break;
		case 0x37: uCarry = 1; uSub = uHalf = 0; break;
		case 0x3F: uCarry ^= 1; uSub = uHalf = 0; break;

		// jumps
		case 0x18: JR(TRUE); break;
		case 0x20: JR(uZero); break;
		case 0x28: JR(!uZero); break;
		case 0x30: JR(!uCarry); break;
		case 0x38: JR(uCarry); break;
		case 0xC3: JP(TRUE); break;
		case 0xC2: JP(uZero); break;
		case 0xCA: JP(!uZero); break;
		case 0xD2: JP(!uCarry); break;
		case 0xDA: JP(uCarry); break;
		case 0xE9: uPC = HL(); break;
		case 0xCD: CALL(TRUE); break;
		case 0xC4: CALL(uZero); break;
		case 0xCC: CALL(!uZero); break;
		case 0xD4: CALL(!uCarry); break;
		case 0xDC: CALL(uCarry); break;
		case 0xC9: RET(); break;
		case 0xC0: RETCC(uZero); break;
		case 0xC8: RETCC(!uZero); break;
		case 0xD0: RETCC(!uCarry); break;
		case 0xD8: RETCC(uCarry); break;
		case 0xD9: RET(); S.bIme = TRUE; break;
		case 0xC7: RST(0x00); break;
		case 0xCF: RST(0x08); break;
		case 0xD7: RST(0x10); break;
		case 0xDF: RST(0x18); break;
		case 0xE7: RST(0x20); break;
		case 0xEF: RST(0x28); break;
		case 0xF7: RST(0x30); break;
		case 0xFF: RST(0x38); break;

		// stack
		case 0xC1: POP16(uB, uC); break;
		case 0xD1: POP16(uD, uE); break;
		case 0xE1: POP16(uH, uL); break;
		case 0xF1: {Uint32 uFlags; POP16(uA, uFlags); GBF_UNPACK(uFlags);} break;
		case 0xC5: IDLE(); PUSH16(uB, uC); break;
		case 0xD5: IDLE(); PUSH16(uD, uE); break;
		case 0xE5: IDLE(); PUSH16(uH, uL); break;
		case 0xF5: IDLE(); PUSH16(uA, GBF_PACK()); break;

		// high page and absolute loads
		case 0xE0: {Uint32 uReg; FETCH8(uReg); WRITE8(0xFF00 | uReg, uA);} break;
		case 0xF0: {Uint32 uReg; FETCH8(uReg); READ8(uA, 0xFF00 | uReg);} break;
		case 0xE2: WRITE8(0xFF00 | uC, uA); break;
		case 0xF2: READ8(uA, 0xFF00 | uC); break;
		case 0xEA: {Uint32 uAddr; FETCH16(uAddr); WRITE8(uAddr, uA);} break;
		case 0xFA: {Uint32 uAddr; FETCH16(uAddr); READ8(uA, uAddr);} break;

		// register to register
		LDROW(0x40, uB)
		LDROW(0x48, uC)
		LDROW(0x50, uD)
		LDROW(0x58, uE)
		LDROW(0x60, uH)
		LDROW(0x68, uL)
		LDROW(0x78, uA)
		case 0x70: WRITE8(HL(), uB); break;
		case 0x71: WRITE8(HL(), uC); break;
		case 0x72: WRITE8(HL(), uD); break;
		case 0x73: WRITE8(HL(), uE); break;
		case 0x74: WRITE8(HL(), uH); break;
		case 0x75: WRITE8(HL(), uL); break;
		case 0x77: WRITE8(HL(), uA); break;

		ALUROW(0x80, 0xC6, DO_ADD)
		ALUROW(0x88, 0xCE, DO_ADC)
		ALUROW(0x90, 0xD6, DO_SUB)
		ALUROW(0x98, 0xDE, DO_SBC)
		ALUROW(0xA0, 0xE6, AND8)
		ALUROW(0xA8, 0xEE, XOR8)
		ALUROW(0xB0, 0xF6, OR8)
		ALUROW(0xB8, 0xFE, CP8)

		// interrupts
		case 0xF3: S.bIme = FALSE; if (FAST) uIdlePC = ~0u; break;
		case 0xFB:
			if (FAST) uIdlePC = ~0u;
			// takes effect after the next instruction
			if (!S.bIme)
			{
				S.bIme = TRUE;
				S.bEiDelay = TRUE;
			}
			break;

		case 0x76:	// halt
			if (S.uIF & S.uIE)
			{
				// an interrupt is waiting already: the cpu does not stop, but it fails to
				// advance the program counter once
				if (S.bIme)
				{
					// (right after ei) the interrupt returns to the halt itself
					uPC = (uPC - 1) & 0xFFFF;
				} else
				{
					READ8(uOp, uPC);
					goto decode;
				}
			} else
			{
				S.bHalt = TRUE;
			}
			break;

		case 0x10:	// stop: until a button is pressed
			{
				Uint32 uSkipped;
				if (m_pCgb && CgbSwitchSpeed())
				{
					// the byte behind it is only skipped if the cpu stops for the change, which
					// may last into the next frame
					iCycle = bSingle ? GB_MCYCLE : m_iCycle;
					if (!(S.uIF & S.uIE)) uPC = CgbPause() ? (uPC + 1) & 0xFFFF : (uPC - 1) & 0xFFFF;
					break;
				}
				FETCH8(uSkipped);
				(void)uSkipped;
				WriteTimer(GBREG_DIV, 0);
				if ((ReadJoypad() & 15) == 15)
				{
					S.bStop = TRUE;
					while (S.bStop && !m_bFrameDone) Tick(iCycle);
					if (S.bStop) uPC = (uPC - 2) & 0xFFFF;		// again in the next frame
				}
			}
			break;

		case 0xCB:
			{
				Uint32 uData = 0, uBit;

				FETCH8(uOp);
				switch (uOp & 7)
				{
				case 0: uData = uB; break;
				case 1: uData = uC; break;
				case 2: uData = uD; break;
				case 3: uData = uE; break;
				case 4: uData = uH; break;
				case 5: uData = uL; break;
				case 6: READ8(uData, HL()); break;
				case 7: uData = uA; break;
				}

				uBit = (uOp >> 3) & 7;
				if ((uOp & 0xC0) == 0x40)
				{
					// bit: only the flags change
					uZero = uData & (1 << uBit);
					uSub  = 0;
					uHalf = 1;
					break;
				}
				if ((uOp & 0xC0) == 0x80)
				{
					uData &= ~(1 << uBit);
				} else
				if ((uOp & 0xC0) == 0xC0)
				{
					uData |= 1 << uBit;
				} else
				{
					Uint32 uIn = uCarry;
					switch (uBit)
					{
					case 0: uCarry = uData >> 7; uData = (uData << 1) | uCarry; break;				// rlc
					case 1: uCarry = uData & 1;  uData = (uData >> 1) | (uCarry << 7); break;		// rrc
					case 2: uCarry = uData >> 7; uData = (uData << 1) | uIn; break;					// rl
					case 3: uCarry = uData & 1;  uData = (uData >> 1) | (uIn << 7); break;			// rr
					case 4: uCarry = uData >> 7; uData = uData << 1; break;							// sla
					case 5: uCarry = uData & 1;  uData = (uData >> 1) | (uData & 0x80); break;		// sra
					case 6: uCarry = 0;          uData = (uData >> 4) | (uData << 4); break;		// swap
					case 7: uCarry = uData & 1;  uData = uData >> 1; break;							// srl
					}
					uData &= 0xFF;
					uZero = uData;
					uSub  = uHalf = 0;
				}

				switch (uOp & 7)
				{
				case 0: uB = uData; break;
				case 1: uC = uData; break;
				case 2: uD = uData; break;
				case 3: uE = uData; break;
				case 4: uH = uData; break;
				case 5: uL = uData; break;
				case 6: WRITE8(HL(), uData); break;
				case 7: uA = uData; break;
				}
			}
			break;

		default:
			// the other opcodes lock the cpu up; the rest of the console keeps running
			uPC = (uPC - 1) & 0xFFFF;
			S.bIme = FALSE;
			S.uIE = 0;
			S.bHalt = TRUE;
			break;
		}
	}

	S.Cpu.A = (Uint8)uA; S.Cpu.F = (Uint8)GBF_PACK();
	S.Cpu.B = (Uint8)uB; S.Cpu.C = (Uint8)uC;
	S.Cpu.D = (Uint8)uD; S.Cpu.E = (Uint8)uE;
	S.Cpu.H = (Uint8)uH; S.Cpu.L = (Uint8)uL;
	S.Cpu.SP = (Uint16)uSP;
	S.Cpu.PC = (Uint16)uPC;
}
