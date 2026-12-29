/*
	types.h (PlayStation 2 / Emotion Engine)

	Platform header for a future PS2 (ps2sdk / ee-gcc) build.
	Defines the fixed-width types and alignment macros expected by the
	SNGEXticle core when CODE_PLATFORM == CODE_PS2.
*/

#ifndef _TYPES_H
#define _TYPES_H

#include <assert.h>
#include <stdint.h>
#include "gepdefs.h"

#ifndef CODE_PLATFORM
#define CODE_PLATFORM CODE_PS2
#endif

#ifndef ASSERT
#define ASSERT assert
#endif

#ifndef FALSE
#define FALSE 0
#endif

#ifndef TRUE
#define TRUE  (!FALSE)
#endif

typedef uint8_t			Uint8;
typedef int8_t			Int8;
typedef uint16_t		Uint16;
typedef int16_t			Int16;
// int rather than int32_t: newlib on MIPS defines int32_t as long, while
// the core assumes Int32 == int.
typedef unsigned int	Uint32;
typedef int				Int32;
typedef uint64_t		Uint64;
typedef int64_t			Int64;
#if defined(__GNUC__)
typedef unsigned int	Uint128 __attribute__((mode(TI)));
typedef int				Int128  __attribute__((mode(TI)));
#endif
typedef char			Char;
typedef unsigned char	Bool;
typedef float			Float32;
typedef double			Float64;

#define _ALIGN(__Align)	__attribute__((aligned(__Align)))
#define _INLINE			inline

#define PS2_CACHE_LINE	64
#define PS2_DMA_ALIGN	16

#endif
