# Lutron wall switch controller

An Arduino sketch that lets ordinary wall switches trigger scenes on a Lutron RadioRA 2 system.

The board watches 16 switches. When one is flipped in either direction, the sketch logs in to the RadioRA 2 Main Repeater over Telnet and "presses" the matching keypad button.

## Hardware

- Arduino Giga R1
- Ethernet shield supported by the Arduino Ethernet library, with chip select on pin 10
- Lutron RadioRA 2 Main Repeater on the same network, with Telnet integration enabled
- Up to 16 switches, each wired between a digital pin and GND

The inputs use the board's internal pull-up resistors, so no external resistors are needed.

## Getting the code

Arduino IDE needs the folder name to match the sketch, so clone into a folder called `lutron`:

```bash
git clone https://github.com/nstuyvesant/arduino.git lutron
```

## Configuration

### Logins

Create a `secrets.h` file next to `lutron.ino`. Git ignores this file, so keep logins there and nowhere else.

```cpp
#define WIFI_SSID "your-network"
#define WIFI_PASSWORD "your-wifi-password"
#define REPEATER_USERNAME "your-repeater-username"
#define REPEATER_PASSWORD "your-repeater-password"
#define REPEATER_IP "192.0.2.10"
#define REPEATER_PORT 23
```

The WiFi values are only needed if you switch back to the commented-out WiFi code.

### Switches

Each entry in `switchControls` in `lutron.ino` maps one switch to one button:

```cpp
{23, "Office", {57, 4, "Sconces and Sideboard Lamps"}, false},
```

In order, the values are the Arduino pin, the switch name, the Lutron integration ID, the button number, the scene name, and the starting state (updated at startup). The names only appear in the serial log.

## Building

The sketch compiles with either Arduino package for the Giga R1:

| Package | Notes |
| --- | --- |
| Arduino Mbed OS Giga Boards | Uses the standard Ethernet library. The compiler is Intel-only, so Apple Silicon Macs need Rosetta. |
| Arduino Zephyr Boards | Compiles natively on Apple Silicon. Needs a patched Ethernet library (see below). **Not yet tested on the board.** |

### Patching Ethernet for Zephyr

Zephyr's own Ethernet library doesn't support the shield, and the standard one (2.0.2) doesn't compile with Zephyr. Copy the standard library to `libraries/Ethernet` in your Arduino sketchbook folder, then make two changes:

1. In `src/EthernetClient.cpp`, replace `IPAddress(0ul)` with `IPAddress((uint32_t)0)`, and both uses of `IPAddress(0xFFFFFFFFul)` with `IPAddress((uint32_t)0xFFFFFFFF)`.
2. In `library.properties`, set `architectures=*,zephyr_main` so the IDE chooses this copy over Zephyr's.

Updating the Ethernet library can overwrite these changes.

### Uploading from Apple Silicon

The `dfu-util` included with the Zephyr package is Intel-only. To use a native one, run `brew install dfu-util`, then create `platform.local.txt` in the Zephyr package folder (`~/Library/Arduino15/packages/arduino/hardware/zephyr_main/<version>/`) containing:

```
tools.dfu-util.path=/opt/homebrew/bin
```

The first Zephyr upload also installs Zephyr's loader, replacing the program already on the board.

## Troubleshooting

Open the Serial Monitor at 115200 baud to see connection progress and switch activity.

- **Startup:** the sketch retries every 30 seconds until it has a network address and has logged in to the repeater.
- **Lost connection:** it tries to reconnect once, and restarts the board if that fails. Switches flipped while it's disconnected may be ignored.

## License

See [LICENSE](LICENSE).
