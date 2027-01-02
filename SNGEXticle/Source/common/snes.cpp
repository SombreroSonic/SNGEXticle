#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include "types.h"
#include "snes.h"
#include "rendersurface.h"
#include "console.h"
#include "prof.h"
#include "sntiming.h"
#include "sndebug.h"
extern "C" {
#include "sncpu_c.h"
};


#define SNES_SYNCPPUEVERYLINE (CODE_DEBUG && 0) 


void SnesSystem::SyncSPC(Int32 uExtra)
{
	Int32 nCycles;

/*#if SNES_DEBUG
    if (g_bStateDebug)
    {
        ConDebug("SyncSPC cpu=%06d spc=%06d\n", 
            SNCPUGetCounter(&m_Cpu, SNCPU_COUNTER_FRAME),
            SNSPCGetCounter(&m_Spc, SNSPC_COUNTER_FRAME)
            );

    }
#endif */     

    Int32 CpuTime = SNCPUGetCounter(&m_Cpu, SNCPU_COUNTER_FRAME);
    Int32 SpcTime = SNSPCGetCounter(&m_Spc, SNSPC_COUNTER_FRAME);

    // get cycle count 
    nCycles = CpuTime - SpcTime - m_Spc.Cycles;
    nCycles += uExtra;
    if (nCycles > m_nSpcSync)
    {
        //SnesDebug("SNSPCExec: %d\n", nCycles);
        // execute SPC
        PROF_ENTER("SNSpcExecute");
        SNSPCExecute(&m_Spc, nCycles);
        PROF_LEAVE("SNSpcExecute");

#if SNSPCIO_WRITEQUEUE
        // The sound cpu stops before an instruction that would run past the end. Writes that are
        // later than that must wait: it would miss the first of two writes to the same port, which
        // some games send just far enough apart (Bubsy II hung on its title screen now and then)
        m_SpcIO.SyncQueue(SNSPCGetCounter(&m_Spc, SNSPC_COUNTER_FRAME));
#endif
    }

//#if SNES_DEBUG
//    if (g_bStateDebug)
//    {
//        ConDebug("DoneSyncSPC cpu=%06d spc=%06d\n", 
//            SNCPUGetCounter(&m_Cpu, SNCPU_COUNTER_FRAME),
//            SNSPCGetCounter(&m_Spc, SNSPC_COUNTER_FRAME)
//            );
//
//    }
//#endif      

    
    
    
    
    /*
    // get cycle count 
    nCycles = SNCPUGetCounter(&m_Cpu, SNCPU_COUNTER_FRAME) - SNSPCGetCounter(&m_Spc, SNSPC_COUNTER_FRAME);
    nCycles += uExtra;

    // get cycle count 
    PROF_ENTER("SNSpcExecute");
    SNSPCExecuteToCycle( &m_Spc, nCycles );
    PROF_LEAVE("SNSpcExecute");

#if SNSPCIO_WRITEQUEUE
    m_SpcIO.SyncQueueAll();
#endif
*/


    /*
	// get cycle count 
	nCycles = SNCPUGetCounter(&m_Cpu, SNCPU_COUNTER_FRAME) - SNSPCGetCounter(&m_Spc, SNSPC_COUNTER_FRAME);
	nCycles += uExtra;
	if (nCycles > (SNSPC_CYCLE * SNES_SPCMINCYCLES))
	{
		//SnesDebug("SNSPCExec: %d\n", nCycles);
		// execute SPC
        PROF_ENTER("SNSpcExecute");
		SNSPCExecute(&m_Spc, nCycles);
        PROF_LEAVE("SNSpcExecute");

		#if SNSPCIO_WRITEQUEUE
		m_SpcIO.SyncQueueAll();
		#endif
	}
    */
}


inline void SnesSystem::SyncPPU()
{
	// sync ppu to current line
	m_PPU.Sync(m_uLine);
}

#if SNES_DEBUG
Uint8 SNCPU_TRAPFUNC SnesSystem::Read2000Debug(SNCpuT *pCpu, Uint32 uAddr)
{
    Uint8 uData = Read2000(pCpu, uAddr);
    if (Snes_bDebugIO)
        SnesDebugReadData(uAddr, uData);
    return uData;
}
#endif


Uint8 SNCPU_TRAPFUNC SnesSystem::Read2000(SNCpuT *pCpu, Uint32 uAddr)
{
	SnesSystem *pSnes = (SnesSystem *)pCpu->pUserData;
	SnesPPURegsT *pPPURegs = (SnesPPURegsT *)pSnes->m_PPU.GetRegs();

	uAddr &= 0xFFFF;

	if (uAddr < 0x2008 && pSnes->m_bMsu1)
	{
		return pSnes->m_Msu1.ReadIO(uAddr);
	}

	if (uAddr >= 0x2200 && pSnes->m_pCoproc && pSnes->m_pCoproc->IsIO(uAddr))
	{
		Uint8 uReplay;
		if (pSnes->m_nSa1Replay > 0 && pSnes->ReplaySa1Wait(uAddr, &uReplay)) return pSnes->ReadSa1Wait(uAddr, uReplay);

		if (uAddr >= 0x3000 && uAddr < 0x3800 && pSnes->m_pCoproc == &pSnes->m_Sa1)
		{
			if (!pSnes->m_Sa1.IsIRamIdle() || pSnes->m_bSa1WaitIRQ)
			{
				pSnes->SyncCoprocRead();
				pSnes->UpdateIRQ();
				pSnes->m_bSa1WaitIRQ = FALSE;
			}
			return pSnes->ReadSa1Wait(uAddr, pSnes->m_Sa1.ReadIRam(uAddr));
		}
		if (uAddr == 0x3030 && pSnes->m_pCoproc == &pSnes->m_Gsu && (pSnes->m_uHacks & SNESHACK_GSUIDLE))
		{
			pSnes->SkipGsuWait();
		}
		pSnes->SyncCoprocRead();
		Uint8 uData = pSnes->m_bGsuPending ? pSnes->m_Gsu.ReadIOBusy(uAddr) : pSnes->m_pCoproc->ReadIO(uAddr);
		pSnes->UpdateIRQ();
		pSnes->m_bSa1WaitIRQ = FALSE;
		return (uAddr == 0x2300 && pSnes->m_pCoproc == &pSnes->m_Sa1) ? pSnes->ReadSa1Wait(uAddr, uData) : uData;
	}

/*	if (uAddr < 0x2140)
	{
		// ppu read
		return pSnes->m_PPU.Read8(uAddr);
	} else*/
	switch (uAddr)
	{

	case 0x2137: // slhv
		//SnesDebug("readppu_slhv\n");
		pPPURegs->ophct.Reg.w = (SNCPUGetCounter(&pSnes->m_Cpu, SNCPU_COUNTER_LINE) + 14) >> 2;
		pPPURegs->opvct.Reg.w = pSnes->m_uLine & 0x1FF;
		//pPPURegs->opvct.Reg.w |= (pPPURegs->opvct.Reg.w << 8) & 0xFE00;
		//pPPURegs->opvct.Reg.w = 0xE1;
		return 0;

	case 0x2138: // read oam
		#if SNPPU_WRITEQUEUE
		pSnes->SyncPPU();
		#endif
        return pSnes->m_PPU.ReadOAMDATA();

	case 0x213c: // ophct
		return pPPURegs->ophct.Read8();

	case 0x213d: // opvct
		return pPPURegs->opvct.Read8();

	case 0x213e: // stat77
		return pPPURegs->stat77;

	case 0x213f: // stat78
		pPPURegs->ophct.Reset();
		pPPURegs->opvct.Reset();
		return pPPURegs->stat78; // NTSC/PAL bit 4
	case 0x2134: //mpyl
		#if SNPPU_WRITEQUEUE
		pSnes->SyncPPU();
		#endif
		return pPPURegs->mpyl;
	case 0x2135: //mpym
		#if SNPPU_WRITEQUEUE
		pSnes->SyncPPU();
		#endif
		return pPPURegs->mpym;
	case 0x2136: //mpyh
		#if SNPPU_WRITEQUEUE
		pSnes->SyncPPU();
		#endif
		return pPPURegs->mpyh;
	case 0x2139:
		#if SNPPU_WRITEQUEUE
		pSnes->SyncPPU();
		#endif
		return pSnes->m_PPU.ReadVMDATAL();
	case 0x213a:	// vmdatah (video port data hi)
		#if SNPPU_WRITEQUEUE
		pSnes->SyncPPU();
		#endif
		return pSnes->m_PPU.ReadVMDATAH();

	case 0x213b:
		#if SNPPU_WRITEQUEUE
		pSnes->SyncPPU();
		#endif
		return pSnes->m_PPU.ReadCGDATA();

	case 0x2140: // apui00
	case 0x2141: // apui01
	case 0x2142: // apui02
	case 0x2143: // apui03
		pSnes->SyncSPC();
		return pSnes->m_SpcIO.m_Regs.apu_r[uAddr & 3];

	case 0x2180:	// WMDATA
		{
			Uint8 uData;
			// read from ram
			uData = pSnes->m_Ram[pSnes->m_IO.m_Regs.wmadd];
			// increment memory address
			pSnes->m_IO.m_Regs.wmadd++;
			pSnes->m_IO.m_Regs.wmadd &= 0x1FFFF;
			return uData;
		}

	default:
		#if SNES_DEBUG
        if (Snes_bDebugUnhandledIO)
            SnesDebugRead(uAddr);
		#endif
		break;
	}

	return uAddr >> 8;
}

