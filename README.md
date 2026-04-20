# ESP32-Light

3-channel PWM LED controller for ESP32. Controlled over Bluetooth SPP with smooth exponential dimming, configurable presets, loop animations, a protected boot sequence, and wireless OTA firmware updates.

---

## Features

- **3 independent PWM channels** (A / B / C) at 16-bit resolution, 1 kHz
- **Smooth dimming** — exponential brightness curve with configurable lerp, looks perceptually linear
- **6 saveable presets** — store and recall A/B/C brightness combinations
- **6 built-in loop animations** — breathe, wave, strobe, candle, chase and more
- **Auto-start** — apply a preset or full brightness automatically on every boot
- **Start animation** — play an animation once after boot, then transition to the auto-start level
- **PSU start protection** — holds outputs at zero for a configurable window after power-on
- **OTA updates** — trigger a Wi-Fi flash portal over Bluetooth; no USB required
- **Optional rotary encoder** — hardware brightness control (feature-flagged)
- **All config persisted** to LittleFS (`/config.json`); survives reboots and OTA

---

## Hardware

### Required

| Component | Notes |
|---|---|
| ESP32 (any variant with BT Classic) | Tested on ESP32-WROOM-32 |
| 3× MOSFET or LED driver channels | Logic-level input on GPIO pins below |
| 5 V / 3.3 V supply for ESP32 | Separate from LED supply recommended |

### Pin mapping

| Channel | GPIO | PWM channel |
|---|---|---|
| A | 33 | 0 |
| B | 25 | 1 |
| C | 32 | 2 |

All pins are configurable at the top of `main.cpp` via `CH_A_PIN` / `CH_B_PIN` / `CH_C_PIN`.

### Optional: Rotary encoder

Enable by uncommenting `#define CONFIG_ENCODER_ENABLED`.

| Signal | GPIO |
|---|---|
| CLK | 26 |
| DT | 27 |
| SW | 18 (INPUT_PULLUP) |

Button press cycles the active channel: **All → A → B → C → All**.  
While an animation is playing the encoder controls overall animation brightness (`max_br`) instead of the setpoints directly.

---

## Building & Flashing

### PlatformIO (recommended)

```ini
; platformio.ini
[env:esp32dev]
platform  = espressif32
board     = esp32dev
framework = arduino
lib_deps  =
    bblanchon/ArduinoJson@^7.2.2
```

```bash
pio run -t upload
```

## Feature Flags

At the top of `main.cpp`:

```cpp
// #define CONFIG_ENCODER_ENABLED   // uncomment to enable rotary encoder
#define CONFIG_BLUETOOTH_ENABLED    // comment out to disable BT (debug builds)
```

---

## Bluetooth Interface

Device name: **`ESP32-Light`** (configurable via `BT_DEVICE_NAME`)  
Protocol: **Bluetooth Classic SPP**

Commands are plain ASCII strings terminated with **`;`**. Any serial terminal or SPP app works. Responses are terminated with `\n`.

### Command quick-reference

```
── Channels ──────────────────────────────────────────────────────────────────
cval;                         → "A,B,C"         read current setpoints
sval,<ch>,<0.0–1.0>;         → "ok"             set channel brightness
                                ch: 0=all  1=A  2=B  3=C
                                ⚠ during animation: sets max_br instead

── Config ────────────────────────────────────────────────────────────────────
scfg,<key>,<value>;           → "ok" / "err:key"   write + persist field
rcfg,<key>;                   → value              read one field
rcfg,all;                     → JSON object        full config dump
reset;                        → "ok"               reset everything to defaults

── Presets ───────────────────────────────────────────────────────────────────
sprs,<id>;                    → "ok"            save current setpoints → slot
eprs,<id>,<a>,<b>,<c>;       → "ok"            edit slot values directly
lprs,<id>;                    → "ok"            load slot (stops animation)
cprs,<id>;                    → "ok"            clear / delete slot
rprs,<id>;                    → JSON            read one slot
rprs,all;                     → JSON array      read all 6 slots

── Animations ────────────────────────────────────────────────────────────────
sanim,<id>,<max_br>;          → "ok"            start loop animation
sanim,-1;                     → "ok"            stop animation

── OTA ───────────────────────────────────────────────────────────────────────
ota,<ssid>,<password>;        → "ota:http://…"  enter OTA flash mode
```

Error responses: `err:unknown` · `err:malformed` · `err:key` · `err:id` · `err:ch` · `err:empty` · `err:wifi`

---

## Config Reference

All fields are read/written with `rcfg` / `scfg` and persisted automatically.

### Smooth dimming

