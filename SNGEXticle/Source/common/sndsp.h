

#ifndef _SNDSP_H
#define _SNDSP_H

class ISNDSP
{
public:
	virtual void Reset()=0;
	virtual void WriteData(Uint32 uAddr, Uint8 uData)=0;
	virtual Uint8 ReadData(Uint32 uAddr)=0;
	virtual Uint8 ReadStatus(Uint32 uAddr)=0;

	// save states: the chip's registers and internal memory
	virtual Uint32 GetStateSize()=0;
	virtual void SaveState(Uint8 *pState)=0;
	virtual void RestoreState(const Uint8 *pState)=0;
};

#endif
