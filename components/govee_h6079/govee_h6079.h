#pragma once
// ESPHome external component: local BLE control + monitor for the Govee
// Floor Lamp Pro H6079, including the AES/RC4 session handshake.
// No cloud, no app, no root. Reverse-engineered 2026-12.

#ifdef USE_ESP32

#include <vector>
#include <array>
#include <string>
#include "govee_scenes.h"
#include "esphome/core/component.h"
#include "esphome/core/automation.h"
#include "esphome/components/ble_client/ble_client.h"
#include "esphome/components/esp32_ble_tracker/esp32_ble_tracker.h"

namespace esphome {
namespace govee_h6079 {

namespace espbt = esphome::esp32_ble_tracker;

// GATT: custom service 00010203-0405-0607-0809-0a0b0c0d1910,
// write char ...2b11, notify char ...2b10.
static const uint8_t GV_SVC_UUID[16]   = {0x10,0x19,0x0d,0x0c,0x0b,0x0a,0x09,0x08,0x07,0x06,0x05,0x04,0x03,0x02,0x01,0x00};
static const uint8_t GV_WRITE_UUID[16] = {0x11,0x2b,0x0d,0x0c,0x0b,0x0a,0x09,0x08,0x07,0x06,0x05,0x04,0x03,0x02,0x01,0x00};
static const uint8_t GV_NOTIFY_UUID[16]= {0x10,0x2b,0x0d,0x0c,0x0b,0x0a,0x09,0x08,0x07,0x06,0x05,0x04,0x03,0x02,0x01,0x00};

enum class HsState { IDLE, WAIT_NOTIFY, REQ_SENT, READY };

// A child entity (light/switch/...) implements this to receive decrypted
// frames and to be told when the session is ready.
class GoveeFrameListener {
 public:
  // called for every decrypted inbound frame (20 bytes, [0]=proType [1]=cmd ...)
  virtual void on_frame(const uint8_t *f) {}
  virtual void on_session_ready() {}
};

class GoveeH6079 : public esphome::ble_client::BLEClientNode, public Component {
 public:
  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::AFTER_BLUETOOTH; }

  void gattc_event_handler(esp_gattc_cb_event_t event, esp_gatt_if_t gattc_if,
                           esp_ble_gattc_cb_param_t *param) override;

  // Build a plaintext 20B frame (pro/cmd/payload + XOR), encrypt, and write.
  void send_frame(uint8_t pro, uint8_t cmd, const std::vector<uint8_t> &payload);
  // Send an already-built 20B plaintext frame. want_response uses an acked GATT write
  // (needed for reliable multi-packet uploads); default is write-without-response.
  void send_plain(const uint8_t *plain20, bool want_response = false);
  // Ask the lamp for a state read (proType 0xAA).
  void request(uint8_t cmd, const std::vector<uint8_t> &payload = {}) { this->send_frame(0xAA, cmd, payload); }

  bool session_ready() const { return this->hs_ == HsState::READY; }

  // Count of GATT writes the controller rejected (buffer full) -- useful BLE diagnostic.
  volatile uint32_t write_fail_count_{0};

