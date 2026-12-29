//
// Minimal bounds-checked PKZIP reader backed by zlib (raw deflate + CRC-32).
// Supports Stored (method 0) and Deflated (method 8) single-disk archives.
// Works with system zlib and the bundled zlib 1.4.
//

#include <stdlib.h>
#include <string.h>
#include "types.h"
#include "ziprom.h"
#include "zlib.h"

#define ZIP_SIG_LOCAL		0x04034B50u
#define ZIP_SIG_CENTRAL		0x02014B50u
#define ZIP_SIG_EOCD		0x06054B50u

#define ZIP_EOCD_MIN_BYTES	22u
#define ZIP_MAX_COMMENT		65535u
#define ZIP_CD_HEADER_BYTES	46u
#define ZIP_LOCAL_HEADER_BYTES	30u

#define ZIP_FLAG_ENCRYPTED	0x0001u
#define ZIP_METHOD_STORE	0u
#define ZIP_METHOD_DEFLATE	8u

struct ZipCdEntryInfoT
{
	Uint16		uFlags;
	Uint16		uMethod;
	Uint32		uCrc;
	Uint32		uCompSize;
	Uint32		uUncompSize;
	Uint16		uNameLen;
	Uint32		uLocalOffset;
	const Char	*pName;
};

static Uint16 _ReadLE16(const Uint8 *p)
{
	return (Uint16)((Uint16)p[0] | ((Uint16)p[1] << 8));
}

static Uint32 _ReadLE32(const Uint8 *p)
{
	return (Uint32)p[0] |
	       ((Uint32)p[1] << 8) |
	       ((Uint32)p[2] << 16) |
	       ((Uint32)p[3] << 24);
}

static Bool _HasSpan(Uint32 uOffset, Uint32 uLen, Uint32 uTotal)
{
	return uOffset <= uTotal && uLen <= uTotal - uOffset;
}

static Char _ToLowerAscii(Char c)
{
	return (c >= 'A' && c <= 'Z') ? (Char)(c + 32) : c;
}

static Bool _HasExt(const Char *pName, Uint32 nNameBytes, const Char *pExt)
{
	Uint32 uDot = nNameBytes;
	Uint32 i;

	// find the last dot after the last directory separator
	for (i = nNameBytes; i > 0; i--)
	{
		Char c = pName[i - 1];
		if (c == '/' || c == '\\') break;
		if (c == '.')
		{
			uDot = i - 1;
			break;
		}
	}
	if (uDot == nNameBytes) return FALSE;

	const Char *pNameExt = pName + uDot + 1;
	Uint32 nNameExt = nNameBytes - (uDot + 1);
	for (i = 0; pExt[i] != '\0'; i++)
	{
		if (i >= nNameExt || _ToLowerAscii(pNameExt[i]) != _ToLowerAscii(pExt[i]))
			return FALSE;
	}
	return i == nNameExt;
}

static Bool _MatchesAnyExt(const Char *pName, Uint32 nNameBytes, const Char * const *pExts)
{
	if (!pExts) return TRUE;
	for (Uint32 i = 0; pExts[i] != NULL; i++)
	{
		if (_HasExt(pName, nNameBytes, pExts[i])) return TRUE;
	}
	return FALSE;
}

static void _SetError(const Char **ppError, const Char *pMsg)
{
	if (ppError) *ppError = pMsg;
}

static Bool _VerifyCrc(const Uint8 *pData, Uint32 nBytes, Uint32 uExpected)
{
	uLong uCrc = crc32(0L, Z_NULL, 0);
	Uint32 uPos = 0;
	while (uPos < nBytes)
	{
		Uint32 uChunk = nBytes - uPos;
		if (uChunk > 0x40000000u) uChunk = 0x40000000u;
		uCrc = crc32(uCrc, (const Bytef *)(pData + uPos), (uInt)uChunk);
		uPos += uChunk;
	}
	return (Uint32)uCrc == uExpected;
}

