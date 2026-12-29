# General

This project is an interactive voice device that uses Google Gemini to play a character. The hardware invloves an ESP32-S3-WROOM-1 N16R8 development board as well as an I2S speaker and microphone. The user will push a button and ask a question. The audio is streamed to Gemini along with context and voice notes, where an audio stream is then streamed back and played over the speaker.

# Hardware

## Microphone

INMP441 I2S Omnidirectional Microphone

| Pin            | ESP32-S3 Pin | Function                         |
| -------------- | ------------ | -------------------------------- |
| SCK (BCLK)     | GPIO 39      | I2S Bit Clock (BCLK)             |
| WS (LRCLK)     | GPIO 40      | I2S Word Select (LRCLK)          |
| SD (DOUT)      | GPIO 21      | I2S Serial Data Input (from mic) |
| L/R            | GND          | Channel select (Left channel)    |

## Speaker

NS4168 I2S Speaker/Amp

| Pin         | ESP32-S3 Pin | Function                           |
| ----------- | ------------ | ---------------------------------- |
| BCLK        | GPIO 2       | I2S Bit Clock                      |
| LRCLK       | GPIO 1       | I2S Word Select (Left/Right Clock) |
| DIN         | GPIO 38      | I2S Data Output from ESP32         |

## Button

Push button pulled high (low on press). Used to indicate that 

| Pin         | ESP32-S3 Pin | Function                           |
| ----------- | ------------ | ---------------------------------- |
| BUTTON      | GPIO 4       | Push to Talk                       |

## Status LED

Onboard addressable WS2812 RGB LED

| Pin         | ESP32-S3 Pin | Function                           |
| ----------- | ------------ | ---------------------------------- |
| RGB LED     | GPIO 48      | Status indicator (Green/Blue/etc.) |

## Battery Monitor

1S2P Li-ion/LiPo pack (3.2 V – 4.2 V) via a 2:1 resistor voltage divider (two 100 kΩ resistors)

| Pin         | ESP32-S3 Pin | Function                           |
| ----------- | ------------ | ---------------------------------- |
| VBAT_DIV    | GPIO 10      | ADC1_CH9 battery voltage sense     |

# Software

The software is an ESP-IDF C++ binary that connects to WiFi, hosts an HTML console/settings page with live logs, character/voice configuration, and a WebSocket connection to the Google Gemini Live API (`BidiGenerateContent`).

- **Idle**: RGB LED off; maintains the Gemini Live session in the background.
- **Button pressed**: RGB LED turns **Green** (Amber briefly if reconnecting) and 16 kHz PCM audio from the INMP441 microphone streams in real time to Gemini using manual push-to-talk VAD (`activityStart` / `activityEnd`).
- **Button released**: RGB LED turns **Purple** while waiting for Gemini, then **Blue** as the streamed 24 kHz PCM audio response plays over the NS4168 speaker.
- **Loopback fallback**: If no Gemini API key is configured (or Loopback mode is toggled on in the Web UI), releasing the button replays the recorded audio locally over the speaker.

