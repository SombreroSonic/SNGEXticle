//
// SNGEXticle SDL2 frontend (Linux, macOS, Windows, ...)
//
//   sngexticle <rom> [--scale N] [--fullscreen] [--mute] [--sgb]
//
// Keyboard:
//   Arrows        D-pad              Z / X       B / A
//   A / S         Y / X              Q / W       L / R
//   Enter         Start              RShift      Select
//   Tab (hold)    Fast forward       P           Pause
//   F1            Reset              F2          Save state
//   F4            Load state         Esc         Quit
// The first game controller is also mapped to pad 1.
//
// Game Boy ROMs run too: A and X are the console's A button, B and Y its B button. Colour games run on
// a Game Boy Color, others on a Game Boy. --gb, --gbc and --sgb choose the console instead; the last is
// a Super Game Boy, with the colours and the border the game has for it.
//
// Battery RAM is loaded from and saved to "<rom name>.srm" (Game Boy: ".sav") next to the ROM.
//

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#include <SDL.h>
#include "types.h"
#include "dataio.h"
#include "ziprom.h"
#include "rendersurface.h"
#include "mixbuffer.h"
#include "snes.h"
#include "snrom.h"
#include "snppucolor.h"
#include "gb.h"
#include "gbrom.h"
extern "C" {
#include "sncpu_c.h"
#include "snspc_c.h"
}

#define SAMPLE_RATE		32000
#define SCREEN_WIDTH	256
#define SCREEN_HEIGHT	224

// SNES joypad bits
#define PAD_B		0x8000
#define PAD_Y		0x4000
#define PAD_SELECT	0x2000
#define PAD_START	0x1000
#define PAD_UP		0x0800
#define PAD_DOWN	0x0400
#define PAD_LEFT	0x0200
#define PAD_RIGHT	0x0100
#define PAD_A		0x0080
#define PAD_X		0x0040
#define PAD_L		0x0020
#define PAD_R		0x0010

// gathers one frame of interleaved stereo samples for SDL
class CSdlMixBuffer : public CMixBuffer
{
public:
	std::vector<Int16>	m_Samples;
	Int32				m_nFrameSamples;

	CSdlMixBuffer() : m_nFrameSamples(0) {}

	virtual void GetFormat(Uint32 *puSampleRate, Uint32 *pnSampleBits, Uint32 *pnChannels)
	{
		*puSampleRate = SAMPLE_RATE;
		*pnSampleBits = 16;
		*pnChannels   = 2;
	}

	virtual Int32 GetOutputSamples() {return m_nFrameSamples;}

	virtual void OutputSamplesMono(Int16 *pSamples, Int32 nSamples)
	{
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
			m_Samples.push_back(pLeft[i]);
			m_Samples.push_back(pRight[i]);
		}
	}
};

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

static Bool _SaveFile(const std::string &FileName, const void *pData, Uint32 nBytes)
{
	FILE *pFile = fopen(FileName.c_str(), "wb");
	Bool bOk;
	if (!pFile) return FALSE;
	bOk = fwrite(pData, 1, nBytes, pFile) == nBytes;
	if (fclose(pFile) != 0) bOk = FALSE;
	return bOk;
}

static std::string _ReplaceExtension(const char *pFileName, const char *pExt)
{
	std::string Name(pFileName);
	size_t uDot = Name.find_last_of('.');
	size_t uSlash = Name.find_last_of("/\\");
	if (uDot != std::string::npos && (uSlash == std::string::npos || uDot > uSlash)) Name.erase(uDot);
	return Name + pExt;
}

