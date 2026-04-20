#include <Arduino.h>
#include <LittleFS.h>
#include <ArduinoJson.h>
#include <WiFi.h>
#include <WebServer.h>
#include <Update.h>

// ── Feature flags ──

// #define CONFIG_ENCODER_ENABLED
#define CONFIG_BLUETOOTH_ENABLED

// ── Pin / PWM config ──

#define CH_A_PIN    33
#define CH_B_PIN    25
#define CH_C_PIN    32

#define CH_A_PWM_CH 0
#define CH_B_PWM_CH 1
#define CH_C_PWM_CH 2

#define PWM_FREQ    1000
#define PWM_RES     16
#define PWM_MAX     65535.0f

// ──
// Config
// ──

#define CONFIG_PATH  "/config.json"
#define PRESET_COUNT 6

struct PresetSlot {
  bool  used = false;
  float a    = 0.0f;
  float b    = 0.0f;
  float c    = 0.0f;

  PresetSlot(bool u = false, float av = 0.0f, float bv = 0.0f, float cv = 0.0f) : used(u), a(av), b(bv), c(cv) {}
};

struct Config {
  // ── Curve / smooth ──
  float    k       = 2.5f;     // curve exponent       (0.1 – 10.0)
  uint32_t tick_ms = 5;        // smooth interval       (3 – 33 ms)
  float    factor  = 0.010f;   // lerp step             (0.001 – 1.0)
  float    epsilon = 0.0002f;  // snap threshold        (0.001 – 0.1)

  // ── Startup ──
  bool    auto_start_enabled = false;  // apply preset / 100% on boot
  int8_t  auto_start_preset  = -1;    // -1 = all 100%, else 0-5
  uint8_t start_protection   = 3;     // PSU guard: 0 = off, 1-10 s
  int8_t  start_animation    = -1;    // -1 = off, 0-5 = play once after boot

  // ── Presets ──
  PresetSlot presets[PRESET_COUNT];
};

// K config curve visualiser: https://www.desmos.com/calculator/gxwehjxmke

static Config cfg;

namespace Cfg {

  void apply_defaults(Config &c) { c = Config{}; }

  bool load() {
    File f = LittleFS.open(CONFIG_PATH, "r");
    if (!f) { Serial.println("[cfg] no file, using defaults"); return false; }

    JsonDocument doc;
    DeserializationError err = deserializeJson(doc, f);
    f.close();

    if (err) {
      Serial.printf("[cfg] parse error: %s, using defaults\n", err.c_str());
      return false;
    }

    cfg.k                  = doc["k"]       | cfg.k;
    cfg.tick_ms            = doc["tick_ms"] | cfg.tick_ms;
    cfg.factor             = doc["factor"]  | cfg.factor;
    cfg.epsilon            = doc["epsilon"] | cfg.epsilon;

    cfg.auto_start_enabled = (doc["auto_start_enabled"] | 0) != 0;
    cfg.auto_start_preset  = doc["auto_start_preset"]   | (int)cfg.auto_start_preset;
    cfg.start_protection   = doc["start_protection"]    | (int)cfg.start_protection;
    cfg.start_animation    = doc["start_animation"]     | (int)cfg.start_animation;

    if (doc["presets"].is<JsonArray>()) {
      JsonArray arr = doc["presets"].as<JsonArray>();
      for (int i = 0; i < PRESET_COUNT && i < (int)arr.size(); i++) {
        cfg.presets[i].used = (arr[i]["used"] | 0) != 0;
        cfg.presets[i].a    = arr[i]["a"] | 0.0f;
        cfg.presets[i].b    = arr[i]["b"] | 0.0f;
        cfg.presets[i].c    = arr[i]["c"] | 0.0f;
      }
    }
    doc.clear();
    Serial.printf("[cfg] loaded — k=%.2f tick=%u factor=%.4f epsilon=%.4f\n",
                  cfg.k, cfg.tick_ms, cfg.factor, cfg.epsilon);
    Serial.printf("[cfg]          auto_start=%d preset=%d protection=%us start_anim=%d\n",
                  cfg.auto_start_enabled, cfg.auto_start_preset,
                  cfg.start_protection,   cfg.start_animation);
    return true;
  }

