/* Without a USB stick drive (H1 task 3); boot order and box since U2 task 3; the hard disk C:
 * (bios_hdd.c), the boot order with C: and INT 18h in U3 task 4; drive B: in the program flash (HDD_CACHE_RETRY,
 * AH=05h) in U5 task 3.
 * bios_disk.c - diskette services of the BIOS: INT 13h and the INT 19h bootstrap. See bios.h for the callback
 * protocol.
 *
 * Drives: DL = 0 (A:) and 1 (B:) are the machine's drive slots (MACHINE_DRIVES; the POST reports the attached ones in
 * CMOS 10h and the equipment word); a slot without an attached blockdev, or whose blockdev reports no geometry, is a
 * drive without a medium.
 * DL 2-7Fh: no such drive; DL >= 80h: the hard disk C: (bios_hdd.c; 80h only). All access is synchronous (inside the
 * callback; there are no asynchronous drive jobs). The ROM's INT 13h stub is a retry loop like INT 16h (tools/
 * mkbios.py): every call clears the live CF, only a C: write the cache cannot take yet sets it (bios_hdd.c).
 *
 * Every floppy function stores its status in 40:41h and returns it in AH with CF = (status != 0), except AH=01h
 * (returns the stored status in AH and AL, CF = status != 0, 40:41h unchanged), AH=08h and AH=15h (see below).
 *   AH=00h reset: status 0 (also for DL >= 80h).
 *   AH=02h read / 03h write / 04h verify: AL = count, CH = cylinder (CL bits 6-7 = cylinder bits 8-9), CL bits
 *     0-5 = sector, DH = head, DL = drive, ES:BX = buffer. Returns AL = sectors transferred. Checks, in order:
 *       AL = 0                                     -> 01h
 *       read/write: ES:BX..+AL*512 crosses a 64 KB physical page -> 09h (the 8237's DMA restriction; detected
 *                                                     before any data moves; verify does no DMA, so no check)
 *       drive not installed / no medium           -> 80h (timeout)
 *       write to a write-protected medium         -> 03h
 *       cylinder / head beyond the medium, sector 0 or sector > sectors per track -> 04h
 *     The transfer then runs sector by sector through the blockdev into/out of guest memory (the machine's bus,
 *     so ROM ignores writes as with real DMA). Like the IBM BIOS (no multi-track mode) a count running past the last
 *     sector of the track transfers up to the end of the track on the same head and then fails with 04h, AL =
 *     sectors transferred. A blockdev error stops the transfer with its status (AL = sectors done so far).
 *     HDD_CACHE_RETRY (U5 task 3: drive B: is a cache over the program flash, bdrive.h) is handled as for C:
 *     (bios_hdd.c): never reported - every register and 40:41h stay, the live CF is set, the ROM stub calls again,
 *     and the repeated call of the same write (drive, start, count, buffer) resumes behind the sectors already
 *     written (bios_t.fd_resume; any other transfer forgets it, so does the POST).
 *   AH=05h format track (U5 task 3): CH/CL = cylinder, DH = head, DL = drive (the address field list at
 *     ES:BX is ignored). No medium -> 80h; a medium whose blockdev has no format_track (A: in the program flash) or
 *     that is write protected -> 03h; cylinder/head beyond it -> 04h; else the answer of the blockdev (B: gives 0
 *     without writing anything - DOS FORMAT then writes the boot sector, the FATs and the root with AH=03h).
 *   AH=08h parameters: AX = 0, BL = drive type from the medium (1 = 360K for 40-cylinder media, 2 = 1.2M, 3 = 720K,
 *     4 = 1.44M, 5 = 2.88M), BH = 0, CH/CL = max cylinder / sectors per track and DH = max head of that type,
 *     DL = number of drives (equipment word 40:10h), ES:DI = the diskette parameter table for that type (type 1: the INT 1Eh
 *     table at F000:EFC7, others F000:EFE0+), CF = 0. A drive without a medium or not installed returns AX = BX =
 *     CX = DH = 0, ES:DI = 0000:0000, DL = number of drives, CF = 0 (like an AT BIOS for a CMOS type 0 drive).
 *   AH=15h type: DL 0-1: AH = 02h "diskette with change line" (also when empty: the drive exists); DL 2-7Fh:
 *     AH = 00h (no drive); CF = 0, 40:41h = 0. 02h is reported because the blockdev has a change line
 *     (take_changed) and AH=16h answers from it.
 *   AH=16h change line: AH = 06h with CF = 1 if the medium was changed since the last AH=16h (the blockdev's
 *     take_changed, reading it clears it), else AH = 00h, CF = 0; no medium / no drive -> 80h. Reads and writes
 *     do not consume the change line.
 *   AH=17h/18h set the media type for a format: 17h AL = type 1-4 -> AH = 0 (other AL: 01h);
 *     18h CH/CL = max cylinder / sectors per track of 360K, 720K, 1.2M, 1.44M or 2.88M -> AH = 0, ES:DI = that
 *     parameter table (other combinations: 0Ch, media type not found); DL 2-7Fh: 01h.
 *   anything else: 01h (AL unchanged).
 *
 * INT 19h: a running POST beep ends; the machine's boot wait hook (machine_boot_wait, at every boot attempt); at the
 * first attempt of a boot the box "System Configuration" (bios_sysconf.c, bios_t.sysconf_shown); then the devices of
 * the Boot Order setting from the first one (bios_t.boot_next = 0): "A:, C:", "C:, A:" (the default since U3) or
 * "A: only". A device that does not boot passes on to the next one; after the last one "Boot failed - press a key to
 * retry". A: - "Booting from A:" and the read below; A: is tried without a medium only when there is no C: to go on
 * to. C: (only if one is attached and reports a geometry, bios_hdd_count) - "Booting from C:", the MBR
 * (CHS 0/0/1 of drive 80h) to 0000:7C00h with the same retries, booted only with the 55AAh signature (an empty C:
 * reads 00h, a freshly erased one FFh: "No boot sector on C:" and on to the next device), DL = 80h.
 * INT 18h (U3; IBM: ROM BASIC): the boot sector gave up (e.g. an MBR without an active partition) - the boot goes on
 * with the next device of the order (bios_t.boot_next), else the retry message. Its ROM stub shares INT 19h's key
 * wait, which then restarts the order from its first device.
 * A: reads CHS 0/0/1 of drive 0 to 0000:7C00h (the 55AAh signature is not required, as on the IBM BIOS). On success
 * it jumps there with the registers the IBM BIOS leaves after its INT 13h read: AX =
 * 0001h (status 0, 1 sector), BX = 7C00h, CX = 0001h, DX = 0000h (DL = boot drive 0), DS = ES = 0000h, IF = 1, CF
 * = 0; SS:SP stay as they are (the reset code's stack 0000:7C00 minus the INT 19h frame = 0000:7BFAh after a cold
 * boot), SI, DI, BP unchanged. A failed read is retried after a drive reset (AH=00h), BOOT_TRIES reads in all like
 * the IBM XT BIOS - a real AT BIOS reports an active change line on the first access
 * after a media change with 06h. If all tries fail it prints "Boot failed - press a key
 * to retry" (40:41h = status of the last try) and returns to the stub, which waits for a key (INT 16h AH=00h) and
 * calls INT 19h's callback again. */
