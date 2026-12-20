# Hardware: Supermicro FP-LCD-M1 rev 3.00

Sources: board photos; Atmel AT89C5131A datasheet (doc 4338F) and USB bootloader (doc 4287E) (both
published by Atmel/Microchip); pin roles from the board, the panel's
behaviour and analysis of the original firmware.

## MCU

- Atmel AT89C5130A/5131A-UM (VQFP64; marking painted over). dfu-programmer target `at89c5131`
  reads 32 KB of flash; manufacturer 0x58, family 0xD7, product 0xF7, revision 0xDF.
- Crystal Y1: 24 MHz (TKD24.000).
- Jumpers on the front: RESET, EA, PSEN. PSEN jumped at power-up = hardware condition
  (EA = 1, PSEN = 0 at the reset rising edge): the on-chip USB DFU bootloader runs (03eb:2ffd).
- Configuration as shipped: BSB 0xFF, SBV 0x3F, SSB 0xFF (no software security), EB 0xFF,
  HSB 0xFF (BLJB = 1: reset starts the application at 0000h directly; no lock bits).

## Pins

| Function | Pin(s) | Notes |
|---|---|---|
| Keys Up, Right, Left, Down, Enter, Cancel | P1.0-P1.5 | inputs; the protocol's key numbers 0-5 |
| (unknown) | P1.7 | driven low after reset by the original firmware; to be traced on the board |
| LCD data D0-D7 | P0 | HD44780-compatible module on the FPC connector |
| LCD RS / RW / E | P3.5 / P3.6 / P3.7 | |
| Backlight | P2.0 | on/off and brightness; not a PCA pin (PCA CEX0-4 are P1.3-P1.7), so firmware 2.0 dims it by software PWM on timer 1 (below) |
| Two outputs (command 04) | P3.0 / P3.1 | set one, clear the other; purpose unknown (LED? J4?) |
| USB | D+/D- | J2 cable connector, also routed to the J1 PCIe-x1 footprint |

J4 (4-pin, unpopulated, inner-layer traces) is not traced yet. R3 (2 kOhm trimmer) is probably the
LCD contrast.

## Entering the bootloader from firmware (development builds only)

Per doc 4287E figure 3 (high pin count), the bootloader entry at F400h starts the USB DFU loader
directly when FCON = 00h (the hardware-condition path) and otherwise runs the software boot process
(BSB/SBV checks; with SBV = 3Fh it would jump to a "user bootloader" at 3F00h). FCON resets to 00h.
Steps:

1. detach from USB (USBCON.DETACH) and wait for the host to notice;
2. disable interrupts, stop the timers;
3. make sure FCON = 00h;
4. set ENBOOT (AUXR1.5) to map FM1 (the boot ROM) at F400h-FFFFh;
5. LJMP F400h.

No boot setting (BLJB, BSB, SBV) is changed, so a power cycle runs the application again.

## Memory

256 bytes of internal RAM hold the variables and the stack; buffers and queues live in the 1 KB of
on-chip expanded RAM (ERAM, `__xdata`). That is only safe because AUXR keeps its reset value
`0X0X 1100b` (EXTRAM = 0, 1 KB ERAM): MOVX then stays on-chip and never drives P0, P2, P3.6 (LCD RW)
or P3.7 (LCD E). The firmware never writes AUXR, and the linker is limited to that 1 KB
(`--xram-size 0x400`).

## Timers and interrupts

| Resource | Use | Notes |
|---|---|---|
| Timer 0 | unused | Until r6 it was the tick, reloaded by its interrupt: about 20 counts lost per ms (1 % slow), fine for keys, not for a clock. |
| Timer 2, vector 5 (002Bh), low priority | 1 ms tick (`tick.c`), and through it the idle clock | 16-bit auto-reload from RCAP2 = 65536 - 2000 (timers count at 2 MHz in X1 mode): the hardware reloads, so the tick is as accurate as the crystal. The handler clears TF2 (timer 2 does not) and counts. |
| Timer 1, vector 3 (001Bh), high priority (PT1L) | Backlight PWM (`backlight.c`) | Mode 1. Runs only for levels 1-254: two interrupts per cycle, each loads the other phase. Cycle 2040 counts (1.02 ms, about 980 Hz); one level = 8 counts; each phase at least 40 counts (20 us). Steady on (255) and dark (0 or switched off) stop the timer. |
| USB | polled from the main loop | no USB interrupt |

