/* test/unit/test_pic.c - 8259A PIC (rp2atu/pic.h) unit tests. */
#include "rp2atu/pic.h"
#include "test_suites.h"
#include "unity.h"

/* ICW1: edge-triggered, single, IC4=1 -> bits: D4=1 D3=0(edge) D2=0 D1=1(SNGL) D0=1(IC4) = 0001_0011b */
#define ICW1_EDGE_SINGLE_IC4 0x13u
#define ICW1_EDGE_CASCADE_IC4 0x11u /* same but SNGL=0: expects an ICW3 byte too */

static void program_xt_bios(pic_t *p, uint8_t vector_base, uint8_t imr)
{
    pic_write(p, 0, ICW1_EDGE_SINGLE_IC4);
    pic_write(p, 1, vector_base);          /* ICW2 */
    pic_write(p, 1, 0x01u);                /* ICW4: 8086 mode, no AEOI */
    pic_write(p, 1, imr);                  /* OCW1 */
}

static void test_pic_init_matches_xt_bios_sequence(void)
{
    pic_t p;
    pic_init(&p);
    program_xt_bios(&p, 0x08u, 0xFCu); /* unmask IRQ0 (timer) and IRQ1 (keyboard) only */

    TEST_ASSERT_FALSE(pic_intr(&p));
    pic_set_irq(&p, 0, true); /* rising edge: timer tick */
    TEST_ASSERT_TRUE(pic_intr(&p));
    uint8_t vec = pic_inta(&p);
    TEST_ASSERT_EQUAL_UINT8(0x08u, vec); /* vector_base | irq 0 */
    TEST_ASSERT_FALSE(pic_intr(&p));     /* ISR now holds IRQ0, IRR was cleared on ack */

    pic_write(&p, 0, 0x20u); /* OCW2: non-specific EOI */
    TEST_ASSERT_FALSE(pic_intr(&p));
}

static void test_pic_cascade_init_consumes_icw3(void)
{
    pic_t p;
    pic_init(&p);
    pic_write(&p, 0, ICW1_EDGE_CASCADE_IC4); /* SNGL=0: ICW3 expected before ICW4 */
    pic_write(&p, 1, 0x08u);                 /* ICW2 */
    pic_write(&p, 1, 0x00u);                 /* ICW3: no slaves, ignored */
    pic_write(&p, 1, 0x01u);                 /* ICW4 */
    pic_write(&p, 1, 0x00u);                 /* OCW1: unmask everything */

    pic_set_irq(&p, 3, true);
    TEST_ASSERT_TRUE(pic_intr(&p));
    TEST_ASSERT_EQUAL_UINT8(0x0Bu, pic_inta(&p));
}

/* Two chips wired as on the AT: the slave's INT output drives the master's IRQ 2; the INTA of a master
 * IRQ 2 is answered by the slave. The machine does the wiring (machine.c) - here it is done by hand with the AT
 * BIOS's initialisation words (master 11h/08h/04h/01h, slave 11h/70h/02h/01h). */
static void test_pic_two_chips_cascaded_by_hand(void)
{
    pic_t master, slave;
    pic_init(&master);
    pic_init(&slave);
    pic_write(&master, 0, ICW1_EDGE_CASCADE_IC4);
    pic_write(&master, 1, 0x08u);
    pic_write(&master, 1, 0x04u); /* ICW3: slave on IR2 */
    pic_write(&master, 1, 0x01u);
    pic_write(&master, 1, 0x00u);
    pic_write(&slave, 0, ICW1_EDGE_CASCADE_IC4);
    pic_write(&slave, 1, 0x70u);
    pic_write(&slave, 1, 0x02u);  /* ICW3: slave ID 2 */
    pic_write(&slave, 1, 0x01u);
    pic_write(&slave, 1, 0x00u);
    TEST_ASSERT_EQUAL_INT(PIC_INIT_READY, master.init_state);
    TEST_ASSERT_EQUAL_INT(PIC_INIT_READY, slave.init_state);
    TEST_ASSERT_FALSE(master.single);
    TEST_ASSERT_FALSE(slave.single);

    pic_set_irq(&slave, 0, true); /* IRQ 8 */
    TEST_ASSERT_TRUE(pic_intr(&slave));
    pic_set_irq(&master, 2, pic_intr(&slave));
    TEST_ASSERT_TRUE(pic_intr(&master));
    TEST_ASSERT_EQUAL_UINT8(0x0Au, pic_inta(&master)); /* IR2: the slave supplies the vector */
    TEST_ASSERT_EQUAL_UINT8(0x70u, pic_inta(&slave));
    pic_set_irq(&master, 2, pic_intr(&slave));
    TEST_ASSERT_FALSE(pic_intr(&master));
    TEST_ASSERT_EQUAL_HEX8(0x04u, master.isr);
    TEST_ASSERT_EQUAL_HEX8(0x01u, slave.isr);
    pic_write(&slave, 0, 0x20u);
    pic_write(&master, 0, 0x20u);
    TEST_ASSERT_EQUAL_HEX8(0x00u, master.isr);
    TEST_ASSERT_EQUAL_HEX8(0x00u, slave.isr);
}