#include <stddef.h>

#include "rp2atu/bdrive.h"
#include "rp2atu/bios_internal.h"
#include "rp2atu/bios_rom.h"
#include "rp2atu/hdd_cache.h"
#include "rp2atu/led.h"

#define ST_OK 0x00u
#define ST_BAD_COMMAND 0x01u
#define ST_WRITE_PROTECTED 0x03u
#define ST_NOT_FOUND 0x04u
#define ST_CHANGED 0x06u
#define ST_DMA_BOUNDARY 0x09u
#define ST_MEDIA_TYPE 0x0Cu
#define ST_TIMEOUT 0x80u


#define BOOT_ADDR 0x7C00u
#define BOOT_TRIES 4u /* boot sector reads before "Boot failed" (first read + 3 retries) */

enum { XFER_READ, XFER_WRITE, XFER_VERIFY };

typedef struct {
    const blockdev_t *bd;
    uint16_t cyl;
    uint8_t heads;
    uint8_t spt;
    bool write_protected;
} medium_t;

/* Medium in drive (0 = A:); ST_OK or ST_TIMEOUT (not installed, empty, or no geometry). */
static uint8_t get_medium(bios_t *b, uint8_t drive, medium_t *md)
{
    const blockdev_t *bd = machine_drive(b->m, drive);
    if (bd == NULL || bd->geometry == NULL ||
        !bd->geometry(bd->ctx, &md->cyl, &md->heads, &md->spt, &md->write_protected))
        return ST_TIMEOUT;
    md->bd = bd;
    return ST_OK;
}

