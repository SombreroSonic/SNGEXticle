//
// PS2 system: starting the IOP with the modules the port needs, files, folders and time.
//
// Files go through fileXio, which reaches every device: USB drives (mass0: and up), memory cards
// (mc0:, mc1:), an SD card in a memory card slot (MX4SIO) and a PC (host:).
//

// fileXio is used directly, not through newlib's files: its file numbers and flags are its own
#define NEWLIB_PORT_AWARE
#include <kernel.h>
#include <sifrpc.h>
#include <iopcontrol.h>
#include <loadfile.h>
#include <sbv_patches.h>
#include <timer.h>
#include <io_common.h>
#include <fileXio_rpc.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <malloc.h>
#include "ps2sys.h"

#define IRX(_Name)	extern "C" Uint8 irx_##_Name[], irx_##_Name##_end[];
IRX(iomanX) IRX(fileXio) IRX(sio2man) IRX(padman) IRX(mcman) IRX(mcserv) IRX(usbd) IRX(bdm)
IRX(bdmfs) IRX(usbmass) IRX(mx4sio) IRX(libsd) IRX(audsrv)
#undef IRX

// how long to wait for the drive that the ELF was started from. A USB drive needs a few seconds after
// the IOP was restarted
#define DRIVE_WAIT_US		8000000
#define DRIVE_NUM			5			// mass0: to mass4:

static Bool _LoadIrx(const char *pName, Uint8 *pStart, Uint8 *pEnd)
{
	int iResult = 0;
	int iId = SifExecModuleBuffer(pStart, (Uint32)(pEnd - pStart), 0, NULL, &iResult);
	// (1: the module did its work and does not stay in memory)
	if (iId < 0 || iResult == 1)
	{
		printf("module %s: %d, %d\n", pName, iId, iResult);
		return FALSE;
	}
	return TRUE;
}

#define LOADIRX(_Name)	_LoadIrx(#_Name, irx_##_Name, irx_##_Name##_end)

//
// time
//

Uint64 Ps2TimeUs()
{
	// the timer counts the 147.456 MHz bus clock
	return GetTimerSystemTime() * 125 / 18432;
}

void Ps2DelayUs(Uint32 uUs)
{
	Uint64 uEnd = Ps2TimeUs() + uUs;
	while (Ps2TimeUs() < uEnd) {}
}

//
// files
//

Uint8 *Ps2LoadFile(const char *pFileName, Uint32 *pSize)
{
	int iFile = fileXioOpen(pFileName, FIO_O_RDONLY);
	Uint8 *pData = NULL;
	if (iFile < 0) return NULL;

	int nBytes = fileXioLseek(iFile, 0, SEEK_END);
	if (nBytes >= 0 && fileXioLseek(iFile, 0, SEEK_SET) == 0)
	{
		// whole cache lines: they are filled by DMA
		pData = (Uint8 *)memalign(64, ((size_t)nBytes + 127) & ~(size_t)63);
	}
	int nDone = 0;
	while (pData && nDone < nBytes)
	{
		int nChunk = (nBytes - nDone > 0x40000) ? 0x40000 : (nBytes - nDone);
		int nRead = fileXioRead(iFile, pData + nDone, nChunk);
		if (nRead <= 0)
		{
			free(pData);
			pData = NULL;
			break;
		}
		nDone += nRead;
	}
	fileXioClose(iFile);
	if (pData) *pSize = (Uint32)nBytes;
	return pData;
}

Bool Ps2SaveFile(const char *pFileName, const void *pData, Uint32 nBytes)
{
	int iFile = fileXioOpen(pFileName, FIO_O_WRONLY | FIO_O_CREAT | FIO_O_TRUNC, 0666);
	const Uint8 *pBytes = (const Uint8 *)pData;
	Uint32 nDone = 0;
	if (iFile < 0) return FALSE;
	while (nDone < nBytes)
	{
		Uint32 nChunk = (nBytes - nDone > 0x10000) ? 0x10000 : (nBytes - nDone);
		int nWritten = fileXioWrite(iFile, pBytes + nDone, (int)nChunk);
		if (nWritten <= 0) break;
		nDone += (Uint32)nWritten;
	}
	return fileXioClose(iFile) >= 0 && nDone == nBytes;
}

