#ifndef RP2ATU_BOARD_INFO_H
#define RP2ATU_BOARD_INFO_H

/* What the firmware found at start-up (rp2at-uart U2): plain data, filled by main_rp2atu.c on core 0 before the
 * machine starts, read by the BIOS (system box). Pure core. */

#include <stdbool.h>
#include <stdint.h>

#include "rp2atu/nor_policy.h"
#include "rp2atu/nordrv/nor_dev.h"
#include "rp2atu/psram/clock_plan.h"

/* State of C: (U3; set by the C: layer, until then RU_HDD_NONE) */
typedef enum {
    RU_HDD_NONE = 0,    /* no C: (no NOR, not supported, read check failed, setting Off) */
    RU_HDD_EMPTY,       /* attached, no valid head yet (formatted at the first write) */
    RU_HDD_READY,       /* attached, formatted */
    RU_HDD_INCOMPAT,    /* a head with another version / geometry / size: not attached */
    RU_HDD_INCOMPLETE,  /* an interrupted upload */
} ru_hdd_state_t;

typedef struct {
    uint32_t sys_khz;          /* system clock */
    ru_qspi_level_t qspi_level;/* the PSRAM/NOR timing level in use */
    bool qspi_fallback;        /* auto switched to safe after a failed normal self-test */
    uint32_t psram_sck_khz;    /* PSRAM read SCK */
    uint32_t nor_sck_khz;      /* NOR SCK (the ID read; 0 = not tried) */
    bool nor_present;          /* a JEDEC ID other than 00 00 00 / FF FF FF answered */
    uint8_t nor_jedec[3];      /* manufacturer, type, capacity (as read, also when absent) */
    uint32_t nor_size_bytes;   /* 2^capacity for capacity codes 10h..1Fh, else 0 (also when absent) */
    /* U3 task 2: the NOR policy's outcome (rp2atu/nor_policy.h) */
    bool nor_supported;        /* C: may use the chip */
    /* nor_mode = the mode C: will use: QPI if nor_qpi_ok, else the base mode (QUAD 1-4-4 with QE, SPI 1-1-1
     * without). The chip is NOT left in QPI after the start: it is back in its base mode (QPI exited), the C: layer
     * re-enters QPI with ru_nd_try_qpi_auto. Valid when nor_supported. */
    ru_nd_mode_t nor_mode;
    bool nor_qpi_ok;           /* the QPI attempt succeeded (38h, QPI ID, read compared against 1-4-4) and QPI was left again */
    bool nor_qe_written;       /* this start wrote the QE bit (one-time, EFh / C8h) */
    bool nor_qe_blocked;       /* QE is missing but may not be written (test firmware) */
    ru_nor_check_t nor_check;  /* read-path check: skipped / ok / FAILED */
    ru_nor_reason_t nor_reason;/* why not supported (ok when supported) */
    ru_hdd_state_t hdd_state;  /* C: */
    uint32_t hdd_sectors;      /* C: size in 512-byte sectors (0 = none) */
} ru_board_info_t;

/* Zeroes the struct (level normal, no NOR). */
void ru_board_info_clear(ru_board_info_t *bi);
/* Stores the JEDEC ID and derives nor_present, nor_size_bytes and (from the ID alone, as if QE were set and the read
 * check passed) nor_supported, nor_mode (the base mode; no QPI attempt was made: nor_qpi_ok false), nor_check skipped and nor_reason - host runner and
 * box tests; the firmware overwrites them with the real outcome. */
void ru_board_info_set_nor(ru_board_info_t *bi, const uint8_t jedec[3]);
/* 2^id[2] for capacity codes 10h (64 KB) .. 20h (4 GB, clipped to 0: no 32-bit size), else 0. */
uint32_t ru_board_nor_size(const uint8_t jedec[3]);

#endif
