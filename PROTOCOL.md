# Protocol of the USB LCD in Supermicro servers (USB 15d9:1133)

The wire protocol of the 2x16 character USB LCD module (USB `15d9:1133`) fitted to some Supermicro servers,
as the `smclcd` LCDd driver uses it. It was learned by reverse engineering the vendor's LCD library and its
Java front end (shipped with the LCD utilities for Supermicro servers) and the module's original firmware. The
`smclcd` driver and firmware are our own code: no Supermicro code is included.

## Transport

- Claim interface 0 (detach the kernel HID driver first). No control requests are needed; the
  vendor library only issues a GET_DESCRIPTOR(device) as a liveness check after claiming.
- Every message is one 16-byte interrupt transfer. Host -> device on EP 0x02, device -> host on
  EP 0x81. Vendor timeout is 50 ms.

```
byte  0     report ID: 0xBB host->device, 0xAA device->host
byte  1     command group
byte  2     sub-command / argument
byte  3..14 payload (zero padded)
byte  15    checksum: (-(sum of bytes 0..14)) & 0xFF, so all 16 bytes sum to 0 mod 256
```

## Host -> device (`0xBB`)

| bytes 1,2,3 | meaning | vendor function |
|---|---|---|
| `02 00 ii` | HD44780 **instruction** `ii` (RS=0) | init/clear/home/cursor/move |
| `02 01` | read the LCD controller's status (busy flag and address counter) | - |
| `02 02 cc` | write **data** to DDRAM/CGRAM, `cc...` NUL-terminated, bytes 3..14 | putch/printf |
| `02 03` | read 12 bytes from the LCD's address counter (the vendor sets the address with `02 00 aa` first and uses the first byte) | getch |
| `04 00 vv` | output P3.1 = bit 0 of `vv`, and P3.0 low | - |
| `04 01 vv` | output P3.0 = bit 0 of `vv`, and P3.1 low | - |
| `05` | fill the screen with full blocks (`0xFF`) | - |
| `06` | fill the screen with spaces | - |
| `07 vv 00` | backlight: `vv`=1 on, 0 off | set_backlight |
| `08` | **reboot**: the panel leaves the USB bus and restarts (it comes back as a new USB device) | - |
| `01 00 00` | request firmware revision | getrevision |
| `03 00 00` | (prepared before reading a key report; key reports arrive unsolicited) | get_key |

Commands marked `-` are in the factory firmware (and in smclcd's) but the vendor library does not use them,
and neither does the smclcd driver. What the two outputs of `04` are wired to on the module is not known.

Instructions used by the vendor (standard HD44780 values):

- `0x06` entry mode: increment, no shift (sent once at initialization)
- `0x01` clear, `0x02` home
- `0x0C + type` display control: type 0 cursor off (`0x0C`), 2 underline (`0x0E`), 3 blink (`0x0F`)
- `0x80 + 0x40*row + col` set DDRAM address (row 0..1, col 0..15)
- `0x40 + 8*n` set CGRAM address (custom char `n`): standard HD44780, not used by the vendor.

Data writes: the vendor sends at most 11 characters per packet and splits a 16-char line 11 + 5. The
string is NUL-terminated, so character code 0 cannot be sent this way. Custom character 0 is sent as
code 8 instead (HD44780 mirrors CGRAM 0-7 at 8-15).

### Firmware 2.x additions (the smclcd replacement firmware)

The factory firmware reports revision 1.2. Firmware 2.x reports `02 00` and adds:

| bytes 1,2.. | meaning |
|---|---|
| `09 ll` | backlight **brightness** while on: `ll` 0 (dark) to 255 (full), linear duty; starts at 255. `07` still switches on and off, and on means the last `09` level. |
| `0A 00` | **release**: the driver is done; the panel goes idle (see below). |
| `0A 01` | **keepalive**: reply `aa 0a 01 f`, `f` = 1 if the panel was idle until now (its screen was reset: redraw everything). |
| `0B hh mm ss` | set the **time of day** (local, 24 h) for the idle clock; does not take control. Invalid values are ignored. |

**Idle** means no driver controls the panel: blank screen at backlight level 26. The panel starts
idle, leaves it on any command except the revision request, and returns to it on `0A 00`, on a USB
reset or deconfiguration, or when a driver that has sent a keepalive sends nothing for 5 s. A
2.x-aware driver sends a keepalive at least every second and `0A 00` when it closes. Drivers that
never send a keepalive are never timed out.

While idle and once the time is set, the panel shows a big 24-hour HH:MM clock (seven-segment digits
3 cells wide, built from all 8 custom characters; colon = ROM middle dot on both lines). A driver
taking control must reload its own custom characters (the keepalive reply's `f` = 1 says so).

Send `09`, `0A` and `0B` only after the revision reply says 2.x.

## Device -> host (`0xAA`)

| bytes 1.. | meaning |
|---|---|
| `03 kk ee` | key event: `kk` key, `ee` 1 = pressed, 0 = released |
| `02 01 ss` | reply to the status read: `ss` = the controller's status byte |
| `02 03 d0..d11` | reply to `02 03`: 12 bytes from the address counter |
| `01 hh ll` | firmware revision `hh<<8 \| ll` |

Key numbers: 0 Up, 1 Right, 2 Left, 3 Down, 4 Enter, 5 Cancel.