static void finish(bios_t *b, uint8_t st)
{
    bios_set_ah(b, st);
    bios_set_bda8(b, BDA_DISK_STATUS, st);
    bios_set_ret_flags(b, FLAG_CF, st != ST_OK);
}

/* AH=00h reset: there is no controller to recalibrate - the status in 40:41h goes back to 0. */
static uint8_t reset_drive(bios_t *b)
{
    bios_set_bda8(b, BDA_DISK_STATUS, ST_OK);
    return ST_OK;
}

static uint8_t drive_count(const bios_t *b)
{
    uint16_t eq = bios_bda16(b, BDA_EQUIPMENT);
    return (eq & 0x01u) ? (uint8_t)(((eq >> 6) & 0x03u) + 1u) : 0u;
}

/* AH=08h with the medium's geometry (have) or without a medium. */
static void put_parameters(bios_t *b, bool have, uint16_t m_cyl, uint8_t m_spt)
{
    cpu_t *c = &b->m->cpu;
    c->r[REG_AX] = 0u;
    c->r[REG_DX] = drive_count(b);
    if (!have) {
        c->r[REG_BX] = 0u;
        c->r[REG_CX] = 0u;
        cpu_set_sreg(c, SEG_ES, 0u);
        c->r[REG_DI] = 0u;
    } else {
        uint8_t type, max_cyl, spt;
        uint16_t dpt;
        if (m_spt >= 36u) {
            type = 5u;
            max_cyl = 79u;
            spt = 36u;
            dpt = BIOS_OFF_DPT_2880K;
        } else if (m_spt >= 18u) {
            type = 4u;
            max_cyl = 79u;
            spt = 18u;
            dpt = BIOS_OFF_DPT_1440K;
        } else if (m_spt >= 15u) {
            type = 2u;
            max_cyl = 79u;
            spt = 15u;
            dpt = BIOS_OFF_DPT_1200K;
        } else if (m_cyl > 40u) {
            type = 3u;
            max_cyl = 79u;
            spt = 9u;
            dpt = BIOS_OFF_DPT_720K;
        } else {
            type = 1u;
            max_cyl = 39u;
            spt = 9u;
            dpt = BIOS_OFF_DISKETTE_PARMS;
        }
        c->r[REG_BX] = type;
        c->r[REG_CX] = (uint16_t)(max_cyl << 8 | spt);
        c->r[REG_DX] = (uint16_t)(0x0100u | c->r[REG_DX]);  /* max head 1 */
        cpu_set_sreg(c, SEG_ES, BIOS_ROM_SEG);
        c->r[REG_DI] = dpt;
    }
    bios_set_bda8(b, BDA_DISK_STATUS, ST_OK);
    bios_set_ret_flags(b, FLAG_CF, false);
}

/* AH=17h/18h (see the top comment). */
static void set_media_type(bios_t *b, uint8_t fn, uint8_t drive)
{
    cpu_t *c = &b->m->cpu;
    if (drive >= MACHINE_DRIVES) {
        finish(b, ST_BAD_COMMAND);
        return;
    }
    if (fn == 0x17u) {
        uint8_t type = bios_al(b);
        finish(b, type >= 1u && type <= 4u ? ST_OK : ST_BAD_COMMAND);
        return;
    }
    uint8_t spt = (uint8_t)(c->r[REG_CX] & 0x3Fu);
    uint16_t max_cyl = (uint16_t)((c->r[REG_CX] >> 8) | ((c->r[REG_CX] & 0xC0u) << 2));
    uint16_t dpt = 0u;
    if (spt == 36u && max_cyl == 79u)
        dpt = BIOS_OFF_DPT_2880K;
    else if (spt == 18u && max_cyl == 79u)
        dpt = BIOS_OFF_DPT_1440K;
    else if (spt == 15u && max_cyl == 79u)
        dpt = BIOS_OFF_DPT_1200K;
    else if (spt == 9u && max_cyl == 79u)
        dpt = BIOS_OFF_DPT_720K;
    else if (spt == 9u && max_cyl == 39u)
        dpt = BIOS_OFF_DISKETTE_PARMS;
    if (dpt == 0u) {
        finish(b, ST_MEDIA_TYPE);
        return;
    }
    cpu_set_sreg(c, SEG_ES, BIOS_ROM_SEG);
    c->r[REG_DI] = dpt;
    finish(b, ST_OK);
}

/* ---- transfers ---- */

