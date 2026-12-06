#pragma once
// The tug relay as a stand-in for the clubhouse receiver (tug-relay-stand-in.yaml), while Admin has made it one. It
// answers gliders on the clubhouse address, but only for a summary the receiver has left unanswered: one heard
// `repeats` times, or once from a glider whose earlier flight it still holds. It saves that summary to flash,
// acknowledges it, and posts it to the Worker when it next has Wi-Fi. The gliders and their keys come from the Worker's
// device list and are kept in flash until the stand-in ends, so the relay can answer after a start away from Wi-Fi.
// The functions that log are in relay_stand_in.cpp.

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "esphome/components/json/json_util.h"
#include "esphome/components/packet_interface/basic_addressing.h"
#include "esphome/core/hal.h"
#include "esphome/core/helpers.h"
#include "esphome/core/preferences.h"

#include "glider_packets.h"
#include "receiver_upload.h"

namespace stand_in {

static constexpr size_t MAX_GLIDERS = 32;
static constexpr size_t MAX_SAVED = 32;
static constexpr size_t REGISTRATION_SIZE = 16;
static constexpr size_t TYPE_SIZE = 24;
static constexpr size_t CLUB_SIZE = 64;
/// A summary not heard again for this long is forgotten
static constexpr uint32_t SEEN_FORGET_MS = 30 * 60 * 1000;
static constexpr size_t MAX_SEEN = 64;

/// The gliders, as kept in flash while the stand-in lasts
struct StoredGlider {
  uint16_t address;
  char registration[REGISTRATION_SIZE];
  char type[TYPE_SIZE];
  uint8_t key[32];
};
struct DeviceList {
  static constexpr uint32_t MAGIC = 0x31445453;  // "STD1"
  uint32_t magic;
  /// Unix time the stand-in ends, from the Worker
  uint32_t until;
  char club[CLUB_SIZE];
  uint8_t count;
  StoredGlider gliders[MAX_GLIDERS];
};

/// A summary that was acknowledged and is not yet posted
struct SavedFlight {
  uint16_t address;
  char registration[REGISTRATION_SIZE];
  char type[TYPE_SIZE];
  uint8_t summary[glider::Summary::SIZE];
};
struct SavedFlights {
  static constexpr uint32_t MAGIC = 0x31465453;  // "STF1"
  uint32_t magic;
  /// The club's name when the last was saved, which the Worker needs after the stand-in ends too
  char club[CLUB_SIZE];
  uint8_t count;
  SavedFlight flights[MAX_SAVED];
};

/// A summary heard, and how often, in RAM only
struct Seen {
  uint16_t address;
  uint32_t takeoff;
  uint16_t count;
  uint32_t last_ms;
};

/// The post in progress, and the device list request
struct Post {
  bool busy{false};
  std::string body;
  std::string signature;
};

inline uint8_t repeats = 12;
inline esphome::packet_interface::PeerPool *pool = nullptr;
inline esphome::ESPPreferenceObject list_pref;
inline esphome::ESPPreferenceObject saved_pref;
inline DeviceList list{};
inline SavedFlights saved{};
inline std::vector<Seen> seen;
inline Post upload;
inline Post fetch;
/// millis() of the last device list the Worker gave, 0 for none since the start
inline uint32_t last_fetch_ms = 0;

inline bool active() { return list.magic == DeviceList::MAGIC && list.count != 0; }
inline bool busy() { return upload.busy || fetch.busy; }

inline void copy_text(char *out, size_t size, const std::string &text) {
  strncpy(out, text.c_str(), size - 1);
  out[size - 1] = 0;
}

/// Gives each glider in the list a slot in the pool, and frees the rest
inline void load_pool() {
  pool->clear();
  for (auto &glider : receiver::pool_gliders)
    glider.address = 0;
  if (!active())
    return;
  for (uint8_t i = 0; i != list.count; i++) {
    const StoredGlider &stored = list.gliders[i];
    const int slot = pool->assign(stored.address, stored.key);
    if (slot < 0)
      continue;
    auto &glider = receiver::pool_gliders[slot];
    glider.address = stored.address;
    glider.registration = stored.registration;
    glider.name = stored.registration;
    glider.type = stored.type;
  }
}

/// Reads the device list and the saved flights from flash, at start-up
void setup(esphome::packet_interface::PeerPool *gliders, uint8_t threshold);

/// Forgets the gliders and their keys; the flights still to post are kept
void end(const char *why);

/// Ends the stand-in once its time is up, by the relay's clock
void check_expiry();

/// The Worker's answer to the device list request
void apply_answer(int status, const std::string &body);

/// Whether a flight from this glider is saved and not yet posted
inline bool holding(uint16_t address) {
  for (uint8_t i = 0; i != saved.count; i++) {
    if (saved.flights[i].address == address)
      return true;
  }
  return false;
}

inline int find_saved(uint16_t address, uint32_t takeoff) {
  for (uint8_t i = 0; i != saved.count; i++) {
    glider::Summary summary;
    if (saved.flights[i].address == address && summary.decode(saved.flights[i].summary, glider::Summary::SIZE) &&
        summary.takeoff == takeoff)
      return i;
  }
  return -1;
}

/**
 * A packet from a glider in the pool. Returns true when the summary should be acknowledged now: it was heard often
 * enough, and is saved in flash.
 */
bool on_summary(const receiver::Glider &glider, const uint8_t *data, size_t len, float rssi);

/// Starts the post of the oldest saved flight; false if there is none
inline bool prepare_upload(const std::string &key) {
  if (saved.count == 0)
    return false;
  const SavedFlight &flight = saved.flights[0];
  glider::Summary summary;
  summary.decode(flight.summary, glider::Summary::SIZE);
  receiver::Glider glider;
  glider.registration = flight.registration;
  glider.type = flight.type;
  upload.busy = true;
  upload.body = receiver::flight_json(saved.club, glider, summary);
  upload.signature = receiver::sign(key, upload.body);
  return true;
}

/// The Worker's answer to the post of the oldest saved flight; true if there may be another to post
bool finish_upload(int status);

}  // namespace stand_in
