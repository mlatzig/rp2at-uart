/* cmos.h - MC146818 CMOS RAM and real-time clock of the AT. Host-testable C11, no globals: all state lives in the
 * caller's cmos_t. The machine has it on ports 70h/71h (machine.h).
 *
 * Ports: 70h write = index (bits 0-5 select the register, bit 7 = NMI mask: 1 = NMI disabled - the machine reads it
 * from cmos_t.index, see machine_nmi_enabled); 70h read = FFh (write-only). 71h = the register selected by the index.
 *
 * Time base: the device time of the machine in nominal CPU cycles (105/22 MHz, see rt.h), so one second is
 * 105000000/22 = 4772727 3/11 cycles. The k-th clock update after the divider started at device time T happens at
 * T + floor(k * 105000000 / 22) - computed incrementally (whole cycles plus a remainder in 11ths), no drift. The same
 * holds for the periodic interrupt (period = taps of the 32.768 kHz time base, remainder in 1/720896 cycles).
 *
 * Registers:
 *   00h-09h  clock: seconds, alarm seconds, minutes, alarm minutes, hours, alarm hours, day of week (1 = Sunday),
 *            day of month, month, year (00-99). Kept in the format register B selects when they are written
 *            (bit 2 DM: 1 = binary, 0 = BCD; bit 1 24/12: 1 = 24 h, 0 = 12 h with bit 7 of the hour = PM); every
 *            update reads and writes them in the current format. Leap years: year % 4 == 0 (the chip's rule).
 *            The century (32h) is not touched by the update (as on the chip; the BIOS handles it).
 *            An alarm register >= C0h is "don't care".
 *   0Ah      register A: bit 7 UIP (read-only, see below), bits 4-6 divider (010b = the 32.768 kHz time base runs;
 *            anything else stops clock and periodic interrupt - restarting it puts the next update 0.5 s later, as on
 *            the chip), bits 0-3 rate of the periodic interrupt (0 = off, 1 = 256 Hz, 2 = 128 Hz, 3-15 =
 *            32768 >> (rate - 1) Hz; 6 = 1024 Hz). A rate or divider change restarts the periodic phase.
 *   0Bh      register B: bit 7 SET (updates inhibited, the clock stands; writing SET = 1 clears UIE), bit 6 PIE,
 *            bit 5 AIE, bit 4 UIE, bit 3 SQWE (stored only), bit 2 DM, bit 1 24/12, bit 0 DSE (stored only, no DST).
 *   0Ch      register C (read-only): bit 7 IRQF = PF.PIE + AF.AIE + UF.UIE, bit 6 PF (periodic, set at the rate
 *            whatever PIE says), bit 5 AF (alarm match at an update), bit 4 UF (update ended). Reading clears it and
 *            the IRQ 8 line (irq8). irq8 = IRQF - a level, re-evaluated after every advance and every write of B.
 *   0Dh      register D (read-only): 80h (VRT, the battery is fine).
 *   0Eh-3Fh  plain RAM (0Eh diagnostic status, 0Fh shutdown byte, ...).
 * UIP: register A bit 7 reads 1 during the 244 us (CMOS_UIP_CYCLES) before an update (the update itself is
 * instantaneous here) - only while the divider runs and SET is clear.
 *
 * Clock write notice: a port write to a clock register (00h, 02h, 04h,
 * 06h-09h, century 32h; not the alarm registers) sets clock_written when SET is 0; with SET = 1 it is staged
 * (clock_staged) and clock_written is set when register B is written with SET = 0 (one notice per SET cycle).
 * The machine reads and clears clock_written after the port write and calls the clock hook
 * (machine_set_clock_hook; rtclock.h writes the DS3231).
 * cmos_set_time (console clock, tests) does not raise it.
 *
 * cmos_init contents: clock from t, 0Ah = 26h, 0Bh = 02h (BCD, 24 h), 0Ch = 00h, 0Dh = 80h,
 * 0Eh = 00h, 0Fh = 00h, 10h = floppy_types (high nibble A:, low nibble B:; 4 = 1.44 MB), 14h = equipment (bits 4-5 =
 * 10b CGA 80x25 = 20h; with n > 0 floppy drives in 10h also bit 0 and bits 6-7 = n - 1), 15h/16h = base_kb,
 * 17h/18h = 30h/31h = ext_kb, 32h = century (BCD), checksum over 10h-2Dh in 2Eh (high) / 2Fh (low); everything else
 * 00h. The time base starts at device time 0 (the first update at 4772727), the periodic phase as well.
 */
#ifndef RP2ATU_CMOS_H
#define RP2ATU_CMOS_H

#include <stdbool.h>
#include <stdint.h>

