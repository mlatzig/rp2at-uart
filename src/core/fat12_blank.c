/* fat12_blank.c - the empty 720 KB FAT12 diskette of drive B: (U5 task 3). See fat12_blank.h; the BPB values and the
 * boot code are those of tools/mkfloppy.py. */
#include "rp2atu/fat12_blank.h"

#include <string.h>

#define SPF 3u
#define ROOT_FIRST (1u + 2u * SPF) /* sector 7 */
#define MSG_ADDR (0x7C3Eu + sizeof boot_code)
/* volume label time stamp: 2026-12-20 12:00:00 (as tools/mkbootdisk.py) */
#define STAMP_DATE ((uint16_t)(((2026u - 1980u) << 9) | (12u << 5) | 20u))
#define STAMP_TIME ((uint16_t)(12u << 11))

/* boot code at 7C3Eh: print the message (INT 10h AH=0Eh), wait for a key (INT 16h), INT 19h */
static const uint8_t boot_code[] = {
    0xFA,             /* CLI */
    0x31, 0xC0,       /* XOR AX,AX */
    0x8E, 0xD8,       /* MOV DS,AX */
    0x8E, 0xD0,       /* MOV SS,AX */
    0xBC, 0x00, 0x7C, /* MOV SP,7C00h */
    0xFB,             /* STI */
    0xBE, 0x00, 0x00, /* MOV SI,msg (patched) */
    0xAC,             /* next: LODSB */
    0x08, 0xC0,       /* OR AL,AL */
    0x74, 0x09,       /* JZ done */
    0xB4, 0x0E,       /* MOV AH,0Eh */
    0xBB, 0x07, 0x00, /* MOV BX,0007h */
    0xCD, 0x10,       /* INT 10h */
    0xEB, 0xF2,       /* JMP next */
    0x31, 0xC0,       /* done: XOR AX,AX */
    0xCD, 0x16,       /* INT 16h */
    0xCD, 0x19,       /* INT 19h */
};
static const char message[] = "\r\nNot a system disk - press a key to retry\r\n";

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    put16(p, (uint16_t)v);
    put16(p + 2, (uint16_t)(v >> 16));
}

static void boot_sector(uint32_t serial, uint8_t *b)
{
    b[0] = 0xEBu;
    b[1] = 0x3Cu;
    b[2] = 0x90u;
    memcpy(b + 3, "RP2ATU  ", 8);
    put16(b + 11, 512u);              /* bytes per sector */
    b[13] = 2u;                       /* sectors per cluster */
    put16(b + 14, 1u);                /* reserved sectors */
    b[16] = 2u;                       /* FATs */
    put16(b + 17, 112u);              /* root entries */
    put16(b + 19, FAT12_BLANK_TOTAL); /* sectors */
    b[21] = FAT12_BLANK_MEDIA;
    put16(b + 22, SPF);               /* sectors per FAT */
    put16(b + 24, 9u);                /* sectors per track */
    put16(b + 26, 2u);                /* heads */
    /* 28: hidden sectors 0, 32: 32-bit sector count 0, 36: drive 0, 37: reserved 0 */
    b[38] = 0x29u;                    /* extended boot signature */
    put32(b + 39, serial);
    memcpy(b + 43, FAT12_BLANK_LABEL, 11);
    memcpy(b + 54, "FAT12   ", 8);
    memcpy(b + 0x3E, boot_code, sizeof boot_code);
    put16(b + 0x3E + 12, (uint16_t)MSG_ADDR);
    memcpy(b + 0x3E + sizeof boot_code, message, sizeof message); /* with its NUL */
    b[510] = 0x55u;
    b[511] = 0xAAu;
}

void fat12_blank_sector(uint32_t lba, uint32_t serial, uint8_t buf[512])
{
    memset(buf, 0, 512);
    if (lba == 0u) {
        boot_sector(serial, buf);
    } else if (lba == 1u || lba == 1u + SPF) { /* the first sector of each FAT */
        buf[0] = FAT12_BLANK_MEDIA;
        buf[1] = 0xFFu;
        buf[2] = 0xFFu;
    } else if (lba == ROOT_FIRST) { /* the volume label entry */
        memcpy(buf, FAT12_BLANK_LABEL, 11);
        buf[11] = 0x08u;
        put16(buf + 22, STAMP_TIME);
        put16(buf + 24, STAMP_DATE);
    }
}
