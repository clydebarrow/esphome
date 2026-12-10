#include "tracker_identity.h"

#include <cinttypes>
#include <cstring>

#include "esphome/components/logger/logger.h"
#include "esphome/core/application.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"

#ifdef USE_ZEPHYR
#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/storage/flash_map.h>

#include "identity_page.h"
#elif defined(USE_LOGGER_UART_SELECTION_USB_SERIAL_JTAG)
#include <driver/usb_serial_jtag.h>
#elif defined(USE_ESP32)
#include <driver/uart.h>
#endif

namespace esphome::tracker_identity {

ESPHOME_LOG_TAG(TAG, "tracker_identity");
// The size a club identity has always been stored with, so an update keeps it
static_assert(sizeof(TrackerIdentity::Stored) == 56);
static constexpr size_t MAX_LINE = 160;

#ifdef USE_ZEPHYR
// The logger's USB port, where the tracker page asks
static const device *const CDC_UART = DEVICE_DT_GET_OR_NULL(DT_NODELABEL(cdc_acm_uart0));

// Written by the set-up UF2 from the tracker page, which an update UF2 leaves alone
static bool load_identity_page(Identity &identity) {
  const flash_area *area;
  if (flash_area_open(FIXED_PARTITION_ID(identity_partition), &area) != 0)
    return false;
  uint8_t page[IDENTITY_PAGE_SIZE];
  const bool read = flash_area_read(area, 0, page, sizeof(page)) == 0;
  flash_area_close(area);
  return read && parse_identity_page(page, identity);
}
#endif

void TrackerIdentity::setup() {
#ifdef USE_ZEPHYR
  if (load_identity_page(this->identity_)) {
    this->set_ = this->identity_.is_club();
    this->flarm_only_ = !this->set_;
  }
#else
  this->pref_ = global_preferences->make_preference<Stored>(fnv1_hash("tracker_identity"), true);
  this->flarm_pref_ = global_preferences->make_preference<FlarmStored>(fnv1_hash("tracker_identity_flarm"), true);
  Stored stored{};
  FlarmStored flarm{};
  if (this->pref_.load(&stored) && stored.magic == MAGIC && stored.address != 0) {
    this->set_ = true;
    this->identity_.address = stored.address;
    memcpy(this->identity_.key, stored.key, KEY_SIZE);
    memcpy(this->identity_.registration, stored.registration, REGISTRATION_SIZE);
  } else if (this->flarm_pref_.load(&flarm) && flarm.magic == FLARM_MAGIC && flarm.flarm_address != 0 &&
             flarm.flarm_address <= MAX_FLARM_ADDRESS) {
    this->flarm_only_ = true;
    this->identity_.flarm_address = flarm.flarm_address;
    memcpy(this->identity_.registration, flarm.registration, REGISTRATION_SIZE);
  }
#endif
  if (this->identity_.registration[0] != '\0') {
    memcpy(this->name_, this->identity_.registration, sizeof(this->name_));
  } else if (this->flarm_only_) {
    snprintf(this->name_, sizeof(this->name_), "%06" PRIX32, this->identity_.flarm_address);
  }
#ifdef USE_TRACKER_IDENTITY_FLARM
  this->flarm_tx_pref_ = global_preferences->make_preference<FlarmTxStored>(fnv1_hash("tracker_flarm_tx"), true);
  FlarmTxStored flarm_tx{};
  if (this->flarm_tx_pref_.load(&flarm_tx) && flarm_tx.magic == FLARM_TX_MAGIC)
    this->flarm_tx_ = flarm_tx.enabled != 0;
#endif
  this->apply_();
}

// Gives the identity to the layers and components that use it. Without a club identity the tracker sends nothing on
// LoRa
void TrackerIdentity::apply_() {
  if (this->set_) {
    this->addressing_->set_address(this->identity_.address);
    this->encryption_->set_key(this->identity_.key);
  }
#ifdef USE_TRACKER_IDENTITY_GLIDER_TRACKER
  if (this->tracker_ != nullptr)
    this->tracker_->set_identified(this->set_);
#endif
#ifdef USE_TRACKER_IDENTITY_FLARM
  if (this->flarm_ != nullptr) {
    this->flarm_->set_transmit_enabled(this->flarm_tx_);
    if (this->set_ || this->flarm_only_) {
      this->flarm_->set_given_address(this->identity_.flarm_address);
      this->flarm_->set_registration(this->identity_.registration);
    }
  }
#endif
#ifdef USE_TRACKER_IDENTITY_BLE
  if (this->ble_ != nullptr && this->name_[0] != '\0') {
    // A Bluetooth name is at most 20 characters
    snprintf(this->ble_name_, sizeof(this->ble_name_), "%.14s FLARM", this->name_);
    this->ble_->set_name(this->ble_name_);
  }
#endif
}

int TrackerIdentity::read_(uint8_t *buffer, size_t size) {
#ifdef USE_ZEPHYR
  if (!device_is_ready(CDC_UART))
    return 0;
  int count = 0;
  while (size_t(count) < size && uart_poll_in(CDC_UART, &buffer[count]) == 0)
    count++;
  return count;
#elif defined(USE_LOGGER_UART_SELECTION_USB_SERIAL_JTAG)
  return usb_serial_jtag_read_bytes(buffer, size, 0);
#elif defined(USE_ESP32)
  return uart_read_bytes(logger::global_logger->get_uart_num(), buffer, size, 0);
#else
  return 0;
#endif
}

void TrackerIdentity::answer_(const std::string &text) {
#ifdef USE_ZEPHYR
  if (!device_is_ready(CDC_UART))
    return;
  for (char c : text)
    uart_poll_out(CDC_UART, static_cast<unsigned char>(c));
#elif defined(USE_LOGGER_UART_SELECTION_USB_SERIAL_JTAG)
  usb_serial_jtag_write_bytes(text.data(), text.size(), pdMS_TO_TICKS(50));
#elif defined(USE_ESP32)
  uart_write_bytes(logger::global_logger->get_uart_num(), text.data(), text.size());
#endif
}

void TrackerIdentity::loop() {
  uint8_t buffer[64];
  const int count = this->read_(buffer, sizeof(buffer));
  for (int i = 0; i < count; i++) {
    const char c = char(buffer[i]);
    if (c == '\r' || c == '\n') {
      if (!this->line_.empty())
        this->handle_line_(this->line_);
      this->line_.clear();
    } else if (this->line_.size() < MAX_LINE) {
      this->line_ += c;
    }
  }
}

void TrackerIdentity::handle_line_(const std::string &line) {
  if (line == "ID") {
    char mac[MAC_ADDRESS_PRETTY_BUFFER_SIZE];
    get_mac_address_pretty_into_buffer(mac);
    uint32_t flarm = 0;
    int flarm_tx = -1;
#ifdef USE_TRACKER_IDENTITY_FLARM
    if (this->flarm_ != nullptr) {
      flarm = this->flarm_->get_own_address();
      if (flarm != 0)
        flarm_tx = this->flarm_tx_;
    }
#endif
    this->answer_(id_line(App.get_name().c_str(), uint32_t(App.get_build_time()),
                          this->set_ || this->flarm_only_ ? &this->identity_ : nullptr, mac, flarm, flarm_tx));
    return;
  }
  if (line.starts_with("SET ")) {
    this->handle_set_(line.substr(4));
  } else if (line.starts_with("FLARM ")) {
    this->handle_flarm_(line.substr(6));
  } else if (line == "CLEAR") {
    this->handle_clear_();
  } else if (line.starts_with("FLARMTX ")) {
    this->handle_flarm_tx_(line.substr(8));
  }
}

// Kept through updates, SET and CLEAR, and used at once
void TrackerIdentity::handle_flarm_tx_(const std::string &args) {
#ifdef USE_TRACKER_IDENTITY_FLARM
  bool enabled;
  if (this->flarm_ == nullptr || this->flarm_->get_own_address() == 0) {
    this->answer_("FLARMTX ERR this tracker does not send FLARM\r\n");
    return;
  }
  if (!parse_flarm_tx(args, enabled)) {
    this->answer_("FLARMTX ERR usage: FLARMTX ON|OFF\r\n");
    return;
  }
  const FlarmTxStored stored{FLARM_TX_MAGIC, enabled};
  if (!this->flarm_tx_pref_.save(&stored) || !global_preferences->sync()) {
    this->answer_("FLARMTX ERR the setting could not be saved\r\n");
    return;
  }
  this->flarm_tx_ = enabled;
  this->flarm_->set_transmit_enabled(enabled);
  ESP_LOGI(TAG, "Sending FLARM turned %s", enabled ? LOG_STR_LITERAL("on") : LOG_STR_LITERAL("off"));
  this->answer_("FLARMTX OK\r\n");
#else
  this->answer_("FLARMTX ERR this tracker does not send FLARM\r\n");
#endif
}

void TrackerIdentity::handle_set_(const std::string &args) {
#ifdef USE_ZEPHYR
  this->answer_("SET ERR set up from the tracker page, which writes the identity into the firmware file\r\n");
#else
  Identity identity;
  if (const char *error = parse_set(args, identity)) {
    this->answer_(std::string("SET ERR ") + error + "\r\n");
    return;
  }
  Stored stored{MAGIC, identity.address, {}, {}};
  memcpy(stored.key, identity.key, KEY_SIZE);
  memcpy(stored.registration, identity.registration, sizeof(stored.registration));
  if (!this->pref_.save(&stored) || !global_preferences->sync()) {
    this->answer_("SET ERR the identity could not be saved\r\n");
    return;
  }
  ESP_LOGI(TAG, "Identity set: %s at 0x%04X; restarting to use it", identity.registration, identity.address);
  this->answer_("SET OK\r\n");
  // Bluetooth takes its name only as it starts, so the whole identity is applied by a restart
  this->set_timeout(500, []() { App.safe_reboot(); });
#endif
}

void TrackerIdentity::handle_flarm_(const std::string &args) {
#ifdef USE_ZEPHYR
  this->answer_("FLARM ERR set up from the tracker page, which writes the identity into the firmware file\r\n");
#else
  // A club identity, with the LoRa key, is changed only by SET
  if (this->set_) {
    this->answer_("FLARM ERR this tracker is set up for the club\r\n");
    return;
  }
  Identity identity;
  if (const char *error = parse_flarm(args, identity)) {
    this->answer_(std::string("FLARM ERR ") + error + "\r\n");
    return;
  }
  FlarmStored stored{FLARM_MAGIC, identity.flarm_address, {}};
  memcpy(stored.registration, identity.registration, sizeof(stored.registration));
  if (!this->flarm_pref_.save(&stored) || !global_preferences->sync()) {
    this->answer_("FLARM ERR the identity could not be saved\r\n");
    return;
  }
  ESP_LOGI(TAG, "FLARM-only identity set: %06" PRIX32 " %s; restarting to use it", identity.flarm_address,
           identity.registration);
  this->answer_("FLARM OK\r\n");
  this->set_timeout(500, []() { App.safe_reboot(); });
#endif
}

// Removes both kinds of identity, so the tracker is as one never set up
void TrackerIdentity::handle_clear_() {
#ifdef USE_ZEPHYR
  this->answer_("CLEAR ERR cleared from the tracker page, which writes an erased identity into the firmware file\r\n");
#else
  Stored stored{};
  FlarmStored flarm{};
  if (!this->pref_.save(&stored) || !this->flarm_pref_.save(&flarm) || !global_preferences->sync()) {
    this->answer_("CLEAR ERR the identity could not be cleared\r\n");
    return;
  }
  ESP_LOGI(TAG, "Identity cleared; restarting");
  this->answer_("CLEAR OK\r\n");
  this->set_timeout(500, []() { App.safe_reboot(); });
#endif
}

void TrackerIdentity::dump_config() {
  if (this->set_) {
    ESP_LOGCONFIG(TAG, "Tracker identity: %s at 0x%04X", this->identity_.registration, this->identity_.address);
  } else if (this->flarm_only_) {
    ESP_LOGCONFIG(TAG, "Tracker identity: FLARM only, %s; nothing is sent on LoRa", this->name_);
  } else {
    ESP_LOGCONFIG(TAG, "Tracker identity: not set, so nothing is sent on LoRa");
  }
}

}  // namespace esphome::tracker_identity
