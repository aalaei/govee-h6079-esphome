#ifdef USE_ESP32
#include "govee_entities.h"
#include "esphome/core/log.h"
#include <cmath>
#include <algorithm>

namespace esphome {
namespace govee_h6079 {

static const char *const TAG = "govee_h6079.entity";

static void kelvin_to_rgb(int k, uint8_t &r, uint8_t &g, uint8_t &b) {
  // Tanner Helland approximation.
  float t = k / 100.0f, rr, gg, bb;
  rr = t <= 66 ? 255 : 329.698727446f * powf(t - 60, -0.1332047592f);
  gg = t <= 66 ? 99.4708025861f * logf(t) - 161.1195681661f
               : 288.1221695283f * powf(t - 60, -0.0755148492f);
  bb = t >= 66 ? 255 : (t <= 19 ? 0 : 138.5177312231f * logf(t - 10) - 305.0447927307f);
  r = (uint8_t) std::max(0.0f, std::min(255.0f, rr));
  g = (uint8_t) std::max(0.0f, std::min(255.0f, gg));
  b = (uint8_t) std::max(0.0f, std::min(255.0f, bb));
}

#ifdef USE_LIGHT
// Minimum gap between BLE colour/brightness writes while a transition is running.
// ESPHome calls write_state() every loop during a fade; at ~120 ms we get ~8 smooth
// steps/second without flooding the encrypted BLE link.
static const uint32_t GOVEE_LIGHT_MIN_MS = 120;

void GoveeLight::transmit_(const light::LightColorValues &cv) {
  // Writing a solid colour/brightness exits any realtime/mic streaming (stops its keepalive)
  // so leaving a realtime effect or setting a plain colour cleanly returns to colour mode.
  this->hub_->realtime_clear();
  float br = cv.get_brightness();
  int lvl = (int) lroundf(br * 100.0f);
  lvl = std::max(1, std::min(100, lvl));
  this->hub_->send_frame(0x33, 0x04, {(uint8_t) lvl});

  if (cv.get_color_mode() == light::ColorMode::COLOR_TEMPERATURE) {
    float mireds = cv.get_color_temperature();
    int k = mireds > 0 ? (int) (1000000.0f / mireds) : 4000;
    uint8_t r, g, b;
    kelvin_to_rgb(k, r, g, b);
    // [0x15, 0x01, R,G,B, kHi,kLo, R2,G2,B2, segMask = all 14 segments (FF 3F), 0*5]
    this->hub_->send_frame(0x33, 0x05,
        {0x15, 0x01, r, g, b, (uint8_t)(k >> 8), (uint8_t)(k & 0xff), r, g, b,
         0xFF, 0x3F, 0, 0, 0, 0, 0});
  } else {
    uint8_t r = (uint8_t)(cv.get_red() * 255);
    uint8_t g = (uint8_t)(cv.get_green() * 255);
    uint8_t b = (uint8_t)(cv.get_blue() * 255);
    // [0x15, 0x01, R,G,B, 0,0,0,0,0, segMask = all 14 segments (FF 3F), 0*5]
    this->hub_->send_frame(0x33, 0x05,
        {0x15, 0x01, r, g, b, 0, 0, 0, 0, 0, 0xFF, 0x3F, 0, 0, 0, 0, 0});
  }
}

void GoveeLight::write_state(light::LightState *state) {
  auto cv = state->current_values;
  if (!cv.is_on()) {
    this->hub_->send_frame(0x33, 0x01, {0x00});
    this->on_was_ = false;
    this->hub_->cancel_defer("govlight");
    return;
  }
  // Power-on once per off->on edge, not on every fade step.
  if (!this->on_was_) { this->hub_->send_frame(0x33, 0x01, {0x01}); this->on_was_ = true; }

  const uint32_t now = millis();
  if (now - this->last_tx_ms_ >= GOVEE_LIGHT_MIN_MS) {
    this->transmit_(cv);
    this->last_tx_ms_ = now;
  } else {
    // A step arrived during the cooldown. Schedule a single trailing flush that
    // re-reads the latest values, so the settled end-of-transition value lands.
    this->hub_->defer("govlight", GOVEE_LIGHT_MIN_MS, [this]() {
      if (this->state_ == nullptr) return;
      auto cv2 = this->state_->current_values;
      if (!cv2.is_on()) return;
      this->transmit_(cv2);
      this->last_tx_ms_ = millis();
    });
  }
}

void GoveeLight::on_frame(const uint8_t *f) {
  // Reflect the lamp's real state into the entity WITHOUT re-driving the output.
  // set_external_state() updates current/remote values + publishes to HA, and it
  // refuses when a user command is in flight, so there is no write-back loop.
  // (BLE events are dispatched from esp32_ble::loop() on the main thread, so this
  // is safe to call here.)
  if (this->state_ == nullptr) return;
  // While a lambda light effect is running, the effect drives the output; a lamp readback
  // must NOT be reflected, because set_external_state() calls stop_effect_() unconditionally
  // (light_state.cpp) and would kill the effect ~one readback after it starts.
  if (this->state_->get_current_effect_index() != 0) return;
  if (f[0] != 0xAA && f[0] != 0xEE) return;
  light::LightColorValues v = this->state_->remote_values;
  bool changed = false;
  switch (f[1]) {
    case 0x01:  // power on/off
      v.set_state(f[2] != 0);
      changed = true;
      break;
    case 0x04: {  // brightness 1..100
      int lvl = f[2];
      lvl = std::max(1, std::min(100, lvl));
      v.set_brightness(lvl / 100.0f);
      changed = true;
      break;
    }
    case 0x05:  // mode report. 0x15 = color/CT. In color-temperature mode the lamp
                // reports kelvin big-endian at f[4..5]; it does NOT echo RGB (those
                // bytes stay 00), so an RGB color changed elsewhere cannot be read
                // back — the entity keeps the last RGB we set.
      if (f[2] == 0x15) {
        int k = (f[4] << 8) | f[5];
        if (k > 0) {
          v.set_color_mode(light::ColorMode::COLOR_TEMPERATURE);
          v.set_color_temperature(1000000.0f / k);  // mireds
          changed = true;
        }
      }
      break;
    default:
      break;
  }
  if (changed) this->state_->set_external_state(v);
}
#endif

#ifdef USE_SWITCH
void GoveeSwitch::write_state(bool state) {
  uint8_t on = state ? 1 : 0;
  switch (this->feature_) {
    case 0: this->hub_->send_frame(0x33, 0x01, {on}); break;                 // master
    case 1: this->hub_->send_frame(0x33, 0x7A, {(uint8_t)(state ? 0 : 1)}); break;  // white noise (inverted)
    case 2: this->hub_->send_frame(0x33, 0x30, {0x06, on}); break;           // bt speaker
    case 3: this->hub_->send_frame(0x33, 0x30, {0x05, on}); break;           // do-not-disturb
    case 4: this->hub_->send_frame(0x33, 0x30, {0x02, on}); break;           // enter pairing
    case 5: this->hub_->send_frame(0x33, 0x30, {0x04, on}); break;           // pairing light-blink
    case 6: this->hub_->send_frame(0x33, 0x30, {0x01, on}); break;           // base light
    case 7: this->hub_->send_frame(0x33, 0x30, {0x00, on}); break;           // main light line
    default: break;
  }
  this->publish_state(state);
}

void GoveeSwitch::on_frame(const uint8_t *f) {
  // Reliable classic-BT state from the polled 0xAC/cmd-6 read (first packet, subcmd 1):
  // connected flag = first data byte (f[7]). The lamp never answers a 0x30 read and only
  // pushes 0x30 on change, so this is our only steady source. A connected device means the
  // speaker is on -> drive the switch ON; don't force OFF here (keeps the "enable to pair"
  // flow and "speaker on but idle" case intact; OFF still comes from the 0x30 push).
  if (this->feature_ == 2 && f[0] == 0xAC && f[1] == 0x00 && f[5] == 0x06 && f[6] == 0x01) {
    if (f[7] == 0x01) this->publish_state(true);
    return;
  }
  if (f[0] != 0xAA && f[0] != 0xEE) return;
  if (this->feature_ == 1 && f[1] == 0x7A) {
    this->publish_state(f[2] == 0);  // 0 = ON (inverted)
    return;
  }
  if (this->feature_ == 0 && f[1] == 0x01) {
    this->publish_state(f[2] != 0);
    return;
  }
  // 0x30 sub-switch REPORT (push only; the WRITE layout `33 30 <type> <on>` differs).
  // f[2] selects the report FORMAT:
  //   f[2]==1  light sub-switch:  EE 30 01 <subId> <on>
  //   f[2]==2  classic-BT status: EE 30 02 <speakerOn> <connected> <pairStatus>
  if (f[1] == 0x30) {
    if (f[2] == 0x02) {                                   // classic BT (speaker)
      if (this->feature_ == 2) this->publish_state(f[3] == 1);
      return;
    }
    if (f[2] == 0x01) {                                   // light sub-switches
      // feature -> subId (Constant type): base=1, main=0, dnd=5, pairing=2, blink=4
      static const int8_t SUBID[8] = {-1, -1, -1, 0x05, 0x02, 0x04, 0x01, 0x00};
      if (this->feature_ >= 3 && this->feature_ < 8 && SUBID[this->feature_] >= 0 &&
          f[3] == (uint8_t) SUBID[this->feature_])
        this->publish_state(f[4] != 0);
      return;
    }
  }
}
#endif

#ifdef USE_NUMBER
void GoveeNumber::control(float value) {
  if (this->kind_ == 1) {
    // sleep / delay-off timer: 33 0B <enable> <hours> <mins>
    int mins = std::max(0, (int) lroundf(value));
    uint8_t en = mins > 0 ? 1 : 0;
    this->hub_->send_frame(0x33, 0x0B, {en, (uint8_t)(mins / 60), (uint8_t)(mins % 60)});
    this->publish_state(mins);
  } else if (this->kind_ == 2) {
    // music sensitivity 0-99: re-send the current music effect with the new sensitivity
    // (33 05 13 <effect> <sensitivity>). No-op if no music effect is active.
    int v = std::max(0, std::min(99, (int) lroundf(value)));
    this->hub_->music_sensitivity_ = (uint8_t) v;
    this->hub_->apply_music_();  // re-send with new sensitivity (incl. colour mode)
    this->publish_state(v);
  } else {
    int v = std::max(0, std::min(100, (int) lroundf(value)));
    this->hub_->send_frame(0x33, 0x79, {(uint8_t) v});
    this->publish_state(v);
  }
}
void GoveeNumber::on_frame(const uint8_t *f) {
  if (this->kind_ == 0 && f[1] == 0x79 && (f[0] == 0xAA || f[0] == 0xEE)) this->publish_state(f[2]);
  // music sensitivity read-back: AA/EE 05 13 <effect> <sensitivity>
  if (this->kind_ == 2 && (f[0] == 0xAA || f[0] == 0xEE) && f[1] == 0x05 && f[2] == 0x13) {
    this->hub_->music_sensitivity_ = f[4];
    this->publish_state(f[4]);
  }
}
#endif

#ifdef USE_SELECT
void GoveeSelect::control(const std::string &value) {
  const auto &opts = this->traits.get_options();
  for (size_t i = 0; i < opts.size() && i < this->codes_.size(); i++) {
    if (opts[i] == value) {
      uint16_t c = this->codes_[i];
      if (this->mode_ == 0) {
        this->hub_->send_frame(0x33, 0x05, {0x04, (uint8_t)(c >> 8), (uint8_t)(c & 0xff), 0x00, 0x00});
      } else if (this->mode_ == 2) {
        // music effect: 33 05 13 <effect> <sensitivity>. Remember the effect so the
        // sensitivity number can re-send it.
        this->hub_->music_effect_ = (uint8_t) c;
        this->hub_->apply_music_();  // 33 05 13 <effect> <sensitivity> <colourMode> [R G B]
        this->last_code_ = c;
      } else {
        // white-noise track: ensure the feature is enabled, then play the track
        // (33 75 01 <codeHi> <codeLo>). 7A-on alone is silent without a loaded track.
        this->hub_->send_frame(0x33, 0x7A, {0x00});
        this->hub_->send_frame(0x33, 0x75, {0x01, (uint8_t)(c >> 8), (uint8_t)(c & 0xff)});
        this->last_code_ = c;
      }
      this->publish_state(value);
      return;
    }
  }
}
// Sync the select from the lamp: when the white-noise track changes (e.g. from the
// Govee app), 0x71 reports the playing code -> reflect it as the selected option.
void GoveeSelect::on_frame(const uint8_t *f) {
  if (f[0] != 0xAA && f[0] != 0xEE) return;
  uint16_t code;
  if (this->mode_ == 1) {                               // white-noise select: 0x71 player state
    if (f[1] != 0x71 || f[2] != 0x01) return;           // f[2]==2 = stopped; keep last option
    code = (f[4] << 8) | f[5];
  } else if (this->mode_ == 2) {                        // music select: AA/EE 05 13 <effect>
    if (f[1] != 0x05 || f[2] != 0x13) return;
    code = f[3];
    this->hub_->music_effect_ = (uint8_t) code;
  } else {
    return;                                             // scene select: no reliable read yet
  }
  const auto &opts = this->traits.get_options();
  if (code == this->last_code_) return;                 // already reflected
  for (size_t i = 0; i < opts.size() && i < this->codes_.size(); i++) {
    if (this->codes_[i] == code) {
      this->last_code_ = code;
      this->publish_state(opts[i]);
      return;
    }
  }
}
#endif

#ifdef USE_TEXT_SENSOR
void GoveeStateText::on_frame(const uint8_t *f) {
  // kind 2: connected BT device name arrives on proType 0xAC (multi-packet).
  if (this->kind_ == 2) { this->bt_name_frame_(f); return; }

  if (f[0] != 0xAA && f[0] != 0xEE) return;
  char buf[48];

  // kind 1: white-noise player code. 0x71 = OnlineMusicPlayerStateController.
  //   stopped -> f[2]==2;  playing -> f[2]==1, voiceType f[3], code (f[4]<<8|f[5]).
  if (this->kind_ == 1) {
    if (f[1] != 0x71) return;
    if (f[2] == 0x01) {
      int code = (f[4] << 8) | f[5];
      snprintf(buf, sizeof(buf), "playing code=%d (vt=%d)", code, f[3]);
    } else {
      snprintf(buf, sizeof(buf), "stopped");
    }
    this->publish_state(buf);
    return;
  }

  // kind 3: raw music effect code, from AA/EE 05 13 <effect> <sensitivity>. (Confirmed the
  // readback carries only effect+sensitivity; variant/color live in a separate write.)
  if (this->kind_ == 3) {
    if (f[1] != 0x05 || f[2] != 0x13) return;
    snprintf(buf, sizeof(buf), "effect=%d  sens=%d", f[3], f[4]);
    this->publish_state(buf);
    return;
  }

  // kind 0: lamp mode, from 0x05.
  if (f[1] != 0x05) return;
  if (f[2] == 0x15) {
    int k = (f[4] << 8) | f[5];
    if (k > 0)
      snprintf(buf, sizeof(buf), "white %d K", k);
    else
      snprintf(buf, sizeof(buf), "color (RGB)");
  } else if (f[2] == 0x04) {
    snprintf(buf, sizeof(buf), "scene %02x%02x", f[3], f[4]);
  } else if (f[2] == 0x13) {
    snprintf(buf, sizeof(buf), "music/mic");
  } else if (f[2] == 0x0A) {
    snprintf(buf, sizeof(buf), "DIY");
  } else {
    snprintf(buf, sizeof(buf), "mode 0x%02x", f[2]);
  }
  this->publish_state(buf);
}

// Reassemble the 0xAC / cmd-6 multi-packet reply (Controller4ReadBluetoothName).
//   first pkt: [0]=AC [1]=00 [2..3]=totalPkgs(LE) [4]=endLen [5]=06 [6]=sub(00) [7..18]=12 data
//   middle:    [0]=AC [1]=order(1..)            [2..18]=17 data
//   last:      [0]=AC [1]=FF                     [2..2+endLen]=endLen data
// single-packet case (totalPkgs==1): first pkt carries endLen data from [7], done.
void GoveeStateText::bt_name_frame_(const uint8_t *f) {
  if (f[0] != 0xAC) return;
  uint8_t order = f[1];

  if (order == 0x00 && f[5] == 0x06 && f[6] == 0x01) {   // first packet (subcmd 1 = structured)
    this->acc_.clear();
    this->total_pkgs_ = f[2] | (f[3] << 8);
    this->end_len_ = f[4];
    this->back_pos_ = 1;
    if (this->total_pkgs_ <= 1) {
      for (int i = 0; i < this->end_len_ && i < 12; i++) this->acc_.push_back(f[7 + i]);
      this->active_ = false;
      this->bt_name_finish_();
    } else {
      for (int i = 0; i < 12; i++) this->acc_.push_back(f[7 + i]);
      this->active_ = true;
    }
    return;
  }

  if (!this->active_) return;

  if (order == 0xFF) {                                   // last packet
    if (this->back_pos_ == this->total_pkgs_ - 1) {
      for (int i = 0; i < this->end_len_; i++) this->acc_.push_back(f[2 + i]);
      this->bt_name_finish_();
    }
    this->active_ = false;
    return;
  }

  if (order == this->back_pos_) {                        // middle packet
    for (int i = 0; i < 17; i++) this->acc_.push_back(f[2 + i]);
    this->back_pos_++;
  } else {
    this->active_ = false;                               // out-of-order: abort
  }
}

void GoveeStateText::bt_name_finish_() {
  // acc = [0]=isConnected [1]=connLen <connName> [.]=devLen <devName>
  if (this->acc_.size() < 2) { this->publish_state("—"); return; }
  bool connected = this->acc_[0] == 1;
  int conn_len = this->acc_[1];
  std::string name;
  if (conn_len > 0 && (size_t)(2 + conn_len) <= this->acc_.size())
    name.assign((const char *) &this->acc_[2], conn_len);
  if (connected && !name.empty())
    this->publish_state(name);
  else
    this->publish_state("—");
}
#endif

#ifdef USE_BINARY_SENSOR
void GoveeBinarySensor::on_frame(const uint8_t *f) {
  // Reliable "connected" from the polled 0xAC/cmd-6 read (first packet, subcmd 1):
  // connected = first data byte (f[7]). Publish both states — this is the connected truth.
  if (this->kind_ == 0 && f[0] == 0xAC && f[1] == 0x00 && f[5] == 0x06 && f[6] == 0x01) {
    this->publish_state(f[7] == 0x01);
    return;
  }
  // classic-BT status PUSH report: EE 30 02 <speakerOn> <connected> <pairStatus>
  if ((f[0] != 0xAA && f[0] != 0xEE) || f[1] != 0x30 || f[2] != 0x02) return;
  if (this->kind_ == 0)
    this->publish_state(f[4] != 0);  // phone connected
  else
    this->publish_state(f[5] != 0);  // pair status
}
#endif

}  // namespace govee_h6079
}  // namespace esphome
#endif  // USE_ESP32
