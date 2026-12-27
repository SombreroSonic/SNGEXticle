#ifndef _GBSNES_H
#define _GBSNES_H

//
// The SNES behind the Super Game Boy, for games that send it a program (see gbsnes.cpp)
//

#include "gb.h"
#include "snes.h"
#include "snrom.h"
#include "snstate.h"

#define GBSNES_ROMBYTES		0x8000

// what the program and the adapter have set, as it is in states
struct GbSnesRegsT
{
	Uint32	uMagic;
	Uint8	bPacket;			// there is a packet that has not been read yet
	Uint8	Packet[16];
	Uint8	uControl;			// $6003
	Uint8	Pads[4];			// $6004-7: joypads for the game, 0 is pressed
	Uint8	bPads;				// the program has set them
	Uint8	uRowSelect;			// $6001
	Uint8	bWaiting;			// the firmware waits for the data of a DATA_TRN
	Uint8	bData;				// ... which is already in the buffer
	Uint8	bFirmware;			// the firmware looked for packets in this frame
	Uint8	bView;				// the picture is the program's
	Uint16	uRowPos;			// next byte of $7800
};

struct GbSnesStateT
{
	GbSnesRegsT	Regs;
	SnesStateT	Snes;
};

class GbSnes : public ISnesPort
{
	void			*m_pMemory;				// what Create allocated
	const Uint8		*m_pPicture;			// the game's last complete picture, shades 0-3
	GbSnesRegsT		m_Regs;
	SnesRom			m_SnesRom;
	SnesSystem		m_Snes;
	Uint8			m_Rom[GBSNES_ROMBYTES];

	GbSnes() {m_pMemory = NULL; m_pPicture = NULL;}
	virtual ~GbSnes() {}

	Bool	Init(void *pMemory);
	void	BuildFirmware();
	Uint32	GetRow();
	Uint8	ReadRow();

public:
	// NULL if there is not enough memory
	static GbSnes	*Create();
	static void		Destroy(GbSnes *pSnes);

	void	ExecuteFrame(Emu::SysInputT *pInput, const Uint8 *pPicture, CRenderSurface *pTarget, CMixBuffer *pMixBuf, Emu::System::ModeE eMode);

	// from the game
	void	SendPacket(const Uint8 *pPacket);
	void	WriteRam(Uint32 uAddr, const Uint8 *pData, Uint32 nBytes);
	Bool	IsWaiting() {return m_Regs.bWaiting;}
	void	SendTransfer(const Uint8 *pData);

	// to the game
	Bool	HasPads() {return m_Regs.bPads;}
	Uint8	GetButtons(Uint32 uPad) {return (Uint8)~m_Regs.Pads[uPad & 3];}
	Bool	IsGameHeld() {return !(m_Regs.uControl & 0x80);}

	// the program shows its own picture
	Bool	IsView() {return m_Regs.bView;}

	void	SaveState(GbSnesStateT *pState);
	Bool	RestoreState(const GbSnesStateT *pState);

	// ISnesPort
	virtual Uint8	ReadPort(Uint32 uAddr);
	virtual void	WritePort(Uint32 uAddr, Uint8 uData);
};

#endif
