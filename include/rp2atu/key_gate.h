/* key_gate.h - backpressure gate for the terminal's key input (rp2at-uart U1). Header-only core C,
 * no SDK.
 *
 * Core 1 hands a received UART byte to term_in only while the key ring has room for every code one byte can make
 * (TERM_CORE1_KEY_ROOM). That holds bytes back while core 0 is merely slow. But a hung guest that no longer reads the
 * keyboard fills the machine's queue, then the key ring; core 1 would stop reading the RX ring for good, it fills, and
 * Ctrl+] b (the only reset path) could never arrive. So the backpressure holds only while core 0 makes progress: if
 * the ring has been short of room for longer than `stall_us` with its tail (core 0's read index) unchanged, the gate
 * opens anyway - bytes go to term_in, codes that do not fit are dropped (and counted by the caller), Ctrl+] r/b work.
 * Any move of the tail closes the gate again and restarts the clock. */
#ifndef RP2ATU_KEY_GATE_H
#define RP2ATU_KEY_GATE_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t tail;     /* key ring tail seen last */
    uint64_t since_us; /* last time the tail moved or the ring had room */
    bool stalled;      /* the gate is open only because core 0 stalled */
} ru_key_gate_t;

static inline void ru_key_gate_init(ru_key_gate_t *g, uint32_t tail, uint64_t now_us)
{
    g->tail = tail;
    g->since_us = now_us;
    g->stalled = false;
}

/* true = core 1 may hand the next byte to term_in. free = free slots of the key ring, tail = its tail (read by the
 * consumer), room = slots needed for one byte, stall_us = how long a short ring with an unchanged tail is tolerated. */
static inline bool ru_key_gate_open(ru_key_gate_t *g, uint32_t free, uint32_t tail, uint64_t now_us, uint32_t room,
                                    uint64_t stall_us)
{
    if (tail != g->tail) {
        g->tail = tail;
        g->since_us = now_us;
        g->stalled = false;
    }
    if (free >= room) {
        g->since_us = now_us;
        g->stalled = false;
        return true;
    }
    if (now_us - g->since_us > stall_us) {
        g->stalled = true;
        return true;
    }
    return false;
}

#endif