  bool save() {
    File f = LittleFS.open(CONFIG_PATH, "w");
    if (!f) { Serial.println("[cfg] save: open failed"); return false; }

    JsonDocument doc;
    doc["k"]                  = cfg.k;
    doc["tick_ms"]            = cfg.tick_ms;
    doc["factor"]             = cfg.factor;
    doc["epsilon"]            = cfg.epsilon;
    doc["auto_start_enabled"] = cfg.auto_start_enabled ? 1 : 0;
    doc["auto_start_preset"]  = cfg.auto_start_preset;
    doc["start_protection"]   = cfg.start_protection;
    doc["start_animation"]    = cfg.start_animation;

    JsonArray arr = doc.createNestedArray("presets");
    for (int i = 0; i < PRESET_COUNT; i++) {
      JsonObject o = arr.createNestedObject();
      o["used"] = cfg.presets[i].used ? 1 : 0;
      o["a"]    = cfg.presets[i].a;
      o["b"]    = cfg.presets[i].b;
      o["c"]    = cfg.presets[i].c;
    }

    serializeJson(doc, f);
    doc.clear();
    f.close();
    Serial.println("[cfg] saved");
    return true;
  }

  bool reset() {
    apply_defaults(cfg);
    bool ok = save();
    Serial.println("[cfg] reset to defaults");
    return ok;
  }

  // ── Individual field helpers (clamp + save) ──
  bool set(const String &key, const String &raw) {
    if      (key == "s_k")               cfg.k                  = constrain(raw.toFloat(), 0.1f,   10.0f);
    else if (key == "s_tick")            cfg.tick_ms            = constrain(raw.toInt(),   3,      33   );
    else if (key == "s_factor")          cfg.factor             = constrain(raw.toFloat(), 0.001f, 1.0f );
    else if (key == "s_epsilon")         cfg.epsilon            = constrain(raw.toFloat(), 0.001f, 0.1f );
    else if (key == "auto_start_enabled") cfg.auto_start_enabled = raw.toInt() != 0;
    else if (key == "auto_start_preset") cfg.auto_start_preset  = constrain(raw.toInt(), -1, PRESET_COUNT - 1);
    else if (key == "start_protection")  cfg.start_protection   = constrain(raw.toInt(), 0, 10);
    else if (key == "start_animation")   cfg.start_animation    = constrain(raw.toInt(), -1, 5);
    else return false;
    save();
    return true;
  }

  String get(const String &key) {
    char buf[32];
    if      (key == "s_k")               snprintf(buf, sizeof(buf), "%.3f", cfg.k);
    else if (key == "s_tick")            snprintf(buf, sizeof(buf), "%u",   cfg.tick_ms);
    else if (key == "s_factor")          snprintf(buf, sizeof(buf), "%.4f", cfg.factor);
    else if (key == "s_epsilon")         snprintf(buf, sizeof(buf), "%.4f", cfg.epsilon);
    else if (key == "auto_start_enabled") snprintf(buf, sizeof(buf), "%d",  cfg.auto_start_enabled ? 1 : 0);
    else if (key == "auto_start_preset") snprintf(buf, sizeof(buf), "%d",   cfg.auto_start_preset);
    else if (key == "start_protection")  snprintf(buf, sizeof(buf), "%u",   cfg.start_protection);
    else if (key == "start_animation")   snprintf(buf, sizeof(buf), "%d",   cfg.start_animation);
    else return "err:key";
    return String(buf);
  }

} // namespace Cfg

// ──
// Setpoints  (written from BT / encoder / anim tasks, read by smooth task)
// Protected by a cross-core spinlock for multi-field writes.
// ──

static portMUX_TYPE s_sp_mux = portMUX_INITIALIZER_UNLOCKED;

volatile float a_led_setpoint = 0.0f;
volatile float b_led_setpoint = 0.0f;
volatile float c_led_setpoint = 0.0f;

static float a_led_current = 0.0f;
static float b_led_current = 0.0f;
static float c_led_current = 0.0f;

inline void sp_set(float a, float b, float c) {
  taskENTER_CRITICAL(&s_sp_mux);
  a_led_setpoint = a;
  b_led_setpoint = b;
  c_led_setpoint = c;
  taskEXIT_CRITICAL(&s_sp_mux);
}

inline void sp_set_ch(int ch, float v) {
  taskENTER_CRITICAL(&s_sp_mux);
  switch (ch) {
    case 0: a_led_setpoint = b_led_setpoint = c_led_setpoint = v; break;
    case 1: a_led_setpoint = v; break;
    case 2: b_led_setpoint = v; break;
    case 3: c_led_setpoint = v; break;
  }
  taskEXIT_CRITICAL(&s_sp_mux);
}

inline void sp_get(float &a, float &b, float &c) {
  taskENTER_CRITICAL(&s_sp_mux);
  a = a_led_setpoint;
  b = b_led_setpoint;
  c = c_led_setpoint;
  taskEXIT_CRITICAL(&s_sp_mux);
}

// ──
// PWM
// ──

inline uint32_t pwm_translate(float x) {
  float k = cfg.k;
  return (uint32_t)(PWM_MAX * (expf(k * x) - 1.0f) / (expf(k) - 1.0f) + 0.5f);
}

// ──
// Global runtime state
// ──

// Protection flag — smooth task outputs 0 while true
volatile bool g_protection_active = true;

