# smclcd: LCDproc driver for the USB LCD used in Supermicro servers

Makes the 2x16 USB LCD found in some Supermicro servers (USB `15d9:1133`; modules MCP-210-00007, MCP-210-00033 and
MCP-220-00095-0B) work with [LCDproc](https://github.com/lcdproc/lcdproc), on **pfSense** and **Linux**.

- Text, bars, big digits, icons, backlight and all six keys
- Keeps working when the panel is unplugged and plugged in again
- Works with the panel's original firmware; an optional [replacement firmware][firmware] adds brightness levels and a
  clock

**Documentation: [the wiki][wiki].** Current version: 2.0.2 ([releases][releases]).

## Install on pfSense

Tested on pfSense CE 2.7.2 with a panel and on CE 2.9.2. Details, and how to install by hand: [Install on
pfSense][pfsense].

1. Install the **LCDproc** and **System Patches** packages.
2. As root, in a shell (console option 8 or SSH), download the installer into a new folder only root can use, check it
   and run it:

   ```sh
   mkdir -m 700 /tmp/smclcd-2.0.2 && cd /tmp/smclcd-2.0.2
   fetch https://github.com/Antwony169/smclcd/releases/download/v2.0.2/smclcd-pfsense-2.0.2.tar.gz
   sha256 -c 5f06062091acc057bda0e0f30cee1e6af2f8f30b2d9f538391810d85062c2c7e smclcd-pfsense-2.0.2.tar.gz
   tar xzf smclcd-pfsense-2.0.2.tar.gz
   sh smclcd-pfsense-2.0.2/install.sh
   ```

   `sha256 -c` must not say `[ Failed ]` (the same hash is on the [release page][release]). The installer puts the
   driver, the hot-plug helper and the firmware tools in place and adds the driver to the LCDproc page through System
   Patches. `--dry-run` shows what it would change; `--uninstall` removes it all.
3. In **Services > LCDproc**, enable LCDproc with COM port "USB, auto-detected by the driver (smclcd)", driver `smclcd`
   and 2 rows 16 columns.

## Install on Linux

Ready built for Ubuntu 24.04 (amd64). Details: [Install on Linux][linux]. Other systems: [Building from source][build].

```sh
sudo -i
apt install lcdproc
curl -L https://github.com/Antwony169/smclcd/archive/refs/tags/v2.0.2.tar.gz | tar xz
cd smclcd-2.0.2
install -m 644 prebuilt/linux-amd64/smclcd.so /usr/lib/x86_64-linux-gnu/lcdproc/smclcd.so
install -m 644 linux/udev/60-smclcd.rules /etc/udev/rules.d/
udevadm control --reload
udevadm trigger --subsystem-match=usb --attr-match=idVendor=15d9
```

Set `Driver=smclcd` in the `[server]` section of `/etc/LCDd.conf`, add an empty `[smclcd]` section, then run
`systemctl restart lcdproc`.

## Help

- [Settings][settings] and [Troubleshooting][trouble]
- Problems and questions: [issues][issues]
- Security problems: privately, with **Report a vulnerability** on the [Security tab][security]

## License

GNU General Public License, version 2 or later, the same as LCDproc: see [COPYING](COPYING). The pfSense patch
modifies Netgate's LCDproc package and is under the Apache License 2.0: see [LICENSE-APACHE-2.0](LICENSE-APACHE-2.0).

The code is our own and contains no Supermicro code; [how it was made][origin]. "Supermicro" only describes the hardware
this works with: this project is not affiliated with or endorsed by Super Micro Computer, Inc.

[wiki]: https://github.com/Antwony169/smclcd/wiki
[pfsense]: https://github.com/Antwony169/smclcd/wiki/Install-on-pfSense
[linux]: https://github.com/Antwony169/smclcd/wiki/Install-on-Linux
[settings]: https://github.com/Antwony169/smclcd/wiki/Settings
[trouble]: https://github.com/Antwony169/smclcd/wiki/Troubleshooting
[firmware]: https://github.com/Antwony169/smclcd/wiki/Panel-firmware
[build]: https://github.com/Antwony169/smclcd/wiki/Building-from-source
[origin]: https://github.com/Antwony169/smclcd/wiki/Testing-and-security#where-the-code-comes-from
[releases]: https://github.com/Antwony169/smclcd/releases
[release]: https://github.com/Antwony169/smclcd/releases/tag/v2.0.2
[issues]: https://github.com/Antwony169/smclcd/issues
[security]: https://github.com/Antwony169/smclcd/security