//#define SNES_SPCWRITE_LATENCY (21)
#define SNES_SPCWRITE_LATENCY (0)

#if SNES_DEBUG
void SNCPU_TRAPFUNC SnesSystem::Write2000Debug(SNCpuT *pCpu, Uint32 uAddr, Uint8 uData)
{
    if (Snes_bDebugIO)
        SnesDebugWrite(uAddr, uData);
    Write2000(pCpu, uAddr, uData);
}
#endif

void SNCPU_TRAPFUNC SnesSystem::Write2000(SNCpuT *pCpu, Uint32 uAddr, Uint8 uData)
{
	SnesSystem *pSnes = (SnesSystem *)pCpu->pUserData;

	uAddr &= 0xFFFF;

	if (uAddr < 0x2008 && pSnes->m_bMsu1)
	{
		pSnes->m_Msu1.WriteIO(uAddr, uData);
		return;
	}

	if (uAddr >= 0x2200 && pSnes->m_pCoproc && pSnes->m_pCoproc->IsIO(uAddr))
	{
		pSnes->SyncCoproc();
		if (pSnes->m_bGsuPending && ((uAddr & 0xFF3F) == 0x301F || ((uAddr & 0xFF3F) == 0x3030 && !(uData & 0x20))))
		{
			// started again, or stopped by the cpu, before its STOP
			pSnes->m_bGsuPending = FALSE;
			pSnes->m_Gsu.ClearIRQ();
		}
		pSnes->m_pCoproc->WriteIO(uAddr, uData);
		if (pSnes->m_pCoproc == &pSnes->m_Gsu && !pSnes->m_Gsu.IsRunning())
		{
			// (it may have been ahead)
			Int32 iNow = SNCPUGetCounter(pCpu, SNCPU_COUNTER_FRAME);
			if (pSnes->m_iCoprocTime > iNow) pSnes->m_iCoprocTime = iNow;
		}
		pSnes->UpdateIRQ();
		return;
	}

	if (uAddr >= 0x2100 && uAddr < 0x2134)
	{
		// enqueue write to ppu, if it fails (full) then force a sync 
		#if SNPPU_WRITEQUEUE
		while (!pSnes->m_PPU.EnqueueWrite(pSnes->m_uLine, uAddr, uData))
		{
			// sync ppu
			pSnes->SyncPPU();
		}
		#else
		// sync ppu before writing to it
		pSnes->SyncPPU();

		// ppu write
		pSnes->m_PPU.Write8(uAddr, uData);
		#endif
	} else
	if (uAddr >= 0x2140)
	{
		switch(uAddr)
		{
			case 0x2140:	// apui00
			case 0x2141:	// apui01
			case 0x2142:	// apui02
			case 0x2143:	// apui03
				// theory:
				// sync for an EXTRA spc cycle here because write does not happen
				// until one cycle later

				#if SNSPCIO_WRITEQUEUE
				// enqueue write, if this fails then the queue is full!
				if (!pSnes->m_SpcIO.EnqueueWrite(SNCPUGetCounter(pCpu, SNCPU_COUNTER_FRAME) + SNES_SPCWRITE_LATENCY, uAddr & 3, uData))
				#endif
				{
					// sync spc immediately, this causes it to "catch up" so we can perform the write
					pSnes->SyncSPC(SNES_SPCWRITE_LATENCY);
					#if SNSPCIO_WRITEQUEUE
					pSnes->m_SpcIO.SyncQueueAll();
					#endif

					// perform write to spc
					pSnes->m_SpcIO.m_Regs.apu_w[uAddr & 3] =  uData;
				}

				break;

			case 0x2180:	// WMDATA
				// write directly to ram
				pSnes->m_Ram[pSnes->m_IO.m_Regs.wmadd] = uData;
				// increment memory address
				pSnes->m_IO.m_Regs.wmadd++;
				pSnes->m_IO.m_Regs.wmadd &= 0x1FFFF;
				break;
			case 0x2181:	// WMADDL
				pSnes->m_IO.m_Regs.wmadd &= ~0x0000FF;
				pSnes->m_IO.m_Regs.wmadd |= (uData & 0xFF) << 0;
				break;

			case 0x2182:	// WMADDM
				pSnes->m_IO.m_Regs.wmadd &= ~0x00FF00;
				pSnes->m_IO.m_Regs.wmadd |= (uData & 0xFF) << 8;
				break;

			case 0x2183:	// WMADDH
				pSnes->m_IO.m_Regs.wmadd &= ~0xFF0000;
				pSnes->m_IO.m_Regs.wmadd |= (uData & 0x01) << 16;
				break;

			case 0x2184:	// ?? dk country
				break;

			default:
				#if SNES_DEBUG
                if (Snes_bDebugUnhandledIO)
                    SnesDebugWrite(uAddr, uData);
				#endif
				break;
		}
	}
}

#if CODE_DEBUG
Uint8 _CPUHackMem[0x10000];
#endif


#if SNES_DEBUG
Uint8 SNCPU_TRAPFUNC SnesSystem::Read4000Debug(SNCpuT *pCpu, Uint32 uAddr)
{
    Uint8 uData = Read4000(pCpu, uAddr);
    if (Snes_bDebugIO)
        SnesDebugReadData(uAddr, uData);
    return uData;
}
#endif

Uint8 SNCPU_TRAPFUNC SnesSystem::Read4000(SNCpuT *pCpu, Uint32 uAddr)
{
	SnesSystem *pSnes = (SnesSystem *)pCpu->pUserData;
	SnesIO *pIO = &pSnes->m_IO;

	uAddr &= 0xFFFF;

	if (uAddr >= 0x4300 && uAddr < 0x4380)
	{
		// read from DMA controller
		return pSnes->m_DMAC.Read8((uAddr>>4) & 7, uAddr & 0xF);
	} else
	if (pSnes->m_bSdd1 && pSnes->m_Sdd1.IsIO(uAddr))
	{
		return pSnes->m_Sdd1.ReadIO(uAddr);
	} else
	switch (uAddr)
	{
    //
    // 40XX
    //
    case 0x4016:	// serial joystick port
        SNCPUConsumeCycles(&pSnes->m_Cpu, 2);       //access from 4000>41FF is 1.78mhz
        return pIO->ReadSerial0();
    case 0x4017:
        SNCPUConsumeCycles(&pSnes->m_Cpu, 2);       //access from 4000>41FF is 1.78mhz
        return pIO->ReadSerial1();

    //
    // 42XX
    //
    case 0x4202:	// wrmpya (multiplicand-a)
		return 0; // ? pIO->m_Regs.wrmpya
	case 0x4203:	// wrmpyb (multiplicand-b)
		return 0; // ? pIO->m_Regs.wrmpyb = uData;

    case 0x420B:	// mdmaen (DMA enable register)
        return pSnes->m_DMAC.GetMDMAEnable();
    case 0x420C:
        return pSnes->m_DMAC.GetHDMAEnable();

    case 0x4210:	// RDNMI
        {
            // the bits that are not connected read as the last byte on the bus, normally the high byte
            // of the address
            Uint8 uData = (pIO->m_Regs.rdnmi & 0x8F) | 0x40;

            // clear RDNMI on read
            pIO->m_Regs.rdnmi &= ~0x80;

            // set new nmi signal
            SNCPUSignalNMI(pCpu, pIO->m_Regs.rdnmi & pIO->m_Regs.nmitimen & 0x80);
            return uData;
        }

    case 0x4211:	// TIMEUP 
        {
            Uint8 uData = (pIO->m_Regs.timeup & 0x80) | 0x42;
            pIO->m_Regs.timeup &= ~0x80;
            pSnes->UpdateIRQ();
            return uData;
        }
    case 0x4212:	// HVBJOY
        return (pIO->m_Regs.hvbjoy & 0xC1) | 0x02;

    case 0x4213:	// RDIO
        return 0;

	case 0x4214:	// RDDIVL
		return pIO->m_Regs.rddiv.b.l;

	case 0x4215:	// RDDIVH
		return pIO->m_Regs.rddiv.b.h;

	case 0x4216:	// RDMPYL
		return pIO->m_Regs.rdmpy.b.l;

	case 0x4217:	// RDMPYH
		return pIO->m_Regs.rdmpy.b.h;

	case 0x4218:	// JOY1L
		return pIO->m_Regs.joy1.b.l;
	case 0x4219:	// JOY1H
		return pIO->m_Regs.joy1.b.h;

	case 0x421A:	// JOY2L
		return pIO->m_Regs.joy2.b.l;
	case 0x421B:	// JOY2H
		return pIO->m_Regs.joy2.b.h;

	case 0x421C:	// JOY3L
		return pIO->m_Regs.joy3.b.l;
	case 0x421D:	// JOY3H
		return pIO->m_Regs.joy3.b.h;

	case 0x421E:	// JOY4L
		return pIO->m_Regs.joy4.b.l;
	case 0x421F:	// JOY4H
		return pIO->m_Regs.joy4.b.h;

	default:
		break;
	}
	#if SNES_DEBUG
    if (Snes_bDebugUnhandledIO)
	    SnesDebugRead(uAddr);
	#endif
	return uAddr >> 8;
}

