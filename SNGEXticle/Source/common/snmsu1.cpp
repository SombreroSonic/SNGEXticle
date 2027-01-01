#include <stdio.h>
#include <string.h>
#include "types.h"
#include "snmsu1.h"

#define SNMSU1_MAGIC	0x3155534Du		// "MSU1"
#define SNMSU1_REV		0x02u			// Revision 2 (supports resume bit)
#define SNMSU1_NO_TRACK	0xFFFFFFFFu

//
// default portable stdio file backend (supports files > 2 GB on Windows and POSIX)
//

static void *_StdioOpen(const char *pPath, void *pUser)
{
	(void)pUser;
	return fopen(pPath, "rb");
}

static void _StdioClose(void *pHandle, void *pUser)
{
	(void)pUser;
	if (pHandle) fclose((FILE *)pHandle);
}

static Bool _StdioSeekImpl(FILE *pFile, Uint64 uOffset, int iOrigin)
{
#if defined(_WIN32)
	return _fseeki64(pFile, (__int64)uOffset, iOrigin) == 0;
#elif defined(_POSIX_C_SOURCE) || defined(__unix__) || defined(__APPLE__) || defined(__PSP__)
	return fseeko(pFile, (off_t)uOffset, iOrigin) == 0;
#else
	if (uOffset > 0x7FFFFFFFu) return FALSE;
	return fseek(pFile, (long)uOffset, iOrigin) == 0;
#endif
}

static Uint64 _StdioTellImpl(FILE *pFile)
{
#if defined(_WIN32)
	__int64 iPos = _ftelli64(pFile);
	return (iPos >= 0) ? (Uint64)iPos : 0;
#elif defined(_POSIX_C_SOURCE) || defined(__unix__) || defined(__APPLE__) || defined(__PSP__)
	off_t iPos = ftello(pFile);
	return (iPos >= 0) ? (Uint64)iPos : 0;
#else
	long iPos = ftell(pFile);
	return (iPos >= 0) ? (Uint64)iPos : 0;
#endif
}

static Uint64 _StdioSize(void *pHandle, void *pUser)
{
	FILE *pFile = (FILE *)pHandle;
	(void)pUser;
	if (!pFile) return 0;
	Uint64 uCur = _StdioTellImpl(pFile);
	if (!_StdioSeekImpl(pFile, 0, SEEK_END)) return 0;
	Uint64 uEnd = _StdioTellImpl(pFile);
	_StdioSeekImpl(pFile, uCur, SEEK_SET);
	return uEnd;
}

static Bool _StdioSeek(void *pHandle, Uint64 uOffset, void *pUser)
{
	(void)pUser;
	return pHandle ? _StdioSeekImpl((FILE *)pHandle, uOffset, SEEK_SET) : FALSE;
}

static Uint32 _StdioRead(void *pHandle, void *pBuf, Uint32 nBytes, void *pUser)
{
	(void)pUser;
	if (!pHandle || !pBuf || nBytes == 0) return 0;
	return (Uint32)fread(pBuf, 1, nBytes, (FILE *)pHandle);
}

static std::string _StripExt(const std::string &Path)
{
	size_t uSlash = Path.find_last_of("/\\:");
	size_t uDot = Path.find_last_of('.');
	if (uDot != std::string::npos && (uSlash == std::string::npos || uDot > uSlash))
	{
		return Path.substr(0, uDot);
	}
	return Path;
}

static std::string _DirPart(const std::string &Path)
{
	size_t uSlash = Path.find_last_of("/\\:");
	return (uSlash == std::string::npos) ? std::string() : Path.substr(0, uSlash + 1);
}

static std::string _FileNamePart(const std::string &Path)
{
	size_t uSlash = Path.find_last_of("/\\:");
	return (uSlash == std::string::npos) ? Path : Path.substr(uSlash + 1);
}

static inline Uint32 _ReadLE32(const Uint8 *p)
{
	return (Uint32)p[0] | ((Uint32)p[1] << 8) | ((Uint32)p[2] << 16) | ((Uint32)p[3] << 24);
}

