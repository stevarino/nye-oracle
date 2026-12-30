# General

This project is an interactive voice device that uses the Google Gemini Live API to play a character. The hardware consists of an **ESP32-S3-WROOM-1 N16R8** (16 MB Flash, 8 MB Octal PSRAM) paired with an I2S microphone, a PCM5102A I2S line-out DAC (also compatible with an NS4168 speaker amp), a push-to-talk button, onboard WS2812 + external APA106 status LEDs, and a resistor-divider battery monitor. The user holds the button to ask a question; 16 kHz PCM audio streams to Gemini along with the active character's context and voice notes, and the 24 kHz PCM audio response streams back in real time over the audio output.

---

# Hardware

> **ESP32-S3-WROOM-1 N16R8 pin constraints:**
> - **GPIOs 33–37** are reserved for Octal PSRAM/Flash and must not be used.
> - **ADC2 (GPIOs 11–20)** cannot be read while WiFi is active, so the battery voltage sensor must stay on **ADC1 (GPIOs 1–10)**.

## Microphone

**INMP441** I2S Omnidirectional Microphone (`I2S_NUM_0` RX, 16 kHz, 32-bit Phillips standard)

| Pin            | ESP32-S3 Pin | Function                         |
| -------------- | ------------ | -------------------------------- |
| SCK (BCLK)     | GPIO 39      | I2S Bit Clock (BCLK)             |
| WS (LRCLK)     | GPIO 40      | I2S Word Select (LRCLK)          |
| SD (DOUT)      | GPIO 21      | I2S Serial Data Input (from mic) |
| L/R            | GND          | Channel select (Left channel)    |

> **Wiring note:** `L/R` **must** be tied to `GND` (leaving it floating causes the INMP441 to tri-state `SD` unpredictably, producing choppy/robotic audio). Firmware also enables an internal pull-down on `GPIO 21` (`SD`) to prevent bit-31 MSB glitches when coming out of Hi-Z.

## Audio Output (PCM5102A I2S DAC)

