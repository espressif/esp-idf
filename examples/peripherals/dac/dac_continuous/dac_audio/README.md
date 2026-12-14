| Supported Targets | ESP32 | ESP32-S2 | ESP32-S31 |
| ----------------- | ----- | -------- | --------- |

# DAC Continuous Audio Example

(See the README.md file in the upper level 'examples' directory for more information about examples.)

## Overview

This example shows how to play stereo audio using the DAC continuous driver.

## How to use the Example

### Hardware Required

* A development board with ESP32, ESP32-S2, or ESP32-S31 SoC
* DAC channel to GPIO mapping: see [GPIO Summary](https://docs.espressif.com/projects/esp-idf/en/latest/esp32/api-reference/peripherals/gpio.html#gpio-summary) (switch the chip target on the documentation page if needed)
* Note that some ESP32-S2 DevKits have an LED on the DAC1 pin, so that channel's output may not go fully low
* A stereo amplifier or two mono amplifiers
* A pair of speakers or stereo headphones

Connect DAC channel 0 (`DAC_CHAN_0`) to the left amplifier input and DAC channel 1 (`DAC_CHAN_1`) to the right amplifier input.

### Configure the Project

The audio table and sample rate are extracted at build time from a WAV file under `tools/` and written into a generated header in the build directory. The example uses two DAC channels for stereo output. In menuconfig, under ``Example Configuration``:

* ``WAV file name``: file under `tools/` (default `stereo_test_audio.wav`)
* ``Select DAC writing mode``: synchronous (default) or asynchronous

On ESP32, keep `CONFIG_DAC_DMA_AUTO_16BIT_ALIGN` enabled (the default).

You can also run the converter by hand to inspect the table:

```
python tools/generate_audio_file.py --channels 2 --bitwidth 8 -o audio_example_file.h tools/stereo_test_audio.wav
```

The `--channels` option is required and accepts `1` (mono) or `2` (stereo). If it differs from the WAV file, the converter warns and continues: stereo to mono uses the left channel, while mono to stereo duplicates the mono channel. The project build always generates two-channel data for stereo playback.

### Build and Flash

Build the project and flash it to the board, then run monitor tool to view serial output:

```
idf.py -p PORT flash monitor
```

(Replace PORT with the name of the serial port to use.)

(To exit the serial monitor, type ``Ctrl-]``.)

See the Getting Started Guide for full steps to configure and use ESP-IDF to build projects.

## Example Output

You can see the following logs on the monitor:

```
I (277) dac_audio: DAC audio example start
I (277) dac_audio: --------------------------------------
I (287) dac_audio: DAC initialized success, DAC DMA is ready
I (297) dac_audio: Audio size 2 channels x 83790 samples, played at 44100 Hz synchronously
Play count: 1
Play count: 2
...
```

The default clip plays “Left” on the left channel, pauses for half a second, then plays “Right” on the right channel. The example waits one second before replaying the clip.

## Audio Credits

`stereo_test_audio.wav` was adapted from [Xbox controller buttons](https://freesound.org/people/davidbain/sounds/567149/) by davidbain, released under [CC0 1.0](https://creativecommons.org/publicdomain/zero/1.0/).
