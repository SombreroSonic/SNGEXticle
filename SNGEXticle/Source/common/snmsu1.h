#ifndef _SNMSU1_H
#define _SNMSU1_H

#include <string>
#include "types.h"
#include "mixbuffer.h"

//
// MSU-1 (Media Streaming Unit, revision 2) enhancement chip.
//
// Maps registers $2000-$2007 in banks $00-$3F and $80-$BF:
//   $2000 R: status (bit 5 repeat, bit 4 playing, bit 3 track error, bits 2-0 rev = 2)
//   $2000-2003 W: 32-bit data seek offset in <base>.msu (committed on $2003 write)
//   $2001 R: data byte stream from <base>.msu (auto-increments offset)
//   $2002-2007 R: ASCII identification "S-MSU1"
//   $2004-2005 W: 16-bit audio track number <base>-<N>.pcm (committed on $2005 write)
//   $2006 W: audio volume (0x00..0xFF)
//   $2007 W: audio control (bit 0 play, bit 1 repeat, bit 2 resume on stop)
//
// Streams data and 44.1 kHz 16-bit stereo PCM from disk through small caches so
// large MSU-1 packs work within console memory limits (PSP / PS2).
//

#define SNMSU1_DATA_CACHE_BYTES		8192
#define SNMSU1_AUDIO_CACHE_FRAMES	4096	// 16 KB (4096 stereo 16-bit samples)
#define SNMSU1_AUDIO_RATE			44100u

// Optional platform file I/O callbacks (defaults to stdio with 64-bit seeking).
struct SNMsu1FileOpsT
{
	void	*(*pOpen)(const char *pPath, void *pUser);
	void	(*pClose)(void *pHandle, void *pUser);
	Uint64	(*pSize)(void *pHandle, void *pUser);
	Bool	(*pSeek)(void *pHandle, Uint64 uOffset, void *pUser);
	Uint32	(*pRead)(void *pHandle, void *pBuf, Uint32 nBytes, void *pUser);
	void	*pUser;
};

struct SNMsu1StateT
{
	Uint32	uMagic;
	Uint32	uDataSeek;
	Uint32	uDataOffset;
	Uint16	uTrackPending;
	Uint16	uTrack;
	Uint32	uResumeTrack;
	Uint32	uResumeOffset;
	Uint32	uAudioOffset;
	Uint32	uAudioFrac;
	Uint8	uVolume;
	Uint8	bPlaying;
	Uint8	bRepeat;
	Uint8	bAudioError;
};

class SNMsu1
{
public:
	SNMsu1();
	~SNMsu1();

	// Overrides file I/O backend (NULL restores portable stdio).
	void	SetFileOps(const SNMsu1FileOpsT *pOps);

	// Looks for <base>.msu (or <base>-<N>.pcm) next to pRomPath (and optionally
	// next to the archive directory using pEntryName's base name for ZIP ROMs).
	// Returns TRUE if MSU-1 files were found and activated.
	Bool	Open(const char *pRomPath, const char *pEntryName = NULL);
	void	Close();
	void	Reset();

	Bool	IsActive() const	{return m_bActive;}
	Bool	IsPlaying() const	{return m_bActive && m_bPlaying && !m_bAudioError && m_pAudioFile != NULL;}
	Bool	IsIO(Uint32 uAddr) const	{return (uAddr & 0xFFF8) == 0x2000;}

	Uint8	ReadIO(Uint32 uAddr);
	void	WriteIO(Uint32 uAddr, Uint8 uData);

	// Sequential data read (used by fixed-source DMA from $2001).
	void	ReadData(Uint8 *pDest, Int32 nBytes);

	// Resamples 44.1 kHz PCM to uOutRate and adds it into stereo buffers with clamping.
	// If pSrcLeft/pSrcRight are NULL, generates MSU-1 audio over silence.
	void	MixStereo(const Int16 *pSrcLeft, const Int16 *pSrcRight, Int16 *pDstLeft, Int16 *pDstRight,
				Int32 nSamples, Uint32 uOutRate);

	Uint32	GetStateSize() const	{return (Uint32)sizeof(SNMsu1StateT);}
	void	SaveState(Uint8 *pState) const;
	void	RestoreState(const Uint8 *pState);

private:
	void	*FileOpen(const char *pPath) const;
	void	FileClose(void *pHandle) const;
	Uint64	FileSize(void *pHandle) const;
	Bool	FileSeek(void *pHandle, Uint64 uOffset) const;
	Uint32	FileRead(void *pHandle, void *pBuf, Uint32 nBytes) const;

	void	*OpenWithCase(const std::string &Base, const char *pExtLower, const char *pExtUpper) const;
	Bool	ProbeBase(const std::string &Base, void **ppDataOut, Uint64 *puDataSizeOut) const;
	Bool	OpenTrackFile(Uint16 uTrack);
	void	CloseTrackFile();
	void	SelectTrack(Uint16 uTrack);
	void	InvalidateDataCache();
	void	InvalidateAudioCache();
	Uint8	ReadDataByte();
	Bool	ReadAudioFrame(Uint32 uFrameIdx, Int16 *pLeft, Int16 *pRight);

	SNMsu1FileOpsT	m_Ops;
	Bool			m_bUseCustomOps;

	Bool			m_bActive;
	std::string		m_BasePath;

	void			*m_pDataFile;
	Uint64			m_uDataSize;
	Uint32			m_uDataSeek;
	Uint32			m_uDataOffset;
	Uint64			m_uDataBufBase;
	Uint32			m_uDataBufLen;
	Uint8			m_DataBuf[SNMSU1_DATA_CACHE_BYTES];

	void			*m_pAudioFile;
	Uint32			m_uAudioSamples;
	Uint32			m_uLoopSample;
	Uint16			m_uTrackPending;
	Uint16			m_uTrack;
	Uint32			m_uResumeTrack;
	Uint32			m_uResumeOffset;
	Uint32			m_uAudioOffset;
	Uint32			m_uAudioFrac;		// 16.16 fractional sample position
	Uint8			m_uVolume;
	Bool			m_bPlaying;
	Bool			m_bRepeat;
	Bool			m_bAudioError;
	Uint32			m_uAudioBufBase;
	Uint32			m_uAudioBufLen;
	Int16			m_AudioBuf[SNMSU1_AUDIO_CACHE_FRAMES * 2];
};

// Wraps an existing CMixBuffer and adds MSU-1 PCM output on top of the SPC samples.
class CMsuMixBuffer : public CMixBuffer
{
public:
	CMsuMixBuffer(SNMsu1 *pMsu1, CMixBuffer *pInner, Int32 nTargetSamples = -1);

	virtual void	GetFormat(Uint32 *puSampleRate, Uint32 *pnSampleBits, Uint32 *pnChannels);
	virtual Int32	GetOutputSamples();
	virtual void	OutputSamplesMono(Int16 *pSamples, Int32 nSamples);
	virtual void	OutputSamplesStereo(Int16 *pLeft, Int16 *pRight, Int32 nSamples);
	virtual void	Flush();

	// Pads any remaining target samples with MSU-1 audio over silence.
	void			Finish();

private:
	SNMsu1		*m_pMsu1;
	CMixBuffer	*m_pInner;
	Uint32		m_uSampleRate;
	Int32		m_nTargetSamples;
	Int32		m_nWritten;
};

#endif
