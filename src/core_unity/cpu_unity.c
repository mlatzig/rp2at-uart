/* cpu_unity.c - unity build of the CPU core: every src/core/cpu*.c in one translation unit, so the
 * compiler can inline across the former file boundaries (ModRM decode, ALU, stack/memory helpers, cycle table)
 * into cpu_run. Used for the optimised builds (rp2atu_core_opt on the host, rp2atu_core_board for the firmware).
 * This file lives outside src/core/ on purpose: the GLOB src/core/<all>.c of rp2atu_core must not pick it up next
 * to the individual files (duplicate symbols). New cpu*.c files have to be added here as well. */
#include "../core/cpu.c"
#include "../core/cpu_186.c"
#include "../core/cpu_286.c"
#include "../core/cpu_286_pm.c"
#include "../core/cpu_alu.c"
#include "../core/cpu_bcd.c"
#include "../core/cpu_cycles.c"
#include "../core/cpu_ea.c"
#include "../core/cpu_exec.c"
#include "../core/cpu_muldiv.c"
#include "../core/cpu_string.c"

/* Board layout guard (U1): the Cortex-M0+ reaches a struct field with an immediate offset
 * only up to 31 (byte), 62 (halfword) and 124 (word); a hot field beyond costs an extra register per access. The hot
 * set (U1 task 3 report): ip/flags (halfwords), prefix_class/win_ptr (pointers) and the bus callbacks of every memory
 * and I/O access (ctx .. inta). Not covered: bus.fetch_window (128) and bus.window_gen (132) - read once per window
 * refill / per instruction in cpu_run, where the compiler keeps them in registers; the layout stays as it is. New
 * fields go to the end of cpu_t. */
#if defined(__arm__)
#include <stddef.h>
_Static_assert(offsetof(cpu_t, ip) <= 62u, "cpu_t.ip beyond the M0+ halfword offset");
_Static_assert(offsetof(cpu_t, flags) <= 62u, "cpu_t.flags beyond the M0+ halfword offset");
_Static_assert(offsetof(cpu_t, prefix_class) <= 124u, "cpu_t.prefix_class beyond the M0+ word offset");
_Static_assert(offsetof(cpu_t, win_ptr) <= 124u, "cpu_t.win_ptr beyond the M0+ word offset");
_Static_assert(offsetof(cpu_t, bus) + offsetof(cpu_bus_t, write16) <= 124u, "cpu_t.bus.write16 beyond the M0+ word offset");
_Static_assert(offsetof(cpu_t, bus) + offsetof(cpu_bus_t, inta) <= 124u, "cpu_t.bus.inta beyond the M0+ word offset");
#endif
