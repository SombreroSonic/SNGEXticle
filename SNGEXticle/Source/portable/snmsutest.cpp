//
// MSU-1 test: a small program for the SNES reads a data file (with the CPU and with DMA) and plays a
// track. All files are in memory.
//

#include <stdio.h>
#include <string.h>
#include <vector>
#include "types.h"
#include "dataio.h"
#include "mixbuffer.h"
#include "snes.h"
#include "snrom.h"
extern "C" {
#include "sncpu_c.h"
#include "snspc_c.h"
}

#define TRACK_FRAMES	3000
#define TRACK_LOOP		1000
#define SEEK_POS		0x1FF0		// the DMA crosses the end of the data cache
#define DMA_BYTES		0x200

static std::vector<Uint8> _Data, _Track;
static Bool _bFiles = TRUE;
static int _nOpen;
static int _nFailed;

#define CHECK(_cond) do {if (!(_cond)) {printf("FAILED line %d: %s\n", __LINE__, #_cond); _nFailed++;}} while (0)

struct FileT
{
	std::vector<Uint8>	*pBytes;
	Uint64				uPos;
};

static void *_Open(const char *pPath, void *)
{
	FileT File = {NULL, 0};
	if (!_bFiles) return NULL;
	if (!strcmp(pPath, "dir.v1/game.msu")) File.pBytes = &_Data;
	if (!strcmp(pPath, "dir.v1/game-1.pcm")) File.pBytes = &_Track;
	if (!File.pBytes) return NULL;
	_nOpen++;
	return new FileT(File);
}

static void _Close(void *pHandle, void *) {_nOpen--; delete (FileT *)pHandle;}
static Uint64 _Size(void *pHandle, void *) {return ((FileT *)pHandle)->pBytes->size();}
static Bool _Seek(void *pHandle, Uint64 uOffset, void *) {((FileT *)pHandle)->uPos = uOffset; return TRUE;}

static Uint32 _Read(void *pHandle, void *pBuf, Uint32 nBytes, void *)
{
	FileT *pFile = (FileT *)pHandle;
	Uint64 nLeft = pFile->uPos < pFile->pBytes->size() ? pFile->pBytes->size() - pFile->uPos : 0;
	if (nBytes > nLeft) nBytes = (Uint32)nLeft;
	if (nBytes) memcpy(pBuf, &(*pFile->pBytes)[(size_t)pFile->uPos], nBytes);
	pFile->uPos += nBytes;
	return nBytes;
}

static const SNMsu1FileOpsT _Ops = {_Open, _Close, _Size, _Seek, _Read, NULL};

class CSumMix : public CMixBuffer
{
public:
	Int32	m_nSamples, m_nLeft, m_nRight;		// samples with the level of the track

	CSumMix() : m_nSamples(0), m_nLeft(0), m_nRight(0) {}
	virtual void GetFormat(Uint32 *puSampleRate, Uint32 *pnSampleBits, Uint32 *pnChannels)
	{
		*puSampleRate = 32000;
		*pnSampleBits = 16;
		*pnChannels = 2;
	}
	virtual Int32 GetOutputSamples() {return 533;}
	virtual void OutputSamplesStereo(Int16 *pLeft, Int16 *pRight, Int32 nSamples)
	{
		for (Int32 i = 0; i < nSamples; i++)
		{
			m_nLeft  += pLeft[i] == 1000;
			m_nRight += pRight[i] == -2000;
		}
		m_nSamples += nSamples;
	}
};

static const Uint8 _Program[] =
{
	0x78,								// SEI
	0xA9, 0xF0, 0x8D, 0x00, 0x20,		// $2000-3: the position in the data file
	0xA9, 0x1F, 0x8D, 0x01, 0x20,
	0x9C, 0x02, 0x20,
	0x9C, 0x03, 0x20,
	0xA2, 0x00,							// the signature to $0100
	0xBD, 0x02, 0x20,
	0x9D, 0x00, 0x01,
	0xE8,
	0xE0, 0x06,
	0xD0, 0xF5,
	0xAD, 0x01, 0x20,					// two bytes with the CPU to $0106
	0x8D, 0x06, 0x01,
	0xAD, 0x01, 0x20,
	0x8D, 0x07, 0x01,
	0x9C, 0x81, 0x21,					// $2181-3: WRAM $1000
	0xA9, 0x10, 0x8D, 0x82, 0x21,
	0x9C, 0x83, 0x21,
	0xA9, 0x08, 0x8D, 0x00, 0x43,		// the DMA: $2001, fixed, to $2180
	0xA9, 0x80, 0x8D, 0x01, 0x43,
	0xA9, 0x01, 0x8D, 0x02, 0x43,
	0xA9, 0x20, 0x8D, 0x03, 0x43,
	0x9C, 0x04, 0x43,
	0x9C, 0x05, 0x43,
	0xA9, 0x02, 0x8D, 0x06, 0x43,
	0xA9, 0x01, 0x8D, 0x0B, 0x42,
	0xA9, 0x01, 0x8D, 0x04, 0x20,		// track 1, full volume, play once
	0x9C, 0x05, 0x20,
	0xA9, 0xFF, 0x8D, 0x06, 0x20,
	0xA9, 0x01, 0x8D, 0x07, 0x20,
	0x80, 0xFE							// BRA *
};

