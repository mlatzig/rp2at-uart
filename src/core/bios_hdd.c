/* U3 task 4: no USB stick drive, no AH=14h; the HDD_CACHE_RETRY loop of the NOR cache (hdd_cache.h), the box states
 * of C: and the "Saving C:" note.
 * bios_hdd.c - the fixed disk services of the BIOS: INT 13h for DL >= 80h, the hard disk count in 40:75h, the MBR read
 * of INT 19h (bios_disk.c) and the CMOS drive type of the POST. See bios.h for the callback protocol. Every access is
 * synchronous, inside the callback, like bios_disk.c.
 *
 * Drive: the machine's hard disk slot (machine_hdd) = 80h; there is no second hard disk (81h-FFh are "no such drive").
 * The geometry is the blockdev's (cylinders x heads x sectors per track; C: in the NOR 32 x 16 x 63 on 16 MB, 16 x 16 x
 * 63 on 8 MB, 15 x 16 x 32 on 4 MB - hdd_nor_geometry); a blockdev without geometry answers 80h (not ready).
 *
 * Every function stores its status in 40:74h and returns it in AH with CF = (status != 0); 40:41h (the floppy
 * status) is never touched. Exceptions: AH=01h, AH=08h, AH=15h and AH=41h (below), and a drive that does not exist:
 * AH = 01h, CF = 1, 40:74h unchanged (AH=00h: status 0, CF = 0; AH=15h: AH = 00h "no drive", CF = 0; AH=08h: see
 * there).
 *   AH=00h reset (also 09h init drive parameters, 0Dh alternate reset, 11h recalibrate): status 0 - there is no
 *     controller to reset.
 *   AH=01h: the status of the last operation (40:74h) in AH and AL, CF = status != 0, 40:74h unchanged.
 *   AH=02h read / 03h write / 04h verify: AL = count, CH = cylinder bits 0-7, CL bits 6-7 = cylinder bits 8-9, CL bits
 *     0-5 = sector (1-based), DH = head, ES:BX = buffer. Returns AL = sectors transferred. Checks, in order:
 *       AL = 0                                                          -> 01h
 *       no geometry                                                     -> 80h
 *       cylinder / head beyond the disk, sector 0 or > sectors per track -> 04h
 *     Unlike a floppy, a transfer runs on across heads and cylinders (the controller's multi-sector transfer); one
 *     running past the last sector of the disk transfers up to it and fails with 04h. A blockdev error stops the
 *     transfer with its status (hdd_cache: 03h write protected, 04h, 10h NOR read, 20h controller, CCh write fault,
 *     80h no C:), AL = sectors done. Verify reads the sectors (so a 10h shows) without storing them. No 09h "DMA
 *     boundary" (there is no DMA - like the XT-IDE BIOS; MS-DOS 6.22's IO.SYS hangs when it splits a transfer at a
 *     64 KB page for a disk with 63 sectors per track). ES:BX may point above 1 MB with A20 on.
 *   HDD_CACHE_RETRY (U3, hdd_cache.h): a write the cache cannot take yet (a set full of dirty lines, the dirty cap) is
 *     never reported to DOS. The callback leaves every register, the packet and 40:74h untouched and sets the live CF;
 *     the ROM's INT 13h stub (tools/mkbios.py: CLI / OUT / JNC done / STI / JMP back - no HLT, so a caller with the
 *     timer masked cannot hang) calls again; the spinning guest ends its machine slices as usual and the main loop
 *     runs hdd_cache_tick between them, which writes lines back. The
 *     repeated call resumes behind the sectors that already went in (bios_t.hdd_resume: the same write - start LBA,
 *     count, buffer - continues at its sector count; any other call forgets it). Starting over instead would make the
 *     earlier homes dirty again, and a small cache whose set must take several homes of the call could then refuse it
 *     forever. The cache never answers RETRY endlessly (a stuck erase gives 20h, a failed pass at the cap CCh).
 *   AH=08h parameters: AX = 0, CH/CL = the last cylinder (cylinders - 1: no diagnostic cylinder is held back) and
 *     sectors per track as for AH=02h, DH = heads - 1, DL = number of hard disks, CF = 0; BX, ES:DI unchanged.
 *     No such drive (or no geometry): AH = 01h (80h), CF = 1, CX = 0, DX = number of hard disks, 40:74h = that
 *     status (unlike the other functions for a drive that does not exist).
 *   AH=0Ch seek: CH/CL/DH as for AH=02h; status 0, or 40h (seek failed) for a cylinder or head beyond the disk.
 *   AH=10h test drive ready: status 0.
 *   AH=15h type: AH = 03h (fixed disk), CX:DX = cylinders x heads x sectors per track, CF = 0, 40:74h = 0.
 *   AH=41h BX=55AAh: extensions check - CF = 0, BX = AA55h, AH = 21h, CX = 0001h (address packet access); another BX:
 *     AH = 01h, CF = 1. 40:74h unchanged.
 *   AH=42h read / 43h write (AL = write flags, ignored) / 44h verify: DS:SI = address packet (00h size >= 10h, else
 *     01h; 02h word count, 04h buffer offset, 06h buffer segment, 08h qword LBA - a high dword != 0 is 04h): the
 *     sectors from that LBA, at most 127 per call, up to the end of the disk (beyond: 04h); the packet's count
 *     becomes the sectors done; errors as for AH=02h.
 *   AH=47h extended seek (part of subset 1 announced by AH=41h): DS:SI = packet as for 42h (size >= 10h,
 *     else 01h); status 0, 04h for an LBA beyond the disk; nothing moves.
 *   AH=48h: DS:SI = result buffer: 1Ah bytes - size 001Ah, flags 0002h (the CHS fields are valid), cylinders, heads,
 *     sectors per track (dwords), qword sectors, 512 bytes per sector.
 *   anything else (05h-07h format, 14h, 16h, ...): 01h, the other registers unchanged.
 * Status LED: every transfer is a drive access (ru_led_drive_begin/end, as A:).
 *
 * POST (bios_hdd_post): 40:75h = number of hard disks, 40:74h = 0, CMOS 12h/19h/1Bh-23h = C: as user type 47
 * (cmos_set_hdd, checksum recomputed), cleared without C:; then the platform's hdd_sync_request. */
