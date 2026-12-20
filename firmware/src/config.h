/*
 * config.h - Build configuration: firmware version, USB identity, and what
 * the production and development builds include.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef CONFIG_H
#define CONFIG_H

/*
 * Firmware revision, reported by the protocol's revision request (group 01).
 * The factory firmware reports 1.2; 2.x tells the driver it talks to this
 * firmware.
 */
#define FW_MAJOR 2u
#define FW_MINOR 0u
/* The same version as text, for the banner and the USB serial number. */
#define FW_VERSION_TEXT "2.0"

/* The module's own USB ID, so drivers and hot-plug rules keep working. The
 * names below are ours: this firmware does not claim to be Supermicro's. */
#define USB_VID 0x15D9u
#define USB_PID 0x1133u
/* No shift: SDCC shifts a small constant as 8-bit, which gives 0. */
#define USB_BCD_DEVICE ((FW_MAJOR * 256u) + FW_MINOR)

/*
 * FW_DEV (make DEV=1): development build. It adds:
 *  - the command that restarts the panel into the on-chip USB bootloader, so
 *    it can be reflashed without the PSEN jumper, by any program that can open
 *    the panel's USB device;
 *  - event logging over USB (FW_LOG).
 * and leaves the watchdog off: once started it cannot be stopped except by a
 * reset, and Atmel's bootloader does not service it, so it would reset the
 * panel in the middle of a flash.
 */
#ifndef FW_DEV
#define FW_DEV 0
#endif

#if FW_DEV
#define FW_WATCHDOG 0
#define FW_LOG 1
#define USB_SERIAL FW_VERSION_TEXT ".1-dev"
#else
#define FW_WATCHDOG 1
#define FW_LOG 0
#define USB_SERIAL FW_VERSION_TEXT ".1"
#endif

/*
 * Backlight level while no driver controls the panel (control.h): 26 of 255
 * looks like about 20% (chosen by eye).
 */
#define IDLE_BRIGHTNESS 26u

/*
 * While idle, a key press raises the backlight to IDLE_WAKE_BRIGHTNESS until
 * IDLE_WAKE_MS after the last key is let go (80 % for 7 s). 198 is 80 %
 * on the driver's curve (10 % = 13, 20 % = 26, 100 % = 255; linear from 20 %).
 */
#define IDLE_WAKE_BRIGHTNESS 198u
#define IDLE_WAKE_MS 7000u

#define USB_MANUFACTURER "smclcd project"
#define USB_PRODUCT "smclcd for Supermicro LCD"

#endif /* CONFIG_H */