#if SNES_DEBUG
void SNCPU_TRAPFUNC SnesSystem::Write4000Debug(SNCpuT *pCpu, Uint32 uAddr, Uint8 uData)
{
    if (Snes_bDebugIO)
        SnesDebugWrite(uAddr, uData);

    _CPUHackMem[uAddr & 0xFFFF]= uData;

    Write4000(pCpu, uAddr, uData);
}
#endif

void SNCPU_TRAPFUNC SnesSystem::Write4000(SNCpuT *pCpu, Uint32 uAddr, Uint8 uData)
{
	SnesSystem *pSnes = (SnesSystem *)pCpu->pUserData;

	uAddr &= 0xFFFF;

	if (uAddr >= 0x4300 && uAddr < 0x4380)
	{
		// write to DMA controller
		pSnes->m_DMAC.Write8((uAddr>>4) & 7, uAddr & 0xF, uData);
	} else
	if (pSnes->m_bSdd1 && pSnes->m_Sdd1.IsIO(uAddr))
	{
		pSnes->m_Sdd1.WriteIO(uAddr, uData);
	} else
	{
		SnesIO *pIO = &pSnes->m_IO;

		switch (uAddr)
		{
        case 0x4016:	// reset serial joystick port?
            SNCPUConsumeCycles(&pSnes->m_Cpu, 2);       //access from 4000>41FF is 1.78mhz
            pIO->WriteSerial(uData);
            break;

        case 0x4200:	// nmitimen
            pIO->m_Regs.nmitimen = uData;

            // unconfirmed:
            // should nmi be disabled if someone set 0 to nmitimen register?
            // this breaks final fight
            // has nmi enable been set to zero?
            if ( !( uData & 0x80 ))
            {
                // if so, disable 'BLANK NMI' for good
                if ( pIO->m_Regs.rdnmi & 0x80 )
                {
//                    pIO->m_Regs.rdnmi &= ~0x80;
                }
            }

            // have v-en and h-en been set to zero?
            if ( !(uData & (0x20|0x10)) )
            {
                if ( pIO->m_Regs.timeup & 0x80 )
                {
                    // remove timeup bit
                    pIO->m_Regs.timeup &= ~0x80;
                }
                // clear IRQ
                pSnes->UpdateIRQ();
            }

            // set new nmi signal
            SNCPUSignalNMI(pCpu, pIO->m_Regs.rdnmi & pIO->m_Regs.nmitimen & 0x80);
            break;

        case 0x4201:	// wrio (programmable i/o port)
            // confirmed:
            // setting this to a value will cause the h/v latching to be controlled
            // by external latching (v-count seemed to stick at E1)
            pIO->m_Regs.wrio = uData;
            break;

		case 0x4202:	// wrmpya (multiplicand-a)
			pIO->m_Regs.wrmpya = uData;
			break;
		case 0x4203:	// wrmpyb (multiplicand-b)
			pIO->m_Regs.wrmpyb = uData;

			// multiply
			pIO->m_Regs.rdmpy.w = pIO->m_Regs.wrmpya * pIO->m_Regs.wrmpyb;
			break;

		case 0x4204:	// wrdivl (multiplier-c low)
			pIO->m_Regs.wrdiv.b.l = uData;
			break;
		case 0x4205:	// wrdivh (multiplier-c high)
			pIO->m_Regs.wrdiv.b.h = uData;
			break;
		case 0x4206:	// wrdivb (divisor-b)
			pIO->m_Regs.wrdivb  = uData;
			if (uData!=0)
			{
				pIO->m_Regs.rddiv.w = pIO->m_Regs.wrdiv.w / pIO->m_Regs.wrdivb;
				pIO->m_Regs.rdmpy.w = pIO->m_Regs.wrdiv.w % pIO->m_Regs.wrdivb;
			} else
			{
                // divide by zero
				pIO->m_Regs.rddiv.w = 0xFFFF;
				pIO->m_Regs.rdmpy.w = pIO->m_Regs.wrdiv.w;
			}
			break;

        case 0x4207:	// htmel (video horizontal IRQ beam position)
            pIO->m_Regs.htime.b.l = uData;
            break;
        case 0x4208:	// htmeh (video horizontal IRQ beam position)
            pIO->m_Regs.htime.b.h = uData & 1;
            break;
        case 0x4209:	// vtmel (video vertical IRQ beam position)
            pIO->m_Regs.vtime.b.l = uData;
            break;
        case 0x420A:	// vtmeh (video vertical IRQ beam position)
            pIO->m_Regs.vtime.b.h = uData & 1;
            break;

		case 0x420B:	// mdmaen (DMA enable register)
			pSnes->m_DMAC.SetMDMAEnable(uData);
			if (uData != 0)
			{
                // we've got DMA, so abort execution
                SNCPUSignalDMA(pCpu, 1);
			}
			break;

		case 0x420C:	// hdmaen (HDMA enable register)
			pSnes->m_DMAC.SetHDMAEnable(uData);
			break;

        case 0x420D:	// memsel (cycle speed register)
            if ((pIO->m_Regs.memsel ^ uData) & 1)
            {
                if (uData & 1)
                {
                    pSnes->SetFastRom();
                } else
                {
                    pSnes->SetSlowRom();
                }
                pIO->m_Regs.memsel = uData;
            }
            break;

		case 0x4211:	// TIMEUP (read-only / read-to-ack per SNES spec)
			break;

		case 0x4212:	// HVBJOY
			break;

		case 0x4214:	// RDDIVL
		case 0x4215:	// RDDIVH
		case 0x4216:	// RDMPYL
		case 0x4217:	// RDMPYH 
			break; // mario ??

		default:
			#if SNES_DEBUG
            if (Snes_bDebugUnhandledIO)
			    SnesDebugWrite(uAddr, uData);
			#endif
			break;
		}
	}

}

Uint8 SNCPU_TRAPFUNC SnesSystem::ReadMem(SNCpuT *pCpu, Uint32 uAddr)
{
//	SnesSystem *pSnes = (SnesSystem *)pCpu->pUserData;
	#if SNES_DEBUG
    if (Snes_bDebugUnhandledIO)
	SnesDebugRead(uAddr);
	#endif
	return 0;
}


void SNCPU_TRAPFUNC SnesSystem::WriteMem(SNCpuT *pCpu, Uint32 uAddr, Uint8 uData)
{
//	SnesSystem *pSnes = (SnesSystem *)pCpu->pUserData;
	#if SNES_DEBUG
    if (Snes_bDebugUnhandledIO)
        SnesDebugWrite(uAddr, uData);
	#endif
}

Uint8 SNCPU_TRAPFUNC SnesSystem::ReadSRAM(SNCpuT *pCpu, Uint32 uAddr)
{
	SnesSystem *pSnes = (SnesSystem *)pCpu->pUserData;
	Uint8 *pSRAM =  pSnes->GetSRAM();
	return pSRAM[uAddr & (pSnes->m_uSramSize-1)];
}


void SNCPU_TRAPFUNC SnesSystem::WriteSRAM(SNCpuT *pCpu, Uint32 uAddr, Uint8 uData)
{
	SnesSystem *pSnes = (SnesSystem *)pCpu->pUserData;
	Uint8 *pSRAM =  pSnes->GetSRAM();

	pSRAM[uAddr & (pSnes->m_uSramSize-1)] = uData;
}