static inline Int16 _Clamp16(Int32 iVal)
{
	if (iVal > 32767) return 32767;
	if (iVal < -32768) return -32768;
	return (Int16)iVal;
}

//
// SNMsu1
//

SNMsu1::SNMsu1()
{
	memset(&m_Ops, 0, sizeof(m_Ops));
	m_bUseCustomOps = FALSE;
	m_bActive = FALSE;
	m_pDataFile = NULL;
	m_uDataSize = 0;
	m_uDataSeek = 0;
	m_uDataOffset = 0;
	m_uDataBufBase = 0;
	m_uDataBufLen = 0;
	m_pAudioFile = NULL;
	m_uAudioSamples = 0;
	m_uLoopSample = 0;
	m_uTrackPending = 0;
	m_uTrack = 0;
	m_uResumeTrack = SNMSU1_NO_TRACK;
	m_uResumeOffset = 0;
	m_uAudioOffset = 0;
	m_uAudioFrac = 0;
	m_uVolume = 0xFF;
	m_bPlaying = FALSE;
	m_bRepeat = FALSE;
	m_bAudioError = TRUE;
	m_uAudioBufBase = 0;
	m_uAudioBufLen = 0;
}

SNMsu1::~SNMsu1()
{
	Close();
}

void SNMsu1::SetFileOps(const SNMsu1FileOpsT *pOps)
{
	Close();
	if (pOps && pOps->pOpen && pOps->pClose && pOps->pSize && pOps->pSeek && pOps->pRead)
	{
		m_Ops = *pOps;
		m_bUseCustomOps = TRUE;
	} else
	{
		memset(&m_Ops, 0, sizeof(m_Ops));
		m_bUseCustomOps = FALSE;
	}
}

void *SNMsu1::FileOpen(const char *pPath) const
{
	return m_bUseCustomOps ? m_Ops.pOpen(pPath, m_Ops.pUser) : _StdioOpen(pPath, NULL);
}

void SNMsu1::FileClose(void *pHandle) const
{
	if (m_bUseCustomOps) m_Ops.pClose(pHandle, m_Ops.pUser);
	else _StdioClose(pHandle, NULL);
}

Uint64 SNMsu1::FileSize(void *pHandle) const
{
	return m_bUseCustomOps ? m_Ops.pSize(pHandle, m_Ops.pUser) : _StdioSize(pHandle, NULL);
}

Bool SNMsu1::FileSeek(void *pHandle, Uint64 uOffset) const
{
	return m_bUseCustomOps ? m_Ops.pSeek(pHandle, uOffset, m_Ops.pUser) : _StdioSeek(pHandle, uOffset, NULL);
}

Uint32 SNMsu1::FileRead(void *pHandle, void *pBuf, Uint32 nBytes) const
{
	return m_bUseCustomOps ? m_Ops.pRead(pHandle, pBuf, nBytes, m_Ops.pUser) : _StdioRead(pHandle, pBuf, nBytes, NULL);
}

void *SNMsu1::OpenWithCase(const std::string &Base, const char *pExtLower, const char *pExtUpper) const
{
	std::string Path = Base + pExtLower;
	void *pFile = FileOpen(Path.c_str());
	if (!pFile && pExtUpper)
	{
		Path = Base + pExtUpper;
		pFile = FileOpen(Path.c_str());
	}
	return pFile;
}

Bool SNMsu1::ProbeBase(const std::string &Base, void **ppDataOut, Uint64 *puDataSizeOut) const
{
	void *pData = OpenWithCase(Base, ".msu", ".MSU");
	if (pData)
	{
		*ppDataOut = pData;
		*puDataSizeOut = FileSize(pData);
		return TRUE;
	}

	// Audio-only packs occasionally omit the empty <base>.msu marker file.
	char SuffixLower[24], SuffixUpper[24];
	for (int iTrack = 0; iTrack <= 15; iTrack++)
	{
		snprintf(SuffixLower, sizeof(SuffixLower), "-%d.pcm", iTrack);
		snprintf(SuffixUpper, sizeof(SuffixUpper), "-%d.PCM", iTrack);
		void *pPcm = OpenWithCase(Base, SuffixLower, SuffixUpper);
		if (pPcm)
		{
			FileClose(pPcm);
			*ppDataOut = NULL;
			*puDataSizeOut = 0;
			return TRUE;
		}
	}
	return FALSE;
}

