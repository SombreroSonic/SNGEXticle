
#ifndef _SNCPU_C_H
#define _SNCPU_C_H

#include "sncpu.h"

Int32 SNCPUExecute_C(SNCpuT *pCpu);

// the same with the speed hacks in SNCpuT::uHacks
Int32 SNCPUExecute_Fast(SNCpuT *pCpu);

#endif