// Task handles (needed for OTA suspend)
static TaskHandle_t h_smooth = NULL;
static TaskHandle_t h_anim   = NULL;

// Animation
volatile int   g_anim_id        = -1;    // -1 = stopped
volatile float g_anim_max_br    = 1.0f;  // overall brightness scale
volatile bool  g_anim_play_once = false; // true → stop after one full cycle
volatile bool  g_anim_done      = false; // set by anim task when play_once ends

// OTA
volatile bool    g_ota_active = false;
static WebServer ota_server(80);

// ──
// Smooth brightness task  (pinned to core 0)
// ──

void smoothBrightnessTask(void *) {
  TickType_t lastWake = xTaskGetTickCount();
  for (;;) {
    vTaskDelayUntil(&lastWake, pdMS_TO_TICKS(cfg.tick_ms));

    // Hold outputs at zero during PSU protection window
    if (g_protection_active) {
      ledcWrite(CH_A_PWM_CH, 0);
      ledcWrite(CH_B_PWM_CH, 0);
      ledcWrite(CH_C_PWM_CH, 0);
      continue;
    }

    const float sf = cfg.factor;
    const float ep = cfg.epsilon;

    float ta, tb, tc;
    sp_get(ta, tb, tc);

    auto step = [&](float target, float &cur) {
      float d = target - cur;
      cur = (fabsf(d) <= ep) ? target : cur + d * sf;
    };

    step(ta, a_led_current);
    step(tb, b_led_current);
    step(tc, c_led_current);

    ledcWrite(CH_A_PWM_CH, pwm_translate(a_led_current));
    ledcWrite(CH_B_PWM_CH, pwm_translate(b_led_current));
    ledcWrite(CH_C_PWM_CH, pwm_translate(c_led_current));
  }
}

// ──
// Animations
// ──
//
//  All animations run at ANIM_TICK_MS per frame.
//  Each returns true on the last frame of a full cycle (used for play_once).
//  Smooth transitions between values are handled by smoothBrightnessTask;
//  the animation task only writes target setpoints.
//
//  ID  Name          Cycle    Description
//  ─── ───────────── ──────── ───────────────────────────────────────────────
//   0  breathe_all   4 s      All channels sine-fade in/out together
//   1  breathe_seq   6 s      A → B → C breathe in sequence
//   2  wave          3 s      Sine sweep with 120° phase offset per channel
//   3  strobe        0.8 s    Hard on/off pulse on all channels
//   4  candle        ~2 s     Slow independent random flicker per channel
//   5  chase         1.8 s    One channel bright at a time, cycling A→B→C
//
//  NOTE: strobe crispness is factor-dependent. Set s_factor ≥ 0.15 for best
//  effect.  Candle looks best with s_factor 0.04–0.08.

static const uint32_t ANIM_TICK_MS = 20; // 50 fps

static inline float breath_curve(float t) { // t ∈ [0,1) → [0,1]
  return (sinf(t * 2.0f * PI - PI * 0.5f) + 1.0f) * 0.5f;
}

// Returns true on the very last tick of one complete cycle.
static bool run_anim_frame(int id, uint32_t frame, float mb,
                            float &oa, float &ob, float &oc) {
  bool done = false;

  switch (id) {

    // ── 0: breathe_all ──
    case 0: {
      const uint32_t P = 200;
      oa = ob = oc = breath_curve((float)(frame % P) / P) * mb;
      done = ((frame + 1) % P == 0);
      break;
    }

    // ── 1: breathe_seq ──
    case 1: {
      const uint32_t P = 300, S = 100;
      uint32_t pos = frame % P;
      oa = ob = oc = 0.0f;
      if      (pos < S)     oa = breath_curve((float) pos        / S) * mb;
      else if (pos < 2 * S) ob = breath_curve((float)(pos -  S)  / S) * mb;
      else                  oc = breath_curve((float)(pos - 2*S)  / S) * mb;
      done = ((frame + 1) % P == 0);
      break;
    }

    // ── 2: wave ──
    case 2: {
      const uint32_t P = 150;
      float t = (float)(frame % P) / P;
      oa = ((sinf(t * TWO_PI)                  + 1.0f) * 0.5f) * mb;
      ob = ((sinf(t * TWO_PI + TWO_PI / 3.0f)  + 1.0f) * 0.5f) * mb;
      oc = ((sinf(t * TWO_PI + TWO_PI / 1.5f)  + 1.0f) * 0.5f) * mb;
      done = ((frame + 1) % P == 0);
      break;
    }

    // ── 3: strobe ──
    case 3: {
      const uint32_t P = 40; // 20 frames on, 20 frames off
      oa = ob = oc = ((frame % P) < (P / 2)) ? mb : 0.0f;
      done = ((frame + 1) % P == 0);
      break;
    }

    // ── 4: candle ──
    case 4: {
      const uint32_t P = 100; // play_once cycle length
      // Independent slow random walk per channel, static state persists
      static float ca = 0.80f, cb = 0.75f, cc = 0.78f;
      auto drift = [](float v) -> float {
        v += (float)random(-100, 101) * 0.003f;
        return constrain(v, 0.55f, 1.0f);
      };
      ca = drift(ca); cb = drift(cb); cc = drift(cc);
      oa = ca * mb;   ob = cb * mb;   oc = cc * mb;
      done = ((frame + 1) % P == 0);
      break;
    }

    // ── 5: chase ──
    case 5: {
      const uint32_t P = 90, S = 30;
      uint32_t pos = frame % P;
      oa = ob = oc = 0.0f;
      if      (pos < S)     oa = mb;
      else if (pos < 2 * S) ob = mb;
      else                  oc = mb;
      done = ((frame + 1) % P == 0);
      break;
    }

    default:
      oa = ob = oc = 0.0f;
      done = true;
      break;
  }
  return done;
}