/* AH=02h/03h/04h after the register checks (AL != 0, DMA page, drive present): checks against the medium, then sector
 * by sector through sector_buf. Like the XT (no multi-track mode) a count running past the last sector of the track
 * transfers up to the end of the track and then fails with 04h. *done = sectors transferred. Returns a status or
 * HDD_CACHE_RETRY (U5 task 3): then the progress is kept in bios_t.fd_resume and the live CF is set, so the repeated
 * call of the same write goes on behind it (as bios_hdd.c). */
static int xfer(bios_t *b, uint8_t drive, uint8_t xop, uint32_t lin, uint16_t cyl, uint8_t head, uint8_t sector,
                uint8_t count, uint8_t *done)
{
    medium_t md;
    *done = 0u;
    const bool resume = b->fd_resume.valid;
    b->fd_resume.valid = false; /* any transfer forgets a refused write; only its own repetition resumes it */
    if (get_medium(b, drive, &md) != ST_OK)
        return ST_TIMEOUT;
    if (xop == XFER_WRITE && md.write_protected)
        return ST_WRITE_PROTECTED;
    if (cyl >= md.cyl || head >= md.heads || sector == 0u || sector > md.spt)
        return ST_NOT_FOUND;
    unsigned avail = (unsigned)md.spt - sector + 1u; /* sectors left on this track */
    uint8_t n = (uint8_t)(count < avail ? count : avail);
    uint32_t lba = ((uint32_t)cyl * md.heads + head) * md.spt + (sector - 1u);
    const uint32_t lba0 = lba, lin0 = lin;
    if (resume && xop == XFER_WRITE && b->fd_resume.drive == drive && b->fd_resume.lba == lba &&
        b->fd_resume.n == n && b->fd_resume.lin == lin && b->fd_resume.done < n) {
        *done = (uint8_t)b->fd_resume.done;
        lba += *done;
        lin += (uint32_t)*done * BLOCKDEV_SECTOR_SIZE;
    }
    /* status LED: one hook for every drive (A:, from U3 C:) - the whole transfer shows as a drive access */
    ru_led_drive_begin();
    for (; *done < n; (*done)++, lba++, lin += BLOCKDEV_SECTOR_SIZE) {
        int st = BLOCKDEV_OK;
        if (xop == XFER_WRITE) {
            machine_copy_out(b->m, lin, b->sector_buf, BLOCKDEV_SECTOR_SIZE);
            st = md.bd->write(md.bd->ctx, lba, 1u, b->sector_buf);
        } else if (xop == XFER_READ) {
            st = md.bd->read(md.bd->ctx, lba, 1u, b->sector_buf);
            if (st == BLOCKDEV_OK)
                machine_copy_in(b->m, lin, b->sector_buf, BLOCKDEV_SECTOR_SIZE);
        } /* verify moves nothing */
        if (st != BLOCKDEV_OK) {
            ru_led_drive_end();
            if (st == HDD_CACHE_RETRY) {
                b->fd_retries++;
                b->fd_resume.valid = true;
                b->fd_resume.drive = drive;
                b->fd_resume.lba = lba0;
                b->fd_resume.lin = lin0;
                b->fd_resume.n = n;
                b->fd_resume.done = *done;
                b->m->cpu.flags |= FLAG_CF; /* live CF: the stub calls again */
                return st;
            }
            return (uint8_t)st;
        }
    }
    ru_led_drive_end();
    return count > n ? ST_NOT_FOUND : ST_OK; /* past the end of the track */
}

/* AH=05h (see the top comment) */
static uint8_t format_track(bios_t *b, uint8_t drive)
{
    cpu_t *c = &b->m->cpu;
    medium_t md;
    uint8_t st = get_medium(b, drive, &md);
    if (st != ST_OK)
        return st;
    uint16_t cyl = (uint16_t)((c->r[REG_CX] >> 8) | ((c->r[REG_CX] & 0xC0u) << 2));
    uint8_t head = (uint8_t)(c->r[REG_DX] >> 8);
    if (md.bd->format_track == NULL || md.write_protected)
        return ST_WRITE_PROTECTED;
    if (cyl >= md.cyl || head >= md.heads)
        return ST_NOT_FOUND;
    return (uint8_t)md.bd->format_track(md.bd->ctx, cyl, head);
}

