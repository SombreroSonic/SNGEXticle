
#include <stdlib.h>
#include <stdio.h>
#include "types.h"
#include "snrom.h"
#include "dataio.h"


//
//
//


struct SNRomCountryT
{
	Char		*pName;
	SNRomVideoE eVideoType;
};

//
//
//

static SNRomCountryT _SNRom_Country[]=
{
    { "Japan"                                   ,   SNROM_VIDEO_NTSC    },
    { "USA"                                     ,   SNROM_VIDEO_NTSC    },
    { "Australia, Europe, Oceania and Asia"     ,   SNROM_VIDEO_PAL     },
    { "Sweden"                                  ,   SNROM_VIDEO_PAL     },
    { "Finland"                                 ,   SNROM_VIDEO_PAL     },
    { "Denmark"                                 ,   SNROM_VIDEO_PAL     },
    { "France"                                  ,   SNROM_VIDEO_PAL     },
    { "Holland"                                 ,   SNROM_VIDEO_PAL     },
    { "Spain"                                   ,   SNROM_VIDEO_PAL     },
    { "Germany, Austria and Switzerland"        ,   SNROM_VIDEO_PAL     },
    { "Italy"                                   ,   SNROM_VIDEO_PAL     },
    { "Hong Kong and China"                     ,   SNROM_VIDEO_PAL     },
    { "Indonesia"                               ,   SNROM_VIDEO_PAL     },
    { "Korea"                                   ,   SNROM_VIDEO_PAL     },
};

//
//
//

                                                        

static SNRomCountryT *_SNRomGetCountry(Uint8 uCode)
{
    if (uCode < sizeof(_SNRom_Country) / sizeof(_SNRom_Country[0]))
    {
        return &_SNRom_Country[uCode];
    }   
    else
    {
        // invalid country code
        return NULL;
    }
}

SNRomHdrTypeE SnesRom::SNRomGetHdrType(SNRomHdrU *pRomHdr)
{
	// check SWC tag
	if (pRomHdr->SWC.Tag[0] == 0xAA && pRomHdr->SWC.Tag[1] == 0xBB && pRomHdr->SWC.Tag[2] == 0x04)
	{
		return SNROM_HDRTYPE_SWC;
	}

	// ???

	return SNROM_HDRTYPE_UNKNOWN;
}

//
//
//

static Bool _SNRomIsValidCartInfo(SNRomInfoT *pCartInfo)
{
	return pCartInfo && ((pCartInfo->InverseChecksum ^ pCartInfo->Checksum) == 0xFFFF);
}

//
//
//


SnesRom::SnesRom()
{
	m_bLoaded	= false;
	m_pRomMem	= NULL;
	m_pRomData	= NULL;
	m_pCartInfo = NULL;
	m_uRomBytes	= 0;
}

SnesRom::~SnesRom()
{
	Unload();
}

SNRomInfoT *SnesRom::GetCartInfo(Uint32 uOffset)
{
	if (m_pRomData)
	{
		// make sure offset doest go past end of rom data
		if ((uOffset + sizeof(SNRomInfoT)) <= m_uRomBytes)
		{
			// return cartinfo at offset
			return (SNRomInfoT *)(m_pRomData + uOffset);
		}
	} 
	return NULL;
}

