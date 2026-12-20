# Coding standard and MISRA deviations

This firmware follows three layers (decided 2026-12-13):

1. **MISRA C:2012** as the language subset, checked by cppcheck's MISRA addon on both build
   flavours (`make misra`). Rules this project does not follow are listed below, with reasons,
   as *MISRA Compliance:2020* asks for advisory rules.
2. **BARR-C:2018** for layout and naming (`.clang-format`).
3. **SEI CERT C** for the code that handles untrusted input: everything received over USB
   (`usb.c` request handling, `proto.c` command decoding). Lengths are checked before every copy,
   packets are validated (first byte, checksum) before they are acted on.

The firmware is not safety-critical. MISRA's rule texts are licensed and not in this repository;
cppcheck reports rule numbers only (`--rule-texts` needs the licensed text).

## Deviations

| Rule | Category | Where | Rationale | Our own rule instead |
|---|---|---|---|---|
| 15.5 single point of exit | Advisory | whole project | The rule's intent is that nothing a function holds is left behind on an early return. Functions that hold nothing return early from guard clauses, which keeps nesting at two levels and is the common industry deviation (e.g. Linux kernel style). | A function that holds a resource (interrupts masked, a critical section, a claimed peripheral) has a single exit at the end, or one cleanup path. Today: `tick_ms()` (masks the timer interrupt); `board_enter_bootloader()` does not return. |

## Followed, with notes

- **2.5 (no unused macros):** only bits the code uses are defined; the full registers are tabled
  in `docs/HARDWARE.md`. Macros used only by development builds (`LOG_*`, the bootloader
  address) are defined only in those builds.
- **8.9 (block scope for single-function objects):** buffers and tables used by one function are
  `static` inside it; descriptor tables each sit in a small function that returns them (the
  pattern of USB stacks' descriptor callbacks). Objects shared by several functions of one module
  (the control-transfer scratch buffer, the endpoint state) are `static` at file scope, private to
  that module; nothing is `extern` except the modules' functions.

## How it is checked

`make misra` runs cppcheck's MISRA addon on both flavours (`FW_DEV=0` and `1`); `make check`
includes it. Two analysis settings, neither of them a deviation:

- `test/analysis/AT89C513xA.h` stands in for SDCC's chip header: it declares the registers and
  port bits the firmware uses as `volatile` objects, so every register access is analysed (SDCC's
  `SFR`/`SBIT` syntax is not C that cppcheck understands).
- cppcheck lists the macros of headers that are only included in the *other* flavour (inside a
  switched-off `#if`), and the addon then calls them unused. Each run skips rule 2.5 in exactly
  those headers: `bootloader.h` and `log_events.h` for production, `watchdog.h` for development.