Uint8 SNCPU_TRAPFUNC SnesSystem::ReadPort(SNCpuT *pCpu, Uint32 uAddr)
{
	return ((SnesSystem *)pCpu->pUserData)->m_pPort->ReadPort(uAddr);
}

void SNCPU_TRAPFUNC SnesSystem::WritePort(SNCpuT *pCpu, Uint32 uAddr, Uint8 uData)
{
	((SnesSystem *)pCpu->pUserData)->m_pPort->WritePort(uAddr, uData);
}

void SnesSystem::SetPort(ISnesPort *pPort)
{
	m_pPort = pPort;
	for (Uint32 uBank = 0; uBank < 0x100; uBank++)
	{
		if ((uBank & 0x7F) >= 0x40) continue;
		SNCPUSetBank(&m_Cpu, (uBank << 16) | 0x6000, 0x2000, NULL, FALSE);
		SNCPUSetTrap(&m_Cpu, (uBank << 16) | 0x6000, 0x2000, pPort ? ReadPort : ReadMem, pPort ? WritePort : WriteMem);
	}
}

Uint8 SNCPU_TRAPFUNC SnesSystem::ReadOBC1(SNCpuT *pCpu, Uint32 uAddr)
{
	SnesSystem *pSnes = (SnesSystem *)pCpu->pUserData;
	return pSnes->m_Obc1.Read(uAddr & 0xFFFF);
}

void SNCPU_TRAPFUNC SnesSystem::WriteOBC1(SNCpuT *pCpu, Uint32 uAddr, Uint8 uData)
{
	SnesSystem *pSnes = (SnesSystem *)pCpu->pUserData;
	pSnes->m_Obc1.Write(uAddr & 0xFFFF, uData);
}

#ifdef SNES_DSP1

Uint8 SNCPU_TRAPFUNC SnesSystem::ReadDSP1(SNCpuT *pCpu, Uint32 uAddr)
{
	SnesSystem *pSnes = (SnesSystem *)pCpu->pUserData;

	if (pSnes->m_pDsp)
	{
		if (uAddr & pSnes->m_uDspStatusMask)
			return pSnes->m_pDsp->ReadStatus(uAddr);
		else
			return pSnes->m_pDsp->ReadData(uAddr);
	}
#if SNES_DEBUG
    if (Snes_bDebugUnhandledIO)
        SnesDebugRead(uAddr);
#endif
	return uAddr >> 8;
}


void SNCPU_TRAPFUNC SnesSystem::WriteDSP1(SNCpuT *pCpu, Uint32 uAddr, Uint8 uData)
{
	SnesSystem *pSnes = (SnesSystem *)pCpu->pUserData;

	switch ((pSnes->m_pDsp && !(uAddr & pSnes->m_uDspStatusMask)) ? 1 : 0)
	{
	case 1:
		pSnes->m_pDsp->WriteData(uAddr, uData);
		break;
	default:
		// ??
		#if SNES_DEBUG
        if (Snes_bDebugUnhandledIO)
            SnesDebugWrite(uAddr, uData);
		#endif
		break;
	}

}

#endif


//
//
//








//
//
//

SnesSystem::SnesSystem()
{
	m_pRom			= NULL;
	m_pPort			= NULL;
	m_pCoproc		= NULL;
	m_iCoprocTime	= 0;
	m_uHacks		= SNESHACK_DEFAULT;
	m_bSa1WaitIRQ	= FALSE;
	m_nSa1Replay	= 0;
	m_bGsuPending	= FALSE;
	m_iGsuStop		= 0;
	m_nFrameCycles	= 0;
	m_nSpcSync		= SNSPC_CYCLE * SNES_SPCMINCYCLES;
	m_nCoprocSync	= 0;
	m_uGsuWaitPC	= 0xFFFFFFFF;
	m_iGsuWaitTime	= 0;
	m_iGsuWaitPeriod = 0;

	// setup cpu
	SNCPUNew(&m_Cpu);
	m_Cpu.pUserData = (void *)this;

	m_uSramSize = 0;

	// setup spc
	SNSPCNew(&m_Spc);
	SNSPCSetTrapFunc(&m_Spc, SNSpcIO::Read8Trap, SNSpcIO::Write8Trap);
	m_Spc.pUserData  = (void *)&m_SpcIO;
	m_SpcIO.SetSpc(&m_Spc);
	m_SpcIO.SetSpcDsp(&m_SpcDsp);

	// link dsp with mixer(s)
	m_SpcDsp.SetMixer(0,&m_SpcDspMixer);
	m_SpcDsp.SetMixer(1,&m_SpcDspSilentMixer);
	m_SpcDspMixer.SetDsp(&m_SpcDsp);
	m_SpcDspSilentMixer.SetDsp(&m_SpcDsp);
	m_SpcDsp.SetMem(m_Spc.Mem);

	// setup dma controller
	m_DMAC.SetCPU(&m_Cpu);
	m_DMAC.SetPPU(&m_PPU);
	m_DMAC.SetSdd1(NULL);
	m_DMAC.SetMsu1(NULL);
	m_bSdd1 = FALSE;
	m_bObc1 = FALSE;
	m_bMsu1 = FALSE;

	// setup ppu
	SetPPURender(NULL);

#if SNES_DSP1
	m_pDsp = NULL;
	m_uDspStatusMask = 0x1000;
#endif
}

SnesSystem::~SnesSystem()
{
	SetRom(NULL);
	SNCPUDelete(&m_Cpu);
	SNSPCDelete(&m_Spc);
#if SNES_DSP1
	m_pDsp = NULL;
#endif 
}

// power on: every chip is reset and the memory is cleared
void SnesSystem::Reset()
{
	memset(m_Ram, 0, sizeof(m_Ram));
	memset(m_SRam, 0, sizeof(m_SRam));
	ResetChips();
}

// The console's reset button. It resets the chips (the sound CPU starts its boot ROM again and the
// game uploads its sound driver again) but not the work RAM or the battery RAM. Resetting only the
// two CPUs, as before, left the sound CPU running the game's driver instead of its boot ROM, and
// most games then waited for it forever.
void SnesSystem::SoftReset()
{
	ResetChips();
}

void SnesSystem::ResetChips()
{
	SetSlowRom();

	m_PPU.Reset();
	m_PPU.SetRegionPal(m_pRom && m_pRom->m_eVideoType == SNROM_VIDEO_PAL);
	m_DMAC.Reset();
	m_IO.Reset();
	m_SpcIO.Reset();
	m_SpcDsp.Reset();
	m_SpcDspMixer.Reset();
	m_SpcDspSilentMixer.Reset();

#ifdef SNES_DSP1
	if (m_pDsp)
	{
		m_pDsp->Reset();
	}
#endif 

	if (m_pCoproc)
	{
		m_pCoproc->Reset();
	}
	m_iCoprocTime = 0;
	m_bSa1WaitIRQ = FALSE;
	m_nSa1Replay = 0;
	m_bGsuPending = FALSE;
	m_uGsuWaitPC = 0xFFFFFFFF;
	m_iGsuWaitTime = 0;
	m_iGsuWaitPeriod = 0;

	if (m_bSdd1)
	{
		m_Sdd1.Reset();
	}
	if (m_bMsu1)
	{
		m_Msu1.Reset();
	}

#if CODE_DEBUG
	memset(_CPUHackMem, 0, sizeof(_CPUHackMem));
#endif

	// reset cpu
	SNCPUReset(&m_Cpu, true);
	SNSPCReset(&m_Spc, true);

	m_uFrame=0;
	m_uLine =0;
}


void SnesSystem::SetRom(class Emu::Rom *pRom)
{
	SetSnesRom((SnesRom *)pRom);
}

void SnesSystem::SetSnesRom(SnesRom *pRom)
{
	if (m_pRom)
	{
		// disconnect from current rom
		m_pRom = NULL;
	}
#ifdef SNES_DSP1
	m_pDsp = NULL;
#endif 
	m_pCoproc = NULL;
	m_pPort = NULL;
	m_bSdd1 = FALSE;
	m_bObc1 = FALSE;
	m_bMsu1 = FALSE;
	m_DMAC.SetSdd1(NULL);
	m_DMAC.SetMsu1(NULL);
	m_Msu1.Close();
	// set rom
	m_pRom = pRom;

	if (m_pRom)
	{
		// setup memory mapping for this rom
		MapMem(m_pRom->m_eMapping, m_pRom->m_Flags);
	} 
	else
	{
		// reset mapping
		SNCPUSetBank(&m_Cpu, 0, SNCPU_MEM_SIZE, NULL, TRUE);
		SNCPUSetTrap(&m_Cpu, 0, SNCPU_MEM_SIZE, NULL, NULL);
		m_uSramSize = 0;
	}
}

