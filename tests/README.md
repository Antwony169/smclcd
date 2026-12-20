# Testing

First [build the driver](https://github.com/Antwony169/smclcd/wiki/Building-from-source). Then work in the same tree's
`server/drivers` directory, with this repository next to `lcdproc-0.5.9` as `smclcd`. The unit tests need CMocka; the fuzzer needs clang. Both run without root and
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

pfSense installer: `sh tests/test-install.sh` (modes, help, and the checked private copy of the bundle) and
`sh tests/test-systempatches-log.sh` (where the System Patches helper logs; needs `php`). Run them as an ordinary
user: they work in temporary folders and change nothing else.

Flash helper, against a simulated bootloader, also from this repository:

```sh
cc -std=gnu99 -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all \
   $(pkg-config --cflags libusb-1.0 cmocka) -DDFU_C='"../tools/smclcd-dfu.c"' -o unit-dfu tests/unit-dfu.c \
   $(pkg-config --libs cmocka)
./unit-dfu
```

Firmware: `make test` in `firmware/` (needs gcc).