static void _Frames(SnesSystem *pSnes, int nFrames, CMixBuffer *pMix)
{
	Emu::SysInputT Input;
	for (int i = 0; i < EMUSYS_DEVICE_NUM; i++) Input.uPad[i] = EMUSYS_DEVICE_DISCONNECTED;
	while (nFrames-- > 0) pSnes->ExecuteFrame(&Input, NULL, pMix, Emu::System::MODE_ACCURATEDETERMINISTIC);
}

static void _TestPlayer()
{
	SNMsu1 Msu;
	Int16 Left[4000], Right[4000];

	Msu.SetFileOps(&_Ops);
	CHECK(!Msu.Open("dir.v1/other.sfc"));
	CHECK(Msu.Open("dir.v1/archive.zip", "sub/game.sfc"));
	CHECK(Msu.ReadIO(0x2000) == 0x0A);			// revision 2, no track
	Msu.WriteIO(0x2004, 2);
	Msu.WriteIO(0x2005, 0);
	Msu.WriteIO(0x2007, 1);
	CHECK(Msu.ReadIO(0x2000) == 0x0A);			// there is no track 2

	Msu.WriteIO(0x2004, 1);
	Msu.WriteIO(0x2005, 0);
	Msu.WriteIO(0x2006, 255);
	CHECK(Msu.ReadIO(0x2000) == 0x02);

	// played once at its own rate: as long as the track. Then again without choosing it again
	for (int i = 0; i < 2; i++)
	{
		Msu.WriteIO(0x2007, 1);
		CHECK(Msu.ReadIO(0x2000) == 0x12);
		Msu.MixStereo(NULL, NULL, Left, Right, 4000, 44100);
		CHECK(Msu.ReadIO(0x2000) == 0x02);
		CHECK(Left[0] == 1000 && Right[0] == -2000);
		CHECK(Left[TRACK_FRAMES - 1] == 1000 && Left[TRACK_FRAMES] == 0);
	}

	// with the loop it goes on
	Msu.WriteIO(0x2007, 3);
	for (int i = 0; i < 5; i++) Msu.MixStereo(NULL, NULL, Left, Right, 4000, 44100);
	CHECK(Msu.ReadIO(0x2000) == 0x32);
	CHECK(Left[3999] == 1000);

	// paused, and resumed
	Msu.WriteIO(0x2007, 0);
	CHECK(Msu.ReadIO(0x2000) == 0x02);
	Msu.MixStereo(NULL, NULL, Left, Right, 10, 44100);
	CHECK(Left[0] == 0);

	// the resume bit: the place is kept for the next time the track is chosen, once
	Msu.WriteIO(0x2005, 0);
	Msu.WriteIO(0x2007, 1);
	Msu.MixStereo(NULL, NULL, Left, Right, 2000, 44100);
	Msu.WriteIO(0x2007, 4);
	Msu.WriteIO(0x2005, 0);
	Msu.WriteIO(0x2007, 1);
	Msu.MixStereo(NULL, NULL, Left, Right, 4000, 44100);
	CHECK(Left[999] == 1000 && Left[1000] == 0);

	// volume, and mixing with the sound of the console
	Msu.WriteIO(0x2006, 51);
	Msu.WriteIO(0x2007, 1);
	Int16 SrcLeft[4] = {1, 2, 3, 32767}, SrcRight[4] = {-1, -2, -3, -32768};
	Msu.MixStereo(SrcLeft, SrcRight, Left, Right, 4, 44100);
	CHECK(Left[0] == 201 && Left[3] == 32767 && Right[1] == -402 && Right[3] == -32768);

	Msu.Close();
	CHECK(_nOpen == 0);
}

