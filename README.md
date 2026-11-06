# gip-bridge

Use third-party wired Xbox One / Xbox Series controllers (PowerA, PDP, Hori, and others) on macOS in Windows games running under Wine (Highball, CrossOver, Whisky, Sikarugir, Heroic and so on), and in native Mac games built by [nxnative](https://github.com/seedds/nxnative) or [NX2Apple](https://github.com/LNPANDY/NX2Apple).

## Why these controllers don't work on a Mac

Xbox One and Series controllers speak a USB protocol called GIP. macOS ships a GIP driver, but it only loads for controllers made by Microsoft. A PowerA or PDP controller speaks exactly the same protocol, but macOS ignores it, so it never turns on (the Xbox button stays dark) and no app can see it.

Apps can talk to the controller directly from user space, but they can't easily hand it to games as a controller. Creating a virtual gamepad on macOS needs an entitlement that Apple has to grant. gip-bridge avoids that problem one game at a time. Games running under Wine ask Windows' XInput API for controller state, so we supply our own XInput DLL. Games built by nxnative ask Apple's GameController framework, so we load a small library into the game that adds the controller there.

## How it works

```
controller ──USB──▶ gipbridged ──shared file──▶ xinput1_4.dll ──▶ game
                   (macOS, libusb)  /tmp/gip-bridge.state   (inside Wine)
```

- **`gipbridged`** is a small macOS daemon. It finds every USB device with a GIP interface (class `ff/47/d0`), wakes it up, decodes its input, and writes the state to `/tmp/gip-bridge.state`. Rumble requests travel back the same way.
- **`xinput1_4.dll`, `xinput1_3.dll`, `xinput9_1_0.dll`** are a Windows XInput implementation that reads that file. They're installed next to one game's `.exe` and enabled with a per-game Wine DLL override, so nothing else in the prefix changes.
- **`libgipbridge.dylib`** does the same for a native Mac game. One line in that game's `env.txt` loads it when the game starts, and it adds each controller to `GCController.controllers` with full analog sticks.

Controllers are matched by protocol, not by a list of IDs, so most GIP controllers should work without changes.

## Tested controllers

| Controller | USB ID | Status |
|---|---|---|
| PowerA Xbox Series X Wired Controller | `20d6:2035` | Input and LED work; rumble untested |

If you try another controller, please add it with a pull request, whether it worked or not.

## Requirements

- macOS on Apple Silicon or Intel
- [Homebrew](https://brew.sh) packages: `brew install libusb mingw-w64 pkg-config`
- A Wine-based launcher

## Install

```sh
make                              # builds build/gipbridged and build/wine/*.dll
./scripts/install-launchagent.sh  # runs gipbridged now and at every login
```

Plug the controller in. `gipbridged --list` should show it, and its Xbox button should light up.

Then enable the bridge for a game:

```sh
./scripts/install-wine.sh \
  --prefix  /path/to/wine/prefix \
  --wine    /path/to/wine \
  --game    "/path/to/wine/prefix/drive_c/.../Game.exe"
```

Undo it with the same command plus `--uninstall`.

### Highball example

```sh
H="$HOME/Library/Application Support/Highball"
./scripts/install-wine.sh \
  --prefix "$H/bottles/Games" \
  --wine   "$H/engines/<engine>/engine/bin/wine" \
  --game   "$H/bottles/Games/drive_c/Program Files (x86)/Steam/steamapps/common/Outer Wilds/OuterWilds.exe"
```

Replace `<engine>` with the folder name under `engines/`. Quit Highball's Steam first, or prefix the command with `WINEMSYNC=1`.

### NX2Apple and nxnative games

Build the game first, then:

```sh
make native
./scripts/install-native.sh --app "/path/to/0400486024DEC000.app"
```

Start the game and press any button on the controller to join as player 1. Undo it with the same command plus `--uninstall`.

The script copies the library to `~/.local/lib` and adds a line to the game's `~/Library/Application Support/nxnative/<title ID>/env.txt`. Your app isn't changed, so **rebuilds don't remove it** and you only run this once per game.

- **Don't delete the library by hand.** While `env.txt` points to it, macOS refuses to start the game if the file is missing. Use `--uninstall`, which removes the line first.
- **It only runs in that game.** Nothing changes for other apps, and if `gipbridged` isn't running the game behaves as usual.

To test the library without a game or a controller, run `make test-native`.

### Worn controllers

If a trigger registers as partly pressed when nobody is touching it, give it a deadzone. Below that percentage of its travel the trigger reads as released, and the rest of its range is stretched to cover the full scale. Pass the option when installing the LaunchAgent:

```sh
./scripts/install-launchagent.sh --lt-deadzone 65   # left trigger; --rt-deadzone for the right
```

Use `gipbridged --monitor` to see where your trigger rests and set the deadzone just above it.

Sticks that drift work the same way with `--stick-deadzone PCT`, which applies to both sticks.

To stop relying on bad triggers, `--bumpers-as-triggers` swaps LB with LT and RB with RT. The left trigger's deadzone stays on the physical trigger, so it still filters out the worn part of its travel.

These options are set on the daemon, so they apply to every game. List all of them each time you run the install script, because it replaces the previous set.

### Steam games

If Steam Input is turned on for the game, Steam may hide the controller from the game. Set **Properties → Controller** to **Disable Steam Input** for that game.

## Troubleshooting

| Command | What it shows |
|---|---|
| `gipbridged --list` | GIP controllers on USB, with their endpoints |
| `gipbridged --monitor` | Live input as the game will see it |
| `gipbridged --test-rumble` | Rumbles each controller for a second (close games first) |
| `gipbridged -v` | Every USB packet in both directions (stop the LaunchAgent first) |
| `~/Library/Logs/gipbridged.log` | The LaunchAgent's log |

To stop the LaunchAgent temporarily: `launchctl bootout gui/$(id -u)/io.github.gip-bridge.gipbridged`

If the controller is found but stays dark or sends no input, it probably needs an extra startup packet. See [CONTRIBUTING.md](CONTRIBUTING.md).

## Limitations

- Wired USB only. Wireless adapters and Bluetooth aren't supported.
- While the bridge is enabled for a Wine game, that game sees only bridged controllers, not ones macOS already supports (such as official Microsoft pads). Native games see both.
- No rumble in native games yet.
- Native support only covers games built by nxnative or NX2Apple. Making a controller visible to every Mac app would need a virtual HID device, which requires an Apple entitlement.

## Credits

The GIP packet formats and controller startup sequences are documented by the Linux [`xpad`](https://github.com/torvalds/linux/blob/master/drivers/input/joystick/xpad.c) driver and [SDL](https://github.com/libsdl-org/SDL). gip-bridge is an independent implementation.

## License

MIT
