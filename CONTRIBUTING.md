# Contributing

Pull requests and controller reports are welcome.

## Reporting a controller

Open an issue (or a pull request that edits the table in the README) with:

1. The controller's name and the output of `build/gipbridged --list`
2. Whether the Xbox button lights up, and whether `gipbridged --monitor` shows input
3. If it doesn't work, about 5 seconds of `build/gipbridged -v` output while you press a few buttons. Stop the LaunchAgent first so the two don't fight over the device.

## Adding startup packets for a controller

Some controllers need more than the standard power-on packet before they send input. These packets live in the `gip_init_packets` table in [`src/daemon/gip.c`](src/daemon/gip.c). Each entry has a vendor ID and product ID (`0` matches any) plus the raw packet. Byte 2, the sequence number, is filled in when the packet is sent.

The Linux [`xpad`](https://github.com/torvalds/linux/blob/master/drivers/input/joystick/xpad.c) driver's `xboxone_init_packets` table is a good place to look for the packet a controller needs.

## Layout

| Path | What it is |
|---|---|
| `include/gipbridge.h` | Shared-memory layout used by both sides. Bump `GIPB_VERSION` if you change it. |
| `src/daemon/` | macOS daemon: USB handling (`main.c`) and GIP decoding (`gip.c`) |
| `src/wine/` | The XInput DLL and its export lists |
| `src/native/` | The library for native Mac games |
| `src/web/` | Optional JSON and browser input adapters. Run `node tools/web-test.mjs` to test without hardware. |
| `tools/xinput-test.c` | Windows test program that prints controller state under Wine |
| `tools/native-test.m` | Tests the native library against a fake daemon (`make test-native`) |
| `tools/options-test.c` | Tests the worn-controller options without a controller (`make test-options`) |
| `scripts/` | LaunchAgent and per-game installers |

## Testing the Wine side without a game

```sh
WINEPREFIX=/path/to/prefix wine build/wine/xinput-test.exe 10
```

It prints the path of the XInput DLL it loaded, then every state change for 10 seconds. It also gives a short rumble when a controller connects.

## Style

C11, four-space indents, and as few dependencies as possible. The daemon only needs libusb, and the DLL only needs kernel32.
