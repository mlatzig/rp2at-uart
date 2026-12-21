/* msc_sense.c - SCSI sense bookkeeping of the USB mass storage LUN; see msc_sense.h. */
#include "rp2atu/msc_sense.h"

ru_msc_rw_t ru_msc_rw_check(uint32_t sectors, bool attention, uint32_t lba, uint32_t offset, uint32_t bytes)
{
    if (sectors == 0u)
        return RU_MSC_RW_NO_MEDIUM;
    if (attention)
        return RU_MSC_RW_ATTENTION;
    if (lba >= sectors)
        return RU_MSC_RW_RANGE;
    /* 64-bit: (sectors - lba) * 512 overflows 32 bits for media above 8 GB (not here, but cheap) */
    if ((uint64_t)offset + bytes > (uint64_t)(sectors - lba) * RU_MSC_SECTOR)
        return RU_MSC_RW_RANGE;
    return RU_MSC_RW_OK;
}

void ru_msc_sense_for(ru_msc_sense_t *s, ru_msc_rw_t r)
{
    switch (r) {
    case RU_MSC_RW_NO_MEDIUM:
        ru_msc_sense_set(s, RU_SENSE_NOT_READY, RU_ASC_MEDIUM_NOT_PRESENT, 0);
        break;
    case RU_MSC_RW_ATTENTION:
        ru_msc_sense_set(s, RU_SENSE_UNIT_ATTENTION, RU_ASC_MEDIUM_CHANGED, 0);
        break;
    case RU_MSC_RW_RANGE:
        ru_msc_sense_set(s, RU_SENSE_ILLEGAL_REQUEST, RU_ASC_LBA_OUT_OF_RANGE, 0);
        break;
    case RU_MSC_RW_OK:
        break;
    }
}

bool ru_msc_sense_patch(ru_msc_sense_t *s, uint8_t *buf, uint32_t len)
{
    bool pending = s->pending;
    s->pending = false;
    if (!pending || len < 14u || (buf[0] & 0x7Eu) != 0x70u)
        return false;
    if ((buf[2] & 0x0Fu) != RU_SENSE_NOT_READY || buf[12] != RU_ASC_MEDIUM_NOT_PRESENT || buf[13] != 0u)
        return false; /* the driver's own sense for this command, not its 3Ah default */
    buf[2] = (uint8_t)((buf[2] & 0xF0u) | (s->key & 0x0Fu));
    buf[12] = s->asc;
    buf[13] = s->ascq;
    return true;
}