//////////////////////////////////////////////////////////////////////////
//////////////////////////////////////////////////////////////////////////



void SnesSystem::SyncCoproc()
{
	if (!m_pCoproc) return;

	Int32 iNow = SNCPUGetCounter(&m_Cpu, SNCPU_COUNTER_FRAME);
	if (m_bGsuPending && iNow > m_iGsuStop) m_bGsuPending = FALSE;
	if (iNow > m_iCoprocTime)
	{
		if ((m_uHacks & SNESHACK_GSUBATCH) && m_pCoproc == &m_Gsu && m_Gsu.IsRunning())
		{
			RunGsuBatch(iNow);
			m_bGsuPending = !m_Gsu.IsRunning() && iNow <= m_iGsuStop;
		} else
		{
			m_pCoproc->Run(iNow - m_iCoprocTime);
			m_iCoprocTime = iNow;
		}
	}
	UpdateIRQ();
}

// before a read: in a loop the later ones catch up
void SnesSystem::SyncCoprocRead()
{
	if (m_bGsuPending || SNCPUGetCounter(&m_Cpu, SNCPU_COUNTER_FRAME) - m_iCoprocTime >= m_nCoprocSync) SyncCoproc();
}

//
// Speed hacks
//

// with coarse sync: about half a line, and a fifth of one, in master cycles
#define SNES_COARSESPCSYNC		640
#define SNES_COARSECOPROCSYNC	256

void SnesSystem::SetHacks(Uint32 uHacks)
{
	Bool bCoarse = (uHacks & SNESHACK_COARSESYNC) ? TRUE : FALSE;
	Uint32 uCpu = 0;

	if (uHacks & SNESHACK_IDLE) uCpu |= SNCPUHACK_IDLE;
	if (uHacks & (SNESHACK_PATCHES | SNESHACK_PATCHESALL)) uCpu |= SNCPUHACK_WDM;

	m_uHacks      = uHacks;
	m_nSpcSync    = bCoarse ? SNES_COARSESPCSYNC : SNSPC_CYCLE * SNES_SPCMINCYCLES;
	m_nCoprocSync = bCoarse ? SNES_COARSECOPROCSYNC : 0;
	m_Cpu.uHacks  = uCpu;
	m_Cpu.pWaitFunc = SkipSa1Wait;
	m_Sa1.GetCpu()->uHacks = uCpu;
	m_PPU.SetHacks(uHacks & SNESHACK_PICTURE);
	SNCPUSetExecuteFunc(uCpu ? SNCPUExecute_Fast : SNCPUExecute_C);
}

//
// Super FX wait loops
//
// Games start the GSU and then spin on its status register until GO clears:
//     LDA $3030 / AND #$20 / BNE loop      or      BIT $3030 / BNE loop (A = $20)
// Emulating every pass costs a cpu instruction, a trap and a coprocessor sync for
// a few GSU instructions. Once two passes from the same pc have taken the same
// time, the passes that still fit in this cpu slice are skipped in one step: the
// GSU is run forward, and the cpu clock moves on by whole passes to the first read
// that sees GO clear (or to the last pass in the slice). Every value the cpu reads,
// and the time it reads it at, is the same as without skipping; the skipped reads
// would only have returned GO set.
//

// is the instruction ending at uPC (the one reading $3030) part of a wait loop
// whose only exit is GO clearing?
Bool SnesSystem::IsGsuWaitLoop(Uint32 uPC)
{
	SNCpuT *pCpu = &m_Cpu;
	Uint32 uBank = uPC & 0xFF0000;
	Uint32 uLoop = uBank | ((uPC - 3) & 0xFFFF);
	Bool b16 = !pCpu->Regs.rE && !(pCpu->Regs.rP & SNCPU_FLAG_M);
	Uint32 uBranch;
	Uint8 uOp = SNCPUPeek8(pCpu, uLoop);

	if (SNCPUPeek8(pCpu, uBank | ((uLoop + 1) & 0xFFFF)) == 0x30 &&
		SNCPUPeek8(pCpu, uBank | ((uLoop + 2) & 0xFFFF)) == 0x30)
	{
		if (uOp == 0xAD)
		{
			// LDA $3030 / AND #$20 / BNE
			Uint32 uMask;
			if (SNCPUPeek8(pCpu, uPC) != 0x29) return FALSE;
			uMask = SNCPUPeek8(pCpu, uBank | ((uPC + 1) & 0xFFFF));
			if (b16) uMask |= SNCPUPeek8(pCpu, uBank | ((uPC + 2) & 0xFFFF)) << 8;
			if (uMask != 0x20) return FALSE;
			uBranch = uPC + (b16 ? 3 : 2);
		} else
		if (uOp == 0x2C)
		{
			// BIT $3030 / BNE, with only the GO bit set in A
			Uint32 uMask = b16 ? pCpu->Regs.rA.w : pCpu->Regs.rA.b.l;
			if (uMask != 0x20) return FALSE;
			uBranch = uPC;
		} else
		{
			return FALSE;
		}
	} else
	{
		// LDA $003030 / AND #$20 / BNE (Doom)
		uLoop = uBank | ((uPC - 4) & 0xFFFF);
		if (SNCPUPeek8(pCpu, uLoop) != 0xAF ||
			SNCPUPeek8(pCpu, uBank | ((uLoop + 1) & 0xFFFF)) != 0x30 ||
			SNCPUPeek8(pCpu, uBank | ((uLoop + 2) & 0xFFFF)) != 0x30 ||
			(SNCPUPeek8(pCpu, uBank | ((uLoop + 3) & 0xFFFF)) & 0x7F) >= 0x40)
		{
			return FALSE;
		}
		if (SNCPUPeek8(pCpu, uPC) != 0x29) return FALSE;
		Uint32 uMask = SNCPUPeek8(pCpu, uBank | ((uPC + 1) & 0xFFFF));
		if (b16) uMask |= SNCPUPeek8(pCpu, uBank | ((uPC + 2) & 0xFFFF)) << 8;
		if (uMask != 0x20) return FALSE;
		uBranch = uPC + (b16 ? 3 : 2);
	}

	// BNE back to the read
	uBranch = uBank | (uBranch & 0xFFFF);
	if (SNCPUPeek8(pCpu, uBranch) != 0xD0) return FALSE;
	return ((uBranch + 2 + (Int8)SNCPUPeek8(pCpu, uBank | ((uBranch + 1) & 0xFFFF))) & 0xFFFF) == (uLoop & 0xFFFF);
}

// With SNESHACK_GSUBATCH the Super FX does not stop each time the cpu does something: it runs until its
// program ends, at most to the end of the frame (and at least to iEnd). The cpu sees that it has
// stopped, and gets the interrupt, at the same time as otherwise. What it has written to its RAM is
// there too early, and what the cpu changes while it runs comes too late.
void SnesSystem::RunGsuBatch(Int32 iEnd)
{
	Int32 iStart = m_iCoprocTime;

	if (iEnd < m_nFrameCycles) iEnd = m_nFrameCycles;
	m_Gsu.Run(iEnd - iStart);
	m_iCoprocTime = iEnd;
	if (!m_Gsu.IsRunning())
	{
		m_iGsuStop    = iStart + m_Gsu.GetStopOffset();
		m_iCoprocTime = SNCPUGetCounter(&m_Cpu, SNCPU_COUNTER_FRAME);
	}
}