static Bool _LocateCentralDir(
	const Uint8 *pZipData,
	Uint32 nZipBytes,
	Uint32 *puEocdPos,
	Uint32 *puCdOffset,
	Uint32 *puCdSize,
	Uint16 *puEntriesTotal,
	const Char **ppError)
{
	if (!pZipData || nZipBytes < ZIP_EOCD_MIN_BYTES)
	{
		_SetError(ppError, "Not a valid ZIP archive");
		return FALSE;
	}

	Uint32 uMaxSearch = ZIP_EOCD_MIN_BYTES + ZIP_MAX_COMMENT;
	if (uMaxSearch > nZipBytes) uMaxSearch = nZipBytes;
	Uint32 uMinPos = nZipBytes - uMaxSearch;
	Uint32 uEocdPos = nZipBytes;

	for (Uint32 uPos = nZipBytes - ZIP_EOCD_MIN_BYTES; ; uPos--)
	{
		if (_ReadLE32(pZipData + uPos) == ZIP_SIG_EOCD)
		{
			Uint16 uCommentLen = _ReadLE16(pZipData + uPos + 20);
			if (nZipBytes - uPos == ZIP_EOCD_MIN_BYTES + (Uint32)uCommentLen)
			{
				uEocdPos = uPos;
				break;
			}
		}
		if (uPos == uMinPos) break;
	}

	if (uEocdPos == nZipBytes)
	{
		_SetError(ppError, "ZIP central directory not found");
		return FALSE;
	}

	const Uint8 *pEocd = pZipData + uEocdPos;
	Uint16 uDiskNum = _ReadLE16(pEocd + 4);
	Uint16 uCdDisk = _ReadLE16(pEocd + 6);
	Uint16 uEntriesDisk = _ReadLE16(pEocd + 8);
	Uint16 uEntriesTotal = _ReadLE16(pEocd + 10);
	Uint32 uCdSize = _ReadLE32(pEocd + 12);
	Uint32 uCdOffset = _ReadLE32(pEocd + 16);

	if (uDiskNum != 0 || uCdDisk != 0 || uEntriesDisk != uEntriesTotal)
	{
		_SetError(ppError, "Multi-disk ZIP archives are not supported");
		return FALSE;
	}
	if (uEntriesTotal == 0xFFFFu || uCdSize == 0xFFFFFFFFu || uCdOffset == 0xFFFFFFFFu)
	{
		_SetError(ppError, "ZIP64 archives are not supported");
		return FALSE;
	}
	if (!_HasSpan(uCdOffset, uCdSize, uEocdPos))
	{
		_SetError(ppError, "Corrupt ZIP central directory");
		return FALSE;
	}

	*puEocdPos = uEocdPos;
	*puCdOffset = uCdOffset;
	*puCdSize = uCdSize;
	*puEntriesTotal = uEntriesTotal;
	return TRUE;
}

static Bool _ParseCdEntry(
	const Uint8 *pZipData,
	Uint32 *puPos,
	Uint32 uCdEnd,
	ZipCdEntryInfoT *pInfo,
	Bool *pbIsDir,
	const Char **ppError)
{
	Uint32 uPos = *puPos;
	if (!_HasSpan(uPos, ZIP_CD_HEADER_BYTES, uCdEnd))
	{
		_SetError(ppError, "Truncated ZIP central directory");
		return FALSE;
	}
	const Uint8 *pCd = pZipData + uPos;
	if (_ReadLE32(pCd) != ZIP_SIG_CENTRAL)
	{
		_SetError(ppError, "Corrupt ZIP central directory entry");
		return FALSE;
	}

	pInfo->uFlags = _ReadLE16(pCd + 8);
	pInfo->uMethod = _ReadLE16(pCd + 10);
	pInfo->uCrc = _ReadLE32(pCd + 16);
	pInfo->uCompSize = _ReadLE32(pCd + 20);
	pInfo->uUncompSize = _ReadLE32(pCd + 24);
	pInfo->uNameLen = _ReadLE16(pCd + 28);
	Uint16 uExtraLen = _ReadLE16(pCd + 30);
	Uint16 uCommentLen = _ReadLE16(pCd + 32);
	pInfo->uLocalOffset = _ReadLE32(pCd + 42);

	Uint32 uMetaLen = ZIP_CD_HEADER_BYTES + (Uint32)pInfo->uNameLen + (Uint32)uExtraLen + (Uint32)uCommentLen;
	if (!_HasSpan(uPos, uMetaLen, uCdEnd))
	{
		_SetError(ppError, "Truncated ZIP entry metadata");
		return FALSE;
	}

	pInfo->pName = (const Char *)(pCd + ZIP_CD_HEADER_BYTES);
	*pbIsDir = (pInfo->uNameLen == 0) ||
	           (pInfo->pName[pInfo->uNameLen - 1] == '/') ||
	           (pInfo->pName[pInfo->uNameLen - 1] == '\\');
	*puPos = uPos + uMetaLen;
	return TRUE;
}