void bios_int13(bios_t *b)
{
    cpu_t *c = &b->m->cpu;
    uint8_t fn = bios_ah(b);
    uint8_t drive = (uint8_t)c->r[REG_DX];

    c->flags &= (uint16_t)~FLAG_CF; /* live CF: 0 = done, IRET (only a C: write may ask for a retry) */
    if (drive >= 0x80u) {
        bios_hdd_int13(b);
        return;
    }
    if (fn == 0x01u) {
        uint8_t st = bios_bda8(b, BDA_DISK_STATUS);
        bios_set_ah(b, st);
        bios_set_al(b, st);
        bios_set_ret_flags(b, FLAG_CF, st != ST_OK);
        return;
    }
    const blockdev_t *bd = machine_drive(b->m, drive);
    switch (fn) {
    case 0x00u:
        finish(b, reset_drive(b));
        break;
    case 0x02u:
    case 0x03u:
    case 0x04u: {
        /* checks in order: AL = 0, the DMA page (read/write; detected before any data moves; verify does no DMA),
         * then the medium */
        uint8_t count = bios_al(b);
        uint32_t lin = (cpu_seg_base(c, SEG_ES) + c->r[REG_BX]) & 0xFFFFFu;
        uint8_t xop = fn == 0x02u ? XFER_READ : fn == 0x03u ? XFER_WRITE : XFER_VERIFY;
        uint8_t st = ST_OK;
        if (count == 0u)
            st = ST_BAD_COMMAND;
        else if (xop != XFER_VERIFY && (lin & 0xFFFFu) + (uint32_t)count * BLOCKDEV_SECTOR_SIZE > 0x10000u)
            st = ST_DMA_BOUNDARY;
        else if (bd == NULL)
            st = ST_TIMEOUT;
        if (st != ST_OK) {
            bios_set_al(b, 0u);
            finish(b, st);
            break;
        }
        uint8_t cl = (uint8_t)c->r[REG_CX];
        uint8_t done;
        int xst = xfer(b, drive, xop, lin, (uint16_t)((c->r[REG_CX] >> 8) | ((uint16_t)(cl & 0xC0u) << 2)),
                       (uint8_t)(c->r[REG_DX] >> 8), (uint8_t)(cl & 0x3Fu), count, &done);
        if (xst == HDD_CACHE_RETRY)
            break; /* nothing changes for the caller until the call is done */
        bios_set_al(b, done);
        finish(b, (uint8_t)xst);
        break;
    }
    case 0x05u:
        finish(b, format_track(b, drive));
        break;
    case 0x08u: {
        medium_t md;
        bool have = get_medium(b, drive, &md) == ST_OK;
        put_parameters(b, have, have ? md.cyl : 0u, have ? md.spt : 0u);
        break;
    }
    case 0x15u:
        bios_set_ah(b, drive < MACHINE_DRIVES ? 0x02u : 0x00u);
        bios_set_bda8(b, BDA_DISK_STATUS, ST_OK);
        bios_set_ret_flags(b, FLAG_CF, false);
        break;
    case 0x16u: { /* reads and writes do not consume the change line */
        medium_t md;
        if (get_medium(b, drive, &md) != ST_OK)
            finish(b, ST_TIMEOUT);
        else
            finish(b, bd->take_changed != NULL && bd->take_changed(bd->ctx) ? ST_CHANGED : ST_OK);
        break;
    }
    case 0x17u:
    case 0x18u:
        set_media_type(b, fn, drive);
        break;
    default:
        finish(b, ST_BAD_COMMAND);
        break;
    }
}

/* One read of A:'s CHS 0/0/1 to 0000:7C00h (INT 19h): its status. */
static uint8_t boot_read(bios_t *b)
{
    uint8_t done;
    return (uint8_t)xfer(b, 0u, XFER_READ, BOOT_ADDR, 0u, 0u, 1u, 1u, &done); /* a read never answers RETRY */
}

/* The boot sector at 0000:7C00h: register state of an XT after its INT 13h read, DL = boot drive. */
static void boot_jump(bios_t *b, uint8_t drive)
{
    cpu_t *c = &b->m->cpu;
    c->r[REG_AX] = 0x0001u;
    c->r[REG_BX] = BOOT_ADDR;
    c->r[REG_CX] = 0x0001u;
    c->r[REG_DX] = drive;
    cpu_set_sreg(c, SEG_DS, 0u);
    cpu_set_sreg(c, SEG_ES, 0u);
    cpu_set_sreg(c, SEG_CS, 0u);
    c->ip = BOOT_ADDR;
    c->flags = (uint16_t)((c->flags | FLAG_IF) & ~FLAG_CF);
    c->attn = true; /* IF changed by device code (cpu.h) */
}

