#pragma once

#include <string>

#include "esphome/components/json/json_util.h"
#include "esphome/components/wifi_networks/wifi_networks.h"
#include "esphome/core/component.h"
#include "esphome/core/helpers.h"
#include "esphome/core/preferences.h"

#include "receiver_command.h"

namespace esphome::receiver_identity {

/**
 * The clubhouse receiver's key and Worker URL, kept in flash apart from the firmware, so one build serves every
 * deployment. Answers ID, KEY, WIFI and CLEAR on the logger's serial port, and keeps the club name and the Wi-Fi
 * networks from the Worker's device list. Without a key the receiver posts and fetches nothing.
 */
class ReceiverIdentity : public Component {
 public:
  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::DATA; }

  void set_wifi_networks(wifi_networks::WifiNetworks *networks) { this->wifi_networks_ = networks; }
  void set_seed(const char *key, const char *url) {
    this->seed_key_ = key;
    this->seed_url_ = url;
  }
  void add_seed_network(const char *ssid, const char *password, int priority);

  /// True once a key and URL are held
  bool is_set() const { return this->set_; }
  const std::string &get_key() const { return this->key_; }
  /// The Worker's address, without a trailing slash
  const std::string &get_url() const { return this->url_; }
  /// The Worker's address followed by path
  std::string url_for(const char *path) const { return this->url_ + path; }
  /// The club's name from the last device list; empty before one arrives
  const std::string &get_club_name() const { return this->club_name_; }
  /// Takes the club name, and the Wi-Fi networks if they are newer than those held, from the device list answer.
  void apply_device_list(JsonObject root);

  /// The stored form: a magic word marks it as written
  struct Stored {
    uint32_t magic;
    char key[KEY_LENGTH + 1];
    char url[MAX_URL_LENGTH + 1];
  };
  static constexpr uint32_t MAGIC = 0x31444952;  // "RID1"

 protected:
  void handle_line_(const std::string &line);
  void handle_key_(const std::string &args);
  void handle_wifi_(const std::string &args);
  void handle_clear_();
  bool save_(const std::string &key, const std::string &url);
  void answer_(const std::string &text);
  int read_(uint8_t *buffer, size_t size);

  wifi_networks::WifiNetworks *wifi_networks_{nullptr};
  ESPPreferenceObject pref_;
  bool set_{false};
  std::string key_;
  std::string url_;
  std::string club_name_;
  const char *seed_key_{nullptr};
  const char *seed_url_{nullptr};
  wifi_networks::DeploymentList seed_networks_{};
  std::string line_;
  // Reads every pass while a line is coming in, so the small receive buffer does not overflow
  HighFrequencyLoopRequester high_freq_;
};

}  // namespace esphome::receiver_identity
