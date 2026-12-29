#ifndef _ZIPROM_H
#define _ZIPROM_H

// Checks whether a filename ends with ".zip" (case-insensitive).
Bool ZipIsFileName(const Char *pFileName);

// Checks whether a buffer starts with a ZIP local file header or empty archive signature.
Bool ZipIsArchive(const Uint8 *pData, Uint32 nBytes);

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
