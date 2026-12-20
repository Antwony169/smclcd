/*
 * bootloader.h - Constants for restarting into the on-chip USB bootloader.
 * Included only by development builds (FW_DEV), the only ones that can do it
 * (MISRA C:2012 rule 2.5: no unused macros in production builds).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef BOOTLOADER_H
#define BOOTLOADER_H

/* Long enough for the host to see the panel go before the jump. */
#define BOOT_DETACH_MS 200u
/* AUXR1.ENBOOT: map the boot ROM at F400h-FFFFh (datasheet, "In-System
 * Programming"). */
#define ENBOOT 0x20u
/* The USB bootloader's entry. No suffix: it is used inside __asm. */
#define BOOTLOADER_ADDR 0xF400
/* Payload of the restart-into-bootloader command: 'B' 'O' 'O' 'T' */
#define MAGIC_B 0x42u
#define MAGIC_O 0x4Fu
#define MAGIC_T 0x54u

#endif /* BOOTLOADER_H */
