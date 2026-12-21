/* tusb_config.h - TinyUSB configuration of rp2atu / rp2atu_test (U5): the application owns TinyUSB (target
 * tinyusb_device linked -> LIB_TINYUSB_DEVICE, pico_stdio_usb runs without its own descriptors, tusb_init and IRQ
 * background task). Selected through CFG_TUSB_CONFIG_FILE="rp2atu/port/tusb_config.h" (CMakeLists.txt), so the SDK's
 * pico_stdio_usb/include/tusb_config.h is never read. The bench keeps the SDK default (no file of ours).
 *
 * Composite device (src/hw/usb_desc.c): interfaces 0/1 CDC (console, as the SDK), 2 reset (picotool -f, SDK
 * pico_usb_reset), 3 MSC with one LUN (src/hw/usb_msc_glue.c). core 1 calls tud_task() in thread mode
 * (term_core1.c). */
#ifndef RP2ATU_PORT_TUSB_CONFIG_H
#define RP2ATU_PORT_TUSB_CONFIG_H

#define CFG_TUSB_RHPORT0_MODE (OPT_MODE_DEVICE)

/* The Debug preset compiles TinyUSB with CFG_TUSB_DEBUG=1 (error messages through printf). tud_task now runs in core
 * 1's loop without the stdio_usb mutex: a TinyUSB message would print through stdio_usb, which calls tud_task again
 * (re-entry). The messages are counted instead (usb_msc_glue.c, usb_msc_glue_stats.tusb_logs) and dropped. */
#define CFG_TUSB_DEBUG_PRINTF rp2atu_tusb_log

#define CFG_TUD_ENDPOINT0_SIZE 64

/* CDC as the SDK's stdio_usb configuration (full speed: 64 B FIFOs and endpoint buffer) */
#define CFG_TUD_CDC 1
#define CFG_TUD_CDC_RX_BUFSIZE 64
#define CFG_TUD_CDC_TX_BUFSIZE 64
#define CFG_TUD_CDC_EP_BUFSIZE 64

/* MSC: one LUN, a 4 KB endpoint buffer (8 sectors per READ10/WRITE10 callback) */
#define CFG_TUD_MSC 1
#define CFG_TUD_MSC_EP_BUFSIZE 4096

/* the reset interface has its own class driver (pico_usb_reset, usbd_app_driver_get_cb), not TinyUSB's vendor class */
#define CFG_TUD_VENDOR 0
#define CFG_TUD_HID 0
#define CFG_TUD_MIDI 0

#endif