Bool SNMsu1::Open(const char *pRomPath, const char *pEntryName)
{
	Close();
	if (!pRomPath || !pRomPath[0]) return FALSE;

	std::string RomPath(pRomPath);
	std::string PrimaryBase = _StripExt(RomPath);
	void *pData = NULL;
	Uint64 uDataSize = 0;

	if (ProbeBase(PrimaryBase, &pData, &uDataSize))
	{
		m_BasePath = PrimaryBase;
	} else if (pEntryName && pEntryName[0])
	{
		std::string EntryBase = _DirPart(RomPath) + _StripExt(_FileNamePart(std::string(pEntryName)));
		if (EntryBase != PrimaryBase && ProbeBase(EntryBase, &pData, &uDataSize))
		{
			m_BasePath = EntryBase;
		}
	}

	if (m_BasePath.empty()) return FALSE;

	m_bActive = TRUE;
	m_pDataFile = pData;
	m_uDataSize = uDataSize;
	Reset();
	return TRUE;
}

void SNMsu1::Close()
{
	CloseTrackFile();
	if (m_pDataFile)
	{
		FileClose(m_pDataFile);
		m_pDataFile = NULL;
	}
	m_uDataSize = 0;
	m_bActive = FALSE;
	m_BasePath.clear();
	Reset();
}

void SNMsu1::InvalidateDataCache()
{
	m_uDataBufBase = 0;
	m_uDataBufLen = 0;
}

void SNMsu1::InvalidateAudioCache()
{
	m_uAudioBufBase = 0;
	m_uAudioBufLen = 0;
}

void SNMsu1::CloseTrackFile()
{
	if (m_pAudioFile)
	{
		FileClose(m_pAudioFile);
		m_pAudioFile = NULL;
	}
	m_uAudioSamples = 0;
	m_uLoopSample = 0;
	InvalidateAudioCache();
}

void SNMsu1::Reset()
{
	CloseTrackFile();
	m_uDataSeek = 0;
	m_uDataOffset = 0;
	InvalidateDataCache();
	m_uTrackPending = 0;
	m_uTrack = 0;
	m_uResumeTrack = SNMSU1_NO_TRACK;
	m_uResumeOffset = 0;
	m_uAudioOffset = 0;
	m_uAudioFrac = 0;
	m_uVolume = 0xFF;
	m_bPlaying = FALSE;
	m_bRepeat = FALSE;
	m_bAudioError = TRUE;
}

Bool SNMsu1::OpenTrackFile(Uint16 uTrack)
{
	CloseTrackFile();
	if (!m_bActive) return FALSE;

	char SuffixLower[24], SuffixUpper[24];
	snprintf(SuffixLower, sizeof(SuffixLower), "-%u.pcm", (unsigned)uTrack);
	snprintf(SuffixUpper, sizeof(SuffixUpper), "-%u.PCM", (unsigned)uTrack);
	void *pFile = OpenWithCase(m_BasePath, SuffixLower, SuffixUpper);
	if (!pFile) return FALSE;

	Uint64 uSize = FileSize(pFile);
	Uint8 Header[8];
	if (uSize < 12 || !FileSeek(pFile, 0) || FileRead(pFile, Header, 8) != 8 || memcmp(Header, "MSU1", 4) != 0)
	{
		FileClose(pFile);
		return FALSE;
	}

	Uint64 uFrames = (uSize - 8) / 4;
	if (uFrames == 0 || uFrames > 0xFFFFFFFFu)
	{
		FileClose(pFile);
		return FALSE;
	}

	Uint32 uLoop = _ReadLE32(Header + 4);
	if (uLoop >= (Uint32)uFrames) uLoop = 0;

	m_pAudioFile = pFile;
	m_uAudioSamples = (Uint32)uFrames;
	m_uLoopSample = uLoop;
	InvalidateAudioCache();
	return TRUE;
}

