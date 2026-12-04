#pragma once

#include "esphome/core/component.h"
#include "esphome/components/light/addressable_light.h"
#include "esphome/components/light/light_effect.h"
#include "esphome/components/light/light_output.h"
#include "esphome/components/light/light_state.h"

#include <deque>
#include <string>
#include <vector>

namespace esphome {
namespace govee_h70d1 {

// WLAN-Modul -> LED-Controller (aus Govee-Firmware 1.03.08)
static const uint8_t MSG_QUERY = 0x82;       // Statusabfrage, Antwort 0xC1
static const uint8_t MSG_PT = 0x83;          // Govee-BLE-Pakete durchreichen (n x 20 Byte)
static const uint8_t MSG_BLE_PT_ACK = 0x84;  // Antwort auf 0x64
static const uint8_t MSG_POWER = 0x86;       // 1 Byte: 0/1
static const uint8_t MSG_BRIGHTNESS = 0x87;  // 1 Byte: 1..100
static const uint8_t MSG_COLOR = 0x88;       // R G B K_hi K_lo (K = 0 -> RGB)
static const uint8_t MSG_TIME = 0xAA;        // Antwort auf 0xCA: s m h Tag Monat Jahr(LE16) Wochentag(1=Mo)

// LED-Controller -> WLAN-Modul
static const uint8_t RPT_PT_RESULT = 0x63;   // Antwort auf 0x83
static const uint8_t RPT_BLE_PT = 0x64;      // per Bluetooth empfangene Pakete
static const uint8_t RPT_INFO = 0xC1;        // Kopf (p[0] Byte) + Govee-BLE-Statuspakete (AA ...)
static const uint8_t RPT_BRIGHTNESS = 0xC2;  // flag, Helligkeit
static const uint8_t RPT_COLOR = 0xC3;       // flag, R G B K_hi K_lo
static const uint8_t RPT_TIME_REQUEST = 0xCA;  // Uhrzeit-Anfrage (alle 2 s, bis beantwortet)

struct Target {
  bool valid{false};
  bool on{false};
  uint8_t brightness{100};
  uint8_t r{255}, g{255}, b{255};
  uint16_t kelvin{0};
};

class GoveeSceneEffect;

class GoveeH70D1Light : public light::LightOutput, public Component {
 public:
  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::DATA; }

  light::LightTraits get_traits() override;
  void setup_state(light::LightState *state) override { this->state_ = state; }
  void write_state(light::LightState *state) override;

  void set_pins(uint8_t tx, uint8_t rx) {
    this->tx_pin_ = tx;
    this->rx_pin_ = rx;
  }
  void set_baud_rate(uint32_t baud) { this->baud_rate_ = baud; }
  void set_min_interval(uint32_t ms) { this->min_interval_ = ms; }
  void set_frame_gap(uint32_t ms) { this->frame_gap_ = ms; }
  void set_sync_state(bool sync) { this->sync_state_ = sync; }
  void set_query_on_boot(bool query) { this->query_on_boot_ = query; }
  void set_restore_color_on_turn_on(bool restore) { this->restore_color_on_turn_on_ = restore; }
  void set_poll_interval(uint32_t ms) { this->poll_interval_ = ms; }
  void set_answer_time(bool answer) { this->answer_time_ = answer; }
  void set_restore_effect_on_turn_on(bool restore) { this->restore_effect_on_turn_on_ = restore; }
  void register_scene(GoveeSceneEffect *effect) { this->scenes_.push_back(effect); }

  /// Frame mit Kopf, Laenge und Pruefsumme senden.
  void send_frame(uint8_t type, const std::vector<uint8_t> &payload);
  /// Bytes unveraendert senden.
  void send_raw(const std::vector<uint8_t> &data);
  /// Statusabfrage (0x82).
  void query_status() { this->send_frame(MSG_QUERY, {}); }
  /// Govee-BLE-Pakete (Vielfaches von 20 Byte) per 0x83 senden.
  void play_packets(const std::vector<uint8_t> &packets);
  /// Hex-Text als BLE-Pakete senden. Pakete mit "," ";" "|" oder Zeilenumbruch trennen;
  /// Pakete mit 1-19 Byte werden aufgefuellt und mit XOR-Pruefsumme versehen.
  void play_hex(const std::string &hex);
  /// Nur Szenen-Code senden (33 05 04 lo hi).
  void play_scene_code(uint16_t code);
  /// Frame aus Hex-Text senden: erstes Byte = Typ, Rest = Nutzdaten ("86 01").
  void send_hex_frame(const std::string &hex);

  // fuer GoveeH70D1Segments
  /// Segmentlicht sendet: Hauptlicht einschalten (ohne Farbe zu senden)
  void segments_need_power();
  /// Segmentlicht aus: Farbe des Hauptlichts wiederherstellen
  void segments_released();
  void set_segments(class GoveeH70D1Segments *seg) { this->segments_ = seg; }