#include <stddef.h>

#include "rp2atu/bios_internal.h"
#include "rp2atu/cmos.h"
#include "rp2atu/hdd_cache.h"
#include "rp2atu/led.h"

#define ST_OK 0x00u
#define ST_BAD_COMMAND 0x01u
#define ST_NOT_FOUND 0x04u
#define ST_SEEK_FAILED 0x40u
#define ST_NOT_READY 0x80u

#define BOOT_ADDR 0x7C00u
#define MAX_SECTORS 127u /* per AH=42h/43h/44h call */
#define NOTE_ROW 24u

typedef struct {
    const blockdev_t *bd;
    uint16_t cyl;
    uint8_t heads;
    uint8_t spt;
} hdd_geo_t;

enum { XFER_READ, XFER_WRITE, XFER_VERIFY };

/* The blockdev of drive dl, NULL if there is none. */
static const blockdev_t *hdd_unit(const bios_t *b, uint8_t dl)
{
    return dl == 0x80u ? machine_hdd(b->m) : NULL;
}

/* Geometry of an attached unit: ST_OK or ST_NOT_READY. */
static uint8_t hdd_geometry(const blockdev_t *bd, hdd_geo_t *g)
{
    bool wp = false;
    g->bd = bd;
    if (bd->geometry == NULL || !bd->geometry(bd->ctx, &g->cyl, &g->heads, &g->spt, &wp) || g->cyl == 0u ||
        g->heads == 0u || g->spt == 0u)
        return ST_NOT_READY;
    return ST_OK;
}

