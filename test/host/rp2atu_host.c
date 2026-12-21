/* rp2atu_host.c - host runner (H1 task 6): the AT machine
 * (80286, 640 KB + 6 MB, CGA text card) with its screen as a VT/ANSI stream on stdout or one TCP client.
 *
 *   rp2atu_host [--floppy <img>] [--tcp <port>] [--headless] [--realtime|--cycles] [--max-seconds N]
 *               [--cpu-mhz F] [--dump-text-at <ms>] [--report-boot] [--settings <file>] [--post-window on|off]
 *               [--keys-at <ms> <text>]... [--rtc <file>] [--rtc-read-only]
 *
 *   --floppy <img>      A: = the image (720 KB, 1.44 MB or 2.88 MB, read into memory, read-only like the board's flash
 *                       floppy). Without it: no drive ("Boot failed").
 *   --tcp <port>        the terminal is one TCP client on 127.0.0.1:port (PuTTY "Telnet" recommended - the runner
 *                       answers the first IAC with WILL ECHO + WILL SGA; "Raw" works too but needs Terminal: Local echo
 *                       and Local line editing both "Force off"). The runner waits for the client before it starts the machine; when the
 *                       client leaves the machine keeps running and the next client gets a full redraw.
 *                       Without --tcp (and without --headless): the console, stdin/stdout.
 *   --headless          no terminal at all (ctests): stdout carries only the port E9h text and "[timeout]"; no stdin.
 *                       Implies --cycles unless --realtime is given.
 *   --cycles            cycle mode: guest time = executed CPU cycles, as fast as the host allows, reproducible.
 *   --realtime          the guest runs at most at --cpu-mhz (default 8.0), paced on the wall clock: devices follow the
 *                       wall clock (machine external-time mode), so PIT/clock keep real time; a host that is too slow just
 *                       runs flat out. Default for the interactive modes.
 *   --max-seconds N     end after N guest seconds: "[timeout]", exit 124. Default 600 in cycle mode, none in realtime.
 *   --dump-text-at <ms> (headless) after <ms> guest milliseconds print the 25 screen rows (UTF-8, trailing blanks cut)
 *                       to stdout and exit 0 - for the ctest vt_snapshot. Implies --headless.
 *
 *   --settings <file>   (U2) the BIOS settings (rp2atu/settings.h block, 14 bytes) are read from the file at the
 *                       start (missing or invalid: defaults, the reason on stderr) and written to it by the setup
 *                       page's F10 (then the machine restarts with them). Without it: defaults, F10 stores nothing
 *                       (the new settings still hold until the runner ends).
 *   --post-window on|off (U2) the POST window with "Press DEL or F2 for Setup" (2 s guest time). Default on for the
 *                       interactive modes, off with --headless (like the test firmware); "on" lets ctests open the
 *                       setup page.
 *   --keys-at <ms> <text> (U2) at <ms> guest milliseconds type text as terminal input (through term_in, like PuTTY
 *                       bytes; a lone ESC at its end becomes the Esc key at once). Escapes: \e ESC, \r, \n, \t, \\,
 *                       \xNN; key names of rp2atu/term_keys.h ({ENTER} {ESC} {TAB} {BKSP} {UP} {DOWN} {LEFT} {RIGHT}
 *                       {HOME} {END} {PGUP} {PGDN} {INS} {DEL} {F1}..{F12}; PuTTY's sequences, e.g. {DEL} = ESC [3~;
 *                       with SHIFT+ CTRL+ ALT+ prefixes (T): the xterm sequences, {SHIFT+UP} = ESC [1;2A, {CTRL+F5} =
 *                       ESC [15;5~, {CTRL+ALT+DEL} = ESC [3;7~, {ALT+x} = ESC x),
 *                       {RESET} = Ctrl+] b (U3: the runner's reset, C: flushed first), {SETUP} = Ctrl+] s (the same
 *                       reset, the next POST opens the BIOS setup at once - needs the POST window). Up to
 *                       KEYS_AT_MAX, in any order; works headless too (deterministic key input for
 *                       ctests; meant for cycle mode: term_in's ESC timeout then runs on guest time).
 *
 *   --nor-id <hex6>     (U3) the fake board info's NOR JEDEC ID, six hex digits (default 000000 = no NOR): the box shows
 *                       what the NOR policy (rp2atu/nor_policy.h) makes of it - EF4018 "W25Q128 16 MB QPI", EF4019
 *                       "not supported" + note, 000000 "not found" (ctests host_nor_box_*).
 *
 *   --hdd <nor-file>    (U3 task 4) the hard disk C: in a simulated NOR (sim_nor.h) holding the raw NOR image of the
 *                       file (byte i = chip address i; its size must be the chip size); a missing file = a blank chip
 *                       (all FFh). The store (hdd_nor.h) and the write-back cache (hdd_cache.h, 256 lines in RAM) run
 *                       as on the board: hdd_cache_tick after every machine slice, the POST's sync request, the
 *                       setup's "Erase C:" as a store job. At the end (exit, dump, timeout, Ctrl+] q) the runner
 *                       flushes the cache and writes the NOR image back to the file. Without --nor-id the fake NOR is
 *                       a W25Q of that size (EF40xx).
 *   --nor-size 4|8|16   (U3) chip size in MB for --hdd (default 16; C: 3.75 / 7.88 / 15.75 MB).
 *   --hdd-cut-after <ops> (U3) power cut: the ops-th program/erase operation of the NOR after the arm time is
 *                       interrupted (sim_nor's partial result), the runner saves the NOR file in that state and ends with
 *                       exit code 75 ("[hdd] power cut ..." on stdout/stderr). 0 = no cut during the run, but the end is
 *                       a power cut too. With any --hdd-cut-after the end of the run (exit, dump, timeout) saves the
 *                       file without a flush (process end = power off).
 *   --hdd-cut-from <ms> (U3) guest time at which --hdd-cut-after is armed (default 0: at the start).
 *   --hdd-export <img>  (U3) at the end (after the flush) the whole C: (cylinders x heads x sectors x 512 bytes, as the
 *                       guest reads it) is written to img - for hdd export tests.
 *
 *   --bflash <file>     (U5 task 3) drive B: (bdrive.h): the raw 768 KB image of the program flash region 13F000h-
 *                       1FEFFFh in a simulated NOR (sim_nor.h, synchronous erases as the program flash adapter); a
 *                       missing file = an erased region (all FFh). The start runs bdrive_open + bdrive_prepare (first
 *                       start: erase-all + the empty 720 KB disk, "rp2atu_host: B: ..." on stderr); B: is attached as
 *                       drive 1 when READY, its cache (64 lines in RAM) ticks after every machine slice, the POST asks
 *                       for a sync, the restart paths flush it ("Saving B: ..."). At the end (exit, dump, timeout,
 *                       Ctrl+] q) B: is flushed and the image written back to the file. Without --bflash: no B:.
 *   --bflash-cut-after <ops> / --bflash-cut-from <ms> (U5 task 3) power cut on the B: region as --hdd-cut-after /
 *                       --hdd-cut-from ("[bflash] power cut ...", exit 75; the end of the run then saves without a flush).
 *   --bflash-export <img> (U5 task 3) at the end (after the flush) the 720 KB disk B: as the guest reads it.
 *
 *   --usb-pc <op>       (U5 task 5) the USB hand-over of B: / C: (usb_export.h, usb_msc.h) with a simulated PC; may be
 *                       given several times, the ops run in order once a hand-over has connected the PC. Without it the
 *                       setup has no "USB:" actions (the runner offers no hand-over). The runner is both cores: after
 *                       every machine slice the PC model (core 1: the calls the TinyUSB callbacks of the board glue
 *                       make) and ru_msc_service (core 0, the mailbox) take turns until no job is open, then
 *                       ru_usbx_tick; B:'s cache is not ticked while ru_usbx_b_frozen; the B: buffer is guest memory
 *                       from 100000h (h.ext, as the board's PSRAM). The PC model: on the re-enumeration request
 *                       (ru_msc_poll) it applies the medium (ru_msc_reenum_apply), 300 ms later it "plugs in" (MOUNT
 *                       event), INQUIRY, TEST UNIT READY, READ CAPACITY ("[usb-pc] mounted: N sectors"), then the ops:
 *                         put:<img>   writes the whole image from sector 0 (WRITE10 pieces of 4 KB, about 1 MB/s)
 *                         get:<img>   reads the whole medium into img
 *                         touch       what Windows reads after the mount: sector 0 alone, then sectors 1-63
 *                         scatter:<img> Explorer-like: reads the medium, then writes only the sectors that differ
 *                                     from img, in pieces of at most 3 sectors (partial 4 KB pieces), the first
 *                                     changed run (the FAT) first and again at the end, the other runs from the end of
 *                                     the disk backwards (split from their ends), a READ10 of sector 0 now and then
 *                         eject       SYNCHRONIZE CACHE, PREVENT ALLOW MEDIUM REMOVAL (allow), START STOP UNIT with
 *                                     LoEj (Windows "Eject")
 *                         unmount     the device is unmounted (tud_umount_cb, "safely remove hardware")
 *                         wait:<ms>   does nothing for ms guest milliseconds
 *                         none        no PC at all: never plugs in (the export stays at "Connect ...")
 *                       Each op prints "[usb-pc] ..." (stdout when headless); a failed command stops the ops
 *                       ("[usb-pc] ... failed"). After the ops the PC polls TEST UNIT READY once a second. The end of an
 *                       export prints "[usb] <drive>: export ended ..." with its times and counters. While an export
 *                       runs, Ctrl+] b ({RESET}) is refused (the setup page's Esc ends it).
 *
 *   --rtc <file>        (U6a task 2) the battery clock: a simulated DS3231 (ds3231_sim) behind rtclock; the
 *                       file is its text form, 19 two-digit hex registers 00h-12h (a missing file = a new chip: 2000-01-01,
 *                       OSF set). At the start the CMOS clock takes a valid time (rtclock_start), every POST re-reads
 *                       it (rtclock_post_window), a set made by DOS (TIME/DATE) goes back to the chip, and the file is
 *                       written whenever a write reached the chip and at the end. The simulated clock STANDS (no
 *                       oscillator). Start line "RP2ATU: RTC <rtclock_describe>" on the E9h stream. Without --rtc: no
 *                       clock (CMOS from 1990-01-01, box "None"), the board's behaviour without a module.
 *   --rtc-read-only     (U6a) as the test firmware: snapshots are dropped, the chip is never written
 *
 * Times of --keys-at and --dump-text-at: "<ms>" from the start, "r<n>+<ms>" = ms after the n-th restart of the
 * machine by the runner (Ctrl+] b, the setup's F10 or the end of a USB hand-over; r1 = the first), or "m<n>+<ms>" =
 * ms after the n-th mount by the simulated PC - for scripts whose events have no fixed time.
 *
 * Restart paths: Ctrl+] b ({RESET} in --keys-at) and the setup page's restart flush C: first (blocking, the
 * machine stands; "Saving C: ..." in the last screen row while dirty lines are written), then re-evaluate whether C:
 * is attached (an erase in the setup turns an incompatible store into an empty one) and reset the machine.
 *
 * The box "System Configuration" shows a fake board info: QSPI "Normal", no PSRAM clock, NOR as --nor-id (default "not
 * found"); A: "(file)".
 *
 *   --report-boot       on the first byte the guest writes to port E9h print "[boot] <ms> ms guest" (guest time from
 *                       the reset, same clock as --max-seconds) - the boot time of a test floppy up to its first
 *                       --run program (ctest testdisk_boot_time).
 *
 * Port E9h: "[exit N]" ends the runner with exit code N. The E9h text goes to stdout when
 * headless, else to stderr.
 *
 * Terminal output (interactive): every 20 ms of wall time one ru_vt_out_step with a budget of 1843 bytes (= 921 600 baud
 * x 20 ms / 10) - the board's rate, although the host could do more. Input goes through term_in (US keyboard, VT
 * sequences); the runner commands are Ctrl+] r (redraw), b (reset the machine - machine_reset directly, the BIOS needs
 * no re-init), s (the same reset into the BIOS setup: bios_request_setup), q (quit, exit 0), Ctrl+] Ctrl+] = a
 * Ctrl+] key to the guest. A graphics mode set by the guest is not executed by the BIOS; the terminal shows "graphics
 * mode N not supported" in row 25. */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#endif

