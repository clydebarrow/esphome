#include "receiver_identity.h"

#include <cstring>

#include "esphome/components/logger/logger.h"
#include "esphome/core/application.h"
#include "esphome/core/log.h"

#if defined(USE_LOGGER_UART_SELECTION_USB_SERIAL_JTAG)
#include <driver/usb_serial_jtag.h>
#elif defined(USE_ESP32)
#include <driver/uart.h>
#endif

namespace esphome::receiver_identity {

ESPHOME_LOG_TAG(TAG, "receiver_identity");
// "WIFI ADD" with a 32-byte SSID and a 63-byte password in hex is about 210 characters
static constexpr size_t MAX_LINE = 256;
static constexpr uint32_t NOT_SET_UP_INTERVAL_MS = 60000;

static void copy_string(char *dest, size_t size, const std::string &src) {
  const size_t length = std::min(src.size(), size - 1);
  memcpy(dest, src.data(), length);
  dest[length] = 0;
}

void ReceiverIdentity::add_seed_network(const char *ssid, const char *password, int priority) {
  wifi_networks::add_deployment_network(this->seed_networks_, ssid, strlen(ssid), password, strlen(password), priority);
}

void ReceiverIdentity::setup() {
  this->pref_ = global_preferences->make_preference<Stored>(fnv1_hash("receiver_identity"), true);
  Stored stored{};
  if (this->pref_.load(&stored) && stored.magic == MAGIC) {
    stored.key[KEY_LENGTH] = 0;
    stored.url[MAX_URL_LENGTH] = 0;
    this->key_ = stored.key;
    this->url_ = stored.url;
    this->set_ = valid_key(this->key_) && valid_url(this->url_);
  }
  // The seed is for a receiver installed before its key was kept in flash: used once, then kept like one set over
  // serial
  if (!this->set_ && this->seed_key_ != nullptr) {
    if (this->save_(this->seed_key_, this->seed_url_)) {
      ESP_LOGI(TAG, "Key and URL taken from the firmware");
      if (this->wifi_networks_ != nullptr && this->seed_networks_.count != 0)
        this->wifi_networks_->set_deployment_networks(this->seed_networks_, true);
    }
  }
  this->set_interval(NOT_SET_UP_INTERVAL_MS, [this]() {
    if (!this->set_) {
      ESP_LOGW(TAG, "Not set up");
    }
  });
}

void ReceiverIdentity::dump_config() {
  ESP_LOGCONFIG(TAG,
                "Receiver identity:\n"
                "  Set: %s\n"
                "  URL: %s",
                YESNO(this->set_), this->url_.c_str());
}

bool ReceiverIdentity::save_(const std::string &key, const std::string &url) {
  if (!valid_key(key) || !valid_url(url))
    return false;
  Stored stored{};
  stored.magic = MAGIC;
  copy_string(stored.key, sizeof(stored.key), key);
  copy_string(stored.url, sizeof(stored.url), url);
  if (!this->pref_.save(&stored) || !global_preferences->sync())
    return false;
  this->key_ = key;
  this->url_ = url;
  this->set_ = true;
  return true;
}

void ReceiverIdentity::apply_device_list(JsonObject root) {
  if (root["club_name"].is<const char *>())
    this->club_name_ = root["club_name"].as<std::string>();
  if (this->wifi_networks_ == nullptr || !root["wifi_networks"].is<JsonArray>())
    return;
  wifi_networks::DeploymentList list{};
  if (!wifi_networks::set_deployment_updated(list, root["wifi_networks_updated"] | ""))
    return;
  for (JsonObject item : root["wifi_networks"].as<JsonArray>()) {
    const std::string ssid = item["ssid"] | "";
    const std::string password = item["password"] | "";
    if (const char *error = wifi_networks::add_deployment_network(list, ssid.data(), ssid.size(), password.data(),
                                                                  password.size(), item["priority"] | 10)) {
      ESP_LOGW(TAG, "Wi-Fi network " LOG_SECRET("'%s'") " left out: %s", ssid.c_str(), error);
    }
  }
  if (this->wifi_networks_->set_deployment_networks(list)) {
    ESP_LOGI(TAG, "Wi-Fi networks updated %s", list.updated);
  }
}

int ReceiverIdentity::read_(uint8_t *buffer, size_t size) {
#if defined(USE_LOGGER_UART_SELECTION_USB_SERIAL_JTAG)
  return usb_serial_jtag_read_bytes(buffer, size, 0);
#elif defined(USE_ESP32)
  return uart_read_bytes(logger::global_logger->get_uart_num(), buffer, size, 0);
#else
  return 0;
#endif
}

void ReceiverIdentity::answer_(const std::string &text) {
#if defined(USE_LOGGER_UART_SELECTION_USB_SERIAL_JTAG)
  usb_serial_jtag_write_bytes(text.data(), text.size(), pdMS_TO_TICKS(50));
#elif defined(USE_ESP32)
  uart_write_bytes(logger::global_logger->get_uart_num(), text.data(), text.size());
#endif
}

void ReceiverIdentity::loop() {
  uint8_t buffer[64];
  int count;
  while ((count = this->read_(buffer, sizeof(buffer))) > 0) {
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
  this->high_freq_.set(!this->line_.empty());
}

void ReceiverIdentity::handle_line_(const std::string &line) {
  if (line == "ID") {
    char mac[MAC_ADDRESS_PRETTY_BUFFER_SIZE];
    get_mac_address_pretty_into_buffer(mac);
    const size_t networks = this->wifi_networks_ != nullptr ? this->wifi_networks_->get_deployment_networks().count : 0;
    this->answer_(
        id_line(App.get_name().c_str(), uint32_t(App.get_build_time()), this->set_, this->url_.c_str(), mac, networks));
  } else if (line.starts_with("KEY ")) {
    this->handle_key_(line.substr(4));
  } else if (line.starts_with("WIFI ")) {
    this->handle_wifi_(line.substr(5));
  } else if (line == "CLEAR") {
    this->handle_clear_();
  }
}

void ReceiverIdentity::handle_key_(const std::string &args) {
  std::string key, url;
  if (const char *error = parse_key(args, key, url)) {
    this->answer_(std::string("KEY ERR ") + error + "\r\n");
    return;
  }
  if (!this->save_(key, url)) {
    this->answer_("KEY ERR the key could not be saved\r\n");
    return;
  }
  ESP_LOGI(TAG, "Key set for %s", this->url_.c_str());
  this->answer_("KEY OK\r\n");
}

void ReceiverIdentity::handle_wifi_(const std::string &args) {
  if (this->wifi_networks_ == nullptr) {
    this->answer_("WIFI ERR this build keeps no Wi-Fi networks\r\n");
    return;
  }
  // A list set here counts as never updated, so any list from the Worker replaces it
  wifi_networks::DeploymentList list{};
  if (args == "CLEAR") {
    this->wifi_networks_->set_deployment_networks(list, true);
    ESP_LOGI(TAG, "Wi-Fi networks cleared");
    this->answer_("WIFI OK\r\n");
    return;
  }
  if (!args.starts_with("ADD ")) {
    this->answer_("WIFI ERR usage: WIFI CLEAR, or WIFI ADD <priority> <ssid hex> <password hex or ->\r\n");
    return;
  }
  int priority;
  std::string ssid, password;
  const char *error = parse_wifi_add(args.substr(4), priority, ssid, password);
  if (error == nullptr) {
    list = this->wifi_networks_->get_deployment_networks();
    list.updated[0] = 0;
    error = wifi_networks::add_deployment_network(list, ssid.data(), ssid.size(), password.data(), password.size(),
                                                  priority);
  }
  if (error != nullptr) {
    this->answer_(std::string("WIFI ERR ") + error + "\r\n");
    return;
  }
  this->wifi_networks_->set_deployment_networks(list, true);
  ESP_LOGI(TAG, "Wi-Fi network " LOG_SECRET("'%s'") " added", ssid.c_str());
  this->answer_("WIFI OK\r\n");
}

void ReceiverIdentity::handle_clear_() {
  Stored stored{};
  if (!this->pref_.save(&stored) || !global_preferences->sync()) {
    this->answer_("CLEAR ERR the key could not be cleared\r\n");
    return;
  }
  this->set_ = false;
  this->key_.clear();
  this->url_.clear();
  this->club_name_.clear();
  if (this->wifi_networks_ != nullptr)
    this->wifi_networks_->set_deployment_networks(wifi_networks::DeploymentList{}, true);
  ESP_LOGI(TAG, "Key, URL and Wi-Fi networks cleared");
  this->answer_("CLEAR OK\r\n");
}

}  // namespace esphome::receiver_identity
