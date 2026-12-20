# smclcd panel firmware 2.0.1

Replacement firmware for the 2x16 USB LCD module (USB `15d9:1133`, board FP-LCD-M1, Atmel AT89C5130A).
Its interfaces were learned by reverse engineering the vendor's library and the original firmware; the code is our
own, written from Atmel's datasheet, and no Supermicro code is included. The protocol is in
[PROTOCOL.md](../PROTOCOL.md). It is optional: the `smclcd` driver also works with the original firmware.

It adds to the original firmware: backlight levels, a big 24-hour clock while nothing drives the panel (a key
press brightens it for a few seconds), and a watchdog. It keeps the module's USB ID (`15d9:1133`), so that drivers
and hot-plug rules keep working, but reports its own names: "smclcd project", "smclcd for Supermicro LCD", serial
"2.0.1", device release 2.00. It is not made or endorsed by Super Micro Computer, Inc.

| File | What |
|---|---|
| `smclcd-fw-2.0.1.hex` | the firmware image (Intel hex); checksum in `SHA256SUMS` |
| `src/` | its source |
| `test/` | unit tests that run on a PC; `test/unity/` is [Unity](https://github.com/ThrowTheSwitch/Unity) 2.6.0 |
| `docs/HARDWARE.md` | pins, memory, timers, watchdog, bootloader |
| `docs/MISRA-DEVIATIONS.md` | coding rules and how they are checked |

How to install it: [Panel firmware](https://github.com/Antwony169/smclcd/wiki/Panel-firmware) in the wiki.

## Building

With SDCC 4.2.0 (`sdcc` and `packihx`) and GNU make:

```sh
make            # build/firmware.hex, identical to smclcd-fw-2.0.1.hex
make test       # unit tests (gcc with AddressSanitizer and UndefinedBehaviorSanitizer)
make check      # also clang-format, cppcheck and its MISRA C:2012 addon
```

`make DEV=1` makes a development build. It can be restarted into the bootloader over USB without the jumper by
any program that can open the panel's USB device, and it has no watchdog. Do not use it on a production system.

## License

GNU General Public License, version 2 or (at your option) any later version: see [COPYING](../COPYING). Unity is
under the MIT license: see [test/unity/LICENSE.txt](test/unity/LICENSE.txt).