uint8_t bios_hdd_count(const bios_t *b)
{
    const blockdev_t *bd = machine_hdd(b->m);
    hdd_geo_t g;
    return bd != NULL && hdd_geometry(bd, &g) == ST_OK ? 1u : 0u;
}

static uint32_t total_sectors(const hdd_geo_t *g) { return (uint32_t)g->cyl * g->heads * g->spt; }

static void finish(bios_t *b, uint8_t st)
{
    bios_set_ah(b, st);
    bios_set_bda8(b, BDA_HDD_STATUS, st);
    bios_set_ret_flags(b, FLAG_CF, st != ST_OK);
}

/* n sectors from lba (stopping at end) to/from the guest at lin; *done = sectors transferred. A status (0..FFh) or
 * HDD_CACHE_RETRY: then the live CF is set (the ROM stub waits and calls again) and the progress is kept in
 * bios_t.hdd_resume, so the repeated call of the same write goes on behind it. */
static int transfer(bios_t *b, const hdd_geo_t *g, int xop, uint32_t lba, uint32_t n, uint32_t lin, uint32_t *done)
{
    const blockdev_t *bd = g->bd;
    const uint32_t end = total_sectors(g);
    const uint32_t mask = machine_a20(b->m) ? 0xFFFFFFu : 0xFFFFFu;
    int st = BLOCKDEV_OK;
    *done = 0u;
    if (b->hdd_resume.valid) {
        if (xop == XFER_WRITE && b->hdd_resume.lba == lba && b->hdd_resume.n == n && b->hdd_resume.lin == lin &&
            b->hdd_resume.done < n) {
            *done = b->hdd_resume.done;
            lba += *done;
            lin += *done * BLOCKDEV_SECTOR_SIZE;
        }
        b->hdd_resume.valid = false;
    }
    ru_led_drive_begin();
    for (; *done < n; (*done)++, lba++, lin += BLOCKDEV_SECTOR_SIZE) {
        if (lba >= end) {
            st = ST_NOT_FOUND;
            break;
        }
        if (xop == XFER_WRITE) {
            machine_copy_out(b->m, lin & mask, b->sector_buf, BLOCKDEV_SECTOR_SIZE);
            st = bd->write(bd->ctx, lba, 1u, b->sector_buf);
        } else {
            st = bd->read(bd->ctx, lba, 1u, b->sector_buf);
            if (st == BLOCKDEV_OK && xop == XFER_READ)
                machine_copy_in(b->m, lin & mask, b->sector_buf, BLOCKDEV_SECTOR_SIZE);
        }
        if (st != BLOCKDEV_OK)
            break;
    }
    ru_led_drive_end();
    if (st == HDD_CACHE_RETRY) {
        b->hdd_retries++;
        b->hdd_resume.valid = true;
        b->hdd_resume.lba = lba - *done;
        b->hdd_resume.lin = lin - *done * BLOCKDEV_SECTOR_SIZE;
        b->hdd_resume.n = n;
        b->hdd_resume.done = *done;
        b->m->cpu.flags |= FLAG_CF;
    }
    return st;
}

/* AH=02h/03h/04h (see the top comment). */
static void chs_xfer(bios_t *b, const blockdev_t *bd, int xop)
{
    cpu_t *c = &b->m->cpu;
    uint8_t count = bios_al(b);
    uint16_t cyl = (uint16_t)((c->r[REG_CX] >> 8) | ((c->r[REG_CX] & 0xC0u) << 2));
    uint8_t head = (uint8_t)(c->r[REG_DX] >> 8);
    uint8_t sector = (uint8_t)(c->r[REG_CX] & 0x3Fu);
    uint32_t done = 0u;
    hdd_geo_t g;
    int st = ST_OK;
    if (count == 0u)
        st = ST_BAD_COMMAND;
    else
        st = hdd_geometry(bd, &g);
    if (st == ST_OK && (cyl >= g.cyl || head >= g.heads || sector == 0u || sector > g.spt))
        st = ST_NOT_FOUND;
    if (st == ST_OK) {
        uint32_t lba = ((uint32_t)cyl * g.heads + head) * g.spt + (sector - 1u);
        st = transfer(b, &g, xop, lba, count, cpu_seg_base(c, SEG_ES) + c->r[REG_BX], &done);
        if (st == HDD_CACHE_RETRY)
            return; /* nothing changes for the caller until the call is done */
    }
    bios_set_al(b, (uint8_t)done);
    finish(b, (uint8_t)st);
}

