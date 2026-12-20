/*
 * log_events.h - Event codes and constants of the development builds' event
 * log. Included only when FW_LOG is on (by log.h), so production builds do
 * not define them (MISRA C:2012 rule 2.5: no unused macros).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef LOG_EVENTS_H
#define LOG_EVENTS_H

/* Group of a log entry: aa 7e code detail1 detail2 */
#define REPORT_GROUP_LOG 0x7Eu
/* Log entries waiting to be sent */
#define LOG_QUEUE_LEN 4u

/* Event codes: detail1, detail2 */
#define LOG_STARTED 0x01u       /* firmware major, minor */
#define LOG_USB_RESET 0x02u     /* -, - */
#define LOG_CONFIGURED 0x03u    /* configuration value, - */
#define LOG_STALL 0x04u         /* bmRequestType, bRequest */
#define LOG_CTRL_ABORT 0x05u    /* bRequest, stage (STAGE_DATA, STAGE_STATUS) */
#define LOG_BAD_PACKET 0x06u    /* first byte, group */
#define LOG_UNKNOWN_CMD 0x07u   /* group, sub-command */
#define LOG_LCD_TIMEOUT 0x08u   /* -, - */
#define LOG_BOOTLOADER 0x09u    /* -, - */
#define LOG_REPLY_DROPPED 0x0Au /* group, byte 2 of the dropped packet */
#define LOG_LOG_DROPPED 0x0Bu   /* number of log entries lost, - */
#define LOG_LCD_READY 0x0Cu     /* LCD status after initialization, - */
#define LOG_BACKLIGHT 0x0Du     /* brightness level, DIMMER_DARK/FULL/PWM */
#define LOG_CONTROL 0x0Eu       /* CONTROL_TAKEN/RELEASED/HOST_GONE/SILENT, - */
#define LOG_TICK_STARTED 0x0Fu  /* timer 2 reload high, low byte */
#define LOG_BAD_TIME 0x10u      /* hours, minutes of a rejected command 0B */

/* Detail of LOG_CTRL_ABORT: the stage of the control transfer that failed */
#define STAGE_DATA 1u
#define STAGE_STATUS 2u

#endif /* LOG_EVENTS_H */