static void test_pic_edge_triggered_level_held_high_is_not_a_second_request(void)
{
    pic_t p;
    pic_init(&p);
    program_xt_bios(&p, 0x08u, 0x00u); /* unmask everything */

    pic_set_irq(&p, 1, true); /* rising edge */
    uint8_t vec = pic_inta(&p);
    TEST_ASSERT_EQUAL_UINT8(0x09u, vec);
    pic_write(&p, 0, 0x20u); /* EOI */

    /* The line is still high (no edge since) - no new request should appear. */
    TEST_ASSERT_FALSE(pic_intr(&p));
    pic_set_irq(&p, 1, true); /* still high: calling again with the same level is not an edge */
    TEST_ASSERT_FALSE(pic_intr(&p));

    /* Only a fresh 0->1 transition latches a new request. */
    pic_set_irq(&p, 1, false);
    TEST_ASSERT_FALSE(pic_intr(&p));
    pic_set_irq(&p, 1, true);
    TEST_ASSERT_TRUE(pic_intr(&p));
}

static void test_pic_fixed_priority_irq0_beats_irq2(void)
{
    pic_t p;
    pic_init(&p);
    program_xt_bios(&p, 0x08u, 0x00u);

    pic_set_irq(&p, 2, true);
    pic_set_irq(&p, 0, true);
    TEST_ASSERT_TRUE(pic_intr(&p));
    TEST_ASSERT_EQUAL_UINT8(0x08u, pic_inta(&p)); /* IRQ0 serviced first despite arriving second */

    /* IRQ2 is outranked while IRQ0 (higher priority) is in service: fully-nested mode blocks it. */
    TEST_ASSERT_FALSE(pic_intr(&p));

    pic_write(&p, 0, 0x20u); /* EOI IRQ0 */
    TEST_ASSERT_TRUE(pic_intr(&p));
    TEST_ASSERT_EQUAL_UINT8(0x0Au, pic_inta(&p)); /* now IRQ2 gets through */
}

static void test_pic_higher_priority_can_nest_over_lower_in_service(void)
{
    pic_t p;
    pic_init(&p);
    program_xt_bios(&p, 0x08u, 0x00u);

    pic_set_irq(&p, 5, true);
    TEST_ASSERT_EQUAL_UINT8(0x0Du, pic_inta(&p)); /* IRQ5 now in service */

    pic_set_irq(&p, 1, true); /* higher priority than IRQ5: must interrupt it */
    TEST_ASSERT_TRUE(pic_intr(&p));
    TEST_ASSERT_EQUAL_UINT8(0x09u, pic_inta(&p));

    /* IRQ1's EOI (specific) uncovers IRQ5 again, still in service. */
    pic_write(&p, 0, 0x61u); /* OCW2 specific EOI, level 1 */
    TEST_ASSERT_FALSE(pic_intr(&p));
    pic_write(&p, 0, 0x65u); /* specific EOI, level 5 */
    TEST_ASSERT_FALSE(pic_intr(&p));
}

static void test_pic_mask_blocks_intr_but_keeps_irr(void)
{
    pic_t p;
    pic_init(&p);
    program_xt_bios(&p, 0x08u, 0xFFu); /* everything masked */

    pic_set_irq(&p, 4, true);
    TEST_ASSERT_FALSE(pic_intr(&p));
    TEST_ASSERT_EQUAL_UINT8(0x10u, pic_read(&p, 0)); /* IRR still latched the request */

    pic_write(&p, 1, 0xEFu); /* OCW1: unmask IRQ4 only */
    TEST_ASSERT_TRUE(pic_intr(&p));
    TEST_ASSERT_EQUAL_UINT8(0x0Cu, pic_inta(&p));
}

