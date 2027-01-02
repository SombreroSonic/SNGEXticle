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
#define GBCOARSE_WHAT	"The display takes fewer steps in each line, and each line is drawn in one go."
#define GBCOARSE_RISK	"Effects within a line are lost, and games that count cycles in a line may flicker or show torn lines."
#define GBTONES_WHAT	"Tones above 14 kHz are not computed. Some games use them as silence (Frogger)."
#define GBTONES_RISK	"Very high effects are missing, and a pause in the music may click."
#define EXACT_RISK		"None known: the game runs exactly the same. Turn it off first if a game hangs."

static const EmuOptionT _EmuOption_List[] =
{
	{EMUOPTIONPAGE_SNES, TRUE, SNESHACK_IDLE, "idle", "CPU idle-loop skip",
		"Skips the rest of a loop in which the game only waits for the next interrupt.",
		EXACT_RISK},
	{EMUOPTIONPAGE_SNES, TRUE, SNESHACK_GSUIDLE, "gsuidle", "GSU idle-loop skip",
		"Super FX games: skips the loop in which the CPU waits for the chip to finish. On at first.",
		EXACT_RISK},
	{EMUOPTIONPAGE_SNES, FALSE, SNESHACK_COARSESYNC, "coarse", "Coarse-grain sync",
		"The sound CPU, Super FX and SA-1 run in longer stretches before the main CPU looks at them.",
		"Loading sound takes a different time. Music can stutter, and a game can hang when it waits for a chip."},
	{EMUOPTIONPAGE_SNES, FALSE, SNESHACK_POINTERS, "pointers", "Cached ROM/RAM pointers",
		"Keeps the direct pointer to the running code instead of looking it up after each register access.",
		"Switches of ROM speed or bank are seen late: wrong timing, or a crash in SA-1 and S-DD1 games."},
	{EMUOPTIONPAGE_SNES, FALSE, SNESHACK_PATCHES | SNESHACK_PATCHESALL, "patches", "Speed hack file",
		"Uses snesadvance.dat from the emulator's folder. Safe: marked wait loops. All: also its other patches.",
		"Black screens, hangs and missing sound, above all with All: Star Fox and F-Zero do not start."},
	{EMUOPTIONPAGE_SNES, FALSE, SNESHACK_PALETTE, "palette", "Ignore palette writes",
		"Colours that the game changes while the picture is drawn are ignored.",
		"Gradients, water and status bars with colours of their own are wrong."},
	{EMUOPTIONPAGE_SNES, FALSE, SNESHACK_FIXEDCOLOR, "fixedcolor", "Ignore fixed colour",
		"Changes of the fixed colour while the picture is drawn are ignored.",
		"Skies, fades and light beams become one flat colour."},
	{EMUOPTIONPAGE_SNES, FALSE, SNESHACK_WINDOWS, "windows", "Ignore windows",
		"Nothing is cut out by the two windows.",
		"Round fades, spotlights and text boxes disappear, or cover the whole screen."},
	{EMUOPTIONPAGE_SNES, FALSE, SNESHACK_COLORMATH, "colormath", "Ignore add/sub",
		"No transparency: layers are drawn solid instead of blended.",
		"Fog, water, shadows and glass are solid or missing and can hide the game. Skies can be black."},
	{EMUOPTIONPAGE_SNES, FALSE, SNESHACK_MODE7, "mode7", "Mode 7 hack",
		"Draws rotated and zoomed backgrounds at half the horizontal resolution.",
		"The track or map looks blocky. Nothing else changes."},

	{EMUOPTIONPAGE_GB, TRUE, GBHACK_IDLE, "idle", "CPU idle-loop skip", GBIDLE_WHAT, EXACT_RISK},
	{EMUOPTIONPAGE_GB, FALSE, GBHACK_COARSE, "coarse", "Coarse display sync", GBCOARSE_WHAT, GBCOARSE_RISK},
	{EMUOPTIONPAGE_GB, FALSE, GBHACK_TONES, "tones", "Skip inaudible tones", GBTONES_WHAT, GBTONES_RISK},

	{EMUOPTIONPAGE_GBC, TRUE, GBHACK_IDLE, "idle", "CPU idle-loop skip", GBIDLE_WHAT, EXACT_RISK},
	{EMUOPTIONPAGE_GBC, FALSE, GBHACK_COARSE, "coarse", "Coarse display sync", GBCOARSE_WHAT, GBCOARSE_RISK},
	{EMUOPTIONPAGE_GBC, FALSE, GBHACK_TONES, "tones", "Skip inaudible tones", GBTONES_WHAT, GBTONES_RISK},
	{EMUOPTIONPAGE_GBC, FALSE, GBHACK_SINGLE, "single", "No double speed",
		"Games that switch the CPU to double speed run it at normal speed.",
		"Those games slow down, and pictures with many colours break up. Others are not affected."},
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

// the lowest bit of the option
static Uint32 _FirstBit(const EmuOptionT *pOption)
{
	return pOption->uMask & (~pOption->uMask + 1);
}

const Char *EmuOptionGetValue(const EmuOptionT *pOption, Uint32 uHacks)
{
	Uint32 uFirst = _FirstBit(pOption);
	if (pOption->uMask == uFirst) return (uHacks & uFirst) ? "On" : "Off";
	if (uHacks & pOption->uMask & ~uFirst) return "All";
	return (uHacks & uFirst) ? "Safe" : "Off";
}

Uint32 EmuOptionStep(const EmuOptionT *pOption, Uint32 uHacks, Int32 iStep)
{
	Uint32 uFirst = _FirstBit(pOption), uBits = uHacks & pOption->uMask;
	if (pOption->uMask == uFirst) return uHacks ^ uFirst;
	uHacks &= ~pOption->uMask;
	if (iStep < 0) return uHacks | (!uBits ? pOption->uMask : (uBits & ~uFirst) ? uFirst : 0);
	return uHacks | (!uBits ? uFirst : (uBits & ~uFirst) ? 0 : pOption->uMask);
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
		Bool bFull = (nChars > 0 && pText[nChars - 1] == '+');
		const Char *pNext = pText + nChars;
		Int32 i;

		if (bFull) nChars--;

		if (nChars == 3 && !memcmp(pText, "all", 3)) uHacks |= EmuOptionGetAll(iPage);
		else if (!(nChars == 4 && !memcmp(pText, "none", 4)))
		{
			for (i = 0; i < EMUOPTION_NUM; i++)
			{
				const EmuOptionT *pOption = &_EmuOption_List[i];
				if (pOption->uPage != iPage || strlen(pOption->pArg) != nChars || memcmp(pText, pOption->pArg, nChars)) continue;
				uHacks |= bFull ? pOption->uMask : _FirstBit(pOption);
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