  // fuer GoveeSceneEffect
  void effect_started(GoveeSceneEffect *effect);
  void effect_stopped(GoveeSceneEffect *effect);
  bool consume_suppress_play() {
    bool s = this->suppress_play_;
    this->suppress_play_ = false;
    return s;
  }

 protected:
  Target target_from_(const light::LightColorValues &values) const;
  void commit_(const Target &target);
  void pump_tx_();
  void read_uart_();
  void handle_frame_(const uint8_t *frame, size_t len);
  void handle_info_(const uint8_t *p, size_t plen);
  void answer_time_request_();
  void apply_power_brightness_(bool power, uint8_t brightness);
  void apply_color_(uint8_t r, uint8_t g, uint8_t b, uint16_t kelvin);
  void apply_scene_(bool scene_mode, uint16_t code);
  void adopt_state_();

  light::LightState *state_{nullptr};
  std::vector<GoveeSceneEffect *> scenes_;
  class GoveeH70D1Segments *segments_{nullptr};

  uint8_t tx_pin_{14};
  uint8_t rx_pin_{13};
  uint32_t baud_rate_{2000000};
  uint32_t min_interval_{100};
  uint32_t frame_gap_{20};
  uint32_t poll_interval_{0};
  bool sync_state_{true};
  bool query_on_boot_{true};
  bool restore_color_on_turn_on_{true};
  bool answer_time_{true};
  bool restore_effect_on_turn_on_{true};
  GoveeSceneEffect *last_effect_{nullptr};  // beim Ausschalten aktive Szene
  uint32_t last_local_tx_{0};               // letzter eigener Steuerbefehl
  bool local_busy_() const;

  bool serial_ok_{false};
  bool ready_{false};
  bool query_sent_{false};
  uint32_t boot_ms_{0};
  uint32_t last_poll_{0};
  uint32_t last_time_answer_{0};
  uint8_t time_repeats_{0};
  bool time_logged_{false};

  bool effect_active_{false};
  bool force_color_{false};
  bool suppress_play_{false};
  bool quiet_stop_{false};
  int32_t device_scene_{-1};  // -1 = unbekannt, 0 = kein Szenenmodus, sonst Code

  Target pending_{};
  bool dirty_{false};
  Target sent_{};
  uint32_t last_commit_{0};

  std::deque<std::vector<uint8_t>> tx_queue_;
  uint32_t last_tx_{0};

  std::vector<uint8_t> last_info_;
  std::vector<uint8_t> rx_buf_;
  uint32_t last_rx_{0};
};

class GoveeSceneEffect : public light::LightEffect {
 public:
  explicit GoveeSceneEffect(const char *name) : LightEffect(name) {}
  void set_data(std::vector<uint8_t> data);
  uint16_t get_code() const { return this->code_; }
  void init() override;
  void start() override;
  void stop() override;
  void apply() override {}

 protected:
  GoveeH70D1Light *output_() const;
  std::vector<uint8_t> data_;
  uint16_t code_{0};
};

/// Die Segmente (Sektionen) der Lichterkette als adressierbares Licht.
/// Befehl je Farbe: 33 05 15 01 R G B 00 00 00 00 00 Maske_lo Maske_hi (Bit 0 = Segment 1)
class GoveeH70D1Segments : public light::AddressableLight {
 public:
  void setup() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::DATA - 1.0f; }
  int32_t size() const override { return this->num_segments_; }
  light::LightTraits get_traits() override { return this->internal_accessor_.channel_colors.traits(); }
  void write_state(light::LightState *state) override;
  void clear_effect_data() override { this->internal_accessor_.clear_effect_data(this->num_segments_); }

  void set_parent(GoveeH70D1Light *parent) { this->parent_ = parent; }
  void set_num_segments(uint8_t n) { this->num_segments_ = n; }
  void set_min_interval(uint32_t ms) { this->min_interval_us_ = ms * 1000; }
  /// Hauptlicht hat alle Segmente ueberschrieben -> beim naechsten Mal alles senden
  void invalidate() { this->sent_valid_ = false; }

 protected:
  light::CorrectedBufferColorAccessor internal_accessor_{nullptr, nullptr, light::ChannelColors(0, 1, 2),
                                                         &this->correction_};
  GoveeH70D1Light *parent_{nullptr};
  uint8_t num_segments_{10};
  uint32_t min_interval_us_{200000};
  uint32_t last_refresh_{0};
  bool was_on_{false};
  bool sent_valid_{false};
  std::vector<Color> sent_;
};

}  // namespace govee_h70d1
}  // namespace esphome