static void test_pic_ocw3_selects_irr_or_isr_read(void)
{
    pic_t p;
    pic_init(&p);
    program_xt_bios(&p, 0x08u, 0x00u);

    pic_set_irq(&p, 3, true);
    pic_set_irq(&p, 6, true);
    TEST_ASSERT_EQUAL_UINT8(0x48u, pic_read(&p, 0)); /* default read-back select is IRR: bits 3 and 6 */

    pic_inta(&p); /* services IRQ3 (highest of the two pending) */
    pic_write(&p, 0, 0x0Bu); /* OCW3: RR=1, RIS=1 -> select ISR */
    TEST_ASSERT_EQUAL_UINT8(0x08u, pic_read(&p, 0)); /* ISR: only IRQ3 in service */

    pic_write(&p, 0, 0x0Au); /* OCW3: RR=1, RIS=0 -> back to IRR */
    TEST_ASSERT_EQUAL_UINT8(0x40u, pic_read(&p, 0)); /* IRR: IRQ3 was cleared on ack, IRQ6 still pending */
}

static void test_pic_imr_read_is_ocw1(void)
{
    pic_t p;
    pic_init(&p);
    program_xt_bios(&p, 0x08u, 0x5Au);
    TEST_ASSERT_EQUAL_UINT8(0x5Au, pic_read(&p, 1));
}

static void test_pic_spurious_when_inta_without_pending_request(void)
{
    pic_t p;
    pic_init(&p);
    program_xt_bios(&p, 0x08u, 0x00u);

    TEST_ASSERT_FALSE(pic_intr(&p));
    uint8_t vec = pic_inta(&p); /* nothing pending: spurious */
    TEST_ASSERT_EQUAL_UINT8(0x0Fu, vec); /* vector_base | 7 */
    TEST_ASSERT_EQUAL_UINT8(0x00u, pic_read(&p, 0)); /* IRR untouched */

    pic_write(&p, 0, 0x0Bu); /* select ISR */
    TEST_ASSERT_EQUAL_UINT8(0x00u, pic_read(&p, 0)); /* ISR untouched either */
}

static void test_pic_auto_eoi_never_sets_isr(void)
{
    pic_t p;
    pic_init(&p);
    pic_write(&p, 0, ICW1_EDGE_SINGLE_IC4);
    pic_write(&p, 1, 0x08u);
    pic_write(&p, 1, 0x03u); /* ICW4: 8086 mode + AEOI */
    pic_write(&p, 1, 0x00u); /* OCW1: unmask everything */

    pic_set_irq(&p, 0, true);
    TEST_ASSERT_EQUAL_UINT8(0x08u, pic_inta(&p));
    pic_write(&p, 0, 0x0Bu); /* select ISR */
    TEST_ASSERT_EQUAL_UINT8(0x00u, pic_read(&p, 0)); /* AEOI: never appears in service */

    /* A lower-priority IRQ is therefore immediately deliverable too (nothing blocks it). */
    pic_set_irq(&p, 3, true);
    TEST_ASSERT_TRUE(pic_intr(&p));
}

static void test_pic_line_falling_before_inta_withdraws_request(void)
{
    /* On a real 8259A the IR line must stay high until the first INTA pulse, or the request
     * is withdrawn and a later INTA (if one somehow still arrives) returns the spurious vector instead. */
    pic_t p;
    pic_init(&p);
    program_xt_bios(&p, 0x08u, 0x00u);

    pic_set_irq(&p, 2, true);
    TEST_ASSERT_TRUE(pic_intr(&p));
    pic_set_irq(&p, 2, false); /* line drops before the CPU gets around to acknowledging it */
    TEST_ASSERT_FALSE(pic_intr(&p));
    TEST_ASSERT_EQUAL_UINT8(0x00u, pic_read(&p, 0)); /* IRR: withdrawn, not just masked */

    uint8_t vec = pic_inta(&p); /* an INTA arrives anyway (e.g. already in flight when the line dropped) */
    TEST_ASSERT_EQUAL_UINT8(0x0Fu, vec); /* spurious: vector_base | 7, as if nothing had ever been pending */
    TEST_ASSERT_EQUAL_UINT8(0x00u, p.isr);

    /* A fresh edge afterwards still works normally. */
    pic_set_irq(&p, 2, true);
    TEST_ASSERT_TRUE(pic_intr(&p));
    TEST_ASSERT_EQUAL_UINT8(0x0Au, pic_inta(&p));
}

