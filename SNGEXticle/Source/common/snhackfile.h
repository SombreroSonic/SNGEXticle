#ifndef _SNHACKFILE_H
#define _SNHACKFILE_H

//
// Patches for SNES games from a text file with one game in each line:
//
//     CRC32|name|...|offset=bytes,offset=bytes,...
//
// (all numbers hexadecimal; the CRC and the offsets are those of the rom without a copier header; the
// patches are in the last field). There are three kinds:
//
//     42XY    the branch with opcode $X0 and displacement $FY closes a loop that waits. Byte $42 is
//             the WDM instruction, which games do not use: SNCPUExecute_Fast ends the cpu's time slice
//             if the branch is taken. "42" alone leaves the displacement as it is
//     EAEA    a branch is removed
//     others  bytes are replaced
//
// No such file comes with the emulator. Since some patches in circulation do not fit their rom,
// markers and removals are only used where there is such a branch.
//

enum SNHackFileLevelE
{
	SNHACKFILE_OFF,
	SNHACKFILE_SAFE,		// only the marked loops
	SNHACKFILE_ALL,

	SNHACKFILE_LEVEL_NUM
};

class SNHackFile
{
	struct PatchT
	{
		Uint32	uOffset;
		Uint8	uData;
		Uint8	uOld;
		Uint8	uLevel;			// used from this level on
	};

	PatchT	*m_pPatches;		// one for each byte
	Int32	m_nPatches;
	Int32	m_nMaxPatches;
	Int32	m_nMarkers;
	Int32	m_nOthers;
	Int32	m_nRejected;
	Uint8	*m_pRom;			// not NULL: they are in this rom
	Int32	m_iLevel;

	Bool	Add(Uint32 uOffset, Uint8 uData, Uint8 uOld, Uint32 uLevel);
	void	ParsePatch(const Char *pText, const Char *pEnd, const Uint8 *pRom, Uint32 uRomBytes);

public:
	SNHackFile();
	~SNHackFile();

	// reads the patches for this rom (which must not be patched). Returns FALSE if there are none
	Bool	Load(const Char *pText, Uint32 nBytes, const Uint8 *pRom, Uint32 uRomBytes);
	void	Clear();

	// puts the original bytes back, and then the patches of this level in
	void	Apply(Uint8 *pRom, SNHackFileLevelE eLevel);

	// patches found in the file: marked loops, others, and those that do not fit the rom
	Int32	GetMarkers() {return m_nMarkers;}
	Int32	GetOthers() {return m_nOthers;}
	Int32	GetRejected() {return m_nRejected;}
};

#endif