#include "host_term.h"
#include "rp2atu/bios.h"
#include "rp2atu/blockdev_mem.h"
#include "rp2atu/cga_card.h"
#include "rp2atu/cp437.h"
#include "rp2atu/cpu.h"
#include "rp2atu/ds3231_sim.h"
#include "rp2atu/rtclock.h"
#include "rp2atu/board_info.h"
#include "rp2atu/bdrive.h"
#include "rp2atu/hdd_cache.h"
#include "rp2atu/hdd_nor.h"
#include "rp2atu/machine.h"
#include "rp2atu/settings.h"
#include "rp2atu/sim_nor.h"
#include "rp2atu/port/term_core1.h"
#include "rp2atu/term_in.h"
#include "rp2atu/term_keys.h"
#include "rp2atu/usb_export.h"
#include "rp2atu/usb_msc.h"
#include "rp2atu/vt_out.h"

#define EXIT_TIMEOUT 124
#define EXIT_USAGE 2
#define EXIT_POWER_CUT 75 /* --hdd-cut-after fired */
#define CYCLES_PER_S 4772727u /* nominal device clock 105/22 MHz */
#define PUMP_MS 20u
#define PUMP_BUDGET 1843u
#define DEFAULT_MHZ 8.0
#define KEY_ROOM TERM_CORE1_KEY_ROOM /* free keyboard slots needed before term_in gets input (the Pico firmware's value) */
_Static_assert(TERM_IN_MAX_CODES <= TERM_CORE1_KEY_ROOM, "one term_in call must fit the key room");
#define KEYS_AT_MAX 512u /* key scripts of whole games (U2b KLOTZ tests) */

#define RESETS_MAX 16u /* r<n>+<ms> references */

typedef struct {
    unsigned after;   /* 0: from the start; n: after the n-th restart by the runner; 100 + n: after mount n */
    uint64_t at_us;   /* guest time (relative to that restart) */
    uint8_t text[256];
    size_t len, pos;  /* bytes, bytes already typed */
} keys_at_t;

static struct {
    machine_t m;
    bios_t bios;
    ru_cga_card_t card;
    uint8_t ram[MACHINE_RAM_SIZE];
    uint8_t ext[MACHINE_AT_EXT_DEFAULT];
    blockdev_mem_t floppy;
    ru_vt_out_t vt;
    term_in_t term;
    host_term_t ht;
    bool headless;
    bool realtime;
    bool report_boot, boot_seen;
    int exit_code;            /* from "[exit N]", -1 = none */
    char e9[64];
    size_t e9_len;
    bool want_reset, want_quit;
    bool want_setup; /* Ctrl+] s: the reset opens the BIOS setup */
    uint64_t t0_us;           /* wall clock origin (QPC) */
    const char *settings_path; /* --settings (NULL: no persistence) */
    bool post_window;
    ru_board_info_t board;     /* the fake board info of the box */
    keys_at_t keys[KEYS_AT_MAX];
    unsigned nkeys;
    /* U3 task 4: C: in a simulated NOR */
    const char *hdd_path;      /* --hdd (NULL: no C:) */
    const char *hdd_export;    /* --hdd-export */
    bool hdd_on;               /* the store is open */
    uint8_t nor_code;          /* JEDEC capacity code of --nor-size */
    long cut_after;            /* --hdd-cut-after (-1 none) */
    uint64_t cut_from_us;      /* --hdd-cut-from */
    bool cut_armed;
    uint32_t cut_ops0;         /* NOR operations before the arm time */
    sim_nor_t nor;
    hdd_nor_t store;
    hdd_cache_t cache;
    /* U5 task 3: B: in a simulated program flash region */
    const char *b_path;        /* --bflash (NULL: no B:) */
    const char *b_export;      /* --bflash-export */
    bool b_on;                 /* bdrive opened (any state but NONE) */
    long b_cut_after;          /* --bflash-cut-after (-1 none) */
    uint64_t b_cut_from_us;    /* --bflash-cut-from */
    bool b_cut_armed;
    uint32_t b_cut_ops0;
    sim_nor_t bnor;
    bdrive_t bdrv;
    /* U6a task 2: the battery clock */
    const char *rtc_path;      /* --rtc (NULL: no clock) */
    bool rtc_read_only;        /* --rtc-read-only */
    bool rtc_failed;           /* the file could not be written */
    ds3231_sim_t rtc_sim;
    rtclock_t rtc;
    /* U5 task 5: restarts by the runner (r<n>+<ms>) */
    unsigned resets;
    uint64_t reset_at[RESETS_MAX + 1u]; /* guest us of restart n (reset_at[0] = 0) */
} h = {.exit_code = -1, .cut_after = -1, .b_cut_after = -1};

/* ---- U5 task 5: the USB hand-over and the simulated PC ---- */

static uint64_t guest_us(void);

#define USB_OPS_MAX 16u
#define USB_PIECE 4096u           /* TinyUSB's endpoint buffer: one READ10/WRITE10 callback */
#define USB_PIECE_US 4000u        /* the PC's pace: 4 KB per 4 ms = about 1 MB/s (USB full speed) */
#define USB_ENUM_US 300000u       /* re-enumeration until the PC has mounted the drive */
#define USB_TUR_US 1000000u       /* the PC's TEST UNIT READY poll after the ops */
#define USB_ROUND_STEPS 8u        /* PC/core-0 turns per runner round */

enum { PC_PUT = 1, PC_GET, PC_TOUCH, PC_SCATTER, PC_EJECT, PC_UNMOUNT, PC_WAIT };

typedef struct {
    uint8_t kind;
    const char *path;
    uint32_t ms;
} pc_op_t;

/* one READ10/WRITE10 piece of the PC (n <= 8 sectors = one TinyUSB callback) */
typedef struct {
    uint32_t lba;
    uint8_t n;
    bool rd;
} pc_piece_t;

static struct {
    bool on;                  /* --usb-pc given: the setup offers the hand-over */
    bool no_host;             /* --usb-pc none */
    pc_op_t ops[USB_OPS_MAX];
    unsigned nops, op;
    bool op_started;
    ru_msc_t msc;
    ru_usbx_t x;
    /* the PC */
    bool plugged;             /* enumerated and mounted */
    bool enum_pending;
    uint64_t enum_at, next_us, wait_until, next_tur, t_op;
    uint32_t sectors;         /* READ CAPACITY at the mount */
    unsigned mounts;
    uint64_t mount_at[RESETS_MAX + 1u]; /* guest us of mount n (m<n>+<ms>) */
    uint8_t *img;             /* put/scatter: the image; get/touch: the medium as read */
    uint8_t *old;             /* scatter: the medium before */
    uint32_t img_sectors;
    const uint8_t *wbuf;      /* source of the writes (sector-addressed) */
    uint8_t *rbuf;            /* destination of the reads (NULL: dropped) */
    pc_piece_t *list;         /* the pieces of the running op */
    uint32_t ln, li, moved, pieces_w;
    uint8_t phase;            /* scatter: 0 reading the medium, 1 writing */
    bool piece_loaded;
    _Alignas(4) uint8_t ep[USB_PIECE]; /* the "endpoint buffer" */
    /* core 0 */
    unsigned releases;
    uint8_t last_state;
    uint64_t t_begin, t_state;
    uint32_t jobs0, retries0;
} u;

static FILE *info_out(void)
{
    return h.headless ? stdout : stderr;
}

static void usb_mem_read(void *ctx, uint32_t off, uint8_t *buf, uint32_t len)
{
    (void)ctx;
    memcpy(buf, h.ext + off, len); /* guest 100000h + off (RU_USBX_B_BUF_GUEST) */
}

static void usb_mem_write(void *ctx, uint32_t off, const uint8_t *buf, uint32_t len)
{
    (void)ctx;
    memcpy(h.ext + off, buf, len);
}

static void usb_mem_release(void *ctx)
{
    (void)ctx;
    u.releases++; /* the host machine has no guest-memory cache in front of h.ext */
}

/* --usb-pc <op>; false = malformed */
static bool usb_parse_op(const char *a)
{
    u.on = true;
    if (strcmp(a, "none") == 0) {
        u.no_host = true;
        return true;
    }
    if (u.nops == USB_OPS_MAX)
        return false;
    pc_op_t *o = &u.ops[u.nops];
    memset(o, 0, sizeof *o);
    if (strncmp(a, "put:", 4) == 0 && a[4] != '\0') {
        o->kind = PC_PUT;
        o->path = a + 4;
    } else if (strncmp(a, "get:", 4) == 0 && a[4] != '\0') {
        o->kind = PC_GET;
        o->path = a + 4;
    } else if (strncmp(a, "scatter:", 8) == 0 && a[8] != '\0') {
        o->kind = PC_SCATTER;
        o->path = a + 8;
    } else if (strcmp(a, "touch") == 0) {
        o->kind = PC_TOUCH;
    } else if (strcmp(a, "eject") == 0) {
        o->kind = PC_EJECT;
    } else if (strcmp(a, "unmount") == 0) {
        o->kind = PC_UNMOUNT;
    } else if (strncmp(a, "wait:", 5) == 0) {
        char *end;
        long ms = strtol(a + 5, &end, 10);
        if (*end != '\0' || ms < 0 || ms > 100000000)
            return false;
        o->kind = PC_WAIT;
        o->ms = (uint32_t)ms;
    } else {
        return false;
    }
    u.nops++;
    return true;
}

