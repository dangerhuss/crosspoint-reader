# Testing and Debugging

CrossPoint runs on real hardware, so debugging usually combines local build checks and on-device logs.

## Local checks

Make sure `clang-format` 21+ is installed and available in `PATH` before running the formatting step.
If needed, see [Getting Started](./getting-started.md).

```sh
./bin/clang-format-fix
pio check --fail-on-defect low --fail-on-defect medium --fail-on-defect high
pio run
```

## Flash and monitor

Flash firmware:

```sh
pio run --target upload
```

Open serial monitor:

```sh
pio device monitor
```

Optional enhanced monitor:

```sh
python3 -m pip install pyserial colorama matplotlib
python3 scripts/debugging_monitor.py
```

## Navigate over USB

USB navigation works without Wi-Fi on the `default`, `x4c`, `x4pro`, and `picco`
development builds. Connect an awake reader and close any serial monitor using
its port. Send one menu click per command using
`up`, `down`, `left`, `right`, `confirm`, or `back`.

```sh
python3 scripts/usb-reader.py /dev/cu.usbmodem2101 key down
python3 scripts/usb-reader.py /dev/cu.usbmodem2101 screenshot menu.pbm --panel-size 800 480 --rotate 90
```

The screenshot captures the reader's canonical 1-bit framebuffer. Physical
display effects such as night-mode inversion and grayscale antialiasing are
outside that buffer. The example uses an 800 × 480 panel in portrait. Use your
panel's native dimensions or omit `--panel-size` to save raw framebuffer bytes.
If a command encounters a busy screen, wait for it to finish drawing before
retrying.

## Useful bug report contents

- Firmware version and build environment
- Exact steps to reproduce
- Expected vs actual behavior
- Serial logs from boot through failure
- Whether issue reproduces after clearing `.crosspoint/` cache on SD card

## Common troubleshooting references

- [User Guide troubleshooting section](../../USER_GUIDE.md#7-troubleshooting-issues--escaping-bootloop)
- [Webserver troubleshooting](../troubleshooting.md)
