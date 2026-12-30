# NYE Oracle Toy

A voice-interactive toy built for a New Year's Eve costume contest, powered by an ESP32-S3 and the Google Gemini Live API.

This was almost entirely vibe coded.

## Features

- **Push-to-Talk Gemini Live Voice**: Hold the button to speak to an AI character via the Google Gemini Live API (`models/gemini-live-1`, `BidiGenerateContent`). Audio records immediately into PSRAM while any idle connection reconnects in the background and catches up automatically—so the start of your sentence is never clipped.
- **Smooth Dual-Core Audio**: Captures 16 kHz PCM from an INMP441 I2S microphone (with DC blocking and MSB glitch filtering) and plays 24 kHz Gemini voice responses through an NS4168 I2S amplifier using a 512 KB PSRAM jitter buffer on Core 1.
- **Character Manager**: Create, edit, delete, and hot-switch up to 32 saved characters (`name`, `voice`, `response_color`, `context`, and `voice_notes`) stored persistently in flash.
- **Live Volume & Mute Control**: Always-visible volume slider and mute toggle in the top navigation bar across all pages. Adjusts playback volume live mid-sentence and persists to flash without reconnecting Gemini.
- **Prioritized WiFi Failover & Captive Portal Auto-Agree**: Configure an ordered list of WiFi networks (secured or open) with nearby AP scanning. The device tries networks top-to-bottom, automatically detects and attempts to accept captive portals, and falls through to the next network if upstream internet is unavailable.
- **Built-in Tailscale VPN**: Connects directly to your Tailnet via WireGuard (`fugo101/microlink`), supporting both one-click interactive login URLs and `tskey-auth-...` keys so you can reach the Web UI from anywhere via MagicDNS or `http://<100.x.y.z>/`.
- **1S2P Battery Level Monitor**: Reads pack voltage via a 100 kΩ / 100 kΩ voltage divider on ADC1 with eFuse calibration, displaying live battery percentage and voltage across the Web UI and pulsing the RGB LED red when low (≤ 15%).
- **RGB & APA106 Animated LEDs**: Drives both the onboard WS2812 status LED and an external daisy-chained **APA106** LED strip/ring (up to 64 LEDs on `GPIO 5`) with state-aware effects—off when disconnected from Gemini, light-red throb while reconnecting (triggered automatically or via a brief wake tap), indigo/gold idle glow while connected, mid-intensity white throb while listening, low-intensity white throb while waiting, and a per-character responding color selectable from 16 basic colors—with live LED count, brightness, and idle-glow controls in the Web UI.
- **Local Loopback Mode**: Works without an API key (or when toggled on) by replaying recorded audio locally over the speaker for quick hardware checks, plus a 440 Hz speaker test tone.

## Web UI Pages

Once connected to WiFi (or Tailscale), open `http://<device-ip>/`:

| Route | Purpose |
| --- | --- |
| `/` | **Dashboard**: Live Oracle/Gemini/WiFi/Tailscale/Battery/Memory status cards, active character switcher, test tone, session reset, and quick device/API settings. |
| `/characters` | **Characters**: Create, edit, activate, and delete saved AI character personas and voices. |
| `/wifi` | **WiFi & Tailscale**: Manage prioritized WiFi networks, scan nearby APs, trigger failover reconnect, and configure/reset Tailscale. |
| `/logs` | **Logs**: Dedicated full-height color-coded live ESP-IDF log viewer with auto-scroll, pause/resume, and clear controls. |

## Hardware Overview

Built for an **ESP32-S3-WROOM-1 N16R8** (16 MB Flash, 8 MB Octal PSRAM) with:

- **INMP441** I2S microphone
- **NS4168** I2S mono amplifier/speaker
- **Push-to-talk momentary button** (active-low)
- **Onboard WS2812 RGB LED** + optional external **APA106** addressable LED daisy chain (`GPIO 5`)
- **1S2P Li-ion/LiPo battery** with a 2:1 resistor divider (two 100 kΩ resistors)

See [DESIGN.md](DESIGN.md) for the complete GPIO pinout, wiring notes, flash partition table, and firmware architecture.

## Building & Flashing

Requires **ESP-IDF v6.1.1**.

```bash
# Activate ESP-IDF v6.1.1 environment
source ~/.espressif/tools/activate_idf_v6.1.1.sh

# Optional: configure default WiFi, Gemini API key, or Tailscale settings
idf.py menuconfig

# Build and flash
idf.py build
idf.py flash monitor
```

After booting, check the serial monitor for the device's IP address, open `http://<device-ip>/` in a browser, enter your Gemini API key in **Quick Settings**, and press the button to talk.