static void pc_free(void)
{
    free(u.img);
    free(u.old);
    free(u.list);
    u.img = u.old = NULL;
    u.list = NULL;
    u.ln = u.li = 0;
}

static void pc_stop(const char *why)
{
    fprintf(info_out(), "[usb-pc] %s - the remaining ops are dropped\n", why);
    pc_free();
    u.op = u.nops;
}

/* the PC plugs in: MOUNT, INQUIRY, TEST UNIT READY (a UNIT ATTENTION once), READ CAPACITY */
static void pc_enumerate(void)
{
    uint8_t vendor[8], product[16], rev[4], key, asc, ascq;
    uint16_t size = 0;
    u.enum_pending = false;
    ru_msc_usb_event(&u.msc, RU_MSC_EV_MOUNT);
    ru_msc_inquiry(vendor, product, rev, "000000");
    if (!ru_msc_test_unit_ready(&u.msc, &key, &asc, &ascq) && key == 0x06u)
        (void)ru_msc_test_unit_ready(&u.msc, &key, &asc, &ascq);
    if (!ru_msc_capacity(&u.msc, &u.sectors, &size))
        u.sectors = 0;
    u.plugged = true;
    u.next_tur = guest_us() + USB_TUR_US;
    if (u.mounts < RESETS_MAX)
        u.mount_at[++u.mounts] = guest_us();
    fprintf(info_out(), "[usb-pc] mounted: %.16s, %lu sectors\n", (const char *)product, (unsigned long)u.sectors);
}

/* the image of a put/scatter into u.img; false = unusable (ops stopped) */
static bool pc_load(const char *path)
{
    FILE *f = fopen(path, "rb");
    long n = -1;
    if (f != NULL && fseek(f, 0, SEEK_END) == 0)
        n = ftell(f);
    if (f == NULL || n <= 0 || n % 512 != 0 || (uint32_t)(n / 512) > u.sectors || fseek(f, 0, SEEK_SET) != 0) {
        if (f != NULL)
            fclose(f);
        char why[300];
        snprintf(why, sizeof why, "%s: no image of at most %lu sectors", path, (unsigned long)u.sectors);
        pc_stop(why);
        return false;
    }
    u.img = malloc((size_t)n);
    bool ok = u.img != NULL && fread(u.img, 1, (size_t)n, f) == (size_t)n;
    fclose(f);
    if (!ok) {
        pc_stop("cannot read the image");
        return false;
    }
    u.img_sectors = (uint32_t)(n / 512);
    return true;
}

/* appends pieces over [lba, lba + count) of at most max sectors; false = out of memory (ops stopped) */
static bool pc_add(uint32_t lba, uint32_t count, unsigned max, bool rd)
{
    while (count > 0u) {
        uint32_t n = count < max ? count : max;
        pc_piece_t *l = realloc(u.list, (size_t)(u.ln + 1u) * sizeof *l);
        if (l == NULL) {
            pc_stop("out of memory");
            return false;
        }
        u.list = l;
        u.list[u.ln++] = (pc_piece_t){lba, (uint8_t)n, rd};
        lba += n;
        count -= n;
    }
    return true;
}

/* the same from the end of the range backwards (the last piece may then straddle a 4 KB home alone) */
static bool pc_add_back(uint32_t lba, uint32_t count, unsigned max)
{
    while (count > 0u) {
        uint32_t n = count < max ? count : max;
        if (!pc_add(lba + count - n, n, max, false))
            return false;
        count -= n;
    }
    return true;
}

/* one piece of the list; true = the list is done. *open = a job waits for core 0. A failure stops the ops. */
static bool pc_io(uint64_t now, bool *open)
{
    if (u.li >= u.ln)
        return true;
    if (now < u.next_us)
        return false;
    const pc_piece_t *p = &u.list[u.li];
    uint32_t bytes = (uint32_t)p->n * 512u;
    if (!p->rd && !u.piece_loaded) {
        memcpy(u.ep, u.wbuf + (size_t)p->lba * 512u, bytes);
        u.piece_loaded = true;
    }
    int32_t r = p->rd ? ru_msc_read(&u.msc, p->lba, 0, u.ep, bytes, (uint32_t)now)
                      : ru_msc_write(&u.msc, p->lba, 0, u.ep, bytes, (uint32_t)now);
    if (r == 0) {
        *open = true; /* not ready: TinyUSB calls again */
        return false;
    }
    if (r < 0) {
        char why[160];
        snprintf(why, sizeof why, "%s failed at sector %lu (sense %02X/%02X/%02X)", p->rd ? "READ10" : "WRITE10",
                 (unsigned long)p->lba, (unsigned)u.msc.sense.key, (unsigned)u.msc.sense.asc,
                 (unsigned)u.msc.sense.ascq);
        pc_stop(why);
        return false;
    }
    if (p->rd && u.rbuf != NULL)
        memcpy(u.rbuf + (size_t)p->lba * 512u, u.ep, (size_t)r);
    if (!p->rd)
        u.pieces_w++;
    u.piece_loaded = false;
    u.moved += p->n;
    u.li++;
    u.next_us = now + (uint64_t)bytes * USB_PIECE_US / USB_PIECE; /* about 1 MB/s */
    return u.li >= u.ln;
}

/* scatter: the write list from the sectors that differ (Explorer-like: pieces of at most 3 sectors, the first changed
 * run - the FAT on a floppy - first, the other runs from the end of the disk backwards (each split from its end, so a
 * piece may be the only one touching a 4 KB home it straddles), the first run again at the
 * end (the FAT written twice), a READ10 of sector 0 after every 16 writes (a directory refresh)) */
static bool pc_scatter_list(void)
{
    uint32_t first_lba = 0, first_n = 0, runs = 0, changed = 0;
    uint32_t run_lba[1024], run_n[1024];
    for (uint32_t s = 0; s < u.img_sectors;) {
        if (memcmp(u.img + (size_t)s * 512u, u.old + (size_t)s * 512u, 512u) == 0) {
            s++;
            continue;
        }
        uint32_t e = s;
        while (e < u.img_sectors && memcmp(u.img + (size_t)e * 512u, u.old + (size_t)e * 512u, 512u) != 0)
            e++;
        if (runs == 1024u) {
            pc_stop("scatter: too many changed runs");
            return false;
        }
        run_lba[runs] = s;
        run_n[runs++] = e - s;
        changed += e - s;
        s = e;
    }
    free(u.list);
    u.list = NULL;
    u.ln = u.li = 0;
    if (runs == 0u)
        return true;
    first_lba = run_lba[0];
    first_n = run_n[0];
    if (!pc_add(first_lba, first_n, 3u, false))
        return false;
    for (uint32_t k = runs; k-- > 1u;) {
        if (!pc_add_back(run_lba[k], run_n[k], 3u))
            return false;
        if (k % 16u == 0u && !pc_add(0u, 1u, 1u, true))
            return false;
    }
    if (!pc_add(first_lba, first_n, 3u, false))
        return false;
    fprintf(info_out(), "[usb-pc] scatter: %lu changed sectors in %lu runs\n", (unsigned long)changed,
            (unsigned long)runs);
    return true;
}

/* the end of an op with data */
static void pc_op_done(uint64_t now, const char *verb, const char *path)
{
    if (path != NULL)
        fprintf(info_out(), "[usb-pc] %s %s: %lu KB in %llu ms guest\n", verb, path, (unsigned long)(u.moved / 2u),
                (unsigned long long)((now - u.t_op) / 1000u));
    else
        fprintf(info_out(), "[usb-pc] %s: %lu sectors in %llu ms guest\n", verb, (unsigned long)u.moved,
                (unsigned long long)((now - u.t_op) / 1000u));
    pc_free();
    u.op++;
    u.op_started = false;
}

/* the start of an op: buffers and the piece list; false = stopped */
static bool pc_op_start(uint64_t now, const pc_op_t *o)
{
    u.op_started = true;
    u.t_op = now;
    u.piece_loaded = false;
    u.next_us = now;
    u.moved = u.pieces_w = 0;
    u.phase = 0;
    u.ln = u.li = 0;
    u.wbuf = NULL;
    u.rbuf = NULL;
    switch (o->kind) {
    case PC_PUT:
        if (!pc_load(o->path))
            return false;
        u.wbuf = u.img;
        return pc_add(0u, u.img_sectors, 8u, false);
    case PC_GET:
    case PC_TOUCH:
    case PC_SCATTER:
        if (u.sectors == 0u) {
            pc_stop("no medium");
            return false;
        }
        if (o->kind == PC_SCATTER && !pc_load(o->path))
            return false;
        u.old = calloc(u.sectors, 512u);
        if (u.old == NULL) {
            pc_stop("out of memory");
            return false;
        }
        u.rbuf = u.old;
        if (o->kind == PC_TOUCH) /* Windows after the mount: the boot sector, then FAT and root */
            return pc_add(0u, 1u, 1u, true) && pc_add(1u, u.sectors < 64u ? u.sectors - 1u : 63u, 8u, true);
        return pc_add(0u, o->kind == PC_SCATTER ? u.img_sectors : u.sectors, 8u, true);
    case PC_WAIT:
        u.wait_until = now + (uint64_t)o->ms * 1000u;
        return true;
    default:
        return true;
    }
}

