//
// The SNES behind the Super Game Boy.
//
// The adapter is a cartridge for the SNES, and a Game Boy game can send the SNES a program of its
// own: DATA_SND and DATA_TRN write to work ram, JUMP starts what was written. Space Invaders has a
// whole SNES game inside that it starts this way ("Arcade").
//
// gbsgb.cpp carries out all other commands without a SNES. Only when a game sends a program, the
// SNES is created: the same SnesSystem that runs SNES games, with the adapter's registers at
// $6000-$7FFF and a small firmware in place of the adapter's rom. The firmware is original, and has
// just what programs that are loaded this way need:
//
// - it takes packets, and carries out DATA_SND, DATA_TRN and JUMP
// - it calls $0800 for each command: games put code of their own there
// - it has the routines that such code calls, at the same addresses, and the variables that it reads.
//   Which ones follows from the code that Space Invaders sends
//
// Written from Pan Docs (https://gbdev.io/pandocs/, CC0), public descriptions of the adapter's
// registers, and what the game sends. The adapter's own software was not used.
//

#include <stdlib.h>
#include <string.h>
#include <new>
#include "types.h"
#include "dataio.h"
#include "gbsnes.h"

#define GBSNES_MAGIC		0x31534247		// "GBS1"

// registers that only the firmware uses
#define GBSNES_REG_TRANSFER	0x6F00			// write: wait for the data of a DATA_TRN; read: not here yet
#define GBSNES_REG_POLL		0x6F01			// write: the firmware looks for packets
#define GBSNES_REG_IDLE		0x6F02			// write: no program is running

// the firmware's variables in work ram
#define GBSNES_VAR_NMI		0x00BB			// address of the NMI handler (24 bits)
#define GBSNES_VAR_BUFFER	0x0284			// address of the data of a DATA_TRN (16 bits, in bank $7E)
#define GBSNES_VAR_HOOK		0x0800			// called for each command
#define GBSNES_BUFFER		0xE000

