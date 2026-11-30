# staircase-main

English | [Русский](README.ru.md)

An ESP32-based animated LED strip controller for staircases. The strip lights up step by step as a wave when someone approaches, and after the timeout fades out step by step in the same order the steps lit up. It also reports temperature and humidity, and serves a mobile-friendly web UI with a device log. This repository holds the bottom (main) unit; the top-of-stairs trigger is a separate ESP32 board — [staircase-upper](https://github.com/rinatsalikhov/staircase-upper).

## Demo

| View from the bottom: on — wave runs up | View from the bottom: off — wave fades going up |
|---|---|
| ![Wave up, lights on](img/go_up_switch_on.gif) | ![Wave up, lights off](img/go_up_switch_off.gif) |

| View from the top: on — wave runs down | View from the top: off — wave fades going down |
|---|---|
| ![Wave down, lights on](img/go_down_switch_on.gif) | ![Wave down, lights off](img/go_down_switch_off.gif) |

## Features

- **Wave animation**: a 15-step wave runs up or down the staircase. Each step is 4 addressable WS2811 pixels, and each pixel chip drives a group of 3 LEDs (12 LEDs per staircase step, 180 LEDs total).
- **Motion detection**: a PIR sensor on GPIO26 starts the "up" animation on a rising edge.
- **Top-of-stairs trigger**: an external controller can call `/top_sensor` over HTTP to start the "down" animation.
- **Auto fade-off**: after 25 s (`DEFAULT_TIME_TO_SHINE`) the lights fade out in a step-by-step wave that repeats the direction of the last animation: the steps go dark in the same order they lit up — if the wave ran bottom-to-top, it fades bottom-to-top; if it ran top-to-bottom, it fades top-to-bottom. The web UI STOP button fades off with an upward wave (soft wave-off, not a hard cut).
- **Sleep mode**: disables motion-triggered animation (e.g. for nighttime), toggled from the web UI.
- **Climate readings**: AHT10/AHT20 sensor over I2C (21/22), shown in the web UI and `/health` endpoint. The board works fine without it.
- **Web UI** (port 80): temperature/humidity, sleep toggle, up/down animation buttons, STOP, and an on-page device log (last 100 entries, newest first, with uptime timestamps).
- **`/health` JSON endpoint**: wifi/ip/sleep/animation/lights/aht/temp/humidity/uptime_ms — handy for external monitoring.
- **OTA updates**: password-protected ArduinoOTA on the standard port 3232.
- **Resilience**: 3-level WiFi recovery — the link is checked every 10 s while connected; on dropout it retries every 5 s (up to 10 attempts), then falls back to a full WiFi re-init (STA mode + hostname + `begin()`) every 30 s. The staircase keeps working in standalone (sensor-only) mode while offline.
- **Sensor glitch protection**: 5 s cooldown on the PIR input after every animation/fade-off, which breaks the false-trigger loop caused by electrical noise on the sensor line.

## Hardware

| Component | Connection |
|---|---|
| ESP32 DevKit (tested on ESP32-D0WD-V3) | — |
| WS2811 LED strip, 24 V, SMD2835, 126 LEDs/m (3 LEDs per addressable chip) — 60 pixels / 180 LEDs | GPIO 2 (data) |
| Power for both control units | tapped from the strip edges (first / last segment) via DC-DC 24 V → 5 V |
| PIR motion sensor (output, active HIGH) | GPIO 26, internal pulldown enabled |
| AHT10/AHT20 (optional) | I2C SDA 21, SCL 22 |

| Control unit | 24 V power supply | 230 V switch |
|---|---|---|
| <img src="img/main_unit.jpg" width="260"/> | <img src="img/ac_adapter.jpg" width="260"/> | <img src="img/ac_switch.jpg" width="260"/> |

| PIR sensor at the bottom step | Top-of-stairs trigger unit, unmounted |
|---|---|
| <img src="img/infrared_ground.jpg" width="260"/> | <img src="img/upper_unit_unmounted.png" width="260"/> |

Numbers of steps/LEDs are configured at the top of the sketch:

```c
#define LED_STEP_LENGTH 4        // addressable pixels (WS2811 chips) per staircase step
#define STEP_COUNT 15            // number of staircase steps
#define DEFAULT_TIME_TO_SHINE 25000  // how long the lights stay on, ms
#define STEP_INTERVAL_MS 100     // wave speed, ms per step
```

The second bottom sensor input (`PIN_SENSOR2`) is commented out; the top of the stairs is triggered via HTTP `/top_sensor` from an external controller instead.

## Power

A single 24 V / 100 W PSU powers the whole staircase: 24 V is injected into the strip between steps 8 and 9, and the segments are chained with ~1 m 3-wire cables in a zigzag from step to step. Both controllers take their own supply from the strip edges — the bottom one from the edge of the first segment, the top one from the edge of the last one — and step it down to 5 V with their own DC-DC converters.

![Power scheme](img/power_scheme.svg)

## Building

Uses [arduino-cli](https://arduino.github.io/arduino-cli/) with the ESP32 platform (`esp32:esp32`) and libraries **FastLED** and **Adafruit AHTX0**:

```sh
arduino-cli compile --fqbn esp32:esp32:esp32 .
```

## Secrets

WiFi and OTA credentials live in `secrets.h`, which is **not committed** to the repository:

```sh
cp secrets.h.example secrets.h
# then edit secrets.h with your WiFi SSID/password and OTA password
```

## Flashing

```sh
arduino-cli upload --fqbn esp32:esp32:esp32 -p COM3 .
```

Or use OTA once the device is on the network (hostname `esp32-lestnica`, password from `secrets.h`).

## Web UI & API

![Web interface](img/web_interface.png)

| Route | Description |
|---|---|
| `/` | Control page (log included) |
| `/health` | JSON status |
| `/on_go_up` | Start wave up |
| `/on_go_down` | Start wave down |
| `/off` | Wave-off (upward) and stop |
| `/sleep1`, `/sleep0` | Sleep mode on/off |
| `/top_sensor` | Same as `/on_go_down`, for the external top controller |

All action routes answer `303 See Other` back to `/`.

## Troubleshooting: phantom PIR triggers

The PIR sensor may emit periodic false HIGH pulses caused by electrical noise (shared ground with the LED strip power supply, long unshielded signal wire, USB cable capacitance, etc.). Symptoms: animations start on their own with nobody around, cable movement near the sensor triggers it. What helps:

- turn the module's sensitivity potentiometer down and set the trigger jumper to **L** (single trigger);
- add a 100–470 uF capacitor directly across the sensor's VCC/GND;
- route the sensor signal wire away from strip/230 V wiring, use twisted pair (signal + GND) or shielded cable;
- keep the sensor physically away from the LED strip.

The firmware also ignores PIR rising edges during fade-off and for 5 s after each animation completes (`SENSOR_COOLDOWN_MS`).