  // --- Realtime whole-device colour ---
  // The Govee app's "realtime" path (CmdPtReal "ptReal") is NOT a special mic stream:
  // it streams the ordinary colour controller rapidly. The H6079 colour write is
  // SubModeColorV2 = 33 05 15 01 R G B 0 0 0 0 0 <mask_lo> <mask_hi> 0*5 (confirmed in
  // the dumped app code: isSetMode2Color checks bytes 33 05 15). The 14-bit mask picks
  // which segments the colour applies to; 0x3FFF = all 14 at once, in a SINGLE frame.
  // (The earlier 33 05 05 "mic mode" attempt only *entered* mic mode with no valid mic
  // data, so the lamp defaulted to white -- that was the bug behind "stayed white".)
  void emit_all_color_(uint8_t r, uint8_t g, uint8_t b) {
    this->rt_mic_on_ = false; this->rt_hold_on_ = false;  // colour mode exits mic/realtime
    this->send_frame(0x33, 0x05,
        {0x15, 0x01, r, g, b, 0, 0, 0, 0, 0, 0xFF, 0x3F, 0, 0, 0, 0, 0});
  }
  // --- Realtime streaming via the lamp's MIC / DreamView engine (CRACKED 2026-12-20) ---
  // Two steps, verified live: (1) ENTER manual mic mode ONCE -- 33 05 05 01 01 R G B
  // (SubModeMic, manual colour). (2) STREAM colour with the SHORT frame
  // A5 02 83 R G B SUM (proType 0xA5 mic, byte-SUM checksum, exact-length encrypted --
  // NOT a 20-byte XOR frame; that mismatch is why every prior attempt showed white).
  // The lamp holds the streamed colour and transitions smoothly as we stream. Streaming
  // A5 WITHOUT the manual-enter leaves the lamp in auto-colour (white).
  // Mic mode only HOLDS a colour while it is actively fed frames -- stop streaming and
  // the lamp idles back to white. So set_realtime_color runs a small keepalive that
  // re-streams the current target (~14/s): a single call therefore holds, and rapid
  // calls just update the target for live music/ambient streaming.
  bool rt_mic_on_{false};
  bool rt_hold_on_{false};
  uint8_t rt_r_{255}, rt_g_{255}, rt_b_{255};
  void realtime_enter_(uint8_t r, uint8_t g, uint8_t b) {
    this->send_frame(0x33, 0x05, {0x05, 0x01, 0x01, r, g, b});  // SubModeMic manual
    this->rt_mic_on_ = true;
  }
  void rt_hold_tick_() {
    if (!this->rt_hold_on_) return;
    this->send_mic_a5_(this->rt_r_, this->rt_g_, this->rt_b_, false);  // A5 02 83 stream
    this->defer("rth", 70, [this]() { this->rt_hold_tick_(); });       // ~14/s keepalive
  }
  // Set/stream the realtime colour. First call enters mic mode + starts the keepalive
  // after a short settle; later calls just update the target (the keepalive streams it).
  void set_realtime_color(int r, int g, int b) {
    this->rt_r_ = (uint8_t) r; this->rt_g_ = (uint8_t) g; this->rt_b_ = (uint8_t) b;
    if (!this->rt_hold_on_) {
      this->rt_hold_on_ = true;
      this->realtime_enter_(this->rt_r_, this->rt_g_, this->rt_b_);
      this->defer("rth", 220, [this]() { this->rt_hold_tick_(); });    // settle, then stream
    }
  }
  // Begin a realtime session (same as setting the first colour).
  void start_realtime(int r, int g, int b) { this->set_realtime_color(r, g, b); }
  // Leave realtime: stop the keepalive and return the bar to a solid colour (colour mode).
  void stop_realtime(int r, int g, int b) {
    this->rt_hold_on_ = false;
    this->rt_mic_on_ = false;
    this->cancel_defer("rth");
    this->emit_all_color_((uint8_t) r, (uint8_t) g, (uint8_t) b);
  }
  // Set the whole lamp to one RGB via the colour path (no mic mode) -- solid, standalone.
  void set_solid_color(int r, int g, int b) { this->stop_realtime(r, g, b); }
  // Clear realtime/mic state + stop the keepalive. Called by the light's own colour write
  // (GoveeLight::transmit_) so selecting a solid colour / a colour-mode effect exits mic.
  void realtime_clear() {
    this->rt_mic_on_ = false; this->rt_hold_on_ = false;
    this->cancel_defer("rth");
  }
  // --- Light-effect steppers: ONE frame per call, driven by ESPHome's effect
  //     update_interval, so effects start/stop cleanly (no firmware self-scheduling). ---
  int fx_band_{0};
  float fx_hue_{0};
  float fx_phase_{0};
  void effect_rainbow_step();    // whole-bar smooth hue cycle (colour mode)
  void effect_flow_step();       // scrolling multi-band gradient (colour mode)
  void effect_realtime_step();   // smooth hue stream via the mic / DreamView path
  // Direct one-segment colour write (33 05 15 with a single-segment mask), WITHOUT
  // persisting to seg_color_/seg_bri_ -- used by the animation engine so it can paint
  // frames without clobbering the user's saved per-segment state.
  void emit_seg_rgb_(int seg, uint8_t r, uint8_t g, uint8_t b) {
    if (seg < 0 || seg >= SEGMENT_COUNT) return;
    this->rt_mic_on_ = false; this->rt_hold_on_ = false;  // colour mode exits mic/realtime
    uint8_t m0 = (seg < 8) ? (uint8_t)(1 << seg) : 0;
    uint8_t m1 = (seg >= 8) ? (uint8_t)(1 << (seg - 8)) : 0;
    this->send_frame(0x33, 0x05,
        {0x15, 0x01, r, g, b, 0, 0, 0, 0, 0, m0, m1, 0, 0, 0, 0, 0});
  }
  // --- DreamView-like flowing animation (our own, built on the proven 33 05 15 path) ---
  // The lamp's native DreamView animates ON firmware from a single streamed colour; we
  // can't reproduce that engine without the (un-capturable) mic stream, so instead we
  // drive the 14 segments ourselves: a hue gradient that scrolls along the bar. ~6-7 fps
  // (14 frames/tick) which is the measured BLE ceiling -- smooth enough for ambient/flow.
  // One masked colour write: set every segment whose bit is set in `mask` to one RGB,
  // in a SINGLE frame. Lets the animation repaint a whole colour band per BLE frame.
  void emit_mask_rgb_(uint16_t mask, uint8_t r, uint8_t g, uint8_t b) {
    this->rt_mic_on_ = false; this->rt_hold_on_ = false;  // colour mode exits mic/realtime
    this->send_frame(0x33, 0x05,
        {0x15, 0x01, r, g, b, 0, 0, 0, 0, 0,
         (uint8_t)(mask & 0xFF), (uint8_t)((mask >> 8) & 0x3F), 0, 0, 0, 0, 0});
  }
  int dv_left_{0};      // band-steps remaining (one colour band painted per step)
  int dv_gap_{0};       // ms between band writes (paced, never bursts)
  int dv_band_{0};      // which band the next step paints (0..bands-1)
  int dv_bands_{0};     // number of moving colour zones across the bar
  float dv_phase_{0};
  uint32_t dv_t0_{0};
  void dreamview_demo(int seconds, int fps, int bands);
  void dv_tick_();
  // Realtime mic stream primitives: exact-length encrypted write + the A5 02 83 colour
  // frame (byte-sum checksum). Used by the realtime keepalive (rt_hold_tick_).
  void write_raw_enc_(const uint8_t *plain, int len, bool want_response = false);
  void send_mic_a5_(uint8_t r, uint8_t g, uint8_t b, bool pad20);
  // Firmware-side rainbow streaming demo: sweep hue at ~`fps` for `seconds` through the
  // realtime mic path, so smooth whole-bar colour streaming is visible.
  int rt_left_{0};
  int rt_gap_{0};
  float rt_hue_{0};
  uint32_t rt_t0_{0};
  uint32_t rt_fail0_{0};
  int rt_total_{0};
  void realtime_demo(int fps, int seconds);
  void rt_tick_();

