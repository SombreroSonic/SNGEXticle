#ifndef _ZIPROM_H
#define _ZIPROM_H

// Metadata for a single matching entry inside a ZIP archive.
struct ZipRomEntryT
{
	Uint32	uIndex;			// central-directory index (pass to ZipExtractRomByIndex)
	Uint32	uUncompBytes;
	Char	Name[256];
};

// Checks whether a filename ends with ".zip" (case-insensitive).
Bool ZipIsFileName(const Char *pFileName);

// Checks whether a buffer starts with a ZIP local file header or empty archive signature.
Bool ZipIsArchive(const Uint8 *pData, Uint32 nBytes);

// Lists matching non-directory ROM entries in an in-memory ZIP archive (up to nMaxEntries).
// pExts: NULL-terminated list of lowercase extensions without a leading dot, or NULL for all.
// Writes up to nMaxEntries items to pEntries and sets *pEntryCount to the number written
// (if pTotalMatches is non-NULL, sets it to the total matching count found in the archive).
Bool ZipListRomEntries(
	const Uint8 *pZipData,
	Uint32 nZipBytes,
	const Char * const *pExts,
	ZipRomEntryT *pEntries,
	Uint32 nMaxEntries,
	Uint32 *pEntryCount,
	Uint32 *pTotalMatches,
	const Char **ppError);

// Extracts a specific entry by its central-directory index (from ZipListRomEntries).
Bool ZipExtractRomByIndex(
	const Uint8 *pZipData,
	Uint32 nZipBytes,
	Uint32 uTargetIndex,
	Uint32 nMaxBytes,
	Uint8 **ppOut,
	Uint32 *pOutBytes,
	Char *pEntryName,
	Uint32 nEntryNameBytes,
	const Char **ppError);

// Extracts the first matching ROM entry from an in-memory ZIP archive using zlib.
// pExts: NULL-terminated list of lowercase extensions without a leading dot
//        (e.g. {"sfc", "smc", NULL}), or NULL to take the first non-directory entry.
// nMaxBytes: maximum allowed uncompressed size in bytes.
// On success returns TRUE, sets *ppOut to a malloc'd buffer (caller frees), *pOutBytes to its
// length, and (if pEntryName && nEntryNameBytes > 0) writes the entry name null-terminated.
// On failure returns FALSE and sets *ppError (static string) if ppError is non-NULL.
Bool ZipExtractRom(
	const Uint8 *pZipData,
	Uint32 nZipBytes,
	const Char * const *pExts,
	Uint32 nMaxBytes,
	Uint8 **ppOut,
	Uint32 *pOutBytes,
	Char *pEntryName,
	Uint32 nEntryNameBytes,
	const Char **ppError);

#endif
