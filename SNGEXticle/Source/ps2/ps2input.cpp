//
// PS2 input: the controllers in the two ports.
//

#include <string.h>
#include <tamtypes.h>
#include <libpad.h>
#include "ps2input.h"

// a DualShock starts as a digital controller and is switched to its analog mode once it is ready
enum PortStateE
{
	PORT_NEW,
	PORT_SWITCHING,
	PORT_READY
};

static Uint8 _ALIGN(64) _PadBuffer[PS2INPUT_PORTS][256];
static PortStateE _eState[PS2INPUT_PORTS];
static Uint32 _uLastButtons[PS2INPUT_PORTS];

void Ps2InputInit()
{
	padInit(0);
	for (int iPort = 0; iPort < PS2INPUT_PORTS; iPort++)
	{
		_eState[iPort] = PORT_NEW;
		padPortOpen(iPort, 0, _PadBuffer[iPort]);
	}
}

static Bool _HasAnalogMode(int iPort)
{
	int nModes = padInfoMode(iPort, 0, PAD_MODETABLE, -1);
	for (int i = 0; i < nModes; i++)
	{
		if (padInfoMode(iPort, 0, PAD_MODETABLE, i) == PAD_TYPE_DUALSHOCK) return TRUE;
	}
	return FALSE;
}

void Ps2InputRead(int iPort, Ps2PadT *pPad)
{
	struct padButtonStatus Status;
	int iPadState = padGetState(iPort, 0);

	pPad->bConnected = FALSE;
	pPad->uButtons = 0;
	pPad->uLeftX = pPad->uLeftY = 128;

	if (iPadState == PAD_STATE_DISCONN || iPadState == PAD_STATE_ERROR)
	{
		_eState[iPort] = PORT_NEW;
		_uLastButtons[iPort] = 0;
		return;
	}
	pPad->bConnected = TRUE;
	if (iPadState != PAD_STATE_STABLE && iPadState != PAD_STATE_FINDCTP1)
	{
		// busy for a moment: nothing has changed
		pPad->uButtons = _uLastButtons[iPort];
		return;
	}

	if (_eState[iPort] == PORT_NEW && iPadState == PAD_STATE_STABLE)
	{
		_eState[iPort] = PORT_READY;
		if (_HasAnalogMode(iPort) && padSetMainMode(iPort, 0, PAD_MMODE_DUALSHOCK, PAD_MMODE_LOCK) == 1)
		{
			_eState[iPort] = PORT_SWITCHING;
		}
	} else
	if (_eState[iPort] == PORT_SWITCHING && padGetReqState(iPort, 0) != PAD_RSTAT_BUSY)
	{
		_eState[iPort] = PORT_READY;
	}

	memset(&Status, 0, sizeof(Status));
	if (padRead(iPort, 0, &Status) == 0)
	{
		pPad->uButtons = _uLastButtons[iPort];
		return;
	}
	pPad->uButtons = 0xFFFF ^ Status.btns;		// a 0 bit is a pressed button
	_uLastButtons[iPort] = pPad->uButtons;
	if ((Status.mode >> 4) == PAD_TYPE_DUALSHOCK)
	{
		pPad->uLeftX = Status.ljoy_h;
		pPad->uLeftY = Status.ljoy_v;
	}
}
