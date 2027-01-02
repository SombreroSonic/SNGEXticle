/*
	Problems:

		PC does not wrap to 16 bits when it is incremented past the end of a bank
		(branches, jumps and returns do wrap).
		The Program Bank register is not affected by the Relative, Relative Long,
		Absolute, Absolute Indirect, and Absolute Indexed Indirect addressing modes
		or by incrementing the Program Counter from FFFF. The only instructions that
		affect the Program Bank register are: RTI, RTL, JML, JSL, and JMP Absolute
		Long. Program code may exceed 64K bytes altough code segments may not span
		bank boundaries.

		Extra cycle for (DP & FF)!=0
 
 */




#include <stdlib.h>
#include <string.h>
#include "types.h"
#include "sncpu.h"
#include "sncpu_c.h"

#if defined(__GNUC__) || defined(__clang__)
#define SNCPU_LIKELY(x)   __builtin_expect(!!(x), 1)
#define SNCPU_UNLIKELY(x) __builtin_expect(!!(x), 0)
#define SNCPU_NOINLINE    __attribute__((noinline))
#else
#define SNCPU_LIKELY(x)   (x)
#define SNCPU_UNLIKELY(x) (x)
#define SNCPU_NOINLINE
#endif

#define SNCPU_PROFILE (CODE_DEBUG && FALSE)
#define SNCPU_TRACE (CODE_DEBUG && FALSE)
#define SNCPU_TRACE_NUM 256

//
// opcode begin/end
//

#define SNCPU_OPTABLE_BEGIN()
#define SNCPU_OPTABLE_OP(x)
#define SNCPU_OPTABLE_END()

#define SNCPU_OPCODE_X	0x100
#define SNCPU_OPCODE_M	0x200
#define SNCPU_OPCODE_E	0x400

#define SNCPU_ENDOP(_Cycles) \
	SNCPU_SUBCYCLES(_Cycles); \
	break;

#define SNCPU_OP(_Opcode) \
	case _Opcode:	

#define SNCPU_OP_ALL(_Opcode) \
	case 0x000|(_Opcode):	\
	case 0x100|(_Opcode):	\
	case 0x200|(_Opcode):	\
	case 0x300|(_Opcode):	\
	case 0x400|(_Opcode):	

#define SNCPU_OP_E0(_Opcode) \
	case 0x000|(_Opcode):	\
	case 0x100|(_Opcode):	\
	case 0x200|(_Opcode):	\
	case 0x300|(_Opcode):	

#define SNCPU_OP_E1(_Opcode) \
	case 0x400|(_Opcode):	

#define SNCPU_OP_X0(_Opcode) \
	case 0x000|(_Opcode):	\
	case 0x200|(_Opcode):	\

#define SNCPU_OP_X1E1(_Opcode) \
	case 0x100|(_Opcode):	\
	case 0x300|(_Opcode):	\
	case 0x400|(_Opcode):	

//
// i/o macros
//


#define SNCPU_SUBCYCLES(_nCycles)			nCycles-=(_nCycles)*SNCPU_CYCLE_FAST;
#define SNCPU_SUBCYCLESSLOW(_nCycles)		pCpu->Cycles-=(_nCycles)*SNCPU_CYCLE_SLOW;
#define SNCPU_SUBMEMCYCLES(_Addr, _nBytes)	pCpu->Cycles -= pCpu->Bank[((_Addr) & 0xFFFFFFu) >> SNCPU_BANK_SHIFT].uBankCycle * (_nBytes);

//
// Memory accesses take an inline fast path when the 8K page is directly mapped
// (and, for 16-bit accesses, both bytes are in the same page); everything else
// goes through the out-of-line helpers. The cycle cost is always charged before
// a trap handler runs, since handlers such as the H/V counter read the time.
// Data reads that may reach a trap handler also store the current PC (the
// address after the instruction's operand) in Regs.rPC first, so a handler can
// tell which instruction is reading (see SnesSystem::SkipGsuWait).
//
// Inside SNCPUExecute_C, nCycles holds pCpu->Cycles and (uCodeBank, pCodeBase,
// uCodeCycle) caches the current 8K code bank; trap/helper calls flush nCycles
// and invalidate uCodeBank so bank speed/map changes ($420D, SA-1) stay exact.
//

//
// Speed hacks (only in SNCPUExecute_Fast)
//
// Idle loops: a game that waits for the next interrupt goes round a short loop. If nothing in memory
// and no register differs from one pass to the next, every following pass is the same too, until the
// end of this cpu slice: nothing else can change memory before that. uIdlePC is the start of the loop
// that is being watched. Whatever may make the next pass different clears it (SNCPU_BUSY): a write
// that changes memory, and i/o accesses, except reads of the interrupt and blanking flags
// ($4210-$4212), which stay as they are within a slice, and what the bus says is steady (uSteady).
// Steady reads from another chip that runs at the same time are counted in nWaitReads; pWaitFunc then finds out when they change.
//
#if SNCPU_FAST
#define SNCPU_BUSY()				uIdlePC = 0xFFFFFFFFu
#define SNCPU_BUSYIF(_bTest)		{if (_bTest) uIdlePC = 0xFFFFFFFFu;}
#define SNCPU_TRAPSTART()			pCpu->uSteady = 0
#define SNCPU_TRAPEND(_nReads, _uA)	SNCPU_BUSYIF((((_uA) & 0x40FFFFu) - 0x4210u) > 3u - (_nReads) && pCpu->uSteady < (_nReads))
#else
#define SNCPU_BUSY()
#define SNCPU_BUSYIF(_bTest)
#define SNCPU_TRAPSTART()
#define SNCPU_TRAPEND(_nReads, _uA)
#endif
#define SNCPU_DROPCODE()			uCodeBank = 0xFFFFFFFFu

#define SNCPU_FETCH8(_Reg)  \
	{ \
		Uint32 _uPC = rPC; \
		Uint32 _uBank = _uPC >> SNCPU_BANK_SHIFT; \
		if (SNCPU_LIKELY(_uBank == uCodeBank)) \
		{ \
			nCycles -= uCodeCycle; \
			_Reg = pCodeBase[_uPC & SNCPU_BANK_MASK]; \
		} else \
		{ \
			const SNCpuBankT *_pB = &pCpu->Bank[_uBank]; \
			nCycles -= _pB->uBankCycle; \
			if (SNCPU_LIKELY(_pB->pMem != NULL)) \
			{ \
				uCodeBank = _uBank; \
				pCodeBase = _pB->pMem; \
				uCodeCycle = _pB->uBankCycle; \
				_Reg = pCodeBase[_uPC & SNCPU_BANK_MASK]; \
			} else \
			{ \
				pCpu->Cycles = nCycles; \
				_Reg = _pB->pReadTrapFunc(pCpu, _uPC); \
				nCycles = pCpu->Cycles; \
				SNCPU_BUSY(); \
				SNCPU_DROPCODE(); \
			} \
		} \
		rPC = SNCPU_LIKELY((_uPC & 0xFFFFu) != 0xFFFFu) ? (_uPC + 1) : (_uPC & 0xFF0000u); \
	}