Bool Ps2FileExists(const char *pFileName)
{
	int iFile = fileXioOpen(pFileName, FIO_O_RDONLY);
	if (iFile < 0) return FALSE;
	fileXioClose(iFile);
	return TRUE;
}

void Ps2MakeDir(const char *pDir)
{
	fileXioMkdir(pDir, 0777);
}

void *Ps2FileOpenRead(const char *pFileName)
{
	int iFile = fileXioOpen(pFileName, FIO_O_RDONLY);
	return (iFile >= 0) ? (void *)(intptr_t)(iFile + 1) : NULL;
}

void Ps2FileClose(void *pHandle)
{
	if (pHandle) fileXioClose((int)((intptr_t)pHandle - 1));
}

Uint64 Ps2FileSize(void *pHandle)
{
	if (!pHandle) return 0;
	int iFile = (int)((intptr_t)pHandle - 1);
	s64 iCur = fileXioLseek64(iFile, 0, SEEK_CUR);
	s64 iEnd = fileXioLseek64(iFile, 0, SEEK_END);
	if (iCur >= 0) fileXioLseek64(iFile, iCur, SEEK_SET);
	return (iEnd >= 0) ? (Uint64)iEnd : 0;
}

Bool Ps2FileSeek(void *pHandle, Uint64 uOffset)
{
	if (!pHandle) return FALSE;
	int iFile = (int)((intptr_t)pHandle - 1);
	return fileXioLseek64(iFile, (s64)uOffset, SEEK_SET) >= 0;
}

Uint32 Ps2FileRead(void *pHandle, void *pBuf, Uint32 nBytes)
{
	if (!pHandle || !pBuf || nBytes == 0) return 0;
	int iFile = (int)((intptr_t)pHandle - 1);
	int nRead = fileXioRead(iFile, pBuf, (int)nBytes);
	return (nRead > 0) ? (Uint32)nRead : 0;
}

Bool Ps2ReadDir(const char *pDir, std::vector<Ps2DirEntryT> *pEntries)
{
	iox_dirent_t Entry;
	int iDir;

	pEntries->clear();
	iDir = fileXioDopen(pDir);
	if (iDir < 0) return FALSE;
	memset(&Entry, 0, sizeof(Entry));
	while (fileXioDread(iDir, &Entry) > 0)
	{
		Ps2DirEntryT E;
		const char *pName = Entry.name;
		// Some drivers fill in the older, shorter form of the structure, with the name in place of these six
		// numbers. Then there is nothing after them, or the name is so long that it goes on there
		const char *pOldName = (const char *)&Entry.stat.private_0;
		if (pOldName[0] && (!pName[0] || !memchr(pOldName, 0, 6 * sizeof(Entry.stat.private_0)))) pName = pOldName;
		if (pName[0] != '.' && pName[0])
		{
			E.Name = pName;
			// (memory cards and old drivers use the first form of the flags)
			E.bDir = FIO_S_ISDIR(Entry.stat.mode) || (Entry.stat.mode & 0xF038) == 0x20;
			pEntries->push_back(E);
		}
		memset(&Entry, 0, sizeof(Entry));
	}
	fileXioDclose(iDir);
	return TRUE;
}

//
// start
//

static Bool _DirExists(const std::string &Dir)
{
	int iDir = fileXioDopen(Dir.c_str());
	if (iDir < 0) return FALSE;
	fileXioDclose(iDir);
	return TRUE;
}

// "mass:/a/b/" on whichever drive the folder is
static Bool _FindDrive(std::string *pDir, const std::string &Rest)
{
	if (_DirExists(*pDir)) return TRUE;
	for (int i = 0; i < DRIVE_NUM; i++)
	{
		std::string Dir = std::string("mass") + (char)('0' + i) + ":" + Rest;
		if (_DirExists(Dir))
		{
			*pDir = Dir;
			return TRUE;
		}
	}
	return FALSE;
}

