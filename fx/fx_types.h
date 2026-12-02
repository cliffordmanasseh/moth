#ifndef FX_TYPES_H
#define FX_TYPES_H

#ifndef PLAY
#define PLAY 0
#endif

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#if PLAY
#define FX_BLOCK_FRAMES    64
#else
#define FX_BLOCK_FRAMES    32
#endif
#define FX_SAMPLE_RATE     44100.0f
#define FX_HALF_RATE       22050.0f
#define FX_MAX_TRACKS      16

#if defined(__arm__) && !defined(BENCH_NO_RAMFUNC)
#define FX_RAMFUNC __attribute__((section(".ramfunc"), noinline))
#define FX_RAMCODE __attribute__((section(".ramfunc")))
#define FX_RAMFUNC_HI __attribute__((section(".ramfunc_hi"), noinline))
#define FX_RAMCODE_HI __attribute__((section(".ramfunc_hi")))
#define FX_INLINE  static inline __attribute__((always_inline))
#else
#define FX_RAMFUNC
#define FX_RAMCODE
#define FX_RAMFUNC_HI
#define FX_RAMCODE_HI
#define FX_INLINE  static inline
#endif

#endif /* FX_TYPES_H */
