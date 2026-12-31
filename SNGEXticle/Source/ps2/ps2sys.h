//
// PS2 system: starting the IOP with the modules the port needs, files, folders and time.
//

#ifndef _PS2SYS_H
#define _PS2SYS_H

#include <string>
#include <vector>
#include "types.h"

struct Ps2DirEntryT
{
	std::string	Name;
	Bool		bDir;
};

// Restarts the IOP and loads the modules built into the ELF. Then finds the folder the ELF was started
// from (pArgv0): *pAppDir, with a trailing slash. *pSaveDir is the folder for saves and settings:
// the same one, or one on the first memory card if the ELF is on a disc. pWait is called over and over
// while a USB drive is being waited for.
void	Ps2SysInit(const char *pArgv0, std::string *pAppDir, std::string *pSaveDir, void (*pWait)());

// microseconds since the start
Uint64	Ps2TimeUs();
void	Ps2DelayUs(Uint32 uUs);

// a whole file in memory from malloc; NULL if it cannot be read
Uint8	*Ps2LoadFile(const char *pFileName, Uint32 *pSize);
Bool	Ps2SaveFile(const char *pFileName, const void *pData, Uint32 nBytes);
Bool	Ps2FileExists(const char *pFileName);
void	Ps2MakeDir(const char *pDir);

// streaming file access through fileXio (for MSU-1 data/audio files)
void	*Ps2FileOpenRead(const char *pFileName);
void	Ps2FileClose(void *pHandle);
Uint64	Ps2FileSize(void *pHandle);
Bool	Ps2FileSeek(void *pHandle, Uint64 uOffset);
Uint32	Ps2FileRead(void *pHandle, void *pBuf, Uint32 nBytes);

// The entries of a folder, without those whose name starts with a dot. FALSE if there is no such folder
Bool	Ps2ReadDir(const char *pDir, std::vector<Ps2DirEntryT> *pEntries);

#endif
