/*
 * log.h - Event log for development builds.
 *
 * An 8051 has no room for formatted text, so a log entry is an event code and
 * two detail bytes, sent to the host as a panel packet of group 0x7E
 * (aa 7e code detail1 detail2; codes in log_events.h). Production builds
 * (FW_LOG 0) compile every LOG_EVENT away.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef LOG_H
#define LOG_H

#include "config.h"
#include "reports.h"

#if FW_LOG
#include "log_events.h"

#define LOG_EVENT(event, first, second) reports_log((event), (first), (second))
#else
#define LOG_EVENT(event, first, second) ((void)0)
#endif

#endif /* LOG_H */
