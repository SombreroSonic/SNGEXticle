//
// The emulator's speed hacks as options for menus
//

#include <stdlib.h>
#include <string.h>
#include "types.h"
#include "snes.h"
#include "gb.h"
#include "emuoptions.h"

#define GBIDLE_WHAT		"Skips the rest of a loop in which the game only waits for the display or an interrupt."
#define EXACT_RISK		"None known: the game runs exactly the same. Turn it off first if a game hangs."

static const EmuOptionT _EmuOption_List[] =
{
	{EMUOPTIONPAGE_SNES, SNESHACK_IDLE, "idle", "CPU idle-loop skip",
		"Skips the rest of a loop in which the CPU or the SA-1 waits for an interrupt or for the other one.",
		EXACT_RISK},
	{EMUOPTIONPAGE_SNES, SNESHACK_GSUIDLE, "gsuidle", "GSU idle-loop skip",
		"Super FX games: skips the loop in which the CPU waits for the chip to finish. On at first.",
		EXACT_RISK},

	{EMUOPTIONPAGE_GB, GBHACK_IDLE, "idle", "CPU idle-loop skip", GBIDLE_WHAT, EXACT_RISK},

	{EMUOPTIONPAGE_GBC, GBHACK_IDLE, "idle", "CPU idle-loop skip", GBIDLE_WHAT, EXACT_RISK},
};

#define EMUOPTION_NUM	((Int32)(sizeof(_EmuOption_List) / sizeof(_EmuOption_List[0])))

Int32 EmuOptionGetNum()
{
	return EMUOPTION_NUM;
}

const EmuOptionT *EmuOptionGet(Int32 iOption)
{
	return (iOption >= 0 && iOption < EMUOPTION_NUM) ? &_EmuOption_List[iOption] : NULL;
}

Uint32 EmuOptionGetAll(Int32 iPage)
{
	Uint32 uAll = 0;
	for (Int32 i = 0; i < EMUOPTION_NUM; i++) if (_EmuOption_List[i].uPage == iPage) uAll |= _EmuOption_List[i].uMask;
	return uAll;
}

Uint32 EmuOptionGetDefault(Int32 iPage)
{
	return (iPage == EMUOPTIONPAGE_SNES) ? (Uint32)SNESHACK_DEFAULT : 0;
}

const Char *EmuOptionGetValue(const EmuOptionT *pOption, Uint32 uHacks)
{
	return (uHacks & pOption->uMask) ? "On" : "Off";
}

Uint32 EmuOptionStep(const EmuOptionT *pOption, Uint32 uHacks, Int32 iStep)
{
	return uHacks ^ pOption->uMask;		// (two values: both directions do the same)
}

Bool EmuOptionParse(Int32 iPage, const Char *pText, Uint32 *puHacks)
{
	Uint32 uHacks = 0;

	if (*pText >= '0' && *pText <= '9')
	{
		*puHacks = (Uint32)strtoul(pText, NULL, 0) & EmuOptionGetAll(iPage);
		return TRUE;
	}
	while (*pText)
	{
		size_t nChars = strcspn(pText, ",");
		const Char *pNext = pText + nChars;
		Int32 i;

		if (nChars == 3 && !memcmp(pText, "all", 3)) uHacks |= EmuOptionGetAll(iPage);
		else if (!(nChars == 4 && !memcmp(pText, "none", 4)))
		{
			for (i = 0; i < EMUOPTION_NUM; i++)
			{
				const EmuOptionT *pOption = &_EmuOption_List[i];
				if (pOption->uPage != iPage || strlen(pOption->pArg) != nChars || memcmp(pText, pOption->pArg, nChars)) continue;
				uHacks |= pOption->uMask;
				break;
			}
			if (i == EMUOPTION_NUM) return FALSE;
		}
		pText = pNext;
		if (*pText == ',') pText++;
	}
	*puHacks = uHacks;
	return TRUE;
}
