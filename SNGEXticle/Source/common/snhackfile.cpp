//
// Patches for SNES games from a text file (see the header)
//

#include <stdlib.h>
#include <string.h>
#include "types.h"
#include "zlib.h"
#include "snhackfile.h"

#define SNHACKFILE_MAXBYTES		64		// the longest patch

SNHackFile::SNHackFile()
{
	m_pPatches = NULL;
	m_nMaxPatches = 0;
	Clear();
}

SNHackFile::~SNHackFile()
{
	Clear();
}

// forgets the patches without putting the rom's bytes back
void SNHackFile::Clear()
{
	free(m_pPatches);
	m_pPatches    = NULL;
	m_nPatches    = 0;
	m_nMaxPatches = 0;
	m_nMarkers    = 0;
	m_nOthers     = 0;
	m_nRejected   = 0;
	m_pRom        = NULL;
	m_iLevel      = SNHACKFILE_OFF;
}

Bool SNHackFile::Add(Uint32 uOffset, Uint8 uData, Uint8 uOld, Uint32 uLevel)
{
	PatchT *pPatch;

	if (m_nPatches >= m_nMaxPatches)
	{
		Int32 nMax = m_nMaxPatches ? m_nMaxPatches * 2 : 32;
		PatchT *pNew = (PatchT *)realloc(m_pPatches, nMax * sizeof(PatchT));
		if (!pNew) return FALSE;
		m_pPatches    = pNew;
		m_nMaxPatches = nMax;
	}
	pPatch = &m_pPatches[m_nPatches++];
	pPatch->uOffset = uOffset;
	pPatch->uData   = uData;
	pPatch->uOld    = uOld;
	pPatch->uLevel  = (Uint8)uLevel;
	return TRUE;
}

static Int32 _HexDigit(Char c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	return -1;
}

// reads up to 8 digits. Returns where they end, or NULL if there are none
static const Char *_ParseHex(const Char *pText, const Char *pEnd, Uint32 *puValue)
{
	const Char *pStart = pText;
	Uint32 uValue = 0;

	while (pText < pEnd && pText - pStart < 8 && _HexDigit(*pText) >= 0) uValue = (uValue << 4) | (Uint32)_HexDigit(*pText++);
	*puValue = uValue;
	return (pText > pStart) ? pText : NULL;
}

static Bool _IsBranch(Uint8 uOp)
{
	// BPL BMI BVC BVS BCC BCS BNE BEQ, and BRA
	return (uOp & 0x1F) == 0x10 || uOp == 0x80;
}

// offset=bytes
void SNHackFile::ParsePatch(const Char *pText, const Char *pEnd, const Uint8 *pRom, Uint32 uRomBytes)
{
	Uint8 Data[SNHACKFILE_MAXBYTES];
	Uint32 uOffset, nBytes = 0, i;

	while (pText < pEnd && *pText == ' ') pText++;
	while (pEnd > pText && (Uint8)pEnd[-1] <= ' ') pEnd--;
	if (pText == pEnd) return;

	pText = _ParseHex(pText, pEnd, &uOffset);
	if (!pText || pText >= pEnd || *pText != '=') {m_nRejected++; return;}
	pText++;
	while (pText < pEnd)
	{
		Int32 iHigh = _HexDigit(pText[0]), iLow = (pText + 1 < pEnd) ? _HexDigit(pText[1]) : -1;
		if (iHigh < 0 || iLow < 0 || nBytes >= SNHACKFILE_MAXBYTES) {m_nRejected++; return;}
		Data[nBytes++] = (Uint8)((iHigh << 4) | iLow);
		pText += 2;
	}
	if (nBytes == 0 || uOffset >= uRomBytes || nBytes > uRomBytes - uOffset) {m_nRejected++; return;}

	if (Data[0] == 0x42 && nBytes <= 2)
	{
		Uint8 uOp = pRom[uOffset], uRel;

		// (the branch's displacement is behind it)
		if (uRomBytes - uOffset < 2) {m_nRejected++; return;}
		uRel = (nBytes == 2) ? Data[1] : pRom[uOffset + 1];
		// the marker has room for backward branches of 16 bytes
		if (!_IsBranch(uOp) || pRom[uOffset + 1] < 0xF0 || uOp != (uRel & 0xF0) || (pRom[uOffset + 1] & 15) != (uRel & 15))
		{
			m_nRejected++;
			return;
		}
		if (Add(uOffset, 0x42, uOp, SNHACKFILE_SAFE) && Add(uOffset + 1, uRel, pRom[uOffset + 1], SNHACKFILE_SAFE)) m_nMarkers++;
		return;
	}

	if (nBytes == 2 && Data[0] == 0xEA && Data[1] == 0xEA && !_IsBranch(pRom[uOffset])) {m_nRejected++; return;}
	for (i = 0; i < nBytes; i++)
	{
		if (!Add(uOffset + i, Data[i], pRom[uOffset + i], SNHACKFILE_ALL)) return;
	}
	m_nOthers++;
}

Bool SNHackFile::Load(const Char *pText, Uint32 nBytes, const Uint8 *pRom, Uint32 uRomBytes)
{
	const Char *pEnd = pText + nBytes;
	Uint32 uCrc;

	Clear();
	if (!pText || !pRom || !uRomBytes) return FALSE;
	uCrc = (Uint32)crc32(crc32(0L, Z_NULL, 0), pRom, uRomBytes);

	while (pText < pEnd)
	{
		const Char *pLine = pText, *pLineEnd = (const Char *)memchr(pText, '\n', pEnd - pText);
		const Char *pField, *pNext;
		Uint32 uLineCrc;

		if (!pLineEnd) pLineEnd = pEnd;
		pText = (pLineEnd < pEnd) ? pLineEnd + 1 : pEnd;

		pField = _ParseHex(pLine, pLineEnd, &uLineCrc);
		if (!pField || pField - pLine != 8 || pField >= pLineEnd || *pField != '|' || uLineCrc != uCrc) continue;

		// the patches are in the last field
		for (pNext = pField; pNext < pLineEnd; pNext++) if (*pNext == '|') pField = pNext + 1;
		while (pField < pLineEnd)
		{
			pNext = (const Char *)memchr(pField, ',', pLineEnd - pField);
			if (!pNext) pNext = pLineEnd;
			ParsePatch(pField, pNext, pRom, uRomBytes);
			pField = pNext + 1;
		}
		return m_nPatches > 0;
	}
	return FALSE;
}

void SNHackFile::Apply(Uint8 *pRom, SNHackFileLevelE eLevel)
{
	Int32 i;

	// (backwards, and with the original bytes read before any patch: patches may overlap)
	if (m_pRom) for (i = m_nPatches - 1; i >= 0; i--) m_pRom[m_pPatches[i].uOffset] = m_pPatches[i].uOld;
	m_pRom   = NULL;
	m_iLevel = eLevel;
	if (!pRom || eLevel == SNHACKFILE_OFF) return;

	for (i = 0; i < m_nPatches; i++)
	{
		if (m_pPatches[i].uLevel <= (Uint32)eLevel) pRom[m_pPatches[i].uOffset] = m_pPatches[i].uData;
	}
	m_pRom = pRom;
}