static Bool _ExtractCdEntry(
	const Uint8 *pZipData,
	Uint32 uEocdPos,
	const ZipCdEntryInfoT &Info,
	Uint32 nMaxBytes,
	Uint8 **ppOut,
	Uint32 *pOutBytes,
	Char *pEntryName,
	Uint32 nEntryNameBytes,
	const Char **ppError)
{
	if (Info.uFlags & ZIP_FLAG_ENCRYPTED)
	{
		_SetError(ppError, "Encrypted ZIP entries are not supported");
		return FALSE;
	}
	if (Info.uMethod != ZIP_METHOD_STORE && Info.uMethod != ZIP_METHOD_DEFLATE)
	{
		_SetError(ppError, "Unsupported ZIP compression method");
		return FALSE;
	}
	if (Info.uCompSize == 0xFFFFFFFFu || Info.uUncompSize == 0xFFFFFFFFu)
	{
		_SetError(ppError, "ZIP64 entries are not supported");
		return FALSE;
	}
	if (Info.uUncompSize == 0)
	{
		_SetError(ppError, "ZIP ROM entry is empty");
		return FALSE;
	}
	if (Info.uUncompSize > nMaxBytes)
	{
		_SetError(ppError, "ZIP ROM entry exceeds maximum allowed size");
		return FALSE;
	}

	// validate local file header (extra length can differ from central directory)
	if (!_HasSpan(Info.uLocalOffset, ZIP_LOCAL_HEADER_BYTES, uEocdPos))
	{
		_SetError(ppError, "Invalid ZIP local header offset");
		return FALSE;
	}
	const Uint8 *pLocal = pZipData + Info.uLocalOffset;
	if (_ReadLE32(pLocal) != ZIP_SIG_LOCAL)
	{
		_SetError(ppError, "Corrupt ZIP local file header");
		return FALSE;
	}
	if ((_ReadLE16(pLocal + 6) & ZIP_FLAG_ENCRYPTED) || _ReadLE16(pLocal + 8) != Info.uMethod)
	{
		_SetError(ppError, "ZIP local header does not match central directory");
		return FALSE;
	}
	Uint16 uLocalNameLen = _ReadLE16(pLocal + 26);
	Uint16 uLocalExtraLen = _ReadLE16(pLocal + 28);
	Uint32 uLocalHeaderBytes = ZIP_LOCAL_HEADER_BYTES + (Uint32)uLocalNameLen + (Uint32)uLocalExtraLen;
	if (!_HasSpan(Info.uLocalOffset, uLocalHeaderBytes, uEocdPos))
	{
		_SetError(ppError, "Truncated ZIP local file header");
		return FALSE;
	}
	Uint32 uDataOffset = Info.uLocalOffset + uLocalHeaderBytes;
	if (!_HasSpan(uDataOffset, Info.uCompSize, uEocdPos))
	{
		_SetError(ppError, "Truncated ZIP entry data");
		return FALSE;
	}

	Uint8 *pOut = (Uint8 *)malloc(Info.uUncompSize);
	if (!pOut)
	{
		_SetError(ppError, "Out of memory extracting ZIP ROM");
		return FALSE;
	}

	if (Info.uMethod == ZIP_METHOD_STORE)
	{
		if (Info.uCompSize != Info.uUncompSize)
		{
			free(pOut);
			_SetError(ppError, "Corrupt stored ZIP entry size");
			return FALSE;
		}
		memcpy(pOut, pZipData + uDataOffset, Info.uUncompSize);
	}
	else
	{
		z_stream Strm;
		memset(&Strm, 0, sizeof(Strm));
		Strm.next_in = (Bytef *)(pZipData + uDataOffset);
		Strm.avail_in = (uInt)Info.uCompSize;
		Strm.next_out = (Bytef *)pOut;
		Strm.avail_out = (uInt)Info.uUncompSize;

		int iRet = inflateInit2(&Strm, -MAX_WBITS);
		if (iRet != Z_OK)
		{
			free(pOut);
			_SetError(ppError, "Failed to initialize zlib inflate");
			return FALSE;
		}

		iRet = inflate(&Strm, Z_FINISH);
#if defined(ZLIB_VERNUM) && ZLIB_VERNUM < 0x1200
		if (iRet == Z_BUF_ERROR && Strm.avail_in == 0 && Strm.total_out == Info.uUncompSize)
		{
			// zlib 1.1.x needs one extra dummy byte on raw deflate streams to emit Z_STREAM_END
			static const Bytef kDummy = 0;
			Strm.next_in = (Bytef *)&kDummy;
			Strm.avail_in = 1;
			iRet = inflate(&Strm, Z_FINISH);
		}
#endif
		inflateEnd(&Strm);

		if (iRet != Z_STREAM_END || Strm.total_out != Info.uUncompSize)
		{
			free(pOut);
			_SetError(ppError, "Failed to decompress ZIP ROM entry");
			return FALSE;
		}
	}

	if (!_VerifyCrc(pOut, Info.uUncompSize, Info.uCrc))
	{
		free(pOut);
		_SetError(ppError, "ZIP ROM CRC-32 check failed");
		return FALSE;
	}

	if (pEntryName && nEntryNameBytes > 0)
	{
		Uint32 nCopy = Info.uNameLen < (nEntryNameBytes - 1) ? Info.uNameLen : (nEntryNameBytes - 1);
		memcpy(pEntryName, Info.pName, nCopy);
		pEntryName[nCopy] = '\0';
	}

	*ppOut = pOut;
	*pOutBytes = Info.uUncompSize;
	return TRUE;
}

