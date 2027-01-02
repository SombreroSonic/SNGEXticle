//
// snheadless: runs a ROM without a window or audio device.
//
// Used for automated testing and benchmarking on any platform: runs a number
// of frames with optional scripted joypad input, and can print a hash of
// every frame, save screenshots (PPM) and save the audio (WAV).
//
//   snheadless <rom> [frames] [options]
//     --hash                 print a hash of every frame, and of all the audio at the end
//     --detmode              emulate in the deterministic mode (the game sees the envelope-only
//                            mixer), as the PSP build does
//     --shot N[,N...]        save frame N as <prefix>_N.ppm
//     --out <prefix>         output prefix for screenshots and audio (default "out")
//     --wav                  save the audio as <prefix>.wav
//     --input A-B:BUTTONS    hold buttons on pad 1 from frame A to frame B
//                            buttons: B Y s(elect) S(tart) U D L R A X l r
//     --rawcolors            pictures with the console's own colours, not those of a TV
//     --nodraw               do not render video (fastest; for CPU benchmarks)
//     --softreset N          press the console's reset button before frame N
//     --savestate N          save a state (in memory) before frame N
//     --loadstate N          load the saved state before frame N (frames from N on then repeat
//                            the frames from the save on, if the input is the same)
//
// Game Boy ROMs (.gb, or any file with a Game Boy header) run on the Game Boy core. For them only:
//     --serial               print what the game sends over the link cable
//     --regs                 print the cpu registers at the end
//     --sgb                  run on a Super Game Boy (colours and border)
//     --gbc                  run on a Game Boy Color
//     --peek ADDR,BYTES      print memory at the end (hexadecimal)
//     --time N               the time of day the cartridge's clock starts at (default 0)
//

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <vector>
#include "types.h"
#include "dataio.h"
#include "ziprom.h"
#include "rendersurface.h"
#include "mixbuffer.h"
#include "snes.h"
#include "snrom.h"
#include "emuoptions.h"
#include "snhackfile.h"
#include "gb.h"
#include "gbrom.h"
#include "snppucolor.h"
extern "C" {
#include "sncpu_c.h"
#include "snspc_c.h"
}

#define SAMPLE_RATE 32000

// collects (or just discards) the audio of each frame
class CHeadlessMixBuffer : public CMixBuffer
{
public:
	std::vector<Int16>	m_Samples;
	Int32				m_nFrameSamples;
	Bool				m_bKeep;
	Uint64				m_uHash;		// FNV-1a over every output sample (little-endian)

	CHeadlessMixBuffer() : m_nFrameSamples(0), m_bKeep(FALSE), m_uHash(1469598103934665603ULL) {}

	void HashSample(Int16 iSample)
	{
		m_uHash = (m_uHash ^ (Uint8)iSample) * 1099511628211ULL;
		m_uHash = (m_uHash ^ (Uint8)(iSample >> 8)) * 1099511628211ULL;
	}

	virtual void GetFormat(Uint32 *puSampleRate, Uint32 *pnSampleBits, Uint32 *pnChannels)
	{
		*puSampleRate = SAMPLE_RATE;
		*pnSampleBits = 16;
		*pnChannels   = 2;
	}

	virtual Int32 GetOutputSamples() {return m_nFrameSamples;}

	virtual void OutputSamplesMono(Int16 *pSamples, Int32 nSamples)
	{
		if (!m_bKeep) return;
		for (Int32 i = 0; i < nSamples; i++)
		{
			m_Samples.push_back(pSamples[i]);
			m_Samples.push_back(pSamples[i]);
		}
	}

	virtual void OutputSamplesStereo(Int16 *pLeft, Int16 *pRight, Int32 nSamples)
	{
		for (Int32 i = 0; i < nSamples; i++)
		{
			HashSample(pLeft[i]);
			HashSample(pRight[i]);
		}
		if (!m_bKeep) return;
		for (Int32 i = 0; i < nSamples; i++)
		{
			m_Samples.push_back(pLeft[i]);
			m_Samples.push_back(pRight[i]);
		}
	}
};

struct InputEventT
{
	int		iFirst, iLast;
	Uint16	uPad;
};