  void add_listener(GoveeFrameListener *l) { this->listeners_.push_back(l); }

  // Shared music-mode state: the music write is `33 05 13 <effect> <sensitivity>`, so the
  // effect select and the sensitivity number both need the other's current value.
  uint8_t music_effect_{0};
  uint8_t music_sensitivity_{80};
  // "New music" colour palette, shared across all colour-capable effects. On the H6079 the
  // simple 33 05 13 frame only sets effect+sensitivity; colour / Dynamic-Soft / dazzling are
  // carried by a multi-packet upload (AbsNewMusicEffect.toBytes), proType 0xA3, subcmd
  // {0x41, musicCode}, then activated by 33 05 13 <musicCode> <sensitivity>.
  std::vector<uint32_t> music_colors_{0xFF0000, 0xFF7F00, 0xFFFF00, 0x00FF00,
                                      0x0000FF, 0x00FFFF, 0x8B00FF};  // app default rainbow
  uint32_t music_color_{0xFF0000};
  bool music_rhythm_soft_{false};  // Rhythm(114) subType: false = Dynamic (0), true = Soft (1)
  bool music_dazzling_{true};      // dazzlingSwitch (Rhythm 114, Touching 115)

  // True if this music effect carries a colour palette via the new-music upload.
  static bool music_is_color_(uint8_t e) {
    return e == 114 || e == 115 ||
           e == 133 || e == 132 || e == 131 || e == 116 || e == 81 || e == 79;
  }
  // Send the active music mode: upload the palette param (colour-capable effects), then
  // activate. Per-effect toBytes suffix: 114 Rhythm [subType][dazzle]; 115 Touching [dazzle];
  // OnlyColor (133/132/131/116/81/79) [0 0 0]. Other effects (51, 130) are activate-only.
  void apply_music_() {
    if (this->music_effect_ == 0) return;
    uint8_t e = this->music_effect_;
    if (music_is_color_(e)) {
      std::vector<uint8_t> data;
      data.push_back((uint8_t) this->music_colors_.size());
      for (uint32_t c : this->music_colors_) {
        data.push_back((uint8_t)((c >> 16) & 0xFF));
        data.push_back((uint8_t)((c >> 8) & 0xFF));
        data.push_back((uint8_t)(c & 0xFF));
      }
      if (e == 114) {         // Rhythm: subType + dazzle + 1 trailing zero
        data.push_back(this->music_rhythm_soft_ ? 1 : 0);   // 0=Dynamic, 1=Soft
        data.push_back(this->music_dazzling_ ? 1 : 0);
        data.push_back(0);    // app's toBytes allocates size*3+4; one zero byte past dazzle
      } else if (e == 115) {  // Touching: dazzle
        data.push_back(this->music_dazzling_ ? 1 : 0);
      } else {                // OnlyColor: 3 trailing zero bytes
        data.push_back(0); data.push_back(0); data.push_back(0);
      }
      this->send_multi_(0xA3, std::vector<uint8_t>{0x41, e}, data);
    }
    this->send_frame(0x33, 0x05, {0x13, e, this->music_sensitivity_});  // activate
  }
  // HA-facing. set_music_color sets a single-colour palette; set_music_colors sets the list.
  // Both re-upload+activate so they take effect immediately for the active colour effect.
  void set_music_color(int color) {
    this->music_color_ = ((uint32_t) color) & 0xFFFFFF;
    this->music_colors_ = {this->music_color_};
    this->apply_music_();
  }
  template<typename V> void set_music_rhythm_colors(const V &colors) {
    this->music_colors_.clear();
    for (size_t i = 0; i < colors.size(); i++)
      this->music_colors_.push_back(((uint32_t) colors[i]) & 0xFFFFFF);
    if (this->music_colors_.empty()) this->music_colors_.push_back(0xFF0000);
    this->apply_music_();
  }
  // Rhythm Dynamic (false) vs Soft (true), and the dazzling toggle (Rhythm + Touching).
  void set_music_rhythm_soft(bool soft) { this->music_rhythm_soft_ = soft; this->apply_music_(); }
  void set_music_dazzling(bool on) { this->music_dazzling_ = on; this->apply_music_(); }

