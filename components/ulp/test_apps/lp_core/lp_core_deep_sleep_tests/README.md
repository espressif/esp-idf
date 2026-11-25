| Supported Targets | ESP32-C5 | ESP32-C6 | ESP32-P4 | ESP32-S31 |
| ----------------- | -------- | -------- | -------- | --------- |

# LP Core Deep Sleep Tests

Tests for LP-ADC, LP-Touch, LP-I2C, LP-SPI, LP-UART, and LP-GPIO while the HP core is in deep sleep.

The LP core is stalled across sleep entry, so each case arms an LP wakeup source and does the work in LP `main()` after HP is asleep:

- **LP timer** (about 500 ms) for work that must happen during sleep: ADC multi-channel reads, touch readings and simulated threshold/wakeup triggers, I2C read/write, SPI full-duplex master and slave, UART TX/RX/print/FIFO, GPIO input/output, GPIO interrupt
- **LP UART character sequence** (`he**o`, stimulus `hello`) to wake the LP core from deep sleep
- **LP IO falling edge** to wake the LP core from deep sleep

Each retained-state case runs a second sleep cycle without initializing its peripheral again and checks that the programmed configuration is unchanged.

The LP-ADC and LP-Touch cases use one board with no external wiring. On ESP32-P4, ADC1 channels 0–7 (GPIO16–GPIO23) use internal pull-downs and pull-ups. One LP-ADC case verifies all eight channels and retained attenuation across two sleep cycles; another keeps the temperature sensor enabled while LP-ADC samples in both sleep cycles, checks its reading after each wakeup, and disables it after the final check. On ESP32-P4 and ESP32-S31, the LP-Touch cases simulate touch in hardware (internal test capacitor on ESP32-P4, charge-cycle adjustment on ESP32-S31) to verify LP-core touch readings, threshold detection, hardware touchpad deep-sleep wakeup, and retained configuration across two sleep cycles.

The other cases use two boards. DUT 0 is the sleeper and DUT 1 is the peer. Both boards run this app.

## Hardware setup

Connect the same GPIO number on both boards, plus a common ground. UART TX/RX is crossed in software, so the cable itself is straight (GPIO5 to GPIO5, not TX to RX).

| Target | LP I2C SDA / SCL | LP SPI MOSI / MISO / SCLK / CS | LP UART (straight wires) | LP GPIO |
| ------ | ---------------- | ------------------------------ | ------------------------ | ------- |
| ESP32-C5 | GPIO2 / GPIO3 | n/a | GPIO4, GPIO5 | GPIO2 |
| ESP32-C6 | GPIO6 / GPIO7 | n/a | GPIO4, GPIO5 | GPIO2 |
| ESP32-P4 | GPIO5 / GPIO4 | GPIO7 / GPIO6 / GPIO8 / GPIO4 | GPIO14, GPIO15 | GPIO2 |
| ESP32-S31 | GPIO6 / GPIO7 | GPIO7 / GPIO6 / GPIO5 / GPIO4 | GPIO6, GPIO7 | GPIO2 |

On ESP32-C5, GPIO2 is both LP I2C SDA and the GPIO test pin. The cases run one at a time, so all four jumpers can stay connected. ESP32-S31 has no LP GPIO edge wakeup, so that case is filtered out; the same GPIO6/GPIO7 pair serves I2C and UART. LP SPI is present on ESP32-P4 and ESP32-S31 only. On ESP32-S31 the SPI data pins are that same GPIO6/GPIO7 pair.

Internal pull-ups are enabled on the I2C pins. LP I2C runs at 100 kHz. LP SPI is mode 0 at 10 kHz, full duplex, 8 bytes. The peer uses the HP SPI driver on the same pins.

## Running locally

LP-ADC or LP-Touch on a single board:

```bash
cd components/ulp/test_apps/lp_core/lp_core_deep_sleep_tests
idf.py set-target esp32p4
pytest --target esp32p4 -m generic -k "lp_adc or lp_touch"
```

Two-board cases:

```bash
cd components/ulp/test_apps/lp_core/lp_core_deep_sleep_tests
idf.py set-target esp32c5
pytest --target esp32c5,esp32c5 -m generic_multi_device --port '/dev/cu.usbserial-*'
```

`--target` lists one chip per DUT. The first port pytest opens is the sleeper.

## How a case is split across the two boards

Each scenario has two Unity cases that share one group tag.

`TEST_CASE_MULTIPLE_STAGES` runs on DUT 0, the sleeper. The HP core enters deep sleep, and the LP core runs `main()` after it wakes. A later stage checks the result once the HP core is awake again.

`TEST_CASE` runs on DUT 1, the peer. That board stays awake and sets up the pins. Pytest matches the two cases by group and starts the multi-stage case on DUT 0 and the normal case on DUT 1.

To add another scenario, copy an existing pair. Keep the same group tag on both cases, call `hp_core_deep_sleep_enter()` from the sleeper stage, and add a pytest function that passes that group to `TwoBoardSleep`.
