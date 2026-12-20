
#ifndef _SNOBC1_H
#define _SNOBC1_H

//
// OBC1 sprite (OBJ) helper chip (Metal Combat: Falcon's Revenge).
//
// Written from the public hardware documentation (fullsnes). The chip sits in
// front of 8 KB of battery-backed SRAM at 6000-7FFF and gives indexed access
// to a copy of the OAM kept in that SRAM: ports 7FF0-7FF3 read and write the
// four bytes of sprite <index>, and 7FF4 its 2 bits in the high table. The
// base, index and mode registers (7FF5-7FF7) live in the SRAM bytes at those
// addresses.
//

class SNObc1
{
public:
	SNObc1()								{m_pSram = 0;}

	void	SetSram(Uint8 *pSram)			{m_pSram = pSram;}	// 8 KB

	// uAddr is the address within the bank (6000-7FFF)
	Uint8	Read(Uint32 uAddr);
	void	Write(Uint32 uAddr, Uint8 uData);

private:
	Uint32	Base() const					{return (m_pSram[0x1FF5] & 1) ? 0x1800 : 0x1C00;}
	Uint32	Index() const					{return m_pSram[0x1FF6] & 0x7F;}

	Uint8	*m_pSram;
};

#endif