**PCM5102A** stereo line-out DAC (`I2S_NUM_1` TX, 24 kHz stereo duplicated from mono, 16-bit data in 32-bit slots with 50% duty WS so `BCK = 64 × Fs = 1.536 MHz`, cleanly above the PCM5102A's 1.024 MHz internal PLL minimum; also remains drop-in compatible with an **NS4168** Class-D speaker amp).

| PCM5102A Pin | ESP32-S3 Pin | Function                                              |
| ------------ | ------------ | ----------------------------------------------------- |
| `BCK`        | GPIO 2       | I2S Bit Clock (1.536 MHz)                             |
| `LCK` / `LRCK` | GPIO 1     | I2S Word Select (24 kHz, 50% duty)                    |
| `DIN`        | GPIO 38      | I2S Data Output from ESP32                            |
| `SCK`        | GND          | Tie to `GND` to enable PCM5102A internal PLL          |
| `VIN`        | 5 V          | Power (GY-PCM5102 onboard 3.3 V regulator)            |
| `GND`        | GND          | Common ground                                         |

> **Hardware note:** The PCM5102A outputs a stereo line-level signal (`2.1 Vrms` on the 3.5 mm jack) for a powered speaker, AUX-in, or external amplifier—it cannot drive a bare passive speaker directly. On V1328 GY-PCM5102 boards, the rear solder pads (`H1L`/`FLT`, `H2L`/`DEMP`, `H3L`/`XSMT`, `H4L`/`FMT`) typically work unbridged via onboard pull resistors; if silent, bridge `H3L` to `H` (unmute) and `H1L`/`H2L`/`H4L` to `L` (standard Philips I2S).

## Button

Momentary push button wired between GPIO and `GND`, using the ESP32-S3's internal pull-up (active-low on press, 30 ms software debounce). Hold to record/stream; pressing while the Oracle is speaking interrupts playback.

| Pin         | ESP32-S3 Pin | Function                           |
| ----------- | ------------ | ---------------------------------- |
| BUTTON      | GPIO 4       | Push to Talk                       |

## Status LEDs

### Onboard WS2812 RGB LED

Onboard addressable **WS2812** RGB LED driven via RMT TX (GRB byte order, ~800 kHz; configurable via `CONFIG_ORACLE_RGB_LED_GPIO`).

| Pin         | ESP32-S3 Pin | Function                           |
| ----------- | ------------ | ---------------------------------- |
| RGB LED     | GPIO 48      | Onboard status indicator           |

### External APA106 LED Chain

External daisy-chained **APA106** addressable RGB LEDs (5 mm / 8 mm) driven on a second RMT TX channel (RGB byte order, ~585 kHz: 350 ns / 1360 ns timing; configurable via `CONFIG_ORACLE_APA106_GPIO`, `-1` to disable).

| Pin         | ESP32-S3 Pin | Function                                      |
| ----------- | ------------ | --------------------------------------------- |
| DIN         | GPIO 5       | APA106 serial data input (chain up to 64 LEDs)|
| VDD         | 5 V          | LED power supply (use external 5 V for >4 LEDs)|
| GND         | GND          | Common ground with ESP32-S3                   |

> **Wiring note:** Add a 330 Ω – 470 Ω series resistor on `GPIO 5` → first LED `DIN` (and a 100 µF–470 µF decoupling capacitor across `5 V`/`GND` for longer chains). ESP32-S3 3.3 V logic typically drives APA106 directly on short leads; if you see color glitches on a full 5 V supply, use a 3.3 V → 5 V level shifter (e.g., 74AHCT125) or a series diode dropping the first LED's VDD to ~4.3 V.

## Battery Monitor

**1S2P Li-ion/LiPo pack** (3.2 V – 4.2 V) measured through a 2:1 voltage divider (two 100 kΩ resistors) into `ADC1_CH9`, calibrated via ESP32-S3 eFuse curve fitting.

| Pin         | ESP32-S3 Pin | Function                           |
| ----------- | ------------ | ---------------------------------- |
| VBAT_DIV    | GPIO 10      | ADC1_CH9 battery voltage sense     |

---

# Software

The firmware is an **ESP-IDF v6.1.1 (C++)** application targeting `esp32s3`.

## Interaction State Machine & LED Indicators

- **Disconnected / Standby**: Both LEDs **off** whenever the Gemini Live connection is not active (including after the 120 s idle timeout or network drop). A **brief tap (< 500 ms)** on the button initiates background reconnection without sending audio.
- **Connecting / Reconnecting**: Both LEDs **throb light red** while establishing the Gemini Live connection, then transition to the idle shimmer once connected.
- **Idle (Connected to Gemini)**: External APA106 chain runs a subtle slow indigo-to-gold ambient breathing shimmer (toggleable in Quick Settings) **only while connected to Gemini**; turns off automatically if the connection drops. Maintains the Gemini Live WebSocket in the background, samples battery voltage every ~2 s away from speaker/mic peak loads (red pulse every ~10 s if battery ≤ 15%), and serves the Web UI.
- **Listening (Button pressed)**: Both LEDs **throb mid-intensity white** immediately. 16 kHz PCM capture into PSRAM starts with zero wait for the network; if Gemini is disconnected, a background task reconnects in parallel on Core 0 and catches up buffered audio in 256 ms chunks once ready.
- **Waiting (Button released)**: Both LEDs **throb low-intensity white** while buffered audio catches up and the first audio chunk arrives from Gemini.
- **Responding**: Both LEDs shimmer/pulse in the active character's configured **Responding LED Color** (chosen per character from 16 basic colors in `/characters`) as streamed 24 kHz PCM plays through the Core 1 jitter buffer. Pressing the button during playback aborts early.
- **Error**: Brief **Red** alert blink on audio/network failure.
- **Loopback fallback**: If no Gemini API key is configured (or Loopback mode is enabled on `/`), releasing the button replays the recorded audio locally over the speaker.

## Flash Partition Layout (`partitions.csv`)

16 MB Flash with custom partitions so firmware flashes do not erase user data:

| Partition | Offset | Size | Purpose |
| --- | --- | --- | --- |
| `nvs` | `0x9000` | 24 KB | Device config (`oracle_cfg`), Tailscale/MicroLink keys (`microlink`), WiFi calibration |
| `phy_init` | `0xf000` | 4 KB | RF PHY init data |
| `factory` | `0x10000` | 4 MB | Application firmware binary (`~1.4 MB` used, ~66% free) |
| `chars` | `0x410000` | 256 KB | Dedicated NVS partition for up to 32 saved characters (`characters`) and prioritized WiFi profiles (`wifi_nets`) |

## Audio Pipeline & Task Scheduling

- **Microphone Capture (`AudioIO`, I2S0 RX)**:
  - 16 kHz, 32-bit mono slot with 12 RX DMA descriptors.
  - Discards the first 120 ms after channel enable to avoid INMP441 wake-up transients.
  - Applies `sanitize_inmp411_sample()` bit-31 MSB glitch repair, configurable right-shift gain (`mic_gain_shift` 8–16; `16 = 0 dB`, `14 = +12 dB`, `12 = +24 dB`, `10 = +36 dB`), and a 1st-order floating-point DC blocker (`α = 0.995`).
  - Buffers full utterance in PSRAM so background reconnects never lose speech.
- **Audio Playback (`AudioIO`, I2S1 TX)**:
  - 24 kHz stereo output (16-bit data in 32-bit slots, `6 × 256` TX DMA frames) fed by a dedicated **Core 1** `audio_play` task (**priority 9**) reading from a **512 KB PSRAM ring buffer** (~10.9 s capacity) with a **900 ms pre-buffer** and **350 ms re-buffer** (with 5 ms soft fade-in on resume) to absorb WiFi/Gemini burst jitter cleanly.
  - Synthesizes a brief 480 ms C5→E5→G5 ascending bell startup chime (one-shot on initial connection) and a 440 Hz test tone using fast recursive damped phasor oscillators (zero `sinf`/`expf` calls inside the sample loop).
  - Leading zero-only PCM chunks from Gemini are filtered before playback begins.
  - Volume (`0–100%`) is stored in a `std::atomic<int>` so Web UI slider/mute changes apply on the very next 21 ms audio chunk without interrupting speech.
- **Priority Hierarchy (Coexisting with Tailscale)**:
  - WiFi driver (`23`, Core 0) & lwIP `tcpip_thread` (`18`, Core 0) stay at top priority.
  - `audio_play` runs at **priority 9 (Core 1)**, above MicroLink's `ml_wg_mgr` (`7`) and `ml_coord` (`5`).
  - `app_main` temporarily boosts to **priority 8 (Core 0)** via RAII (`ScopedTaskPriority`) during active voice turns so Gemini WebSocket RX/TX outranks `ml_net_io` (`7`) and `ml_derp_tx` (`5`), then returns to priority `1` when idle.
  - `gemini_conn` background reconnect runs at **priority 6 (Core 0)**.

## Gemini Live API Integration

- Uses a custom RFC 6455 TLS WebSocket client (`ws_client`) connecting to `generativelanguage.googleapis.com:443` (`BidiGenerateContent` `v1beta`).
- Default model: `models/gemini-live-1`; supports any Gemini Live preset voice (configured per character).
- Uses manual push-to-talk VAD (`realtimeInput.activityStart` / `realtimeInput.activityEnd`) and accepts server JSON delivered in both text (`0x1`) and binary (`0x2`) WebSocket frames.
- Combines each character's `context` and `voice_notes` into the `setup` system instruction.

## Networking, WiFi Failover & Tailscale

- **WiFi Failover (`wifi_manager`, `wifi_store`, `captive_portal`)**:
  - Stores an ordered list of WiFi networks (optional password for open networks) in the `chars` NVS partition, seeded from Kconfig on first boot.
  - Iterates networks top-to-bottom; after DHCP, probes `http://connectivitycheck.gstatic.com/generate_204`.
  - If redirected to a captive portal, parses the landing page HTML and attempts automated form/button agreement before re-verifying upstream connectivity.
  - If a network lacks upstream internet, falls through to the next entry (keeping the last reachable LAN as a fallback so the Web UI remains accessible).
- **Tailscale VPN (`tailscale_manager`, `fugo101/microlink` v4.0.0)**:
  - Synchronizes wall-clock time via SNTP (`pool.ntp.org`) before starting MicroLink.
  - Supports both **interactive login** (blank auth key -> displays a one-click `https://login.tailscale.com/a/...` URL banner; credentials persist in NVS) and **pre-auth keys** (`tskey-auth-...`).
  - Exposes a real lwIP WireGuard `netif`, so `esp_http_server` on `0.0.0.0:80` automatically answers on `http://<100.x.y.z>/` and MagicDNS hostnames.
  - Rebinds automatically on WiFi failover/reconnection.
  - Tuned in `sdkconfig.defaults` for N16R8 PSRAM & internal DMA headroom: `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y`, `CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP=y`, `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=2048`, `CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL=65536`, `CONFIG_LWIP_MAX_SOCKETS=20`, `CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM=10`, `CONFIG_ESP_WIFI_STATIC_TX_BUFFER_NUM=10`, `CONFIG_ESP_WIFI_RX_BA_WIN=10`, `CONFIG_LWIP_TCP_WND_DEFAULT=16384`, `CONFIG_ML_MAX_PEERS=32`, `CONFIG_WIREGUARD_MAX_PEERS=32`, and 256 KB PSRAM HTTP/2 & JSON buffers.
  - Sets internal MicroLink/WireGuard log tags (`ml_coord`, `wg`, `ml_derp`, etc.) to `ESP_LOG_WARN` so serial and web logs remain clean while high-level status logs under `tailscale`.

## Battery Monitoring (`battery_monitor`)

- Takes 16 spaced ADC samples on `GPIO 10` (`ADC1_CH9`, `2 ms` apart = 32 ms window with a pre-read settle per sample) to outlast WiFi TX bursts, averages the upper-middle band (50th–87th percentile) to reject both downward load sags and upward EMI spikes, and converts to millivolts via eFuse curve-fitting calibration (multiplied by 2 for the 100 kΩ / 100 kΩ divider) for the live unsmoothed displayed voltage.
- Maps voltage to a 1S Li-ion discharge curve (`3.20 V = 0%` to `4.20 V = 100%`) and applies a slow EMA (`α = 0.06`) only to the percentage—snapping immediately if a battery is newly connected after previously averaging `0%`.

## Web Server & Source Modules

`WebServer` starts on `app_main`'s 16 KB stack (never inside `sys_evt`) and serves four single-file dark-mode pages (`/`, `/characters`, `/wifi`, `/logs`) plus JSON REST APIs (`/api/status`, `/api/config`, `/api/volume`, `/api/session/reset`, `/api/test-tone`, `/api/characters*`, `/api/wifi*`, `/api/tailscale*`, `/api/logs*`).

| Module (`main/`) | Responsibility |
| --- | --- |
| `main.cpp` | Orchestration loop, push-to-talk state machine, background Gemini reconnect & PSRAM catch-up |
| `pins.hpp` | Centralized GPIO pin definitions |
| `audio_io.{hpp,cpp}` | I2S0 mic capture, DC blocker, MSB repair, Core 1 PSRAM jitter-buffered I2S1 playback |
| `ws_client.{hpp,cpp}` | Minimal RFC 6455 TLS WebSocket client |
| `gemini_live.{hpp,cpp}` | Gemini Live `BidiGenerateContent` protocol client |
| `config_store.{hpp,cpp}` | NVS-backed device, Gemini, audio, and Tailscale settings |
| `character_store.{hpp,cpp}` | Persistent multi-character CRUD in the `chars` NVS partition |
| `wifi_store.{hpp,cpp}` | Prioritized WiFi network list in the `chars` NVS partition |
| `wifi_manager.{hpp,cpp}` | Ordered WiFi failover supervisor & AP scanner |
| `captive_portal.{hpp,cpp}` | HTTP 204 upstream probe & automated captive portal form/click-through |
| `tailscale_manager.{hpp,cpp}` | MicroLink WireGuard/Tailscale lifecycle, SNTP sync, status & login URL tracking |
| `battery_monitor.{hpp,cpp}` | Calibrated ADC1 1S2P battery voltage & percentage estimator |
| `web_server.{hpp,cpp}` | Embedded HTTP server, REST APIs, and 4-page Web UI |
| `log_buffer.{hpp,cpp}` | 32 KB PSRAM thread-safe ring buffer hooking `esp_log_set_vprintf()` (auto-resets on reboot) |
| `rgb_led.{hpp,cpp}` | RMT-based WS2812 + APA106 RGB LED driver & Core 1 animation task (25 FPS, prio 2) |
| `button.{hpp,cpp}` | Active-low debounced push-to-talk button |
| `codec_utils.hpp` | Base64 encode/decode and lightweight JSON escape/extract helpers |