The PWM handler keeps the phase in a variable instead of reading P2.0 back: a bit test on a port
reads the pin, which the backlight's driver stage can pull away from the written level. Interrupt
latency (about 10-15 machine cycles before the reload is written) lengthens both phases equally,
so the duty is within about 1% of level/255. Brightness is linear duty; any perceptual curve is
the host's job (the driver), so it can change without reflashing.

## Watchdog

Production builds start the hardware watchdog at WDTPRG = 7: 16384 x 2^7 machine cycles, 1.05 s at
24 MHz in X1 mode (datasheet table 110). It is serviced only from the main loop; the longest
blocking step is a control transfer of three stages at 200 ms each. Development builds leave it
off: once started it cannot be stopped except by a reset, and Atmel's bootloader, which a
development build can jump to, does not service it.

## Development builds: event log over USB

`make DEV=1` adds an event log: an 8051 has no room for formatted text, so each entry is a panel
packet `aa 7e code detail1 detail2` sent after any replies and key events (codes in `src/log.h`).
Production builds compile every `LOG_EVENT` away.

## Register reference (bits the code does not define)

The code defines only the bits it uses (MISRA C:2012 rule 2.5). The full registers, from the
datasheet's register summary (doc 4338F):

| Register | Address | Bits 7..0 | Used by this firmware |
|---|---|---|---|
| USBCON | BCh | USBE, SUSPCLK, SDRMWUP, DETACH, UPRSM, RMWUPE, CONFG, FADDEN | USBE, DETACH, CONFG, FADDEN |
| USBADDR | C6h | FEN, UADD6..0 | FEN, address |
| USBINT | BDh | -, -, WUPCPU, EORINT, SOFINT, -, -, SPINT | WUPCPU, EORINT, SPINT |
| UEPSTAX | CEh | DIR, RXOUTB1, STALLRQ, TXRDY, STLCRC, RXSETUP, RXOUTB0, TXCMP | all but RXOUTB1 (no ping-pong endpoints) |
| UEPCONX | D4h | EPEN, -, -, -, DTGL, EPDIR, EPTYPE1, EPTYPE0 | whole value (table 90) |
| PLLCON | A3h | -, -, -, -, -, EXT48, PLLEN, PLOCK | PLLEN, PLOCK |
| AUXR1 | A2h | -, -, ENBOOT, -, GF3, -, -, DPS | ENBOOT (development builds) |
| WDTPRG | A7h | -, -, -, -, -, S2, S1, S0 | S2..S0 |
| FCON | D1h | FPL3..0, FPS, FMOD1, FMOD0, FBUSY | written 00h before the bootloader jump |

## The chip is an AT89C5130A (16 KB flash)

Read through the PSEN-entered bootloader with dfu-programmer's
`at89c5131` (32 KB) target, the upper 16 KB reads as 0xFF. Read through the bootloader entered from
our firmware, the same addresses return values that differ from one read to the next (276 of 16384
bytes between two reads), while the lower 16 KB reads identically and matches the image. Addresses
above 16 KB are not on the chip: the reads go out to the external bus (P0 is the LCD bus). A photo
of one panel reads "...0A-U...", which fits "AT89C5130A-UM".

Consequences: dfu-programmer target **`at89c5130`**; the firmware stays within 16 KB (the Makefile's
`--code-size 0x4000`). With the 32 KB target the bootloader's blank check after an erase fails on
that noise (`errCHECK_ERASED`), which looked like a failed erase.

After the bootloader's "start" command nothing happens until the next USB bus reset: the bootloader
starts the firmware then (normal DFU behaviour: manifestation, then reset). `smclcd-dfu`
sends that reset. The firmware itself starts with a 50 ms simulated unplug
(`usb_init()`), so after any restart (a watchdog reset in particular) the host enumerates it afresh
instead of addressing a device that has lost its address.
