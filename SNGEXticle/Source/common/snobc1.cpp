
//
// OBC1 sprite helper chip. See snobc1.h.
//

#include "types.h"
#include "snobc1.h"

Uint8 SNObc1::Read(Uint32 uAddr)
{
	uAddr &= 0x1FFF;

	switch (uAddr)
	{
	case 0x1FF0: case 0x1FF1: case 0x1FF2: case 0x1FF3:
		// x, y, tile and attributes of the indexed sprite
		return m_pSram[Base() + Index() * 4 + (uAddr & 3)];

	case 0x1FF4:
		// the high table byte that holds the indexed sprite's 2 bits (not shifted)
		return m_pSram[Base() + 0x200 + (Index() >> 2)];

	default:
		return m_pSram[uAddr];
	}
}

void SNObc1::Write(Uint32 uAddr, Uint8 uData)
{
	uAddr &= 0x1FFF;

	switch (uAddr)
	{
	case 0x1FF0: case 0x1FF1: case 0x1FF2: case 0x1FF3:
		m_pSram[Base() + Index() * 4 + (uAddr & 3)] = uData;
		break;

	case 0x1FF4:
		{
			// replace the indexed sprite's 2 bits in the high table
			Uint32 uOffset = Base() + 0x200 + (Index() >> 2);
			Uint32 uShift = (Index() & 3) * 2;
			m_pSram[uOffset] = (Uint8)((m_pSram[uOffset] & ~(3 << uShift)) | ((uData & 3) << uShift));
		}
		break;

	default:
		m_pSram[uAddr] = uData;
		break;
	}
}