#define CMOS_REG_A 0x0Au
#define CMOS_REG_B 0x0Bu
#define CMOS_REG_C 0x0Cu
#define CMOS_REG_D 0x0Du
#define CMOS_SHUTDOWN 0x0Fu
#define CMOS_FLOPPY 0x10u
#define CMOS_HDD_TYPES 0x12u          /* high nibble C: (Fh = type in 19h), low nibble D: (unused) */
#define CMOS_EQUIPMENT 0x14u
#define CMOS_HDD_C_TYPE 0x19u
#define CMOS_HDD_C_PARAMS 0x1Bu       /* 9 bytes: the user type 47 of C: (1Bh-23h, AMI layout) */
#define CMOS_HDD_USER_TYPE 47u
#define CMOS_CHECKSUM_HI 0x2Eu
#define CMOS_CHECKSUM_LO 0x2Fu
#define CMOS_CENTURY 0x32u

#define CMOS_A_UIP 0x80u
#define CMOS_B_SET 0x80u
#define CMOS_B_PIE 0x40u
#define CMOS_B_AIE 0x20u
#define CMOS_B_UIE 0x10u
#define CMOS_B_BINARY 0x04u
#define CMOS_B_24H 0x02u
#define CMOS_C_IRQF 0x80u
#define CMOS_C_PF 0x40u
#define CMOS_C_AF 0x20u
#define CMOS_C_UF 0x10u

#define CMOS_NMI_OFF 0x80u            /* cmos_t.index bit 7: NMI disabled */
#define CMOS_SECOND_CYCLES 4772727u   /* whole device cycles of one second (plus 3/11) */
#define CMOS_UIP_CYCLES 1165u         /* 244 us of device time (1164.5, rounded up) */

typedef struct { uint16_t year; uint8_t month, day, hour, min, sec; } cmos_time_t;

typedef struct {
    uint8_t reg[64];        /* 00h-3Fh; clock registers kept in BCD/24 h as written by reg B */
    uint8_t index;          /* last 70h write, bit 7 = NMI mask */
    uint64_t next_second;   /* device time (nominal cycles) of the next clock update; UINT64_MAX while stopped */
    uint64_t next_periodic; /* device time of the next periodic interrupt (reg A rate, reg B PIE); UINT64_MAX if off */
    bool irq8;
    uint8_t sec_frac;       /* remainder of next_second in 1/11 cycles */
    uint32_t per_frac;      /* remainder of next_periodic in 1/720896 cycles */
    uint32_t per_whole;     /* periodic period: whole cycles ... */
    uint32_t per_rem;       /* ... plus per_rem/720896 */
    bool clock_staged;      /* a clock register was written while SET = 1 (published when SET goes to 0) */
    bool clock_written;     /* the guest set the clock through the ports (read and cleared by the machine, see below) */
} cmos_t;

void cmos_init(cmos_t *c, const cmos_time_t *t, uint32_t base_kb, uint32_t ext_kb, uint8_t floppy_types);
uint8_t cmos_read(cmos_t *c, uint8_t port_lsb, uint64_t dev_time);   /* 0 = 70h (FFh), 1 = 71h */
void cmos_write(cmos_t *c, uint8_t port_lsb, uint8_t v, uint64_t dev_time);
void cmos_advance(cmos_t *c, uint64_t dev_time);   /* clock seconds, UIP window (244 us before the update), UF/PF/AF, irq8 */
uint64_t cmos_next_event(const cmos_t *c);         /* for machine_cycles_to_event: the next time irq8 may rise (an
                                                    * update with UIE/AIE and SET clear, a periodic interrupt with
                                                    * PIE), absolute
                                                    * device time; UINT64_MAX if none */
/* Floppy types (the AT BIOS's POST derives them from the attached drives): 10h = floppy_types, the
 * floppy bits of 14h (bit 0, bits 6-7) to match, the rest of 14h kept, checksum 2Eh/2Fh recomputed. */
void cmos_set_floppy(cmos_t *c, uint8_t floppy_types);
/* Hard disk C: as the user-defined drive type 47 (the AT BIOS's POST): the high nibble of 12h = Fh,
 * 19h = 47 and the 9 parameter bytes 1Bh-23h (AMI layout): cylinders (word), heads, write precompensation FFFFh
 * (none), control byte (08h with more than 8 heads), landing zone = cyl (word), sectors per track. cyl = 0 removes C:
 * (nibble, type and parameters 0). Checksum 2Eh/2Fh recomputed. */
void cmos_set_hdd(cmos_t *c, uint16_t cyl, uint8_t heads, uint8_t spt);
/* Sets the clock (00h, 02h, 04h, 06h-09h in the format of register B, day of week computed) and the century 32h
 * (BCD); the phase of the time base is kept. */
void cmos_set_time(cmos_t *c, const cmos_time_t *t);
/* Reads the clock back (decoded from the current format; year = century 32h * 100 + year 09h). */
void cmos_get_time(const cmos_t *c, cmos_time_t *t);

#endif