static Uint16 _ReadKeyboard()
{
	const Uint8 *pKeys = SDL_GetKeyboardState(NULL);
	Uint16 uPad = 0;
	if (pKeys[SDL_SCANCODE_UP])     uPad |= PAD_UP;
	if (pKeys[SDL_SCANCODE_DOWN])   uPad |= PAD_DOWN;
	if (pKeys[SDL_SCANCODE_LEFT])   uPad |= PAD_LEFT;
	if (pKeys[SDL_SCANCODE_RIGHT])  uPad |= PAD_RIGHT;
	if (pKeys[SDL_SCANCODE_Z])      uPad |= PAD_B;
	if (pKeys[SDL_SCANCODE_X])      uPad |= PAD_A;
	if (pKeys[SDL_SCANCODE_A])      uPad |= PAD_Y;
	if (pKeys[SDL_SCANCODE_S])      uPad |= PAD_X;
	if (pKeys[SDL_SCANCODE_Q])      uPad |= PAD_L;
	if (pKeys[SDL_SCANCODE_W])      uPad |= PAD_R;
	if (pKeys[SDL_SCANCODE_RETURN]) uPad |= PAD_START;
	if (pKeys[SDL_SCANCODE_RSHIFT]) uPad |= PAD_SELECT;
	return uPad;
}

static Uint16 _ReadController(SDL_GameController *pController)
{
	const Sint16 iDead = 12000;
	Uint16 uPad = 0;
	Sint16 iX, iY;

	if (!pController) return 0;

	if (SDL_GameControllerGetButton(pController, SDL_CONTROLLER_BUTTON_DPAD_UP))    uPad |= PAD_UP;
	if (SDL_GameControllerGetButton(pController, SDL_CONTROLLER_BUTTON_DPAD_DOWN))  uPad |= PAD_DOWN;
	if (SDL_GameControllerGetButton(pController, SDL_CONTROLLER_BUTTON_DPAD_LEFT))  uPad |= PAD_LEFT;
	if (SDL_GameControllerGetButton(pController, SDL_CONTROLLER_BUTTON_DPAD_RIGHT)) uPad |= PAD_RIGHT;
	// positional mapping: SNES layout matches the Xbox/SDL layout rotated (B bottom, A right)
	if (SDL_GameControllerGetButton(pController, SDL_CONTROLLER_BUTTON_A))          uPad |= PAD_B;
	if (SDL_GameControllerGetButton(pController, SDL_CONTROLLER_BUTTON_B))          uPad |= PAD_A;
	if (SDL_GameControllerGetButton(pController, SDL_CONTROLLER_BUTTON_X))          uPad |= PAD_Y;
	if (SDL_GameControllerGetButton(pController, SDL_CONTROLLER_BUTTON_Y))          uPad |= PAD_X;
	if (SDL_GameControllerGetButton(pController, SDL_CONTROLLER_BUTTON_LEFTSHOULDER))  uPad |= PAD_L;
	if (SDL_GameControllerGetButton(pController, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER)) uPad |= PAD_R;
	if (SDL_GameControllerGetButton(pController, SDL_CONTROLLER_BUTTON_START))      uPad |= PAD_START;
	if (SDL_GameControllerGetButton(pController, SDL_CONTROLLER_BUTTON_BACK))       uPad |= PAD_SELECT;

	iX = SDL_GameControllerGetAxis(pController, SDL_CONTROLLER_AXIS_LEFTX);
	iY = SDL_GameControllerGetAxis(pController, SDL_CONTROLLER_AXIS_LEFTY);
	if (iX < -iDead) uPad |= PAD_LEFT;
	if (iX >  iDead) uPad |= PAD_RIGHT;
	if (iY < -iDead) uPad |= PAD_UP;
	if (iY >  iDead) uPad |= PAD_DOWN;
	return uPad;
}