// called on a read of $3030, before the coprocessor is synced
void SnesSystem::SkipGsuWait()
{
	SNCpuT *pCpu  = &m_Cpu;
	Uint32 uPC    = pCpu->Regs.rPC;
	Int32 iNow    = SNCPUGetCounter(pCpu, SNCPU_COUNTER_FRAME);
	Int32 iPeriod = iNow - m_iGsuWaitTime;

	if (uPC != m_uGsuWaitPC)
	{
		m_uGsuWaitPC     = uPC;
		m_iGsuWaitTime   = iNow;
		m_iGsuWaitPeriod = 0;
		return;
	}

	m_iGsuWaitTime = iNow;
	if (iPeriod != m_iGsuWaitPeriod || iPeriod <= 0)
	{
		m_iGsuWaitPeriod = iPeriod;
		return;
	}

	// passes that can be skipped while staying inside this cpu slice
	Int32 nPasses = (pCpu->Cycles - 1) / iPeriod;
	if (m_uHacks & SNESHACK_GSUBATCH)
	{
		Int32 iLast = iNow + nPasses * iPeriod;

		if (nPasses <= 0 || (!m_Gsu.IsRunning() && !m_bGsuPending) || !IsGsuWaitLoop(uPC)) return;
		if (m_Gsu.IsRunning() && iLast > m_iCoprocTime)
		{
			RunGsuBatch(iLast);
			m_bGsuPending = !m_Gsu.IsRunning();
		}
		if (!m_Gsu.IsRunning())
		{
			Int32 nWait = (iNow > m_iGsuStop) ? 0 : (m_iGsuStop - iNow) / iPeriod + 1;
			if (nPasses > nWait) nPasses = nWait;
		}
		SNCPUConsumeCycles(pCpu, nPasses * iPeriod);
		m_iGsuWaitTime = iNow + nPasses * iPeriod;
		return;
	}
	if (nPasses <= 0 || !m_Gsu.IsRunning() || iNow < m_iCoprocTime || !IsGsuWaitLoop(uPC))
	{
		return;
	}

	// run the GSU up to the last of those reads
	Int32 iStart = m_iCoprocTime;
	m_Gsu.Run(iNow + nPasses * iPeriod - iStart);
	if (!m_Gsu.IsRunning())
	{
		// stopped: the first read after the stop sees GO clear
		Int32 iStop = iStart + m_Gsu.GetStopOffset();
		nPasses = (iNow > iStop) ? 0 : (iStop - iNow) / iPeriod + 1;
	}

	SNCPUConsumeCycles(pCpu, nPasses * iPeriod);
	iNow += nPasses * iPeriod;
	m_iCoprocTime  = iNow;
	m_iGsuWaitTime = iNow;
}

//
// Loops that wait for the SA-1
//
// The cpu waits for the SA-1 in short loops that read a byte or a word of the I-RAM, or the SA-1's
// flags at $2300. The cpu core finds out that two passes were the same (see SNCPU_IDLECHECK in
// sncpu_c.c). SkipSa1Wait then runs the SA-1 from read to read as those passes would have, in the
// same steps, until one of them reads something else. The cpu makes that pass itself. If it has more
// than one read, the earlier ones get what they would have got at their time (m_Sa1Replay).
//

// a read that SkipSa1Wait has already gone past
Bool SnesSystem::ReplaySa1Wait(Uint32 uAddr, Uint8 *puData)
{
	Int32 iNow = SNCPUGetCounter(&m_Cpu, SNCPU_COUNTER_FRAME);
	for (Uint32 i = 0; i < m_nSa1Replay; i++)
	{
		if (m_Sa1Replay[i].uAddr == uAddr && m_Sa1Replay[i].iTime == iNow)
		{
			*puData = m_Sa1Replay[i].uData;
			return TRUE;
		}
	}
	m_nSa1Replay = 0;
	return FALSE;
}

// notes a read for the loop that the cpu may be in
Uint8 SnesSystem::ReadSa1Wait(Uint32 uAddr, Uint8 uData)
{
	if ((m_uHacks & SNESHACK_IDLE) && m_Cpu.nWaitReads < SA1WAITREADS)
	{
		Sa1WaitReadT *pRead = &m_Sa1Wait[m_Cpu.nWaitReads++];
		pRead->uAddr = uAddr;
		pRead->iTime = SNCPUGetCounter(&m_Cpu, SNCPU_COUNTER_FRAME);
		pRead->uData = uData;
		m_Cpu.uSteady++;
	}
	return uData;
}

// Does the loop at uPC only test values, none of them in the BW-RAM? The SA-1 may change that
// without the cpu core's knowledge.
Bool SnesSystem::IsSa1WaitLoop(Uint32 uPC)
{
	SNCpuT *pCpu = &m_Cpu;
	Uint32 uBank = uPC & 0xFF0000, uPos = uPC & 0xFFFF;
	Uint32 uEnd  = uPos + 32;
	Uint32 nA    = (!pCpu->Regs.rE && !(pCpu->Regs.rP & SNCPU_FLAG_M)) ? 2 : 1;

	while (uPos < uEnd && uPos < 0xFFF0)
	{
		Uint32 uOp = SNCPUPeek8(pCpu, uBank | uPos);
		Uint32 uB1 = SNCPUPeek8(pCpu, uBank | (uPos + 1));
		Uint32 uB2 = SNCPUPeek8(pCpu, uBank | (uPos + 2));
		Uint32 uAddr = 0;

		switch (uOp)
		{
		case 0xA5: case 0x24: case 0xC5: case 0x25:				// LDA, BIT, CMP, AND direct page
		case 0xA6: case 0xA4: case 0xE4: case 0xC4:				// LDX, LDY, CPX, CPY direct page
			uAddr = (pCpu->Regs.rDP + uB1) & 0xFFFF;
			uPos += 2;
			break;
		case 0xAD: case 0x2C: case 0xCD: case 0x2D:				// the same, absolute
		case 0xAE: case 0xAC: case 0xEC: case 0xCC:
			uAddr = pCpu->Regs.rDB | uB1 | (uB2 << 8);
			uPos += 3;
			break;
		case 0xAF: case 0xCF: case 0x2F:						// LDA, CMP, AND long
			uAddr = uB1 | (uB2 << 8) | ((Uint32)SNCPUPeek8(pCpu, uBank | (uPos + 3)) << 16);
			uPos += 4;
			break;
		case 0x29: case 0x89: case 0xC9:						// AND, BIT, CMP immediate
			uPos += 1 + nA;
			break;
		case 0x10: case 0x30: case 0x50: case 0x70: case 0x80: case 0x90: case 0xB0: case 0xD0: case 0xF0:	// branches
			uPos += 2;
			if (((uPos + (Int8)uB1) & 0xFFFF) == (uPC & 0xFFFF)) return TRUE;
			if (uB1 & 0x80) return FALSE;
			break;
		case 0xEA:												// NOP
			uPos++;
			break;
		default:
			return FALSE;
		}
		// registers, I-RAM, or the main ram. (Reading $4211 updates the interrupt line)
		if ((uAddr & 0x40FFFF) == 0x4211 || (uAddr & 0x40FFFF) == 0x4210) return FALSE;
		if ((uAddr & 0xFE0000) != 0x7E0000 && ((uAddr & 0x400000) || (uAddr & 0xFFFF) >= 0x5FFF)) return FALSE;
	}
	return FALSE;
}

Int32 SnesSystem::SkipSa1Wait(SNCpuT *pCpu, Uint32 uPC, Int32 iPeriod, Int32 nPasses)
{
	SnesSystem *pSnes = (SnesSystem *)pCpu->pUserData;
	SNSa1 *pSa1 = &pSnes->m_Sa1;
	const Sa1WaitReadT *pRead = pSnes->m_Sa1Wait;
	Uint32 nReads = pCpu->nWaitReads;
	Bool bIRQ = pSa1->GetIRQ();

	if (!pSnes->IsSa1WaitLoop(uPC)) return 0;

	SNSa1BatchT Batch;
	Batch.nReads = nReads;
	for (Uint32 i = 0; i < nReads; i++)
	{
		Batch.pMem[i]  = pSa1->GetReadPtr(pRead[i].uAddr);
		Batch.uData[i] = pRead[i].uData;
		Batch.nStep[i] = (i + 1 < nReads) ? pRead[i + 1].iTime - pRead[i].iTime : pRead[0].iTime + iPeriod - pRead[i].iTime;
	}

	Bool bIdle = FALSE;
	for (Int32 iRead = 0; iRead < nPasses * (Int32)nReads; iRead++)
	{
		Uint32 i = (Uint32)iRead % nReads;
		Int32 iPass = iRead / (Int32)nReads + 1;
		Int32 nRun = pRead[i].iTime + iPass * iPeriod - pSnes->m_iCoprocTime;

		if (i == 0)
		{
			if (bIdle) return nPasses;		// the SA-1 waits for the cpu: nothing changes any more
			bIdle = pSa1->IsIRamIdle();
		}
		if (!pSa1->IsIRamIdle() && nRun > 0 && nRun >= pSnes->m_nCoprocSync)
		{
			if (pSnes->m_nCoprocSync > 0)
			{
				pSa1->Run(nRun);
			} else
			{
				// this read, and the following ones while they are the same
				Int32 nDone;
				Batch.iRead = i;
				Batch.nLeft = nPasses * (Int32)nReads - iRead - 1;
				nDone = pSa1->RunBatch(nRun, &Batch);
				if (nDone > 0)
				{
					iRead += nDone;
					i      = (Uint32)iRead % nReads;
					iPass  = iRead / (Int32)nReads + 1;
					bIdle  = FALSE;
				}
			}
			pSnes->m_iCoprocTime = pRead[i].iTime + iPass * iPeriod;
			if (pSa1->GetIRQ() != bIRQ) pSnes->m_bSa1WaitIRQ = TRUE;
		}
		if (pSnes->m_bSa1WaitIRQ || pSa1->ReadIO(pRead[i].uAddr) != pRead[i].uData)
		{
			// The cpu makes this pass itself. Its reads before this one were the same as in the last
			// pass, whatever the SA-1 has written since
			for (Uint32 j = 0; j < i; j++)
			{
				pSnes->m_Sa1Replay[j] = pRead[j];
				pSnes->m_Sa1Replay[j].iTime += iPass * iPeriod;
			}
			pSnes->m_nSa1Replay = i;
			return iPass - 1;
		}
	}
	return nPasses;
}