// 65816 code: address, number of bytes, the bytes
static const Uint8 _GbSnes_Firmware[] =
{
	// address, bytes
	0x00, 0x80, 193,
	// reset
	0x78,					// sei
	0x18,					// clc
	0xFB,					// xce
	0xC2, 0x30,				// rep #$30
	0xA2, 0xFF, 0x01,		// ldx #$01FF
	0x9A,					// txs
	// the main loop. A program that returns comes back to it
	0xC2, 0x30,				// rep #$30
	0xA9, 0x00, 0x00,		// lda #$0000
	0x5B,					// tcd
	0xE2, 0x30,				// sep #$30
	0x4B,					// phk
	0xAB,					// plb
	0x8D, 0x02, 0x6F,		// sta IDLE
	0x20, 0x20, 0x80,		// jsr poll
	0x4C, 0x09, 0x80,		// jmp main
	// NMI: the handler that JUMP has set
	0xDC, 0xBB, 0x00,		// jml [$00BB]
	// IRQ, BRK, COP
	0x40,					// rti
	// take a packet if there is one
	0x8B,					// phb
	0x08,					// php
	0xE2, 0x30,				// sep #$30
	0x4B,					// phk
	0xAB,					// plb
	0x8D, 0x01, 0x6F,		// sta POLL
	0xAD, 0x02, 0x60,		// lda $6002
	0x29, 0x01,				// and #$01
	0xF0, 0x0E,				// beq polled
	0xA2, 0x0F,				// ldx #$0F
	0xBD, 0x00, 0x70,		// lda $7000,x
	0x9D, 0x00, 0x06,		// sta $0600,x
	0xCA,					// dex
	0x10, 0xF7,				// bpl pollcopy
	0x20, 0x41, 0x80,		// jsr command
	0x28,					// plp
	0xAB,					// plb
	0x60,					// rts
	// carry out a command
	0xAD, 0x00, 0x06,		// lda $0600
	0x4A,					// lsr
	0x4A,					// lsr
	0x4A,					// lsr
	0x8D, 0xC2, 0x02,		// sta $02C2
	0x20, 0x00, 0x08,		// jsr $0800
	0xE2, 0x30,				// sep #$30
	0xAD, 0xC2, 0x02,		// lda $02C2
	0xC9, 0x0F,				// cmp #$0F
	0xF0, 0x1B,				// beq send
	0xC9, 0x10,				// cmp #$10
	0xF0, 0x29,				// beq transfer
	0xC9, 0x12,				// cmp #$12
	0xF0, 0x01,				// beq jump
	0x60,					// rts
	// JUMP
	0xAE, 0x04, 0x06,		// ldx $0604
	0x86, 0xBB,				// stx $BB
	0xAE, 0x05, 0x06,		// ldx $0605
	0x86, 0xBC,				// stx $BC
	0xAE, 0x06, 0x06,		// ldx $0606
	0x86, 0xBD,				// stx $BD
	0xDC, 0x01, 0x06,		// jml [$0601]
	// DATA_SND
	0x20, 0xA6, 0x80,		// jsr target
	0xAE, 0x04, 0x06,		// ldx $0604
	0xF0, 0x09,				// beq sent
	0xB9, 0x05, 0x06,		// lda $0605,y
	0x97, 0xB0,				// sta [$B0],y
	0xC8,					// iny
	0xCA,					// dex
	0xD0, 0xF7,				// bne sendcopy
	0x60,					// rts
	// DATA_TRN
	0x20, 0xB8, 0x80,		// jsr receive
	0x20, 0xA6, 0x80,		// jsr target
	0xAE, 0x84, 0x02,		// ldx $0284
	0x86, 0x98,				// stx $98
	0xAE, 0x85, 0x02,		// ldx $0285
	0x86, 0x99,				// stx $99
	0xA2, 0x7E,				// ldx #$7E
	0x86, 0x9A,				// stx $9A
	0xC2, 0x10,				// rep #$10
	0xB7, 0x98,				// lda [$98],y
	0x97, 0xB0,				// sta [$B0],y
	0xC8,					// iny
	0xC0, 0x00, 0x10,		// cpy #$1000
	0xD0, 0xF6,				// bne transfercopy
	0xE2, 0x10,				// sep #$10
	0x60,					// rts
	// the packet's address to $B0
	0xAC, 0x01, 0x06,		// ldy $0601
	0x84, 0xB0,				// sty $B0
	0xAC, 0x02, 0x06,		// ldy $0602
	0x84, 0xB1,				// sty $B1
	0xAC, 0x03, 0x06,		// ldy $0603
	0x84, 0xB2,				// sty $B2
	0xA0, 0x00,				// ldy #$00
	0x60,					// rts
	// wait for the data of a DATA_TRN
	0x8D, 0x00, 0x6F,		// sta TRANSFER
	0xAD, 0x00, 0x6F,		// lda TRANSFER
	0xD0, 0xFB,				// bne receivewait
	0x60,					// rts
	0xED, 0xBB, 3,
	// entry points that programs call
	0x4C, 0x20, 0x80,		// jmp poll
	0xF0, 0xBB, 3,
	0x4C, 0x20, 0x80,		// jmp poll
	0x8D, 0xC5, 3,
	0x4C, 0xB8, 0x80,		// jmp receive
	0x90, 0xC5, 3,
	0x4C, 0xB8, 0x80,		// jmp receive
	0, 0, 0
};

#define GBSNES_FW_NMI	0x801C
#define GBSNES_FW_IRQ	0x801F

static void _Put16(Uint8 *pData, Uint32 uValue)
{
	pData[0] = (Uint8)uValue;
	pData[1] = (Uint8)(uValue >> 8);
}

void GbSnes::BuildFirmware()
{
	const Uint8 *pCode = _GbSnes_Firmware;
	Uint8 *pHeader = m_Rom + 0x7FC0;
	Int32 i;

	memset(m_Rom, 0xFF, sizeof(m_Rom));
	while (pCode[2])
	{
		memcpy(m_Rom + ((pCode[0] | (pCode[1] << 8)) & 0x7FFF), pCode + 3, pCode[2]);
		pCode += 3 + pCode[2];
	}

	// a cartridge header, so that it is mapped as one: LoROM, 32 KB, no ram
	memset(pHeader, 0, 0x20);
	memcpy(pHeader, "SNGEXTICLE ADAPTER   ", 21);
	pHeader[0x15] = 0x20;
	pHeader[0x17] = 5;
	pHeader[0x1A] = 0x33;
	_Put16(pHeader + 0x1C, 0xFFFF);
	_Put16(pHeader + 0x1E, 0x0000);
	for (i = 0x7FE0; i < 0x8000; i += 2) _Put16(m_Rom + i, GBSNES_FW_IRQ);
	_Put16(m_Rom + 0x7FEA, GBSNES_FW_NMI);
	_Put16(m_Rom + 0x7FFA, GBSNES_FW_NMI);
	_Put16(m_Rom + 0x7FFC, 0x8000);
}