  // --- Scene Sound Sync ---
  // When on, selecting a scene also plays an ambient white-noise track chosen by the
  // scene's name (baked into govee_scenes.h as GoveeScene.sound; 0 = none). Scenes with
  // no matching sound stop white noise. When off, scene selection leaves sound untouched.
  bool scene_sound_sync_{false};
  void set_scene_sound_sync(bool on) { this->scene_sound_sync_ = on; }

  // Public timer wrappers so child entities (e.g. GoveeLight's transition flush) can
  // schedule work on the hub's scheduler; Component::set_timeout itself is protected.
  void defer(const char *name, uint32_t ms, std::function<void()> f) {
    this->set_timeout(name, ms, std::move(f));
  }
  void cancel_defer(const char *name) { this->cancel_timeout(name); }

  // --- per-segment color (14 addressable segments) ---
  // Color write: 33 05 15 01 R G B 0*5 <maskLo> <maskHi> 0*5. The mask is LSB-first over
  // the segments (seg0 = bit0). Set one segment, or a whole gradient, from HA via API.
  static constexpr int SEGMENT_COUNT = 14;
  // Per-segment state: the base colour the user picked, and a 0..255 brightness scale.
  // The lamp's segment frame has no brightness byte, so brightness = scaling the RGB.
  // Keeping both lets "dim this segment" preserve its hue, and "recolour" keep its level.
  uint32_t seg_color_[SEGMENT_COUNT] = {0};
  uint8_t  seg_bri_[SEGMENT_COUNT];
  // Emit one segment's colour scaled by its brightness.
  void emit_segment_(int seg) {
    if (seg < 0 || seg >= SEGMENT_COUNT) return;
    uint32_t c = this->seg_color_[seg];
    uint16_t s = this->seg_bri_[seg];
    uint8_t r = (uint8_t)((((c >> 16) & 0xFF) * s) / 255);
    uint8_t g = (uint8_t)((((c >> 8) & 0xFF) * s) / 255);
    uint8_t b = (uint8_t)(((c & 0xFF) * s) / 255);
    uint8_t m0 = (seg < 8) ? (uint8_t)(1 << seg) : 0;
    uint8_t m1 = (seg >= 8) ? (uint8_t)(1 << (seg - 8)) : 0;
    this->send_frame(0x33, 0x05,
        {0x15, 0x01, r, g, b, 0, 0, 0, 0, 0, m0, m1, 0, 0, 0, 0, 0});
  }
  // color is a single packed 0xRRGGBB value (one color, one field).
  void set_segment_color(int seg, int color) {
    if (seg < 0 || seg >= SEGMENT_COUNT) return;
    this->seg_color_[seg] = ((uint32_t) color) & 0xFFFFFF;
    this->emit_segment_(seg);
  }
  // Scale one segment's brightness, 0..100 %. Keeps the segment's current colour.
  void set_segment_brightness(int seg, int pct) {
    if (seg < 0 || seg >= SEGMENT_COUNT) return;
    pct = pct < 0 ? 0 : (pct > 100 ? 100 : pct);
    this->seg_bri_[seg] = (uint8_t)((pct * 255) / 100);
    this->emit_segment_(seg);
  }
  // Paint a gradient: one 0xRRGGBB color per segment (list sized up to SEGMENT_COUNT).
  // Templated so it accepts whatever container the API binds int[] to (FixedVector<long>).
  template<typename V> void set_segment_gradient(const V &colors) {
    size_t n = colors.size();
    if (n > (size_t) SEGMENT_COUNT) n = SEGMENT_COUNT;
    for (size_t i = 0; i < n; i++) this->set_segment_color((int) i, (int) colors[i]);
  }