/* core 1: the PC and the TinyUSB side; true = a mailbox job is open */
static bool pc_step(uint64_t now)
{
    bool open = false;
    if (ru_msc_poll(&u.msc)) { /* the export wants a new enumeration: disconnect, medium, connect */
        u.plugged = false;
        ru_msc_reenum_apply(&u.msc);
        if (!u.no_host) {
            u.enum_pending = true;
            u.enum_at = now + USB_ENUM_US;
        }
        fprintf(info_out(), "[usb-pc] re-enumeration\n");
    }
    if (u.enum_pending && now >= u.enum_at)
        pc_enumerate();
    if (!u.plugged)
        return false;
    if (u.op >= u.nops) { /* idle: Windows polls the drive */
        if (now >= u.next_tur) {
            uint8_t key, asc, ascq;
            (void)ru_msc_test_unit_ready(&u.msc, &key, &asc, &ascq);
            u.next_tur = now + USB_TUR_US;
        }
        return false;
    }
    const pc_op_t *o = &u.ops[u.op];
    if (!u.op_started && !pc_op_start(now, o))
        return false;
    switch (o->kind) {
    case PC_PUT:
        if (pc_io(now, &open))
            pc_op_done(now, "put", o->path);
        return open;
    case PC_TOUCH:
        if (pc_io(now, &open))
            pc_op_done(now, "touch", NULL);
        return open;
    case PC_GET:
        if (!pc_io(now, &open))
            return open;
        {
            /* the B: LUN reports 1448 sectors: the image is the 1440-sector volume, the 8 padding
             * sectors must read as zeros */
            uint32_t keep = u.sectors;
            if (u.sectors == RU_USBX_B_LUN_SECTORS) {
                keep = RU_USBX_B_SECTORS;
                for (uint32_t i = keep * 512u; i < u.sectors * 512u; i++)
                    if (u.old[i] != 0u) {
                        pc_stop("get: the B: padding sectors are not zero");
                        return false;
                    }
                fprintf(info_out(), "[usb-pc] get: %lu sectors + %lu padding sectors (zero)\n", (unsigned long)keep,
                        (unsigned long)(u.sectors - keep));
            }
            FILE *f = fopen(o->path, "wb");
            bool ok = f != NULL && fwrite(u.old, 512u, keep, f) == keep;
            if (f != NULL && fclose(f) != 0)
                ok = false;
            if (!ok) {
                pc_stop("get: cannot write the image");
                return false;
            }
        }
        pc_op_done(now, "get", o->path);
        return false;
    case PC_SCATTER:
        if (!pc_io(now, &open))
            return open;
        if (u.phase == 0u) { /* the medium is read: now the changed sectors */
            u.phase = 1;
            u.wbuf = u.img;
            u.rbuf = NULL;
            u.moved = 0;
            if (!pc_scatter_list())
                return false;
            if (u.ln != 0u)
                return false;
        }
        fprintf(info_out(), "[usb-pc] scatter %s: %lu write pieces, %lu sectors in %llu ms guest\n", o->path,
                (unsigned long)u.pieces_w, (unsigned long)u.moved, (unsigned long long)((now - u.t_op) / 1000u));
        pc_free();
        u.op++;
        u.op_started = false;
        return false;
    case PC_EJECT: { /* Windows: SYNCHRONIZE CACHE, PREVENT ALLOW MEDIUM REMOVAL (allow), START STOP UNIT (LoEj) */
        bool sync = ru_msc_sync_cache(&u.msc);
        bool allow = ru_msc_prevent(&u.msc, false);
        bool ej = ru_msc_start_stop(&u.msc, false, true);
        fprintf(info_out(), "[usb-pc] eject (SYNCHRONIZE CACHE %s, PREVENT ALLOW %s, START STOP %s)\n",
                sync ? "ok" : "failed", allow ? "ok" : "failed", ej ? "ok" : "failed");
        break;
    }
    case PC_UNMOUNT:
        ru_msc_usb_event(&u.msc, RU_MSC_EV_UMOUNT);
        u.plugged = false;
        fprintf(info_out(), "[usb-pc] unmount\n");
        break;
    case PC_WAIT:
        if (now < u.wait_until)
            return false;
        fprintf(info_out(), "[usb-pc] waited %lu ms\n", (unsigned long)o->ms);
        break;
    default:
        break;
    }
    u.op++;
    u.op_started = false;
    return false;
}

/* after every machine slice: the PC and core 0 take turns, then the export's tick */
static void usb_round(void)
{
    uint64_t now = guest_us();
    for (unsigned k = 0; k < USB_ROUND_STEPS; k++) {
        bool open = pc_step(now);
        bool served = ru_msc_service(&u.msc);
        if (!open && !served)
            break;
    }
    ru_usbx_tick(&u.x, now);
    if (u.x.state != u.last_state) {
        u.last_state = u.x.state;
        u.t_state = now;
    }
}

static bool plat_usb_available(void *ctx, char drive)
{
    (void)ctx;
    return ru_usbx_available(&u.x, drive);
}

static bool plat_usb_begin(void *ctx, char drive)
{
    (void)ctx;
    if (!ru_usbx_begin(&u.x, drive, guest_us()))
        return false;
    u.t_begin = guest_us();
    u.jobs0 = u.msc.st.jobs;
    u.retries0 = u.msc.st.retries;
    fprintf(stderr, "rp2atu_host: USB: hand-over of %c: begins\n", drive);
    return true;
}

static void plat_usb_status(void *ctx, ru_usbx_status_t *st)
{
    (void)ctx;
    ru_usbx_status(&u.x, st);
}

static void plat_usb_key(void *ctx, unsigned key)
{
    (void)ctx;
    ru_usbx_key(&u.x, key);
}

/* the restart at the end of a hand-over: the times and counters, then OFF */
static void usb_end(void)
{
    ru_usbx_status_t st;
    ru_usbx_status(&u.x, &st);
    const volatile ru_msc_stats_t *ms = &u.msc.st;
    fprintf(info_out(),
            "[usb] %c: export ended after %llu ms guest: PC read %lu KB, wrote %lu KB; jobs %lu, retries %lu, "
            "timeouts %lu, rejected %lu; guest-memory releases %u\n",
            u.x.drive, (unsigned long long)((guest_us() - u.t_begin) / 1000u), (unsigned long)st.kb_read,
            (unsigned long)st.kb_written, (unsigned long)(ms->jobs - u.jobs0),
            (unsigned long)(ms->retries - u.retries0), (unsigned long)ms->timeouts, (unsigned long)ms->errors,
            u.releases);
    ru_usbx_end(&u.x);
}

/* ---- wall clock ---- */

#ifdef _WIN32
static uint64_t wall_us(void)
{
    static LARGE_INTEGER freq;
    LARGE_INTEGER c;
    if (freq.QuadPart == 0)
        QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&c);
    uint64_t f = (uint64_t)freq.QuadPart, v = (uint64_t)c.QuadPart; /* split: no overflow after weeks of uptime */
    return v / f * 1000000u + v % f * 1000000u / f;
}

static void sleep_ms(unsigned ms)
{
    Sleep(ms);
}
#else
#include <time.h>
#include <unistd.h>
static uint64_t wall_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

static void sleep_ms(unsigned ms)
{
    usleep(ms * 1000u);
}
#endif

/* device time (nominal CPU cycles) now, for the machine's external-time mode */
static uint64_t time_source(void *ctx)
{
    (void)ctx;
    return (wall_us() - h.t0_us) * 105u / 22u;
}

static uint64_t guest_us(void)
{
    return machine_device_time(&h.m) * 22u / 105u;
}

/* ---- port E9h and "[exit N]" ---- */

static void debug_char(void *ctx, uint8_t ch)
{
    (void)ctx;
    FILE *out = h.headless ? stdout : stderr;
    if (h.report_boot && !h.boot_seen) {
        h.boot_seen = true;
        fprintf(out, "[boot] %llu ms guest\n", (unsigned long long)((guest_us() + 500u) / 1000u));
    }
    fputc(ch, out);
    if (ch == '\n')
        fflush(out);
    if (h.e9_len == sizeof h.e9) {
        memmove(h.e9, h.e9 + 1, h.e9_len - 1u);
        h.e9_len--;
    }
    h.e9[h.e9_len++] = (char)ch;
    if (ch != ']' || h.exit_code >= 0)
        return;
    const char *end = h.e9 + h.e9_len - 1u; /* the ']' */
    const char *p = end;
    while (p > h.e9 && p[-1] != '[')
        p--;
    if (p == h.e9)
        return; /* no '[' */
    p--;
    if (end - p < 7 || memcmp(p, "[exit ", 6) != 0)
        return; /* at least one digit */
    p += 6;
    int n = 0;
    while (p < end && *p >= '0' && *p <= '9' && n <= 255)
        n = n * 10 + (*p++ - '0');
    if (p == end && n <= 255) {
        h.exit_code = n;
        cpu_request_exit(&h.m.cpu);
    }
}

/* ---- U6a task 2: --rtc, the simulated DS3231 ---- */

/* h.rtc_sim from the file: missing = a new chip (2000-01-01, OSF set). false = not the text form. */
static bool rtc_load(const char *path)
{
    ds3231_sim_init(&h.rtc_sim);
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        fprintf(stderr, "rp2atu_host: rtc %s: none, a new chip (OSF set)\n", path);
        return true;
    }
    char text[256];
    size_t n = fread(text, 1, sizeof text - 1u, f);
    fclose(f);
    text[n] = '\0';
    if (!ds3231_sim_load_text(&h.rtc_sim, text)) {
        fprintf(stderr, "rp2atu_host: rtc %s: not 19 two-digit hex numbers\n", path);
        return false;
    }
    return true;
}

/* The chip into its file whenever a write reached it (after every slice and at the end). */
static void rtc_save(void)
{
    if (h.rtc_path == NULL || !h.rtc_sim.dirty)
        return;
    h.rtc_sim.dirty = false;
    char text[DS3231_SIM_TEXT_MAX];
    ds3231_sim_save_text(&h.rtc_sim, text, sizeof text);
    FILE *f = fopen(h.rtc_path, "wb");
    bool ok = f != NULL && fputs(text, f) >= 0;
    if (f != NULL && fclose(f) != 0)
        ok = false;
    if (!ok) {
        fprintf(stderr, "rp2atu_host: cannot write rtc file %s\n", h.rtc_path);
        h.rtc_failed = true;
    }
}

static uint8_t plat_rtc_state(void *ctx)
{
    (void)ctx;
    return rtclock_bios_state(&h.rtc);
}

/* every POST (the BIOS opens and closes the window in both builds): the CMOS clock from the chip again */
static void post_window_hook(void *ctx, bool open)
{
    (void)ctx;
    rtclock_post_window(&h.rtc, &h.m, &h.bios, open);
}

/* ---- terminal glue ---- */

static void key_sink(void *ctx, uint8_t code)
{
    (void)ctx;
    (void)machine_key(&h.m, code);
}

static void term_cmd(void *ctx, char c)
{
    (void)ctx;
    if (c == 'r')
        ru_vt_out_invalidate(&h.vt);
    else if (c == 'b')
        h.want_reset = true;
    else if (c == 's')
        h.want_reset = h.want_setup = true;
    else if (c == 'q')
        h.want_quit = true;
}

