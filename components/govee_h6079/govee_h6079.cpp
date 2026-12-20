#ifdef USE_ESP32
#include "govee_h6079.h"
#include "esphome/core/log.h"
#include "esphome/core/helpers.h"
#include "mbedtls/aes.h"
#include <cstring>

namespace esphome {
namespace govee_h6079 {

static const char *const TAG = "govee_h6079";

// ---------------- crypto ----------------
uint8_t GoveeH6079::xor_cs_(const uint8_t *f) {
  uint8_t x = 0;
  for (int i = 0; i < 19; i++) x ^= f[i];
  return x;
}

void GoveeH6079::build_frame_(uint8_t pro, uint8_t cmd, const std::vector<uint8_t> &payload, uint8_t out[20]) {
  memset(out, 0, 20);
  out[0] = pro;
  out[1] = cmd;
  for (size_t i = 0; i < payload.size() && i < 17; i++) out[2 + i] = payload[i];
  out[19] = xor_cs_(out);
}

void GoveeH6079::aes_block_(bool encrypt, const uint8_t key[16], const uint8_t in[16], uint8_t out[16]) {
  mbedtls_aes_context ctx;
  mbedtls_aes_init(&ctx);
  if (encrypt) {
    mbedtls_aes_setkey_enc(&ctx, key, 128);
    mbedtls_aes_crypt_ecb(&ctx, MBEDTLS_AES_ENCRYPT, in, out);
  } else {
    mbedtls_aes_setkey_dec(&ctx, key, 128);
    mbedtls_aes_crypt_ecb(&ctx, MBEDTLS_AES_DECRYPT, in, out);
  }
  mbedtls_aes_free(&ctx);
}

// Standard RC4 (KSA + PRGA), symmetric — matches Govee Safe.f()/g().
void GoveeH6079::rc4_(const uint8_t *key, int keylen, const uint8_t *in, uint8_t *out, int len) {
  uint8_t s[256];
  for (int i = 0; i < 256; i++) s[i] = (uint8_t) i;
  int j = 0;
  for (int i = 0; i < 256; i++) {
    j = (j + s[i] + key[i % keylen]) & 0xff;
    uint8_t t = s[i]; s[i] = s[j]; s[j] = t;
  }
  int i = 0; j = 0;
  for (int n = 0; n < len; n++) {
    i = (i + 1) & 0xff;
    j = (j + s[i]) & 0xff;
    uint8_t t = s[i]; s[i] = s[j]; s[j] = t;
    out[n] = s[(s[i] + s[j]) & 0xff] ^ in[n];
  }
}

// data length is a multiple-of-16 part (AES-ECB) + remainder (RC4). For our 20B
// frames: block 0..15 AES, bytes 16..19 RC4.
void GoveeH6079::crypt_(bool encrypt, const uint8_t key[16], const uint8_t *in, uint8_t *out, int len) {
  int full = len / 16, rem = len % 16, off = 0;
  for (int b = 0; b < full; b++) { aes_block_(encrypt, key, in + off, out + off); off += 16; }
  if (rem > 0) rc4_(key, 16, in + off, out + off, rem);
}

// ---------------- GATT plumbing ----------------
void GoveeH6079::setup() {
  ESP_LOGCONFIG(TAG, "Govee H6079 hub set up");
  for (int i = 0; i < SEGMENT_COUNT; i++) this->seg_bri_[i] = 255;  // segments start full
}

void GoveeH6079::loop() {
  // handshake watchdog: if we never get a session key, retry on next connect.
  if (this->hs_ == HsState::REQ_SENT && millis() - this->hs_started_ > 6000) {
    ESP_LOGW(TAG, "handshake timed out, will retry on reconnect");
    this->hs_ = HsState::IDLE;
  }
  // Poll every 6 s. This doubles as a keepalive: the lamp drops an idle link after
  // ~10 s (reason 0x13), so activity must stay inside that window or reads only land
  // briefly after each reconnect. 6 s keeps the connection up and state near-real-time.
  if (this->hs_ == HsState::READY && millis() - this->last_poll_ > 6000) {
    this->last_poll_ = millis();
    this->request(0x01);        // power on/off
    this->request(0x04);        // brightness
    this->request(0x05);        // mode/color
    this->request(0x7A);        // white-noise switch
    this->request(0x79);        // white-noise volume
    this->request(0x71);        // white-noise player state (track code)
    this->send_frame(0xAC, 0x06, {0x01});  // classic-BT status + connected-device name (subcmd 1 = structured reply)
  }
}

void GoveeH6079::dump_config() {
  ESP_LOGCONFIG(TAG, "Govee H6079 (local BLE, encrypted session)");
}

void GoveeH6079::write_encrypted_(const uint8_t *plain20, const uint8_t key[16], bool want_response) {
  uint8_t ct[20];
  this->crypt_(true, key, plain20, ct, 20);
  auto status = esp_ble_gattc_write_char(
      this->parent()->get_gattc_if(), this->parent()->get_conn_id(), this->write_handle_, 20, ct,
      want_response ? ESP_GATT_WRITE_TYPE_RSP : ESP_GATT_WRITE_TYPE_NO_RSP, ESP_GATT_AUTH_REQ_NONE);
  if (status) { ESP_LOGW(TAG, "write_char failed, status=%d", status); this->write_fail_count_++; }
}

void GoveeH6079::realtime_demo(int fps, int seconds) {
  if (this->hs_ != HsState::READY) { ESP_LOGW(TAG, "rt: session not ready"); return; }
  if (fps < 1) fps = 1;
  if (fps > 60) fps = 60;
  this->rt_gap_ = 1000 / fps;
  this->rt_total_ = fps * seconds;
  this->rt_left_ = this->rt_total_;
  this->rt_hue_ = 0;
  this->rt_t0_ = millis();
  this->rt_fail0_ = this->write_fail_count_;
  ESP_LOGI(TAG, "RT demo: %d frames @ %d fps (gap=%d ms)", this->rt_total_, fps, this->rt_gap_);
  // Enter mic mode first (SubModeMic), then start streaming after a short settle.
  this->start_realtime(255, 0, 0);
  this->defer("rt", 300, [this]() { this->rt_tick_(); });
}

void GoveeH6079::rt_tick_() {
  if (this->rt_left_ <= 0) {
    uint32_t dt = millis() - this->rt_t0_;
    uint32_t fails = this->write_fail_count_ - this->rt_fail0_;
    uint32_t okc = (uint32_t) this->rt_total_ - fails;
    ESP_LOGI(TAG, "RT demo done: %d frames in %u ms | delivered=%u dropped=%u | %.1f fps",
             this->rt_total_, dt, okc, fails, dt > 0 ? okc * 1000.0f / dt : 0);
    return;
  }
  // HSV->RGB at full S/V, hue stepping around the wheel.
  float h = this->rt_hue_;
  float c = 1.0f, x = c * (1 - fabsf(fmodf(h / 60.0f, 2.0f) - 1));
  float r = 0, g = 0, b = 0;
  if (h < 60) { r = c; g = x; }
  else if (h < 120) { r = x; g = c; }
  else if (h < 180) { g = c; b = x; }
  else if (h < 240) { g = x; b = c; }
  else if (h < 300) { r = x; b = c; }
  else { r = c; b = x; }
  this->set_realtime_color((int)(r * 255), (int)(g * 255), (int)(b * 255));
  this->rt_hue_ += 6;
  if (this->rt_hue_ >= 360) this->rt_hue_ -= 360;
  this->rt_left_--;
  this->defer("rt", this->rt_gap_, [this]() { this->rt_tick_(); });
}

// Small HSV->RGB helper (h in [0,360), s=v=1), writing 0..255 into r,g,b.
static void hsv255(float h, uint8_t &r, uint8_t &g, uint8_t &b) {
  while (h >= 360) h -= 360;
  while (h < 0) h += 360;
  float c = 1.0f, x = c * (1 - fabsf(fmodf(h / 60.0f, 2.0f) - 1));
  float rf = 0, gf = 0, bf = 0;
  if (h < 60) { rf = c; gf = x; }
  else if (h < 120) { rf = x; gf = c; }
  else if (h < 180) { gf = c; bf = x; }
  else if (h < 240) { gf = x; bf = c; }
  else if (h < 300) { rf = x; bf = c; }
  else { rf = c; bf = x; }
  r = (uint8_t)(rf * 255); g = (uint8_t)(gf * 255); b = (uint8_t)(bf * 255);
}

void GoveeH6079::dreamview_demo(int seconds, int fps, int bands) {
  if (this->hs_ != HsState::READY) { ESP_LOGW(TAG, "dv: session not ready"); return; }
  if (fps < 1) fps = 1;
  if (fps > 15) fps = 15;             // full-bar refreshes/sec
  if (bands < 1) bands = 1;           // number of moving colour zones
  if (bands > SEGMENT_COUNT) bands = SEGMENT_COUNT;
  // Frames per refresh = bands (NOT 14). Pace each band write; keep total under the
  // ~70 clean-frames/s BLE ceiling. gap = 1000/(fps*bands), floored at ~14ms.
  int perSec = fps * bands;
  this->dv_gap_ = 1000 / perSec;
  if (this->dv_gap_ < 14) this->dv_gap_ = 14;   // ~70 frames/s hard floor
  this->dv_left_ = fps * seconds * bands;       // total band-steps
  this->dv_bands_ = bands;
  this->dv_phase_ = 0;
  this->dv_band_ = 0;
  this->dv_t0_ = millis();
  ESP_LOGI(TAG, "DreamView anim: %d bands @ %d fps, gap=%d ms (%d frames/s)",
           bands, fps, this->dv_gap_, perSec);
  this->dv_tick_();
}

void GoveeH6079::dv_tick_() {
  if (this->dv_left_ <= 0) {
    ESP_LOGI(TAG, "DreamView anim done (%u ms)", millis() - this->dv_t0_);
    return;
  }
  // Paint ONE colour band this step: all segments in the band share a hue, sent in a
  // single masked frame. Full rainbow spread across `bands`, scrolling by dv_phase_.
  int bands = this->dv_bands_;
  int b = this->dv_band_;
  int seg_lo = (b * SEGMENT_COUNT) / bands;
  int seg_hi = ((b + 1) * SEGMENT_COUNT) / bands;   // exclusive
  uint16_t mask = 0;
  for (int s = seg_lo; s < seg_hi; s++) mask |= (uint16_t)(1 << s);
  uint8_t r, g, b8;
  hsv255(this->dv_phase_ + (float) b * (360.0f / bands), r, g, b8);
  this->emit_mask_rgb_(mask, r, g, b8);
  this->dv_band_++;
  if (this->dv_band_ >= bands) {
    this->dv_band_ = 0;
    this->dv_phase_ += 18;             // scroll speed (deg per full pass)
    if (this->dv_phase_ >= 360) this->dv_phase_ -= 360;
  }
  this->dv_left_--;
  this->defer("dv", this->dv_gap_, [this]() { this->dv_tick_(); });
}

// --- Light-effect steppers (one frame per call; ESPHome's effect loop paces them) ---
void GoveeH6079::effect_rainbow_step() {
  if (this->hs_ != HsState::READY) return;
  uint8_t r, g, b;
  hsv255(this->fx_hue_, r, g, b);
  this->emit_all_color_(r, g, b);                 // whole bar, one colour-mode frame
  this->fx_hue_ += 5; if (this->fx_hue_ >= 360) this->fx_hue_ -= 360;
}

void GoveeH6079::effect_flow_step() {
  if (this->hs_ != HsState::READY) return;
  const int bands = 4;                            // 4 moving colour zones = 4 frames/refresh
  int b = this->fx_band_;
  int lo = (b * SEGMENT_COUNT) / bands, hi = ((b + 1) * SEGMENT_COUNT) / bands;
  uint16_t mask = 0;
  for (int s = lo; s < hi; s++) mask |= (uint16_t)(1 << s);
  uint8_t r, g, bb;
  hsv255(this->fx_phase_ + (float) b * (360.0f / bands), r, g, bb);
  this->emit_mask_rgb_(mask, r, g, bb);
  this->fx_band_++;
  if (this->fx_band_ >= bands) {
    this->fx_band_ = 0;
    this->fx_phase_ += 10; if (this->fx_phase_ >= 360) this->fx_phase_ -= 360;
  }
}

void GoveeH6079::effect_realtime_step() {
  if (this->hs_ != HsState::READY) return;
  uint8_t r, g, b;
  hsv255(this->fx_hue_, r, g, b);
  // Delegate to the proven keepalive path: the FIRST call enters mic mode and waits
  // ~220ms to settle before streaming (an A5 fired in the same tick as enter washes
  // the lamp to white); later calls just update the target colour while the keepalive
  // (rt_hold_tick_) does the actual A5 streaming. This is the verified hue-sweep path.
  this->set_realtime_color(r, g, b);
  this->fx_hue_ += 6; if (this->fx_hue_ >= 360) this->fx_hue_ -= 360;
}

void GoveeH6079::send_plain(const uint8_t *plain20, bool want_response) {
  if (this->hs_ != HsState::READY) { ESP_LOGW(TAG, "drop frame: session not ready"); return; }
  this->write_encrypted_(plain20, this->session_key_, want_response);
}

// Encrypt and write an EXACT-length plaintext frame (not padded to 20). Govee's cipher
// is AES-ECB over whole 16B blocks + RC4 over the remainder, so a 7B frame = all RC4.
// The short mic stream frame (A5 02 83 R G B SUM) uses this path.
void GoveeH6079::write_raw_enc_(const uint8_t *plain, int len, bool want_response) {
  if (this->hs_ != HsState::READY) { ESP_LOGW(TAG, "raw: session not ready"); return; }
  if (len < 1 || len > 20) return;
  uint8_t ct[20];
  this->crypt_(true, this->session_key_, plain, ct, len);
  auto status = esp_ble_gattc_write_char(
      this->parent()->get_gattc_if(), this->parent()->get_conn_id(), this->write_handle_,
      len, ct, want_response ? ESP_GATT_WRITE_TYPE_RSP : ESP_GATT_WRITE_TYPE_NO_RSP,
      ESP_GATT_AUTH_REQ_NONE);
  if (status) { ESP_LOGW(TAG, "raw write failed, status=%d", status); this->write_fail_count_++; }
}

// Build + send the mic color stream frame A5 02 83 R G B SUM (byte-sum checksum).
// pad20=false -> 7-byte frame (matches AbsMicController.g()); pad20=true -> 20B, SUM@[6].
// Build + send the mic colour stream frame A5 02 83 R G B SUM (byte-sum checksum),
// a short 7-byte exact-length encrypted write (the realtime/DreamView colour stream).
void GoveeH6079::send_mic_a5_(uint8_t r, uint8_t g, uint8_t b, bool pad20) {
  uint8_t f[20];
  memset(f, 0, 20);
  f[0] = 0xA5; f[1] = 0x02; f[2] = 0x83; f[3] = r; f[4] = g; f[5] = b;
  int sum = 0; for (int i = 0; i < 6; i++) sum += f[i];
  f[6] = (uint8_t)(sum & 0xFF);
  this->write_raw_enc_(f, pad20 ? 20 : 7);
}

void GoveeH6079::send_frame(uint8_t pro, uint8_t cmd, const std::vector<uint8_t> &payload) {
  uint8_t f[20];
  this->build_frame_(pro, cmd, payload, f);
  this->send_plain(f);
}

void GoveeH6079::send_multi_(uint8_t pro, uint8_t subcmd, const std::vector<uint8_t> &data) {
  this->send_multi_(pro, std::vector<uint8_t>{subcmd}, data);
}

void GoveeH6079::send_multi_(uint8_t pro, const std::vector<uint8_t> &subcmd,
                             const std::vector<uint8_t> &data) {
  const int length = (int) data.size();
  const int length2 = (int) subcmd.size();  // header byte(s) riding in the first packet
                                            // (scenes: 1 = [subcmd]; music: 2 = [cmd, musicCode])
  const int i12 = 15 - length2; // data bytes carried by the first packet

  uint8_t first[20];
  memset(first, 0, 20);
  first[0] = pro;
  first[1] = 0x00;  // first-packet marker
  first[2] = 0x01;
  for (int i = 0; i < length2; i++) first[4 + i] = subcmd[i];

  uint8_t last[20];
  memset(last, 0, 20);
  last[0] = pro;
  last[1] = 0xFF;  // last-packet marker

  std::vector<std::array<uint8_t, 20>> mids;
  int total = 2;

  if (length <= i12) {
    for (int i = 0; i < length; i++) first[4 + length2 + i] = data[i];
  } else {
    const int rest = length - i12;
    int tail = rest % 17;
    const int chunks = (rest / 17) + (tail > 0 ? 1 : 0);
    if (tail == 0) tail = 17;
    total = chunks + 1;
    for (int i = 0; i < i12; i++) first[4 + length2 + i] = data[i];
    int off = i12;
    for (int order = 1; order <= chunks; order++) {
      const bool is_last = (order == chunks);
      const int n = is_last ? tail : 17;
      if (is_last) {
        for (int i = 0; i < n; i++) last[2 + i] = data[off + i];
      } else {
        std::array<uint8_t, 20> p{};
        p[0] = pro;
        p[1] = (uint8_t) order;
        for (int i = 0; i < 17; i++) p[2 + i] = data[off + i];
        p[19] = xor_cs_(p.data());
        mids.push_back(p);
      }
      off += n;
    }
  }

  first[3] = (uint8_t) total;
  first[19] = xor_cs_(first);
  last[19] = xor_cs_(last);

  // Multi-packet upload: use write-with-response so the lamp acks each packet and
  // none are silently dropped (a dropped packet discards the whole DIY blob).
  this->send_plain(first, true);
  for (auto &p : mids) this->send_plain(p.data(), true);
  this->send_plain(last, true);
}

void GoveeH6079::write_graffiti_(const std::vector<uint32_t> &colors,
                                 const std::vector<std::vector<uint8_t>> &idx) {
  // DiyGraffitiV2.g(): the <=255-IC "Normal" graffiti serialisation
  // (MakeDiyGraffiti4Normal -> DiyControllerNoEventV3). 7-byte header then one
  // block per colour. Constants come straight from the app:
  //   new DiyGraffitiV2(900, icNum, 9, 0, baseBrightness=100, baseColor=0, map)
  //   header = [subEffect(9), speed(0), baseBrightness(100), baseR, baseG, baseB, nColours]
  //   block  = [count, R, G, B, pixelIndex...]   (every count is ONE byte)
  // NOTE: h() (2-byte counts + a >=256 index table) is the Over255Ic variant and
  // is wrong for H6079's 54 ICs; using it rendered black.
  std::vector<uint8_t> blob;
  blob.push_back(9);    // subEffect        (f45107c)
  blob.push_back(0);    // speed            (f45108d)
  blob.push_back(100);  // base brightness  (f45109e)
  blob.push_back(0);    // base colour R    (f45110f = 0 -> unlit pixels stay off)
  blob.push_back(0);    // base colour G
  blob.push_back(0);    // base colour B
  blob.push_back((uint8_t) colors.size());  // number of colour blocks (1 byte)
  for (size_t k = 0; k < colors.size(); k++) {
    const uint32_t c = colors[k];
    const auto &seg = idx[k];
    blob.push_back((uint8_t) seg.size());         // pixel count for this colour
    blob.push_back((uint8_t)((c >> 16) & 0xFF));  // R
    blob.push_back((uint8_t)((c >> 8) & 0xFF));   // G
    blob.push_back((uint8_t)(c & 0xFF));          // B
    for (uint8_t s : seg) blob.push_back(s);      // one byte per pixel index (< 256)
  }
  ESP_LOGD(TAG, "graffiti(g): %u colours, blob=%u bytes", (unsigned) colors.size(),
           (unsigned) blob.size());
  this->send_multi_(0xA3, 0x03, blob);               // upload pixel data (proType A3, cmd 3)
  this->send_frame(0x33, 0x05, {0x0A, 0x84, 0x03});  // activate DIY graffiti, diyCode 900 (0x0384 LE)
}

void GoveeH6079::start_handshake_() {
  // E7 01 + 17 random + XOR, encrypted with the static key.
  uint8_t f[20];
  f[0] = 0xE7; f[1] = 0x01;
  for (int i = 2; i < 19; i++) f[i] = (uint8_t) random_uint32();
  f[19] = xor_cs_(f);
  ESP_LOGI(TAG, "handshake: sending requestEncryptionKey (E7 01)");
  this->write_encrypted_(f, this->static_key_);
  this->hs_ = HsState::REQ_SENT;
  this->hs_started_ = millis();
}

void GoveeH6079::handle_notify_(const uint8_t *data, int len) {
  if (len < 20) { ESP_LOGD(TAG, "short notify (%d)", len); return; }
  if (this->hs_ != HsState::READY) {
    // handshake frames are encrypted with the static key
    uint8_t pt[20];
    this->crypt_(false, this->static_key_, data, pt, 20);
    if (pt[0] == 0xE7 && pt[1] == 0x01) {
      memcpy(this->session_key_, pt + 2, 16);
      ESP_LOGI(TAG, "handshake: got session key");
      // confirmSessionKey: E7 02
      uint8_t f[20];
      f[0] = 0xE7; f[1] = 0x02;
      for (int i = 2; i < 19; i++) f[i] = (uint8_t) random_uint32();
      f[19] = xor_cs_(f);
      this->write_encrypted_(f, this->static_key_);
      this->hs_ = HsState::READY;
      ESP_LOGI(TAG, "session READY — lamp unlocked");
      for (auto *l : this->listeners_) l->on_session_ready();
    }
    return;
  }
  // normal traffic: decrypt with session key
  uint8_t pt[20];
  this->crypt_(false, this->session_key_, data, pt, 20);
  if (pt[0] == 0xE7) return;  // handshake echo decoded under session key — ignore
  if (xor_cs_(pt) != pt[19]) {
    ESP_LOGW(TAG, "bad checksum on decrypted notify");
    return;
  }
  ESP_LOGD(TAG, "RX %02x %02x %02x %02x %02x %02x ...", pt[0], pt[1], pt[2], pt[3], pt[4], pt[5]);
  for (auto *l : this->listeners_) l->on_frame(pt);
}

void GoveeH6079::gattc_event_handler(esp_gattc_cb_event_t event, esp_gatt_if_t gattc_if,
                                     esp_ble_gattc_cb_param_t *param) {
  switch (event) {
    case ESP_GATTC_OPEN_EVT: {
      if (param->open.status == ESP_GATT_OK) {
        // request a large MTU (lamp wants 512; it drops MTU-23 unauthenticated links)
        esp_ble_gattc_send_mtu_req(gattc_if, param->open.conn_id);
      }
      break;
    }
    case ESP_GATTC_CFG_MTU_EVT: {
      this->mtu_ok_ = true;
      ESP_LOGD(TAG, "MTU = %d", param->cfg_mtu.mtu);
      break;
    }
    case ESP_GATTC_SEARCH_CMPL_EVT: {
      auto svc = espbt::ESPBTUUID::from_raw(GV_SVC_UUID);
      auto w = this->parent()->get_characteristic(svc, espbt::ESPBTUUID::from_raw(GV_WRITE_UUID));
      auto n = this->parent()->get_characteristic(svc, espbt::ESPBTUUID::from_raw(GV_NOTIFY_UUID));
      if (w == nullptr || n == nullptr) { ESP_LOGE(TAG, "chars not found"); break; }
      this->write_handle_ = w->handle;
      this->notify_handle_ = n->handle;
      // subscribe to the notify char; also 2b11 can notify but 2b10 carries replies
      esp_ble_gattc_register_for_notify(gattc_if, this->parent()->get_remote_bda(), this->notify_handle_);
      esp_ble_gattc_register_for_notify(gattc_if, this->parent()->get_remote_bda(), this->write_handle_);
      break;
    }
    case ESP_GATTC_REG_FOR_NOTIFY_EVT: {
      // write the CCCD (0x2902) = enable notifications
      uint16_t v = 1;
      uint16_t cccd = 0;  // ESPHome resolves descriptor; use handle+1 fallback
      // find the CCCD descriptor handle for the registered char
      esp_gattc_descr_elem_t descr;
      uint16_t count = 1;
      esp_gatt_status_t st = esp_ble_gattc_get_descr_by_char_handle(
          gattc_if, this->parent()->get_conn_id(), param->reg_for_notify.handle,
          espbt::ESPBTUUID::from_uint16(0x2902).get_uuid(), &descr, &count);
      if (st == ESP_GATT_OK && count > 0) cccd = descr.handle;
      if (cccd) {
        esp_ble_gattc_write_char_descr(gattc_if, this->parent()->get_conn_id(), cccd, sizeof(v),
                                       (uint8_t *) &v, ESP_GATT_WRITE_TYPE_RSP, ESP_GATT_AUTH_REQ_NONE);
      }
      if (param->reg_for_notify.handle == this->notify_handle_) {
        this->notify_ok_ = true;
        // kick off the handshake once notifications are armed
        this->hs_ = HsState::WAIT_NOTIFY;
        this->start_handshake_();
      }
      break;
    }
    case ESP_GATTC_NOTIFY_EVT: {
      if (param->notify.handle == this->notify_handle_ || param->notify.handle == this->write_handle_)
        this->handle_notify_(param->notify.value, param->notify.value_len);
      break;
    }
    case ESP_GATTC_DISCONNECT_EVT: {
      this->hs_ = HsState::IDLE;
      this->mtu_ok_ = this->notify_ok_ = false;
      ESP_LOGI(TAG, "disconnected");
      break;
    }
    default:
      break;
  }
}

}  // namespace govee_h6079
}  // namespace esphome
#endif  // USE_ESP32
