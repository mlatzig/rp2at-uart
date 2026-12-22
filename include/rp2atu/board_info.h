#ifndef RP2ATU_BOARD_INFO_H
#define RP2ATU_BOARD_INFO_H

/* What the firmware found at start-up: plain data, filled by main_rp2atu.c on core 0 before the
 * machine starts, read by the BIOS (system box). Pure core. */

#include <stdbool.h>
#include <stdint.h>

#include "rp2atu/nor_policy.h"
#include "rp2atu/nordrv/nor_dev.h"
#include "rp2atu/psram/clock_plan.h"

/* State of C: (set by the C: layer, until then RU_HDD_NONE) */
typedef enum {
    RU_HDD_NONE = 0,    /* no C: (no NOR, not supported, read check failed, setting Off) */
    RU_HDD_EMPTY,       /* attached, no valid head yet (formatted at the first write) */
    RU_HDD_READY,       /* attached, formatted */
    RU_HDD_INCOMPAT,    /* a head with another version / geometry / size: not attached */
    RU_HDD_INCOMPLETE,  /* an interrupted upload */
} ru_hdd_state_t;

typedef struct {
    uint32_t sys_khz;          /* system clock */
    uint32_t bus_sck_khz;      /* SCK of the SPI bus (PSRAM and NOR; 0 = no PSRAM info) */
    bool nor_present;          /* a JEDEC ID other than 00 00 00 / FF FF FF answered */
    uint8_t nor_jedec[3];      /* manufacturer, type, capacity (as read, also when absent) */
    uint32_t nor_size_bytes;   /* 2^capacity for capacity codes 10h..1Fh, else 0 (also when absent) */
    /* the NOR policy's outcome (rp2atu/nor_policy.h) */
    bool nor_supported;        /* C: may use the chip */
    ru_nor_check_t nor_check;  /* read-path check: skipped / ok / FAILED */
    ru_nor_reason_t nor_reason;/* why not supported (ok when supported) */
    ru_hdd_state_t hdd_state;  /* C: */
    uint32_t hdd_sectors;      /* C: size in 512-byte sectors (0 = none) */
} ru_board_info_t;

/* Zeroes the struct (no NOR). */
void ru_board_info_clear(ru_board_info_t *bi);
/* Stores the JEDEC ID and derives nor_present, nor_size_bytes and (from the ID alone, as if the read check passed)
 * nor_supported, nor_check skipped and nor_reason - host runner and box tests; the firmware overwrites them with the
 * real outcome. */
void ru_board_info_set_nor(ru_board_info_t *bi, const uint8_t jedec[3]);
/* 2^id[2] for capacity codes 10h (64 KB) .. 20h (4 GB, clipped to 0: no 32-bit size), else 0. */
uint32_t ru_board_nor_size(const uint8_t jedec[3]);

#endif