Bool ZipIsFileName(const Char *pFileName)
{
	if (!pFileName) return FALSE;
	return _HasExt(pFileName, (Uint32)strlen(pFileName), "zip");
}

Bool ZipIsArchive(const Uint8 *pData, Uint32 nBytes)
{
	if (!pData || nBytes < 4) return FALSE;
	return pData[0] == 'P' && pData[1] == 'K' &&
	       ((pData[2] == 3 && pData[3] == 4) ||
	        (pData[2] == 5 && pData[3] == 6));
}

Bool ZipListRomEntries(
	const Uint8 *pZipData,
	Uint32 nZipBytes,
	const Char * const *pExts,
	ZipRomEntryT *pEntries,
	Uint32 nMaxEntries,
	Uint32 *pEntryCount,
	Uint32 *pTotalMatches,
	const Char **ppError)
{
	if (pEntryCount) *pEntryCount = 0;
	if (pTotalMatches) *pTotalMatches = 0;

	Uint32 uEocdPos = 0, uCdOffset = 0, uCdSize = 0;
	Uint16 uEntriesTotal = 0;
	if (!_LocateCentralDir(pZipData, nZipBytes, &uEocdPos, &uCdOffset, &uCdSize, &uEntriesTotal, ppError))
		return FALSE;

	Uint32 uCdEnd = uCdOffset + uCdSize;
	Uint32 uPos = uCdOffset;
	Uint32 nWritten = 0, nMatched = 0;

	for (Uint32 i = 0; i < uEntriesTotal; i++)
	{
		ZipCdEntryInfoT Info;
		Bool bIsDir = FALSE;
		if (!_ParseCdEntry(pZipData, &uPos, uCdEnd, &Info, &bIsDir, ppError))
			return FALSE;

		if (!bIsDir && _MatchesAnyExt(Info.pName, Info.uNameLen, pExts))
		{
			if (pEntries && nWritten < nMaxEntries)
			{
				ZipRomEntryT *pOut = &pEntries[nWritten];
				pOut->uIndex = i;
				pOut->uUncompBytes = Info.uUncompSize;
				Uint32 nCopy = Info.uNameLen < (sizeof(pOut->Name) - 1) ? Info.uNameLen : (sizeof(pOut->Name) - 1);
				memcpy(pOut->Name, Info.pName, nCopy);
				pOut->Name[nCopy] = '\0';
				nWritten++;
			}
			nMatched++;
		}
	}

	if (pEntryCount) *pEntryCount = nWritten;
	if (pTotalMatches) *pTotalMatches = nMatched;
	return TRUE;
}