void SNMsu1::SelectTrack(Uint16 uTrack)
{
	m_uTrack = uTrack;
	m_bPlaying = FALSE;
	m_bRepeat = FALSE;
	m_uAudioFrac = 0;

	if (OpenTrackFile(uTrack))
	{
		m_bAudioError = FALSE;
		if ((Uint32)uTrack == m_uResumeTrack)
		{
			m_uAudioOffset = (m_uResumeOffset < m_uAudioSamples) ? m_uResumeOffset : 0;
			m_uResumeTrack = SNMSU1_NO_TRACK;
			m_uResumeOffset = 0;
		} else
		{
			m_uAudioOffset = 0;
		}
	} else
	{
		m_bAudioError = TRUE;
		m_uAudioOffset = 0;
	}
}

Uint8 SNMsu1::ReadDataByte()
{
	if (!m_pDataFile)
	{
		m_uDataOffset++;
		return 0;
	}

	Uint64 uOff = m_uDataOffset;
	m_uDataOffset++;
	if (uOff >= m_uDataSize) return 0;

	if (uOff < m_uDataBufBase || uOff >= m_uDataBufBase + m_uDataBufLen)
	{
		Uint64 uAvail = m_uDataSize - uOff;
		Uint32 uWant = (uAvail > SNMSU1_DATA_CACHE_BYTES) ? SNMSU1_DATA_CACHE_BYTES : (Uint32)uAvail;
		if (!FileSeek(m_pDataFile, uOff))
		{
			InvalidateDataCache();
			return 0;
		}
		m_uDataBufBase = uOff;
		m_uDataBufLen = FileRead(m_pDataFile, m_DataBuf, uWant);
		if (m_uDataBufLen == 0) return 0;
	}
	return m_DataBuf[uOff - m_uDataBufBase];
}

void SNMsu1::ReadData(Uint8 *pDest, Int32 nBytes)
{
	if (!pDest || nBytes <= 0) return;
	if (!m_pDataFile)
	{
		memset(pDest, 0, (size_t)nBytes);
		m_uDataOffset += (Uint32)nBytes;
		return;
	}

	while (nBytes > 0)
	{
		Uint64 uOff = m_uDataOffset;
		if (uOff >= m_uDataSize)
		{
			memset(pDest, 0, (size_t)nBytes);
			m_uDataOffset += (Uint32)nBytes;
			return;
		}
		if (uOff < m_uDataBufBase || uOff >= m_uDataBufBase + m_uDataBufLen)
		{
			Uint64 uAvail = m_uDataSize - uOff;
			Uint32 uWant = (uAvail > SNMSU1_DATA_CACHE_BYTES) ? SNMSU1_DATA_CACHE_BYTES : (Uint32)uAvail;
			if (!FileSeek(m_pDataFile, uOff))
			{
				InvalidateDataCache();
				memset(pDest, 0, (size_t)nBytes);
				m_uDataOffset += (Uint32)nBytes;
				return;
			}
			m_uDataBufBase = uOff;
			m_uDataBufLen = FileRead(m_pDataFile, m_DataBuf, uWant);
			if (m_uDataBufLen == 0)
			{
				memset(pDest, 0, (size_t)nBytes);
				m_uDataOffset += (Uint32)nBytes;
				return;
			}
		}

		Uint32 uPos = (Uint32)(uOff - m_uDataBufBase);
		Uint32 uChunk = m_uDataBufLen - uPos;
		if (uChunk > (Uint32)nBytes) uChunk = (Uint32)nBytes;
		memcpy(pDest, m_DataBuf + uPos, uChunk);
		pDest += uChunk;
		nBytes -= (Int32)uChunk;
		m_uDataOffset += uChunk;
	}
}

