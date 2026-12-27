#include <stdlib.h>
#include <string.h>
#include "types.h"
#include "gbrom.h"
#include "dataio.h"

static const Char * const _GbRom_ExtNames[] = {"gb", "gbc", "sgb"};

static const Char * const _GbRom_MapperNames[GBMAPPER_NUM] =
{
	"No mapper",
	"MBC1",
	"MBC1M",
	"MBC2",
	"MBC3",
	"MBC5",
	"HuC1",
	"Unknown",
};

// what is on the cartridge, by the type byte in the header
struct GbCartTypeT
{
	Uint8	uType;
	Uint8	uMapper;
	Bool	bRam;
	Bool	bBattery;
	Bool	bClock;
};

static const GbCartTypeT _GbRom_CartTypes[] =
{
	{0x00, GBMAPPER_NONE, FALSE, FALSE, FALSE},
	{0x01, GBMAPPER_MBC1, FALSE, FALSE, FALSE},
	{0x02, GBMAPPER_MBC1, TRUE,  FALSE, FALSE},
	{0x03, GBMAPPER_MBC1, TRUE,  TRUE,  FALSE},
	{0x05, GBMAPPER_MBC2, TRUE,  FALSE, FALSE},
	{0x06, GBMAPPER_MBC2, TRUE,  TRUE,  FALSE},
	{0x08, GBMAPPER_NONE, TRUE,  FALSE, FALSE},
	{0x09, GBMAPPER_NONE, TRUE,  TRUE,  FALSE},
	{0x0F, GBMAPPER_MBC3, FALSE, TRUE,  TRUE},
	{0x10, GBMAPPER_MBC3, TRUE,  TRUE,  TRUE},
	{0x11, GBMAPPER_MBC3, FALSE, FALSE, FALSE},
	{0x12, GBMAPPER_MBC3, TRUE,  FALSE, FALSE},
	{0x13, GBMAPPER_MBC3, TRUE,  TRUE,  FALSE},
	{0x19, GBMAPPER_MBC5, FALSE, FALSE, FALSE},
	{0x1A, GBMAPPER_MBC5, TRUE,  FALSE, FALSE},
	{0x1B, GBMAPPER_MBC5, TRUE,  TRUE,  FALSE},
	{0x1C, GBMAPPER_MBC5, FALSE, FALSE, FALSE},		// with rumble
	{0x1D, GBMAPPER_MBC5, TRUE,  FALSE, FALSE},
	{0x1E, GBMAPPER_MBC5, TRUE,  TRUE,  FALSE},
	{0xFF, GBMAPPER_HUC1, TRUE,  TRUE,  FALSE},
};

GbRom::GbRom()
{
	m_pRomMem   = NULL;
	m_pRomData  = NULL;
	m_uRomBytes = 0;
	m_uRamBytes = 0;
	m_eMapper   = GBMAPPER_NONE;
	m_bBattery  = FALSE;
	m_bClock    = FALSE;
	m_bLoaded   = FALSE;
	m_Title[0]  = 0;
}

GbRom::~GbRom()
{
	Unload();
}

void GbRom::Unload()
{
	free(m_pRomMem);
	m_pRomMem   = NULL;
	m_pRomData  = NULL;
	m_uRomBytes = 0;
	m_uRamBytes = 0;
	m_Title[0]  = 0;
	m_bLoaded   = FALSE;
}

static Char _ToLower(Char c)
{
	return (c >= 'A' && c <= 'Z') ? (Char)(c + 32) : c;
}

Bool GbRom::IsGbFileName(const Char *pFileName)
{
	const Char *pExt = strrchr(pFileName, '.');
	Uint32 uExt;

	if (!pExt) return FALSE;
	pExt++;
	for (uExt = 0; uExt < sizeof(_GbRom_ExtNames) / sizeof(_GbRom_ExtNames[0]); uExt++)
	{
		const Char *pName = _GbRom_ExtNames[uExt];
		Int32 i = 0;
		while (pName[i] && _ToLower(pExt[i]) == pName[i]) i++;
		if (!pName[i] && !pExt[i]) return TRUE;
	}
	return FALSE;
}

static Bool _HeaderChecksumOk(const Uint8 *pData)
{
	Uint8 uSum = 0;
	Int32 i;
	for (i = 0x134; i <= 0x14C; i++) uSum = (Uint8)(uSum - pData[i] - 1);
	return uSum == pData[0x14D];
}

Bool GbRom::IsGbRom(const Uint8 *pData, Uint32 nBytes)
{
	// the console refuses a cartridge without this checksum. One other file in 256 passes it by
	// chance, so the entry point is checked too: a nop, or a jump
	if (nBytes < 0x8000 || !_HeaderChecksumOk(pData)) return FALSE;
	if (!(pData[0x100] == 0x00 || pData[0x100] == 0xC3 || pData[0x100] == 0x18)) return FALSE;
	return pData[0x101] == 0xC3 || pData[0x100] != 0x00;
}

