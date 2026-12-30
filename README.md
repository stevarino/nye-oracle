# NYE Oracle Toy

A voice-interactive toy built for a New Year's Eve costume contest, powered by an ESP32-S3 and the Google Gemini Live API.

This was almost entirely vibe coded.

## Features

- **Push-to-Talk AI Voice**: Hold the button to ask a question and hear a spoken response in character. Recording starts immediately even if the connection needs to wake up in the background, and a quick button tap wakes the connection without sending audio.
- **Character Manager**: Save, edit, and hot-switch up to 32 characters with custom names, backstories, voice notes, 30 selectable Gemini voices, and per-character responding LED colors (16 colors).
- **Animated Status LEDs**: Drives both the onboard RGB LED and an external daisy-chained APA106 LED strip/ring with live count, brightness, and idle-glow controls—showing off when disconnected, light red while reconnecting, indigo/gold glow when ready, white while listening/waiting, and the character's color while speaking.
- **Live Volume & Mute**: Adjust playback volume or mute live from the top bar of any Web UI page, even mid-sentence, plus a brief startup chime when ready.
- **WiFi Failover & Captive Portals**: Maintains a prioritized list of WiFi networks with nearby AP scanning and automatic captive portal click-through, falling through to the next network if internet access isn't available.
- **Built-in Tailscale VPN**: Connects directly to your Tailnet (via interactive login link or auth key) so you can manage the device from anywhere over MagicDNS or its Tailscale IP.
- **Battery Monitor**: Displays live battery voltage and percentage across the Web UI with a low-battery LED warning.
- **Local Loopback & Test Tone**: Includes a speaker test tone and a local loopback mode for testing hardware without an API key.

## Web UI

Once connected to WiFi or Tailscale, open `http://<device-ip>/`:

| Page | Description |
| --- | --- |
| `/` | **Dashboard**: Live status cards, character switcher, test tone, session reset, and quick device/LED/API settings. |
| `/characters` | **Characters**: Create, edit, switch, and delete saved characters, voices, and LED colors. |
| `/wifi` | **WiFi & Tailscale**: Manage prioritized WiFi networks, scan nearby APs, and configure Tailscale. |
| `/logs` | **Logs**: Live color-coded device log viewer with pause, clear, and auto-scroll. |

## Hardware Overview

- **ESP32-S3-WROOM-1 N16R8** dev board
- **INMP441** I2S microphone
- **PCM5102A** I2S stereo line-out DAC (for powered speakers/AUX; also compatible with an NS4168 amp)
- **Momentary push-to-talk button**
- **Onboard WS2812 LED** + optional external **APA106** LED chain
- **1S2P battery pack** with a 5 V boost converter and 2:1 voltage divider

See [DESIGN.md](DESIGN.md) for full pinouts, wiring notes, and firmware architecture.

## Building & Flashing

Requires **ESP-IDF v6.1.1**.

```bash
source ~/.espressif/tools/activate_idf_v6.1.1.sh

# Optional: set default WiFi, API key, or Tailscale config
idf.py menuconfig

idf.py build
idf.py flash monitor
```