Bool ZipExtractRomByIndex(
	const Uint8 *pZipData,
	Uint32 nZipBytes,
	Uint32 uTargetIndex,
	Uint32 nMaxBytes,
	Uint8 **ppOut,
	Uint32 *pOutBytes,
	Char *pEntryName,
	Uint32 nEntryNameBytes,
	const Char **ppError)
{
	if (!ppOut || !pOutBytes)
	{
		_SetError(ppError, "Invalid ZIP output parameters");
		return FALSE;
	}
	*ppOut = NULL;
	*pOutBytes = 0;
	if (pEntryName && nEntryNameBytes > 0) pEntryName[0] = '\0';

	Uint32 uEocdPos = 0, uCdOffset = 0, uCdSize = 0;
	Uint16 uEntriesTotal = 0;
	if (!_LocateCentralDir(pZipData, nZipBytes, &uEocdPos, &uCdOffset, &uCdSize, &uEntriesTotal, ppError))
		return FALSE;
	if (uTargetIndex >= uEntriesTotal)
	{
		_SetError(ppError, "ZIP entry index out of range");
		return FALSE;
	}

	Uint32 uCdEnd = uCdOffset + uCdSize;
	Uint32 uPos = uCdOffset;
	for (Uint32 i = 0; i < uEntriesTotal; i++)
	{
		ZipCdEntryInfoT Info;
		Bool bIsDir = FALSE;
		if (!_ParseCdEntry(pZipData, &uPos, uCdEnd, &Info, &bIsDir, ppError))
			return FALSE;
		if (i == uTargetIndex)
		{
			if (bIsDir)
			{
				_SetError(ppError, "Selected ZIP entry is a directory");
				return FALSE;
			}
			return _ExtractCdEntry(pZipData, uEocdPos, Info, nMaxBytes, ppOut, pOutBytes,
				pEntryName, nEntryNameBytes, ppError);
		}
	}

	_SetError(ppError, "ZIP entry not found");
	return FALSE;
}

Bool ZipExtractRom(
	const Uint8 *pZipData,
	Uint32 nZipBytes,
	const Char * const *pExts,
	Uint32 nMaxBytes,
	Uint8 **ppOut,
	Uint32 *pOutBytes,
	Char *pEntryName,
	Uint32 nEntryNameBytes,
	const Char **ppError)
{
	if (!ppOut || !pOutBytes)
	{
		_SetError(ppError, "Invalid ZIP output parameters");
		return FALSE;
	}
	*ppOut = NULL;
	*pOutBytes = 0;
	if (pEntryName && nEntryNameBytes > 0) pEntryName[0] = '\0';

	Uint32 uEocdPos = 0, uCdOffset = 0, uCdSize = 0;
	Uint16 uEntriesTotal = 0;
	if (!_LocateCentralDir(pZipData, nZipBytes, &uEocdPos, &uCdOffset, &uCdSize, &uEntriesTotal, ppError))
		return FALSE;

	Uint32 uCdEnd = uCdOffset + uCdSize;
	Uint32 uPos = uCdOffset;
	for (Uint32 i = 0; i < uEntriesTotal; i++)
	{
		ZipCdEntryInfoT Info;
		Bool bIsDir = FALSE;
		if (!_ParseCdEntry(pZipData, &uPos, uCdEnd, &Info, &bIsDir, ppError))
			return FALSE;
		if (!bIsDir && _MatchesAnyExt(Info.pName, Info.uNameLen, pExts))
		{
			return _ExtractCdEntry(pZipData, uEocdPos, Info, nMaxBytes, ppOut, pOutBytes,
				pEntryName, nEntryNameBytes, ppError);
		}
	}

	_SetError(ppError, "No supported ROM found in ZIP archive");
	return FALSE;
}