static void _TestConsole()
{
	static SnesRom Rom;
	static SnesSystem Snes;
	std::vector<Uint8> Image(0x8000, 0);
	CMemFileIO File;

	memcpy(&Image[0], _Program, sizeof(_Program));
	memcpy(&Image[0x7FC0], "MSU-1 TEST           ", 21);
	Image[0x7FD5] = 0x20;
	Image[0x7FD7] = 5;
	Image[0x7FD9] = 1;
	Image[0x7FDC] = 0xFF;
	Image[0x7FDD] = 0xFF;
	Image[0x7FFC] = 0x00;
	Image[0x7FFD] = 0x80;
	File.Open(&Image[0], (Uint32)Image.size());
	CHECK(Rom.LoadRom(&File) == Emu::Rom::LOADERROR_NONE);

	SNCPUSetExecuteFunc(SNCPUExecute_C);
	SNSPCSetExecuteFunc(SNSPCExecute_C);
	Snes.SetMsu1FileOps(&_Ops);
	Snes.SetRom(&Rom);
	CHECK(Snes.OpenMsu1("dir.v1/game.sfc"));
	Snes.Reset();

	CSumMix Mix;
	_Frames(&Snes, 2, &Mix);
	CHECK(!memcmp(Snes.GetRAM() + 0x100, "S-MSU1", 6));
	CHECK(Snes.GetRAM()[0x106] == _Data[SEEK_POS] && Snes.GetRAM()[0x107] == _Data[SEEK_POS + 1]);
	CHECK(!memcmp(Snes.GetRAM() + 0x1000, &_Data[SEEK_POS + 2], DMA_BYTES));
	CHECK(Snes.GetMsu1()->IsPlaying());
	CHECK(Mix.m_nSamples == 2 * 533);

	// the state of the console, with and without the MSU-1's part
	std::vector<Uint8> State(Snes.GetStateSize());
	Snes.SaveState(&State[0], (Int32)State.size());
	Int32 nPlain = (Int32)(State.size() - Snes.GetMsu1()->GetStateSize());

	_Frames(&Snes, 6, &Mix);
	CHECK(!Snes.GetMsu1()->IsPlaying());
	// 3000 samples at 44100 Hz are 2177 at 32000 Hz
	CHECK(Mix.m_nLeft >= 2170 && Mix.m_nLeft <= 2178 && Mix.m_nRight == Mix.m_nLeft);
	CHECK(Mix.m_nSamples == 8 * 533);

	CHECK(Snes.IsStateSizeValid((Int32)State.size()));
	Snes.RestoreState(&State[0], (Int32)State.size());
	CHECK(Snes.GetMsu1()->IsPlaying());
	CHECK(Snes.IsStateSizeValid(nPlain));
	CHECK(!Snes.IsStateSizeValid(nPlain - 1));
	CHECK(!Snes.IsStateSizeValid((Int32)State.size() + 1));
	Snes.RestoreState(&State[0], nPlain);

	// the same game without the files
	_bFiles = FALSE;
	Snes.SetRom(&Rom);
	CHECK(!Snes.OpenMsu1("dir.v1/game.sfc"));
	Snes.Reset();
	CHECK(Snes.GetStateSize() == nPlain);
	CHECK(Snes.IsStateSizeValid((Int32)State.size()));
	_Frames(&Snes, 2, NULL);
	CHECK(memcmp(Snes.GetRAM() + 0x100, "S-MSU1", 6) != 0);
	Snes.RestoreState(&State[0], (Int32)State.size());
	CHECK(!memcmp(Snes.GetRAM() + 0x100, "S-MSU1", 6));
	_bFiles = TRUE;
	Snes.SetRom(NULL);
	CHECK(_nOpen == 0);
}

int main()
{
	_Data.resize(40000);
	for (size_t i = 0; i < _Data.size(); i++) _Data[i] = (Uint8)(i * 7 + (i >> 8) * 13 + 1);

	_Track.resize(8 + TRACK_FRAMES * 4);
	memcpy(&_Track[0], "MSU1", 4);
	_Track[4] = (Uint8)TRACK_LOOP;
	_Track[5] = (Uint8)(TRACK_LOOP >> 8);
	for (int i = 0; i < TRACK_FRAMES; i++)
	{
		const Int16 iLeft = 1000, iRight = -2000;
		memcpy(&_Track[8 + i * 4], &iLeft, 2);
		memcpy(&_Track[10 + i * 4], &iRight, 2);
	}

	_TestPlayer();
	_TestConsole();
	if (_nFailed) return 1;
	printf("MSU-1 data, DMA, playback, loop, resume and save states passed\n");
	return 0;
}
