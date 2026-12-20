#pragma once
#ifdef USE_ESP32
#include "govee_h6079.h"
#include "esphome/core/component.h"

#ifdef USE_LIGHT
#include "esphome/components/light/light_output.h"
#include "esphome/components/light/light_state.h"
#endif
#ifdef USE_SWITCH
#include "esphome/components/switch/switch.h"
#endif
#ifdef USE_NUMBER
#include "esphome/components/number/number.h"
#endif
#ifdef USE_SELECT
#include "esphome/components/select/select.h"
#endif
#ifdef USE_TEXT_SENSOR
#include "esphome/components/text_sensor/text_sensor.h"
#endif
#ifdef USE_BINARY_SENSOR
#include "esphome/components/binary_sensor/binary_sensor.h"
#endif

namespace esphome {
namespace govee_h6079 {

class GoveeChild {
 public:
  void set_hub(GoveeH6079 *hub) { this->hub_ = hub; }
 protected:
  GoveeH6079 *hub_{nullptr};
};

#ifdef USE_LIGHT
// RGB + brightness + color-temperature light mapped to the lamp's main channel.
class GoveeLight : public light::LightOutput, public GoveeChild, public GoveeFrameListener {
 public:
  light::LightTraits get_traits() override {
    auto t = light::LightTraits();
    t.set_supported_color_modes({light::ColorMode::RGB, light::ColorMode::COLOR_TEMPERATURE});
    t.set_min_mireds(111.0f);  // ~9000 K
    t.set_max_mireds(500.0f);  // ~2000 K
    return t;
  }
  void setup_state(light::LightState *state) override { this->state_ = state; }
  void write_state(light::LightState *state) override;
  void on_frame(const uint8_t *f) override;
 protected:
  // Build + send the power/brightness/colour frames for one set of values.
  void transmit_(const light::LightColorValues &cv);
  light::LightState *state_{nullptr};
  uint32_t last_tx_ms_{0};  // throttle BLE writes during software transitions
  bool on_was_{false};      // last power state we sent (avoid re-sending 0x01 mid-fade)
};
#endif

#ifdef USE_SWITCH
// One switch per on/off feature. `feature_`:
//  0 master 1 white_noise 2 bt_speaker 3 dnd 4 pairing 5 blink 6 base_light 7 main_light
class GoveeSwitch : public switch_::Switch, public Component, public GoveeChild, public GoveeFrameListener {
 public:
  void set_feature(uint8_t f) { this->feature_ = f; }
  void dump_config() override {}
  void on_frame(const uint8_t *f) override;
 protected:
  void write_state(bool state) override;
  uint8_t feature_{0};
};
#endif

#ifdef USE_NUMBER
// kind_: 0 = white-noise volume (0..100), 1 = sleep/delay-off timer (minutes, 0=cancel).
class GoveeNumber : public number::Number, public Component, public GoveeChild, public GoveeFrameListener {
 public:
  void set_kind(uint8_t k) { this->kind_ = k; }
  void dump_config() override {}
  void on_frame(const uint8_t *f) override;
 protected:
  void control(float value) override;
  uint8_t kind_{0};
};
#endif

#ifdef USE_SELECT
// mode_: 0 = scene (33 05 04 cHi cLo), 1 = white-noise track (33 75 01 cHi cLo).
// options/codes are parallel vectors provided from YAML.
class GoveeSelect : public select::Select, public Component, public GoveeChild, public GoveeFrameListener {
 public:
  void set_mode(uint8_t m) { this->mode_ = m; }
  void set_codes(const std::vector<uint16_t> &c) { this->codes_ = c; }
  void dump_config() override {}
  void on_frame(const uint8_t *f) override;
 protected:
  void control(const std::string &value) override;
  uint8_t mode_{0};
  std::vector<uint16_t> codes_;
  uint16_t last_code_{0xFFFF};
};
#endif

#ifdef USE_TEXT_SENSOR
// kind_ 0 = lamp mode (from 0x05); 1 = white-noise player code (from 0x71);
//       2 = connected classic-BT device name (from the 0xAC / cmd-6 multi-packet read).
class GoveeStateText : public text_sensor::TextSensor, public Component, public GoveeChild, public GoveeFrameListener {
 public:
  void set_kind(uint8_t k) { this->kind_ = k; }
  void dump_config() override {}
  void on_frame(const uint8_t *f) override;
 protected:
  void bt_name_frame_(const uint8_t *f);   // 0xAC multi-packet reassembly (kind 2)
  void bt_name_finish_();
  uint8_t kind_{0};
  // reassembly state for the 0xAC multi-packet BT-name read
  std::vector<uint8_t> acc_;
  int total_pkgs_{0};
  int end_len_{0};
  int back_pos_{0};
  bool active_{false};
};
#endif

#ifdef USE_BINARY_SENSOR
// Read-only diagnostic bits from the classic-BT status report (EE 30 02 ...):
//  kind_ 0 = a phone is connected (f[4]), 1 = pair status (f[5]).
class GoveeBinarySensor : public binary_sensor::BinarySensor,
                          public Component,
                          public GoveeChild,
                          public GoveeFrameListener {
 public:
  void set_kind(uint8_t k) { this->kind_ = k; }
  void dump_config() override {}
  void on_frame(const uint8_t *f) override;
 protected:
  uint8_t kind_{0};
};
#endif

}  // namespace govee_h6079
}  // namespace esphome
#endif  // USE_ESP32