static Uint16 _ParseButtons(const char *pStr)
{
	Uint16 uPad = 0;
	for (; *pStr; pStr++)
	{
		switch (*pStr)
		{
		case 'B': uPad |= 0x8000; break;
		case 'Y': uPad |= 0x4000; break;
		case 's': uPad |= 0x2000; break;
		case 'S': uPad |= 0x1000; break;
		case 'U': uPad |= 0x0800; break;
		case 'D': uPad |= 0x0400; break;
		case 'L': uPad |= 0x0200; break;
		case 'R': uPad |= 0x0100; break;
		case 'A': uPad |= 0x0080; break;
		case 'X': uPad |= 0x0040; break;
		case 'l': uPad |= 0x0020; break;
		case 'r': uPad |= 0x0010; break;
		}
	}
	return uPad;
}

static void _Write32(FILE *pFile, Uint32 uValue)
{
	Uint8 b[4] = {(Uint8)uValue, (Uint8)(uValue >> 8), (Uint8)(uValue >> 16), (Uint8)(uValue >> 24)};
	fwrite(b, 1, 4, pFile);
}

static void _Write16(FILE *pFile, Uint16 uValue)
{
	Uint8 b[2] = {(Uint8)uValue, (Uint8)(uValue >> 8)};
	fwrite(b, 1, 2, pFile);
}

static void _WriteWav(const char *pFileName, const std::vector<Int16> &Samples)
{
	FILE *pFile = fopen(pFileName, "wb");
	Uint32 nBytes = (Uint32)Samples.size() * 2;
	if (!pFile) return;
	fwrite("RIFF", 1, 4, pFile); _Write32(pFile, 36 + nBytes);
	fwrite("WAVEfmt ", 1, 8, pFile); _Write32(pFile, 16); _Write16(pFile, 1); _Write16(pFile, 2);
	_Write32(pFile, SAMPLE_RATE); _Write32(pFile, SAMPLE_RATE * 4); _Write16(pFile, 4); _Write16(pFile, 16);
	fwrite("data", 1, 4, pFile); _Write32(pFile, nBytes);
	for (size_t i = 0; i < Samples.size(); i++) _Write16(pFile, (Uint16)Samples[i]);
	fclose(pFile);
}

static Uint8 *_LoadFile(const char *pFileName, Uint32 *pSize)
{
	FILE *pFile = fopen(pFileName, "rb");
	Uint8 *pData;
	long nBytes;
	if (!pFile) return NULL;
	if (fseek(pFile, 0, SEEK_END) != 0) { fclose(pFile); return NULL; }
	nBytes = ftell(pFile);
	if (nBytes < 0 || fseek(pFile, 0, SEEK_SET) != 0) { fclose(pFile); return NULL; }
	pData = (Uint8 *)malloc(nBytes > 0 ? (size_t)nBytes : 1);
	if (pData && nBytes > 0 && fread(pData, 1, (size_t)nBytes, pFile) != (size_t)nBytes)
	{
		free(pData);
		pData = NULL;
	}
	fclose(pFile);
	if (pData) *pSize = (Uint32)nBytes;
	return pData;
}

static void _PrintSerial(Uint8 uData)
{
	putchar(uData);
}

static double _Now()
{
	return (double)clock() / CLOCKS_PER_SEC;
}

