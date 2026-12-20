# smclcd: LCDproc driver for the USB LCD used in Supermicro servers

`smclcd` is an [LCDproc](https://github.com/lcdproc/lcdproc) (LCDd) driver for the 2x16 character USB LCD
module (USB `15d9:1133`) fitted to some Supermicro servers and appliances (front-panel modules such as
MCP-210-00007, MCP-210-00033 and MCP-220-00095-0B). This repository also carries a small patch for
pfSense's LCDproc package, so the driver can be chosen in **Services > LCDproc**.

Version **2.0.1**.

## Contents

| File | What |
|---|---|
| `driver/smclcd.c`, `driver/smclcd.h` | the LCDd driver (LCDproc 0.5.9 driver API, libusb-1.0) |
| `prebuilt/` | the driver and the flash helper, ready built for pfSense CE and Ubuntu 24.04 (amd64) |
| `pfsense/System_Patches/pfSense-pkg-LCDproc-smclcd.diff` | patch for pfSense-pkg-LCDproc: adds the `smclcd` driver and a "USB, auto-detected by the driver (smclcd)" COM port |
| `pfsense/devd/smclcd.conf`, `pfsense/devd/smclcd-attach` | FreeBSD/pfSense hot-plug rule and helper: a replugged panel works again without restarting LCDproc |
| `linux/udev/60-smclcd.rules` | Linux hot-plug rule: the same for LCDd running as an unprivileged user on Linux |
| `lcdproc/port-files/` | patches that add the driver to LCDproc 0.5.9's build (they also fit the FreeBSD/pfSense `sysutils/lcdproc` port) |
| `lcdproc/0.5.9-fixes/` | two build fixes for the plain LCDproc 0.5.9 release (the FreeBSD port already carries equivalents) |
| `lcdproc/master/lcdproc-master.patch` | the driver and its build files for LCDproc's development tree (git master) |
| `firmware/` | optional replacement firmware 2.0.1 for the panel: the image, its source and unit tests |
| `tools/smclcd-flash.sh`, `tools/smclcd-dfu.c` | back up, write and restore the panel's firmware over USB |
| `PROTOCOL.md` | the panel's USB protocol, as the driver uses it (factory firmware and firmware 2.x) |
| `tests/` | unit tests for the driver, the hot-plug helper and the flash tools, and a fuzzer for the driver |
| `COPYING` | GNU General Public License, version 2 |
| `LICENSE-APACHE-2.0` | Apache License 2.0 (for the pfSense patch) |

Only parts that have passed a security review and testing are published here. An installer and a hardware
test will follow once they have passed the same review.

## What the driver does

- Text, custom characters (bars, big digits, icons, heartbeat), cursor and backlight.
- All six keys (Up, Down, Left, Right, Enter, Cancel) with auto-repeat.
- The panel can be plugged in after LCDd starts and is picked up again after it is unplugged (on pfSense,
  where LCDd runs as `nobody`, a replugged panel needs the hot-plug helper: see below).
- `CharMap=` selects one of LCDproc's HD44780 character maps for non-ASCII text.
- Works with the module's original firmware (revision 1.2). With firmware 2.x it also sets the backlight
  level (`Brightness=`, `OffBrightness=`), keeps the panel awake, sets its clock, and hands the panel back
  to its own idle clock when LCDd exits.

## pfSense: applying the GUI patch

The patch fits pfSense-pkg-LCDproc 0.12_1 (pfSense CE 2.7.2) and 0.12.4 (pfSense CE 2.9.x and Plus).

1. Install the **System Patches** package. In **System > Patches**, add a patch: paste the contents of
   `pfSense-pkg-LCDproc-smclcd.diff`, set **Path Strip Count** to **1** and **Base Directory** to `/`, tick
   **Auto Apply**, save, then click **Apply**.
2. In **Services > LCDproc**: Enable, **COM port** "USB, auto-detected by the driver (smclcd)", **Driver**
   `smclcd`, **Display size** 2 rows 16 columns, Save. Saving with any other COM port for `smclcd` is refused
   with an explanation.

After an update of the LCDproc package, the patch is re-applied at the next boot (Auto Apply), or at once
with **Apply** in System Patches.

The driver itself is installed separately, see the next section. Do that first: LCDd cannot start without it.

## Installing the driver

LCDproc 0.5.9 has to be installed already (on pfSense: the LCDproc package). As root, from this directory:

```sh
# pfSense CE 2.7.2 or 2.9.2
install -m 755 prebuilt/freebsd-amd64/smclcd.so /usr/local/lib/lcdproc/smclcd.so
# Ubuntu 24.04
install -m 644 prebuilt/linux-amd64/smclcd.so /usr/lib/x86_64-linux-gnu/lcdproc/smclcd.so
```

On pfSense, choose the driver in Services > LCDproc (above). On Linux, set `Driver=smclcd` in `/etc/LCDd.conf`
and restart LCDd. Then install the hot-plug files for your system (below). Checksums and the source of these
files: [prebuilt/README.md](prebuilt/README.md). For other systems: "Building the driver".

## FreeBSD/pfSense: hot-plug helper

LCDd opens the panel as root and then runs as `nobody`. When the panel is unplugged and plugged in again (or
was not connected when LCDd started), devd runs `smclcd-attach`, which gives `nobody` read/write access to
that one device node (owner, mode 0600) and detaches FreeBSD's HID driver from it. No other USB device is
touched. As root:

```sh
install -d -m 755 /usr/local/etc/devd
install -m 644 pfsense/devd/smclcd.conf /usr/local/etc/devd/
install -m 755 pfsense/devd/smclcd-attach /usr/local/libexec/
service devd restart
usbconfig | grep -iE 'SuperMicro LCD|0x15d9'         # the panel's ugenB.D
/usr/local/libexec/smclcd-attach ugenB.D            # once, for a panel already plugged in
```

`smclcd-attach --dry-run ugenB.D` shows what it would change without changing anything. Every action goes to
syslog (tag `smclcd`) and to `/var/log/smclcd-attach.log`. If LCDd runs as another user, change
`nobody` in `smclcd.conf`.

## Linux: hot-plug rule

LCDd drops to `nobody` (its default `User=`) after opening the panel. So that it can reopen a replugged
panel, `60-smclcd.rules` gives that user read/write access to this one device (owner, mode 0600); the driver
then detaches the kernel HID driver itself, so no helper is needed. As root:

```sh
install -m 644 linux/udev/60-smclcd.rules /etc/udev/rules.d/
udevadm control --reload && udevadm trigger --subsystem-match=usb --attr-match=idVendor=15d9
```

If LCDd runs as another user (`User=` in `LCDd.conf`), change `OWNER` in the rule.

## Panel firmware (optional)

`firmware/smclcd-fw-2.0.1.hex` replaces the firmware inside the panel. It adds backlight levels and shows a big
clock while LCDd is not running. The driver works without it.

**Before you start:**

- A panel with its original firmware can only be updated with the **PSEN** jumper on the module's circuit board
  fitted, so the module has to be opened. The same goes for every later update or restore.
- `smclcd-flash` saves the panel's current firmware in `/root/smclcd-firmware-backups/` before it erases
  anything. Copy that backup somewhere safe: the original firmware is not available here.
- It is written for modules with the Atmel AT89C5130A (board FP-LCD-M1) and refuses any other chip. Flashing is at
  your own risk; there is no warranty.

Install, as root (pfSense shown; on Linux use `prebuilt/linux-amd64/smclcd-dfu`):

```sh
install -d -m 755 /usr/local/libexec /usr/local/share/smclcd
install -m 700 tools/smclcd-flash.sh /usr/local/sbin/smclcd-flash
install -m 700 prebuilt/freebsd-amd64/smclcd-dfu /usr/local/libexec/smclcd-dfu
install -m 644 firmware/smclcd-fw-2.0.1.hex /usr/local/share/smclcd/firmware.hex
```

Then:

```sh
smclcd-flash status             # which firmware the panel runs
smclcd-flash --dry-run flash    # checks the panel and the image, changes nothing
smclcd-flash flash              # back up, erase, write, verify, start; it says when to fit and remove the jumper
smclcd-flash restore            # put the original firmware back from the backup
```

## Building the driver

Only needed for other systems than those in `prebuilt/`. The driver is built inside LCDproc's source tree. Start from the LCDproc 0.5.9 release tarball
(`lcdproc-0.5.9.tar.gz` from the [v0.5.9 release](https://github.com/lcdproc/lcdproc/releases/tag/v0.5.9),
sha256 `d48a915496c96ff775b377d2222de3150ae5172bfb84a6ec9f9ceab962f97b83`). Build tools: a C compiler,
autoconf, automake, pkg-config and libusb-1.0 (on FreeBSD libusb is part of the base system).

```sh
tar xzf lcdproc-0.5.9.tar.gz && cd lcdproc-0.5.9
for p in ../smclcd/lcdproc/0.5.9-fixes/patch-* ../smclcd/lcdproc/port-files/patch-smclcd-*; do
  patch -p0 < "$p"
done
cp ../smclcd/driver/smclcd.c ../smclcd/driver/smclcd.h server/drivers/
autoreconf -fi
./configure --enable-drivers=smclcd --enable-libusb-1-0 --disable-libusb
make
# the module: server/drivers/smclcd.so
```

The steps are the same on FreeBSD and Linux. pfSense has no compiler: build on FreeBSD and copy the file over. The
flash helper is one file:

```sh
cc -O2 -Wall -Wextra -o smclcd-dfu tools/smclcd-dfu.c -lusb                                      # FreeBSD
cc -O2 -Wall -Wextra -o smclcd-dfu tools/smclcd-dfu.c $(pkg-config --cflags --libs libusb-1.0)  # Linux
```

For LCDproc's development tree, `git apply lcdproc/master/lcdproc-master.patch` adds the driver, its build
entries, its `LCDd.conf` section and its documentation in one step; then build as usual.

## Testing

After building (above), in the same tree's `server/drivers` directory, with this repository next to
`lcdproc-0.5.9` as `smclcd`. The unit tests need CMocka; the fuzzer needs clang. Both run without root and
without a panel.

Unit tests (with AddressSanitizer and UndefinedBehaviorSanitizer):

```sh
cd lcdproc-0.5.9/server/drivers
cc -std=gnu99 -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all \
   -DHAVE_CONFIG_H -I. -I.. -I../.. -I../../shared $(pkg-config --cflags libusb-1.0 cmocka) \
   -DDRIVER_C='"smclcd.c"' -o unit-driver ../../../smclcd/tests/unit-driver.c lcd_lib.c adv_bignum.c \
   $(pkg-config --libs libusb-1.0 cmocka)
./unit-driver
```

Fuzzer (libFuzzer; it plays both the panel and LCDd):

```sh
clang -g -O1 -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=undefined \
   -DHAVE_CONFIG_H -I. -I.. -I../.. -I../../shared $(pkg-config --cflags libusb-1.0) \
   -DSMCLCD_C='"smclcd.c"' -o fuzz-driver ../../../smclcd/tests/fuzz-driver.c lcd_lib.c adv_bignum.c \
   $(pkg-config --libs libusb-1.0)
mkdir -p corpus && ./fuzz-driver -max_total_time=600 corpus
```

Hot-plug helper and flash script: `sh tests/test-smclcd-attach.sh` and `sh tests/test-smclcd-flash.sh` from this
repository (any POSIX shell).

Flash helper, against a simulated bootloader, also from this repository:

```sh
cc -std=gnu99 -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all \
   $(pkg-config --cflags libusb-1.0 cmocka) -DDFU_C='"../tools/smclcd-dfu.c"' -o unit-dfu tests/unit-dfu.c \
   $(pkg-config --libs cmocka)
./unit-dfu
```

Firmware: `make test` in `firmware/` (needs gcc).

## Tested

- Factory firmware 1.2 and firmware 2.x panels; FreeBSD 15 and Ubuntu 24.04 builds of the module (from the
  0.5.9 release with these patches); `lcdproc-master.patch` applied and built on LCDproc master (e827e66) on
  FreeBSD 15 and Ubuntu 24.04.
- pfSense CE 2.7.2 (LCDproc 0.12_1): patch applied with System Patches, LCDd running the driver, Save
  validation. LCDproc 0.12.4: the patch applies cleanly and the patched files pass `php -l`.
- pfSense CE 2.9.2 (LCDproc 0.12.4): LCDd runs with the prebuilt driver; not yet tried there with a panel.
- Hot-plug helper: unit tests (`tests/test-smclcd-attach.sh`, run without root: malformed device names,
  usage errors, dry run, the device-node change, the HID-driver detach) under FreeBSD sh, dash and bash; run
  on pfSense CE 2.7.2 with the panel (a physical replug: devd ran it and LCDd reconnected).
- Firmware 2.0.1: written to a panel with `smclcd-flash` (with the jumper) and read back; the hardware test with
  the driver (display, all keys, backlight, clock, replug) passed. Version 2.0.0, which differs only in its USB
  names, ran 15 minutes under load and 3 minutes idle without an error or an unexpected restart.
- Flash tools: backup, erase, write and verify on pfSense CE 2.7.2; unit tests on FreeBSD and Linux.
- Linux udev rule: LCDd running as `nobody` on Ubuntu 24.04 opens and reopens the panel.
- Unit tests, a fuzzer (libFuzzer with AddressSanitizer and UndefinedBehaviorSanitizer) over the USB input
  and the LCDd client calls, and hardware tests with the panel.

## Security

Reviewed on 2026-12-19: the whole driver (every function; an hour of fuzzing on FreeBSD and on Linux, static
analysers, valgrind), the pfSense patch, the hot-plug helper (it runs as root) and rule, the Linux udev rule and
the LCDproc build patches. Reviewed on 2026-12-20: the panel firmware and the flash tools (both in full).
Please report security problems privately through GitHub (this repository's **Security** tab, **Report a
vulnerability**) rather than in a public issue. Report other problems as a
[GitHub issue](https://github.com/Antwony169/smclcd/issues).

## Origin

The panel's interfaces (USB protocol, pin connections, commands) were learned by reverse engineering the
vendor's library and the module's original firmware, so that the panel can be used on systems the vendor's
software does not support. The driver and firmware are our own code: no Supermicro code is included, and neither
the vendor's software nor the original firmware is distributed here.

## License

The driver, the panel firmware, the hot-plug helper, the flash tools, the tests and the LCDproc build patches are
licensed under the GNU General
Public License, version 2 or (at your option) any later version, the same as LCDproc: see [COPYING](COPYING). The pfSense patch modifies Netgate's
pfSense-pkg-LCDproc, which is licensed under the Apache License 2.0, and is distributed under the same
license: see [LICENSE-APACHE-2.0](LICENSE-APACHE-2.0).

"Supermicro" is used only to describe the hardware this driver works with; this project is not
affiliated with or endorsed by Super Micro Computer, Inc.