#define SNCPU_FETCH16(_Reg) \
	{ \
		Uint32 _uPC = rPC; \
		Uint32 _uO = _uPC & SNCPU_BANK_MASK; \
		if (SNCPU_LIKELY((_uPC >> SNCPU_BANK_SHIFT) == uCodeBank && _uO < SNCPU_BANK_MASK - 1)) \
		{ \
			nCycles -= uCodeCycle * 2; \
			_Reg = pCodeBase[_uO] | (pCodeBase[_uO + 1] << 8); \
			rPC = _uPC + 2; \
		} else \
		{ \
			pCpu->Cycles = nCycles; \
			_Reg = _SNCPUFetch16(pCpu, _uPC); \
			nCycles = pCpu->Cycles; \
			SNCPU_BUSY(); \
			SNCPU_DROPCODE(); \
			rPC = (_uPC & 0xFF0000u) | ((_uPC + 2) & 0xFFFFu); \
		} \
	}
#if SNCPU_FAST
#define SNCPU_FETCH24(_Reg) \
	{ \
		Uint32 _uPC = rPC; \
		Uint32 _uO = _uPC & SNCPU_BANK_MASK; \
		if (SNCPU_LIKELY((_uPC >> SNCPU_BANK_SHIFT) == uCodeBank && _uO < SNCPU_BANK_MASK - 2)) \
		{ \
			nCycles -= uCodeCycle * 3; \
			_Reg = pCodeBase[_uO] | (pCodeBase[_uO + 1] << 8) | ((Uint32)pCodeBase[_uO + 2] << 16); \
			rPC = _uPC + 3; \
		} else \
		{ \
			pCpu->Cycles = nCycles; \
			_Reg = _SNCPUFetch24(pCpu, _uPC); \
			nCycles = pCpu->Cycles; \
			SNCPU_BUSY(); \
			SNCPU_DROPCODE(); \
			rPC = (_uPC & 0xFF0000u) | ((_uPC + 3) & 0xFFFFu); \
		} \
	}
#else
#define SNCPU_FETCH24(_Reg) \
	{ \
		pCpu->Cycles = nCycles; \
		_Reg = _SNCPUFetch24(pCpu, rPC); \
		nCycles = pCpu->Cycles; \
		SNCPU_DROPCODE(); \
		rPC = (rPC & 0xFF0000u) | ((rPC + 3) & 0xFFFFu); \
	}
#endif

#define SNCPU_WRITE8(_Addr, _Data)  \
	{ \
		Uint32 _uA = (_Addr) & 0xFFFFFFu; \
		const SNCpuBankT *_pB = &pCpu->Bank[_uA >> SNCPU_BANK_SHIFT]; \
		nCycles -= _pB->uBankCycle; \
		if (SNCPU_LIKELY(_pB->bRAM)) \
		{ \
			Uint8 *_pM = &_pB->pMem[_uA & SNCPU_BANK_MASK]; \
			SNCPU_BUSYIF(*_pM != (Uint8)(_Data)); \
			*_pM = (Uint8)(_Data); \
		} \
		else {SNCPU_BUSY(); pCpu->Cycles = nCycles; _pB->pWriteTrapFunc(pCpu, _uA, (Uint8)(_Data)); nCycles = pCpu->Cycles; SNCPU_DROPCODE();} \
	}
#define SNCPU_WRITE16(_Addr, _Data) \
	{ \
		Uint32 _uA = (_Addr) & 0xFFFFFFu; \
		Uint32 _uD = (_Data); \
		const SNCpuBankT *_pB = &pCpu->Bank[_uA >> SNCPU_BANK_SHIFT]; \
		Uint32 _uO = _uA & SNCPU_BANK_MASK; \
		if (SNCPU_LIKELY(_pB->bRAM && _uO != SNCPU_BANK_MASK)) \
		{ \
			nCycles -= _pB->uBankCycle * 2; \
			SNCPU_BUSYIF((_pB->pMem[_uO] | (_pB->pMem[_uO + 1] << 8)) != (_uD & 0xFFFF)); \
			_pB->pMem[_uO]     = (Uint8)_uD; \
			_pB->pMem[_uO + 1] = (Uint8)(_uD >> 8); \
		} else \
		{ \
			pCpu->Cycles = nCycles; \
			_SNCPUWrite16(pCpu, _uA, (Uint16)_uD); \
			SNCPU_BUSY(); \
			nCycles = pCpu->Cycles; \
			SNCPU_DROPCODE(); \
		} \
	}

#define SNCPU_READ8(_Addr, _x)  \
	{ \
		Uint32 _uA = (_Addr) & 0xFFFFFFu; \
		const SNCpuBankT *_pB = &pCpu->Bank[_uA >> SNCPU_BANK_SHIFT]; \
		nCycles -= _pB->uBankCycle; \
		if (SNCPU_LIKELY(_pB->pMem != NULL)) _x = _pB->pMem[_uA & SNCPU_BANK_MASK]; \
		else {SNCPU_TRAPSTART(); pCpu->Regs.rPC = rPC; pCpu->Cycles = nCycles; _x = _pB->pReadTrapFunc(pCpu, _uA); nCycles = pCpu->Cycles; SNCPU_TRAPEND(1, _uA); SNCPU_DROPCODE();} \
	}
#define SNCPU_READ16(_Addr, _x) \
	{ \
		Uint32 _uA = (_Addr) & 0xFFFFFFu; \
		const SNCpuBankT *_pB = &pCpu->Bank[_uA >> SNCPU_BANK_SHIFT]; \
		Uint32 _uO = _uA & SNCPU_BANK_MASK; \
		if (SNCPU_LIKELY(_pB->pMem && _uO != SNCPU_BANK_MASK)) \
		{ \
			nCycles -= _pB->uBankCycle * 2; \
			_x = _pB->pMem[_uO] | (_pB->pMem[_uO + 1] << 8); \
		} else \
		{ \
			pCpu->Regs.rPC = rPC; \
			pCpu->Cycles = nCycles; \
			SNCPU_TRAPSTART(); \
			_x = _SNCPURead16(pCpu, _uA); \
			SNCPU_TRAPEND(2, _uA); \
			nCycles = pCpu->Cycles; \
			SNCPU_DROPCODE(); \
		} \
	}
