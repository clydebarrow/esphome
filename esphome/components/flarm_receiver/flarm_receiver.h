#pragma once

#include <string>
#include <array>
#include <cmath>

#ifdef USE_FLARM_RECEIVER_GPS
#include "esphome/components/gps/gps.h"
#include "gnss_sentences.h"
#endif
#ifdef USE_SENSOR
#include "esphome/components/sensor/sensor.h"
#endif
#include "flarm_radio.h"
#include "esphome/components/uart/uart.h"
#include "esphome/core/component.h"
#include "esphome/core/helpers.h"
#include "esphome/core/line_reader.h"

#include "legacy_protocol.h"
#include "own_flarm.h"

namespace esphome::flarm_receiver {

struct BandPlan {
  uint32_t base_frequency;  // Hz, channel 0
  uint32_t spacing;         // Hz
  uint8_t channels;
  bool hopping;  // channels picked by a hash of the time; otherwise slot 0 uses channel 0 and slot 1 channel 1
};

/// Receives legacy FLARM position packets with an SX126x radio, following FLARM's channel hopping, and sends what
/// a FLARM sends to a navigation program: the GPS sentences, $PFLAU and a $PFLAA for each aircraft heard.
/// The radio needs the GPS time, to the tenth of a second, to hop with the senders and to decrypt the packets, and a
/// position near the senders to place them. Both come from the GPS UART or a gps component, or from the system clock
/// and a fixed position when there is neither.
///
/// The radio may also be configured for LoRa, for another link. The receiver then shares it: it applies its own FSK
/// profile only while set_listening(true) and not held for LoRa by hold_lora(), and gives the radio back to LoRa
/// otherwise. A position to transmit is sent only while it has the profile, so a slot held for LoRa goes unsent.
class FlarmReceiver : public Component,
                      public uart::UARTDevice,
#ifdef USE_FLARM_RECEIVER_GPS
                      public gps::GPSListener,
#endif
                      public FrameSink {
 public:
  FlarmReceiver(FlarmRadio *radio, const BandPlan &plan) : radio_(radio), plan_(plan) {}
  void setup() override;
  void loop() override;
  void dump_config() override;

  void on_frame(std::span<const uint8_t> frame, float rssi) override;
#ifdef USE_FLARM_RECEIVER_GPS
  /// From a gps component, in place of the GPS UART
  void on_update(const gps::GPSData &data) override;
  void set_gps(gps::GPS *gps) { this->gps_ = gps; }
#endif

  /// With a shared radio: whether to listen for FLARM, when not held for LoRa
  void set_listening(bool listening) { this->listening_ = listening; }
  bool is_listening() const { return this->listening_; }
  /// With a shared radio: true while the radio has the FSK profile and is hearing FLARM
  bool is_receiving_flarm() const { return this->fsk_active_; }
  /// With a shared radio: give the radio to LoRa now, and keep it there for at least this long, as before a LoRa send
  /// that may be answered. Returns false if the radio could not be given back now, as it is sending.
  bool hold_lora(uint32_t duration_ms);
  /// Meters from the WGS84 ellipsoid up to mean sea level, from the GPS's GGA; 0 when it does not give it. A target's
  /// altitude plus this is its height above the ellipsoid, which is what FLARM sends.
  float get_geoid_separation() const { return this->geoid_separation_; }
  /// Called once a second for each aircraft heard and confirmed, with the RSSI of its last packet
  template<typename F> void add_on_traffic_callback(F &&callback) {
    this->traffic_callback_.add(std::forward<F>(callback));
  }

  /// The position used until the GPS has a fix, and always without a GPS
  void set_fixed_position(float latitude, float longitude, float altitude) {
    this->latitude_ = latitude;
    this->longitude_ = longitude;
    this->altitude_ = altitude;
    this->has_position_ = true;
  }
  void set_timeout(uint32_t timeout_ms) { this->timeout_ms_ = timeout_ms; }
#ifdef USE_SENSOR
  /// A pressure in hPa, such as a SkyEcho's barometer, whose changes give the climb rate sent, in place of the GPS
  /// altitude's
  void set_pressure_sensor(sensor::Sensor *sensor) { this->pressure_sensor_ = sensor; }
#endif
  /// Send this aircraft's position in each slot, while the GPS has a fix. An address of 0 is taken from
  /// set_registration(), or until then made from the MAC address.
  void set_transmit(uint32_t address, uint8_t address_type, uint8_t aircraft_type, bool no_track) {
    this->own_address_ = address;
    this->own_address_type_ = address_type;
    this->own_aircraft_type_ = aircraft_type;
    this->no_track_ = no_track;
    this->address_fixed_ = address != 0;
    this->transmit_ = true;
  }
  /// Whether to send while set_transmit() was called: false for an aircraft whose own FLARM sends
  void set_transmit_enabled(bool enabled) { this->transmit_enabled_ = enabled; }
  bool is_transmit_enabled() const { return this->transmit_enabled_; }
  /// True once a FLARM with this aircraft's address was heard. The receiver then does not send until it starts
  /// again.
  bool has_own_flarm() const { return this->own_flarm_heard_; }
  /// True while positions are sent
  bool is_sending() const { return this->transmit_ && this->transmit_enabled_ && !this->own_flarm_heard_; }

  /// The registration of the aircraft, such as "GKP" or "VH-GKP", whose ICAO address is sent unless one was
  /// configured. An empty or unknown registration sends the FLARM ID made from the MAC address.
  void set_registration(const char *registration);
  /// An ICAO address to send in place of the registration's, unless one was configured; 0 for none
  void set_given_address(uint32_t address);

  /// The ICAO address of an Australian registration, three letters or digits after "VH-"; false if it is not one.
  static bool australian_address(const char *registration, uint32_t &address);
  /// The registration, such as "VH-GKP", of an ICAO address in the Australian block; false if it is not in it.
  /// registration must have room for REGISTRATION_SIZE characters.
  static bool australian_registration(uint32_t address, char *registration);
  static constexpr size_t REGISTRATION_SIZE = 7;

  /// Called with each NMEA sentence sent, "\r\n" included
  template<typename F> void add_on_nmea_callback(F &&callback) { this->nmea_callback_.add(std::forward<F>(callback)); }

  /// Packets taken as traffic
  uint32_t get_packet_count() const { return this->packet_count_; }
  /// Packets dropped as this aircraft's own FLARM's
  uint32_t get_own_count() const { return this->own_count_; }
  /// Frames with a good CRC, decoded or not; without the time none can be decoded
  uint32_t get_frame_count() const { return this->frame_count_; }
  uint32_t get_transmit_count() const { return this->transmit_count_; }
  /// Frames heard while listening for FLARM that failed the CRC
  uint32_t get_bad_frame_count() const { return this->bad_frame_count_; }
  /// Frames received that are the same as the last frame this receiver sent
  uint32_t get_echo_count() const { return this->echo_count_; }
  /// True while the GPS has a recent fix
  bool has_gps_fix() const { return this->gps_fix_; }
  /// True while the time is known, so that packets can be decoded
  bool has_time() const {
    int64_t utc_ms;
    return this->utc_ms_(utc_ms);
  }
  /// The address sent, once set_transmit() has been called and setup() has run
  uint32_t get_own_address() const { return this->own_address_; }

 protected:
  /// The last registration given, used again by setup()
  std::string registration_;
  /// The address from set_given_address(), used again by setup()
  uint32_t given_address_{0};
  struct Traffic {
    LegacyTarget target;
    uint32_t last_seen_ms;
    float rssi;
    bool active;
    bool confirmed;  // two packets agreed on its position
  };
  static constexpr size_t MAX_TRAFFIC = 16;
  static constexpr size_t NMEA_LINE_SIZE = 100;

  bool has_gps_() const { return this->uart::UARTDevice::parent_ != nullptr; }
  /// Take the GPS time, which arrived age_ms ago, for hopping and decrypting
  void set_gps_time_(int64_t utc_ms, uint32_t age_ms);
  /// Altitude in meters MSL from a GPS fix, for the climb rate
  void set_gps_altitude_(float altitude);
  /// With a shared radio: apply or release the FSK profile as listening and holds say
  void share_radio_();
  /// Clear the fix and the altitude when the GPS has not given them for GPS_FIX_MAX_AGE_MS
  void age_fix_();
  bool utc_ms_(int64_t &utc_ms) const;
  void hop_();
  void send_position_();
  /// Stops sending, as a FLARM with this aircraft's address was heard
  void own_flarm_heard_from_(uint32_t address);
  void on_pressure_(float hpa);
  void read_gps_();
  void parse_sentence_(char *line, size_t len);
  void send_traffic_();
  void send_sentence_(const char *body);
  void send_line_(const char *line, size_t len);

  FlarmRadio *radio_;
  BandPlan plan_;
  CallbackManager<void(const uint8_t *, size_t)> nmea_callback_;
  CallbackManager<void(const LegacyTarget &, float)> traffic_callback_;
#ifdef USE_FLARM_RECEIVER_GPS
  gps::GPS *gps_{nullptr};
  uint32_t last_gps_time_{0};  // hhmmssmmm of the last epoch taken from the gps component
#endif
  // Sharing the radio with LoRa
  uint32_t hold_until_ms_{0};
  bool shared_{false};
  bool listening_{false};
  bool fsk_active_{false};
  LineReader<NMEA_LINE_SIZE> line_reader_;
  std::array<Traffic, MAX_TRAFFIC> traffic_{};

  // UTC in milliseconds is millis_64() plus this, from the GPS
  int64_t utc_offset_ms_{0};
  bool gps_time_valid_{false};

  float latitude_{NAN};
  float longitude_{NAN};
  float altitude_{0};          // meters above mean sea level
  float geoid_separation_{0};  // meters from the ellipsoid up to mean sea level
  bool has_position_{false};
  bool gps_fix_{false};
  uint32_t last_fix_ms_{0};  // millis() of the last RMC sentence with a fix, from the UART
  float ground_speed_{0};    // meters per second
  float course_{0};          // degrees true
  float climb_rate_{0};      // meters per second, from the GPS altitude
  bool has_altitude_{false};
  uint32_t last_altitude_ms_{0};
#ifdef USE_SENSOR
  sensor::Sensor *pressure_sensor_{nullptr};
#endif
  float pressure_altitude_{NAN};  // meters, in the standard atmosphere
  float pressure_climb_rate_{0};  // meters per second
  uint32_t last_pressure_ms_{0};

  // Transmitting: the slot (second * 2 + slot) the next packet is for, and when in UTC to send it
  uint32_t own_address_{0};
  uint8_t own_address_type_{0};
  uint8_t own_aircraft_type_{0};
  bool no_track_{false};
  bool address_fixed_{false};
  bool transmit_{false};
  bool transmit_enabled_{true};
  bool own_flarm_heard_{false};
  OwnFlarmFilter own_flarm_;
  bool transmit_pending_{false};
  bool transmit_failed_{false};  // a send in this slot failed and is being tried again
  uint32_t slot_key_{0};
  int64_t transmit_at_ms_{0};
  uint32_t last_transmit_ms_{0};
  uint32_t transmit_count_{0};

  uint32_t timeout_ms_{0};
  uint32_t last_traffic_ms_{0};
  uint32_t packet_count_{0};
  uint32_t frame_count_{0};
  uint32_t bad_frame_count_{0};
  uint32_t echo_count_{0};
  uint32_t own_count_{0};
  uint8_t last_sent_frame_[LEGACY_FRAME_SIZE]{};
  bool last_sent_valid_{false};
  int channel_{-1};
};

}  // namespace esphome::flarm_receiver
