// The stand-in receiver's functions that log (relay_stand_in.h).
// receiver_upload.h signs with mbedtls_md_hmac(), which mbedtls declares only with this
#define MBEDTLS_DECLARE_PRIVATE_IDENTIFIERS
#include <algorithm>
#include <cinttypes>
#include <ctime>

#include "esphome/core/log.h"
#include "relay_stand_in.h"

namespace stand_in {

static const char *const TAG = "stand_in";

void setup(esphome::packet_interface::PeerPool *gliders, uint8_t threshold) {
  pool = gliders;
  repeats = threshold;
  list_pref = esphome::global_preferences->make_preference<DeviceList>(0x53544431, true);
  saved_pref = esphome::global_preferences->make_preference<SavedFlights>(0x53544631, true);
  if (!list_pref.load(&list) || list.magic != DeviceList::MAGIC)
    list = DeviceList{};
  if (!saved_pref.load(&saved) || saved.magic != SavedFlights::MAGIC || saved.count > MAX_SAVED)
    saved = SavedFlights{};
  load_pool();
  if (active()) {
    ESP_LOGI(TAG, "Standing in for the clubhouse receiver until %" PRIu32 ", %u gliders; %u flights to post",
             list.until, unsigned(list.count), unsigned(saved.count));
  } else if (saved.count != 0) {
    ESP_LOGI(TAG, "Not standing in; %u flights to post", unsigned(saved.count));
  }
}

void end(const char *why) {
  if (list.magic == 0)
    return;
  ESP_LOGI(TAG, "No longer standing in for the clubhouse receiver: %s", why);
  list = DeviceList{};
  list_pref.save(&list);
  esphome::global_preferences->sync();
  load_pool();
}

void check_expiry() {
  if (list.magic == DeviceList::MAGIC && receiver::clock_set() && uint32_t(::time(nullptr)) >= list.until)
    end("its time is up");
}

void apply_answer(int status, const std::string &body) {
  if (status == 403 || status == 401) {
    end(status == 403 ? "the Worker says so" : "the Worker refused the relay's key");
    return;
  }
  if (status != 200) {
    ESP_LOGW(TAG, "Worker answered %d for the device list", status);
    return;
  }
  auto doc = esphome::json::parse_json(body);
  DeviceList fresh{};
  fresh.magic = DeviceList::MAGIC;
  fresh.until = doc["stand_in_until"].as<uint32_t>();
  copy_text(fresh.club, sizeof(fresh.club), doc["club_name"].as<std::string>());
  for (JsonObject device : doc["gliders"].as<JsonArray>()) {
    if (fresh.count == MAX_GLIDERS)
      break;
    StoredGlider &glider = fresh.gliders[fresh.count];
    glider.address = device["address"].as<uint16_t>();
    if (glider.address == 0 || !esphome::parse_hex(device["key"].as<std::string>(), glider.key, sizeof(glider.key)))
      continue;
    copy_text(glider.registration, sizeof(glider.registration), device["registration"].as<std::string>());
    copy_text(glider.type, sizeof(glider.type), device["type"].as<std::string>());
    fresh.count++;
  }
  last_fetch_ms = esphome::millis();
  const bool changed = memcmp(&fresh, &list, sizeof(list)) != 0;
  const bool started = !active();
  list = fresh;
  if (changed) {
    list_pref.save(&list);
    esphome::global_preferences->sync();
    load_pool();
  }
  ESP_LOGI(TAG, "%s for the clubhouse receiver until %" PRIu32 ", %u gliders",
           started ? LOG_STR_LITERAL("Standing in") : LOG_STR_LITERAL("Still standing in"), list.until,
           unsigned(list.count));
}

bool on_summary(const receiver::Glider &glider, const uint8_t *data, size_t len, float rssi) {
  glider::Summary summary;
  if (!summary.decode(data, len)) {
    // A takeoff report: left alone, as posting it late would show an old flight as in progress
    return false;
  }
  if (find_saved(glider.address, summary.takeoff) >= 0) {
    ESP_LOGI(TAG, "%s summary %" PRIu32 " is saved; acknowledged again", glider.name.c_str(), summary.takeoff);
    return true;
  }
  const uint32_t now = esphome::millis();
  seen.erase(std::remove_if(seen.begin(), seen.end(),
                            [now](const Seen &entry) { return now - entry.last_ms > SEEN_FORGET_MS; }),
             seen.end());
  Seen *entry = nullptr;
  for (auto &candidate : seen) {
    if (candidate.address == glider.address && candidate.takeoff == summary.takeoff)
      entry = &candidate;
  }
  if (entry == nullptr) {
    if (seen.size() == MAX_SEEN)
      seen.erase(seen.begin());
    seen.push_back(Seen{glider.address, summary.takeoff, 0, now});
    entry = &seen.back();
  }
  entry->count++;
  entry->last_ms = now;
  // With a flight from this glider already held, the receiver is known not to be answering it
  const uint8_t needed = holding(glider.address) ? 1 : repeats;
  if (entry->count < needed) {
    ESP_LOGI(TAG, "%s summary %" PRIu32 " heard %u times, rssi %.0f", glider.name.c_str(), summary.takeoff,
             unsigned(entry->count), rssi);
    return false;
  }
  if (saved.count == MAX_SAVED) {
    ESP_LOGW(TAG, "No room for more flights; the oldest is dropped");
    memmove(&saved.flights[0], &saved.flights[1], sizeof(SavedFlight) * (MAX_SAVED - 1));
    saved.count--;
  }
  SavedFlight &flight = saved.flights[saved.count++];
  flight = SavedFlight{};
  flight.address = glider.address;
  copy_text(flight.registration, sizeof(flight.registration), glider.registration);
  copy_text(flight.type, sizeof(flight.type), glider.type);
  summary.encode(flight.summary);
  saved.magic = SavedFlights::MAGIC;
  memcpy(saved.club, list.club, sizeof(saved.club));
  // In flash before the glider is told it can forget the flight
  if (!saved_pref.save(&saved) || !esphome::global_preferences->sync()) {
    ESP_LOGE(TAG, "%s summary %" PRIu32 " could not be saved; not acknowledged", glider.name.c_str(), summary.takeoff);
    saved.count--;
    return false;
  }
  const unsigned heard = entry->count;
  seen.erase(std::remove_if(seen.begin(), seen.end(),
                            [&](const Seen &e) { return e.address == glider.address && e.takeoff == summary.takeoff; }),
             seen.end());
  ESP_LOGI(TAG, "%s summary %" PRIu32 " saved after %u times unanswered; %u flights to post", glider.name.c_str(),
           summary.takeoff, heard, unsigned(saved.count));
  return true;
}

bool finish_upload(int status) {
  upload.busy = false;
  if (!receiver::settled(status)) {
    ESP_LOGW(TAG, "Worker answered %d to a flight; it is posted again later", status);
    return false;
  }
  ESP_LOGI(TAG, "Flight posted: %s, Worker answered %d", upload.body.c_str(), status);
  memmove(&saved.flights[0], &saved.flights[1], sizeof(SavedFlight) * (MAX_SAVED - 1));
  saved.count--;
  saved_pref.save(&saved);
  esphome::global_preferences->sync();
  return saved.count != 0;
}

}  // namespace stand_in