// the cpu irq line is the OR of the timer irq and the coprocessor irq
void SnesSystem::UpdateIRQ()
{
	Bool bIRQ = (m_IO.m_Regs.timeup & 0x80) || (m_pCoproc && !m_bGsuPending && m_pCoproc->GetIRQ());
	Bool bCurrent = (m_Cpu.uSignal & SNCPU_SIGNAL_IRQ) != 0;
	if (bIRQ != bCurrent)
	{
		SNCPUSignalIRQ(&m_Cpu, bIRQ);
	}
}

void SnesSystem::ExecuteCPU(Int32 nCycles)
{
    // increment cycle counter
    SNCPUAddCycles( &m_Cpu, nCycles );

    while (m_Cpu.Cycles > 0)
    {
        // process signal
        if (m_Cpu.uSignal & (SNCPU_SIGNAL_IRQ | SNCPU_SIGNAL_NMIEDGE | SNCPU_SIGNAL_RESET | SNCPU_SIGNAL_DMA))
        {
            if (m_Cpu.uSignal & SNCPU_SIGNAL_DMA)
            {
                // sync up PPU before DMA (only necessary for read dmas?)
                SyncPPU();

                PROF_ENTER("ProcessMDMA");
                // so, execute DMA for remainder of CPU time
                // this function automatically subtracts from the CPU cycle count as it transfers each byte
#if 1
                m_DMAC.ProcessMDMA();
#else
                {
                    int n = m_Cpu.Cycles;
                    m_Cpu.Cycles = 100000;
                    m_DMAC.ProcessMDMA();
                    m_Cpu.Cycles += n - 100000;
                }
#endif
                PROF_LEAVE("ProcessMDMA");

                // are all MDMAs complete?
                if (m_DMAC.GetMDMAEnable() == 0)
                {
                    // remove DMA signal
                    m_Cpu.uSignal &= ~SNCPU_SIGNAL_DMA;

                    // very interesting
                    #if SNES_DEBUG
                    if (m_Cpu.uSignal != 0)
                    {
                        // this means that a nmi occurred while we were in an dma
                        ConDebug("interesting");
                    }
                    #endif
                } 

                // continue...dont allow CPU to run unless it has cycle time available
                continue;
            } else
            if (m_Cpu.uSignal & SNCPU_SIGNAL_NMIEDGE)
            {
                // execute one instruction here first
                if (!(m_Cpu.uSignal & SNCPU_SIGNAL_WAI))
                {
                    SNCPUExecuteOne(&m_Cpu);
                }

                // perform nmi
                SNCPUNMI(&m_Cpu);
                // clear NMI edge signal
                m_Cpu.uSignal&= ~SNCPU_SIGNAL_NMIEDGE;
            } else
            if (m_Cpu.uSignal & SNCPU_SIGNAL_IRQ)
            {
                // attempt irq
                // irqs will always be attempted until signal has been cleared
                SNCPUIRQ(&m_Cpu);
            } else
            if (m_Cpu.uSignal & SNCPU_SIGNAL_RESET)
            {
                // perform reset (soft)
                SNCPUReset(&m_Cpu, FALSE);

                m_Cpu.uSignal&= ~SNCPU_SIGNAL_RESET;
            } 
        }			

        assert(m_DMAC.GetMDMAEnable() == 0);

        // run CPU!
        SNCPUExecute(&m_Cpu);
    }
}



void SnesSystem::ExecuteWithIRQ(Int32 nCycles, Int32 &nIRQCycles)
{
    if (nIRQCycles >= 0 && nIRQCycles < nCycles)
    {
        // execute up to h-irq
        ExecuteCPU(nIRQCycles);

        // set irq flag 
        m_IO.m_Regs.timeup |= 0x80;
        SNCPUSignalIRQ(&m_Cpu, 1);

        // execute rest of way
        ExecuteCPU(nCycles - nIRQCycles);
    }
    else
    {
        // just execute as normal
        ExecuteCPU(nCycles);
    }

    nIRQCycles -= nCycles;
}



void SnesSystem::ExecuteLine()
{
	SNCPUResetCounter(&m_Cpu, SNCPU_COUNTER_LINE);

    // don't trigger IRQ by default
    int nHIRQCycles = -1;

	// virq enabled?
	if (m_IO.m_Regs.nmitimen & 0x20)
	{
		if (m_uLine == m_IO.m_Regs.vtime.w)
		{
			// hirq enabled?
			if (m_IO.m_Regs.nmitimen & 0x10)
			{
				// calculate cycle time to perform h-irq
				nHIRQCycles = m_IO.m_Regs.htime.w * 4;

			} else
			{
				// trigger at beginning of line
				nHIRQCycles = 0;
			}
		}
	} else
	// hirq enabled?
	if (m_IO.m_Regs.nmitimen & 0x10)
	{
		// calculate cycle time to perform h-irq
		nHIRQCycles = m_IO.m_Regs.htime.w * 4;
	}

	PROF_ENTER("ExecLine");

    // execute CPU during scanline. The cpu is paused for dram refresh
    // part way through the line (around dot 134). The next ExecuteCPU pays the pause back
    // out of its own cycles, so positions on the line need no correction for it.
    ExecuteWithIRQ(SNES_REFRESHCYCLE, nHIRQCycles);
	SNCPUConsumeCycles(&m_Cpu, SNES_LINECYCLEDELAY);
    ExecuteWithIRQ(SNES_CYCLESPERLINE - SNES_HBLANKCYCLES - SNES_REFRESHCYCLE, nHIRQCycles);

	// set h-blank enable flag
	m_IO.m_Regs.hvbjoy|= 0x40;

    // are we not in vblank?
    if ( !(m_IO.m_Regs.hvbjoy & 0x80) )
    {
        // perform HDMA
        m_DMAC.ProcessHDMA();
    }

    // execute CPU during h-blank
    ExecuteWithIRQ(SNES_HBLANKCYCLES, nHIRQCycles);

	// clear h-blank enable flag
	m_IO.m_Regs.hvbjoy&= ~0x40;

	// let the coprocessor catch up with the cpu
	SyncCoproc();
	PROF_LEAVE("ExecLine");
}




void SnesSystem::SetPPURender(ISnesPPURender *pRender)
{
	m_pPPURender = pRender ? pRender : &m_PPURender;
	m_pPPURender->SetPPU(&m_PPU);
	m_PPU.SetPPURender(m_pPPURender);
}