static uint32_t peek32(bios_t *b, uint32_t lin)
{
    return (uint32_t)machine_peek16(b->m, lin) | (uint32_t)machine_peek16(b->m, lin + 2u) << 16;
}

static void poke32(bios_t *b, uint32_t lin, uint32_t v)
{
    machine_poke16(b->m, lin, (uint16_t)v);
    machine_poke16(b->m, lin + 2u, (uint16_t)(v >> 16));
}

/* DS:SI of the extended functions (masked like any real-mode address with A20 off). */
static uint32_t ds_si(bios_t *b)
{
    cpu_t *c = &b->m->cpu;
    uint32_t p = cpu_seg_base(c, SEG_DS) + c->r[REG_SI];
    return machine_a20(b->m) ? p : p & 0xFFFFFu;
}

/* AH=42h/43h/44h (see the top comment). */
static void lba_xfer(bios_t *b, const blockdev_t *bd, int xop)
{
    uint32_t pkt = ds_si(b);
    uint32_t count = machine_peek16(b->m, pkt + 2u);
    uint32_t done = 0u;
    hdd_geo_t g;
    int st = hdd_geometry(bd, &g);
    if (count > MAX_SECTORS)
        count = MAX_SECTORS;
    if (st == ST_OK && machine_peek8(b->m, pkt) < 0x10u)
        st = ST_BAD_COMMAND; /* packet too short */
    else if (st == ST_OK && peek32(b, pkt + 12u) != 0u)
        st = ST_NOT_FOUND;   /* LBA >= 2^32: beyond any disk */
    if (st == ST_OK && count != 0u) {
        uint32_t lin = ((uint32_t)machine_peek16(b->m, pkt + 6u) << 4) + machine_peek16(b->m, pkt + 4u);
        st = transfer(b, &g, xop, peek32(b, pkt + 8u), count, lin, &done);
        if (st == HDD_CACHE_RETRY)
            return; /* the packet's count too */
    }
    machine_poke16(b->m, pkt + 2u, (uint16_t)done);
    finish(b, (uint8_t)st);
}

/* AH=48h (see the top comment). */
static void put_parameters(bios_t *b, const blockdev_t *bd)
{
    hdd_geo_t g;
    uint8_t st = hdd_geometry(bd, &g);
    if (st == ST_OK) {
        uint32_t p = ds_si(b);
        machine_poke16(b->m, p, 0x001Au);
        machine_poke16(b->m, p + 2u, 0x0002u);
        poke32(b, p + 4u, g.cyl);
        poke32(b, p + 8u, g.heads);
        poke32(b, p + 12u, g.spt);
        poke32(b, p + 16u, total_sectors(&g));
        poke32(b, p + 20u, 0u);
        machine_poke16(b->m, p + 24u, BLOCKDEV_SECTOR_SIZE);
    }
    finish(b, st);
}