void animationTask(void *) {
  uint32_t frame = 0;
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(ANIM_TICK_MS));

    if (g_protection_active) { frame = 0; continue; }

    int id = g_anim_id;
    if (id < 0) { frame = 0; continue; }

    float oa, ob, oc;
    bool cycle_done = run_anim_frame(id, frame, g_anim_max_br, oa, ob, oc);
    sp_set(oa, ob, oc);
    frame++;

    if (g_anim_play_once && cycle_done) {
      g_anim_id        = -1;
      g_anim_play_once = false;
      g_anim_done      = true; // signal startup sequencer
      frame = 0;
    }
  }
}

// ──
// Startup sequencer task  (self-deletes after boot sequence completes)
// ──

void startupSequencerTask(void *) {

  // ── 1. PSU protection window ──
  //   smooth task holds PWM at 0 while g_protection_active is true
  if (cfg.start_protection > 0) {
    vTaskDelay(pdMS_TO_TICKS((uint32_t)cfg.start_protection * 1000));
  }
  g_protection_active = false;
  Serial.println("[seq] protection cleared — outputs enabled");

  if (!cfg.auto_start_enabled) {
    Serial.println("[seq] auto-start disabled, done");
    vTaskDelete(NULL);
    return;
  }

  // ── 2. Resolve auto-start target setpoint ──
  float ta = 1.0f, tb = 1.0f, tc = 1.0f;
  int8_t pid = cfg.auto_start_preset;
  if (pid >= 0 && pid < PRESET_COUNT && cfg.presets[pid].used) {
    ta = cfg.presets[pid].a;
    tb = cfg.presets[pid].b;
    tc = cfg.presets[pid].c;
    Serial.printf("[seq] auto-start preset %d → %.2f %.2f %.2f\n", pid, ta, tb, tc);
  } else {
    Serial.println("[seq] auto-start → all channels 100%");
  }

  // ── 3. Start animation (play once) ──
  if (cfg.start_animation >= 0) {
    Serial.printf("[seq] start animation %d playing once\n", cfg.start_animation);
    g_anim_done      = false;
    g_anim_max_br    = 1.0f;
    g_anim_play_once = true;
    g_anim_id        = cfg.start_animation;
    while (!g_anim_done) vTaskDelay(pdMS_TO_TICKS(50));
    Serial.println("[seq] start animation done");
  }

  // ── 4. Smoothly transition to auto-start target ──
  //   smooth task lerps current values toward these setpoints naturally
  sp_set(ta, tb, tc);
  Serial.printf("[seq] auto-start setpoints applied → %.2f %.2f %.2f\n", ta, tb, tc);

  vTaskDelete(NULL);
}

// ──────
// OTA portal
// ──────

