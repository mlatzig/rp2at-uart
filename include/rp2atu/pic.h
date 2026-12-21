/* pic.h - one 8259A Programmable Interrupt Controller; the AT's two chips (master/slave over IRQ 2) are two
 * pic_t wired together in machine.c, which also answers the cascade part of INTA. Host-testable C11, no globals: all
 * state lives in the caller's pic_t.
 *
 * Scope: exactly the subset the BIOS and DOS actually use - edge-triggered inputs, the chip on its own (the cascade
 * lives in machine.c), 8086/8088 mode, fixed priority (IRQ0 highest, IRQ7 lowest), fully-nested interrupt
 * acceptance, OCW1 (mask), OCW2 non-specific/specific EOI, OCW3 IRR/ISR read select. Documented
 * simplifications/omissions:
 *   - Level-triggered mode (ICW1 bit 3, LTIM) is accepted but ignored: every input is treated as edge-triggered
 *     regardless of LTIM, matching how the 8259As in a real PC are wired (pic_set_irq's "level" parameter
 *     is just the current line level; only a 0->1 transition sets IRR, matching the documented interface).
 *   - Cascading (ICW1 SNGL=0, ICW3) is accepted syntactically (the init sequence still expects an ICW3 byte and
 *     consumes it) but has no effect inside the chip - machine.c does the cascade, so ICW3 is otherwise ignored.
 *   - Rotating priority (OCW2 bit 7) and special mask mode (OCW3 bits 5/6) are not implemented: priority is
 *     always fixed and special mask mode is always off. A control word that sets these bits still performs its
 *     EOI/read-select action, just without entering the unsupported mode.
 *   - The poll command (OCW3 bit 2) is not implemented; a write with that bit set still updates the read-back
 *     select bits (bits 0/1) if present, the poll request itself is a no-op.
 *   - Buffered mode (ICW4 BUF) and SFNM are accepted bits in ICW4 but have no effect (no slaves, nothing to
 *     buffer or special-fully-nest with).
 * pic_init() mimics a hardware RESET: IRR/ISR/line levels all 0, IMR = FFh (all masked, matching the 8259A
 * datasheet's documented reset state), read-back select = IRR, waiting for ICW1. A real BIOS always
 * reprograms the IMR via OCW1 before relying on any IRQ, so the exact reset value of IMR has no behavioural
 * effect on a correctly initialising caller; FFh is chosen so that a caller that forgets to unmask anything sees
 * no spurious interrupts instead of all of them.
 */
#ifndef RP2ATU_PIC_H
#define RP2ATU_PIC_H

#include <stdbool.h>
#include <stdint.h>

/* Where OCW3 last pointed a port-0 (20h) read: IRR (default after reset/ICW1) or ISR. */
typedef enum {
    PIC_READ_IRR = 0,
    PIC_READ_ISR = 1,
} pic_read_select_t;

/* Initialisation sequence state: which byte pic_write() expects next on the data port (21h). ICW1 itself always
 * arrives on the command port (20h, identified by bit 4 set) and is handled there regardless of this state. */
typedef enum {
    PIC_INIT_READY = 0, /* not initialising: 21h writes are OCW1 (IMR) */
    PIC_INIT_ICW2 = 1,
    PIC_INIT_ICW3 = 2,  /* only reached when ICW1's SNGL bit is 0 */
    PIC_INIT_ICW4 = 3,  /* only reached when ICW1's IC4 bit is 1 */
} pic_init_state_t;

typedef struct pic {
    uint8_t irr;           /* Interrupt Request Register: latched, edge-triggered request bits */
    uint8_t isr;            /* In-Service Register */
    uint8_t imr;             /* Interrupt Mask Register (OCW1) */
    uint8_t line_level;       /* current level of each IRQ input, for edge detection in pic_set_irq() */
    uint8_t vector_base;        /* ICW2 & F8h: vector = vector_base | irq */
    bool single;                 /* ICW1 SNGL bit, remembered to size the init sequence (ICW3 or not) */
    bool ic4;                     /* ICW1 IC4 bit, remembered to size the init sequence (ICW4 or not) */
    bool auto_eoi;                 /* ICW4 AEOI bit: pic_inta() never sets ISR, nothing to EOI afterwards */
    pic_read_select_t read_select;  /* OCW3 read-back select for port 0 (20h) reads */
    pic_init_state_t init_state;     /* next expected initialisation byte, see pic_init_state_t */
} pic_t;

void pic_init(pic_t *p);

/* port_lsb: 0 = 20h (command port), 1 = 21h (data port). Dispatches to ICW1-4, OCW1-3 as the 8259A would,
 * tracking the initialisation sequence in p->init_state. A data-port (21h) write that arrives while init_state
 * is PIC_INIT_READY is OCW1 (sets imr); any other combination follows the state table in pic.c. */
void pic_write(pic_t *p, uint8_t port_lsb, uint8_t v);

/* port_lsb: 0 = 20h (reads IRR or ISR, per the last OCW3 read-select), 1 = 21h (reads IMR). Takes a non-const
 * pointer to match the brief's interface exactly, even though reading never mutates *p. */
uint8_t pic_read(pic_t *p, uint8_t port_lsb);

/* Sets IRQ input irq's (0..7) current level. Edge-triggered: IRR is latched on a 0->1 transition; a continued
 * high level never changes IRR again. On a real 8259A the IR input must stay high until the
 * first INTA pulse - if it drops back to 0 before the request is acknowledged, the request is withdrawn (IRR
 * is cleared again), and if an INTA somehow still arrives for it regardless, the chip returns the default IR7
 * (spurious) vector instead, exactly as if nothing had ever been pending (see pic_inta()). This only matters if
 * a device deasserts its line before the CPU gets around to acknowledging it; the PC's own uses are unaffected
 * (IRQ0 in PIT mode 3 stays high for half a period, IRQ1 stays high until the keyboard's port 61h bit 7
 * acknowledge, both far longer than any realistic INTA latency). irq >= 8 is silently ignored (documented:
 * callers are expected to only use 0..7). */
void pic_set_irq(pic_t *p, unsigned irq, bool level);

/* True when the CPU's INTR line should be asserted: there is an unmasked IRR bit whose priority (IRQ0 highest)
 * is strictly higher than the highest-priority bit currently in ISR (fully-nested mode), or ISR is empty. */
bool pic_intr(const pic_t *p);

/* Interrupt acknowledge: the CPU's two INTA pulses, modelled as a single call. Finds the same request pic_intr()
 * would report, clears its IRR bit, sets its ISR bit (unless ICW4 AEOI was set - then the request is considered
 * immediately serviced and ISR is left clear), and returns its vector (vector_base | irq). If no request
 * actually qualifies anymore (pic_inta() called without a preceding true pic_intr(), or the request was masked
 * or outranked in between) this is the spurious-interrupt case: IRR/ISR are left untouched and the spurious
 * vector vector_base | 7 is returned, matching the 8259A's documented convention of treating IRQ7 as the
 * spurious slot. */
uint8_t pic_inta(pic_t *p);

#endif