#define SNCPU_READ24(_Addr, _x) \
	{ \
		pCpu->Cycles = nCycles; \
		_x = _SNCPURead24(pCpu, _Addr); \
		SNCPU_BUSY(); \
		nCycles = pCpu->Cycles; \
		SNCPU_DROPCODE(); \
	}

#define SNCPU_PUSH8(_Data)	{SNCPU_BUSY(); pCpu->Cycles = nCycles; _SNCPUPush8(pCpu, _Data); nCycles = pCpu->Cycles;}
#define SNCPU_PUSH16(_Data)	{SNCPU_BUSY(); pCpu->Cycles = nCycles; _SNCPUPush16(pCpu, _Data); nCycles = pCpu->Cycles;}
#define SNCPU_PUSH24(_Data)	{SNCPU_BUSY(); pCpu->Cycles = nCycles; _SNCPUPush24(pCpu, _Data); nCycles = pCpu->Cycles;}
#define SNCPU_POP8(_x)	{SNCPU_BUSY(); pCpu->Cycles = nCycles; _x = _SNCPUPop8(pCpu); nCycles = pCpu->Cycles;}
#define SNCPU_POP16(_x)	{SNCPU_BUSY(); pCpu->Cycles = nCycles; _x = _SNCPUPop16(pCpu); nCycles = pCpu->Cycles;}
#define SNCPU_POP24(_x)	{SNCPU_BUSY(); pCpu->Cycles = nCycles; _x = _SNCPUPop24(pCpu); nCycles = pCpu->Cycles;}

// the instructions that the 6502 does not have use a 16-bit stack pointer even in emulation mode, and
// only put it back in page 1 when they are done
#define SNCPU_NEWSTACKOP(_Op) \
	{ \
		SNCPU_BUSY(); \
		pCpu->Cycles = nCycles; \
		if (SNCPU_UNLIKELY(pCpu->Regs.rE)) {pCpu->Regs.rE = FALSE; _Op; pCpu->Regs.rE = TRUE; R_S16 = 0x100 | R_S8;} \
		else {_Op;} \
		nCycles = pCpu->Cycles; \
	}
#define SNCPU_PUSHN16(_Data) SNCPU_NEWSTACKOP(_SNCPUPush16(pCpu, _Data))
#define SNCPU_PUSHN24(_Data) SNCPU_NEWSTACKOP(_SNCPUPush24(pCpu, _Data))
#define SNCPU_POPN8(_x)	SNCPU_NEWSTACKOP(_x = _SNCPUPop8(pCpu))
#define SNCPU_POPN16(_x) SNCPU_NEWSTACKOP(_x = _SNCPUPop16(pCpu))
#define SNCPU_POPN24(_x) SNCPU_NEWSTACKOP(_x = _SNCPUPop24(pCpu))

// 16-bit pointers in the direct page. In emulation mode the high byte can come from the start of the
// same page: always with (dp,X), else if the direct page starts at the start of a page
#define SNCPU_READPTRX(_Addr, _x) \
	if (SNCPU_UNLIKELY(uOpcodeMod == SNCPU_OPCODE_E)) {SNCPU_BUSY(); pCpu->Cycles = nCycles; _x = _SNCPUReadPtrWrap(pCpu, _Addr); nCycles = pCpu->Cycles; SNCPU_DROPCODE();} \
	else SNCPU_READ16(_Addr, _x)
#define SNCPU_READPTR(_Addr, _x) \
	if (SNCPU_UNLIKELY(uOpcodeMod == SNCPU_OPCODE_E) && !(R_DP & 0xFF)) {SNCPU_BUSY(); pCpu->Cycles = nCycles; _x = _SNCPUReadPtrWrap(pCpu, _Addr); nCycles = pCpu->Cycles; SNCPU_DROPCODE();} \
	else SNCPU_READ16(_Addr, _x)


//
// register defines
//

#define fE    pCpu->Regs.rE
#define R_DP   pCpu->Regs.rDP
#define R_DB pCpu->Regs.rDB
#define R_A8  pCpu->Regs.rA.b.l
#define R_A16 pCpu->Regs.rA.w
#define R_X   pCpu->Regs.rX.w
#define R_X8  pCpu->Regs.rX.b.l
#define R_X16 pCpu->Regs.rX.w
#define R_Y   pCpu->Regs.rY.w
#define R_Y8  pCpu->Regs.rY.b.l
#define R_Y16 pCpu->Regs.rY.w
#define R_S   pCpu->Regs.rS.w
#define R_S8  pCpu->Regs.rS.b.l
#define R_S16 pCpu->Regs.rS.w
#define R_P  pCpu->Regs.rP
#define R_PC  rPC
#define R_t0  t0
#define R_t1  t1
#define R_t2  t2

// 
// get/set register
//

#define SNCPU_SET_A8(_x) R_A8 = _x;
#define SNCPU_SET_X8(_x) R_X8 = _x;
#define SNCPU_SET_Y8(_x) R_Y8 = _x;
#define SNCPU_SET_S8(_x) R_S8 = _x;

#define SNCPU_GET_A8(_x) _x = R_A8;
#define SNCPU_GET_X8(_x) _x = R_X8;
#define SNCPU_GET_Y8(_x) _x = R_Y8;
#define SNCPU_GET_S8(_x) _x = R_S8;

#define SNCPU_SET_A16(_x) R_A16 = _x;
#define SNCPU_SET_X16(_x) R_X16 = _x;
#define SNCPU_SET_Y16(_x) R_Y16 = _x;
#define SNCPU_SET_S16(_x) R_S16 = _x;

#define SNCPU_GET_A16(_x) _x = R_A16;
#define SNCPU_GET_X16(_x) _x = R_X16;
#define SNCPU_GET_Y16(_x) _x = R_Y16;
#define SNCPU_GET_S16(_x) _x = R_S16;

#define SNCPU_GETI(_x, _imm) _x = _imm;

#define SNCPU_GET_DP(_x) _x = R_DP;
#define SNCPU_SET_DP(_x) R_DP = _x;

#define SNCPU_GET_DB(_x) _x = R_DB;
#define SNCPU_SET_DB(_x) R_DB = _x;

#define SNCPU_GET_PC(_x) _x = R_PC;