  // --- 54-segment "sketch" (DIY graffiti) pixel control ---
  // The high-resolution path: 54 addressable pixels (44 bar + 10 base), 324 LEDs. It uploads
  // a run-length-by-color blob over the 0xA3 multi-packet channel, then activates DIY mode.
  static constexpr int PIXEL_COUNT = 54;
  // Paint all pixels from a packed-0xRRGGBB color list (one per pixel, up to PIXEL_COUNT).
  // Pixels past the list length show the base color (off). Templated for the API container.
  template<typename V> void set_pixels(const V &colors) {
    size_t n = colors.size();
    if (n > (size_t) PIXEL_COUNT) n = PIXEL_COUNT;
    // group pixel indices by color (first-seen order), as DiyGraffitiV2 does
    std::vector<uint32_t> cols;
    std::vector<std::vector<uint8_t>> idx;
    for (size_t i = 0; i < n; i++) {
      uint32_t c = ((uint32_t) colors[i]) & 0xFFFFFF;
      size_t k = 0;
      for (; k < cols.size(); k++)
        if (cols[k] == c) break;
      if (k == cols.size()) { cols.push_back(c); idx.emplace_back(); }
      idx[k].push_back((uint8_t) i);
    }
    this->write_graffiti_(cols, idx);
  }

  // Apply one of the baked-in scenes (from govee_scenes.h) by its display name.
  // Data scenes (len>=2) upload their scenceParam over 0xA3/0x0A then activate;
  // built-in scenes (len==0) just send the scene-mode activation by code.
  void set_scene_by_name(const std::string &name) {
    for (size_t i = 0; i < GOVEE_SCENE_COUNT; i++) {
      if (name == GOVEE_SCENES[i].name) { this->apply_scene_(GOVEE_SCENES[i]); return; }
    }
  }