void SnesSystem::ExecuteFrame(Emu::SysInputT  *pInput, CRenderSurface *pTarget, CMixBuffer *pSound, ModeE eMode)
{
    m_uLine = 0;

	m_IO.LatchInput(pInput);

	// reset frame cycle counter
	m_iGsuStop -= SNCPUGetCounter(&m_Cpu, SNCPU_COUNTER_FRAME);
	SNCPUResetCounter(&m_Cpu, SNCPU_COUNTER_FRAME);
	m_iGsuStop += SNCPUGetCounter(&m_Cpu, SNCPU_COUNTER_FRAME);
	m_nFrameCycles = ((m_pRom && m_pRom->m_eVideoType == SNROM_VIDEO_PAL) ? 312 : 262) * SNES_CYCLESPERLINE;
    SNCPUResetCounter(&m_Cpu, SNCPU_COUNTER_LINE);
	m_iCoprocTime = SNCPUGetCounter(&m_Cpu, SNCPU_COUNTER_FRAME);
	m_uGsuWaitPC = 0xFFFFFFFF;
	m_nSa1Replay = 0;		// (its times are those of a frame)
	SNSPCResetCounter(&m_Spc, SNSPC_COUNTER_FRAME);

#if SNES_DEBUG
    if (Snes_bDebugFrame)
        SnesDebug("frame\n");
#endif

	m_DMAC.BeginHDMA();

	m_pPPURender->BeginRender(pTarget);
	m_PPU.BeginFrame();
	
	for (m_uLine=0; m_uLine < (224+1); m_uLine++)
	{
		#if SNES_SYNCPPUEVERYLINE
		SyncPPU();
		#endif

		ExecuteLine();
	}

	// sync ppu at end of frame (this ensures all rendering has been completed)
	SyncPPU();

	m_PPU.EndFrame();
	m_pPPURender->EndRender();

    //ExecuteLine();
    //ExecuteLine();

	// confirmed:
	// nmi is triggered from hi->lo transition (edge level interrupt)
	// rdnmi flag is set at beginning of vbl
	// rdnmi flag is cleared at end of vbl
	// rdnmi flag is cleared on rdnmi read
	// nmi will trigger immediately if nmitimen flag is set while rdnmi flag is set

    PROF_ENTER("ExecVBLANK");
    // set vbl flag at start of vblank
    m_IO.m_Regs.hvbjoy|= 0x80;

	if (m_IO.m_Regs.nmitimen & 1)
	{
		// set joy enable flag at start of vblank
		m_IO.m_Regs.hvbjoy|= 0x01;
		m_IO.UpdateJoyPads();
	}

    // set 'BLANK NMI' flag at beginning of v-blank
    m_IO.m_Regs.rdnmi |= 0x80;
    SNCPUSignalNMI(&m_Cpu, m_IO.m_Regs.rdnmi & m_IO.m_Regs.nmitimen & 0x80);

    Uint32 nTotalLines = (m_pRom && m_pRom->m_eVideoType == SNROM_VIDEO_PAL) ? 312u : 262u;
    for ( ; m_uLine < nTotalLines; m_uLine++)
	{
		ExecuteLine();

		if (m_uLine==225+2) // * 60 = 4410 cycles long (3.10 scanlines)
		{
			// done reading joypad
			m_IO.m_Regs.hvbjoy&= ~0x01;
		}
	}

    // clear 'BLANK NMI' flag at end of v-blank
    m_IO.m_Regs.rdnmi &= ~0x80;
    SNCPUSignalNMI(&m_Cpu, m_IO.m_Regs.rdnmi & m_IO.m_Regs.nmitimen & 0x80);

	// clear vbl flag at end of vblank
	m_IO.m_Regs.hvbjoy&= ~0x80;
	PROF_LEAVE("ExecVBLANK");

	//SNCPUConsumeCycles(&m_Cpu, SNES_CYCLESPERLINE);
	//SNCPUExecute(&m_Cpu, SNES_CYCLESPERLINE);

	SyncPPU();
	SyncSPC();
	#if SNSPCIO_WRITEQUEUE
	// the time stamps are relative to the frame, and states do not contain the queue
	m_SpcIO.SyncQueueAll();
	#endif

	// update spc timers
	SNSpcTimerSync(&m_SpcIO.m_Regs.spc_timer[0], SNSPCGetCounter(&m_Spc, SNSPC_COUNTER_TOTAL));
	SNSpcTimerSync(&m_SpcIO.m_Regs.spc_timer[1], SNSPCGetCounter(&m_Spc, SNSPC_COUNTER_TOTAL));
	SNSpcTimerSync(&m_SpcIO.m_Regs.spc_timer[2], SNSPCGetCounter(&m_Spc, SNSPC_COUNTER_TOTAL));

	// mix non-deterministic mixer (adding MSU-1 CD audio when active)
	PROF_ENTER("SNSpcDspUpdate");
	if (m_bMsu1 && m_Msu1.IsPlaying() && pSound)
	{
		CMsuMixBuffer MsuMix(&m_Msu1, pSound);
		m_SpcDspMixer.Mix(&MsuMix);
		MsuMix.Finish();
	} else
	{
		m_SpcDspMixer.Mix(pSound);
	}
	PROF_LEAVE("SNSpcDspUpdate");

	// ensure that all queued registers have been committed 
	m_SpcDsp.Sync();

	switch (eMode)
	{
		case MODE_INACCURATEDETERMINISTIC:
			m_SpcDsp.UpdateFlags(NULL);
			break;
		case MODE_ACCURATENONDETERMINISTIC:
			// update flags based on real mixer (This should produce most accurate sound, but is not deterministic)
			m_SpcDsp.UpdateFlags(&m_SpcDspMixer);
			break;
		case MODE_ACCURATEDETERMINISTIC:
			// mix silent mixer
			PROF_ENTER("SNSpcDspUpdateSilent");
			m_SpcDspSilentMixer.Mix(NULL);
			PROF_LEAVE("SNSpcDspUpdateSilent");

			// update spc flags based on deterministic mixer
			m_SpcDsp.UpdateFlags(&m_SpcDspSilentMixer);
			break;
	}

	m_uFrame++;
}


Bool SnesSystem::OpenMsu1(const char *pRomPath, const char *pEntryName)
{
	m_bMsu1 = m_Msu1.Open(pRomPath, pEntryName);
	m_DMAC.SetMsu1(m_bMsu1 ? &m_Msu1 : NULL);
	return m_bMsu1;
}

void SnesSystem::CloseMsu1()
{
	m_Msu1.Close();
	m_bMsu1 = FALSE;
	m_DMAC.SetMsu1(NULL);
}

Int32 SnesSystem::GetSRAMBytes()
{
    if (m_pRom)
    {
        Uint32 nBytes = m_pRom->GetSRAMBytes();
        if (nBytes > SNES_SRAMSIZE) nBytes = SNES_SRAMSIZE;
        return (Int32)nBytes;
    } else
    {
        return 0;
    }               
}

Uint8 *SnesSystem::GetSRAMData()
{
    if (m_pRom && (GetSRAMBytes() > 0))
    {
        return m_SRam;
    } else
    {
        return 0;
    }               

}

char *SnesSystem::GetString(StringE eString)
{
	switch(eString)
	{
		case STRING_SHORTNAME:	
			return "SNES";
		case STRING_FULLNAME:	
			return "Super Nintendo";
		case STRING_SRAMEXT:	
			return "srm";
		case STRING_STATEEXT:	
			return "sns";
		default:
			return NULL;
	}
}



#if SNES_DEBUG

/*static*/
Char *SnesSystem::GetRegName(Uint32 uAddr)
{
    uAddr &= 0xFFFF;

    switch (uAddr)
    {
    case 0x2134: return "mpyl";
    case 0x2135: return "mpym";
    case 0x2136: return "mpyh";
    case 0x2137: return "slhv";
    case 0x2138: return "oam";
    case 0x2139: return "vmdatal";
    case 0x213a: return "vmdatah";
    case 0x213b: return "cgdata";
    case 0x213c: return "ophct";
    case 0x213d: return "opvct";
    case 0x213e: return "stat77";
    case 0x213f: return "stat78";
    case 0x2140: return "apui00";
    case 0x2141: return "apui01";
    case 0x2142: return "apui02";
    case 0x2143: return "apui03";

    case 0x2180: return "WMDATA";
    case 0x2181: return "WMADDL";
    case 0x2182: return "WMADDM";
    case 0x2183: return "WMADDH";

    case 0x4016:	return "ser0";
    case 0x4017:	return "ser1";

    case 0x4200:	return "nmitimen";
    case 0x4201:	return "wrio";
    case 0x4202:	return "wrmpya";
    case 0x4203:	return "wrmpyb";
    case 0x4204:	return "wrdivl";
    case 0x4205:	return "wrdivh";
    case 0x4206:	return "wrdivb";
    case 0x4207:	return "htmel";
    case 0x4208:	return "htmeh";
    case 0x4209:	return "vtmel";
    case 0x420A:	return "vtmeh";
    case 0x420B:	return "mdmaen";
    case 0x420C:    return "hdmaen";
    case 0x420D:	return "memsel";

    case 0x4210:	return "RDNMI";
    case 0x4211:	return "TIMEUP";
    case 0x4212:	return "HVBJOY";
    case 0x4213:	return "RDIO";
    case 0x4214:	return "RDDIVL";
    case 0x4215:	return "RDDIVH";
    case 0x4216:	return "RDMPYL";
    case 0x4217:	return "RDMPYH";
    case 0x4218:	return "JOY1L";
    case 0x4219:	return "JOY1H";
    case 0x421A:	return "JOY2L";
    case 0x421B:	return "JOY2H";
    case 0x421C:	return "JOY3L";
    case 0x421D:	return "JOY3H";
    case 0x421E:	return "JOY4L";
    case 0x421F:	return "JOY4H";

    default:
        switch (uAddr & 0x430F)
        {
        case 0x4300:  return "dmapx";
        case 0x4301:  return "bbadx";
        case 0x4302:  return "a1txl";
        case 0x4303:  return "a1txh";
        case 0x4304:  return "a1bx";
        case 0x4305:  return "dasxl";
        case 0x4306:  return "dasxh";
        case 0x4307:  return "dasbx";
        case 0x4308:  return "a2axl";
        case 0x4309:  return "a2axh";
        case 0x430A:  return "ntlrx";
        }
        return SnesPPU::GetRegName(uAddr);
    }
}

#endif

