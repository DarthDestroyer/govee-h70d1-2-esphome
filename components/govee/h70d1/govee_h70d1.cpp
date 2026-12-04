#include "govee_h70d1.h"
#include "esphome/core/hal.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"
#include "esphome/core/time.h"

#include <algorithm>
#include <cmath>
#include <ctime>

#ifdef USE_LIBRETINY
#include <Arduino.h>
#endif

namespace esphome {
namespace govee_h70d1 {

static const char *const TAG = "govee_h70d1";

// Frame: 55 01 LL LL LL LL TT payload... CS   (LL = Laenge LE32, CS = Summe mod 256)
static const uint8_t FRAME_HEAD = 0x55;
static const uint8_t FRAME_SINGLE = 0x01;
static const size_t FRAME_OVERHEAD = 8;
static const size_t MAX_PAYLOAD = 1024;
static const size_t BLE_PKT = 20;

static const uint32_t BOOT_QUERY_DELAY_MS = 1500;
static const uint32_t BOOT_READY_TIMEOUT_MS = 4000;
static const uint32_t RX_TIMEOUT_MS = 100;
static const size_t TX_QUEUE_MAX = 16;

static const uint16_t KELVIN_MIN = 2000;
static const uint16_t KELVIN_MAX = 9000;

// Farbtemperatur -> RGB, 2000..9000 K in 100-K-Schritten (Govee-Firmware, Flash 0xCA04)
static const uint8_t KELVIN_RGB[71][3] = {
    {255, 141, 11},  {255, 146, 29},  {255, 152, 41},  {255, 157, 51},  {255, 162, 60},  {255, 166, 69},
    {255, 170, 77},  {255, 174, 84},  {255, 178, 91},  {255, 182, 98},  {255, 185, 105}, {255, 189, 111},
    {255, 192, 118}, {255, 195, 124}, {255, 198, 130}, {255, 201, 135}, {255, 203, 141}, {255, 206, 146},
    {255, 208, 151}, {255, 211, 156}, {255, 213, 161}, {255, 215, 166}, {255, 217, 171}, {255, 219, 175},
    {255, 221, 180}, {255, 223, 184}, {255, 225, 188}, {255, 226, 192}, {255, 228, 196}, {255, 229, 200},
    {255, 231, 204}, {255, 232, 208}, {255, 234, 211}, {255, 235, 215}, {255, 237, 218}, {255, 238, 222},
    {255, 239, 225}, {255, 240, 228}, {255, 241, 231}, {255, 243, 234}, {255, 244, 237}, {255, 245, 240},
    {255, 246, 243}, {255, 247, 245}, {255, 248, 248}, {255, 249, 251}, {255, 249, 253}, {254, 250, 255},
    {252, 248, 255}, {250, 247, 255}, {247, 245, 255}, {245, 244, 255}, {243, 243, 255}, {241, 241, 255},
    {239, 240, 255}, {238, 239, 255}, {236, 238, 255}, {234, 237, 255}, {233, 236, 255}, {231, 234, 255},
    {229, 233, 255}, {228, 233, 255}, {227, 232, 255}, {225, 231, 255}, {224, 230, 255}, {223, 229, 255},
    {221, 228, 255}, {220, 227, 255}, {219, 226, 255}, {218, 226, 255}, {217, 225, 255},
};

static uint16_t quantize_kelvin(float kelvin) {
  if (kelvin < KELVIN_MIN)
    kelvin = KELVIN_MIN;
  if (kelvin > KELVIN_MAX)
    kelvin = KELVIN_MAX;
  return (uint16_t) (lroundf(kelvin / 100.0f) * 100);
}

static void log_hex(const char *prefix, const uint8_t *data, size_t len) {
  char buf[format_hex_pretty_size(48)];
  size_t shown = len > 48 ? 48 : len;
  format_hex_pretty_to(buf, sizeof(buf), data, shown, ' ');
  ESP_LOGD(TAG, "%s (%u): %s%s", prefix, (unsigned) len, buf, len > shown ? " ..." : "");
}

// Govee-BLE-Paket abschliessen: auf 19 Byte auffuellen + XOR-Pruefsumme
static void finish_packet(std::vector<uint8_t> &pkt) {
  pkt.resize(BLE_PKT - 1, 0);
  uint8_t x = 0;
  for (uint8_t b : pkt)
    x ^= b;
  pkt.push_back(x);
}

// ---------------------------------------------------------------------------

void GoveeH70D1Light::setup() {
  this->boot_ms_ = millis();
#ifdef USE_LIBRETINY
  // UART0 auf PA13/PA14 ist bei diesem Board nicht der Standard-Pinsatz,
  // daher direkt ueber LibreTiny statt ueber die ESPHome-UART-Komponente
  Serial0.begin(this->baud_rate_, SERIAL_8N1, this->rx_pin_, this->tx_pin_);
  this->serial_ok_ = true;
#else
  this->mark_failed();
  return;
#endif
  this->rx_buf_.reserve(64);
  if (!this->query_on_boot_)
    this->ready_ = true;
}

void GoveeH70D1Light::dump_config() {
  ESP_LOGCONFIG(TAG, "Govee H70D1 LED-Controller:");
  ESP_LOGCONFIG(TAG, "  UART0 TX=PA%u RX=PA%u @ %u Baud", this->tx_pin_, this->rx_pin_,
                (unsigned) this->baud_rate_);
  ESP_LOGCONFIG(TAG, "  Mindestabstand: %u ms, Frame-Pause: %u ms, Abfrage alle: %u ms",
                (unsigned) this->min_interval_, (unsigned) this->frame_gap_, (unsigned) this->poll_interval_);
  ESP_LOGCONFIG(TAG, "  Status uebernehmen: %s, Uhrzeit beantworten: %s, Szenen: %u", YESNO(this->sync_state_),
                YESNO(this->answer_time_), (unsigned) this->scenes_.size());
}

light::LightTraits GoveeH70D1Light::get_traits() {
  auto traits = light::LightTraits();
  traits.set_supported_color_modes({light::ColorMode::RGB, light::ColorMode::COLOR_TEMPERATURE});
  traits.set_min_mireds(1000000.0f / KELVIN_MAX);
  traits.set_max_mireds(1000000.0f / KELVIN_MIN);
  return traits;
}

Target GoveeH70D1Light::target_from_(const light::LightColorValues &v) const {
  Target t;
  t.valid = true;
  t.on = v.is_on();
  long bri = lroundf(v.get_brightness() * 100.0f);
  t.brightness = (uint8_t) (bri < 1 ? 1 : (bri > 100 ? 100 : bri));
  if (v.get_color_mode() == light::ColorMode::COLOR_TEMPERATURE && v.get_color_temperature() > 0.0f) {
    t.kelvin = quantize_kelvin(1000000.0f / v.get_color_temperature());
    const uint8_t *rgb = KELVIN_RGB[(t.kelvin - KELVIN_MIN) / 100];
    t.r = rgb[0];
    t.g = rgb[1];
    t.b = rgb[2];
  } else {
    t.kelvin = 0;
    t.r = (uint8_t) lroundf(v.get_red() * 255.0f);
    t.g = (uint8_t) lroundf(v.get_green() * 255.0f);
    t.b = (uint8_t) lroundf(v.get_blue() * 255.0f);
  }
  return t;
}

// ESPHome/HA schalten gelegentlich mit Helligkeit 0 ein (gesendet wuerde 1 % bzw. Schwarz).
// Dann nichts senden und die Helligkeit auf 100 % korrigieren.
static bool zero_brightness(light::LightState *state) {
  const auto &rv = state->remote_values;
  return rv.is_on() && rv.get_brightness() < 0.01f;
}

static void fix_brightness(light::LightState *state) {
  ESP_LOGW(TAG, "Einschalten mit Helligkeit 0 - setze 100 %%");
  auto call = state->make_call();
  call.set_transition_length(0);
  call.set_brightness(1.0f);
  call.perform();
}

void GoveeH70D1Light::write_state(light::LightState *state) {
  if (zero_brightness(state)) {
    this->defer("fix_brightness", [state]() { fix_brightness(state); });
    return;
  }
  this->pending_ = this->target_from_(state->current_values);
  this->dirty_ = true;
}

void GoveeH70D1Light::commit_(const Target &t) {
  const Target &s = this->sent_;
  if (!t.on) {
    if (!s.valid || s.on)
      this->send_frame(MSG_POWER, {0});
    this->sent_.valid = true;
    this->sent_.on = false;
    return;
  }

  bool turning_on = !s.valid || !s.on;
  if (turning_on)
    this->send_frame(MSG_POWER, {1});

  // Einschalten ohne neue Farbe: zuletzt aktive Szene wieder starten
  if (turning_on && this->last_effect_ != nullptr) {
    GoveeSceneEffect *eff = this->last_effect_;
    this->last_effect_ = nullptr;
    bool same_color = s.valid && s.r == t.r && s.g == t.g && s.b == t.b && s.kelvin == t.kelvin;
    if (this->restore_effect_on_turn_on_ && !this->effect_active_ && same_color) {
      this->force_color_ = false;
      if (!s.valid || s.brightness != t.brightness)
        this->send_frame(MSG_BRIGHTNESS, {t.brightness});
      this->sent_ = t;
      ESP_LOGI(TAG, "Einschalten: Szene '%s' wieder starten", eff->get_name().c_str());
      this->defer("resume_effect", [this, eff]() {
        auto call = this->state_->make_call();
        call.set_effect(eff->get_name());
        call.perform();
      });
      return;
    }
  }

  // Beim Einschalten zeigt der Controller seinen gespeicherten Modus (z.B. eine Szene).
  // Damit Home Assistant und Geraet uebereinstimmen, Farbe/Helligkeit dann neu senden -
  // ausser eine Szene ist aktiv.
  bool force = this->force_color_ || (turning_on && this->restore_color_on_turn_on_);
  this->force_color_ = false;

  bool color_sent = false;
  if (!this->effect_active_ &&
      (force || !s.valid || s.r != t.r || s.g != t.g || s.b != t.b || s.kelvin != t.kelvin)) {
    this->send_frame(MSG_COLOR, {t.r, t.g, t.b, (uint8_t) (t.kelvin >> 8), (uint8_t) (t.kelvin & 0xFF)});
    this->device_scene_ = 0;
    color_sent = true;
    if (this->segments_ != nullptr)
      this->segments_->invalidate();
  }
  // Helligkeit nur bei Aenderung, beim Einschalten oder nach neuer Farbe
  // (nicht bei jedem Szenenwechsel)
  if (color_sent || turning_on || !s.valid || s.brightness != t.brightness)
    this->send_frame(MSG_BRIGHTNESS, {t.brightness});

  this->sent_ = t;
}

void GoveeH70D1Light::loop() {
  if (!this->serial_ok_)
    return;
  const uint32_t now = millis();

  this->read_uart_();

  if (!this->ready_) {
    if (!this->query_sent_ && now - this->boot_ms_ >= BOOT_QUERY_DELAY_MS) {
      ESP_LOGI(TAG, "Frage Startstatus ab (0x82)");
      this->query_status();
      this->query_sent_ = true;
      this->last_poll_ = now;
    }
    if (now - this->boot_ms_ >= BOOT_READY_TIMEOUT_MS) {
      ESP_LOGW(TAG, "Keine Statusmeldung vom Controller - sende eigenen Zustand");
      this->ready_ = true;
    }
  } else if (this->poll_interval_ > 0 && now - this->last_poll_ >= this->poll_interval_ &&
             now - this->last_commit_ >= 1000 && this->tx_queue_.empty()) {
    // Regelmaessig abfragen, damit Aenderungen aus der Govee-App (Bluetooth) ankommen
    this->last_poll_ = now;
    this->query_status();
  }

  if (this->ready_ && this->dirty_ && now - this->last_commit_ >= this->min_interval_) {
    this->dirty_ = false;
    this->last_commit_ = now;
    this->commit_(this->pending_);
  }

  this->pump_tx_();
}

// ---------------------------------------------------------------------------
// Szenen / BLE-Durchreichung

void GoveeH70D1Light::play_packets(const std::vector<uint8_t> &packets) {
  if (packets.empty() || packets.size() % BLE_PKT != 0) {
    ESP_LOGW(TAG, "BLE-Pakete muessen ein Vielfaches von 20 Byte sein (%u)", (unsigned) packets.size());
    return;
  }
  ESP_LOGI(TAG, "Sende %u BLE-Paket(e) per 0x83", (unsigned) (packets.size() / BLE_PKT));
  this->send_frame(MSG_PT, packets);
}

void GoveeH70D1Light::play_hex(const std::string &hex) {
  std::vector<uint8_t> all;
  std::vector<uint8_t> pkt;
  int hi = -1;
  auto flush = [&]() {
    if (pkt.empty())
      return;
    if (pkt.size() != BLE_PKT)
      finish_packet(pkt);
    all.insert(all.end(), pkt.begin(), pkt.end());
    pkt.clear();
  };
  for (char c : hex) {
    int v = -1;
    if (c >= '0' && c <= '9')
      v = c - '0';
    else if (c >= 'a' && c <= 'f')
      v = c - 'a' + 10;
    else if (c >= 'A' && c <= 'F')
      v = c - 'A' + 10;
    else if (c == ',' || c == ';' || c == '|' || c == '\n') {
      hi = -1;
      flush();
      continue;
    } else {
      continue;
    }
    if (hi < 0) {
      hi = v;
    } else {
      pkt.push_back((uint8_t) ((hi << 4) | v));
      hi = -1;
      if (pkt.size() == BLE_PKT)
        flush();
    }
  }
  flush();
  this->force_color_ = true;  // naechste Farbaenderung wird sicher gesendet
  this->play_packets(all);
}

static std::vector<uint8_t> parse_hex(const std::string &hex) {
  std::vector<uint8_t> out;
  int hi = -1;
  for (char c : hex) {
    int v = -1;
    if (c >= '0' && c <= '9')
      v = c - '0';
    else if (c >= 'a' && c <= 'f')
      v = c - 'a' + 10;
    else if (c >= 'A' && c <= 'F')
      v = c - 'A' + 10;
    else
      continue;
    if (hi < 0) {
      hi = v;
    } else {
      out.push_back((uint8_t) ((hi << 4) | v));
      hi = -1;
    }
  }
  return out;
}

void GoveeH70D1Light::send_hex_frame(const std::string &hex) {
  std::vector<uint8_t> data = parse_hex(hex);
  if (data.empty()) {
    ESP_LOGW(TAG, "Kein Frame-Typ angegeben");
    return;
  }
  uint8_t type = data[0];
  data.erase(data.begin());
  ESP_LOGI(TAG, "Sende Frame Typ 0x%02X mit %u Byte", type, (unsigned) data.size());
  this->send_frame(type, data);
}

void GoveeH70D1Light::play_scene_code(uint16_t code) {
  std::vector<uint8_t> pkt{0x33, 0x05, 0x04, (uint8_t) (code & 0xFF), (uint8_t) (code >> 8)};
  finish_packet(pkt);
  ESP_LOGI(TAG, "Szene per Code %u (0x%04X)", code, code);
  this->force_color_ = true;
  this->play_packets(pkt);
}

void GoveeH70D1Light::effect_started(GoveeSceneEffect *effect) {
  this->effect_active_ = true;
  this->last_effect_ = nullptr;
  this->device_scene_ = effect->get_code();
}

void GoveeH70D1Light::effect_stopped(GoveeSceneEffect *effect) {
  this->effect_active_ = false;
  if (this->quiet_stop_) {
    // Geraet hat selbst den Modus gewechselt (Govee-App) - nichts zuruecksenden
    this->quiet_stop_ = false;
    return;
  }
  if (this->state_ == nullptr)
    return;
  // Erst nach dem laufenden LightCall entscheiden: Beim Ausschalten sind die
  // remote_values hier noch "an" - dann darf keine Farbe gesendet werden.
  this->defer("effect_stopped", [this, effect]() {
    if (this->effect_active_)
      return;  // inzwischen andere Szene gestartet
    if (!this->state_->remote_values.is_on()) {
      // Ausgeschaltet: Szene fuer das naechste Einschalten merken
      this->last_effect_ = effect;
      this->force_color_ = false;
      return;
    }
    // Effekt per Hand beendet: Farbe aus Home Assistant wieder herstellen
    this->last_effect_ = nullptr;
    this->force_color_ = true;
    this->pending_ = this->target_from_(this->state_->remote_values);
    this->dirty_ = true;
  });
}

bool GoveeH70D1Light::local_busy_() const {
  // Eigene Befehle noch unterwegs oder gerade gesendet: Rueckmeldungen des Controllers
  // (0xC1/0xC2/0xC3) beschreiben dann noch nicht den Endzustand -> nicht uebernehmen.
  return this->dirty_ || !this->tx_queue_.empty() || millis() - this->last_local_tx_ < 1500;
}

void GoveeSceneEffect::set_data(std::vector<uint8_t> data) {
  this->data_ = std::move(data);
  // Code aus dem Paket "33 05 04 lo hi" ermitteln
  for (size_t i = 0; i + BLE_PKT <= this->data_.size(); i += BLE_PKT) {
    const uint8_t *p = this->data_.data() + i;
    if (p[0] == 0x33 && p[1] == 0x05 && p[2] == 0x04)
      this->code_ = p[3] | (p[4] << 8);
  }
}

GoveeH70D1Light *GoveeSceneEffect::output_() const {
  if (this->state_ == nullptr)
    return nullptr;
  return static_cast<GoveeH70D1Light *>(this->state_->get_output());
}

void GoveeSceneEffect::init() {
  auto *out = this->output_();
  if (out != nullptr)
    out->register_scene(this);
}

void GoveeSceneEffect::start() {
  auto *out = this->output_();
  if (out == nullptr)
    return;
  out->effect_started(this);
  if (!out->consume_suppress_play())
    out->play_packets(this->data_);
}

void GoveeSceneEffect::stop() {
  auto *out = this->output_();
  if (out != nullptr)
    out->effect_stopped(this);
}

// ---------------------------------------------------------------------------
// Senden

void GoveeH70D1Light::send_frame(uint8_t type, const std::vector<uint8_t> &payload) {
  const uint32_t n = payload.size();
  std::vector<uint8_t> f;
  f.reserve(n + FRAME_OVERHEAD);
  if (type == MSG_POWER || type == MSG_BRIGHTNESS || type == MSG_COLOR || type == MSG_PT)
    this->last_local_tx_ = millis();
  f.push_back(FRAME_HEAD);
  f.push_back(FRAME_SINGLE);
  f.push_back(n & 0xFF);
  f.push_back((n >> 8) & 0xFF);
  f.push_back((n >> 16) & 0xFF);
  f.push_back((n >> 24) & 0xFF);
  f.push_back(type);
  f.insert(f.end(), payload.begin(), payload.end());
  uint8_t sum = 0;
  for (uint8_t c : f)
    sum += c;
  f.push_back(sum);
  this->send_raw(f);
}

void GoveeH70D1Light::send_raw(const std::vector<uint8_t> &data) {
  if (this->tx_queue_.size() >= TX_QUEUE_MAX) {
    ESP_LOGW(TAG, "Sendepuffer voll, verwerfe aeltesten Frame");
    this->tx_queue_.pop_front();
  }
  this->tx_queue_.push_back(data);
}

void GoveeH70D1Light::pump_tx_() {
  if (this->tx_queue_.empty())
    return;
  const uint32_t now = millis();
  if (now - this->last_tx_ < this->frame_gap_)
    return;
  const auto &f = this->tx_queue_.front();
#ifdef USE_LIBRETINY
  Serial0.write(f.data(), f.size());
#endif
  if (f.size() > 6 && f[6] != MSG_TIME && f[6] != MSG_QUERY)
    log_hex("TX", f.data(), f.size());
  this->tx_queue_.pop_front();
  this->last_tx_ = now;
}

// ---------------------------------------------------------------------------
// Empfangen

void GoveeH70D1Light::read_uart_() {
#ifdef USE_LIBRETINY
  const uint32_t now = millis();
  if (!this->rx_buf_.empty() && now - this->last_rx_ > RX_TIMEOUT_MS) {
    log_hex("RX verworfen (unvollstaendig)", this->rx_buf_.data(), this->rx_buf_.size());
    this->rx_buf_.clear();
  }
  while (Serial0.available() > 0) {
    int c = Serial0.read();
    if (c < 0)
      break;
    this->last_rx_ = now;
    if (this->rx_buf_.empty() && c != FRAME_HEAD)
      continue;
    this->rx_buf_.push_back((uint8_t) c);

    while (this->rx_buf_.size() >= 7) {
      const uint8_t *b = this->rx_buf_.data();
      uint32_t len = b[2] | (b[3] << 8) | (b[4] << 16) | ((uint32_t) b[5] << 24);
      if (len > MAX_PAYLOAD) {
        this->rx_buf_.erase(this->rx_buf_.begin());
      } else {
        size_t total = len + FRAME_OVERHEAD;
        if (this->rx_buf_.size() < total)
          break;
        uint8_t sum = 0;
        for (size_t i = 0; i < total - 1; i++)
          sum += b[i];
        if (sum == b[total - 1]) {
          this->handle_frame_(b, total);
          this->rx_buf_.erase(this->rx_buf_.begin(), this->rx_buf_.begin() + total);
        } else {
          log_hex("RX Pruefsumme falsch", b, total);
          this->rx_buf_.erase(this->rx_buf_.begin());
        }
      }
      while (!this->rx_buf_.empty() && this->rx_buf_[0] != FRAME_HEAD)
        this->rx_buf_.erase(this->rx_buf_.begin());
    }
  }
#endif
}

void GoveeH70D1Light::handle_frame_(const uint8_t *f, size_t total) {
  const uint8_t type = f[6];
  const uint8_t *p = f + 7;
  const size_t plen = total - FRAME_OVERHEAD;

  if (type == RPT_TIME_REQUEST) {
    ESP_LOGV(TAG, "Uhrzeit-Anfrage (0xCA)");
    this->answer_time_request_();
    return;
  }
  if (type == RPT_INFO) {
    // Bei regelmaessiger Abfrage nur Aenderungen ausgeben
    bool same = this->last_info_.size() == plen && std::equal(p, p + plen, this->last_info_.begin());
    if (same)
      return;
    this->last_info_.assign(p, p + plen);
  }
  log_hex("RX", f, total);

  switch (type) {
    case RPT_INFO:
      this->handle_info_(p, plen);
      break;
    case RPT_BRIGHTNESS:
      if (plen >= 2) {
        ESP_LOGI(TAG, "Helligkeit gemeldet: %u (flag %u)", p[1], p[0]);
        // Nur die Helligkeit uebernehmen (an/aus kommt aus 0xC1), und nicht als Echo
        // eigener Befehle
        if (p[1] >= 1 && p[1] <= 100 && this->state_ != nullptr && !this->local_busy_())
          this->apply_power_brightness_(this->state_->remote_values.is_on(), p[1]);
      }
      break;
    case RPT_COLOR:
      if (plen >= 6) {
        uint16_t kelvin = (p[4] << 8) | p[5];
        ESP_LOGI(TAG, "Farbe gemeldet: RGB %u/%u/%u, %u K (flag %u)", p[1], p[2], p[3], kelvin, p[0]);
        if (!this->local_busy_())
          this->apply_color_(p[1], p[2], p[3], kelvin);
      }
      break;
    case RPT_PT_RESULT:
      // Antwort = Echo des (letzten) BLE-Pakets: 33 <Befehl> <Status>, Status 00 = OK
      if (plen >= 3) {
        if (p[2] == 0) {
          ESP_LOGD(TAG, "BLE-Befehl %02X %02X: OK", p[0], p[1]);
        } else {
          ESP_LOGW(TAG, "BLE-Befehl %02X %02X abgelehnt (Status %u)%s", p[0], p[1], p[2],
                   (p[0] == 0x33 && p[1] == 0x05) ? " - Szene braucht vermutlich ihre Daten (param)" : "");
        }
      }
      break;
    case RPT_BLE_PT: {
      ESP_LOGI(TAG, "Per Bluetooth empfangen (0x64), %u Byte - als Effekt:", (unsigned) plen);
      ESP_LOGI(TAG, "  - govee_scene:");
      ESP_LOGI(TAG, "      name: \"Neue Szene\"");
      ESP_LOGI(TAG, "      packets:");
      for (size_t i = 0; i < plen; i += BLE_PKT) {
        char buf[format_hex_pretty_size(BLE_PKT)];
        size_t n = plen - i < BLE_PKT ? plen - i : BLE_PKT;
        format_hex_pretty_to(buf, sizeof(buf), p + i, n, ' ');
        ESP_LOGI(TAG, "        - \"%s\"", buf);
      }
      this->send_frame(MSG_BLE_PT_ACK, {1});
      break;
    }
    default:
      ESP_LOGD(TAG, "Unbehandelter Typ 0x%02X, %u Byte Nutzdaten", type, (unsigned) plen);
      break;
  }
}

// 0xC1: p[0] = Kopflaenge (13), p[2] an/aus, p[3] Helligkeit, danach Govee-BLE-Statuspakete
// (je 20 Byte, beginnen mit AA). "AA 05 04 lo hi" = Szene, "AA 05 15 ..." = Farb-/Segmentmodus.
void GoveeH70D1Light::handle_info_(const uint8_t *p, size_t plen) {
  if (plen < 4) {
    ESP_LOGW(TAG, "Statusmeldung 0xC1 zu kurz (%u)", (unsigned) plen);
    return;
  }
  size_t head = p[0];
  bool power = p[2] != 0;
  uint8_t bri = p[3];

  bool have_mode = false;
  bool scene_mode = false;
  uint16_t scene_code = 0;
  uint8_t mode = 0;
  if (head >= 4 && head <= plen) {
    for (size_t i = head; i + BLE_PKT <= plen; i += BLE_PKT) {
      const uint8_t *pkt = p + i;
      char buf[format_hex_pretty_size(BLE_PKT)];
      format_hex_pretty_to(buf, sizeof(buf), pkt, BLE_PKT, ' ');
      ESP_LOGD(TAG, "  Status-Paket %u: %s", (unsigned) ((i - head) / BLE_PKT), buf);
      if (pkt[0] == 0xAA && pkt[1] == 0x05) {
        have_mode = true;
        mode = pkt[2];
        scene_mode = mode == 0x04;
        if (scene_mode)
          scene_code = pkt[3] | (pkt[4] << 8);
      }
    }
  }

  if (scene_mode) {
    ESP_LOGI(TAG, "Status: %s, Helligkeit %u, Szene Code %u (0x%04X)", power ? "AN" : "AUS", bri, scene_code,
             scene_code);
  } else if (have_mode) {
    ESP_LOGI(TAG, "Status: %s, Helligkeit %u, Modus 0x%02X", power ? "AN" : "AUS", bri, mode);
  } else {
    ESP_LOGI(TAG, "Status: %s, Helligkeit %u", power ? "AN" : "AUS", bri);
  }

  if (!this->ready_) {
    this->ready_ = true;
    ESP_LOGI(TAG, "Controller bereit");
  }
  if (p[2] > 1 || bri > 100) {
    ESP_LOGW(TAG, "Status unplausibel - wird nicht uebernommen");
    return;
  }
  if (this->local_busy_()) {
    // Eigene Befehle laufen noch - Status beim naechsten Abfragen uebernehmen
    ESP_LOGD(TAG, "Status waehrend eigener Befehle - nicht uebernommen");
    this->last_info_.clear();
    return;
  }
  this->apply_power_brightness_(power, bri);
  if (have_mode && power)
    this->apply_scene_(scene_mode, scene_code);
}

void GoveeH70D1Light::answer_time_request_() {
  if (!this->answer_time_)
    return;
  time_t now = ::time(nullptr);
  ESPTime t = ESPTime::from_epoch_local(now);
  if (t.year < 2020) {
    ESP_LOGV(TAG, "Uhrzeit noch nicht synchronisiert");
    return;
  }
  // Fragt der Controller kurz nach einer Antwort erneut, passt das Format nicht
  uint32_t ms = millis();
  if (this->last_time_answer_ != 0 && ms - this->last_time_answer_ < 3000) {
    if (this->time_repeats_ < 255)
      this->time_repeats_++;
    if (this->time_repeats_ == 3)
      ESP_LOGW(TAG, "Controller fragt trotz Antwort weiter nach der Uhrzeit - Format wird nicht akzeptiert");
  } else {
    this->time_repeats_ = 0;
  }
  this->last_time_answer_ = ms;
  // Wochentag: ESPTime 1=So..7=Sa -> Govee 1=Mo..7=So
  uint8_t wday = t.day_of_week == 1 ? 7 : t.day_of_week - 1;
  this->send_frame(MSG_TIME, {t.second, t.minute, t.hour, t.day_of_month, t.month, (uint8_t) (t.year & 0xFF),
                              (uint8_t) (t.year >> 8), wday});
  if (!this->time_logged_) {
    this->time_logged_ = true;
    ESP_LOGI(TAG, "Uhrzeit an Controller: %02u:%02u:%02u %02u.%02u.%04u (Wochentag %u)", t.hour, t.minute,
             t.second, t.day_of_month, t.month, t.year, wday);
  }
}

// --- Zustand vom Geraet uebernehmen (nur bei Aenderung) ---------------------

void GoveeH70D1Light::adopt_state_() {
  // Uebernommenen Zustand als "gesendet" merken, damit nichts zurueckgeschickt wird
  this->sent_ = this->target_from_(this->state_->remote_values);
  this->pending_ = this->sent_;
  this->dirty_ = false;
  this->force_color_ = false;
}

void GoveeH70D1Light::apply_power_brightness_(bool power, uint8_t brightness) {
  if (!this->sync_state_ || this->state_ == nullptr)
    return;
  const auto &rv = this->state_->remote_values;
  bool cur_on = rv.is_on();
  long cur_bri = lroundf(rv.get_brightness() * 100.0f);
  bool change_power = cur_on != power;
  bool change_bri = power && brightness >= 1 && cur_bri != brightness;
  if (!change_power && !change_bri)
    return;
  auto call = this->state_->make_call();
  call.set_transition_length(0);
  call.set_state(power);
  if (change_bri)
    call.set_brightness(brightness / 100.0f);
  call.perform();
  this->adopt_state_();
}

void GoveeH70D1Light::apply_color_(uint8_t r, uint8_t g, uint8_t b, uint16_t kelvin) {
  if (!this->sync_state_ || this->state_ == nullptr)
    return;
  Target cur = this->target_from_(this->state_->remote_values);
  auto call = this->state_->make_call();
  call.set_transition_length(0);
  if (kelvin >= KELVIN_MIN && kelvin <= KELVIN_MAX) {
    if (cur.kelvin == quantize_kelvin(kelvin))
      return;
    call.set_color_mode(light::ColorMode::COLOR_TEMPERATURE);
    call.set_color_temperature(1000000.0f / kelvin);
  } else if (r || g || b) {
    call.set_color_mode(light::ColorMode::RGB);
    call.set_rgb(r / 255.0f, g / 255.0f, b / 255.0f);
  } else {
    return;
  }
  call.perform();
  this->adopt_state_();
}

void GoveeH70D1Light::apply_scene_(bool scene_mode, uint16_t code) {
  int32_t dev = scene_mode ? (int32_t) code : 0;
  if (dev == this->device_scene_)
    return;
  this->device_scene_ = dev;
  if (!this->sync_state_ || this->state_ == nullptr)
    return;

  GoveeSceneEffect *match = nullptr;
  if (scene_mode) {
    for (auto *e : this->scenes_) {
      if (e->get_code() == code) {
        match = e;
        break;
      }
    }
    if (match == nullptr)
      ESP_LOGI(TAG, "Szene %u ist nicht als Effekt angelegt", code);
  }

  uint32_t active = this->state_->get_current_effect_index();
  if (match != nullptr) {
    // Effekt in Home Assistant anzeigen, ohne die Szene erneut zu senden
    this->suppress_play_ = true;
    this->quiet_stop_ = true;
    auto call = this->state_->make_call();
    call.set_effect(match->get_name());
    call.perform();
    this->suppress_play_ = false;
    this->quiet_stop_ = false;
  } else if (active != 0) {
    // Geraet zeigt etwas anderes als den Effekt in Home Assistant -> Effekt beenden
    this->quiet_stop_ = true;
    auto call = this->state_->make_call();
    call.set_effect((uint32_t) 0);
    call.perform();
    this->quiet_stop_ = false;
  }
}

// --- Zusammenspiel mit dem Segmentlicht -------------------------------------

void GoveeH70D1Light::segments_need_power() {
  if (this->state_ == nullptr)
    return;
  if (!this->sent_.valid || !this->sent_.on)
    this->send_frame(MSG_POWER, {1});
  if (!this->state_->remote_values.is_on()) {
    auto call = this->state_->make_call();
    call.set_transition_length(0);
    call.set_state(true);
    call.perform();
  }
  this->adopt_state_();
  this->sent_.on = true;
}

void GoveeH70D1Light::segments_released() {
  if (this->state_ == nullptr || !this->state_->remote_values.is_on())
    return;
  this->force_color_ = true;
  this->pending_ = this->target_from_(this->state_->remote_values);
  this->dirty_ = true;
}

void GoveeH70D1Segments::setup() {
  RAMAllocator<uint8_t> allocator;
  if (!this->internal_accessor_.allocate(allocator, this->num_segments_)) {
    this->mark_failed();
    return;
  }
  this->accessor_ = &this->internal_accessor_;
  this->sent_.assign(this->num_segments_, Color(0, 0, 0));
  if (this->parent_ != nullptr)
    this->parent_->set_segments(this);
}

void GoveeH70D1Segments::dump_config() {
  ESP_LOGCONFIG(TAG, "Govee H70D1 Segmente: %u, Mindestabstand %u ms", this->num_segments_,
                (unsigned) (this->min_interval_us_ / 1000));
}

void GoveeH70D1Segments::write_state(light::LightState *state) {
  if (this->parent_ == nullptr)
    return;
  if (zero_brightness(state)) {
    this->defer("fix_brightness", [state]() { fix_brightness(state); });
    this->mark_shown_();
    return;
  }
  bool on = state->current_values.is_on();
  if (!on) {
    if (this->was_on_) {
      this->was_on_ = false;
      this->sent_valid_ = false;
      ESP_LOGI(TAG, "Segmente aus - Hauptfarbe wiederherstellen");
      this->parent_->segments_released();
    }
    this->mark_shown_();
    return;
  }

  uint32_t now = micros();
  if (this->throttle_show_(now, this->last_refresh_, this->min_interval_us_))
    return;
  this->last_refresh_ = now;
  this->mark_shown_();

  if (!this->was_on_) {
    this->was_on_ = true;
    this->sent_valid_ = false;
    this->parent_->segments_need_power();
  }

  // Geaenderte Segmente nach Farbe gruppieren: ein Paket je Farbe mit Segmentmaske
  std::vector<uint8_t> packets;
  std::vector<bool> done(this->num_segments_, false);
  for (int32_t i = 0; i < this->num_segments_; i++) {
    Color c = this->internal_accessor_.get_raw(i);
    if (done[i] || (this->sent_valid_ && c == this->sent_[i]))
      continue;
    uint16_t mask = 0;
    for (int32_t j = i; j < this->num_segments_; j++) {
      if (done[j])
        continue;
      Color cj = this->internal_accessor_.get_raw(j);
      if (cj == c && !(this->sent_valid_ && cj == this->sent_[j])) {
        mask |= (1u << j);
        done[j] = true;
        this->sent_[j] = cj;
      }
    }
    std::vector<uint8_t> pkt{0x33, 0x05, 0x15, 0x01, c.r, c.g, c.b, 0, 0, 0, 0, 0,
                             (uint8_t) (mask & 0xFF), (uint8_t) (mask >> 8)};
    finish_packet(pkt);
    packets.insert(packets.end(), pkt.begin(), pkt.end());
  }
  this->sent_valid_ = true;
  if (!packets.empty())
    this->parent_->play_packets(packets);
}

}  // namespace govee_h70d1
}  // namespace esphome