 protected:
  // ---- crypto ----
  void build_frame_(uint8_t pro, uint8_t cmd, const std::vector<uint8_t> &payload, uint8_t out[20]);
  static uint8_t xor_cs_(const uint8_t *f);
  void aes_block_(bool encrypt, const uint8_t key[16], const uint8_t in[16], uint8_t out[16]);
  void rc4_(const uint8_t *key, int keylen, const uint8_t *in, uint8_t *out, int len);
  // 20B frame: first 16B AES-ECB, last 4B RC4 (matches Govee Safe.d/Safe.b).
  void crypt_(bool encrypt, const uint8_t key[16], const uint8_t *in, uint8_t *out, int len);

  void write_encrypted_(const uint8_t *plain20, const uint8_t key[16], bool want_response = false);
  void start_handshake_();
  void handle_notify_(const uint8_t *data, int len);

  // Split a payload across the Govee multi-packet channel and send it. Mirrors
  // MultipleControllerCommV1.makeSendBytesV2(pro, {subcmd}, data): first packet
  // "<pro> 00 01 <total> <subcmd> <14B>", middles "<pro> <order> <17B>", last
  // "<pro> FF <17B>", each XOR-checksummed at [19]. Reused by graffiti (and scenes).
  void send_multi_(uint8_t pro, uint8_t subcmd, const std::vector<uint8_t> &data);
  // Multi-byte-subcmd variant (music "new" format uses subcmd = {0x41, musicCode}).
  void send_multi_(uint8_t pro, const std::vector<uint8_t> &subcmd, const std::vector<uint8_t> &data);
  // Build the DIY graffiti blob from colour->pixel groups and upload+activate it.
  void write_graffiti_(const std::vector<uint32_t> &colors,
                       const std::vector<std::vector<uint8_t>> &idx);
  // Upload (if it carries data) and activate a baked scene.
  void apply_scene_(const GoveeScene &s) {
    // Scene Sound Sync FIRST: the scene upload below is a slow multi-packet burst, and a
    // frame sent right after it tends to get dropped. Sending the lightweight sound frames
    // up front (while the channel is idle) makes them land reliably.
    if (this->scene_sound_sync_) {
      if (s.sound != 0) {
        uint16_t snd = s.sound;
        this->send_frame(0x33, 0x7A, {0x00});  // enable white noise (0 = on)
        this->send_frame(0x33, 0x75, {0x01, (uint8_t)(snd >> 8), (uint8_t)(snd & 0xFF)});
        // Re-send the track after the player has come up: from a cold (off) start the
        // first 0x75 is dropped and the player resumes its previous track, so repeat it.
        this->set_timeout("wn_sync", 450, [this, snd]() {
          this->send_frame(0x33, 0x75, {0x01, (uint8_t)(snd >> 8), (uint8_t)(snd & 0xFF)});
        });
      } else {
        this->send_frame(0x33, 0x7A, {0x01});  // no matching sound -> stop white noise
      }
    }
    if (s.len >= 2) {
      std::vector<uint8_t> val(s.data + 1, s.data + s.len);  // drop leading 0x0a marker
      this->send_multi_(0xA3, 0x0A, val);
    }
    this->send_frame(0x33, 0x05,
        {0x04, (uint8_t)(s.code & 0xFF), (uint8_t)((s.code >> 8) & 0xFF), 0, 0});
  }

  // ---- GATT ----
  uint16_t write_handle_{0};
  uint16_t notify_handle_{0};
  bool mtu_ok_{false};
  bool notify_ok_{false};

  // ---- handshake / session ----
  HsState hs_{HsState::IDLE};
  uint8_t static_key_[16] = {0x4D,0x61,0x6B,0x69,0x6E,0x67,0x4C,0x69,0x66,0x65,0x53,0x6D,0x61,0x72,0x74,0x65}; // "MakingLifeSmarte"
  uint8_t session_key_[16] = {0};
  uint32_t hs_started_{0};
  uint32_t last_poll_{0};

  std::vector<GoveeFrameListener *> listeners_;
};

}  // namespace govee_h6079
}  // namespace esphome

#endif  // USE_ESP32