/* ---- BIOS platform (U2): POST window, settings file, restart ---- */

static bool plat_post_wait(void *ctx)
{
    (void)ctx;
    return h.post_window;
}

static bool plat_save(void *ctx, const settings_t *s)
{
    (void)ctx;
    if (h.settings_path == NULL)
        return true; /* no persistence: the settings hold until the runner ends */
    uint8_t blk[32];
    size_t n = settings_encode(s, blk);
    FILE *f = fopen(h.settings_path, "wb");
    if (f == NULL)
        return false;
    bool ok = fwrite(blk, 1, n, f) == n;
    if (fclose(f) != 0)
        ok = false;
    return ok;
}

static void plat_restart(void *ctx)
{
    (void)ctx;
    h.want_reset = true; /* the main loop resets the machine after this callback */
}

/* ---- C: (U3 task 4) ---- */

static uint8_t plat_hdd_state(void *ctx)
{
    (void)ctx;
    /* without --hdd the runner has no C: at all ("none"), whatever --nor-id says */
    return bios_hdd_state_of(h.hdd_on ? &h.store : NULL, h.hdd_path != NULL && h.board.nor_present,
                             settings_hdd_auto(&h.bios.settings));
}

static void plat_hdd_sync_request(void *ctx)
{
    (void)ctx;
    if (h.hdd_on)
        hdd_cache_sync_request(&h.cache);
}

/* setup "Erase C:": finish the running job, drop the cache (C: is wiped anyway), start the whole-chip erase - the main
 * loop's hdd_cache_tick steps it */
static int plat_hdd_erase_begin(void *ctx)
{
    (void)ctx;
    if (!h.hdd_on)
        return HDD_NOR_ERR_STATE;
    (void)hdd_nor_flush(&h.store);
    hdd_cache_invalidate(&h.cache);
    return hdd_nor_erase_all_begin(&h.store);
}

static int plat_hdd_erase_progress(void *ctx)
{
    (void)ctx;
    if (hdd_nor_busy(&h.store)) {
        int p = hdd_nor_erase_all_progress(&h.store);
        return p < 0 ? 0 : p > 99 ? 99 : p;
    }
    return h.store.state == HDD_NOR_READY && h.store.fully_erased ? 100 : -HDD_NOR_ERR_WRITE;
}

/* C: attached as drive 80h when the store's state allows it (at the start and after every restart) */
static void hdd_attach(void)
{
    if (!h.hdd_on)
        return;
    if (bios_hdd_attachable(plat_hdd_state(NULL))) {
        blockdev_t bd;
        hdd_cache_blockdev(&h.cache, &bd);
        machine_attach_hdd(&h.m, &bd);
    } else {
        machine_attach_hdd(&h.m, NULL);
    }
}

/* the restart paths: flush C: with the machine stopped, a note while it writes */
static void hdd_flush_for_restart(void)
{
    if (!h.hdd_on || !hdd_cache_unsynced(&h.cache))
        return;
    hdd_cache_stats_t st;
    hdd_cache_stats(&h.cache, &st);
    uint32_t ops = h.nor.stats.ops;
    bios_hdd_save_note(&h.bios, "Saving C: ...");
    int rc = hdd_cache_flush(&h.cache);
    fprintf(stderr, "rp2atu_host: restart: C: flush of %lu dirty lines, %lu NOR ops (from op %lu)\n",
            (unsigned long)st.dirty, (unsigned long)(h.nor.stats.ops - ops), (unsigned long)ops);
    if (rc != 0)
        fprintf(stderr, "rp2atu_host: C: flush failed (%02Xh)\n", (unsigned)rc);
}

/* a power cut fired (--hdd-cut-after): the NOR file as the cut left it, exit 75 */
static bool hdd_check_cut(void)
{
    if (!h.hdd_on || sim_nor_powered(&h.nor))
        return false;
    FILE *out = h.headless ? stdout : stderr;
    fprintf(out, "[hdd] power cut after %lu ops (%lu since the start) at %llu ms guest\n",
            (unsigned long)(h.nor.stats.ops - h.cut_ops0), (unsigned long)h.nor.stats.ops, (unsigned long long)(machine_device_time(&h.m) * 22u / 105u / 1000u));
    if (sim_nor_save(&h.nor, h.hdd_path) != 0)
        fprintf(stderr, "rp2atu_host: cannot write %s\n", h.hdd_path);
    return true;
}

/* ---- B: (U5 task 3) ---- */

#define B_SERIAL 0x52324155u /* the volume serial of the empty disk (board: from the build ID) */

static uint8_t plat_bdrive_state(void *ctx)
{
    (void)ctx;
    return bios_fdb_state_of(h.b_on ? h.bdrv.state : BDRIVE_NONE);
}

static void plat_bdrive_sync_request(void *ctx)
{
    (void)ctx;
    if (h.b_on && h.bdrv.state == BDRIVE_READY)
        hdd_cache_sync_request(&h.bdrv.hc);
}

static bool b_ready(void) { return h.b_on && h.bdrv.state == BDRIVE_READY; }

/* B: attached as drive 1 when READY (at the start and after every restart: the change line is set again) */
static void b_attach(void)
{
    if (!h.b_on)
        return;
    if (b_ready()) {
        blockdev_t bd;
        bdrive_blockdev(&h.bdrv, &bd);
        machine_attach_drive(&h.m, 1, &bd);
    } else {
        machine_attach_drive(&h.m, 1, NULL);
    }
}

/* the restart paths: flush B: with the machine stopped */
static void b_flush_for_restart(void)
{
    if (!b_ready() || !hdd_cache_unsynced(&h.bdrv.hc))
        return;
    hdd_cache_stats_t st;
    hdd_cache_stats(&h.bdrv.hc, &st);
    uint32_t ops = h.bnor.stats.ops;
    bios_hdd_save_note(&h.bios, "Saving B: ...");
    int rc = hdd_cache_flush(&h.bdrv.hc);
    fprintf(stderr, "rp2atu_host: restart: B: flush of %lu dirty lines, %lu flash ops (from op %lu)\n",
            (unsigned long)st.dirty, (unsigned long)(h.bnor.stats.ops - ops), (unsigned long)ops);
    if (rc != 0)
        fprintf(stderr, "rp2atu_host: B: flush failed (%02Xh)\n", (unsigned)rc);
}

/* a power cut on the B: region fired (--bflash-cut-after): the file as the cut left it */
static bool b_check_cut(void)
{
    if (!h.b_on || sim_nor_powered(&h.bnor))
        return false;
    FILE *out = h.headless ? stdout : stderr;
    fprintf(out, "[bflash] power cut after %lu ops (%lu since the start) at %llu ms guest\n",
            (unsigned long)(h.bnor.stats.ops - h.b_cut_ops0), (unsigned long)h.bnor.stats.ops,
            (unsigned long long)(machine_device_time(&h.m) * 22u / 105u / 1000u));
    if (sim_nor_save(&h.bnor, h.b_path) != 0)
        fprintf(stderr, "rp2atu_host: cannot write %s\n", h.b_path);
    return true;
}

/* --bflash: open the region (a missing file = erased), prepare it on the first start; false = setup failed */
static bool b_open(void)
{
    static uint8_t region[RP2ATU_FLASH_B_SIZE];
    static uint8_t line_mem[BDRIVE_CACHE_LINES * HDD_CACHE_LINE];
    if (!sim_nor_init(&h.bnor, region, sizeof region, true))
        return false;
    sim_nor_set_sync_erase(&h.bnor, true);
    FILE *f = fopen(h.b_path, "rb");
    const bool existed = f != NULL; /* f is not used after the fclose */
    if (existed) {
        fclose(f);
        if (sim_nor_load(&h.bnor, h.b_path) != 0) {
            fprintf(stderr, "rp2atu_host: %s: not a %lu-byte flash region image\n", h.b_path,
                    (unsigned long)sizeof region);
            return false;
        }
    }
    hdd_cache_store_t st;
    hdd_cache_store_ram(&st, line_mem, BDRIVE_CACHE_LINES);
    uint8_t s = bdrive_open(&h.bdrv, sim_nor_port(&h.bnor), &st, 0u);
    h.b_on = true;
    if (s == BDRIVE_PREPARE) {
        uint32_t ops = h.bnor.stats.ops;
        bool ea = h.bdrv.erase_all;
        s = bdrive_prepare(&h.bdrv, B_SERIAL);
        fprintf(stderr, "rp2atu_host: B: prepared (first start%s): %lu flash ops, %s\n", ea ? ", erase-all" : "",
                (unsigned long)(h.bnor.stats.ops - ops), bdrive_state_name(s));
    }
    fprintf(stderr, "rp2atu_host: B: %s (%s), %s%s\n", h.b_path, existed ? "file" : "erased region",
            bdrive_state_name(s), h.bdrv.hn.st.recovered != 0u ? ", journal record recovered" : "");
    return true;
}

/* the end of the run: B: flushed (unless a power cut is simulated) and saved, the export */
static void b_finish(void)
{
    if (!h.b_on)
        return;
    if (h.b_cut_after < 0 && b_ready()) {
        int rc = hdd_cache_flush(&h.bdrv.hc);
        if (rc != 0)
            fprintf(stderr, "rp2atu_host: B: flush failed (%02Xh)\n", (unsigned)rc);
    }
    if (b_ready()) {
        hdd_cache_stats_t st;
        hdd_cache_stats(&h.bdrv.hc, &st);
        fprintf(stderr, "rp2atu_host: B: %s, flash ops %lu (direct %lu, copy %lu, skipped %lu, erases %lu), retries %lu\n",
                h.b_cut_after < 0 ? "flushed" : "not flushed (power off)", (unsigned long)h.bnor.stats.ops,
                (unsigned long)st.direct, (unsigned long)st.copy, (unsigned long)st.skipped,
                (unsigned long)st.erases, (unsigned long)h.bios.fd_retries);
    }
    if (sim_nor_save(&h.bnor, h.b_path) != 0)
        fprintf(stderr, "rp2atu_host: cannot write %s\n", h.b_path);
    if (h.b_export != NULL) {
        FILE *f = fopen(h.b_export, "wb");
        bool ok = f != NULL;
        static uint8_t sec[BLOCKDEV_SECTOR_SIZE];
        for (uint32_t lba = 0; ok && lba < h.bdrv.hn.g.sectors; lba++) {
            if (!b_ready() || hdd_cache_read(&h.bdrv.hc, lba, 1u, sec) != 0)
                memset(sec, 0, sizeof sec);
            ok = fwrite(sec, 1, sizeof sec, f) == sizeof sec;
        }
        if (f != NULL && fclose(f) != 0)
            ok = false;
        if (!ok)
            fprintf(stderr, "rp2atu_host: cannot write %s\n", h.b_export);
    }
}

