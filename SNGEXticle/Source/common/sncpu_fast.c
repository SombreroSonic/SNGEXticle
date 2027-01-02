//
// The cpu core with speed hacks: the same source, compiled a second time, so that the normal core
// does not become any slower (see SNCPU_FAST in sncpu_c.c).
//

#define SNCPU_FAST 1
#include "sncpu_c.c"