static const char OTA_HTML[] PROGMEM = R"rawliteral(<!DOCTYPE html>
<html><head><meta charset='utf-8'><title>ESP32-Light OTA</title>
<style>
*{box-sizing:border-box}
body{margin:0;min-height:100vh;display:flex;align-items:center;justify-content:center;
     background:#0e0e0e;font-family:monospace;color:#ccc}
.card{background:#1a1a1a;border:1px solid #2a2a2a;border-radius:10px;
      padding:36px 44px;width:360px}
h1{margin:0 0 6px;font-size:1.25em;color:#4ab4ff}
p{margin:0 0 24px;font-size:.82em;color:#666}
input[type=file]{display:block;width:100%;padding:8px;margin-bottom:16px;
                 background:#111;border:1px solid #333;color:#ccc;border-radius:5px}
button{width:100%;padding:10px;background:#4ab4ff;color:#000;border:none;
       border-radius:5px;font-size:1em;font-family:monospace;cursor:pointer}
button:disabled{background:#1e3a4a;color:#456;cursor:not-allowed}
#st{margin-top:14px;min-height:1.2em;font-size:.82em;color:#f93}
</style></head>
<body><div class='card'>
<h1>🔦 ESP32-Light OTA</h1>
<p>Select a compiled <code>.bin</code> firmware file and press Flash.<br>
   Device reboots automatically after a successful upload.</p>
<form id='f' method='POST' action='/update' enctype='multipart/form-data'>
  <input type='file' name='firmware' accept='.bin' required>
  <button id='btn' type='submit'>Flash firmware</button>
</form>
<div id='st'></div></div>
<script>
document.getElementById('f').addEventListener('submit',function(){
  document.getElementById('btn').disabled=true;
  document.getElementById('st').textContent='Uploading — do not disconnect…';
});
</script></body></html>)rawliteral";

static void ota_on_root()  { ota_server.send_P(200, "text/html", OTA_HTML); }

static void ota_on_end() {
  bool ok = !Update.hasError();
  ota_server.send(200, "text/plain", ok ? "OK" : "FAIL");
  Serial.println(ok ? "[ota] flash OK — rebooting" : "[ota] flash FAILED");
  delay(300);
  ESP.restart();
}

static void ota_on_upload() {
  HTTPUpload &up = ota_server.upload();
  if (up.status == UPLOAD_FILE_START) {
    Serial.printf("[ota] upload start: %s\n", up.filename.c_str());
    if (!Update.begin(UPDATE_SIZE_UNKNOWN)) Update.printError(Serial);
  } else if (up.status == UPLOAD_FILE_WRITE) {
    if (Update.write(up.buf, up.currentSize) != up.currentSize)
      Update.printError(Serial);
  } else if (up.status == UPLOAD_FILE_END) {
    if (Update.end(true)) Serial.printf("[ota] done: %u bytes\n", up.totalSize);
    else Update.printError(Serial);
  }
}

// Fades lights, connects to WiFi, opens portal.
// Returns the BT reply string: "ota:http://<ip>" on success, "err:*" on failure.
// Called from loop() context (core 1), blocks until connected.
static String begin_ota(const String &ssid, const String &pass) {
  // Stop animation
  g_anim_id = -1;

  // Fast smooth fade to zero (temporarily raise factor so lerp reaches 0 quickly)
  float saved_factor = cfg.factor;
  cfg.factor = 0.15f;
  sp_set(0.0f, 0.0f, 0.0f);
  delay(600); // ~600 ms is enough at factor=0.15 to reach epsilon
  cfg.factor = saved_factor;

  // Suspend output tasks and force PWM to zero
  if (h_smooth) vTaskSuspend(h_smooth);
  if (h_anim)   vTaskSuspend(h_anim);
  ledcWrite(CH_A_PWM_CH, 0);
  ledcWrite(CH_B_PWM_CH, 0);
  ledcWrite(CH_C_PWM_CH, 0);

  // Connect to WiFi
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid.c_str(), pass.c_str());
  Serial.printf("[ota] connecting to '%s'", ssid.c_str());
  for (int i = 0; i < 40 && WiFi.status() != WL_CONNECTED; i++) {
    delay(500);
    Serial.print('.');
  }
  Serial.println();

  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[ota] WiFi failed — resuming tasks");
    if (h_smooth) vTaskResume(h_smooth);
    if (h_anim)   vTaskResume(h_anim);
    return "err:wifi";
  }

  String ip = WiFi.localIP().toString();
  Serial.printf("[ota] connected — portal at http://%s\n", ip.c_str());

  ota_server.on("/",       HTTP_GET,  ota_on_root);
  ota_server.on("/update", HTTP_POST, ota_on_end, ota_on_upload);
  ota_server.begin();
  g_ota_active = true; // loop() switches to OTA-only mode

  return "ota:http://" + ip;
}

// ──
// Encoder
// ──

#ifdef CONFIG_ENCODER_ENABLED
  #include "RotaryEncoder.h"

  #define ENCODER_CLK_PIN 26
  #define ENCODER_DT_PIN  27
  #define ENCODER_SW_PIN  18
  #define ENCODER_MAX     20

  static RotaryEncoder *encoder;

  volatile uint8_t enc_sel_ch = 0; // 0=all, 1=A, 2=B, 3=C
  volatile long    enc_pos_a  = 0;
  volatile long    enc_pos_b  = 0;
  volatile long    enc_pos_c  = 0;

  static bool enc_sw_last = false;

  IRAM_ATTR void enc_isr() { encoder->tick(); }

  static void enc_update() {
    static int last_pos = 0;
    encoder->tick();
    int pos = constrain((int)encoder->getPosition(), 0, ENCODER_MAX);

    if (pos != last_pos) {
      last_pos = pos;
      float sp = (float)pos / (float)ENCODER_MAX;

      if (g_anim_id >= 0) {
        // Animation active — encoder controls max brightness only
        g_anim_max_br = sp;
      } else {
        switch (enc_sel_ch) {
          case 0:
            sp_set(sp, sp, sp);
            enc_pos_a = enc_pos_b = enc_pos_c = pos;
            break;
          case 1: sp_set_ch(1, sp); enc_pos_a = pos; break;
          case 2: sp_set_ch(2, sp); enc_pos_b = pos; break;
          case 3: sp_set_ch(3, sp); enc_pos_c = pos; break;
        }
      }
      encoder->setPosition(pos);
      Serial.printf("[enc] ch=%u pos=%d sp=%.1f%%\n", enc_sel_ch, pos, sp * 100.0f);
    }

    bool sw = digitalRead(ENCODER_SW_PIN);
    if (enc_sw_last && !sw) {
      enc_sel_ch = (enc_sel_ch + 1) % 4;
      long restore = 0;
      switch (enc_sel_ch) {
        case 0: restore = max(max(enc_pos_a, enc_pos_b), enc_pos_c); break;
        case 1: restore = enc_pos_a; break;
        case 2: restore = enc_pos_b; break;
        case 3: restore = enc_pos_c; break;
      }
      encoder->setPosition(restore);
      Serial.printf("[enc] channel → %u\n", enc_sel_ch);
    }
    enc_sw_last = sw;
  }
#endif // CONFIG_ENCODER_ENABLED

// ──
// Bluetooth SPP command interface
// ──

#ifdef CONFIG_BLUETOOTH_ENABLED
  #include "BluetoothSerial.h"

  #define BT_DEVICE_NAME "ESP32-Light"
  #define BT_BUF_MAX     128

  static BluetoothSerial SerialBT;
  static String          bt_buf;

  // ── Command reference ──
  //
  //  All commands are terminated with ';'
  //
  //  ── Channels ──
  //  cval                        → "A,B,C\n"        read current setpoints
  //  sval,<ch>,<0.0-1.0>         → "ok\n"           set channel brightness
  //                                ch: 0=all 1=A 2=B 3=C
  //                                while animation active: sets max_br instead
  //
  //  ── Config ──
  //  scfg,<key>,<value>          → "ok\n"           write + persist field
  //  rcfg,<key|all>              → value\n          read field / full dump
  //  reset                       → "ok\n"           reset config to defaults
  //
  //  ── Presets ──
  //  sprs,<id>                   → "ok\n"           save current setpoints → preset
  //  eprs,<id>,<a>,<b>,<c>       → "ok\n"           edit preset values directly
  //  lprs,<id>                   → "ok\n"           load preset (stops animation)
  //  cprs,<id>                   → "ok\n"           clear preset slot
  //  rprs,<id|all>               → JSON\n           read preset(s)
  //
  //  ── Animations ──
  //  sanim,<id>,<max_br>         → "ok\n"           start loop animation
  //  sanim,-1                    → "ok\n"           stop animation
  //
  //  ── OTA ──
  //  ota,<ssid>,<password>       → "ota:http://…"  enter OTA mode

  static void bt_reply(const String &s) {
    SerialBT.println(s);
    Serial.printf("[BT->] %s\n", s.c_str());
  }

  static String preset_to_json(int i) {
    if (i < 0 || i >= PRESET_COUNT) return "err:id";
    if (!cfg.presets[i].used) return "{\"used\":0}";
    char buf[64];
    snprintf(buf, sizeof(buf), "{\"used\":1,\"a\":%.3f,\"b\":%.3f,\"c\":%.3f}",
             cfg.presets[i].a, cfg.presets[i].b, cfg.presets[i].c);
    return String(buf);
  }

  static void handle_command(const String &cmd) {

    // ── cval ──
    if (cmd == "cval") {
      float a, b, c;
      sp_get(a, b, c);
      char buf[28];
      snprintf(buf, sizeof(buf), "%.3f,%.3f,%.3f", a, b, c);
      bt_reply(buf);
      return;
    }

    // ── reset ──
    if (cmd == "reset") {
      Cfg::reset();
      bt_reply("ok");
      return;
    }

    // ── sval,<ch>,<val> ──
    if (cmd.startsWith("sval,")) {
      int c1 = cmd.indexOf(',');
      int c2 = cmd.indexOf(',', c1 + 1);
      if (c1 < 0 || c2 < 0) { bt_reply("err:malformed"); return; }

      int   ch  = cmd.substring(c1 + 1, c2).toInt();
      float val = constrain(cmd.substring(c2 + 1).toFloat(), 0.0f, 1.0f);

      if (g_anim_id >= 0) {
        // Animation running — sval controls overall animation brightness
        g_anim_max_br = val;
      } else {
        if (ch < 0 || ch > 3) { bt_reply("err:ch"); return; }
        sp_set_ch(ch, val);
      }
      bt_reply("ok");
      return;
    }

    // ── scfg,<key>,<value> ──
    if (cmd.startsWith("scfg,")) {
      int c1 = cmd.indexOf(',');
      int c2 = cmd.indexOf(',', c1 + 1);
      if (c1 < 0 || c2 < 0) { bt_reply("err:malformed"); return; }
      bt_reply(Cfg::set(cmd.substring(c1 + 1, c2), cmd.substring(c2 + 1))
               ? "ok" : "err:key");
      return;
    }

    // ── rcfg,<key|all> ──
    if (cmd.startsWith("rcfg,")) {
      String key = cmd.substring(5);
      if (key == "all") {
        JsonDocument d;
        d["s_k"]                = cfg.k;
        d["s_tick"]             = cfg.tick_ms;
        d["s_factor"]           = cfg.factor;
        d["s_epsilon"]          = cfg.epsilon;
        d["auto_start_enabled"] = cfg.auto_start_enabled ? 1 : 0;
        d["auto_start_preset"]  = cfg.auto_start_preset;
        d["start_protection"]   = cfg.start_protection;
        d["start_animation"]    = cfg.start_animation;
        String out;
        serializeJson(d, out);
        d.clear();
        bt_reply(out);
      } else {
        bt_reply(Cfg::get(key));
      }
      return;
    }

    // ── sprs,<id> — snapshot setpoints into preset ──
    if (cmd.startsWith("sprs,")) {
      int id = cmd.substring(5).toInt();
      if (id < 0 || id >= PRESET_COUNT) { bt_reply("err:id"); return; }
      float a, b, c;
      sp_get(a, b, c);
      cfg.presets[id] = PresetSlot{ true, a, b, c };
      Cfg::save();
      Serial.printf("[prs] saved %d → %.3f %.3f %.3f\n", id, a, b, c);
      bt_reply("ok");
      return;
    }

    // ── eprs,<id>,<a>,<b>,<c> — edit preset directly ──
    if (cmd.startsWith("eprs,")) {
      int c1 = cmd.indexOf(',');
      int c2 = cmd.indexOf(',', c1 + 1);
      int c3 = cmd.indexOf(',', c2 + 1);
      int c4 = cmd.indexOf(',', c3 + 1);
      if (c1 < 0 || c2 < 0 || c3 < 0 || c4 < 0) { bt_reply("err:malformed"); return; }
      int   id  = cmd.substring(c1 + 1, c2).toInt();
      float pa  = constrain(cmd.substring(c2 + 1, c3).toFloat(), 0.0f, 1.0f);
      float pb  = constrain(cmd.substring(c3 + 1, c4).toFloat(), 0.0f, 1.0f);
      float pc  = constrain(cmd.substring(c4 + 1).toFloat(),     0.0f, 1.0f);
      if (id < 0 || id >= PRESET_COUNT) { bt_reply("err:id"); return; }
      cfg.presets[id] = { true, pa, pb, pc };
      Cfg::save();
      Serial.printf("[prs] edited %d → %.3f %.3f %.3f\n", id, pa, pb, pc);
      bt_reply("ok");
      return;
    }

    // ── lprs,<id> — load preset ──
    if (cmd.startsWith("lprs,")) {
      int id = cmd.substring(5).toInt();
      if (id < 0 || id >= PRESET_COUNT) { bt_reply("err:id"); return; }
      if (!cfg.presets[id].used)         { bt_reply("err:empty"); return; }
      g_anim_id = -1; // stop any running animation
      sp_set(cfg.presets[id].a, cfg.presets[id].b, cfg.presets[id].c);
      Serial.printf("[prs] loaded %d → %.3f %.3f %.3f\n",
                    id, cfg.presets[id].a, cfg.presets[id].b, cfg.presets[id].c);
      bt_reply("ok");
      return;
    }

    // ── cprs,<id> — clear preset slot ──
    if (cmd.startsWith("cprs,")) {
      int id = cmd.substring(5).toInt();
      if (id < 0 || id >= PRESET_COUNT) { bt_reply("err:id"); return; }
      cfg.presets[id] = PresetSlot{};
      Cfg::save();
      Serial.printf("[prs] cleared %d\n", id);
      bt_reply("ok");
      return;
    }

    // ── rprs,<id|all> — read preset(s) ──
    if (cmd.startsWith("rprs,")) {
      String arg = cmd.substring(5);
      if (arg == "all") {
        String out = "[";
        for (int i = 0; i < PRESET_COUNT; i++) {
          if (i) out += ",";
          out += preset_to_json(i);
        }
        out += "]";
        bt_reply(out);
      } else {
        bt_reply(preset_to_json(arg.toInt()));
      }
      return;
    }

    // ── sanim,<id>[,<max_br>] — start / stop animation ──
    //    sanim,-1            stop
    //    sanim,2,0.8         start animation 2 at 80% max brightness
    if (cmd.startsWith("sanim,")) {
      int c1 = cmd.indexOf(',');
      int c2 = cmd.indexOf(',', c1 + 1);
      int id  = cmd.substring(c1 + 1, c2 >= 0 ? c2 : (int)cmd.length()).toInt();
      float mb = (c2 >= 0) ? constrain(cmd.substring(c2 + 1).toFloat(), 0.0f, 1.0f)
                           : 1.0f;
      if (id == -1) {
        g_anim_id = -1;
        Serial.println("[anim] stopped");
      } else if (id >= 0 && id < 6) {
        g_anim_play_once = false;
        g_anim_done      = false;
        g_anim_max_br    = mb;
        g_anim_id        = id;
        Serial.printf("[anim] started id=%d max_br=%.2f\n", id, mb);
      } else {
        bt_reply("err:id");
        return;
      }
      bt_reply("ok");
      return;
    }

    // ── ota,<ssid>,<password> — enter OTA mode ──
    if (cmd.startsWith("ota,")) {
      int c1 = cmd.indexOf(',');
      int c2 = cmd.indexOf(',', c1 + 1);
      if (c1 < 0 || c2 < 0) { bt_reply("err:malformed"); return; }
      bt_reply(begin_ota(cmd.substring(c1 + 1, c2), cmd.substring(c2 + 1)));
      return;
    }

    bt_reply("err:unknown");
  }

  static void bt_process() {
    while (SerialBT.available()) {
      char c = (char)SerialBT.read();
      if (c == ';') {
        bt_buf.trim();
        if (bt_buf.length() > 0) {
          Serial.printf("[BT<-] %s\n", bt_buf.c_str());
          handle_command(bt_buf);
          bt_buf = "";
        }
      } else if (bt_buf.length() < BT_BUF_MAX) {
        bt_buf += c;
      }
    }
  }
#endif // CONFIG_BLUETOOTH_ENABLED

// ──
// Setup
// ──

void setup() {
  Serial.begin(115200);

  // ── LittleFS ──
  if (!LittleFS.begin(/*formatOnFail=*/true))
    Serial.println("[fs] mount failed — formatted and retrying");
  if (!Cfg::load()) Cfg::reset();

  // ── PWM (outputs start at 0; smooth task enforces 0 during protection) ──
  const struct { uint8_t pin; uint8_t ch; } pwm_map[] = {
    { CH_A_PIN, CH_A_PWM_CH },
    { CH_B_PIN, CH_B_PWM_CH },
    { CH_C_PIN, CH_C_PWM_CH },
  };
  for (auto &p : pwm_map) {
    pinMode(p.pin, OUTPUT);
    ledcSetup(p.ch, PWM_FREQ, PWM_RES);
    ledcAttachPin(p.pin, p.ch);
    ledcWrite(p.ch, 0);
  }

  // ── Tasks ──
  //  Core 0: smooth brightness (time-critical PWM writes)
  //  Core 1: animation + startup sequencer + loop()
  xTaskCreatePinnedToCore(smoothBrightnessTask,  "smooth",  4096, NULL, 2, &h_smooth, 0);
  xTaskCreatePinnedToCore(animationTask,         "anim",    4096, NULL, 1, &h_anim,   1);
  xTaskCreatePinnedToCore(startupSequencerTask,  "startup", 4096, NULL, 1, NULL,      1);

  // ── Bluetooth ──
#ifdef CONFIG_BLUETOOTH_ENABLED
  SerialBT.begin(BT_DEVICE_NAME);
  Serial.printf("[bt] SPP ready as \"%s\"\n", BT_DEVICE_NAME);
#endif

  // ── Encoder ──
#ifdef CONFIG_ENCODER_ENABLED
  encoder = new RotaryEncoder(ENCODER_CLK_PIN, ENCODER_DT_PIN,
                              RotaryEncoder::LatchMode::TWO03);
  attachInterrupt(digitalPinToInterrupt(ENCODER_CLK_PIN), enc_isr, CHANGE);
  attachInterrupt(digitalPinToInterrupt(ENCODER_DT_PIN),  enc_isr, CHANGE);
  pinMode(ENCODER_SW_PIN, INPUT_PULLUP);
  Serial.println("[enc] ready");
#endif
}

// ──
// Loop
// ──

void loop() {
  // OTA mode takes over the loop entirely once active
  if (g_ota_active) {
    ota_server.handleClient();
    return;
  }

  delay(3);

#ifdef CONFIG_BLUETOOTH_ENABLED
  bt_process();
#endif

#ifdef CONFIG_ENCODER_ENABLED
  enc_update();
#endif
}