#define SNCPU_SET_PC16(_Addr)	\
		R_PC = (R_PC & 0xFF0000u) | ((_Addr) & 0xFFFFu);

#define SNCPU_SET_PC24(_Addr)	\
		R_PC= (_Addr) & 0xFFFFFF;

#define SNCPU_SET_P(_x) R_P = _x; SNCPU_UNPACKFLAGS(); 
#define SNCPU_GET_P(_x) SNCPU_PACKFLAGS(); _x = R_P; 

//
// get/set flag
//

#define SNCPU_SETFLAG_Z8(_x)  fZ = (_x) << 8;
#define SNCPU_SETFLAG_Z16(_x) fZ = (_x) << 0;
#define SNCPU_SETFLAG_N8(_x)  fN = (_x) << 8;
#define SNCPU_SETFLAG_N16(_x) fN = (_x) << 0;
#define SNCPU_SETFLAG_C(_x)  fC = (_x) & 1;
#define SNCPU_SETFLAGI_C(_x)  fC = (_x) & 1;
#define SNCPU_GETFLAG_C(_x)  _x = fC & 1;
#define SNCPU_GETFLAG_E(_x)  _x = pCpu->Regs.rE;

#define SNCPU_SETFLAG_I() R_P |= SNCPU_FLAG_I;
#define SNCPU_CLRFLAG_I() R_P &= ~SNCPU_FLAG_I; SNCPU_CHECKIRQ();
#define SNCPU_SETFLAG_D() R_P |= SNCPU_FLAG_D;
#define SNCPU_CLRFLAG_D() R_P &= ~SNCPU_FLAG_D;
#define SNCPU_SETFLAGI_V(__V) R_P &= ~SNCPU_FLAG_V; R_P |= ((__V) & 1) << 6;
#define SNCPU_SETFLAG_V(__V) R_P &= ~SNCPU_FLAG_V; R_P |= ((__V) & 1) << 6;

//
// flag pack/unpack
//

#define SNCPU_SETFLAG_E(_E)								\
	pCpu->Regs.rE = _E;									\
	if (pCpu->Regs.rE)									\
	{													\
		uOpcodeMod		= SNCPU_OPCODE_E;				\
		R_P |= (SNCPU_FLAG_M | SNCPU_FLAG_X);			\
		pCpu->Regs.rS.b.h = 1;							\
	} else												\
	{													\
		uOpcodeMod = (R_P << 4) & 0x300;				\
	}

#define	SNCPU_CHECKIRQ()	
		


#define SNCPU_UNPACKFLAGS()					\
	fC = (R_P & SNCPU_FLAG_C);					\
	fZ = (R_P & SNCPU_FLAG_Z) ^ SNCPU_FLAG_Z;	\
	fN = (R_P << 8);							\
	if (R_P&SNCPU_FLAG_X) {pCpu->Regs.rX.b.h = 0; pCpu->Regs.rY.b.h = 0;} \
	SNCPU_SETFLAG_E(pCpu->Regs.rE);	\
	SNCPU_CHECKIRQ()


#define SNCPU_PACKFLAGS()								\
	R_P &= ~(SNCPU_FLAG_C | SNCPU_FLAG_Z |SNCPU_FLAG_N);	\
	R_P |= fC;												\
	R_P |= (fN >> 8) & 0x80;								\
	if (!(fZ&0xFFFF)) R_P|=SNCPU_FLAG_Z;		

//
// operations
//

// a direct page address with an index stays in bank 0. In emulation mode it stays in the direct page
// too, but only if that starts at the start of a page, as on the 6502
#define SNCPU_DPWRAP(_x) \
	if (SNCPU_UNLIKELY(uOpcodeMod == SNCPU_OPCODE_E) && !(R_DP & 0xFF)) _x = (R_DP & 0xFF00) | ((_x) & 0xFF); \
	else _x &= 0xFFFF;

#define SNCPU_NOT8(_Dest) _Dest^=0xFF;
#define SNCPU_NOT16(_Dest) _Dest^=0xFFFF;

#define SNCPU_MUL(_Dest, _Src) _Dest*=_Src;
#define SNCPU_ADD(_Dest, _Src) _Dest+=_Src;
#define SNCPU_SUB(_Dest, _Src) _Dest-=_Src;

#define SNCPU_OR(_Dest, _Src) _Dest|=_Src;
#define SNCPU_XOR(_Dest, _Src) _Dest^=_Src;
#define SNCPU_AND(_Dest, _Src) _Dest&=_Src;
#define SNCPU_SHL(_Dest, _Src) _Dest<<=_Src;
#define SNCPU_SHR(_Dest, _Src) _Dest>>=_Src;

#define SNCPU_ADDI(_Dest, _Src) _Dest+=_Src;
#define SNCPU_SUBI(_Dest, _Src) _Dest-=_Src;
#define SNCPU_ORI(_Dest, _Src) _Dest|=_Src;
#define SNCPU_XORI(_Dest, _Src) _Dest^=_Src;
#define SNCPU_ANDI(_Dest, _Src) _Dest&=_Src;
#define SNCPU_SHLI(_Dest, _Src) _Dest<<=_Src;
#define SNCPU_SHRI(_Dest, _Src) _Dest>>=_Src;


#define SNCPU_ADC8(_Dest,_Src)					\
		{										\
			Uint32 _Target = _Dest;				\
			_Dest = _Target + _Src  + (fC&1);				\
			if ( ~(_Target ^ _Src) & (_Target ^ _Dest) & 0x80 )	\
					R_P |= SNCPU_FLAG_V;		\
			else	R_P &= ~SNCPU_FLAG_V;		\
			if (R_P & SNCPU_FLAG_D)	_Dest = _SNCpuDecimalADC(pCpu, (fC&1), _Target, _Src, 8);				\
		}

#define SNCPU_ADC16(_Dest,_Src)					\
		{										\
			Uint32 _Target = _Dest;				\
			_Dest = _Target + _Src + (fC&1);				\
			if ( ~(_Target ^ _Src) & (_Target ^ _Dest) & 0x8000 )	\
					R_P |= SNCPU_FLAG_V;		\
			else	R_P &= ~SNCPU_FLAG_V;		\
			if (R_P & SNCPU_FLAG_D)	_Dest = _SNCpuDecimalADC(pCpu, (fC&1), _Target, _Src, 16);				\
		}

#define SNCPU_SBC8(_Dest,_Src)					\
		{										\
			Uint32 _Target = _Dest;				\
			_Dest = _Target + _Src + (fC&1);				\
			if ( ~(_Target ^ _Src) & (_Target ^ _Dest) & 0x80 )	\
					R_P |= SNCPU_FLAG_V;		\
			else	R_P &= ~SNCPU_FLAG_V;		\
			if (R_P & SNCPU_FLAG_D)	_Dest = _SNCpuDecimalSBC((fC&1), _Target, _Src, 8);				\
		}