Uint8 SNMsu1::ReadIO(Uint32 uAddr)
{
	switch (uAddr & 7)
	{
	case 0:
		{
			Uint8 uStatus = SNMSU1_REV;
			if (m_bAudioError) uStatus |= 0x08;
			if (m_bPlaying)
			{
				uStatus |= 0x10;
				if (m_bRepeat) uStatus |= 0x20;
			}
			return uStatus;
		}
	case 1: return ReadDataByte();
	case 2: return 'S';
	case 3: return '-';
	case 4: return 'M';
	case 5: return 'S';
	case 6: return 'U';
	case 7: return '1';
	}
	return 0;
}

void SNMsu1::WriteIO(Uint32 uAddr, Uint8 uData)
{
	switch (uAddr & 7)
	{
	case 0: m_uDataSeek = (m_uDataSeek & 0xFFFFFF00u) | ((Uint32)uData << 0);  break;
	case 1: m_uDataSeek = (m_uDataSeek & 0xFFFF00FFu) | ((Uint32)uData << 8);  break;
	case 2: m_uDataSeek = (m_uDataSeek & 0xFF00FFFFu) | ((Uint32)uData << 16); break;
	case 3:
		m_uDataSeek = (m_uDataSeek & 0x00FFFFFFu) | ((Uint32)uData << 24);
		m_uDataOffset = m_uDataSeek;
		break;
	case 4: m_uTrackPending = (Uint16)((m_uTrackPending & 0xFF00u) | uData); break;
	case 5:
		m_uTrackPending = (Uint16)((m_uTrackPending & 0x00FFu) | ((Uint16)uData << 8));
		SelectTrack(m_uTrackPending);
		break;
	case 6:
		m_uVolume = uData;
		break;
	case 7:
		{
			Bool bPlay = (uData & 0x01) != 0;
			m_bRepeat = (uData & 0x02) != 0;
			if (!bPlay && (uData & 0x04))
			{
				m_uResumeTrack = m_uTrack;
				m_uResumeOffset = m_uAudioOffset;
			}
			m_bPlaying = (!m_bAudioError && m_pAudioFile != NULL && m_uAudioOffset < m_uAudioSamples) ? bPlay : FALSE;
		}
		break;
	}
}

Bool SNMsu1::ReadAudioFrame(Uint32 uFrameIdx, Int16 *pLeft, Int16 *pRight)
{
	if (!m_pAudioFile || uFrameIdx >= m_uAudioSamples) return FALSE;

	if (uFrameIdx < m_uAudioBufBase || uFrameIdx >= m_uAudioBufBase + m_uAudioBufLen)
	{
		Uint32 uAvail = m_uAudioSamples - uFrameIdx;
		Uint32 uWantFrames = (uAvail > SNMSU1_AUDIO_CACHE_FRAMES) ? SNMSU1_AUDIO_CACHE_FRAMES : uAvail;
		Uint64 uByteOff = 8ull + (Uint64)uFrameIdx * 4ull;
		if (!FileSeek(m_pAudioFile, uByteOff))
		{
			InvalidateAudioCache();
			return FALSE;
		}
		// SNGEXticle requires little-endian targets (CMakeLists.txt), so signed 16-bit LE PCM
		// maps directly into m_AudioBuf without an extra 16 KB stack buffer.
		Uint32 uReadBytes = FileRead(m_pAudioFile, m_AudioBuf, uWantFrames * 4u);
		Uint32 uGotFrames = uReadBytes / 4u;
		if (uGotFrames == 0)
		{
			InvalidateAudioCache();
			return FALSE;
		}
		m_uAudioBufBase = uFrameIdx;
		m_uAudioBufLen = uGotFrames;
	}

	Uint32 uPos = uFrameIdx - m_uAudioBufBase;
	*pLeft  = m_AudioBuf[uPos * 2 + 0];
	*pRight = m_AudioBuf[uPos * 2 + 1];
	return TRUE;
}