int main(int argc, char **argv)
{
	const char *pRomFile;
	const char *pPrefix = "out";
	int nFrames = 600;
	Bool bHash = FALSE, bWav = FALSE, bDraw = TRUE;
	Emu::System::ModeE eMode = Emu::System::MODE_ACCURATENONDETERMINISTIC;
	std::vector<int> Shots, SoftResets;
	int iSaveFrame = -1, iLoadFrame = -1;
	std::vector<Uint8> State;
	std::vector<InputEventT> Inputs;
	Bool bSerial = FALSE, bRegs = FALSE, bRawColors = FALSE;
	GbModelE eModel = GBMODEL_GB;
	int iGbPalette = 0;
	const char *pHacks = NULL, *pHackFile = NULL;
	unsigned uPeekAddr = 0, uPeekBytes = 0;
	Uint32 uUnixTime = 0;
	int i, iArg = 2;

	if (argc < 2)
	{
		fprintf(stderr, "usage: snheadless <rom> [frames] [--hash] [--shot N,N..] [--out prefix] [--wav] [--input A-B:BUTTONS] [--nodraw] [--detmode] [--softreset N] [--savestate N] [--loadstate N] [--rawcolors] [--hacks LIST] [--hackfile FILE] [--sgb] [--serial] [--regs] [--peek ADDR,BYTES] [--time N]\n");
		return 1;
	}
	pRomFile = argv[1];
	if (argc > 2 && argv[2][0] != '-')
	{
		nFrames = atoi(argv[2]);
		iArg = 3;
	}

	for (i = iArg; i < argc; i++)
	{
		if (!strcmp(argv[i], "--hash")) bHash = TRUE;
		else if (!strcmp(argv[i], "--wav")) bWav = TRUE;
		else if (!strcmp(argv[i], "--nodraw")) bDraw = FALSE;
		else if (!strcmp(argv[i], "--detmode")) eMode = Emu::System::MODE_ACCURATEDETERMINISTIC;
		else if (!strcmp(argv[i], "--serial")) bSerial = TRUE;
		else if (!strcmp(argv[i], "--regs")) bRegs = TRUE;
		else if (!strcmp(argv[i], "--rawcolors")) bRawColors = TRUE;
		else if (!strcmp(argv[i], "--sgb")) eModel = GBMODEL_SGB;
		else if (!strcmp(argv[i], "--gbc")) eModel = GBMODEL_GBC;
		else if (!strcmp(argv[i], "--hacks") && i + 1 < argc) pHacks = argv[++i];
		else if (!strcmp(argv[i], "--hackfile") && i + 1 < argc) pHackFile = argv[++i];
		else if (!strcmp(argv[i], "--gbpalette") && i + 1 < argc) iGbPalette = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--peek") && i + 1 < argc)
		{
			if (sscanf(argv[++i], "%x,%x", &uPeekAddr, &uPeekBytes) != 2)
			{
				fprintf(stderr, "bad --peek '%s' (expected ADDR,BYTES)\n", argv[i]);
				return 1;
			}
		}
		else if (!strcmp(argv[i], "--time") && i + 1 < argc) uUnixTime = (Uint32)strtoul(argv[++i], NULL, 10);
		else if (!strcmp(argv[i], "--out") && i + 1 < argc) pPrefix = argv[++i];
		else if (!strcmp(argv[i], "--softreset") && i + 1 < argc) SoftResets.push_back(atoi(argv[++i]));
		else if (!strcmp(argv[i], "--savestate") && i + 1 < argc) iSaveFrame = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--loadstate") && i + 1 < argc) iLoadFrame = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--shot") && i + 1 < argc)
		{
			const char *p = argv[++i];
			while (*p)
			{
				int iShot = atoi(p);
				if (iShot >= 0) Shots.push_back(iShot);
				p = strchr(p, ',');
				if (!p) break;
				p++;
			}
		}
		else if (!strcmp(argv[i], "--input") && i + 1 < argc)
		{
			const char *p = argv[++i];
			const char *pColon = strchr(p, ':');
			const char *pDash = strchr(p, '-');
			InputEventT Event;
			if (!pColon)
			{
				fprintf(stderr, "bad --input '%s' (expected A-B:BUTTONS)\n", p);
				return 1;
			}
			Event.iFirst = atoi(p);
			Event.iLast  = (pDash && pDash < pColon) ? atoi(pDash + 1) : Event.iFirst;
			if (Event.iFirst < 0 || Event.iLast < Event.iFirst)
			{
				fprintf(stderr, "bad --input range '%s'\n", p);
				return 1;
			}
			Event.uPad   = _ParseButtons(pColon + 1);
			Inputs.push_back(Event);
		}
		else
		{
			fprintf(stderr, "unknown option '%s'\n", argv[i]);
			return 1;
		}
	}

	Uint32 nRomBytes = 0;
	Uint8 *pRomData = _LoadFile(pRomFile, &nRomBytes);
	if (!pRomData)
	{
		fprintf(stderr, "cannot read '%s'\n", pRomFile);
		return 1;
	}

	const char *pRomName = pRomFile;
	Char ZipEntryName[256];
	ZipEntryName[0] = '\0';
	if (ZipIsFileName(pRomFile) || ZipIsArchive(pRomData, nRomBytes))
	{
		static const Char * const kRomExts[] = {"sfc", "smc", "swc", "fig", "bin", "gb", "gbc", "sgb", NULL};
		Uint8 *pExtracted = NULL;
		Uint32 nExtracted = 0;
		const Char *pError = "invalid ZIP archive";
		if (!ZipExtractRom(pRomData, nRomBytes, kRomExts, 32 * 1024 * 1024,
			&pExtracted, &nExtracted, ZipEntryName, sizeof(ZipEntryName), &pError))
		{
			fprintf(stderr, "'%s': %s\n", pRomFile, pError);
			free(pRomData);
			return 1;
		}
		free(pRomData);
		pRomData = pExtracted;
		nRomBytes = nExtracted;
		pRomName = ZipEntryName;
	}

	// the system and rom objects are large; keep them off the stack
	static SnesRom Rom;
	static SnesSystem Snes;
	static GbRom CartRom;
	static GbSystem Gb;
	Bool bGb = GbRom::IsGbFileName(pRomName) || GbRom::IsGbRom(pRomData, nRomBytes);
	Emu::System *pSystem = bGb ? (Emu::System *)&Gb : (Emu::System *)&Snes;
	Emu::Rom *pRom = bGb ? (Emu::Rom *)&CartRom : (Emu::Rom *)&Rom;
	static CRenderSurface Surface;
	static CHeadlessMixBuffer MixBuffer;
	static SNPPUColorCalibT ColorCalib = {0.9f, 15.0f, 0.2f};

	CMemFileIO FileIO;
	FileIO.Open(pRomData, nRomBytes);
	if (pRom->LoadRom(&FileIO) != Emu::Rom::LOADERROR_NONE)
	{
		fprintf(stderr, "'%s' is not a valid %s rom\n", pRomFile, bGb ? "Game Boy" : "SNES");
		free(pRomData);
		return 1;
	}

	SNCPUSetExecuteFunc(SNCPUExecute_C);
	SNSPCSetExecuteFunc(SNSPCExecute_C);
	SNPPUColorCalibrate(&ColorCalib);
	if (bRawColors)
	{
		// the console's 5 bits of each component, times 8: for comparing with other pictures
		static Uint32 Colors[0x8000];
		for (Uint32 uColor = 0; uColor < 0x8000; uColor++)
		{
			Colors[uColor] = ((uColor & 0x1F) << 3) | ((uColor & 0x3E0) << 6) | ((uColor & 0x7C00) << 9);
		}
		SNPPUColorSetColors(Colors, 0x8000);
	}

	pSystem->SetRom(pRom);
	if (pHacks)
	{
		Int32 iPage = !bGb ? EMUOPTIONPAGE_SNES : (eModel == GBMODEL_GBC) ? EMUOPTIONPAGE_GBC : EMUOPTIONPAGE_GB;
		Uint32 uHacks;
		if (!EmuOptionParse(iPage, pHacks, &uHacks))
		{
			fprintf(stderr, "bad --hacks '%s'. Known names, separated by commas: all none", pHacks);
			for (i = 0; i < EmuOptionGetNum(); i++) if (EmuOptionGet(i)->uPage == iPage) fprintf(stderr, " %s", EmuOptionGet(i)->pArg);
			fprintf(stderr, "\n");
			free(pRomData);
			return 1;
		}
		if (bGb) Gb.SetHacks(uHacks); else Snes.SetHacks(uHacks);
	}
	if (pHackFile && !bGb && (Snes.GetHacks() & (SNESHACK_PATCHES | SNESHACK_PATCHESALL)))
	{
		static SNHackFile HackFile;
		Uint32 nHackBytes = 0;
		Uint8 *pText = _LoadFile(pHackFile, &nHackBytes);
		HackFile.Load((const Char *)pText, nHackBytes, Rom.GetData(), Rom.GetBytes());
		HackFile.Apply(Rom.GetData(), (Snes.GetHacks() & SNESHACK_PATCHESALL) ? SNHACKFILE_ALL : SNHACKFILE_SAFE);
		printf("hack file: %d wait loops, %d other patches, %d do not fit\n", HackFile.GetMarkers(), HackFile.GetOthers(), HackFile.GetRejected());
		free(pText);
	}
	if (!bGb && Snes.OpenMsu1(pRomFile, ZipEntryName)) printf("msu1: active\n");
	Gb.SetUnixTime(uUnixTime);		// repeatable runs
	if (bSerial) Gb.SetSerialFunc(_PrintSerial);
	Gb.SetModel(eModel);
	Gb.SetShades(GbSystem::GetShadeColors(iGbPalette));
	pSystem->Reset();
	printf("title: %.21s\n", pRom->GetRomTitle() ? pRom->GetRomTitle() : "?");

	Surface.Alloc(256, 240, PixelFormatGetByEnum(PIXELFORMAT_BGRA8));
	MixBuffer.m_bKeep = bWav;

	Emu::SysInputT Input;
	double fStart = _Now();
	Uint32 uSampleFrac = 0;
	Uint32 uFrameRate = (!bGb && Rom.m_eVideoType == SNROM_VIDEO_PAL) ? 50 : 60;
	Uint32 uFrameSamples = SAMPLE_RATE;

	if (bGb)
	{
		// 59.73 Hz: seconds and frames in clocks
		uFrameRate    = 4194304;
		uFrameSamples = SAMPLE_RATE * 70224u;
	}

	for (int iFrame = 0; iFrame < nFrames; iFrame++)
	{
		size_t e;
		Bool bShot = FALSE;

		Input.uPad[0] = 0;
		for (e = 0; e < Inputs.size(); e++)
		{
			if (iFrame >= Inputs[e].iFirst && iFrame <= Inputs[e].iLast) Input.uPad[0] |= Inputs[e].uPad;
		}
		for (e = 1; e < EMUSYS_DEVICE_NUM; e++) Input.uPad[e] = EMUSYS_DEVICE_DISCONNECTED;

		// samples for this frame, spreading the remainder evenly
		uSampleFrac += uFrameSamples;
		MixBuffer.m_nFrameSamples = uSampleFrac / uFrameRate;
		uSampleFrac %= uFrameRate;

		for (e = 0; e < SoftResets.size(); e++) if (SoftResets[e] == iFrame) pSystem->SoftReset();
		if (iFrame == iSaveFrame)
		{
			State.assign(pSystem->GetStateSize(), 0);
			pSystem->SaveState(&State[0], (Int32)State.size());
		}
		if (iFrame == iLoadFrame && !State.empty()) pSystem->RestoreState(&State[0], (Int32)State.size());
		pSystem->ExecuteFrame(&Input, bDraw ? &Surface : NULL, &MixBuffer, eMode);

		for (e = 0; e < Shots.size(); e++) if (Shots[e] == iFrame) bShot = TRUE;

		if (bDraw && (bHash || bShot))
		{
			Surface.Lock();
			if (bHash)
			{
				Uint64 uHash = 1469598103934665603ULL;
				for (int y = 0; y < 224; y++)
				{
					const Uint8 *pLine = Surface.GetLinePtr(y);
					for (int x = 0; x < 256 * 4; x++) uHash = (uHash ^ pLine[x]) * 1099511628211ULL;
				}
				printf("frame %d %016llx\n", iFrame, (unsigned long long)uHash);
			}
			if (bShot)
			{
				char FileName[1024];
				snprintf(FileName, sizeof(FileName), "%s_%05d.ppm", pPrefix, iFrame);
				FILE *pFile = fopen(FileName, "wb");
				if (pFile)
				{
					fprintf(pFile, "P6 256 224 255\n");
					for (int y = 0; y < 224; y++)
					{
						const Uint8 *pLine = Surface.GetLinePtr(y);
						for (int x = 0; x < 256; x++)
						{
							Uint8 rgb[3] = {pLine[x * 4 + 2], pLine[x * 4 + 1], pLine[x * 4 + 0]};
							fwrite(rgb, 1, 3, pFile);
						}
					}
					fclose(pFile);
				}
			}
			Surface.Unlock();
		}
	}

	double fSeconds = _Now() - fStart;
	if (bHash) printf("audio %016llx\n", (unsigned long long)MixBuffer.m_uHash);
	printf("%d frames in %.3fs = %.1f fps\n", nFrames, fSeconds, fSeconds > 0 ? nFrames / fSeconds : 0.0);

	if (bGb && bRegs)
	{
		const GbCpuRegsT *pRegs = Gb.GetCpuRegs();
		printf("regs A=%02X F=%02X B=%02X C=%02X D=%02X E=%02X H=%02X L=%02X SP=%04X PC=%04X\n", pRegs->A, pRegs->F,
			pRegs->B, pRegs->C, pRegs->D, pRegs->E, pRegs->H, pRegs->L, pRegs->SP, pRegs->PC);
	}
	if (bGb && uPeekBytes)
	{
		for (unsigned u = 0; u < uPeekBytes; u++) printf("%02X ", Gb.Peek(uPeekAddr + u));
		printf("\n");
	}

	if (bWav)
	{
		char FileName[1024];
		snprintf(FileName, sizeof(FileName), "%s.wav", pPrefix);
		_WriteWav(FileName, MixBuffer.m_Samples);
	}

	free(pRomData);
	return 0;
}
