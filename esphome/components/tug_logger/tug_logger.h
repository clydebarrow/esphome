#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>

#include "esphome/components/binary_sensor/binary_sensor.h"
#include "esphome/components/sensor/sensor.h"
#include "esphome/components/time/real_time_clock.h"
#include "esphome/core/component.h"
#include "esphome/core/defines.h"
#include "esphome/core/helpers.h"

#include "flight_detector.h"
#include "position_packet.h"
#include "tow_link.h"
#ifdef USE_TUG_LOGGER_POSITION_LINK
#include "esphome/components/packet_interface/packet_interface.h"
#endif
#include "tow_store.h"

#ifdef USE_TUG_LOGGER_SKYECHO
#include "esphome/components/skyecho/skyecho.h"
#endif
#ifdef USE_TUG_LOGGER_GPS
#include "esphome/components/gps/gps.h"
#endif
#ifdef USE_TUG_LOGGER_WIFI_NETWORKS
#include "esphome/components/wifi_networks/wifi_networks.h"
#endif

#ifdef USE_TUG_LOGGER_UPLOAD_LINK
namespace esphome::packet_interface {
class BasicAddressing;
class XxteaEncryption;
}  // namespace esphome::packet_interface
#endif

namespace esphome::tug_logger {

enum class GpsSource : uint8_t {
  GPS_SOURCE_NONE,
  GPS_SOURCE_SKYECHO,
  GPS_SOURCE_NMEA,
};

/// Where a pressure altitude is from (PositionSample::pressure_source).
enum class PressureSource : uint8_t {
  PRESSURE_SOURCE_NONE,
  PRESSURE_SOURCE_SKYECHO,
  /// The display's own barometer (pressure_id)
  PRESSURE_SOURCE_BARO,
};

enum class FirmwareState : uint8_t {
  FIRMWARE_STATE_IDLE,
  FIRMWARE_STATE_CHECKING,
  FIRMWARE_STATE_CURRENT,
  FIRMWARE_STATE_AVAILABLE,
  FIRMWARE_STATE_FAILED,
  /// The LoRa link says there is an update; installing it needs the internet
  FIRMWARE_STATE_NEEDS_INTERNET,
};

/// What the server offered: a link that expires, and the image's MD5 for the OTA to check.
struct FirmwareOffer {
  std::string url;
  std::string md5;
  /// UTC seconds; 0 if not known.
  time_t built{0};
  time_t uploaded{0};
  std::string message;
};

/// An update found by the tug's own checks, at power up and every few hours, for a notice to the operator.
struct UpdateNotice {
  bool available{false};
  /// UTC seconds; 0 if not known.
  time_t built{0};
  time_t uploaded{0};
  bool operator==(const UpdateNotice &other) const {
    return this->available == other.available && this->built == other.built && this->uploaded == other.uploaded;
  }
  bool operator!=(const UpdateNotice &other) const { return !(*this == other); }
};

/// A time as the device shows it: in its own time zone, to the minute.
std::string local_time_text(time_t epoch);

/// Detects flights from a SkyEcho or an NMEA GPS, keeps tows on the SD card for the pilot to review, and uploads the
/// confirmed ones. A tow is uploaded only while the network in use is not a SkyEcho, which has no internet.
class TugLogger : public Component
#ifdef USE_TUG_LOGGER_GPS
    ,
                  public gps::GPSListener
#endif
{
 public:
  explicit TugLogger(const char *card_path) : card_path_(card_path), store_(card_path) {}

  void setup() override;
  void loop() override;
  void dump_config() override;
  void on_safe_shutdown() override;
  float get_setup_priority() const override { return setup_priority::AFTER_WIFI; }

  void set_time(time::RealTimeClock *time) { this->time_ = time; }
  void set_external_power(binary_sensor::BinarySensor *sensor) { this->external_power_ = sensor; }
  void set_battery(sensor::Sensor *sensor) { this->battery_ = sensor; }
  /// A barometer in the display, in hPa: it is used before the SkyEcho's pressure altitude.
  void set_pressure_sensor(sensor::Sensor *sensor);
#ifdef USE_TUG_LOGGER_SKYECHO
  void set_skyecho(skyecho::SkyEcho *skyecho) { this->skyecho_ = skyecho; }
#endif
#ifdef USE_TUG_LOGGER_WIFI_NETWORKS
  void set_wifi_networks(wifi_networks::WifiNetworks *networks) { this->wifi_networks_ = networks; }
  wifi_networks::WifiNetworks *get_wifi_networks() { return this->wifi_networks_; }
#endif
#ifdef USE_TUG_LOGGER_GPS
  void on_update(const gps::GPSData &data) override;
#endif
  /// A fix from a GPS other than the SkyEcho: an NMEA receiver, or the LoRa relay's own GNSS. Used while the SkyEcho
  /// gives none. Call it only with a valid location.
  void set_backup_fix(bool speed_valid, float speed_mps, bool altitude_valid, float altitude_m);
  /// Where the backup GPS fix is, for the position reports, with set_backup_fix
  void set_backup_location(double lat, double lon, bool course_valid, float course_deg, uint8_t satellites);
#ifdef USE_TUG_LOGGER_POSITION_LINK
  /// The tug's position is broadcast over this link for the live map, as a glider tracker's is
  void set_position_link(packet_interface::PacketInterface *link) { this->position_link_ = link; }
#endif
  void set_takeoff_speed(float speed) { this->settings_.takeoff_speed_mps = speed; }
  void set_takeoff_confirm(uint32_t ms) { this->settings_.takeoff_confirm_ms = ms; }
  void set_landing_speed(float speed) { this->settings_.landing_speed_mps = speed; }
  void set_landing_confirm(uint32_t ms) { this->settings_.landing_confirm_ms = ms; }
  void set_shutdown_window(uint32_t ms) { this->shutdown_window_ms_ = ms; }
  void set_upload_url(const char *url) { this->upload_url_ = url; }
#ifdef USE_TUG_LOGGER_UPLOAD_LINK
  /// Tows go over this link, to a receiver that posts them, while there is no internet
  void set_upload_link(packet_interface::PacketInterface *link) { this->tow_link_ = std::make_unique<TowLink>(link); }
  /// The link's addressing and encryption, given the address and key from the tug file at start-up
  void set_lora_layers(packet_interface::BasicAddressing *addressing, packet_interface::XxteaEncryption *encryption) {
    this->lora_addressing_ = addressing;
    this->lora_encryption_ = encryption;
  }
#endif
  void set_upload_key(const char *key) { this->upload_key_ = key; }

  template<typename F> void add_on_takeoff_callback(F &&callback) {
    this->takeoff_callback_.add(std::forward<F>(callback));
  }
  template<typename F> void add_on_landed_callback(F &&callback) {
    this->landed_callback_.add(std::forward<F>(callback));
  }
  template<typename F> void add_on_power_off_callback(F &&callback) {
    this->power_off_callback_.add(std::forward<F>(callback));
  }
  /// Called on the main loop each time a firmware check is asked for
  template<typename F> void add_on_firmware_check_callback(F &&callback) {
    this->firmware_check_callback_.add(std::forward<F>(callback));
  }

  // For the user interface; all on the main loop
  TowStore &store() { return this->store_; }
  bool is_flying() const { return this->detector_.is_flying(); }
  int32_t current_height_ft() const { return this->detector_.current_height_ft(); }
  /// Altitude above mean sea level now, as a QNH altimeter reads; the tug pilots work in these
  int32_t current_altitude_ft() const { return this->detector_.current_altitude_ft(); }
  uint32_t flight_elapsed_s() const { return this->detector_.flight().elapsed_s; }
  bool flight_data_lost() const { return this->is_flying() && this->source_ == GpsSource::GPS_SOURCE_NONE; }
  const TowDetails &flight_details() const { return this->flight_details_; }
  TowDetails &next_details() { return this->next_details_; }
  /// Keeps what the pilot entered for the next tow; a restart keeps the tug pilot too.
  void next_details_changed();
  const std::string &card_path() const { return this->card_path_; }
  const Provisioning &provisioning() const { return this->provisioning_; }
  /// The tug flown now: the one chosen for the day, or the tug file's.
  const std::string &tug_registration() const {
    return this->totals_.tug_registration.empty() ? this->provisioning_.tug_registration
                                                  : this->totals_.tug_registration;
  }
  /// Chooses the tug for the rest of the day; blank, or the tug file's, goes back to the tug file's.
  void set_tug_registration(const std::string &registration);
  bool has_provisioning() const { return this->provisioned_; }
  /// The relay said which site it posts to: \p same is whether that is the tug file's
  void set_relay_site(bool same);
  /// The relay posts to another site than the tug file's, as heard in the last minute
  bool relay_on_other_site() const;
  bool card_ok() const { return this->card_ok_; }
  GpsSource gps_source() const { return this->source_; }
  bool clock_valid() { return this->time_ != nullptr && this->time_->now().is_valid(); }
  std::string clock_text();
  size_t queued_count() const { return this->queued_.load(); }
  size_t failed_count() const { return this->failed_.load(); }
  size_t review_count();
  float battery_voltage() const { return this->battery_ != nullptr ? this->battery_->state : NAN; }
  /// True while external power is on; false without a sensor for it.
  bool external_power() const { return this->external_power_ != nullptr && this->external_power_->state; }
  bool on_skyecho_network() const { return this->on_skyecho_network_.load(); }
  /// Confirms a tow and updates the queue count.
  ConfirmResult confirm(uint32_t id);
  /// Takes a tow off the review list as not a tow, and out of the day's counts.
  void discard(const TowRecord &record);
  uint32_t tows_today() const { return this->totals_.tows; }
  /// These include the flight in progress.
  uint32_t flight_today_s() const { return this->totals_.flight_s + this->current_flight_s_(); }
  uint32_t since_refuel_s() const { return this->totals_.fuel_s + this->current_flight_s_(); }
  void mark_refuelled();
  /// Queues the refused tows again, and starts sending them.
  void resend_failed_tows();
  /// Deletes the refused tows.
  void discard_failed_tows();

  /// Stays up while the screen is in use on battery.
  void note_activity() { this->last_activity_ms_ = millis(); }

  /// Run by the upload task.
  void upload_step();
  /// Run by the upload task: answers a request_firmware_check().
  void firmware_step();
  /// Run by the upload task: sends flight records to the Worker while there is internet.
  void flight_log_step();
  /// Run by the upload task: fetches the airfields from the Worker, hourly while there is internet.
  void airfields_step();
  /// Run by the upload task: a firmware check soon after power up and every few hours, over the internet if there is
  /// one, otherwise over the LoRa link, so the operator hears of an update without asking.
  void update_check_step();
  /// What the last of those checks found.
  UpdateNotice update_notice() {
    std::lock_guard<std::mutex> guard(this->firmware_lock_);
    return this->update_notice_;
  }

  /// Asks the server, from the upload task, whether there is firmware for this device other than what it runs.
  void request_firmware_check();
  FirmwareState firmware_state() const { return this->firmware_state_.load(); }
  FirmwareOffer firmware_offer() {
    std::lock_guard<std::mutex> guard(this->firmware_lock_);
    return this->firmware_offer_;
  }
  /// After a failed install, so that a fresh link is fetched.
  void firmware_install_failed();

 protected:
  void tick_();
  bool start_store_();
  void close_saved_flight_();
  PositionSample read_position_();
#ifdef USE_TUG_LOGGER_SKYECHO
  void read_nearest_traffic_(uint32_t now_ms);
#endif
  void on_takeoff_();
  void on_landed_();
  void save_flight_();
  void check_tow_watch_();
  uint32_t current_flight_s_() const { return this->is_flying() ? this->flight_elapsed_s() : 0; }
  uint32_t today_();
  void record_flight_(uint32_t seconds);
  void check_network_();
  void check_power_();
  time_t epoch_();
  // A record of each flight on the card, to check its figures against
  std::string log_line_(const PositionSample &sample) const;
  void log_sample_(const PositionSample &sample, FlightEvent event);
  void start_flight_log_(const char *why, const std::string &tug);
  void flush_flight_log_();
  static const char *pressure_source_text_(const FlightSnapshot &flight);

  time::RealTimeClock *time_{nullptr};
  binary_sensor::BinarySensor *external_power_{nullptr};
  sensor::Sensor *battery_{nullptr};
  // The display's barometer: its latest reading as a pressure altitude, and when it came
  sensor::Sensor *pressure_sensor_{nullptr};
  uint32_t baro_ms_{0};
  float baro_m_{0.0f};
  // Both pressure altitudes at the last sample, for the flight log
  struct PressureReadings {
    bool baro_valid{false};
    float baro_m{0.0f};
    bool skyecho_valid{false};
    float skyecho_m{0.0f};
  } pressure_readings_{};
#ifdef USE_TUG_LOGGER_SKYECHO
  skyecho::SkyEcho *skyecho_{nullptr};
#endif
#ifdef USE_TUG_LOGGER_WIFI_NETWORKS
  wifi_networks::WifiNetworks *wifi_networks_{nullptr};
#endif
  // The SkyEcho's state at the last sample, for the flight log: it shows why a pressure altitude is missing
  struct SkyEchoState {
    bool present{false};
    bool gps_valid{false};
    bool has_ownship{false};
    uint32_t ownship_age_ms{0};
    bool geometric_valid{false};
    float geometric_m{0.0f};
  } skyecho_state_{};
  // The nearest traffic at the last sample, for the flight log
  struct NearestTraffic {
    uint8_t count{0};
    bool valid{false};
    uint32_t address{0};
    char callsign[9]{};
    float distance_m{0.0f};
    float bearing_deg{0.0f};
    bool altitude_valid{false};
    float relative_altitude_m{0.0f};
    uint32_t age_ms{0};
  } nearest_traffic_{};
  // The latest backup fix
  uint32_t nmea_ms_{0};
  float nmea_speed_mps_{0.0f};
  float nmea_altitude_m_{0.0f};
  double nmea_lat_{0.0};
  double nmea_lon_{0.0};
  bool nmea_course_valid_{false};
  float nmea_course_deg_{0.0f};
  uint8_t nmea_satellites_{0};
  /// Where the tug is, from whichever source the latest sample came from
  struct Location {
    bool valid{false};
    double lat{0.0};
    double lon{0.0};
    bool course_valid{false};
    float course_deg{0.0f};
    float climb_mps{0.0f};
    uint8_t satellites{0};
  } location_;
#ifdef USE_TUG_LOGGER_POSITION_LINK
  void send_position_(const PositionSample &sample);
  packet_interface::PacketInterface *position_link_{nullptr};
  uint32_t last_position_sent_ms_{0};
  bool position_sent_{false};
  // The tug's registration, broadcast for the live map: sent again on a change
  uint32_t last_name_sent_ms_{0};
  bool name_due_{true};
  void send_name_(uint32_t now_ms);
#endif
  bool nmea_speed_valid_{false};
  bool nmea_altitude_valid_{false};

  DetectorSettings settings_{};
  FlightDetector detector_{};
  std::string card_path_;
  TowStore store_;
  Provisioning provisioning_{};
  TowDetails next_details_{};
  TowDetails flight_details_{};
  TowTotals totals_{};
  GpsSource source_{GpsSource::GPS_SOURCE_NONE};

  // A flight found on the card at start: carried on if the aircraft is still moving, otherwise closed
  FlightSnapshot saved_flight_{};
  TowDetails saved_details_{};
  time_t saved_at_{0};
  bool has_saved_flight_{false};

  uint32_t relay_site_ms_{0};
  bool relay_other_site_{false};
  const char *upload_url_{nullptr};
  const char *upload_key_{nullptr};
  uint32_t last_position_log_ms_{0};
  uint32_t last_tick_ms_{0};
  uint32_t last_store_try_ms_{0};
  uint32_t last_save_ms_{0};
  uint32_t last_card_check_ms_{0};
  uint32_t last_network_check_ms_{0};
  uint32_t last_activity_ms_{0};
  uint32_t power_lost_ms_{0};
  uint32_t last_gps_ms_{0};
  uint32_t last_power_log_ms_{0};
  // What last kept the device on, for the log when it changes; nullptr for nothing
  const char *power_hold_{nullptr};
  uint32_t shutdown_window_ms_{1800000};
  bool store_ready_{false};
  bool provisioned_{false};
  bool card_ok_{false};
  bool had_external_power_{true};
  bool powering_off_{false};

  std::atomic<size_t> queued_{0};
  std::atomic<size_t> failed_{0};
  std::atomic<bool> on_skyecho_network_{false};
  uint32_t last_upload_ms_{0};
  uint32_t last_flight_log_ms_{0};
#ifdef USE_TUG_LOGGER_UPLOAD_LINK
  void apply_lora_provisioning_();
  std::unique_ptr<TowLink> tow_link_;
  packet_interface::BasicAddressing *lora_addressing_{nullptr};
  packet_interface::XxteaEncryption *lora_encryption_{nullptr};
#endif

  std::atomic<FirmwareState> firmware_state_{FirmwareState::FIRMWARE_STATE_IDLE};
  std::atomic<bool> firmware_check_requested_{false};
  std::mutex firmware_lock_;
  FirmwareOffer firmware_offer_;

  void choose_launch_field_();
  void apply_fetched_airfields_();
  void apply_wifi_networks_(const Provisioning &source);
  /// The airfield the tug is at, or empty if it is at none on the list
  std::string launch_field_name_;
  // The upload task's fetch, for the main loop to take up
  std::mutex airfields_lock_;
  Provisioning fetched_;
  std::atomic<bool> airfields_fetched_{false};
  uint32_t last_airfields_ms_{0};
  bool airfields_tried_{false};
  void set_update_notice_(bool update, const FirmwareOffer &offer);
  uint32_t last_update_check_ms_{0};
  bool update_check_failed_{false};
  UpdateNotice update_notice_{};

  // The last minute on the ground, which goes at the start of a flight's record
  std::deque<std::string> ground_lines_;
  std::string flight_log_;
  bool flight_logging_{false};
  uint32_t last_log_flush_ms_{0};

  LazyCallbackManager<void()> takeoff_callback_;
  LazyCallbackManager<void()> landed_callback_;
  LazyCallbackManager<void()> power_off_callback_;
  LazyCallbackManager<void()> firmware_check_callback_;
};

}  // namespace esphome::tug_logger