#define SNCPU_SBC16(_Dest,_Src)					\
		{										\
			Uint32 _Target = _Dest;				\
			_Dest = _Target + _Src + (fC&1);				\
			if ( ~(_Target ^ _Src) & (_Target ^ _Dest) & 0x8000 )	\
					R_P |= SNCPU_FLAG_V;		\
			else	R_P &= ~SNCPU_FLAG_V;		\
			if (R_P & SNCPU_FLAG_D)	_Dest = _SNCpuDecimalSBC((fC&1), _Target, _Src, 16);				\
		}


#define SNCPU_BRREL(_bTest)				\
		{								\
		Int32	iRel;				\
		SNCPU_FETCH8(iRel);			\
		if (_bTest)					\
			{							\
			iRel = (Int8)iRel;			\
			/* a branch stays in its bank */ \
			rPC = (rPC & 0xFF0000) | ((rPC + iRel) & 0xFFFF);	\
			SNCPU_SUBCYCLES(1);		\
			SNCPU_IDLECHECK();		\
			}							\
		}

#if SNCPU_FAST
// A loop is given up after this many passes: it counts something in a register
#define SNCPU_IDLEPASSES	3

// after a branch back
#define SNCPU_IDLECHECK()			\
	if (bIdle && iRel < 0)			\
	{								\
		if (rPC != uIdlePC)			\
		{							\
			/* most loops change memory: store the registers from the second pass on */	\
			uIdlePC = rPC;			\
			uIdlePass = 0;			\
			pCpu->nWaitReads = 0;	\
			if (SNCPU_UNLIKELY(rPC == pCpu->uIdleLast)) nCycles = _SNCPUIdleLoop(pCpu, rPC, nCycles, fC, fN, fZ, uIdlePass++);	\
		} else						\
		if (uIdlePass < SNCPU_IDLEPASSES) nCycles = _SNCPUIdleLoop(pCpu, rPC, nCycles, fC, fN, fZ, uIdlePass++);	\
	}
#else
#define SNCPU_IDLECHECK()
#endif

#include "sndebug.h"

// decimal mode, digit by digit. The result has the carry above its top digit, as the binary results do.
// Digits above 9 are not valid but give the same results as on the cpu
static Uint32 _SNCpuDecimalADC(SNCpuT *pCpu, Uint32 uCarry, Uint32 uTarget, Uint32 uSrc, Uint32 nBits)
{
	Uint32 uDest = 0, uDigit = 0, uShift;

	for (uShift = 0; uShift < nBits; uShift += 4)
	{
		uDigit = ((uTarget >> uShift) & 0xF) + ((uSrc >> uShift) & 0xF) + uCarry;
		uCarry = (uDigit > 9);
		if (uShift + 4 == nBits)
		{
			// overflow: from the sum before the top digit is corrected
			Uint32 uSum = uDigit << uShift;
			if (~(uTarget ^ uSrc) & (uTarget ^ uSum) & (1u << (nBits - 1))) pCpu->Regs.rP |= SNCPU_FLAG_V;
			else pCpu->Regs.rP &= ~SNCPU_FLAG_V;
		}
		if (uCarry) uDigit += 6;
		uDest |= (uDigit & 0xF) << uShift;
	}
	return uDest | (uCarry << nBits);
}

// uSrc is inverted, as for the binary subtraction
static Uint32 _SNCpuDecimalSBC(Uint32 uCarry, Uint32 uTarget, Uint32 uSrc, Uint32 nBits)
{
	Uint32 uDest = 0, uShift;

	for (uShift = 0; uShift < nBits; uShift += 4)
	{
		Uint32 uDigit = ((uTarget >> uShift) & 0xF) + ((uSrc >> uShift) & 0xF) + uCarry;
		uCarry = (uDigit > 0xF);
		if (!uCarry) uDigit -= 6;		// a borrow
		uDest |= (uDigit & 0xF) << uShift;
	}
	return uDest | (uCarry << nBits);
}

//
// memory i/o
//


static __inline Uint8 __SNCPURead8(SNCpuT *pCpu, Uint32 Addr)
{
	Uint32 iBank;
	Uint8 *pBankMem;

	Addr &= 0xFFFFFFu;
	iBank = Addr >> SNCPU_BANK_SHIFT;
	pBankMem = pCpu->Bank[iBank].pMem;

	if (SNCPU_LIKELY(pBankMem))
	{
		return pBankMem[Addr & SNCPU_BANK_MASK];
	}
	else
	{
		return pCpu->Bank[iBank].pReadTrapFunc(pCpu, Addr);
	}
}

static Uint16 _SNCPURead16(SNCpuT *pCpu, Uint32 Addr)
{
	Uint32 uData;
	SNCPU_SUBMEMCYCLES(Addr,2); 
	uData =  __SNCPURead8(pCpu, Addr);
	uData|= (__SNCPURead8(pCpu, Addr+1)<<8);
	return  uData;
}

static Uint16 _SNCPUReadPtrWrap(SNCpuT *pCpu, Uint32 Addr)
{
	Uint32 uData;
	SNCPU_SUBMEMCYCLES(Addr,2); 
	uData =  __SNCPURead8(pCpu, Addr);
	uData|= (__SNCPURead8(pCpu, (Addr & ~0xFF) | ((Addr + 1) & 0xFF)) << 8);
	return (Uint16)uData;
}

static Uint32 _SNCPURead24(SNCpuT *pCpu, Uint32 Addr)
{
	Uint32 uData;
	SNCPU_SUBMEMCYCLES(Addr,3); 
	uData = (__SNCPURead8(pCpu, Addr+0) << 0);
	uData|= (__SNCPURead8(pCpu, Addr+1) << 8);
	uData|= (__SNCPURead8(pCpu, Addr+2) << 16);
	return  uData;
}





static __inline Uint8 __SNCPUFetch8(SNCpuT *pCpu, Uint32 Addr)
{
	Uint32 iBank;
	Uint8 *pBankMem;

	Addr &= 0xFFFFFFu;
	iBank = Addr >> SNCPU_BANK_SHIFT;
	pBankMem = pCpu->Bank[iBank].pMem;

	if (SNCPU_LIKELY(pBankMem))
	{
		return pBankMem[Addr & SNCPU_BANK_MASK];
	}
	else
	{
		//return 0x00;
		return pCpu->Bank[iBank].pReadTrapFunc(pCpu, Addr);

	}
}