//
// creation
//

GbSnes *GbSnes::Create()
{
	// the SNES's ram is aligned more strictly than what malloc returns on some machines
	const size_t uAlign = 64;
	void *pMemory = malloc(sizeof(GbSnes) + uAlign);
	GbSnes *pSnes;

	if (!pMemory) return NULL;
	pSnes = new ((void *)(((size_t)pMemory + uAlign - 1) & ~(uAlign - 1))) GbSnes;
	if (!pSnes->Init(pMemory))
	{
		Destroy(pSnes);
		return NULL;
	}
	return pSnes;
}

void GbSnes::Destroy(GbSnes *pSnes)
{
	void *pMemory;
	if (!pSnes) return;
	pMemory = pSnes->m_pMemory;
	pSnes->~GbSnes();
	free(pMemory);
}

Bool GbSnes::Init(void *pMemory)
{
	CMemFileIO File;
	Uint8 Ram[3];

	m_pMemory = pMemory;
	memset(&m_Regs, 0, sizeof(m_Regs));
	m_Regs.uMagic   = GBSNES_MAGIC;
	m_Regs.uControl = 0x81;
	memset(m_Regs.Pads, 0xFF, sizeof(m_Regs.Pads));

	BuildFirmware();
	File.Open(m_Rom, sizeof(m_Rom));
	if (m_SnesRom.LoadRom(&File) != Emu::Rom::LOADERROR_NONE) return FALSE;
	m_Snes.SetSnesRom(&m_SnesRom);
	m_Snes.SetPort(this);
	m_Snes.Reset();

	Ram[0] = 0x60;							// rts
	WriteRam(GBSNES_VAR_HOOK, Ram, 1);
	_Put16(Ram, GBSNES_FW_IRQ);
	Ram[2] = 0;
	WriteRam(GBSNES_VAR_NMI, Ram, 3);
	return TRUE;
}

//
// from the game
//

void GbSnes::SendPacket(const Uint8 *pPacket)
{
	memcpy(m_Regs.Packet, pPacket, sizeof(m_Regs.Packet));
	if ((pPacket[0] >> 3) == 0x10) m_Regs.bData = FALSE;		// a new DATA_TRN
	m_Regs.bPacket = TRUE;
}

// work ram only: banks $7E and $7F, and the first 8 KB of the low banks
void GbSnes::WriteRam(Uint32 uAddr, const Uint8 *pData, Uint32 nBytes)
{
	Uint8 *pRam = m_Snes.GetRAM();
	for (; nBytes > 0; nBytes--, uAddr++, pData++)
	{
		if ((uAddr & 0xFE0000) == 0x7E0000) pRam[uAddr & 0x1FFFF] = *pData;
		else if ((uAddr & 0x40E000) == 0) pRam[uAddr & 0x1FFF] = *pData;
	}
}

// the data of a DATA_TRN has been read from the picture
void GbSnes::SendTransfer(const Uint8 *pData)
{
	Uint8 Addr[2];
	WriteRam(0x7E0000 + GBSNES_BUFFER, pData, 0x1000);
	_Put16(Addr, GBSNES_BUFFER);
	WriteRam(GBSNES_VAR_BUFFER, Addr, 2);
	m_Regs.bData = !m_Regs.bWaiting;
	m_Regs.bWaiting = FALSE;
}

//
// registers
//

// The row of tiles that the Game Boy is drawing, 17 in the vertical blank. The game's frame runs
// before the program's, and its whole picture is there already; the position within the frame is
// that of the SNES
Uint32 GbSnes::GetRow()
{
	Uint32 uRow = m_Snes.GetLine() * GB_FRAMELINES / 262 / 8;
	return uRow < GB_SCREEN_HEIGHT / 8 ? uRow : GB_SCREEN_HEIGHT / 8 - 1;
}