| Key | Type | Default | Range | Description |
|---|---|---|---|---|
| `s_k` | float | `2.5` | 0.1 – 10.0 | Exponential curve exponent. Higher = more curve. [Visualise →](https://www.desmos.com/calculator/gxwehjxmke) |
| `s_tick` | int | `5` | 3 – 33 ms | Smooth task interval |
| `s_factor` | float | `0.010` | 0.001 – 1.0 | Lerp step per tick (higher = faster transitions) |
| `s_epsilon` | float | `0.0002` | 0.001 – 0.1 | Snap-to-target threshold |

### Startup behaviour

| Key | Type | Default | Description |
|---|---|---|---|
| `auto_start_enabled` | int 0/1 | `0` | Enable automatic brightness on boot |
| `auto_start_preset` | int | `-1` | `-1` = all channels 100%; `0–5` = load that preset |
| `start_protection` | int | `3` | PSU guard: hold outputs at 0 for N seconds after power-on. `0` = disabled, max 10 |
| `start_animation` | int | `-1` | `-1` = no animation; `0–5` = play that animation once after protection ends, before applying auto-start |

---

## Presets

Six slots (IDs `0–5`). Each stores independent A / B / C brightness values (0.0 – 1.0).  
Presets survive reboots and OTA. Unused slots return `{"used":0}`.

```
# Save current light state as preset 0
sprs,0;

# Edit preset 1 directly: A=50% B=100% C=off
eprs,1,0.50,1.0,0.0;

# Load preset 0 (smooth transition, stops any animation)
lprs,0;

# Read all presets
rprs,all;
→ [{"used":1,"a":0.500,"b":0.800,"c":1.000},{"used":0},...]

# Delete preset 2
cprs,2;
```

---

## Animations

All animations run at 50 fps (20 ms/frame). All transitions remain smooth — the animation writes setpoints which the smooth task lerps toward.  
`max_br` (0.0 – 1.0) scales the overall brightness of the animation without affecting its pattern.

While an animation is active, `sval` and the encoder adjust `max_br` rather than the channel setpoints directly. Loading a preset stops the current animation.

| ID | Name | Cycle | Description |
|---|---|---|---|
| 0 | breathe_all | 4 s | All 3 channels sine-breathe in and out together |
| 1 | breathe_seq | 6 s | A → B → C breathe in sequence |
| 2 | wave | 3 s | Sine sweep with 120° phase offset per channel |
| 3 | strobe | 0.8 s | On/off pulse on all channels |
| 4 | candle | ~2 s | Slow independent random flicker per channel |
| 5 | chase | 1.8 s | One channel bright at a time, cycling A → B → C |

```
sanim,0,1.0;    # breathe_all at full brightness
sanim,2,0.6;    # wave at 60% max brightness
sval,0,0.3;     # while running: dim animation to 30%
sanim,-1;       # stop
```

> **Strobe** crispness depends on `s_factor` — use `≥ 0.15` for a sharp strobe.  
> **Candle** looks most natural at `s_factor 0.04–0.08`.

---

## Boot Sequence

```
Power on
  │
  ▼  PWM outputs held at 0  ◄─ start_protection prevents inrush
  │  (smooth task runs but zeroes outputs)
  │
  ▼  [start_protection] seconds elapse  (skipped if = 0)
  │
  ▼  Outputs enabled
  │
  ├─ auto_start_enabled = 0 ──► idle, wait for commands
  │
  ▼  auto_start_enabled = 1
  │
  ▼  Resolve target setpoint
     auto_start_preset = -1  →  A=100% B=100% C=100%
     auto_start_preset = N   →  A/B/C from preset N
  │
  ├─ start_animation = -1 ──► apply setpoints, done
  │
  ▼  start_animation = N
     Play animation N for one full cycle
  │
  ▼  Smoothly transition to auto-start setpoint
```

---

## OTA Firmware Updates

OTA is triggered over Bluetooth and requires no USB connection after initial flash.

```
ota,MyNetwork,hunter2;
→ ota:http://192.168.1.47
```

**What happens internally:**

1. Running animation stopped
2. All channels fade smoothly to 0 (~600 ms)
3. Smooth and animation tasks suspended, PWM zeroed
4. ESP32 joins the provided Wi-Fi network (20 s timeout)
5. Web portal opens on port 80 — reply contains the URL
6. Open the URL in any browser, upload a compiled `.bin`
7. Device flashes and reboots automatically

> **Note:** ESP32 shares its radio between Bluetooth Classic and Wi-Fi. The BT connection drops as soon as Wi-Fi associates — this is expected. Reconnect after the reboot.  
> On Wi-Fi failure the command returns `err:wifi` and normal operation resumes.

---

## Architecture Notes

### FreeRTOS task layout

| Task | Core | Priority | Stack | Role |
|---|---|---|---|---|
| `smoothBrightnessTask` | 0 | 2 | 4 KB | Lerps `current` → `setpoint`, writes PWM. Holds outputs at 0 during start protection. |
| `animationTask` | 1 | 1 | 4 KB | Writes setpoints at 50 fps when animation active |
| `startupSequencerTask` | 1 | 1 | 4 KB | One-shot: runs protection delay, start animation, auto-start. Self-deletes. |
| `loop()` (Arduino task) | 1 | 1 | — | BT rx/tx, encoder polling. Switches to OTA-only mode when active. |

### Thread safety

Setpoints are shared between cores. All 3-float reads and writes go through `sp_set()` / `sp_get()` which hold a `portMUX_TYPE` spinlock for the duration. Critical sections are under 1 µs — no measurable scheduler impact.

### Config persistence

Everything lives in a single `/config.json` on LittleFS (`StaticJsonDocument<1024>`). Any `scfg` call, preset save/edit/clear, or `reset` triggers an immediate write. Unknown keys in the JSON file are silently ignored, so old config files load cleanly after a firmware update that adds new fields.

---

## License

[ISC](LICENSE.md)