static void test_pic_nonspecific_eoi_with_several_isr_bits_clears_highest_only(void)
{
    pic_t p;
    pic_init(&p);
    program_xt_bios(&p, 0x08u, 0x00u);

    /* Three nested requests in service at once (fully-nested mode: each successively higher-priority IRQ
     * interrupts the previous one, so all three stay in ISR simultaneously). */
    pic_set_irq(&p, 5, true);
    TEST_ASSERT_EQUAL_UINT8(0x0Du, pic_inta(&p));
    pic_set_irq(&p, 2, true);
    TEST_ASSERT_EQUAL_UINT8(0x0Au, pic_inta(&p));
    pic_set_irq(&p, 0, true);
    TEST_ASSERT_EQUAL_UINT8(0x08u, pic_inta(&p));
    TEST_ASSERT_EQUAL_UINT8(0x25u, p.isr); /* bits 0, 2, 5 */

    pic_write(&p, 0, 0x20u); /* non-specific EOI: must clear only the highest-priority (lowest-numbered) bit */
    TEST_ASSERT_EQUAL_UINT8(0x24u, p.isr); /* bit 0 cleared, bits 2 and 5 remain */

    pic_write(&p, 0, 0x20u); /* non-specific EOI again: next-highest (bit 2) */
    TEST_ASSERT_EQUAL_UINT8(0x20u, p.isr);

    pic_write(&p, 0, 0x20u); /* and again: bit 5 */
    TEST_ASSERT_EQUAL_UINT8(0x00u, p.isr);
}

static void test_pic_icw1_reinitialises_mid_operation(void)
{
    pic_t p;
    pic_init(&p);
    program_xt_bios(&p, 0x08u, 0x00u);

    pic_set_irq(&p, 1, true);
    TEST_ASSERT_EQUAL_UINT8(0x09u, pic_inta(&p)); /* IRQ1 now in service, IMR = 0 */
    TEST_ASSERT_EQUAL_UINT8(0x02u, p.isr);

    /* A fresh ICW1 mid-operation (e.g. a BIOS re-init) must reset IRR/ISR/IMR and restart the sequence. */
    program_xt_bios(&p, 0x20u, 0xFFu); /* new vector base 0x20, everything masked */
    TEST_ASSERT_EQUAL_UINT8(0x00u, p.isr);
    TEST_ASSERT_EQUAL_UINT8(0xFFu, pic_read(&p, 1));
    TEST_ASSERT_FALSE(pic_intr(&p));

    pic_write(&p, 1, 0x00u); /* unmask everything under the new programming */
    pic_set_irq(&p, 1, false); /* line was left high from before: drop it so the next call is a real edge */
    pic_set_irq(&p, 1, true);
    TEST_ASSERT_EQUAL_UINT8(0x21u, pic_inta(&p)); /* new vector base in effect */
}

static void test_pic_out_of_range_irq_ignored(void)
{
    pic_t p;
    pic_init(&p);
    program_xt_bios(&p, 0x08u, 0x00u);
    pic_set_irq(&p, 9, true); /* documented: irq >= 8 is ignored */
    TEST_ASSERT_FALSE(pic_intr(&p));
}

void run_pic_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_pic_init_matches_xt_bios_sequence);
    RUN_TEST(test_pic_cascade_init_consumes_icw3);
    RUN_TEST(test_pic_two_chips_cascaded_by_hand);
    RUN_TEST(test_pic_edge_triggered_level_held_high_is_not_a_second_request);
    RUN_TEST(test_pic_fixed_priority_irq0_beats_irq2);
    RUN_TEST(test_pic_higher_priority_can_nest_over_lower_in_service);
    RUN_TEST(test_pic_mask_blocks_intr_but_keeps_irr);
    RUN_TEST(test_pic_ocw3_selects_irr_or_isr_read);
    RUN_TEST(test_pic_imr_read_is_ocw1);
    RUN_TEST(test_pic_spurious_when_inta_without_pending_request);
    RUN_TEST(test_pic_auto_eoi_never_sets_isr);
    RUN_TEST(test_pic_line_falling_before_inta_withdraws_request);
    RUN_TEST(test_pic_nonspecific_eoi_with_several_isr_bits_clears_highest_only);
    RUN_TEST(test_pic_icw1_reinitialises_mid_operation);
    RUN_TEST(test_pic_out_of_range_irq_ignored);
}
