
#ifndef _SNES_H
#define _SNES_H

#include "emusys.h"

extern "C" {
#include "sndisasm.h"
#include "sncpu.h"
#include "snspcdisasm.h"
#include "snspc.h"
}
#include "snspcio.h"
#include "snspcdsp.h"
#include "snspcmix.h"
#include "snio.h"
#include "snppu.h"
#include "sndma.h"
#include "snrom.h"
#include "snppurender.h"
#include "sndebug.h"

// DSP-1 coprocessor support (Super Mario Kart, Pilotwings, ...)
#ifndef SNES_DSP1
#define SNES_DSP1 1
#endif

#include "sndsp1.h"
#include "sngsu.h"
#include "snsa1.h"
#include "snsdd1.h"
#include "snobc1.h"
#include "snmsu1.h"

// a cartridge with registers of its own at $6000-$7FFF in banks $00-$3F and $80-$BF
class ISnesPort
{
public:
	virtual ~ISnesPort() {}
	virtual Uint8	ReadPort(Uint32 uAddr) = 0;
	virtual void	WritePort(Uint32 uAddr, Uint8 uData) = 0;
};

#define SNES_RAMSIZE  0x20000
#define SNES_SRAMSIZE (256 * 1024)


// speed hacks (texts for menus are in emuoptions.cpp)
enum SnesHackE
{
	SNESHACK_IDLE       = 0x0001,	// skip passes of wait loops of the cpu and the sa-1 (exact)
	SNESHACK_GSUIDLE    = 0x0002,	// skip passes of loops that wait for the super fx (exact)
	SNESHACK_COARSESYNC = 0x0004,	// let the chips run for longer before they are brought up to date
	SNESHACK_PATCHES    = 0x0010,	// the rom has wait loop markers from a patch file (snhackfile.h)
	SNESHACK_PATCHESALL = 0x0020,	// ... and all of its other patches
	SNESHACK_GSUBATCH   = 0x0040,	// run the super fx to the end of its program at once

	// picture
	SNESHACK_WINDOWS    = 0x0400,	// no windows
	SNESHACK_COLORMATH  = 0x0800,	// no colour math

	SNESHACK_PICTURE    = 0x0C00,
	SNESHACK_ALL        = 0x0C77,	// (the bits in between were used once: settings may still have them)
	SNESHACK_DEFAULT    = SNESHACK_GSUIDLE
};

class SnesSystem : public Emu::System
{
public:
    SnesSystem();
    ~SnesSystem();
    SNCpuT *GetCpu() {return &m_Cpu;}
    SNSpcT *GetSpc() {return &m_Spc;}
    SNSpcDsp *GetSpcDsp() {return &m_SpcDsp;}
    SNSpcDspMixFull *GetSpcDspMixer() {return &m_SpcDspMixer;}
    SnesPPU *GetPPU() {return &m_PPU;}

    // replaces the renderer (NULL: the system's own); not during ExecuteFrame, unless the new one
    // can do without BeginRender
    void SetPPURender(ISnesPPURender *pRender);

    Uint32	GetFrame() {return m_uFrame;}
    Uint8	*GetSRAM() {return m_SRam;}
    Uint8	*GetRAM() {return m_Ram;}

    // speed hacks: a set of SnesHackE. Takes effect at the next frame; not part of save states.
    // Selects the cpu core for all consoles (the fast one runs the others without hacks)
    void	SetHacks(Uint32 uHacks);
    Uint32	GetHacks() {return m_uHacks;}

    // connects registers to the cartridge that was set last. SetRom removes them
    void	SetPort(ISnesPort *pPort);

    void 	SetRom(class Emu::Rom *pRom);
    void	SetSnesRom(SnesRom *pRom);
    void	Reset();
    void	SoftReset();
	void	ExecuteFrame(Emu::SysInputT *pInput, class CRenderSurface *pTarget, class CMixBuffer *pSound, ModeE eMode);

    void	SaveState(struct SnesStateT *pState);
    Bool	RestoreState(struct SnesStateT *pState);

