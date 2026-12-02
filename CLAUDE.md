# Julelys ESP32

Smart Christmas light system with addressable LED strings in a matrix: 8x55 SK6812 RGBW
by default, 4x125 WS2812B RGB for the 2026 season. See "LED configuration" below.

## Related Repositories

- **PCB:** [julelys_pcb_v2](https://github.com/egernet/julelys_pcb_v2/tree/feature/v3)
- **Manager:** [julelys_manager](https://github.com/egernet/julelys_manager)

## Hardware

- **MCU:** ESP32-C3 with custom HAT PCB v2
- **LEDs:** SK6812 RGBW strips (8 rows x 55 LEDs), or WS2812B RGB fairy strings (4 x 125)

### GPIO Pinout

| GPIO | Function |
|------|----------|
| 7 | LED data output (RMT) |
| 4, 5, 8 | LED row multiplexer (3-bit channel select) |
| 10 | SPI CS |
| 3 | SPI CLK |
| 6 | SPI MOSI |
| 2 | SPI MISO |

## LED configuration

Chip type and matrix size are Kconfig options in `idf.py menuconfig` under
**Julelys LED** (`components/led_controller/Kconfig`). `sdkconfig` is gitignored,
so set them again on every new checkout.

| Option | Default | 2026 season |
|------|------|------|
| `CONFIG_JULELYS_LED_TYPE_*` | `SK6812` | `WS2812B` |
| `CONFIG_JULELYS_LED_COLOR_ORDER_*` (WS2812B only) | `GRB` | `RGB` |
| `CONFIG_JULELYS_NUMBER_OF_STRINGS` | 8 | 4 |
| `CONFIG_JULELYS_FIRST_CHANNEL` | 0 | 1 |
| `CONFIG_JULELYS_LEDS_PER_STRING` | 55 | 125 |

- Frames always arrive as RGBW. On WS2812B the white channel is added to R, G
  and B (clamped at 255), so the manager and the sequences are unchanged.
- The manager must use the same size: `--matrix-width 4 --matrix-height 125`.
  A mismatch shows as `Ignoring N byte packet, expected M` in the log.
- Strings are refreshed on mux channels `FIRST_CHANNEL` and up (0 = CH1/J4).
  CH1 does not work on the board in use, so 2026 uses `FIRST_CHANNEL=1` and the
  strings go in J5-J8. `FIRST_CHANNEL + NUMBER_OF_STRINGS` must not exceed 8.
- If red and green are swapped on a WS2812B string, switch the color order to RGB.

## Build & Flash

```bash
cd esp_idf/Julelys
idf.py build
idf.py flash monitor
```

Requires ESP-IDF v5.4.1+

### v4 board

v4 has a bare ESP32-C3 on native USB (no CP2102N), so the console must be
USB-Serial/JTAG. `sdkconfig.defaults.v4` sets that plus all eight outputs;
build it in its own directory so the v3.1 `sdkconfig` is left alone:

```bash
idf.py -B build_v4 -D SDKCONFIG=sdkconfig.v4 \
       -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.defaults.v4" build
idf.py -B build_v4 -D SDKCONFIG=sdkconfig.v4 -p /dev/cu.usbmodem101 flash
```

Auto-reset works on v4: no buttons needed to flash.

### Over WiFi (OTA)

Firmware with the `ota_update` component runs an HTTP server on port 80:

```bash
./ota.sh <board-ip> [build-dir]          # uploads <build-dir>/julelys.bin (default build), waits for it
curl http://<board-ip>/info              # version, build time, running slot, pendingVerify
```

The partition table has two app slots (`ota_0`, `ota_1`) and rollback is on
(`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`): a new image that has no IP address
within 120 s of booting is marked invalid and the board boots the old one.
Moving from the old factory-only table needs one USB flash (`idf.py flash`
writes the bootloader, table and otadata). `nvs` keeps its offset and size so
the WiFi credentials survive that; don't move it. No authentication: anyone on
the home network can update the board.

### Status

A 4 byte UDP packet `JLST` to port 2412 is answered with one line of JSON:
`version`, `rssi` (dBm, 0 when not connected), `channel`, `fps`, `stale`,
`partial` (last 5 s report window), `heap`, `uptime` (s). The web page shows it
as signal bars.

## Project Structure

```
esp_idf/Julelys/
├── main/
│   ├── main.cpp           # Entry point, SPI slave, console
│   └── rain_sequence.cpp  # Rainbow idle animation
├── components/
│   ├── led_controller/    # LED matrix control (double buffering)
│   ├── settings_controller/ # NVS persistence (WiFi creds)
│   ├── ota_update/        # HTTP update server, rollback check
│   ├── cmd_system/        # CLI commands
│   └── foundation/        # String helpers
└── managed_components/    # led_strip (espressif)
```

## Architecture

### Double Buffering
The LED controller uses double buffering to prevent tearing:

```
SPI Task                    LED Task
    │                           │
    ▼                           ▼
┌─────────┐   swap()     ┌─────────┐
│  Back   │◄────────────►│  Front  │
│ Buffer  │              │ Buffer  │
└─────────┘              └─────────┘
```

- **Back buffer:** SPI task writes new frames here
- **Front buffer:** LED task reads from here for display
- **Swap:** Atomic buffer swap with mutex protection

### Data Flow
1. Manager sends a frame over SPI (strings x LEDs x 4 bytes RGBW, 1760 for 8x55) or UDP stream
2. Frame is written to back buffer via `setPixel()`
3. `swapBuffers()` swaps front/back atomically with mutex
4. LED task refreshes display via RMT with GPIO multiplexing

### FreeRTOS Tasks
- **ledSequenceTask** - LED refresh loop (1ms yield)
- **spi_slave_task** - Receives frames from manager
- **rain_sequence_task** - Idle animation (10ms interval)

## Code Conventions

- C++ classes for main components (LedController, SettingsController)
- C functions for system commands
- ESP-IDF logging: `ESP_LOGI`, `ESP_LOGE`, etc.
- FreeRTOS for task management

## Key Classes

### LedController
```cpp
// Write to back buffer
ledController.setPixel(row, col, RgbwColor{r, g, b, w});

// Swap buffers atomically (call after complete frame)
ledController.swapBuffers();

// Clear display (sets all to red)
ledController.clean();
```

### SettingsController
```cpp
settings.getWIFISSID();
settings.setWIFIPassword("secret");
```

## SPI Frame Format

- strings x LEDs x 4 bytes per frame (1760 for the default 8x55)
- Byte order: R, G, B, W per pixel
- Layout: row 0 col 0..N-1, row 1 col 0..N-1, ... one row per string