/* the settings from --settings (always fills s) */
static void load_settings(settings_t *s)
{
    if (h.settings_path == NULL) {
        settings_defaults(s);
        return;
    }
    uint8_t blk[64];
    size_t n = 0;
    FILE *f = fopen(h.settings_path, "rb");
    if (f != NULL) {
        n = fread(blk, 1, sizeof blk, f);
        fclose(f);
    }
    settings_load_t r = settings_decode(blk, n, s);
    fprintf(stderr, "rp2atu_host: settings %s: %s\n", h.settings_path,
            f == NULL ? "no file (defaults)" : settings_load_name(r));
}

/* a time of --keys-at / --dump-text-at: "<ms>", "r<n>+<ms>" (after restart n) or "m<n>+<ms>" (after the simulated
 * PC's mount n; stored as after = 100 + n); false = malformed */
static bool parse_at(const char *a, unsigned *after, uint64_t *at_us)
{
    char *end;
    *after = 0;
    if (a[0] == 'r' || a[0] == 'm') {
        long n = strtol(a + 1, &end, 10);
        if (end == a + 1 || *end != '+' || n < 1 || n > (long)RESETS_MAX)
            return false;
        *after = (unsigned)n + (a[0] == 'm' ? 100u : 0u);
        a = end + 1;
    }
    long long ms = strtoll(a, &end, 10);
    if (end == a || *end != '\0' || ms < 0 || ms > 1000000000)
        return false;
    *at_us = (uint64_t)ms * 1000u;
    return true;
}

/* the guest time of an "after/at" pair, UINT64_MAX while that restart has not happened */
static uint64_t at_time(unsigned after, uint64_t at_us)
{
    if (after > 100u) /* m<n> */
        return after - 100u > u.mounts ? UINT64_MAX : u.mount_at[after - 100u] + at_us;
    if (after > h.resets)
        return UINT64_MAX;
    return h.reset_at[after] + at_us;
}

/* --keys-at key names: term_keys.h (the bytes PuTTY sends for that key; no "[" needed on the command line) plus the
 * runner's own commands */
static const struct {
    const char *name;
    const char *seq;
} runner_names[] = {
    {"{RESET}", "\x1d" "b"},
    {"{SETUP}", "\x1d" "s"},
};

/* --keys-at text: \e \r \n \t \\ \xNN and the key names above; false = malformed or too long */
static bool parse_keys(const char *in, keys_at_t *k)
{
    k->len = 0;
    for (const char *p = in; *p != '\0'; p++) {
        int c = (unsigned char)*p;
        if (c == '{') {
            size_t n;
            const char *seq = ru_term_key_seq(p, &n);
            if (seq != NULL)
                p += n - 1u;
            for (unsigned i = 0; i < sizeof runner_names / sizeof runner_names[0] && seq == NULL; i++) {
                n = strlen(runner_names[i].name);
                if (strncmp(p, runner_names[i].name, n) == 0) {
                    seq = runner_names[i].seq;
                    p += n - 1u;
                }
            }
            if (seq == NULL)
                return false;
            for (; *seq != '\0'; seq++) {
                if (k->len == sizeof k->text)
                    return false;
                k->text[k->len++] = (uint8_t)*seq;
            }
            continue;
        }
        if (c == '\\') {
            p++;
            if (*p == 'e')
                c = 0x1B;
            else if (*p == 'r')
                c = '\r';
            else if (*p == 'n')
                c = '\n';
            else if (*p == 't')
                c = '\t';
            else if (*p == '\\')
                c = '\\';
            else if (*p == 'x') {
                char hex[3] = {0, 0, 0};
                char *end;
                if (p[1] == '\0' || p[2] == '\0')
                    return false;
                hex[0] = p[1];
                hex[1] = p[2];
                c = (int)strtol(hex, &end, 16);
                if (*end != '\0')
                    return false;
                p += 2;
            } else
                return false;
        }
        if (k->len == sizeof k->text)
            return false;
        k->text[k->len++] = (uint8_t)c;
    }
    return true;
}

/* types the due --keys-at bytes while the keyboard queue has room */
static void feed_keys(void)
{
    uint64_t now = guest_us();
    /* held modifiers (xterm keys, phase T) go TERM_IN_MOD_RELEASE_US after the last byte, as with a real terminal:
     * the end of an entry does not let them go (a slow guest program such as EDIT reads the shift state late) */
    if (h.term.mods_held != 0u && machine_key_space(&h.m) >= KEY_ROOM)
        term_in_poll(&h.term, now);
    for (unsigned i = 0; i < h.nkeys; i++) {
        keys_at_t *k = &h.keys[i];
        if (k->pos == k->len || now < at_time(k->after, k->at_us))
            continue;
        while (k->pos < k->len && machine_key_space(&h.m) >= KEY_ROOM)
            term_in_byte(&h.term, k->text[k->pos++], now);
        if (k->pos == k->len && (h.term.mods_held == 0u || h.term.state != TERM_IN_NORMAL))
            term_in_flush(&h.term); /* a lone ESC at the end: the Esc key now (held modifiers: term_in_poll lets go) */
        return;                     /* one entry at a time */
    }
}

static void dump_text(void)
{
    static ru_text_snap_t s;
    ru_cga_card_snapshot(&h.card, &s);
    for (unsigned r = 0; r < RU_CGA_ROWS; r++) {
        unsigned last = RU_CGA_COLS;
        while (last > 0 && (s.ch[r][last - 1u] == ' ' || s.ch[r][last - 1u] == 0))
            last--;
        for (unsigned c = 0; c < last; c++) {
            char u[3];
            unsigned n = ru_cp437_utf8(s.ch[r][c] == 0 ? ' ' : s.ch[r][c], u);
            fwrite(u, 1, n, stdout);
        }
        fputc('\n', stdout);
    }
    fflush(stdout);
}

static int usage(void)
{
    fprintf(stderr, "usage: rp2atu_host [--floppy <img>] [--tcp <port>] [--headless] [--realtime|--cycles] "
                    "[--max-seconds N] [--cpu-mhz F] [--dump-text-at <ms>] [--report-boot] [--settings <file>] "
                    "[--post-window on|off] [--nor-id <hex6>] [--hdd <nor-file>] [--nor-size 4|8|16] "
                    "[--hdd-cut-after <ops>] [--hdd-cut-from <ms>] [--hdd-export <img>] [--bflash <file>] "
                    "[--bflash-cut-after <ops>] [--bflash-cut-from <ms>] [--bflash-export <img>] "
                    "[--rtc <file>] [--rtc-read-only] "
                    "[--usb-pc put:<img>|get:<img>|scatter:<img>|touch|eject|unmount|wait:<ms>|none]... "
                    "[--keys-at <ms>|r<n>+<ms>|m<n>+<ms> <text>]...  (--dump-text-at too)\n");
    return EXIT_USAGE;
}

static uint8_t *read_file(const char *path, uint32_t *size)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL)
        return NULL;
    uint8_t *data = NULL;
    long n = -1;
    if (fseek(f, 0, SEEK_END) == 0 && (n = ftell(f)) > 0 && fseek(f, 0, SEEK_SET) == 0) {
        data = malloc((size_t)n);
        if (data != NULL && fread(data, 1, (size_t)n, f) != (size_t)n) {
            free(data);
            data = NULL;
        }
    }
    fclose(f);
    *size = (uint32_t)n;
    return data;
}

/* the end of the run: C: flushed (unless a power cut is simulated) and saved, the export */
static void hdd_finish(void)
{
    if (!h.hdd_on)
        return;
    if (h.cut_after < 0) {
        int rc = hdd_cache_flush(&h.cache);
        if (rc != 0)
            fprintf(stderr, "rp2atu_host: C: flush failed (%02Xh)\n", (unsigned)rc);
    }
    hdd_cache_stats_t st;
    hdd_cache_stats(&h.cache, &st);
    fprintf(stderr, "rp2atu_host: C: %s, NOR ops %lu (direct %lu, copy %lu, skipped %lu, erases %lu), retries %lu\n",
            h.cut_after < 0 ? "flushed" : "not flushed (power off)", (unsigned long)h.nor.stats.ops,
            (unsigned long)st.direct, (unsigned long)st.copy, (unsigned long)st.skipped, (unsigned long)st.erases,
            (unsigned long)h.bios.hdd_retries);
    if (sim_nor_save(&h.nor, h.hdd_path) != 0)
        fprintf(stderr, "rp2atu_host: cannot write %s\n", h.hdd_path);
    if (h.hdd_export != NULL) {
        FILE *f = fopen(h.hdd_export, "wb");
        bool ok = f != NULL;
        static uint8_t sec[BLOCKDEV_SECTOR_SIZE];
        for (uint32_t lba = 0; ok && lba < h.store.g.sectors; lba++) {
            if (hdd_cache_read(&h.cache, lba, 1u, sec) != 0)
                memset(sec, 0, sizeof sec);
            ok = fwrite(sec, 1, sizeof sec, f) == sizeof sec;
        }
        if (f != NULL && fclose(f) != 0)
            ok = false;
        if (!ok)
            fprintf(stderr, "rp2atu_host: cannot write %s\n", h.hdd_export);
    }
}

/* the end after a power cut: no flush, the file is already written */
static int finish_cut(void)
{
    rtc_save();
    h.hdd_on = false;
    h.b_on = false; /* a cut on C: or B: ends the run as a power off for both (no flush; the files of the cut drive
                     * are written, the other one keeps its file) */
    fflush(stdout);
    fflush(stderr);
    if (h.ht.mode != 0)
        ht_close(&h.ht);
    return EXIT_POWER_CUT;
}

static int finish(int code)
{
    (void)rtclock_poll(&h.rtc); /* a set not yet written */
    rtc_save();
    if (h.rtc_path != NULL) /* the counters of rtclock for the ctests (rtc_freedos_keep, rtc_read_only) */
        fprintf(h.headless ? stdout : stderr,
                "RP2ATU: rtc stats writes=%lu unchanged=%lu suppressed=%lu rejected=%lu dropped=%lu errors=%lu\r\n",
                (unsigned long)h.rtc.writes, (unsigned long)h.rtc.unchanged, (unsigned long)h.rtc.suppressed,
                (unsigned long)h.rtc.rejected, (unsigned long)h.rtc.dropped, (unsigned long)h.rtc.errors);
    hdd_finish();
    b_finish();
    fflush(stdout);
    fflush(stderr);
    if (h.ht.mode != 0)
        ht_close(&h.ht);
    return h.rtc_failed ? EXIT_USAGE : code;
}

