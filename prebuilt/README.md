# Prebuilt driver and flash helper

Version 2.0.1, for 64-bit x86 (amd64) systems with LCDproc 0.5.9.

| Folder | Tested on | Built on |
|---|---|---|
| `freebsd-amd64/` | pfSense CE 2.7.2 (FreeBSD 14.0) with a panel; pfSense CE 2.9.2 (FreeBSD 16.0): loads and runs, not yet tried there with a panel | FreeBSD 15.0, clang 19.1.7 |
| `linux-amd64/` | Ubuntu 24.04 | Ubuntu 24.04, gcc 13.3.0 |

Each has `smclcd.so` (the LCDd driver) and `smclcd-dfu` (used by `tools/smclcd-flash.sh`). On other versions,
try them or build your own.

Check the files before installing them as root:

```sh
cd prebuilt && sha256sum -c SHA256SUMS      # Linux; on FreeBSD/pfSense compare with: sha256 freebsd-amd64/*
```

They are built only from this repository and the LCDproc 0.5.9 release, with the steps in the
[wiki](https://github.com/Antwony169/smclcd/wiki/Building-from-source). On the build systems in the table, the same steps give the same `smclcd.so`, byte for byte.

## Source and license

GNU General Public License, version 2 or later: see [COPYING](../COPYING). `smclcd.so` contains parts of LCDproc
0.5.9. Its complete source is `driver/` and `lcdproc/` in this repository plus the
[LCDproc 0.5.9 release](https://github.com/lcdproc/lcdproc/releases/tag/v0.5.9) (`lcdproc-0.5.9.tar.gz`). The
source of `smclcd-dfu` is `tools/smclcd-dfu.c`.
