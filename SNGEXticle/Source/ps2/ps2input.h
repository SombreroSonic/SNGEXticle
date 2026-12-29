//
// PS2 input: the controllers in the two ports.
//

#ifndef _PS2INPUT_H
#define _PS2INPUT_H

#include "types.h"

#define PS2INPUT_PORTS	2

// the buttons, as the controller reports them
#define PS2BTN_SELECT	0x0001
#define PS2BTN_L3		0x0002
#define PS2BTN_R3		0x0004
#define PS2BTN_START	0x0008
#define PS2BTN_UP		0x0010
#define PS2BTN_RIGHT	0x0020
#define PS2BTN_DOWN		0x0040
#define PS2BTN_LEFT		0x0080
#define PS2BTN_L2		0x0100
#define PS2BTN_R2		0x0200
#define PS2BTN_L1		0x0400
#define PS2BTN_R1		0x0800
#define PS2BTN_TRIANGLE	0x1000
#define PS2BTN_CIRCLE	0x2000
#define PS2BTN_CROSS	0x4000
#define PS2BTN_SQUARE	0x8000

struct Ps2PadT
{
	Bool	bConnected;
	Uint32	uButtons;		// PS2BTN_*, held now
	Uint8	uLeftX, uLeftY;	// left stick; 128 is the middle, also if there is none
};

void	Ps2InputInit();

// reads a controller; it can be plugged in and out at any time
void	Ps2InputRead(int iPort, Ps2PadT *pPad);

#endif