void SNMsu1::MixStereo(const Int16 *pSrcLeft, const Int16 *pSrcRight, Int16 *pDstLeft, Int16 *pDstRight,
	Int32 nSamples, Uint32 uOutRate)
{
	if (nSamples <= 0) return;

	if (!IsPlaying() || m_uAudioSamples == 0 || uOutRate == 0)
	{
		if (pSrcLeft && pSrcRight)
		{
			if (pDstLeft != pSrcLeft)   memcpy(pDstLeft,  pSrcLeft,  (size_t)nSamples * sizeof(Int16));
			if (pDstRight != pSrcRight) memcpy(pDstRight, pSrcRight, (size_t)nSamples * sizeof(Int16));
		} else
		{
			memset(pDstLeft,  0, (size_t)nSamples * sizeof(Int16));
			memset(pDstRight, 0, (size_t)nSamples * sizeof(Int16));
		}
		return;
	}

	const Uint32 uStep = (Uint32)(((Uint64)SNMSU1_AUDIO_RATE << 16) / uOutRate);
	const Int32 iVol = (Int32)m_uVolume;

	for (Int32 i = 0; i < nSamples; i++)
	{
		Int32 iBaseL = pSrcLeft  ? pSrcLeft[i]  : 0;
		Int32 iBaseR = pSrcRight ? pSrcRight[i] : 0;

		if (m_bPlaying)
		{
			if (iVol > 0)
			{
				Int16 iS0L = 0, iS0R = 0, iS1L = 0, iS1R = 0;
				if (!ReadAudioFrame(m_uAudioOffset, &iS0L, &iS0R))
				{
					m_bPlaying = FALSE;
				} else
				{
					Uint32 uNext = m_uAudioOffset + 1;
					if (uNext >= m_uAudioSamples)
					{
						uNext = m_bRepeat ? m_uLoopSample : m_uAudioOffset;
					}
					if (!ReadAudioFrame(uNext, &iS1L, &iS1R))
					{
						iS1L = iS0L;
						iS1R = iS0R;
					}
					Int32 iFrac = (Int32)(m_uAudioFrac & 0xFFFFu);
					Int32 iL = iS0L + (((Int32)(iS1L - iS0L) * iFrac) >> 16);
					Int32 iR = iS0R + (((Int32)(iS1R - iS0R) * iFrac) >> 16);
					iBaseL += (iL * iVol) / 255;
					iBaseR += (iR * iVol) / 255;
				}
			}

			if (m_bPlaying)
			{
				m_uAudioFrac += uStep;
				m_uAudioOffset += m_uAudioFrac >> 16;
				m_uAudioFrac &= 0xFFFFu;
				if (m_uAudioOffset >= m_uAudioSamples)
				{
					if (m_bRepeat && m_uLoopSample < m_uAudioSamples)
					{
						Uint32 uLoopLen = m_uAudioSamples - m_uLoopSample;
						m_uAudioOffset = m_uLoopSample + ((m_uAudioOffset - m_uAudioSamples) % uLoopLen);
					} else
					{
						// the next play command starts from the beginning
						m_uAudioOffset = 0;
						m_uAudioFrac = 0;
						m_bPlaying = FALSE;
					}
				}
			}
		}

		pDstLeft[i]  = _Clamp16(iBaseL);
		pDstRight[i] = _Clamp16(iBaseR);
	}
}

void SNMsu1::SaveState(Uint8 *pState) const
{
	SNMsu1StateT S;
	memset(&S, 0, sizeof(S));
	S.uMagic        = SNMSU1_MAGIC;
	S.uDataSeek     = m_uDataSeek;
	S.uDataOffset   = m_uDataOffset;
	S.uTrackPending = m_uTrackPending;
	S.uTrack        = m_uTrack;
	S.uResumeTrack  = m_uResumeTrack;
	S.uResumeOffset = m_uResumeOffset;
	S.uAudioOffset  = m_uAudioOffset;
	S.uAudioFrac    = m_uAudioFrac;
	S.uVolume       = m_uVolume;
	S.bPlaying      = m_bPlaying ? 1 : 0;
	S.bRepeat       = m_bRepeat ? 1 : 0;
	S.bAudioError   = m_bAudioError ? 1 : 0;
	memcpy(pState, &S, sizeof(S));
}