static Uint16 _SNCPUFetch16(SNCpuT *pCpu, Uint32 Addr)
{
	Uint32 uData;
	Uint32 uNext = (Addr & 0xFF0000u) | ((Addr + 1) & 0xFFFFu);
	SNCPU_SUBMEMCYCLES(Addr,2); 
	uData =  __SNCPUFetch8(pCpu, Addr);
	uData|= (__SNCPUFetch8(pCpu, uNext)<<8);
	return  uData;
}

static Uint32 _SNCPUFetch24(SNCpuT *pCpu, Uint32 Addr)
{
	Uint32 uData;
	Uint32 uBank = Addr & 0xFF0000u;
	SNCPU_SUBMEMCYCLES(Addr,3); 
	uData = (__SNCPUFetch8(pCpu, uBank | ((Addr+0) & 0xFFFFu)) << 0);
	uData|= (__SNCPUFetch8(pCpu, uBank | ((Addr+1) & 0xFFFFu)) << 8);
	uData|= (__SNCPUFetch8(pCpu, uBank | ((Addr+2) & 0xFFFFu)) << 16);
	return  uData;
}





static __inline void  __SNCPUWrite8(SNCpuT *pCpu, Uint32 Addr, Uint8 Data)
{
	Uint32 iBank;
	Uint8 *pBankMem;

	Addr &= 0xFFFFFFu;
	iBank = Addr >> SNCPU_BANK_SHIFT;

	if (SNCPU_LIKELY(pCpu->Bank[iBank].bRAM))
	{
		pBankMem = pCpu->Bank[iBank].pMem;
		// write directly to memory
		pBankMem[Addr & SNCPU_BANK_MASK] = Data;
	}
	else
	{
		//call trap function
		pCpu->Bank[iBank].pWriteTrapFunc(pCpu, Addr, Data);
	}
}

static void  _SNCPUWrite16(SNCpuT *pCpu, Uint32 Addr, Uint16 Data)
{
	SNCPU_SUBMEMCYCLES(Addr,2); 
	__SNCPUWrite8(pCpu, Addr + 0, Data >> 0);
	__SNCPUWrite8(pCpu, Addr + 1, Data >> 8);
}


static __inline void _SNCPUPush8(SNCpuT *pCpu, Uint8 Data)
{
	Uint32 uS = pCpu->Regs.rS.w;
	SNCPU_SUBCYCLESSLOW(1);
	if (SNCPU_LIKELY((uS >> SNCPU_BANK_SHIFT) == 0 && pCpu->Bank[0].bRAM))
	{
		pCpu->Bank[0].pMem[uS] = Data;
	} else
	{
		__SNCPUWrite8(pCpu, uS, Data);
	}
	if (SNCPU_UNLIKELY(pCpu->Regs.rE))
	{
		// decrement 8-bit S
		pCpu->Regs.rS.b.l--;
	} else
	{
		// decrement 16-bit S
		pCpu->Regs.rS.w = (Uint16)(uS - 1);
	}
}

static __inline void _SNCPUPush16(SNCpuT *pCpu, Uint16 Data)
{
	Uint32 uS = pCpu->Regs.rS.w;
	if (SNCPU_LIKELY(!pCpu->Regs.rE && uS >= 1 && (uS >> SNCPU_BANK_SHIFT) == 0 && pCpu->Bank[0].bRAM))
	{
		Uint8 *pMem = pCpu->Bank[0].pMem;
		SNCPU_SUBCYCLESSLOW(2);
		pMem[uS]     = (Uint8)(Data >> 8);
		pMem[uS - 1] = (Uint8)(Data & 0xFF);
		pCpu->Regs.rS.w = (Uint16)(uS - 2);
		return;
	}
	_SNCPUPush8(pCpu, (Uint8)(Data >> 8));
	_SNCPUPush8(pCpu, (Uint8)(Data & 0xFF));
}

static __inline void _SNCPUPush24(SNCpuT *pCpu, Uint32 Data)
{
	_SNCPUPush8(pCpu, (Uint8)(Data >> 16));
	_SNCPUPush8(pCpu, (Uint8)(Data >> 8));
	_SNCPUPush8(pCpu, (Uint8)(Data & 0xFF));
}

static __inline Uint8 _SNCPUPop8(SNCpuT *pCpu)
{
	Uint32 uS;
	if (SNCPU_UNLIKELY(pCpu->Regs.rE))
	{
		// inc 8-bit S
		pCpu->Regs.rS.b.l++;
	} else
	{
		// inc 16-bit S
		pCpu->Regs.rS.w++;
	}
	uS = pCpu->Regs.rS.w;
	SNCPU_SUBCYCLESSLOW(1);
	if (SNCPU_LIKELY((uS >> SNCPU_BANK_SHIFT) == 0 && pCpu->Bank[0].pMem))
	{
		return pCpu->Bank[0].pMem[uS];
	}
	return __SNCPURead8(pCpu, uS);
}

static __inline Uint16 _SNCPUPop16(SNCpuT *pCpu)
{
	Uint32 uS = pCpu->Regs.rS.w;
	if (SNCPU_LIKELY(!pCpu->Regs.rE && ((uS + 2) >> SNCPU_BANK_SHIFT) == 0 && pCpu->Bank[0].pMem))
	{
		const Uint8 *pMem = pCpu->Bank[0].pMem;
		SNCPU_SUBCYCLESSLOW(2);
		pCpu->Regs.rS.w = (Uint16)(uS + 2);
		return (Uint16)(pMem[uS + 1] | (pMem[uS + 2] << 8));
	}
	Uint32 uData;
	uData =  _SNCPUPop8(pCpu);
	uData|= (_SNCPUPop8(pCpu)<<8);
	return (Uint16)uData;
}

static __inline Uint32 _SNCPUPop24(SNCpuT *pCpu)
{
	Uint32 uData;
	uData =  _SNCPUPop8(pCpu);
	uData|= (_SNCPUPop8(pCpu)<<8);
	uData|= (_SNCPUPop8(pCpu)<<16);
	return uData;
}


//
//
//

