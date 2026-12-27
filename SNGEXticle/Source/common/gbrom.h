//
// Game Boy cartridge: header, size and mapper type.
//
// Written from Pan Docs (https://gbdev.io/pandocs/, CC0).
//

#ifndef _GBROM_H
#define _GBROM_H

#include "emurom.h"

enum GbMapperE
{
	GBMAPPER_NONE,		// 32 KB, no banking
	GBMAPPER_MBC1,
	GBMAPPER_MBC1M,		// MBC1 wired for a collection of games
	GBMAPPER_MBC2,
	GBMAPPER_MBC3,		// also MBC30
	GBMAPPER_MBC5,
	GBMAPPER_HUC1,

	GBMAPPER_UNKNOWN,

	GBMAPPER_NUM
};

#define GBROM_BANKBYTES		0x4000
#define GBROM_MAXBYTES		0x800000

class GbRom : public Emu::Rom
{
	Uint8		*m_pRomMem;			// the copy of the rom made here, or NULL
	const Uint8	*m_pRomData;
	Uint32		m_uRomBytes;		// a power of two, at least 32 KB
	Char		m_Title[17];

public:
	GbMapperE	m_eMapper;
	Uint32		m_uRamBytes;		// cartridge ram (MBC2: 512 bytes, 4 bits used)
	Bool		m_bBattery;
	Bool		m_bClock;			// real time clock

public:
	GbRom();
	~GbRom();

	// is this a Game Boy rom? By file name extension, and by the cartridge header
	static Bool	IsGbFileName(const Char *pFileName);
	static Bool	IsGbRom(const Uint8 *pData, Uint32 nBytes);

	const Uint8	*GetData() {return m_pRomData;}
	Uint32		GetBytes() {return m_uRomBytes;}
	Uint8		GetHeader(Uint32 uAddr) {return m_pRomData[uAddr];}	// 0x100-0x14F

	// made for the Game Boy Color, and for nothing else
	Bool		IsColorGame() {return (GetHeader(0x143) & 0x80) != 0;}
	Bool		IsColorOnly() {return (GetHeader(0x143) & 0xC0) == 0xC0;}

	virtual LoadErrorE	LoadRom(class CDataIO *pFileIO, Uint8 *pBuffer = NULL, Uint32 nBufferBytes = 0);
	virtual void		Unload();

	virtual Uint32	GetNumExts();
	virtual Char	*GetExtName(Uint32 uExt);
	virtual Uint32	GetNumRomRegions();
	virtual Char	*GetRomRegionName(Uint32 uRegion);
	virtual Uint32	GetRomRegionSize(Uint32 uRegion);
	virtual Char	*GetRomTitle();
	virtual Char	*GetMapperName();
};

#endif
