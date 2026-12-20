/*
 * board.c - The panel's hardware outside the LCD, USB and backlight: ports,
 * the two command-04 outputs, watchdog, reboot, bootloader entry.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "board.h"

#include "config.h"
#include "hw.h"
#include "lcd.h"
#include "log.h"
#include "tick.h"
#include "usb.h"
#if FW_DEV
#include "bootloader.h"
#endif
#if FW_WATCHDOG
#include "watchdog.h"
#endif

/* Long enough for the host to see the panel go. */
#define DETACH_MS 100u

#if FW_DEV
static void quiet_hardware(void);
#endif

/**
 * board_init() - Put the ports in their working state and enable interrupts.
 *
 * Side effects: writes P1 (keys as inputs, P1.7 low), enables interrupts
 * globally. The backlight pin belongs to backlight.c.
 */
void board_init(void)
{
    P1 = P1_INIT;
    EA = true;
}

/**
 * board_keys_pressed() - Read the six key pins.
 *
 * Side effects: none (reads P1).
 *
 * Return: bitmap of keys that read as pressed (bit k = key k; the pins are
 * active low).
 */
uint8_t board_keys_pressed(void)
{
    return (uint8_t)((uint8_t)~P1 & KEY_PINS_MASK);
}

/**
 * board_set_outputs() - Command 04: drive one output, the other low.
 * @which: 0 for P3.1 (TXD), 1 for P3.0 (RXD); other values do nothing.
 * @value: the level for the chosen output.
 *
 * Side effects: writes P3.0 and P3.1 (as the factory firmware does).
 */
void board_set_outputs(uint8_t which, bool value)
{
    if (which == 0u)
    {
        OUT_TXD_PIN = value;
        OUT_RXD_PIN = false;
    }
    else if (which == 1u)
    {
        OUT_RXD_PIN = value;
        OUT_TXD_PIN = false;
    }
    else
    {
        /* unknown output: ignore, as the factory firmware does */
    }
}

/**
 * board_watchdog_start() - Start the watchdog (production builds).
 *
 * Once started it cannot be stopped except by a reset, so development builds
 * leave it off: the USB bootloader they can jump to does not service it.
 *
 * Side effects: starts the hardware watchdog (about 1 s) when FW_WATCHDOG.
 */
void board_watchdog_start(void)
{
#if FW_WATCHDOG
    WDTPRG = (uint8_t)((WDTPRG & (uint8_t)~WDT_PERIOD_MASK) | WDT_PERIOD_1S);
    board_watchdog_service();
#endif
}

/**
 * board_watchdog_service() - Restart the watchdog's count; main loop only.
 *
 * Side effects: writes WDTRST when FW_WATCHDOG.
 */
void board_watchdog_service(void)
{
#if FW_WATCHDOG
    WDTRST = WDT_KEY1;
    WDTRST = WDT_KEY2;
#endif
}

/**
 * board_reboot() - Command 08: disconnect from USB and reset the chip.
 *
 * Side effects: detaches from USB, then lets the watchdog reset the chip
 * (starting it with the shortest period if it is not running). Does not
 * return.
 */
void board_reboot(void)
{
    usb_detach();
    tick_wait_ms(DETACH_MS);
    WDTPRG = (uint8_t)(WDTPRG & (uint8_t)~WDT_PERIOD_MASK);
    WDTRST = WDT_KEY1;
    WDTRST = WDT_KEY2;
    for (;;)
    {
        /* wait for the watchdog reset */
    }
}

/**
 * board_enter_bootloader() - Restart into the on-chip USB bootloader without
 * the PSEN jumper (development builds; docs/HARDWARE.md).
 *
 * Maps the boot ROM (ENBOOT) and jumps to its entry at F400h with FCON = 00h,
 * the path the bootloader takes for the PSEN hardware condition. If it takes
 * its regular path instead, it starts a "user bootloader" at [SBV]00h unless
 * SBV is FFh: smclcd-flash sets SBV to FFh. No boot setting is changed here,
 * so a power cycle runs this firmware again.
 *
 * Side effects: shows a message, detaches from USB, stops the timer, USB and
 * PLL, jumps to the bootloader. Does not return. Does nothing in production
 * builds.
 */
void board_enter_bootloader(void)
{
#if FW_DEV
    LOG_EVENT(LOG_BOOTLOADER, 0u, 0u);
    lcd_text(0x00u, "Firmware update ");
    lcd_text(0x40u, "bootloader...   ");
    usb_detach();
    tick_wait_ms(BOOT_DETACH_MS);
    quiet_hardware();
    FCON = 0x00u; /* the bootloader's "hardware condition" path */
    AUXR1 |= ENBOOT;
    /* clang-format off */
    __asm
        ljmp    BOOTLOADER_ADDR
    __endasm;
    /* clang-format on */
#endif
}

#if FW_DEV
/**
 * quiet_hardware() - Put interrupts, timer, USB and PLL in their reset state
 * before handing the chip to the bootloader.
 *
 * Side effects: disables interrupts; stops timers 1 and 2 and leaves the
 * backlight steady on, so the message stays readable; switches the USB
 * controller and the PLL off.
 */
static void quiet_hardware(void)
{
    EA = false;
    TR2 = false;
    ET2 = false;
    T2CON = 0u;
    TR1 = false;
    ET1 = false;
    BACKLIGHT_PIN = true;
    TMOD = 0u;
    TCON = 0u;
    usb_off();
}
#endif