// the adapter keeps four rows of tiles: $6001 selects one, $7800 reads its data
Uint8 GbSnes::ReadRow()
{
	Uint32 uPos = m_Regs.uRowPos;
	Uint32 uRow = GetRow();
	Uint32 uPlane = uPos & 1, uData = 0;
	const Uint8 *pPixel;
	Int32 x;

	m_Regs.uRowPos = (Uint16)((uPos + 1) & 0x1FF);
	if (uPos >= GB_SCREEN_WIDTH * 2 || !m_pPicture) return 0xFF;

	// the last row that was put there
	uRow = (uRow + GB_SCREEN_HEIGHT / 8 - 1) % (GB_SCREEN_HEIGHT / 8);
	while ((uRow & 3) != m_Regs.uRowSelect) uRow = uRow ? uRow - 1 : GB_SCREEN_HEIGHT / 8 - 1;

	pPixel = m_pPicture + (uRow * 8 + ((uPos >> 1) & 7)) * GB_SCREEN_WIDTH + (uPos >> 4) * 8;
	for (x = 0; x < 8; x++) uData = (uData << 1) | ((pPixel[x] >> uPlane) & 1);
	return (Uint8)uData;
}

Uint8 GbSnes::ReadPort(Uint32 uAddr)
{
	Uint32 uReg = uAddr & 0xFFFF;

	switch (uReg)
	{
	case 0x6000: return (Uint8)((GetRow() << 3) | (GetRow() & 3));
	case 0x6002: return m_Regs.bPacket;
	case 0x600F: return 0x21;
	case 0x7800: return ReadRow();
	case GBSNES_REG_TRANSFER: return m_Regs.bWaiting;
	}
	if (uReg >= 0x7000 && uReg < 0x7010)
	{
		if (uReg == 0x7000) m_Regs.bPacket = FALSE;
		return m_Regs.Packet[uReg & 15];
	}
	return 0;
}

void GbSnes::WritePort(Uint32 uAddr, Uint8 uData)
{
	Uint32 uReg = uAddr & 0xFFFF;

	switch (uReg)
	{
	case 0x6001:
		m_Regs.uRowSelect = uData & 3;
		m_Regs.uRowPos = 0;
		break;
	case 0x6003:
		m_Regs.uControl = uData;
		break;
	case 0x6004: case 0x6005: case 0x6006: case 0x6007:
		m_Regs.Pads[uReg & 3] = uData;
		m_Regs.bPads = TRUE;
		break;
	case GBSNES_REG_TRANSFER:
		m_Regs.bWaiting = !m_Regs.bData;
		m_Regs.bData = FALSE;
		break;
	case GBSNES_REG_POLL:
		m_Regs.bFirmware = TRUE;
		break;
	case GBSNES_REG_IDLE:
		m_Regs.bPads = FALSE;
		break;
	}
}

//
// frame
//

void GbSnes::ExecuteFrame(Emu::SysInputT *pInput, const Uint8 *pPicture, CRenderSurface *pTarget, CMixBuffer *pMixBuf, Emu::System::ModeE eMode)
{
	m_pPicture = pPicture;
	m_Regs.bFirmware = FALSE;
	m_Snes.ExecuteFrame(pInput, pTarget, pMixBuf, eMode);
	m_pPicture = NULL;

	// While the firmware runs, the screen is the game's. The program's own picture starts when it
	// turns the display on
	if (m_Regs.bFirmware) m_Regs.bView = FALSE;
	else if (!(m_Snes.GetPPU()->GetRegs()->inidisp & 0x80)) m_Regs.bView = TRUE;
}

//
// states
//

void GbSnes::SaveState(GbSnesStateT *pState)
{
	pState->Regs = m_Regs;
	m_Snes.SaveState(&pState->Snes, sizeof(pState->Snes));
}

Bool GbSnes::RestoreState(const GbSnesStateT *pState)
{
	const GbSnesRegsT &R = pState->Regs;
	if (R.uMagic != GBSNES_MAGIC || R.uRowSelect > 3 || R.uRowPos > 0x1FF) return FALSE;
	if (!m_Snes.RestoreState((SnesStateT *)&pState->Snes)) return FALSE;
	m_Regs = R;
	return TRUE;
}