void SNMsu1::RestoreState(const Uint8 *pState)
{
	SNMsu1StateT S;
	memcpy(&S, pState, sizeof(S));
	if (S.uMagic != SNMSU1_MAGIC) return;

	m_uDataSeek     = S.uDataSeek;
	m_uDataOffset   = S.uDataOffset;
	InvalidateDataCache();

	m_uTrackPending = S.uTrackPending;
	m_uTrack        = S.uTrack;
	m_uResumeTrack  = S.uResumeTrack;
	m_uResumeOffset = S.uResumeOffset;
	m_uVolume       = S.uVolume;
	m_bRepeat       = (S.bRepeat != 0);

	if (OpenTrackFile(m_uTrack))
	{
		m_bAudioError  = (S.bAudioError != 0);
		m_uAudioOffset = (S.uAudioOffset < m_uAudioSamples) ? S.uAudioOffset : 0;
		m_uAudioFrac   = S.uAudioFrac & 0xFFFFu;
		m_bPlaying     = (!m_bAudioError && S.bPlaying != 0);
	} else
	{
		m_bAudioError  = TRUE;
		m_uAudioOffset = 0;
		m_uAudioFrac   = 0;
		m_bPlaying     = FALSE;
	}
}

//
// CMsuMixBuffer
//

CMsuMixBuffer::CMsuMixBuffer(SNMsu1 *pMsu1, CMixBuffer *pInner, Int32 nTargetSamples)
{
	m_pMsu1 = pMsu1;
	m_pInner = pInner;
	m_uSampleRate = 32000;
	if (m_pInner)
	{
		Uint32 uBits = 16, uCh = 2;
		m_pInner->GetFormat(&m_uSampleRate, &uBits, &uCh);
	}
	m_nTargetSamples = (nTargetSamples >= 0) ? nTargetSamples : (m_pInner ? m_pInner->GetOutputSamples() : 0);
	m_nWritten = 0;
}

void CMsuMixBuffer::GetFormat(Uint32 *puSampleRate, Uint32 *pnSampleBits, Uint32 *pnChannels)
{
	if (m_pInner) m_pInner->GetFormat(puSampleRate, pnSampleBits, pnChannels);
	else
	{
		*puSampleRate = m_uSampleRate;
		*pnSampleBits = 16;
		*pnChannels = 2;
	}
}

Int32 CMsuMixBuffer::GetOutputSamples()
{
	return m_nTargetSamples;
}

void CMsuMixBuffer::OutputSamplesMono(Int16 *pSamples, Int32 nSamples)
{
	OutputSamplesStereo(pSamples, pSamples, nSamples);
}

void CMsuMixBuffer::OutputSamplesStereo(Int16 *pLeft, Int16 *pRight, Int32 nSamples)
{
	if (!m_pInner || nSamples <= 0) return;
	if (!m_pMsu1 || !m_pMsu1->IsPlaying())
	{
		m_pInner->OutputSamplesStereo(pLeft, pRight, nSamples);
		m_nWritten += nSamples;
		return;
	}

	Int16 OutL[256], OutR[256];
	Int32 iPos = 0;
	while (iPos < nSamples)
	{
		Int32 nChunk = nSamples - iPos;
		if (nChunk > 256) nChunk = 256;
		m_pMsu1->MixStereo(pLeft + iPos, pRight + iPos, OutL, OutR, nChunk, m_uSampleRate);
		m_pInner->OutputSamplesStereo(OutL, OutR, nChunk);
		iPos += nChunk;
		m_nWritten += nChunk;
	}
}

void CMsuMixBuffer::Flush()
{
	if (m_pInner) m_pInner->Flush();
}

void CMsuMixBuffer::Finish()
{
	if (!m_pInner || !m_pMsu1 || !m_pMsu1->IsPlaying()) return;
	Int32 nRem = m_nTargetSamples - m_nWritten;
	if (nRem <= 0) return;

	Int16 OutL[256], OutR[256];
	while (nRem > 0)
	{
		Int32 nChunk = (nRem > 256) ? 256 : nRem;
		m_pMsu1->MixStereo(NULL, NULL, OutL, OutR, nChunk, m_uSampleRate);
		m_pInner->OutputSamplesStereo(OutL, OutR, nChunk);
		nRem -= nChunk;
		m_nWritten += nChunk;
	}
}
