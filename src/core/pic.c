/* pic.c - one 8259A PIC; see rp2atu/pic.h for scope and simplifications. */
#include "rp2atu/pic.h"

#include "rp2atu/hot.h"

/* Lowest set bit's index (0 = highest priority, IRQ0), or 8 if v is 0 (never a valid IRQ index: callers only
 * use this result after checking v != 0, or accept 8 as "nothing in service" for the ISR priority baseline). */
DEV_HOT static unsigned pic_lowest_bit(uint8_t v)
{
    for (unsigned i = 0; i < 8u; i++)
        if (v & (uint8_t)(1u << i))
            return i;
    return 8u;
}

void pic_init(pic_t *p)
{
    p->irr = 0u;
    p->isr = 0u;
    p->imr = 0xFFu; /* see pic.h: matches the 8259A's documented reset state */
    p->line_level = 0u;
    p->vector_base = 0u;
    p->single = true;
    p->ic4 = false;
    p->auto_eoi = false;
    p->read_select = PIC_READ_IRR;
    p->init_state = PIC_INIT_READY;
}

static void pic_handle_icw1(pic_t *p, uint8_t v)
{
    p->irr = 0u;
    p->isr = 0u;
    p->imr = 0u; /* ICW1 unmasks everything; the BIOS always follows with its own OCW1 (pic.h) */
    p->read_select = PIC_READ_IRR;
    p->auto_eoi = false;
    p->single = (v & 0x02u) != 0u;
    p->ic4 = (v & 0x01u) != 0u;
    p->init_state = PIC_INIT_ICW2;
}

DEV_HOT static void pic_handle_ocw2(pic_t *p, uint8_t v)
{
    if ((v & 0x20u) == 0u)
        return; /* no EOI bit set: rotate-only/no-op commands are not used by this project, ignored */
    if (v & 0x40u) {
        /* specific EOI: bits 2:0 name the IRQ directly */
        p->isr &= (uint8_t)~(1u << (v & 0x07u));
    } else if (p->isr != 0u) {
        /* non-specific EOI: clear the highest-priority (lowest-numbered) bit currently in service */
        unsigned irq = pic_lowest_bit(p->isr);
        p->isr &= (uint8_t)~(1u << irq);
    }
}

static void pic_handle_ocw3(pic_t *p, uint8_t v)
{
    if (v & 0x02u) /* RR: bit 0 (RIS) selects ISR (1) or IRR (0) for the next port-0 read */
        p->read_select = (v & 0x01u) ? PIC_READ_ISR : PIC_READ_IRR;
    /* poll (bit 2) and special mask mode (bits 5/6) are not implemented, see pic.h */
}

DEV_HOT void pic_write(pic_t *p, uint8_t port_lsb, uint8_t v)
{
    if (port_lsb == 0u) {
        if (v & 0x10u) {
            pic_handle_icw1(p, v);
            return;
        }
        if (p->init_state != PIC_INIT_READY)
            return; /* a command-port write mid-initialisation other than ICW1: undefined, ignored */
        if (v & 0x08u)
            pic_handle_ocw3(p, v);
        else
            pic_handle_ocw2(p, v);
        return;
    }

    /* port_lsb == 1 (21h) */
    switch (p->init_state) {
    case PIC_INIT_ICW2:
        p->vector_base = v & 0xF8u;
        p->init_state = !p->single ? PIC_INIT_ICW3 : (p->ic4 ? PIC_INIT_ICW4 : PIC_INIT_READY);
        return;
    case PIC_INIT_ICW3:
        /* no slave to cascade to: the byte itself is ignored, see pic.h */
        p->init_state = p->ic4 ? PIC_INIT_ICW4 : PIC_INIT_READY;
        return;
    case PIC_INIT_ICW4:
        p->auto_eoi = (v & 0x02u) != 0u;
        p->init_state = PIC_INIT_READY;
        return;
    case PIC_INIT_READY:
    default:
        p->imr = v; /* OCW1 */
        return;
    }
}

DEV_HOT uint8_t pic_read(pic_t *p, uint8_t port_lsb)
{
    if (port_lsb == 1u)
        return p->imr;
    return (p->read_select == PIC_READ_ISR) ? p->isr : p->irr;
}

DEV_HOT void pic_set_irq(pic_t *p, unsigned irq, bool level)
{
    if (irq >= 8u)
        return;
    uint8_t bit = (uint8_t)(1u << irq);
    bool prev = (p->line_level & bit) != 0u;
    if (level)
        p->line_level |= bit;
    else
        p->line_level &= (uint8_t)~bit;
    if (level && !prev)
        p->irr |= bit; /* rising edge latches the request */
    else if (!level && prev)
        p->irr &= (uint8_t)~bit; /* falling edge before INTA withdraws an unserviced request */
}

/* Shared by pic_intr() and pic_inta(): the IRQ that would currently be acknowledged, or 8 if none qualifies
 * (masked out, or outranked by something already in service). */
DEV_HOT static unsigned pic_pending_request(const pic_t *p)
{
    uint8_t pending = p->irr & (uint8_t)~p->imr;
    if (pending == 0u)
        return 8u;
    unsigned req = pic_lowest_bit(pending);
    unsigned in_service = (p->isr == 0u) ? 8u : pic_lowest_bit(p->isr);
    return (req < in_service) ? req : 8u;
}

DEV_HOT bool pic_intr(const pic_t *p)
{
    return pic_pending_request(p) < 8u;
}

DEV_HOT uint8_t pic_inta(pic_t *p)
{
    unsigned irq = pic_pending_request(p);
    if (irq >= 8u)
        return (uint8_t)(p->vector_base | 0x07u); /* spurious: IRR/ISR untouched, see pic.h */
    uint8_t bit = (uint8_t)(1u << irq);
    p->irr &= (uint8_t)~bit;
    if (!p->auto_eoi)
        p->isr |= bit;
    return (uint8_t)(p->vector_base | irq);
}