#if SNCPU_PROFILE
#include <windows.h>
#include <stdio.h>
#include "sndisasm.h"
Uint32 uExecCount[0x800];
Bool _bDumpExecCount = FALSE;
void DumpExecCount()
{
	Uint8 opdata[8];
	char opstr[64];
	Int32 iOp;
	memset(opdata,0,sizeof(opdata));
	for (iOp=0; iOp < 0x800; iOp++)
	{
		Uint8 flags;
		flags = (iOp>>8) << 4;
		if (uExecCount[iOp] > 0)
		{
			char str[64];
			opdata[0]=iOp;
			SNDisasm(opstr, opdata, 0, &flags);
			sprintf(str, "%03X %08d %s\n", iOp, uExecCount[iOp], opstr);
			OutputDebugString(str);
		}
	}
}
#endif


#if SNCPU_TRACE
SNCpuRegsT _LastRegs[SNCPU_TRACE_NUM];
#endif


#if SNCPU_FAST
// A pass of the loop at uPC starts, and since the last one SNCPU_BUSY has not come up. uPass: 0 if the
// registers of that one were not stored. Returns the cycles that are left: whole passes are skipped
// once two of them started with the same registers.
static SNCPU_NOINLINE Int32 _SNCPUIdleLoop(SNCpuT *pCpu, Uint32 uPC, Int32 nCycles, Uint32 fC, Uint32 fN, Uint32 fZ, Uint32 uPass)
{
	const SNCpuRegsT *pRegs = &pCpu->Regs;
	const SNCpuRegsT *pIdle = &pCpu->IdleRegs;

	if (uPass > 0 &&
		pRegs->rA.w == pIdle->rA.w && pRegs->rX.w == pIdle->rX.w && pRegs->rY.w == pIdle->rY.w &&
		pRegs->rS.w == pIdle->rS.w && pRegs->rP == pIdle->rP && pRegs->rE == pIdle->rE &&
		pRegs->rDP == pIdle->rDP && pRegs->rDB == pIdle->rDB &&
		fC == pCpu->uIdleFlags[0] && fN == pCpu->uIdleFlags[1] && fZ == pCpu->uIdleFlags[2])
	{
		Int32 iPeriod = pCpu->iIdleCycles - nCycles;
		if (iPeriod > 0 && nCycles > iPeriod)
		{
			// (the last pass is left, to end the slice at the same instruction)
			Int32 nPasses = (nCycles - 1) / iPeriod;
			if (pCpu->nWaitReads > 0)
			{
				pCpu->Cycles = nCycles;
				nPasses = pCpu->pWaitFunc(pCpu, uPC, iPeriod, nPasses);
			}
			nCycles -= nPasses * iPeriod;
			if (nPasses > 0) pCpu->uIdleLast = uPC;
		}
	}

	pCpu->IdleRegs      = *pRegs;
	pCpu->uIdleFlags[0] = fC;
	pCpu->uIdleFlags[1] = fN;
	pCpu->uIdleFlags[2] = fZ;
	pCpu->iIdleCycles   = nCycles;
	pCpu->nWaitReads    = 0;
	return nCycles;
}

