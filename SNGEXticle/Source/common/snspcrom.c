
#include "types.h"
#include "snspcrom.h"

//
// The start-up program of the sound cpu, at $FFC0-$FFFF: it receives a program from the SNES through
// the four ports and starts it.
//
// This is not the console's rom but a program of our own that keeps to the same protocol, as described
// in the public documentation of the sound cpu. Games also jump back into it, to $FFC0 or to $FFC9.
//

static const Uint8 _SNSPCRom_RomData[SNSPCROM_ROMSIZE] =
{
	// the zero page is cleared up to $EF, where the stack starts
	0xE8, 0x00,				// mov a,#$00
	0xCD, 0xEF,				// mov x,#$EF
	0xBD,					// mov sp,x
	0xC6,					// mov (x),a
	0x1D,					// dec x
	0xD0, 0xFC,				// bne -4
	// $FFC9: ready. The SNES reads $AA and $BB from ports 0 and 1
	0xE8, 0xAA,				// mov a,#$AA
	0x8D, 0xBB,				// mov y,#$BB
	0xDA, 0xF4,				// movw $F4,ya
	// it answers with $CC in port 0
	0xE8, 0xCC,				// mov a,#$CC
	0x2E, 0xF4, 0xFD,		// cbne $F4,-3
	// $FFD4: a block. Ports 2 and 3 are its address, port 1 is zero to start the program there. Port 0
	// is sent back when all have been read (this move leaves the flags of the one before it)
	0xBA, 0xF6,				// movw ya,$F6
	0xDA, 0x00,				// movw $00,ya
	0xEB, 0xF5,				// mov y,$F5
	0xFA, 0xF4, 0xF4,		// mov $F4,$F4
	0xF0, 0x19,				// beq start
	// the first byte comes with 0 in port 0
	0xEB, 0xF4,				// mov y,$F4
	0xD0, 0xFC,				// bne -4
	// $FFE3: not the number that is due. One further on starts the next block, the last one means wait
	0x7E, 0xF4,				// cmp y,$F4
	0x30, 0xED,				// bmi block
	// $FFE7: a byte: its number in port 0, the data in port 1. The number is sent back when it is stored
	0xDD,					// mov a,y
	0x2E, 0xF4, 0xF8,		// cbne $F4,other
	0xE4, 0xF5,				// mov a,$F5
	0xD7, 0x00,				// mov [$00]+y,a
	0xCB, 0xF4,				// mov $F4,y
	0xFC,					// inc y
	0xD0, 0xF3,				// bne byte
	0xAB, 0x01,				// inc $01
	0x2F, 0xEF,				// bra byte
	// $FFF8: start the program with a, x and y zero
	0xCD, 0x00,				// mov x,#$00
	0x7D,					// mov a,x
	0x1F, 0x00, 0x00,		// jmp [$0000+x]
	// the reset vector
	0xC0, 0xFF,
};


const Uint8 *SNSpcRomGetRomData(void)
{
	return _SNSPCRom_RomData;
}