    // a whole save state, with the cartridge chips' state (see snstate.cpp)
    void    SaveState(void *pState, Int32 nStateBytes);
    void    RestoreState(void *pState, Int32 nStateBytes);
    Int32   GetStateSize();
    // true if a state of this size can be restored (the current size, or an older state without
    // the chips' state)
    Bool    IsStateSizeValid(Int32 nStateBytes);

    Int32   GetSRAMBytes();
    Uint8   *GetSRAMData();

	virtual char *GetString(StringE eString);
    virtual Uint32 GetSampleRate() {return 32000;}

    // MSU-1 data/audio streaming (active when <base>.msu or <base>-N.pcm exists)
    void    SetMsu1FileOps(const SNMsu1FileOpsT *pOps) {m_Msu1.SetFileOps(pOps);}
    Bool    OpenMsu1(const char *pRomPath, const char *pEntryName = NULL);
    void    CloseMsu1();
    Bool    IsMsu1Active() const {return m_bMsu1;}
    SNMsu1  *GetMsu1() {return &m_Msu1;}

    static Char *GetRegName(Uint32 uAddr);


private:
	SNCpuT		m_Cpu;
	SnesPPU		m_PPU;
	SnesDMAC	m_DMAC;
	SnesIO		m_IO;
	SNSpcIO		m_SpcIO;
	SNSpcT		m_Spc;
	SNSpcDsp	m_SpcDsp;
#if SNES_DSP1
	// extra hardware
	ISNDSP		*m_pDsp;


	SNDSP1		m_DSP1;
	Uint32		m_uDspStatusMask;	// address bit that selects the status register
#endif

	// cartridge coprocessor running alongside the cpu (super fx, ...)
	SNCoproc	*m_pCoproc;
	Int32		m_iCoprocTime;		// frame cycle the coprocessor has been run up to
	SNGsu		m_Gsu;
	SNSa1		m_Sa1;

	Uint32		m_uHacks;			// SnesHackE
	Int32		m_nSpcSync;			// the sound cpu and the coprocessor are not brought up to date
	Int32		m_nCoprocSync;		// for less than this many cycles

	// super fx wait loop skipping (see SkipGsuWait; not saved, reset every frame)
	Uint32		m_uGsuWaitPC;		// pc of the last SFR read
	Int32		m_iGsuWaitTime;		// frame cycle of that read
	Int32		m_iGsuWaitPeriod;	// cycles between the last two reads from that pc

	// with SNESHACK_GSUBATCH (not part of the state)
	Bool		m_bGsuPending;		// the super fx has stopped, but at a time that the cpu has not reached
	Int32		m_iGsuStop;			// frame cycle of the last read that still sees it running
	Int32		m_nFrameCycles;		// length of this frame

	// loops that wait for the SA-1, with SNESHACK_IDLE (not part of the state)
	enum {SA1WAITREADS = 4};
	struct Sa1WaitReadT
	{
		Uint32	uAddr;
		Int32	iTime;				// frame cycle
		Uint8	uData;
	};
	Sa1WaitReadT m_Sa1Wait[SA1WAITREADS];	// what this pass of the loop read from the SA-1
	Sa1WaitReadT m_Sa1Replay[SA1WAITREADS];	// reads of the next pass, which the SA-1 is already past
	Uint32		m_nSa1Replay;
	Bool		m_bSa1WaitIRQ;		// the SA-1's interrupt line has changed, and the cpu does not know yet

	// cartridge chips without their own clock
	Bool		m_bSdd1;
	SNSdd1		m_Sdd1;
	Bool		m_bObc1;
	SNObc1		m_Obc1;
	Bool		m_bMsu1;
	SNMsu1		m_Msu1;

	SnesRom		*m_pRom;
	ISnesPort	*m_pPort;

	SnesPPURender	m_PPURender;
	ISnesPPURender	*m_pPPURender;		// the renderer in use
	SNSpcDspMixFull		m_SpcDspMixer;		    // non-deterministic mixer
	SNSpcDspMixSilent	m_SpcDspSilentMixer;    // deterministic mixer

