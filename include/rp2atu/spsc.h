/* spsc.h - single-producer / single-consumer byte ring (rp2at-uart U1 task 2). Header-only core C, no SDK.
 *
 * One producer (one core or one interrupt handler) writes, one consumer (another core, or the thread under that
 * handler) reads. head is written only by the producer, tail only by the consumer; both count up freely (uint32
 * wrap-around) and are masked with size - 1, so size must be a power of two (2..2^31) and count = head - tail.
 *
 * Memory order (RP2040: two Cortex-M0+ cores, no caches, but the compiler and the bus may reorder): the producer
 * stores the data, then RU_SPSC_BARRIER, then head; the consumer reads head, RU_SPSC_BARRIER, the data, RU_SPSC_BARRIER,
 * then tail (the slot is free only once the data was read). On ARM the barrier is a `dmb` (as the SDK's __dmb()); on
 * the host it is a compiler barrier only (the host tests are single-threaded). */
#ifndef RP2ATU_SPSC_H
#define RP2ATU_SPSC_H

#include <stdbool.h>
#include <stdint.h>

#if defined(__arm__)
#define RU_SPSC_BARRIER() __asm volatile("dmb" ::: "memory")
#else
#define RU_SPSC_BARRIER() __asm__ volatile("" ::: "memory")
#endif

typedef struct {
    volatile uint32_t head; /* producer: next slot to write (free-running) */
    volatile uint32_t tail; /* consumer: next slot to read (free-running) */
    uint32_t mask;          /* size - 1 */
    uint8_t *buf;
} ru_spsc_t;

/* size: power of two >= 2. false (ring unusable) otherwise. */
static inline bool ru_spsc_init(ru_spsc_t *r, uint8_t *buf, uint32_t size)
{
    r->head = 0;
    r->tail = 0;
    r->buf = buf;
    if (buf == 0 || size < 2u || (size & (size - 1u)) != 0u) {
        r->mask = 0;
        return false;
    }
    r->mask = size - 1u;
    return true;
}

static inline uint32_t ru_spsc_size(const ru_spsc_t *r)
{
    return r->mask + 1u;
}

/* bytes in the ring (exact for the consumer, a lower bound for the producer) */
static inline uint32_t ru_spsc_count(const ru_spsc_t *r)
{
    return r->head - r->tail;
}

/* free slots (exact for the producer, a lower bound for the consumer) */
static inline uint32_t ru_spsc_free(const ru_spsc_t *r)
{
    return ru_spsc_size(r) - ru_spsc_count(r);
}

/* producer: one byte; false = full (nothing written) */
static inline bool ru_spsc_push(ru_spsc_t *r, uint8_t b)
{
    uint32_t h = r->head;
    if (h - r->tail > r->mask)
        return false;
    r->buf[h & r->mask] = b;
    RU_SPSC_BARRIER();
    r->head = h + 1u;
    return true;
}

/* producer: up to n bytes; returns the number written */
static inline uint32_t ru_spsc_write(ru_spsc_t *r, const uint8_t *src, uint32_t n)
{
    uint32_t h = r->head;
    uint32_t room = ru_spsc_size(r) - (h - r->tail);
    if (n > room)
        n = room;
    for (uint32_t i = 0; i < n; i++)
        r->buf[(h + i) & r->mask] = src[i];
    RU_SPSC_BARRIER();
    r->head = h + n;
    return n;
}

/* consumer: one byte; false = empty */
static inline bool ru_spsc_pop(ru_spsc_t *r, uint8_t *b)
{
    uint32_t t = r->tail;
    if (r->head == t)
        return false;
    RU_SPSC_BARRIER();
    *b = r->buf[t & r->mask];
    RU_SPSC_BARRIER();
    r->tail = t + 1u;
    return true;
}

/* consumer: up to n bytes; returns the number read */
static inline uint32_t ru_spsc_read(ru_spsc_t *r, uint8_t *dst, uint32_t n)
{
    uint32_t t = r->tail;
    uint32_t avail = r->head - t;
    if (n > avail)
        n = avail;
    RU_SPSC_BARRIER();
    for (uint32_t i = 0; i < n; i++)
        dst[i] = r->buf[(t + i) & r->mask];
    RU_SPSC_BARRIER();
    r->tail = t + n;
    return n;
}

/* consumer: the readable bytes that lie in one piece from the tail (*p points to them); 0 = empty. Release them with
 * ru_spsc_consume. */
static inline uint32_t ru_spsc_peek(ru_spsc_t *r, const uint8_t **p)
{
    uint32_t t = r->tail;
    uint32_t avail = r->head - t;
    uint32_t i = t & r->mask;
    uint32_t to_end = ru_spsc_size(r) - i;
    RU_SPSC_BARRIER();
    *p = &r->buf[i];
    return avail < to_end ? avail : to_end;
}

/* consumer: releases n bytes (n <= the last ru_spsc_peek / ru_spsc_count) */
static inline void ru_spsc_consume(ru_spsc_t *r, uint32_t n)
{
    RU_SPSC_BARRIER();
    r->tail = r->tail + n;
}

/* consumer: drops everything currently in the ring */
static inline void ru_spsc_clear(ru_spsc_t *r)
{
    RU_SPSC_BARRIER();
    r->tail = r->head;
}

#endif