Emu::Rom::LoadErrorE GbRom::LoadRom(CDataIO *pFileIO, Uint8 *pBuffer, Uint32 nBufferBytes)
{
	Uint32 nFileBytes, i;
	const Uint8 *pFile;
	Uint8 uType;

	Unload();

	pFileIO->Seek(0, SEEK_END);
	nFileBytes = (Uint32)pFileIO->GetPos();
	pFileIO->Seek(0, SEEK_SET);
	if (nFileBytes < 0x150 || nFileBytes > GBROM_MAXBYTES) return LOADERROR_BADROMSIZE;

	// the mappers select banks by address lines: pad the rom to a power of two
	m_uRomBytes = 2 * GBROM_BANKBYTES;
	while (m_uRomBytes < nFileBytes) m_uRomBytes *= 2;

	pFile = pFileIO->ReadPtr((Int32)nFileBytes);
	if (pFile && nFileBytes == m_uRomBytes)
	{
		// used in place
		m_pRomData = pFile;
	} else
	{
		m_pRomMem = (Uint8 *)malloc(m_uRomBytes);
		if (!m_pRomMem)
		{
			Unload();
			return LOADERROR_OUTOFSPACE;
		}
		if (pFile)
		{
			memcpy(m_pRomMem, pFile, nFileBytes);
		} else
		if (pFileIO->Read(m_pRomMem, (Int32)nFileBytes) != nFileBytes)
		{
			Unload();
			return LOADERROR_READFILE;
		}
		memset(m_pRomMem + nFileBytes, 0xFF, m_uRomBytes - nFileBytes);
		m_pRomData = m_pRomMem;
	}

	// title: up to 16 characters; the last is the colour flag on later cartridges
	for (i = 0; i < 16; i++)
	{
		Uint8 c = m_pRomData[0x134 + i];
		if (c < 0x20 || c >= 0x7F) break;
		m_Title[i] = (Char)c;
	}
	m_Title[i] = 0;

	uType = m_pRomData[0x147];
	m_eMapper  = GBMAPPER_UNKNOWN;
	m_bBattery = FALSE;
	m_bClock   = FALSE;
	for (i = 0; i < sizeof(_GbRom_CartTypes) / sizeof(_GbRom_CartTypes[0]); i++)
	{
		const GbCartTypeT *pType = &_GbRom_CartTypes[i];
		if (pType->uType != uType) continue;

		m_eMapper  = (GbMapperE)pType->uMapper;
		m_bBattery = pType->bBattery;
		m_bClock   = pType->bClock;
		if (pType->bRam)
		{
			switch (m_pRomData[0x149])
			{
			case 0x01: case 0x02: m_uRamBytes = 0x2000; break;
			case 0x03: m_uRamBytes = 0x8000; break;
			case 0x04: m_uRamBytes = 0x20000; break;
			case 0x05: m_uRamBytes = 0x10000; break;
			default:   m_uRamBytes = 0; break;
			}
		}
		if (m_eMapper == GBMAPPER_MBC2) m_uRamBytes = 0x200;
	}
	if (m_eMapper == GBMAPPER_UNKNOWN)
	{
		Unload();
		return LOADERROR_INVALID;
	}

	// a 1 MB MBC1 cartridge with a second game's header at bank 0x10 is a collection of games:
	// its upper bank bits are wired one lower
	if (m_eMapper == GBMAPPER_MBC1 && m_uRomBytes == 0x100000)
	{
		const Uint8 *pSecond = m_pRomData + 0x10 * GBROM_BANKBYTES;
		if (!memcmp(pSecond + 0x104, m_pRomData + 0x104, 48)) m_eMapper = GBMAPPER_MBC1M;
	}

	m_bLoaded = TRUE;
	return LOADERROR_NONE;
}

Uint32 GbRom::GetNumExts()
{
	return sizeof(_GbRom_ExtNames) / sizeof(_GbRom_ExtNames[0]);
}

Char *GbRom::GetExtName(Uint32 uExt)
{
	return (Char *)((uExt < GetNumExts()) ? _GbRom_ExtNames[uExt] : NULL);
}

Uint32 GbRom::GetNumRomRegions()
{
	return 1;
}

Char *GbRom::GetRomRegionName(Uint32 uRegion)
{
	return (Char *)((uRegion == 0) ? "ROM" : NULL);
}

Uint32 GbRom::GetRomRegionSize(Uint32 uRegion)
{
	return (uRegion == 0) ? m_uRomBytes : 0;
}

Char *GbRom::GetRomTitle()
{
	return m_bLoaded ? m_Title : NULL;
}

Char *GbRom::GetMapperName()
{
	return (Char *)_GbRom_MapperNames[m_eMapper];
}