int main(int argc, char **argv)
{
    const char *floppy = NULL;
    long tcp_port = -1;
    bool force_realtime = false, force_cycles = false;
    double mhz = DEFAULT_MHZ;
    long long max_seconds = -1;
    long long dump_ms = -1;
    unsigned dump_after = 0;
    uint64_t dump_us = 0;
    int post_window = -1; /* --post-window: -1 = default */
    uint8_t nor_id[3] = {0u, 0u, 0u}; /* --nor-id */
    bool nor_id_given = false;
    h.nor_code = 0x18u;               /* --nor-size 16 */
    for (int i = 1; i < argc; i++) {
        char *end;
        if (strcmp(argv[i], "--floppy") == 0 && i + 1 < argc) {
            floppy = argv[++i];
        } else if (strcmp(argv[i], "--tcp") == 0 && i + 1 < argc) {
            tcp_port = strtol(argv[++i], &end, 10);
            if (*end != '\0' || tcp_port < 1 || tcp_port > 65535)
                return usage();
        } else if (strcmp(argv[i], "--headless") == 0) {
            h.headless = true;
        } else if (strcmp(argv[i], "--realtime") == 0) {
            force_realtime = true;
        } else if (strcmp(argv[i], "--cycles") == 0) {
            force_cycles = true;
        } else if (strcmp(argv[i], "--max-seconds") == 0 && i + 1 < argc) {
            max_seconds = strtoll(argv[++i], &end, 10);
            if (*end != '\0' || max_seconds <= 0 || max_seconds > 1000000)
                return usage();
        } else if (strcmp(argv[i], "--settings") == 0 && i + 1 < argc) {
            h.settings_path = argv[++i];
        } else if (strcmp(argv[i], "--post-window") == 0 && i + 1 < argc) {
            i++;
            if (strcmp(argv[i], "on") == 0)
                post_window = 1;
            else if (strcmp(argv[i], "off") == 0)
                post_window = 0;
            else
                return usage();
        } else if (strcmp(argv[i], "--keys-at") == 0 && i + 2 < argc) {
            if (h.nkeys == KEYS_AT_MAX || !parse_at(argv[++i], &h.keys[h.nkeys].after, &h.keys[h.nkeys].at_us) ||
                !parse_keys(argv[++i], &h.keys[h.nkeys]))
                return usage();
            h.keys[h.nkeys].pos = 0;
            h.nkeys++;
        } else if (strcmp(argv[i], "--rtc") == 0 && i + 1 < argc) {
            h.rtc_path = argv[++i];
        } else if (strcmp(argv[i], "--rtc-read-only") == 0) {
            h.rtc_read_only = true;
        } else if (strcmp(argv[i], "--usb-pc") == 0 && i + 1 < argc) {
            if (!usb_parse_op(argv[++i]))
                return usage();
        } else if (strcmp(argv[i], "--nor-id") == 0 && i + 1 < argc) {
            const char *hex = argv[++i];
            if (strlen(hex) != 6u)
                return usage();
            for (unsigned k = 0; k < 6u; k++) {
                const char ch = hex[k];
                const int v = ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10
                              : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1;
                if (v < 0)
                    return usage();
                nor_id[k / 2u] = (uint8_t)((nor_id[k / 2u] << 4) | (unsigned)v);
            }
            nor_id_given = true;
        } else if (strcmp(argv[i], "--hdd") == 0 && i + 1 < argc) {
            h.hdd_path = argv[++i];
        } else if (strcmp(argv[i], "--hdd-export") == 0 && i + 1 < argc) {
            h.hdd_export = argv[++i];
        } else if (strcmp(argv[i], "--nor-size") == 0 && i + 1 < argc) {
            i++;
            if (strcmp(argv[i], "4") == 0)
                h.nor_code = 0x16u;
            else if (strcmp(argv[i], "8") == 0)
                h.nor_code = 0x17u;
            else if (strcmp(argv[i], "16") == 0)
                h.nor_code = 0x18u;
            else
                return usage();
        } else if (strcmp(argv[i], "--hdd-cut-after") == 0 && i + 1 < argc) {
            h.cut_after = strtol(argv[++i], &end, 10);
            if (*end != '\0' || h.cut_after < 0 || h.cut_after > 100000000)
                return usage();
        } else if (strcmp(argv[i], "--hdd-cut-from") == 0 && i + 1 < argc) {
            long long ms = strtoll(argv[++i], &end, 10);
            if (*end != '\0' || ms < 0 || ms > 1000000000)
                return usage();
            h.cut_from_us = (uint64_t)ms * 1000u;
        } else if (strcmp(argv[i], "--bflash") == 0 && i + 1 < argc) {
            h.b_path = argv[++i];
        } else if (strcmp(argv[i], "--bflash-export") == 0 && i + 1 < argc) {
            h.b_export = argv[++i];
        } else if (strcmp(argv[i], "--bflash-cut-after") == 0 && i + 1 < argc) {
            h.b_cut_after = strtol(argv[++i], &end, 10);
            if (*end != '\0' || h.b_cut_after < 0 || h.b_cut_after > 100000000)
                return usage();
        } else if (strcmp(argv[i], "--bflash-cut-from") == 0 && i + 1 < argc) {
            long long ms = strtoll(argv[++i], &end, 10);
            if (*end != '\0' || ms < 0 || ms > 1000000000)
                return usage();
            h.b_cut_from_us = (uint64_t)ms * 1000u;
        } else if (strcmp(argv[i], "--report-boot") == 0) {
            h.report_boot = true;
        } else if (strcmp(argv[i], "--cpu-mhz") == 0 && i + 1 < argc) {
            mhz = strtod(argv[++i], &end);
            if (*end != '\0' || mhz < 0.1 || mhz > 400.0)
                return usage();
        } else if (strcmp(argv[i], "--dump-text-at") == 0 && i + 1 < argc) {
            if (!parse_at(argv[++i], &dump_after, &dump_us))
                return usage();
            dump_ms = 0;
            h.headless = true;
        } else {
            return usage();
        }
    }
    if (force_realtime && force_cycles)
        return usage();
    if (h.hdd_path == NULL && (h.hdd_export != NULL || h.cut_after >= 0))
        return usage();
    if (h.b_path == NULL && (h.b_export != NULL || h.b_cut_after >= 0))
        return usage();
    if (h.rtc_path == NULL && h.rtc_read_only)
        return usage();
    if (h.headless && tcp_port >= 0)
        return usage();
    h.realtime = force_realtime || (!force_cycles && !h.headless);
    h.post_window = post_window >= 0 ? post_window != 0 : !h.headless;
    if (max_seconds < 0 && !h.realtime)
        max_seconds = 600;
#ifdef _WIN32
    if (h.headless)
        _setmode(_fileno(stdout), _O_BINARY);
#endif

    /* machine: AT + 80286, 640 KB + 6 MB, CGA text card */
    ru_cga_card_init(&h.card);
    machine_config_t cfg = {MACHINE_AT_EXT_DEFAULT, ru_cga_card_video(&h.card)};
    machine_mem_t mem = {h.ram, rp2at_bios_rom, h.ext};
    if (!machine_init(&h.m, &cfg, &mem)) {
        fprintf(stderr, "rp2atu_host: machine init failed\n");
        return EXIT_USAGE;
    }
    if (floppy != NULL) {
        uint32_t size = 0;
        uint8_t *data = read_file(floppy, &size);
        if (data == NULL) {
            fprintf(stderr, "rp2atu_host: cannot read %s\n", floppy);
            return EXIT_USAGE;
        }
        if (!blockdev_mem_init(&h.floppy, data, size)) {
            fprintf(stderr, "rp2atu_host: %s: unsupported size %lu (720K, 1.44M, 2.88M)\n", floppy,
                    (unsigned long)size);
            return EXIT_USAGE;
        }
        machine_attach_drive(&h.m, 0, blockdev_mem_dev(&h.floppy));
    }
    machine_set_debug_port(&h.m, debug_char, NULL);
    bios_init(&h.bios, &h.m);
    /* U6a task 2: the battery clock - the CMOS clock takes the simulated DS3231's time (before the first reset), a set
     * by the guest goes back to it, every POST reads it again */
    if (h.rtc_path != NULL) {
        if (!rtc_load(h.rtc_path))
            return EXIT_USAGE;
        ds3231_bus_t rbus;
        ds3231_sim_bus(&h.rtc_sim, &rbus);
        rtclock_init(&h.rtc, &rbus);
        rtclock_set_read_only(&h.rtc, h.rtc_read_only);
        (void)rtclock_start(&h.rtc, &h.m);
        char line[64];
        rtclock_describe(&h.rtc, line, sizeof line);
        fprintf(h.headless ? stdout : stderr, "RP2ATU: RTC %s\r\n", line);
        machine_set_post_window_hook(&h.m, post_window_hook, NULL);
    } else {
        rtclock_init(&h.rtc, NULL);
    }
    {
        settings_t s;
        load_settings(&s);
        bios_set_settings(&h.bios, &s);
        ru_board_info_clear(&h.board);
        if (h.hdd_path != NULL && !nor_id_given) { /* --hdd: a W25Q of --nor-size */
            nor_id[0] = 0xEFu;
            nor_id[1] = 0x40u;
            nor_id[2] = h.nor_code;
        }
        ru_board_info_set_nor(&h.board, nor_id);
        if (h.board.nor_supported && h.board.nor_mode == RU_ND_MODE_QUAD) { /* fake: the QPI attempt succeeded */
            h.board.nor_qpi_ok = true;
            h.board.nor_mode = RU_ND_MODE_QPI;
        }
        if (h.hdd_path != NULL && h.board.nor_supported) { /* C: (U3 task 4) */
            hdd_nor_geom_t g;
            static uint8_t line_mem[HDD_CACHE_LINES_MAX * HDD_CACHE_LINE];
            uint8_t *mem = hdd_nor_geometry(h.nor_code, &g) ? malloc(g.chip_size) : NULL;
            if (mem == NULL || !sim_nor_init(&h.nor, mem, g.chip_size, true)) {
                fprintf(stderr, "rp2atu_host: NOR setup failed\n");
                return EXIT_USAGE;
            }
            FILE *f = fopen(h.hdd_path, "rb");
            if (f != NULL) {
                fclose(f);
                if (sim_nor_load(&h.nor, h.hdd_path) != 0) {
                    fprintf(stderr, "rp2atu_host: %s: not a %lu-byte NOR image\n", h.hdd_path,
                            (unsigned long)g.chip_size);
                    return EXIT_USAGE;
                }
            }
            int rc = hdd_nor_open(&h.store, sim_nor_port(&h.nor), h.nor_code);
            hdd_cache_store_t st;
            hdd_cache_store_ram(&st, line_mem, HDD_CACHE_LINES_MAX);
            if (rc != HDD_NOR_OK || !hdd_cache_init(&h.cache, &h.store, &st))
                fprintf(stderr, "rp2atu_host: C: store open failed (%02Xh)\n", (unsigned)rc);
            else
                h.hdd_on = true;
            fprintf(stderr, "rp2atu_host: C: %s (%s), state %u\n", h.hdd_path, f != NULL ? "file" : "blank chip",
                    (unsigned)plat_hdd_state(NULL));
            hdd_attach();
        }
        if (h.b_path != NULL) { /* B: (U5 task 3) */
            if (!b_open())
                return EXIT_USAGE;
            b_attach();
        }
        const bios_platform_t plat = {.post_wait = plat_post_wait,
                                      .save = plat_save,
                                      .restart = plat_restart,
                                      .board = &h.board,
                                      .floppy_src = floppy != NULL ? "file" : NULL,
                                      .hdd_state = plat_hdd_state,
                                      .hdd_sync_request = plat_hdd_sync_request,
                                      .hdd_erase_begin = h.hdd_on ? plat_hdd_erase_begin : NULL,
                                      .hdd_erase_progress = h.hdd_on ? plat_hdd_erase_progress : NULL,
                                      .rtc_state = h.rtc_path != NULL ? plat_rtc_state : NULL,
                                      .bdrive_state = h.b_on ? plat_bdrive_state : NULL,
                                      .bdrive_sync_request = h.b_on ? plat_bdrive_sync_request : NULL,
                                      .usb_export_available = u.on ? plat_usb_available : NULL,
                                      .usb_export_begin = u.on ? plat_usb_begin : NULL,
                                      .usb_export_status = u.on ? plat_usb_status : NULL,
                                      .usb_export_key = u.on ? plat_usb_key : NULL};
        bios_set_platform(&h.bios, &plat);
        if (u.on) { /* U5 task 5: the hand-over (the B: buffer = guest memory from 100000h) */
            const ru_usbx_mem_t mem = {usb_mem_read, usb_mem_write, usb_mem_release, NULL};
            _Static_assert(RU_USBX_B_BUF_GUEST == 0x100000u && MACHINE_AT_EXT_DEFAULT >= RU_USBX_B_SECTORS * 512u,
                           "the B: buffer is h.ext from its start");
            ru_msc_init(&u.msc);
            ru_usbx_init(&u.x, &u.msc, h.hdd_on ? &h.cache : NULL, b_ready() ? &h.bdrv : NULL, &mem);
        }
    }
    machine_set_key_delay(&h.m, true);
    ru_vt_out_init(&h.vt);
    term_in_init(&h.term, key_sink, NULL);
    term_in_set_cmd(&h.term, term_cmd, NULL);

    /* terminal */
    if (!h.headless) {
        if (tcp_port >= 0 ? !ht_open_tcp(&h.ht, (unsigned)tcp_port) : !ht_open_stdio(&h.ht)) {
            fprintf(stderr, "rp2atu_host: terminal not available\n");
            return EXIT_USAGE;
        }
        while (!ht_connected(&h.ht)) { /* --tcp: wait for the client before the machine starts */
            (void)ht_poll(&h.ht);
            sleep_ms(50);
        }
        ru_vt_out_invalidate(&h.vt);
    }

    unsigned mhz_x1000 = (unsigned)(mhz * 1000.0);
    uint32_t slice = h.realtime ? mhz_x1000 : MACHINE_KEY_DELAY_CYCLES; /* 1 ms */
#ifdef _WIN32
    if (h.realtime)
        timeBeginPeriod(1);
#endif
    h.t0_us = wall_us();
    if (h.realtime)
        machine_set_time_source(&h.m, time_source, NULL);
    machine_reset(&h.m);

    uint64_t limit = max_seconds > 0 ? (uint64_t)max_seconds * CYCLES_PER_S : UINT64_MAX;
    const bool dump = dump_ms >= 0;
    int64_t base = 0;            /* realtime pacing: allowed cycles = base + elapsed_us * mhz */
    uint64_t next_pump = h.t0_us + PUMP_MS * 1000u;
    uint8_t inbuf[64];
    size_t in_n = 0, in_i = 0;
    bool new_client = false; /* term_in_reset still to do (waits for key room) */
    static uint8_t outbuf[PUMP_BUDGET];
    static ru_text_snap_t snap;

    for (;;) {
        uint64_t now = wall_us();
        bool ran = true;
        if (h.realtime) {
            int64_t allowed = base + (int64_t)((now - h.t0_us) * mhz_x1000 / 1000u);
            int64_t cyc = (int64_t)machine_cycles(&h.m);
            if (allowed - cyc > (int64_t)slice * 50) { /* host too slow: do not catch up in a burst */
                base += allowed - cyc - (int64_t)slice * 5;
                allowed = cyc + (int64_t)slice * 5;
            }
            if (cyc >= allowed) {
                ran = false;
            } else if (machine_run_cpu(&h.m, slice) == 0) {
                base = cyc - (int64_t)((now - h.t0_us) * mhz_x1000 / 1000u); /* halted: idle time is not owed */
                ran = false;
            }
            if (!ran) {
                machine_sync_devices(&h.m);
                sleep_ms(1);
            }
        } else {
            machine_run(&h.m, slice);
        }

        bios_poll(&h.bios); /* the end of a beep */
        (void)rtclock_poll(&h.rtc); /* U6a: a set made by the guest goes to the chip (never in the port callback) */
        rtc_save();
        if (h.hdd_on) { /* C: (U3 task 4): one step of the cache, the power cut */
            if (h.cut_after >= 0 && !h.cut_armed && guest_us() >= h.cut_from_us) {
                h.cut_armed = true;
                h.cut_ops0 = h.nor.stats.ops;
                if (h.cut_after > 0)
                    sim_nor_set_power_cut(&h.nor, (uint32_t)h.cut_after);
            }
            hdd_cache_tick(&h.cache, guest_us());
            if (hdd_check_cut())
                return finish_cut();
        }
        if (u.on) /* U5 task 5: the simulated PC, core 0's mailbox, the export */
            usb_round();
        if (b_ready() && !(u.on && ru_usbx_b_frozen(&u.x))) { /* B: (U5 task 3): one step of its cache, the cut */
            if (h.b_cut_after >= 0 && !h.b_cut_armed && guest_us() >= h.b_cut_from_us) {
                h.b_cut_armed = true;
                h.b_cut_ops0 = h.bnor.stats.ops;
                if (h.b_cut_after > 0)
                    sim_nor_set_power_cut(&h.bnor, (uint32_t)h.b_cut_after);
            }
            hdd_cache_tick(&h.bdrv.hc, guest_us());
            if (b_check_cut())
                return finish_cut();
        }
        if (h.want_reset && u.on && ru_usbx_active(&u.x) && !ru_usbx_restart_due(&u.x)) {
            h.want_reset = h.want_setup = false; /* U5 task 5: no reset during a hand-over (B: lives in the buffer) */
            fprintf(stderr, "rp2atu_host: reset refused - a USB hand-over runs (Esc on its page ends it)\n");
        }
        if (h.want_reset) { /* Ctrl+] b, or the setup page's restart */
            h.want_reset = false;
            (void)rtclock_poll(&h.rtc); /* a set just made is not lost (the board does the same before a restart) */
            hdd_flush_for_restart(); /* C: is synced at every restart */
            if (hdd_check_cut())
                return finish_cut();
            b_flush_for_restart(); /* U5 task 3 */
            if (b_check_cut())
                return finish_cut();
            if (u.on && ru_usbx_restart_due(&u.x))
                usb_end(); /* U5 task 5: the hand-over ends with this restart */
            hdd_attach();
            b_attach();
            if (h.want_setup) /* Ctrl+] s: the next POST opens the setup page */
                bios_request_setup(&h.bios);
            h.want_setup = false;
            machine_reset(&h.m);
            if (h.resets < RESETS_MAX)
                h.reset_at[++h.resets] = guest_us();
            if (h.realtime) /* pacing: no lag owed across the reset */
                base = (int64_t)machine_cycles(&h.m) - (int64_t)((wall_us() - h.t0_us) * mhz_x1000 / 1000u);
        }
        feed_keys();
        if (h.exit_code >= 0)
            return finish(h.exit_code);
        if (dump && guest_us() >= at_time(dump_after, dump_us)) {
            dump_text();
            return finish(0);
        }
        if (machine_device_time(&h.m) >= limit) {
            fputs("[timeout]\r\n", h.headless ? stdout : stderr);
            return finish(EXIT_TIMEOUT);
        }

        if (!h.headless) {
            now = wall_us();
            if (ht_poll(&h.ht)) { /* a new client: full redraw, no stale input */
                ru_vt_out_invalidate(&h.vt);
                in_i = in_n = 0;
                new_client = true;
            }
            /* the reset lets held modifiers go (<= 3 break codes): only with room, else it waits a pass */
            if (new_client && machine_key_space(&h.m) >= KEY_ROOM) {
                term_in_reset(&h.term);
                new_client = false;
            }
            ht_flush(&h.ht);
            /* input: one byte at a time, only while the keyboard queue has room for its codes */
            /* term_in_poll may let held modifiers go and fire a pending Esc (<= 5 codes): only with room */
            if (machine_key_space(&h.m) >= KEY_ROOM)
                term_in_poll(&h.term, now);
            for (;;) {
                if (in_i == in_n) {
                    in_i = in_n = 0;
                    in_n = ht_read(&h.ht, inbuf, sizeof inbuf);
                    if (in_n == 0)
                        break;
                }
                if (machine_key_space(&h.m) < KEY_ROOM)
                    break;
                term_in_byte(&h.term, inbuf[in_i++], now);
            }
            if (h.want_quit)
                return finish(0);
            if (now >= next_pump) {
                next_pump = now + PUMP_MS * 1000u;
                if (ht_connected(&h.ht) && !ht_out_pending(&h.ht)) {
                    ru_cga_card_snapshot(&h.card, &snap);
                    size_t n = ru_vt_out_step(&h.vt, &snap, outbuf, sizeof outbuf);
                    ht_send(&h.ht, outbuf, n);
                }
            }
        }
    }
}
