# ESP32-S3 Internet Radio

Wi-Fi internet radio firmware for an ESP32-S3 with a 240x320 ST7789 display
and an I2S speaker. The radio discovers compatible Indian stations from Radio
Browser and serves a local web interface for station, volume, and Wi-Fi control.

## Features

- Browse Indian stations and filter by the language metadata supplied by Radio
  Browser. Stations without usable language metadata are listed as unknown.
- Play direct HTTP MP3 streams through the I2S speaker.
- Control playback and volume from a phone or computer on the same Wi-Fi network.
- Configure Wi-Fi through a setup hotspot if saved or fallback credentials fail.
- Use the GPIO13 button: short press for play/pause, double press for next station.

## UI concept

![Radio display and browser controller mockup](docs/radio-ui-mockup.svg)

## Hardware

The TFT setup is project-owned in
[`include/Setup_ESP32_S3_supermini_st7789.h`](include/Setup_ESP32_S3_supermini_st7789.h):

| Function | GPIO |
| --- | ---: |
| TFT SCLK | 8 |
| TFT MOSI | 9 |
| TFT RST | 10 |
| TFT DC | 11 |
| TFT CS | 12 |
| I2S speaker data | 1 |
| I2S speaker BCLK | 2 |
| I2S speaker LRC | 3 |
| Play/next button | 13 |

GPIO12 is the TFT chip-select, so it must not be used as a button. Physical
volume-button support is disabled; volume is available in the web interface
and over the serial controls. The microphone is not used by this radio firmware.

## Wi-Fi setup

1. Copy `include/voice_config.example.h` to `include/voice_config.h`.
2. Optionally enter fallback Wi-Fi credentials in the local copy. Keep that
   file private; it is excluded by `.gitignore`.
3. Build and upload the firmware. If the radio cannot connect, it starts the
   `FMRadio-Setup` hotspot and displays its generated password on the TFT.
4. Connect to that hotspot and open `http://192.168.4.1`. Enter the Wi-Fi
   credentials; they are stored in the ESP32's NVS.
5. Once connected, open the device IP shown on the display to use the radio UI.

## Build and upload

Install [PlatformIO](https://platformio.org/) and run these commands from the
project directory:

```sh
pio run
pio run -t upload
pio device monitor
```

The serial monitor accepts `N` (next), `P` (play/pause), `S` (stop), `+`/`-`
(volume), and `R` (reconnect).

## Station compatibility

The station directory is fetched at startup. This firmware currently accepts
direct HTTP MP3 streams; HTTPS and HLS streams are not supported by the current
audio source.
