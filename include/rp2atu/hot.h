/* hot.h - CPU_HOT / RENDER_HOT / DEV_HOT: placement of hot-path functions (CPU core,
 * guest memory cache, devices). */
#ifndef RP2ATU_HOT_H
#define RP2ATU_HOT_H

/* CPU_HOT marks the hot-path functions of the core (cpu_run and the helpers it calls per instruction, the cache's
 * bus callbacks). Empty on the host. A Pico build defines RP2AT_CPU_HOT_RAM for the core to place them in
 * RAM via the section the Pico SDK's linker script copies there (same as its __not_in_flash_func), without the
 * core including any SDK header. */
#if defined(RP2AT_CPU_HOT_RAM) && defined(__GNUC__)
#define CPU_HOT __attribute__((section(".time_critical.rp2at_cpu")))
#else
#define CPU_HOT
#endif

/* CPU_COLD marks the rare branches of hot functions moved out of line (segment checks): never inlined,
 * so the fast path keeps a lean frame. Not CPU_HOT - on the Pico they stay in flash. Empty without GCC/Clang. */
#if defined(__GNUC__)
#define CPU_COLD __attribute__((noinline, cold))
#else
#define CPU_COLD
#endif

/* RENDER_HOT marks per-line rendering functions that must not stall on flash (none in this text-only machine; the
 * macro is kept). A Pico build defines RP2AT_RENDER_HOT_RAM to place them in RAM (same mechanism as CPU_HOT, own
 * section name). Empty on the host. */
#if defined(RP2AT_RENDER_HOT_RAM) && defined(__GNUC__)
#define RENDER_HOT __attribute__((section(".time_critical.rp2at_render")))
#else
#define RENDER_HOT
#endif

/* DEV_HOT marks the device functions on the guest's hot
 * paths that are not CPU code: the port dispatch and the device time keeping that run at every port access (PIT, PIC,
 * CMOS, the rt clock). A board build defines RP2AT_DEV_HOT_RAM to place them in RAM (same mechanism as CPU_HOT, own
 * section name). Empty on the host. */
#if defined(RP2AT_DEV_HOT_RAM) && defined(__GNUC__)
#define DEV_HOT __attribute__((section(".time_critical.rp2at_dev")))
#else
#define DEV_HOT
#endif

/* TERM_HOT (rp2at-uart U1 task 2) marks the terminal path that core 1 runs while the guest runs on core 0: the text
 * snapshot (ru_cga_card_snapshot and the CRTC getters it calls), the diff (ru_vt_out_step, put_char, ru_cp437_utf8) and
 * term_in. In flash they would share the XIP cache with core 0 (CPUBENCH -4 % in a board run). A board
 * build defines RP2ATU_TERM_HOT_RAM to place them in RAM (same mechanism as CPU_HOT, own section name). Empty on the
 * host. */
#if defined(RP2ATU_TERM_HOT_RAM) && defined(__GNUC__)
#define TERM_HOT __attribute__((section(".time_critical.ru_term")))
#else
#define TERM_HOT
#endif

/* DEV_COLD: a rare branch of a DEV_HOT function kept out of line - and so in flash - to keep the RAM copy small
 * (e.g. the CMOS clock's once-per-second calendar step). Empty without GCC/Clang. */
#if defined(__GNUC__)
#define DEV_COLD __attribute__((noinline, cold))
#else
#define DEV_COLD
#endif

/* RENDER_INLINE forces inlining of small per-line helpers that are called with constant arguments (e.g. a render
 * loop body specialised per mode), so the constants fold away; plain inline without GCC/Clang. */
#if defined(__GNUC__)
#define RENDER_INLINE inline __attribute__((always_inline))
#else
#define RENDER_INLINE inline
#endif

#endif