	Uint32		m_uSramSize;
	Uint8		m_Ram[SNES_RAMSIZE] _ALIGN(16);
	Uint8		m_SRam[SNES_SRAMSIZE] _ALIGN(16);


private:
	void	ResetChips();
	Int32	GetChipStateSize();
	Int32	GetCartStateSize();

	static Uint8 SNCPU_TRAPFUNC ReadMem(SNCpuT *pCpu, Uint32 uAddr);
	static void SNCPU_TRAPFUNC  WriteMem(SNCpuT *pCpu, Uint32 uAddr, Uint8 uData);
	static Uint8 SNCPU_TRAPFUNC Read2000(SNCpuT *pCpu, Uint32 uAddr);
	static void SNCPU_TRAPFUNC  Write2000(SNCpuT *pCpu, Uint32 uAddr, Uint8 uData);
	static Uint8 SNCPU_TRAPFUNC Read4000(SNCpuT *pCpu, Uint32 uAddr);
	static void SNCPU_TRAPFUNC  Write4000(SNCpuT *pCpu, Uint32 uAddr, Uint8 uData);
	static Uint8 SNCPU_TRAPFUNC ReadSRAM(SNCpuT *pCpu, Uint32 uAddr);
	static Uint8 SNCPU_TRAPFUNC ReadPort(SNCpuT *pCpu, Uint32 uAddr);
	static void SNCPU_TRAPFUNC  WritePort(SNCpuT *pCpu, Uint32 uAddr, Uint8 uData);
	static Uint8 SNCPU_TRAPFUNC ReadOBC1(SNCpuT *pCpu, Uint32 uAddr);
	static void SNCPU_TRAPFUNC  WriteOBC1(SNCpuT *pCpu, Uint32 uAddr, Uint8 uData);
	static void SNCPU_TRAPFUNC  WriteSRAM(SNCpuT *pCpu, Uint32 uAddr, Uint8 uData);
#ifdef SNES_DSP1
	static Uint8 SNCPU_TRAPFUNC ReadDSP1(SNCpuT *pCpu, Uint32 uAddr);
	static void SNCPU_TRAPFUNC  WriteDSP1(SNCpuT *pCpu, Uint32 uAddr, Uint8 uData);
#endif 
    static Uint8 SNCPU_TRAPFUNC Read2000Debug(SNCpuT *pCpu, Uint32 uAddr);
    static Uint8 SNCPU_TRAPFUNC Read4000Debug(SNCpuT *pCpu, Uint32 uAddr);
    static void SNCPU_TRAPFUNC  Write2000Debug(SNCpuT *pCpu, Uint32 uAddr, Uint8 uData);
    static void SNCPU_TRAPFUNC  Write4000Debug(SNCpuT *pCpu, Uint32 uAddr, Uint8 uData);



	void	MapLoRom();
	void	MapHiRom();
	void	MapMem(struct SnesMemMapT *pMemMap);
	void	MapMem(SNRomMappingE eRomMapping, Uint32 uFlags);
	void	DumpMemMap();

	void	SetFastRom();
	void	SetSlowRom();

	void	SyncSPC(Int32 uExtra = 0);
	void	SyncPPU();
	void	SyncCoproc();
	void	SyncCoprocRead();
	void	SkipGsuWait();
	void	RunGsuBatch(Int32 iEnd);
	Bool	IsGsuWaitLoop(Uint32 uPC);
	Uint8	ReadSa1Wait(Uint32 uAddr, Uint8 uData);
	Bool	ReplaySa1Wait(Uint32 uAddr, Uint8 *puData);
	Bool	IsSa1WaitLoop(Uint32 uPC);
	static Int32 SkipSa1Wait(SNCpuT *pCpu, Uint32 uPC, Int32 iPeriod, Int32 nPasses);
	void	UpdateIRQ();
	void	ExecuteLine();
    void    ExecuteWithIRQ(Int32 nCycles, Int32 &nIRQCycles);
    void    ExecuteCPU(Int32 nExecCycles);
};

void SnesDebugBegin(SnesSystem *pSnes, const char *pFileName);
void SnesDebugEnd();

#endif

