# Crumpet ST7735 Display

1.8" 128×160 `ST7735` status display for an Amazon Echo Dot 3rd gen refresh (`C78MP8` / `crumpet`) running [TECHO5](https://github.com/HuskerMinion/techo5) Linux.

`crumpet-displayd` polls TECHO5 and Linux telemetry and streams CRC-16 framed ASCII lines over `UART0` (`TM45`, `/dev/ttyMT0`, `115200 8N1`). A common-base `S8050` NPN transistor shifts `1.8 V` TX up to `3.3 V` for an `ESP8266MOD`, which runs with Wi-Fi disabled (~60–80 mA total) and drives the `ST7735` over 16 MHz hardware HSPI.

## Proof of Concept

![Proof of concept](assets/poc.jpg)

## Layout

```text
crumpet-display/
├── Makefile                 # test, build, flash, deploy
├── assets/                  # proof-of-concept hardware photo
├── daemon/                  # static ARMv7 Go daemon (crumpet-displayd)
├── firmware/esp8266_st7735/ # ESP8266MOD + ST7735 Arduino / PlatformIO sketch
├── tools/display-ctl.py     # CRC-16 helper for @T5C (config) and @T5M (messages)
└── dist/                    # prebuilt binaries + SHA256SUMS
```

## Parts

- Amazon Echo Dot 3rd gen refresh (`C78MP8`) running TECHO5 Linux
- `ESP8266MOD` (ESP-12E / ESP-12F)
- 1.8" 128×160 SPI TFT (`ST7735`, 3.3 V logic)
- 1× `S8050` NPN transistor (or `BC547` / `2N2222` / `2N3904`)
- 2× `4.7 kΩ` resistors (or `12 kΩ`) for the `1.8 V → 3.3 V` shifter
- 3× `12 kΩ` (or `10 kΩ`) pull resistors (`RST`, `GPIO0`, `GPIO15`)
- `3.3 V` power tapped from Crumpet `TP22` (verify `3.3 V` with a multimeter on your board revision; Wi-Fi is off so total draw is ~60–80 mA)
- `3.3 V` USB-UART adapter (e.g. `CP2104`) for initial ESP8266 flashing

## Wiring

### Power (`+3.3 V` / `GND`)

- `+3.3 V`: tapped directly from Crumpet **`TP22`** (powers the `ESP8266MOD`, `ST7735`, and the `S8050` collector pull-up).
- `GND`: shared ground across Crumpet, `ESP8266MOD`, and `ST7735`.

### 1.8 V → 3.3 V Level Shifter (`S8050`, flat face front, legs down: `E - B - C`)

| Pin | Connects to |
|---|---|
| Left (`E`) | Crumpet `TM45` (`1.8 V` UART0 TX) |
| Middle (`B`) | `4.7 kΩ` (or `12 kΩ`) → Crumpet `TM54` (`1.8 V`) |
| Right (`C`) | `4.7 kΩ` (or `12 kΩ`) → `+3.3 V` (`TP22`) **and** `ESP8266 RXD0` |
| Ground | Shared `GND` across Crumpet, `ESP8266MOD`, and `ST7735` |

### `ESP8266MOD` Straps (`3.3 V` only, never `5 V`)

| Pin | Run mode | Flash mode |
|---|---|---|
| `VCC` | `+3.3 V` (`TP22`) | External `3.3 V` supply (disconnect from Dot while flashing) |
| `GND` | `GND` | `GND` |
| `EN` | `+3.3 V` | `+3.3 V` |
| `RST` | `12 kΩ` → `+3.3 V` | `12 kΩ` → `+3.3 V` (tap to `GND` to reset) |
| `GPIO15` | `12 kΩ` → `GND` | `12 kΩ` → `GND` |
| `GPIO0` | `12 kΩ` → `+3.3 V` | Tie to `GND` during reset |

### `ESP8266MOD` → `ST7735`

| ST7735 | `ESP8266MOD` |
|---|---|
| `VCC`, `LED` | `+3.3 V` |
| `GND` | `GND` |
| `SCK` | `GPIO14` |
| `SDA` | `GPIO13` |
| `CS` | `GPIO15` (keeps `12 kΩ` pulldown to `GND`) |
| `A0` / `DC` | `GPIO5` |
| `RESET` | `GPIO4` |

Leave `SD_*` pins unconnected if present.

## Build, Flash, Deploy

### 1. Build both targets (optional, prebuilt binaries are in `dist/`)

Requires Go 1.22+ and `arduino-cli` (`esp8266:esp8266` core + `Adafruit GFX Library` + `Adafruit ST7735 and ST7789 Library`), or PlatformIO in `firmware/esp8266_st7735/`.

```sh
make all
```

### 2. Flash the `ESP8266MOD`

Disconnect the Echo Dot (`VCC`, `GND`, and `S8050` collector) while flashing. Connect a `3.3 V` USB-UART adapter (`TXD → RXD0`, `RXD → TXD0`, `GND → GND`), tie `GPIO0` to `GND`, tap `RST` to `GND`, then run:

```sh
make flash PORT=/dev/ttyUSB0
```

Remove the `GPIO0 → GND` jumper afterwards and wire run-mode straps + `ST7735` + `S8050`.

### 3. Deploy `crumpet-displayd` to the Echo Dot

Enable SSH on the Dot in Home Assistant, then:

```sh
make deploy HOST=root@<CRUMPET_IP>
```

This installs `/data/techo5-linux/crumpet-displayd` and `/data/techo5-linux/rc.local` (which TECHO5 runs automatically on boot and preserves across slot updates).

## UART Protocol (`115200 8N1`, CRC-16/CCITT-FALSE)

- **Telemetry (`@T5D`):**
  `@T5D|<time>|<date>|<state>|<muted>|<vol>|<ip>|<rssi>|<ram_pct>|<cpu_pct>|<slot>|<wake>|<CRC16>\n`
- **Panel config (`@T5C`, saved in ESP8266 EEPROM):**
  `@T5C|<tab:0=BLACK,1=GREEN,2=RED>|<rot:0..3>|<invert:0|1>|<on:0|1>|<CRC16>\n`
- **Message card (`@T5M`, `ttl=0` clears):**
  `@T5M|<ttl_sec>|<bg_rgb565_hex>|<fg_rgb565_hex>|<line1>|<line2>|<line3>|<CRC16>\n`

Generate and send config/message frames from the host over SSH without reflashing:

```sh
# Example: switch to GREENTAB and rotate 180 deg (persisted in EEPROM)
python3 tools/display-ctl.py config --tab 1 --rot 3 | ssh root@<CRUMPET_IP> 'cat > /dev/ttyMT0'

# Example: show a 15-second message card
python3 tools/display-ctl.py msg --ttl 15 --bg 0841 --fg 07FF "STATUS" "Home Assistant" "Connected" | ssh root@<CRUMPET_IP> 'cat > /dev/ttyMT0'
```

## Thanks

Thanks to [@HuskerMinion](https://github.com/HuskerMinion) for [TECHO5](https://github.com/HuskerMinion/techo5) ([techo5-dot](https://github.com/HuskerMinion/techo5-dot)) and [@Jer0](https://github.com/Jer0) for the `crumpet` (`C78MP8`) port that makes running open Linux on this hardware possible.