Int32 SNCPUExecute_Fast(SNCpuT *pCpu)
#else
Int32 SNCPUExecute_C(SNCpuT *pCpu)
#endif
{
	Int32	nCycles;
	Uint32	rPC;
	Uint32	uCodeBank = 0xFFFFFFFFu;
	const Uint8 *pCodeBase = NULL;
	Uint32	uCodeCycle = 0;
	Uint32 uOpcodeMod;
	Uint32 fN; // N??????? ????????
	Uint32 fZ; // ZZZZZZZZ ZZZZZZZZ
	Uint32 fC; // 00000000 0000000C
#if SNCPU_FAST
	Uint32 uIdlePC = 0xFFFFFFFFu;
	Uint32 uIdlePass = 0;
	Bool bIdle = (pCpu->uHacks & SNCPUHACK_IDLE) ? TRUE : FALSE;
#endif
	
#if SNCPU_PROFILE
	if (_bDumpExecCount)
	{
		DumpExecCount();
		_bDumpExecCount=FALSE;
	}
#endif

	// registerize registers
	nCycles		= pCpu->Cycles;
	rPC			= pCpu->Regs.rPC & 0xFFFFFFu;

	// UNPACK flags
	SNCPU_UNPACKFLAGS();

	// rePACK flags
	while (nCycles > 0)
	{
		Uint32 uOpcode;
		Uint32 t0,t1,t2;


#if SNCPU_TRACE
		int i;
		pCpu->Regs.rPC = rPC;
		for (i=SNCPU_TRACE_NUM-1; i > 0; i--)
		{
			_LastRegs[i] = _LastRegs[i-1];
		}
		_LastRegs[0] = pCpu->Regs;
/*
		if (rPC==0xC9C)
		{
			i++;
		}*/
#endif


		SNCPU_FETCH8(uOpcode);
		uOpcode|= uOpcodeMod;
		uOpcode&= 0x7FF;

/*		if (uOpcode & SNCPU_OPCODE_X)
		{
			assert(!(R_X & 0xFF00));
			assert(!(R_Y & 0xFF00));
		}*/

		#if SNCPU_PROFILE
		uExecCount[uOpcode]++;
		#endif

		switch (uOpcode)
		{

#include "../../XML/op65816.h"


		// addR_imm8_SEP_
	SNCPU_OP_ALL(0xE2);
		SNCPU_FETCH8(t1);

		R_P |= t1; // set flags

		// update live flags
		if (t1&SNCPU_FLAG_C) fC = 1;
		if (t1&SNCPU_FLAG_Z) fZ = 0;
		if (t1&SNCPU_FLAG_N) fN = 0xFFFF;
		if (t1&SNCPU_FLAG_X) {pCpu->Regs.rX.b.h = 0; pCpu->Regs.rY.b.h = 0;}
		SNCPU_SETFLAG_E(pCpu->Regs.rE);

		SNCPU_SUBCYCLES(1);
		break;
        
		// addR_imm8_REP_
	SNCPU_OP_ALL(0xC2);
		SNCPU_FETCH8(t1);

		R_P |= t1; // reset flags
		R_P ^= t1; // 

		// update live flags
		if (t1&SNCPU_FLAG_C) fC = 0;
		if (t1&SNCPU_FLAG_Z) fZ = 1;
		if (t1&SNCPU_FLAG_N) fN = 0;
		SNCPU_SETFLAG_E(pCpu->Regs.rE);
		SNCPU_CHECKIRQ();

		SNCPU_SUBCYCLES(1);
		break;

	SNCPU_OP_ALL(0x10);
		// BPL
		SNCPU_BRREL(!(fN & 0x8000));
		break;

	SNCPU_OP_ALL(0x30);
		// BMI
		SNCPU_BRREL((fN & 0x8000));
		break;

	SNCPU_OP_ALL(0xF0);
		// BEQ
		SNCPU_BRREL(!(fZ&0xFFFF));
		break;

	SNCPU_OP_ALL(0xD0);
		// BNE
		SNCPU_BRREL((fZ&0xFFFF));
		break;

	SNCPU_OP_ALL(0x90);
		// BCC
		SNCPU_BRREL(fC==0);
		break;

	SNCPU_OP_ALL(0xB0);
		// BCS
		SNCPU_BRREL(fC!=0);
		break;

	SNCPU_OP_ALL(0x50);
		// BVC
		SNCPU_BRREL(!(R_P&SNCPU_FLAG_V));
		break;

	SNCPU_OP_ALL(0x70);
		// BVS
		SNCPU_BRREL((R_P&SNCPU_FLAG_V));
		break;

	SNCPU_OP_ALL(0x80);
		// BRA
		SNCPU_BRREL(1);
		break;

	SNCPU_OP_ALL(0x82);
		// BRL
		{
			Int32	iRel;				
			SNCPU_FETCH16(iRel);		
			iRel = (Int16)iRel;			
			// maintain bank
#if 1
			iRel+= rPC;
			rPC = (rPC & 0xFF0000) + (iRel & 0xFFFF);
#else
			rPC+=iRel;
#endif
			SNCPU_SUBCYCLES(1);			
		}
		break;


	SNCPU_OP_X0(0x54);
		// MVN
		{
			Uint32 uSrcBank, uDestBank;
			Uint8 uData;

			SNCPU_FETCH8(uDestBank);
			SNCPU_FETCH8(uSrcBank);
			uDestBank <<= 16;
			uSrcBank <<= 16;

			R_DB = uDestBank;

			SNCPU_READ8( uSrcBank | R_X16, uData );
			SNCPU_WRITE8(uDestBank | R_Y16, uData);

			R_X16++;
			R_Y16++;
			if (R_A16!=0) R_PC = (R_PC & 0xFF0000u) | ((R_PC - 3) & 0xFFFFu);
			R_A16--;
		}
		SNCPU_SUBCYCLES(2);
		break;

	SNCPU_OP_X1E1(0x54);
		// MVN
		{
			Uint32 uSrcBank, uDestBank;
			Uint8 uData;

			SNCPU_FETCH8(uDestBank);
			SNCPU_FETCH8(uSrcBank);
			uDestBank <<= 16;
			uSrcBank <<= 16;

			R_DB = uDestBank;

			SNCPU_READ8( uSrcBank | R_X8, uData );
			SNCPU_WRITE8(uDestBank | R_Y8, uData);

			R_X8++;
			R_Y8++;
			if (R_A16!=0) R_PC = (R_PC & 0xFF0000u) | ((R_PC - 3) & 0xFFFFu);
			R_A16--;
		}
		SNCPU_SUBCYCLES(2);
		break;


	SNCPU_OP_X0(0x44);
		// MVP
		{
			Uint32 uSrcBank, uDestBank;
			Uint8 uData;

			SNCPU_FETCH8(uDestBank);
			SNCPU_FETCH8(uSrcBank);
			uDestBank <<= 16;
			uSrcBank <<= 16;

			R_DB = uDestBank;

			SNCPU_READ8( uSrcBank | R_X16, uData );
			SNCPU_WRITE8(uDestBank | R_Y16, uData);

			R_X16--;
			R_Y16--;
			if (R_A16!=0) R_PC = (R_PC & 0xFF0000u) | ((R_PC - 3) & 0xFFFFu);
			R_A16--;
		}
		SNCPU_SUBCYCLES(2);
		break;

	SNCPU_OP_X1E1(0x44);
		// MVP
		{
			Uint32 uSrcBank, uDestBank;
			Uint8 uData;

			SNCPU_FETCH8(uDestBank);
			SNCPU_FETCH8(uSrcBank);
			uDestBank <<= 16;
			uSrcBank <<= 16;

			R_DB = uDestBank;

			SNCPU_READ8( uSrcBank | R_X8, uData );
			SNCPU_WRITE8(uDestBank | R_Y8, uData);

			R_X8--;
			R_Y8--;
			if (R_A16!=0) R_PC = (R_PC & 0xFF0000u) | ((R_PC - 3) & 0xFFFFu);
			R_A16--;
		}
		SNCPU_SUBCYCLES(2);
		break;

		// WAI
	SNCPU_OP_ALL(0xCB)
		if (!(pCpu->uSignal & SNCPU_SIGNAL_IRQ))
		{
			// set waiting signal
			pCpu->uSignal |= SNCPU_SIGNAL_WAI;
			R_PC = (R_PC & 0xFF0000u) | ((R_PC - 1) & 0xFFFFu);
			nCycles = 0;
		} else
		{
			pCpu->uSignal &= ~SNCPU_SIGNAL_WAI;
		}
		SNCPU_SUBCYCLES(2);
		break;

	SNCPU_OP_ALL(0x42)
		{
			// WDM: two-byte no-op
			Uint32 uDestBank;
			SNCPU_FETCH8(uDestBank);
#if SNCPU_FAST
			if (pCpu->uHacks & SNCPUHACK_WDM)
			{
				// $42 $XY: the branch with opcode $X0 and displacement $FY, at the end of a wait loop.
				// If it goes back there is nothing to do until the end of this slice
				Bool bTaken = FALSE;
				switch (uDestBank >> 4)
				{
				case 0x1: bTaken = !(fN & 0x8000); break;
				case 0x3: bTaken = (fN & 0x8000) != 0; break;
				case 0x5: bTaken = !(R_P & SNCPU_FLAG_V); break;
				case 0x7: bTaken = (R_P & SNCPU_FLAG_V) != 0; break;
				case 0x8: bTaken = TRUE; break;
				case 0x9: bTaken = fC == 0; break;
				case 0xB: bTaken = fC != 0; break;
				case 0xD: bTaken = (fZ & 0xFFFF) != 0; break;
				case 0xF: bTaken = !(fZ & 0xFFFF); break;
				}
				if (bTaken)
				{
					rPC = (rPC & 0xFF0000u) | ((rPC - 16 + (uDestBank & 15)) & 0xFFFFu);
					if (nCycles > 0) nCycles = 0;
				}
			}
#endif
			(void)uDestBank;
		}
		SNCPU_SUBCYCLES(2);
		break;
		default:	// unimplemented opcode
			SNCPU_SUBCYCLES(1);
		}
	}

	// restore registers
	SNCPU_PACKFLAGS();
	pCpu->Cycles	= nCycles;
	pCpu->Regs.rPC	= rPC;

	return 0;
}