static void parameters(bios_t *b, const blockdev_t *bd)
{
    cpu_t *c = &b->m->cpu;
    uint8_t n = bios_hdd_count(b);
    hdd_geo_t g;
    uint8_t st = bd != NULL ? hdd_geometry(bd, &g) : ST_BAD_COMMAND;
    if (st != ST_OK) {
        c->r[REG_CX] = 0u;
        c->r[REG_DX] = n;
        finish(b, st);
        return;
    }
    uint16_t last = (uint16_t)(g.cyl - 1u);
    c->r[REG_AX] = 0u;
    c->r[REG_CX] = (uint16_t)((last & 0xFFu) << 8 | ((last >> 2) & 0xC0u) | (g.spt & 0x3Fu));
    c->r[REG_DX] = (uint16_t)((uint16_t)(g.heads - 1u) << 8 | n);
    bios_set_bda8(b, BDA_HDD_STATUS, ST_OK);
    bios_set_ret_flags(b, FLAG_CF, false);
}

void bios_hdd_int13(bios_t *b)
{
    cpu_t *c = &b->m->cpu;
    uint8_t fn = bios_ah(b);
    const blockdev_t *bd = hdd_unit(b, (uint8_t)c->r[REG_DX]);

    if (fn == 0x08u) {
        parameters(b, bd);
        return;
    }
    if (bd == NULL) { /* no such drive */
        uint8_t st = fn == 0x00u || fn == 0x15u ? ST_OK : ST_BAD_COMMAND;
        bios_set_ah(b, st);
        bios_set_ret_flags(b, FLAG_CF, st != ST_OK);
        return;
    }
    switch (fn) {
    case 0x00u:
    case 0x09u:
    case 0x0Du:
    case 0x10u:
    case 0x11u:
        finish(b, ST_OK);
        break;
    case 0x01u: {
        uint8_t st = bios_bda8(b, BDA_HDD_STATUS);
        bios_set_ah(b, st);
        bios_set_al(b, st);
        bios_set_ret_flags(b, FLAG_CF, st != ST_OK);
        break;
    }
    case 0x02u:
        chs_xfer(b, bd, XFER_READ);
        break;
    case 0x03u:
        chs_xfer(b, bd, XFER_WRITE);
        break;
    case 0x04u:
        chs_xfer(b, bd, XFER_VERIFY);
        break;
    case 0x0Cu: {
        hdd_geo_t g;
        uint8_t st = hdd_geometry(bd, &g);
        uint16_t cyl = (uint16_t)((c->r[REG_CX] >> 8) | ((c->r[REG_CX] & 0xC0u) << 2));
        if (st == ST_OK && (cyl >= g.cyl || (uint8_t)(c->r[REG_DX] >> 8) >= g.heads))
            st = ST_SEEK_FAILED;
        finish(b, st);
        break;
    }
    case 0x15u: {
        hdd_geo_t g;
        uint8_t st = hdd_geometry(bd, &g);
        if (st != ST_OK) {
            finish(b, st);
            break;
        }
        uint32_t n = total_sectors(&g);
        c->r[REG_CX] = (uint16_t)(n >> 16);
        c->r[REG_DX] = (uint16_t)n;
        bios_set_ah(b, 0x03u);
        bios_set_bda8(b, BDA_HDD_STATUS, ST_OK);
        bios_set_ret_flags(b, FLAG_CF, false);
        break;
    }
    case 0x41u:
        if (c->r[REG_BX] == 0x55AAu) {
            c->r[REG_BX] = 0xAA55u;
            c->r[REG_CX] = 0x0001u;
            bios_set_ah(b, 0x21u);
            bios_set_ret_flags(b, FLAG_CF, false);
        } else {
            bios_set_ah(b, ST_BAD_COMMAND);
            bios_set_ret_flags(b, FLAG_CF, true);
        }
        break;
    case 0x42u:
        lba_xfer(b, bd, XFER_READ);
        break;
    case 0x43u:
        lba_xfer(b, bd, XFER_WRITE);
        break;
    case 0x44u:
        lba_xfer(b, bd, XFER_VERIFY);
        break;
    case 0x47u: { /* extended seek */
        uint32_t pkt = ds_si(b);
        hdd_geo_t g;
        uint8_t st = hdd_geometry(bd, &g);
        if (st == ST_OK && machine_peek8(b->m, pkt) < 0x10u)
            st = ST_BAD_COMMAND;
        else if (st == ST_OK && (peek32(b, pkt + 12u) != 0u || peek32(b, pkt + 8u) >= total_sectors(&g)))
            st = ST_NOT_FOUND;
        finish(b, st);
        break;
    }
    case 0x48u:
        put_parameters(b, bd);
        break;
    default:
        finish(b, ST_BAD_COMMAND);
        break;
    }
}

