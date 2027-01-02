#ifndef _EMUOPTIONS_H
#define _EMUOPTIONS_H

//
// The emulator's speed hacks as options for menus: names, values, and what each one does and can
// break. The same for all versions.
//

enum EmuOptionPageE
{
	EMUOPTIONPAGE_SNES,
	EMUOPTIONPAGE_GB,			// with the Super Game Boy
	EMUOPTIONPAGE_GBC,

	EMUOPTIONPAGE_NUM
};

struct EmuOptionT
{
	Uint8		uPage;			// EmuOptionPageE
	Bool		bExact;			// it does not change what the game does
	Uint32		uMask;			// bits of SnesHackE or GbHackE. With two: off, the first, both
	const Char	*pArg;			// for command lines and lists
	const Char	*pName;
	const Char	*pWhat;			// what it does
	const Char	*pRisk;			// what it can break
};

Int32				EmuOptionGetNum();
const EmuOptionT	*EmuOptionGet(Int32 iOption);

// options that exist, and those that are on at first
Uint32				EmuOptionGetAll(Int32 iPage);
Uint32				EmuOptionGetDefault(Int32 iPage);

const Char			*EmuOptionGetValue(const EmuOptionT *pOption, Uint32 uHacks);
Uint32				EmuOptionStep(const EmuOptionT *pOption, Uint32 uHacks, Int32 iStep);

// "idle,coarse,patches+,..." (+: the highest value), "all", "none" or a number. Returns FALSE if a name is unknown
Bool				EmuOptionParse(Int32 iPage, const Char *pText, Uint32 *puHacks);

#endif
