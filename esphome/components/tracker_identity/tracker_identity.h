#pragma once

#include <string>

#include "esphome/core/component.h"
#include "esphome/core/defines.h"
#include "esphome/core/preferences.h"

#include "esphome/components/packet_interface/basic_addressing.h"
#include "esphome/components/packet_interface/xxtea_encryption.h"

#include "identity_command.h"

#ifdef USE_TRACKER_IDENTITY_FLARM
#include "esphome/components/flarm_receiver/flarm_receiver.h"
#endif
#ifdef USE_TRACKER_IDENTITY_GLIDER_TRACKER
#include "esphome/components/glider_tracker/glider_tracker.h"
#endif
#ifdef USE_TRACKER_IDENTITY_BLE
#include "esphome/components/esp32_ble/ble.h"
#endif

namespace esphome::tracker_identity {

/**
 * The tracker's identity, kept apart from the firmware, so one build serves every tracker of a board type and an
 * update leaves the identity alone: in preferences, written with SET or FLARM, on ESP32; in its own flash page, written
 * by the set-up UF2, on nRF52. Answers ID, SET, FLARM and CLEAR on the logger's serial port.
 *
 * A club identity gives the LoRa address and key. A FLARM-only identity gives only the address sent on FLARM, so the
 * tracker sends nothing on LoRa, as without an identity.
 */
class TrackerIdentity : public Component {
 public:
  void setup() override;
  void loop() override;
  void dump_config() override;
  // Before the radio's layers, the tracker and Bluetooth start, which take what it sets
  float get_setup_priority() const override { return setup_priority::BUS + 10.0f; }

  void set_addressing(packet_interface::BasicAddressing *addressing) { this->addressing_ = addressing; }
  void set_encryption(packet_interface::XxteaEncryption *encryption) { this->encryption_ = encryption; }
#ifdef USE_TRACKER_IDENTITY_FLARM
  void set_flarm(flarm_receiver::FlarmReceiver *flarm) { this->flarm_ = flarm; }
#endif
#ifdef USE_TRACKER_IDENTITY_GLIDER_TRACKER
  void set_glider_tracker(glider_tracker::GliderTracker *tracker) { this->tracker_ = tracker; }
#endif
#ifdef USE_TRACKER_IDENTITY_BLE
  void set_ble(esp32_ble::ESP32BLE *ble) { this->ble_ = ble; }
#endif

  /// True with a club identity
  bool is_set() const { return this->set_; }
  bool is_flarm_only() const { return this->flarm_only_; }
  const char *registration() const { return this->set_ || this->flarm_only_ ? this->identity_.registration : ""; }
  /// The registration, or for a FLARM-only identity without one its FLARM address in hex; empty without an identity
  const char *name() const { return this->name_; }

  /// The stored form of a club identity: a magic word marks it as written
  struct Stored {
    uint32_t magic;
    uint16_t address;
    uint8_t key[KEY_SIZE];
    char registration[REGISTRATION_SIZE + 1];
  };
  static constexpr uint32_t MAGIC = 0x32444947;  // "GID2", as the CubeCell's
  /// The stored form of a FLARM-only identity, kept apart so that a club identity's form is unchanged
  struct FlarmStored {
    uint32_t magic;
    uint32_t flarm_address;
    char registration[REGISTRATION_SIZE + 1];
  };
  static constexpr uint32_t FLARM_MAGIC = 0x31464947;  // "GIF1"
  /// Whether to send FLARM, apart from the identity so that SET and CLEAR keep it; sending is on until it is stored
  struct FlarmTxStored {
    uint32_t magic;
    uint8_t enabled;
  };
  static constexpr uint32_t FLARM_TX_MAGIC = 0x31585447;  // "GTX1"

 protected:
  void apply_();
  void handle_line_(const std::string &line);
  void handle_set_(const std::string &args);
  void handle_flarm_(const std::string &args);
  void handle_clear_();
  void handle_flarm_tx_(const std::string &args);
  void answer_(const std::string &text);
  int read_(uint8_t *buffer, size_t size);

  packet_interface::BasicAddressing *addressing_{nullptr};
  packet_interface::XxteaEncryption *encryption_{nullptr};
#ifdef USE_TRACKER_IDENTITY_FLARM
  flarm_receiver::FlarmReceiver *flarm_{nullptr};
#endif
#ifdef USE_TRACKER_IDENTITY_GLIDER_TRACKER
  glider_tracker::GliderTracker *tracker_{nullptr};
#endif
#ifdef USE_TRACKER_IDENTITY_BLE
  esp32_ble::ESP32BLE *ble_{nullptr};
  // The name Bluetooth keeps a pointer to
  char ble_name_[REGISTRATION_SIZE + 8]{};
#endif
#ifndef USE_ZEPHYR
  ESPPreferenceObject pref_;
  ESPPreferenceObject flarm_pref_;
#endif
#ifdef USE_TRACKER_IDENTITY_FLARM
  ESPPreferenceObject flarm_tx_pref_;
  bool flarm_tx_{true};
#endif
  Identity identity_{};
  bool set_{false};
  bool flarm_only_{false};
  char name_[REGISTRATION_SIZE + 1]{};
  std::string line_;
};

}  // namespace esphome::tracker_identity