void SnesRom::SetCartInfo(SNRomInfoT *pCartInfo)
{
	SNRomCountryT *pCountry;

	m_pCartInfo = pCartInfo;
	if (pCartInfo)
	{
		pCountry = _SNRomGetCountry(pCartInfo->Country);
		pLicense = _SNRomGetLicense(pCartInfo->License);
		(void)pLicense;

		m_eVideoType = pCountry ? pCountry->eVideoType : SNROM_VIDEO_NTSC;
		// guard against out of range shift counts from corrupt headers
		m_uROMSize	  = (pCartInfo->RomSize >= 7 && pCartInfo->RomSize < 39) ? (1u << (pCartInfo->RomSize - 7)) : 0;
		// sram size is 1K << n bytes (stored here in kilobits)
		m_uSRAMSize = (pCartInfo->SRAMSize >= 1 && pCartInfo->SRAMSize <= 8) ? (8u << pCartInfo->SRAMSize) : 0;

		switch (pCartInfo->RomType)
		{
		case 0:
			m_Flags		 = SNROM_FLAG_ROM;
			break;
		case 1:
			m_Flags		 = SNROM_FLAG_ROM | SNROM_FLAG_RAM;
			break;
		case 2:
			m_Flags		 = SNROM_FLAG_ROM | SNROM_FLAG_SAVERAM;
			break;
		case 3:
			m_Flags		 = SNROM_FLAG_ROM | SNROM_FLAG_DSP1;
			break;
		case 4:
			m_Flags		 = SNROM_FLAG_ROM | SNROM_FLAG_RAM | SNROM_FLAG_DSP1;
			break;
		case 5:
			m_Flags		 = SNROM_FLAG_ROM | SNROM_FLAG_SAVERAM | SNROM_FLAG_DSP1;
			break;
		case 0x13: case 0x14: case 0x15: case 0x1A:
			m_Flags		 = SNROM_FLAG_ROM | SNROM_FLAG_SUPERFX;
			if (pCartInfo->RomType == 0x15 || pCartInfo->RomType == 0x1A) m_Flags |= SNROM_FLAG_SAVERAM;
			{
				// game pak ram size comes from the extended header (ffbd) when present,
				// otherwise 32K (star fox has no extended header)
				const Uint8 *pHdr = (const Uint8 *)pCartInfo;
				Uint32 uExp = 0;
				if ((const Uint8 *)pCartInfo >= m_pRomData + 3 && pCartInfo->License == 0x33) uExp = pHdr[-3];
				m_uSRAMSize = (uExp >= 1 && uExp <= 8) ? (8u << uExp) : 256;
			}
			break;
		case 0x34: case 0x35:
			m_Flags		 = SNROM_FLAG_ROM | SNROM_FLAG_SA1;
			if (pCartInfo->RomType == 0x35) m_Flags |= SNROM_FLAG_SAVERAM;
			break;
		case 0x25:
			m_Flags		 = SNROM_FLAG_ROM | SNROM_FLAG_SAVERAM | SNROM_FLAG_OBC1;
			if (m_uSRAMSize < 0x2000) m_uSRAMSize = 0x2000;	// the chip's 8K sram
			break;
		case 0x43: case 0x45:
			m_Flags		 = SNROM_FLAG_ROM | SNROM_FLAG_SDD1;
			if (pCartInfo->RomType == 0x45) m_Flags |= SNROM_FLAG_SAVERAM;
			break;
		case 227:
			m_Flags		 = SNROM_FLAG_ROM | SNROM_FLAG_RAM | SNROM_FLAG_GAMEBOY;
			break;
		case 246:
			m_Flags		 = SNROM_FLAG_ROM | SNROM_FLAG_DSP2;
			break;
		}
	} else
	{
		m_eVideoType = SNROM_VIDEO_NTSC;
		m_Flags		 = SNROM_FLAG_ROM;
		m_uROMSize   = 0;
		m_uSRAMSize  = 0;
	}
}

Uint32	SnesRom::GetNumRomRegions()
{
	return 1;
}

Char   *SnesRom::GetRomRegionName(Uint32 eRegion)
{
	switch (eRegion)
	{
		case 0:
			return "ROM";
		default:
			return NULL;
	}

}
Uint32 	SnesRom::GetRomRegionSize(Uint32 eRegion)
{
	switch (eRegion)
	{
		case 0:
			return m_uRomBytes;
		default:
			return 0;
	}
}



Char   *SnesRom::GetRomTitle()
{
    SNRomInfoT *pInfo;
    pInfo = m_pCartInfo;
	if (pInfo)
		return (Char *)pInfo->Title;
	return NULL;
}