void bios_hdd_reset(bios_t *b) { bios_set_bda8(b, BDA_HDD_STATUS, ST_OK); }

uint8_t bios_hdd_read_mbr(bios_t *b)
{
    const blockdev_t *bd = machine_hdd(b->m);
    int st = ST_NOT_READY;
    hdd_geo_t g;
    if (bd != NULL && (st = hdd_geometry(bd, &g)) == ST_OK) {
        uint32_t done;
        st = transfer(b, &g, XFER_READ, 0u, 1u, BOOT_ADDR, &done);
    }
    bios_set_bda8(b, BDA_HDD_STATUS, (uint8_t)st);
    return (uint8_t)st;
}

void bios_hdd_post(bios_t *b)
{
    const blockdev_t *bd = machine_hdd(b->m);
    hdd_geo_t g;
    bios_set_bda8(b, BDA_HDD_COUNT, bios_hdd_count(b));
    bios_set_bda8(b, BDA_HDD_STATUS, ST_OK);
    b->hdd_resume.valid = false; /* a write refused before the reset is gone */
    if (bd != NULL && hdd_geometry(bd, &g) == ST_OK)
        cmos_set_hdd(&b->m->cmos, g.cyl, g.heads, g.spt);
    else
        cmos_set_hdd(&b->m->cmos, 0u, 0u, 0u);
    if (b->plat.hdd_sync_request != NULL) /* a guest reset / Ctrl+Alt+Del - C: is synced soon */
        b->plat.hdd_sync_request(b->plat.ctx);
}

/* ---- the box state, the restart note ---- */

uint8_t bios_hdd_state_of(const hdd_nor_t *hn, bool nor_present, bool hdd_auto)
{
    if (hn == NULL)
        return nor_present ? BIOS_HDD_UNSUPPORTED : BIOS_HDD_NONE;
    if (hn->state == HDD_NOR_UNSUPPORTED)
        return BIOS_HDD_UNSUPPORTED;
    if (!hdd_auto)
        return BIOS_HDD_OFF;
    switch (hn->state) {
    case HDD_NOR_BLANK: return BIOS_HDD_EMPTY;
    case HDD_NOR_INCOMPATIBLE: return BIOS_HDD_INCOMPATIBLE;
    case HDD_NOR_EA_PENDING: return BIOS_HDD_ERASE_PENDING;
    case HDD_NOR_READY: return hn->upload_incomplete ? BIOS_HDD_INCOMPLETE : BIOS_HDD_READY;
    default: return BIOS_HDD_UNSUPPORTED;
    }
}

uint8_t bios_hdd_state(bios_t *b)
{
    if (b->plat.hdd_state != NULL)
        return b->plat.hdd_state(b->plat.ctx);
    if (!settings_hdd_auto(&b->settings))
        return BIOS_HDD_OFF;
    return machine_hdd(b->m) != NULL ? BIOS_HDD_READY : BIOS_HDD_NONE;
}

bool bios_hdd_attachable(uint8_t state)
{
    return state == BIOS_HDD_EMPTY || state == BIOS_HDD_READY || state == BIOS_HDD_ERASE_PENDING;
}

void bios_hdd_save_note(bios_t *b, const char *text)
{
    bios_post_put_text(b, NOTE_ROW, text, 0x07u);
}