/* A: with retries; true = booted. */
static bool boot_floppy(bios_t *b)
{
    bios_video_puts(b, "Booting from A:\r\n");
    uint8_t st = boot_read(b);
    for (unsigned tries = 1u; st != ST_OK && tries < BOOT_TRIES; tries++) {
        reset_drive(b);
        st = boot_read(b);
    }
    bios_set_bda8(b, BDA_DISK_STATUS, st);
    if (st != ST_OK)
        return false;
    boot_jump(b, 0x00u);
    return true;
}

static bool boot_hdd(bios_t *b)
{
    bios_video_puts(b, "Booting from C:\r\n");
    uint8_t st = bios_hdd_read_mbr(b);
    for (unsigned tries = 1u; st != ST_OK && tries < BOOT_TRIES; tries++) {
        bios_hdd_reset(b);
        st = bios_hdd_read_mbr(b);
    }
    if (st != ST_OK)
        return false;
    if (machine_peek16(b->m, BOOT_ADDR + 0x1FEu) != 0xAA55u) {
        bios_video_puts(b, "No boot sector on C:\r\n");
        return false;
    }
    boot_jump(b, 0x80u);
    return true;
}

#define DEV_A 0u
#define DEV_C 1u

/* the devices of the Boot Order setting, in order; their count */
static unsigned boot_order(const bios_t *b, uint8_t dev[2])
{
    switch (settings_get(&b->settings, SETTINGS_BOOT_ORDER)) {
    case SETTINGS_BOOT_C_A:
        dev[0] = DEV_C;
        dev[1] = DEV_A;
        return 2u;
    case SETTINGS_BOOT_A_ONLY:
        dev[0] = DEV_A;
        return 1u;
    default: /* SETTINGS_BOOT_A_C */
        dev[0] = DEV_A;
        dev[1] = DEV_C;
        return 2u;
    }
}

/* the devices from bios_t.boot_next on; none booted: the retry message (the stub waits for a key, then INT 19h) */
static void boot_next(bios_t *b)
{
    uint8_t dev[2];
    unsigned n = boot_order(b, dev);
    bool hdd = bios_hdd_count(b) != 0u;
    medium_t md;
    /* A: is tried without a medium only when there is no C: to go on to */
    bool try_a = !hdd || get_medium(b, 0u, &md) == ST_OK;
    while (b->boot_next < n) {
        uint8_t d = dev[b->boot_next++];
        if (d == DEV_C ? hdd && boot_hdd(b) : try_a && boot_floppy(b))
            return;
    }
    bios_video_puts(b, "Boot failed - press a key to retry\r\n");
}

void bios_int19(bios_t *b)
{
    bios_beep_end(b); /* a boot sector never starts with the beep on */
    machine_boot_wait(b->m);
    if (!b->sysconf_shown) { /* the box once per boot, after the waits; retries do not redraw it */
        bios_sysconf_show(b);
        b->sysconf_shown = true;
    }
    b->boot_next = 0u;
    boot_next(b);
}

void bios_int18(bios_t *b)
{
    bios_beep_end(b);
    boot_next(b);
}

/* ---- POST, the B: state (U5 task 3) ---- */

void bios_disk_post(bios_t *b)
{
    b->fd_resume.valid = false; /* a write refused before the reset is gone */
    if (b->plat.bdrive_sync_request != NULL) /* as for C: - a guest reset / Ctrl+Alt+Del - B: is synced soon */
        b->plat.bdrive_sync_request(b->plat.ctx);
}

uint8_t bios_fdb_state_of(uint8_t bdrive_state)
{
    switch (bdrive_state) {
    case BDRIVE_READY: return BIOS_FDB_READY;
    case BDRIVE_INCOMPATIBLE: return BIOS_FDB_INCOMPATIBLE;
    case BDRIVE_OVERLAP: return BIOS_FDB_OVERLAP;
    case BDRIVE_FAILED: return BIOS_FDB_FAILED;
    default: return BIOS_FDB_NONE;
    }
}

uint8_t bios_fdb_state(bios_t *b)
{
    if (b->plat.bdrive_state != NULL)
        return b->plat.bdrive_state(b->plat.ctx);
    medium_t md;
    return get_medium(b, 1u, &md) == ST_OK ? BIOS_FDB_READY : BIOS_FDB_NONE;
}