Emu::Rom::LoadErrorE SnesRom::LoadRom(CDataIO *pFileIO, Uint8 *pBuffer, Uint32 nBufferBytes)
{
	SNRomHdrU		RomHdr;
	SNRomHdrTypeE	eRomHdrType;
	size_t nBytesRead;
	Uint32 nFileBytes;
	Uint32 nHeaderBytes;
	Uint32 nRomBytes;

	// determine file size
	pFileIO->Seek(0, SEEK_END);
	nFileBytes= (Uint32)pFileIO->GetPos();
	pFileIO->Seek(0, SEEK_SET);
	if (nFileBytes <= 0)
	{
		return LOADERROR_BADHEADERSIZE;
	}

//	printf("%d file size\n", nFileBytes);

	// determine header size
	nHeaderBytes = (nFileBytes & 0x1FFF);
	nRomBytes    = nFileBytes - nHeaderBytes;

	// is header size valid?
	if (nHeaderBytes!=0 && nHeaderBytes!=sizeof(SNRomHdrU))
	{
		nHeaderBytes = 0;
//		return LOADERROR_BADHEADERSIZE;
	}

	m_eMapping = SNROM_MAPPING_LOROM;

	// does header exist?
	if (nHeaderBytes== sizeof(SNRomHdrU))
	{
		// header exists!

		// read rom header from file
		pFileIO->Read(&RomHdr, sizeof(RomHdr));

		// determine type of file (if possible)
		eRomHdrType = SNRomGetHdrType(&RomHdr);

		switch (eRomHdrType)
		{
		case SNROM_HDRTYPE_SWC:
			{
				// size is in megabits * 16 (computed unsigned to avoid overflow); ignore sizes that exceed the file
				Uint32 uHdrBytes = (Uint32)RomHdr.SWC.uSize * (1024 * 1024 / 8 / 16);
				if (uHdrBytes != 0 && uHdrBytes <= nRomBytes)
				{
					nRomBytes = uHdrBytes;
				}
			}
			m_eMapping = (RomHdr.SWC.uImageInfo & 0x10)  ? SNROM_MAPPING_HIROM : SNROM_MAPPING_LOROM;
			break;
		default:
		case SNROM_HDRTYPE_UNKNOWN:
			m_eMapping = SNROM_MAPPING_LOROM;
			break;
		}
	} 

	// set size of ROM
	m_uRomBytes = nRomBytes;
	if (m_uRomBytes == 0)
	{
		return LOADERROR_BADROMSIZE;
	}

	// try to get data pointer from file
	m_pRomMem = NULL;
	m_pRomData = pFileIO->ReadPtr(m_uRomBytes);

	if (m_pRomData == NULL)
	{
		if (pBuffer)
		{
			if (m_uRomBytes < nBufferBytes)
			{	// use provided buffer space
				m_pRomMem = NULL;
				m_pRomData = pBuffer;
			} else
			{
				// not enough buffer space provided
				return LOADERROR_OUTOFSPACE;
			}
		} else
		{

			// allocate memory for rom
			m_pRomMem = 
			m_pRomData = (Uint8 *)malloc(m_uRomBytes);
			if (!m_pRomData)
			{
				return LOADERROR_OUTOFSPACE;
			}
		}

		// read rom data
		nBytesRead = pFileIO->Read(m_pRomData, m_uRomBytes);
		if (nBytesRead != m_uRomBytes)
		{
			Unload();
			return LOADERROR_READFILE;
		}
	}

	SNRomInfoT *pCartInfo;	

	// get cart info for rom
	pCartInfo = GetCartInfo(32704);
	if (_SNRomIsValidCartInfo(pCartInfo))
	{
		// cart mapping found in lo-rom
		m_eMapping = SNROM_MAPPING_LOROM;
	} else
	{
		// try to get cart info for hi-rom
		pCartInfo = GetCartInfo(65472);
		if (_SNRomIsValidCartInfo(pCartInfo))
		{
			// cart mapping found in hi-rom
			m_eMapping = SNROM_MAPPING_HIROM;
		} else
		{
			// cart info not found
			pCartInfo = NULL;
		}
	}

	SetCartInfo(pCartInfo);

	m_bLoaded   = true;
	return LOADERROR_NONE;
}

void SnesRom::Unload()
{
	if (m_pRomMem)
	{
		free(m_pRomMem);
		m_pRomMem = NULL;
	}

	m_pCartInfo = NULL;
	m_pRomData = NULL;
	m_uRomBytes = 0;
	m_bLoaded   = false;
}



Uint32 SnesRom::GetNumExts()
{
	return 2;
}

Char *SnesRom::GetExtName(Uint32 uExt)
{
	switch (uExt)
	{
		case 0:
			return "smc";
		case 1:
			return "fig";
		default:
			return NULL;
	}
}

/* virtual */
Char   *SnesRom::GetMapperName()
{
	return NULL;
}