// Loads the modules. bReset: into a fresh IOP, without what the launcher left there. (A PC link lives on
// the IOP: then it has to stay.)
// Controllers and memory cards normally use the console's own modules. The driver for an SD card in a
// memory card slot (bMx4sio) shares the port with them and needs ps2sdk's
static void _StartIop(Bool bReset, Bool bMx4sio)
{
	if (bReset)
	{
		fileXioExit();
		while (!SifIopReset("", 0)) {}
		while (!SifIopSync()) {}
		SifInitRpc(0);
	}
	SifLoadFileInit();
	sbv_patch_enable_lmb();
	sbv_patch_disable_prefix_check();

	LOADIRX(iomanX);
	LOADIRX(fileXio);
	fileXioInit();
	fileXioSetRWBufferSize(128 * 1024);
	if (bMx4sio)
	{
		LOADIRX(sio2man);
		LOADIRX(padman);
		LOADIRX(mcman);
		LOADIRX(mcserv);
	} else
	{
		SifLoadModule("rom0:SIO2MAN", 0, NULL);
		SifLoadModule("rom0:PADMAN", 0, NULL);
		SifLoadModule("rom0:MCMAN", 0, NULL);
		SifLoadModule("rom0:MCSERV", 0, NULL);
	}
	LOADIRX(usbd);
	LOADIRX(bdm);
	LOADIRX(bdmfs);
	LOADIRX(usbmass);
	if (bMx4sio) LOADIRX(mx4sio);
	LOADIRX(libsd);
	LOADIRX(audsrv);
}

void Ps2SysInit(const char *pArgv0, std::string *pAppDir, std::string *pSaveDir, void (*pWait)())
{
	std::string Path = pArgv0 ? pArgv0 : "";
	size_t i, uColon;

	// a disc's file names look like "cdrom0:\SNGEXTICLE.ELF;1"
	for (i = 0; i < Path.size(); i++) if (Path[i] == '\\') Path[i] = '/';
	uColon = Path.find(':');
	std::string Device = (uColon == std::string::npos) ? "" : Path.substr(0, uColon);
	std::string Rest = (uColon == std::string::npos) ? Path : Path.substr(uColon + 1);
	Rest = Rest.substr(0, Rest.find_last_of('/') + 1);
	if (Rest.empty() || Rest[0] != '/') Rest = "/" + Rest;
	Bool bHost = Device.compare(0, 4, "host") == 0;
	Bool bDisc = Device.compare(0, 5, "cdrom") == 0;

	SifInitRpc(0);
	Bool bMx4sio = Device.compare(0, 6, "mx4sio") == 0;
	_StartIop(!bHost, bMx4sio);

	if (bDisc)
	{
		// games come from a USB drive
		*pAppDir = "mass0:/";
		*pSaveDir = "mc0:/SNGEXticle/";
		Ps2MakeDir("mc0:/SNGEXticle");
		return;
	}
	if (bHost)
	{
		// relative to the folder that the link serves
		*pAppDir = Device + ":" + Rest.substr(1);
		*pSaveDir = *pAppDir;
		return;
	}

	// anything that is not a memory card is a drive: "mass:", "mass0:", "usb0:", "mx4sio:"
	std::string Dir = Device + ":" + Rest;
	if (Device.compare(0, 2, "mc") != 0 || Device.size() > 3)
	{
		Uint64 uStart = Ps2TimeUs();
		Bool bRetried = bMx4sio;
		while (!_FindDrive(&Dir, Rest))
		{
			if (Ps2TimeUs() - uStart > DRIVE_WAIT_US)
			{
				// Some launchers call an SD card in a memory card slot "mass:" too
				_StartIop(TRUE, !bRetried);
				if (bRetried)
				{
					// not found at all: the browser starts at the first drive
					Dir = "mass0:/";
					break;
				}
				bRetried = TRUE;
				uStart = Ps2TimeUs();
			}
			if (pWait) pWait();
		}
	}
	*pAppDir = Dir;
	*pSaveDir = Dir;
}