int main(int argc, char **argv)
{
	const char *pRomFile = NULL;
	int iScale = 3;
	Bool bFullscreen = FALSE, bMute = FALSE, bModel = FALSE;
	GbModelE eModel = GBMODEL_GB;
	int i;

	for (i = 1; i < argc; i++)
	{
		if (!strcmp(argv[i], "--scale") && i + 1 < argc) iScale = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--fullscreen")) bFullscreen = TRUE;
		else if (!strcmp(argv[i], "--mute")) bMute = TRUE;
		else if (!strcmp(argv[i], "--gb"))  {eModel = GBMODEL_GB;  bModel = TRUE;}
		else if (!strcmp(argv[i], "--sgb")) {eModel = GBMODEL_SGB; bModel = TRUE;}
		else if (!strcmp(argv[i], "--gbc")) {eModel = GBMODEL_GBC; bModel = TRUE;}
		else if (argv[i][0] != '-') pRomFile = argv[i];
		else
		{
			fprintf(stderr, "unknown option '%s'\n", argv[i]);
			return 1;
		}
	}
	if (!pRomFile)
	{
		fprintf(stderr, "usage: sngexticle <rom> [--scale N] [--fullscreen] [--mute] [--gb | --sgb | --gbc]\n");
		return 1;
	}
	if (iScale < 1) iScale = 1;
	if (iScale > 16) iScale = 16;

	//
	// load the rom
	//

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

	static SnesRom Rom;
	static SnesSystem Snes;
	static GbRom CartRom;
	static GbSystem Gb;
	static CRenderSurface Surface;
	static CSdlMixBuffer MixBuffer;
	static SNPPUColorCalibT ColorCalib = {0.9f, 15.0f, 0.2f};

	CMemFileIO FileIO;
	FileIO.Open(pRomData, nRomBytes);
	const Bool bGb = GbRom::IsGbFileName(pRomName) || GbRom::IsGbRom(pRomData, nRomBytes);
	Emu::Rom *pRom = bGb ? (Emu::Rom *)&CartRom : (Emu::Rom *)&Rom;
	Emu::System *pSystem = bGb ? (Emu::System *)&Gb : (Emu::System *)&Snes;
	if (pRom->LoadRom(&FileIO) != Emu::Rom::LOADERROR_NONE)
	{
		fprintf(stderr, "'%s' is not a valid %s rom\n", pRomFile, bGb ? "Game Boy" : "SNES");
		free(pRomData);
		return 1;
	}

	SNCPUSetExecuteFunc(SNCPUExecute_C);
	SNSPCSetExecuteFunc(SNSPCExecute_C);
	SNPPUColorCalibrate(&ColorCalib);

	pSystem->SetRom(pRom);
	if (!bGb && Snes.OpenMsu1(pRomFile, ZipEntryName)) printf("msu1: active\n");
	if (bGb)
	{
		// colour games run on a Color unless told otherwise. Some refuse to run on anything else
		if (CartRom.IsColorOnly() || (!bModel && CartRom.IsColorGame())) eModel = GBMODEL_GBC;
		if (!Gb.SetModel(eModel))
		{
			fprintf(stderr, "out of memory\n");
			free(pRomData);
			return 1;
		}
		Gb.SetLcdColors(TRUE);
	}
	pSystem->Reset();

	// battery ram
	std::string SramFile  = _ReplaceExtension(pRomFile, bGb ? ".sav" : ".srm");
	std::string StateFile = _ReplaceExtension(pRomFile, !bGb ? ".sst" : Gb.IsSgb() ? ".sgs" : Gb.IsCgb() ? ".gcs" : ".gst");
	Int32 nSramBytes = pSystem->GetSRAMBytes();
	std::vector<Uint8> SavedSram;
	if (nSramBytes > 0)
	{
		Uint32 nFileBytes = 0;
		Uint8 *pSram = _LoadFile(SramFile.c_str(), &nFileBytes);
		if (pSram)
		{
			memcpy(pSystem->GetSRAMData(), pSram, (nFileBytes < (Uint32)nSramBytes) ? nFileBytes : nSramBytes);
			free(pSram);
			if (bGb) Gb.LoadSRAM();		// the cartridge's clock
		}
		SavedSram.assign(pSystem->GetSRAMData(), pSystem->GetSRAMData() + nSramBytes);
	}

	//
	// SDL setup
	//

	if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER) != 0)
	{
		fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
		free(pRomData);
		return 1;
	}

	char Title[64];
	snprintf(Title, sizeof(Title), "SNGEXticle - %.21s", pRom->GetRomTitle() ? pRom->GetRomTitle() : "");

	// the part of the output to show: the Game Boy's picture is in the middle. All of it is shown
	// once a game has sent its Super Game Boy border
	const SDL_Rect GbView = {GB_FRAME_X, GB_FRAME_Y, GB_SCREEN_WIDTH, GB_SCREEN_HEIGHT};
	const SDL_Rect FullView = {0, 0, SCREEN_WIDTH, SCREEN_HEIGHT};
	SDL_Rect View = bGb ? GbView : FullView;
	const SDL_Rect WindowView = Gb.IsSgb() ? FullView : View;
	const int iWindowScale = (bGb && !Gb.IsSgb()) ? iScale * 3 / 2 : iScale;

	SDL_Window *pWindow = SDL_CreateWindow(Title, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
		WindowView.w * iWindowScale, WindowView.h * iWindowScale,
		SDL_WINDOW_RESIZABLE | (bFullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0));
	if (!pWindow)
	{
		fprintf(stderr, "SDL_CreateWindow failed: %s\n", SDL_GetError());
		SDL_Quit();
		free(pRomData);
		return 1;
	}
	SDL_Renderer *pRenderer = SDL_CreateRenderer(pWindow, -1, SDL_RENDERER_ACCELERATED);
	if (!pRenderer) pRenderer = SDL_CreateRenderer(pWindow, -1, 0);
	if (!pRenderer)
	{
		fprintf(stderr, "SDL_CreateRenderer failed: %s\n", SDL_GetError());
		SDL_DestroyWindow(pWindow); SDL_Quit(); free(pRomData); return 1;
	}
	SDL_RenderSetLogicalSize(pRenderer, View.w, View.h);
	// the emulator writes B,G,R,A bytes: ARGB8888 on a little-endian cpu
	SDL_Texture *pTexture = SDL_CreateTexture(pRenderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, SCREEN_WIDTH, SCREEN_HEIGHT);
	if (!pTexture)
	{
		fprintf(stderr, "SDL_CreateTexture failed: %s\n", SDL_GetError());
		SDL_DestroyRenderer(pRenderer); SDL_DestroyWindow(pWindow); SDL_Quit(); free(pRomData); return 1;
	}

	Surface.Alloc(SCREEN_WIDTH, 240, PixelFormatGetByEnum(PIXELFORMAT_BGRA8));

	SDL_AudioDeviceID uAudio = 0;
	if (!bMute)
	{
		SDL_AudioSpec Want, Have;
		SDL_zero(Want);
		Want.freq     = SAMPLE_RATE;
		Want.format   = AUDIO_S16SYS;
		Want.channels = 2;
		Want.samples  = 512;
		if (SDL_InitSubSystem(SDL_INIT_AUDIO) == 0)
			uAudio = SDL_OpenAudioDevice(NULL, 0, &Want, &Have, 0);
		if (!uAudio) fprintf(stderr, "no audio: %s\n", SDL_GetError());
	}

	SDL_GameController *pController = NULL;

	//
	// main loop: frames are paced by the clock; audio is kept near a small
	// queue depth by producing two samples more or less per frame as needed
	//

	const double fFrameRate = bGb ? GB_FRAMERATE : (Rom.m_eVideoType == SNROM_VIDEO_PAL) ? 50.007 : 60.099;
	const Uint32 uTargetQueue = SAMPLE_RATE / 15 * 4;	// ~66ms of stereo 16-bit audio, in bytes
	const double fTicksPerFrame = (double)SDL_GetPerformanceFrequency() / fFrameRate;
	double fNextFrame = (double)SDL_GetPerformanceCounter();
	double fSampleFrac = 0.0;
	Bool bQuit = FALSE, bPaused = FALSE, bFast = FALSE;
	Bool bPrimeAudio = TRUE;
	Uint32 uFrames = 0;

	while (!bQuit)
	{
		SDL_Event Event;
		while (SDL_PollEvent(&Event))
		{
			switch (Event.type)
			{
			case SDL_QUIT:
				bQuit = TRUE;
				break;
			case SDL_CONTROLLERDEVICEADDED:
				if (!pController) pController = SDL_GameControllerOpen(Event.cdevice.which);
				break;
			case SDL_CONTROLLERDEVICEREMOVED:
				if (pController && Event.cdevice.which == SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(pController)))
				{
					SDL_GameControllerClose(pController);
					pController = NULL;
				}
				break;
			case SDL_KEYDOWN:
				if (Event.key.repeat) break;
				switch (Event.key.keysym.scancode)
				{
				case SDL_SCANCODE_ESCAPE: bQuit = TRUE; break;
				case SDL_SCANCODE_P:      bPaused = !bPaused; bPrimeAudio = TRUE; break;
				case SDL_SCANCODE_F1:     pSystem->SoftReset(); bPrimeAudio = TRUE; break;
				case SDL_SCANCODE_F2:
					{
						Int32 nStateSize = pSystem->GetStateSize();
						if (nStateSize > 0)
						{
							std::vector<Uint8> State((size_t)nStateSize);
							pSystem->SaveState(&State[0], nStateSize);
							printf(_SaveFile(StateFile, &State[0], (Uint32)State.size()) ? "state saved\n" : "cannot save state\n");
						}
					}
					break;
				case SDL_SCANCODE_F4:
					{
						Uint32 nBytes = 0;
						Uint8 *pState = _LoadFile(StateFile.c_str(), &nBytes);
						if (pState && (bGb ? Gb.IsStateSizeValid((Int32)nBytes) : Snes.IsStateSizeValid((Int32)nBytes)))
						{
							pSystem->RestoreState(pState, (Int32)nBytes);
							bPrimeAudio = TRUE;
							printf("state loaded\n");
						}
						free(pState);
					}
					break;
				default:
					break;
				}
				break;
			}
		}

		Bool wasFast = bFast;
		bFast = SDL_GetKeyboardState(NULL)[SDL_SCANCODE_TAB] != 0;
		if (uAudio && (bFast != wasFast || bPrimeAudio))
		{
			SDL_PauseAudioDevice(uAudio, 1);
			SDL_ClearQueuedAudio(uAudio);
			bPrimeAudio = FALSE;
		}

		if (bPaused)
		{
			SDL_Delay(16);
			fNextFrame = (double)SDL_GetPerformanceCounter();
			continue;
		}

		// input
		Emu::SysInputT Input;
		Input.uPad[0] = _ReadKeyboard() | _ReadController(pController);
		for (i = 1; i < EMUSYS_DEVICE_NUM; i++) Input.uPad[i] = EMUSYS_DEVICE_DISCONNECTED;

		// audio for this frame, nudged towards the target queue depth
		fSampleFrac += SAMPLE_RATE / fFrameRate;
		Int32 nSamples = (Int32)fSampleFrac;
		fSampleFrac -= nSamples;
		if (uAudio && !bFast)
		{
			Uint32 uQueued = SDL_GetQueuedAudioSize(uAudio);
			if (!uQueued) SDL_PauseAudioDevice(uAudio, 1);
			if (uQueued < uTargetQueue / 2) nSamples += 2;
			else if (uQueued > uTargetQueue * 2) nSamples -= 2;
		}
		MixBuffer.m_nFrameSamples = nSamples;
		MixBuffer.m_Samples.clear();

		pSystem->ExecuteFrame(&Input, &Surface, &MixBuffer, Emu::System::MODE_ACCURATENONDETERMINISTIC);
		uFrames++;

		if (uAudio && !bFast && !MixBuffer.m_Samples.empty())
		{
			if (SDL_QueueAudio(uAudio, &MixBuffer.m_Samples[0], (Uint32)(MixBuffer.m_Samples.size() * sizeof(Int16))) != 0)
			{
				fprintf(stderr, "audio queue failed: %s\n", SDL_GetError());
				SDL_CloseAudioDevice(uAudio);
				uAudio = 0;
			}
			else if (SDL_GetAudioDeviceStatus(uAudio) == SDL_AUDIO_PAUSED && SDL_GetQueuedAudioSize(uAudio) >= uTargetQueue / 2)
				SDL_PauseAudioDevice(uAudio, 0);
		}

		// present (every frame, or every 8th when fast forwarding)
		if (!bFast || (uFrames & 7) == 0)
		{
			void *pPixels;
			int iPitch;
			Surface.Lock();
			if (SDL_LockTexture(pTexture, NULL, &pPixels, &iPitch) == 0)
			{
				for (int y = 0; y < SCREEN_HEIGHT; y++)
				{
					memcpy((Uint8 *)pPixels + y * iPitch, Surface.GetLinePtr(y), SCREEN_WIDTH * 4);
				}
				SDL_UnlockTexture(pTexture);
			}
			Surface.Unlock();
			const SDL_Rect NewView = (bGb && !Gb.HasSgbBorder() && !Gb.IsSnesPicture()) ? GbView : FullView;
			if (NewView.w != View.w)
			{
				View = NewView;
				SDL_RenderSetLogicalSize(pRenderer, View.w, View.h);
			}
			SDL_RenderClear(pRenderer);
			SDL_RenderCopy(pRenderer, pTexture, &View, NULL);
			SDL_RenderPresent(pRenderer);
		}

		// pace to the console's frame rate
		if (!bFast)
		{
			fNextFrame += fTicksPerFrame;
			double fNow = (double)SDL_GetPerformanceCounter();
			if (fNextFrame > fNow)
			{
				Uint32 uMs = (Uint32)((fNextFrame - fNow) * 1000.0 / SDL_GetPerformanceFrequency());
				if (uMs > 0) SDL_Delay(uMs);
			} else
			if (fNow - fNextFrame > fTicksPerFrame * 8)
			{
				// too far behind (e.g. the window was dragged): resynchronise
				fNextFrame = fNow;
			}
		} else
		{
			fNextFrame = (double)SDL_GetPerformanceCounter();
		}

		// write battery ram when the game changes it (checked about once a second)
		if (nSramBytes > 0 && (uFrames % 60) == 0 && memcmp(&SavedSram[0], pSystem->GetSRAMData(), nSramBytes) != 0)
		{
			// Keep the last successful snapshot so a failed save is retried.
			if (_SaveFile(SramFile, pSystem->GetSRAMData(), nSramBytes))
				SavedSram.assign(pSystem->GetSRAMData(), pSystem->GetSRAMData() + nSramBytes);
			else
				fprintf(stderr, "cannot save %s, will retry\n", SramFile.c_str());
		}
	}

	if (nSramBytes > 0 && memcmp(&SavedSram[0], pSystem->GetSRAMData(), nSramBytes) != 0)
	{
		if (!_SaveFile(SramFile, pSystem->GetSRAMData(), nSramBytes))
			fprintf(stderr, "cannot save %s on exit\n", SramFile.c_str());
	}

	if (pController) SDL_GameControllerClose(pController);
	if (uAudio) SDL_CloseAudioDevice(uAudio);
	SDL_DestroyTexture(pTexture);
	SDL_DestroyRenderer(pRenderer);
	SDL_DestroyWindow(pWindow);
	SDL_Quit();
	free(pRomData);
	return 0;
}
