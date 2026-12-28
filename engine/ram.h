#ifndef ENGINE_RAM_H
#define ENGINE_RAM_H

#ifndef PLAY
#define PLAY 0
#endif

/* On the MK66 the audio render path and the sine table live in SRAM_L
 * (0x1FFF0000, 64 KiB), which is on the code bus and has single-cycle
 * instruction fetch.  The board startup copies .ramfunc there; host builds
 * compile the same code normally.
 *
 * Only the render entry points are noinline.  Helpers marked ENGINE_RAMCODE
 * may be inlined by the compiler (their code still lands in the caller's
 * .ramfunc).  Per-sample helpers are always_inline and have no section: if
 * they were out of line they would add a branch, register save and return to
 * every sample in the inner loop.
 */

#if defined(__arm__) && !defined(BENCH_NO_RAMFUNC)
#define ENGINE_RAMFUNC __attribute__((section(".ramfunc"), noinline))
#define ENGINE_RAMCODE __attribute__((section(".ramfunc")))
#define ENGINE_RAMDATA __attribute__((section(".ramfunc")))
#define ENGINE_RAMFUNC_HI __attribute__((section(".ramfunc_hi"), noinline))
#define ENGINE_RAMCODE_HI __attribute__((section(".ramfunc_hi")))
#define ENGINE_RAMDATA_HI __attribute__((section(".ramfunc_hi.data"), aligned(8)))
#else
#define ENGINE_RAMFUNC
#define ENGINE_RAMCODE
#define ENGINE_RAMDATA
#define ENGINE_RAMFUNC_HI
#define ENGINE_RAMCODE_HI
#define ENGINE_RAMDATA_HI
#endif

/* Cold, read-only tables that still belong in SRAM: the app link script
 * collects .data.osc (or any .data*) into SRAM_U and the startup copies it
 * from flash, outside the small SRAM_L .ramfunc window.  The benchmark keeps
 * the tables in flash: its SRAM budget is already full of engine instances. */
#if defined(__arm__) && defined(ENGINE_TABLES_SRAM)
#define ENGINE_SRAMDATA __attribute__((section(".data.osc")))
#else
#define ENGINE_SRAMDATA
#endif

#if defined(__arm__) && !defined(BENCH_NO_RAMFUNC)
#define ENGINE_INLINE static inline __attribute__((always_inline))
#else
#define ENGINE_INLINE static inline
#endif

/* The app and bench link scripts place .sdram_bss in SDRAM with NOLOAD;
 * the startup clears it, so cold pools cost no flash image bytes. */
#if defined(__arm__)
#define ENGINE_SDRAM __attribute__((section(".sdram_bss"), aligned(16)))
/* The 4 MB VIDEO window is nearly full; large cold buffers (the FILTER page's
 * per-track comb lines) go in the 20 MB project window instead.  The startup
 * does not clear .project_bss, so each owner clears its own buffer at init. */
#define ENGINE_SDRAM_PRJ __attribute__((section(".project_bss"), aligned(16)))
#else
#define ENGINE_SDRAM
#define ENGINE_SDRAM_PRJ
#endif

/* New engines/FX that are not in the original demo set can live in flash.  Keeping
 * them out of the 30 KiB SRAM_L window leaves room for the proven render
 * path; the integration report records the tradeoff. */
#define ENGINE_FLASHFUNC

/* Cold boot/UI/persistence helpers compiled for size on ARM (no section or
 * RAM-tier change). */
#if defined(__arm__)
#define ENGINE_COLD __attribute__((optimize("Os")))
#else
#define ENGINE_COLD
#endif

#endif
