/* floppy_image.S - the floppy A: of rp2atu/rp2atu_test (RP2ATU_FLOPPY = per target the host build's bootdisk.img for
 * rp2atu, testdisk.img for rp2atu_test, CMake cache RP2ATU_FLOPPY / RP2ATU_TEST_FLOPPY)
 * embedded in flash: section .rodata.floppy lands in the flash's .rodata (read through XIP, never copied to RAM; the
 * block device over it is read-only, blockdev_mem). */
    .section .rodata.floppy, "a"
    .balign 4
    .global ru_floppy_image
ru_floppy_image:
    .incbin RP2ATU_FLOPPY
    .global ru_floppy_image_end
ru_floppy_image_end:
