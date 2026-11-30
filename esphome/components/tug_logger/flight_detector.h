#pragma once

#include <cmath>
#include <cstdint>
#include <ctime>

namespace esphome::tug_logger {

static constexpr float METERS_PER_FOOT = 0.3048f;
static constexpr float KNOTS_TO_MPS = 1852.0f / 3600.0f;

/// One position report. Times are on a monotonic clock; a value is ignored unless its flag is set.
struct PositionSample {
  uint32_t now_ms{0};
  /// UTC seconds, or 0 if the clock has not been set.
  time_t epoch{0};
  bool speed_valid{false};
  float ground_speed_mps{0.0f};
  bool geometric_valid{false};
  float geometric_m{0.0f};
  /// Which receiver the GPS altitude is from: two read a couple of hundred feet apart, so a flight uses only one.
  uint8_t geometric_source{0};
  bool pressure_valid{false};
  float pressure_m{0.0f};
  /// Which barometer the pressure altitude is from: two read tens of feet apart, so a flight uses only one.
  uint8_t pressure_source{0};
};

/// ISA pressure altitude in meters, from a static pressure in hPa.
inline float pressure_altitude_m(float pressure_hpa) {
  return 44330.77f * (1.0f - std::pow(pressure_hpa / 1013.25f, 0.190263f));
}

enum class AltitudeKind : uint8_t {
  ALTITUDE_KIND_NONE,
  ALTITUDE_KIND_GEOMETRIC,
  ALTITUDE_KIND_PRESSURE,
};

struct DetectorSettings {
  float takeoff_speed_mps{40.0f * KNOTS_TO_MPS};
  uint32_t takeoff_confirm_ms{5000};
  float landing_speed_mps{30.0f * KNOTS_TO_MPS};
  uint32_t landing_confirm_ms{10000};
  /// Used only when there was no altitude on the ground before takeoff.
  float field_elevation_ft{0.0f};
  /// A ground altitude older than this is not used as the reference.
  uint32_t max_reference_age_ms{300000};
  /// The reference is the mean of the ground altitudes over this long before the takeoff run, since one reading can
  /// be well out: GPS altitude wanders by a couple of hundred feet on the ground.
  uint32_t reference_window_ms{30000};
  /// A silence longer than this in flight makes the figures approximate.
  uint32_t max_data_gap_ms{60000};
  /// Pressure altitude missing in flight for longer than this: the GPS climb since the last pressure altitude carries
  /// the height on, and the figures are approximate. A shorter gap just waits for the next one.
  uint32_t pressure_gap_ms{10000};
};

/// What a flight measured so far. Also the state written to the card so a restart does not lose a flight.
struct FlightSnapshot {
  /// UTC seconds of takeoff; 0 until the clock is known.
  time_t launch{0};
  uint32_t elapsed_s{0};
  uint32_t climb_s{0};
  int32_t max_height_ft{0};
  /// Height used the field elevation, or data was missing for a while.
  bool approximate{false};
  AltitudeKind kind{AltitudeKind::ALTITUDE_KIND_NONE};
  /// Altitude that counts as zero height, in the units of kind (meters).
  float reference_m{0.0f};
  bool has_reference{false};
  /// The reference was worked out in the air from GPS altitude, as there was none from the ground: the landing gives
  /// a better one.
  bool reference_estimated{false};
  /// For GPS altitude, the receiver it comes from (PositionSample::geometric_source).
  uint8_t geometric_source{0};
  /// For pressure altitude, the barometer it comes from (PositionSample::pressure_source).
  uint8_t pressure_source{0};
  /// Elevation of the field it launched from, which turns heights into altitudes above mean sea level.
  float field_elevation_ft{0.0f};
};

/// What is known of the field at a takeoff.
enum class LaunchField : uint8_t {
  /// No list of airfields: the field elevation in the settings
  LAUNCH_FIELD_DEFAULT,
  /// At an airfield on the list: its elevation
  LAUNCH_FIELD_KNOWN,
  /// Away from all of them, or without a position: the GPS altitude on the ground, which is approximate
  LAUNCH_FIELD_UNKNOWN,
};

/// Altitudes seen on the ground, for a reference that is a mean rather than one reading.
class GroundAltitudes {
 public:
  void add(uint32_t now_ms, float altitude_m);
  /// The mean of the altitudes in the window that ends at the newest. False if there are none, or the newest is
  /// older than max_age_ms at now_ms.
  bool mean(uint32_t now_ms, uint32_t window_ms, uint32_t max_age_ms, float &mean_m) const;
  void clear() { this->count_ = 0; }

 protected:
  // At a sample a second, twice the default window
  static constexpr uint8_t SIZE = 64;
  float altitudes_[SIZE]{};
  uint32_t times_[SIZE]{};
  uint8_t next_{0};
  uint8_t count_{0};
};

enum class FlightEvent : uint8_t {
  FLIGHT_EVENT_NONE,
  FLIGHT_EVENT_TAKEOFF,
  FLIGHT_EVENT_LANDED,
};

/// Finds takeoffs and landings from ground speed, and measures the flight between them. Height is measured from the
/// mean altitude on the ground just before takeoff, with the same kind of altitude throughout the flight, which cancels
/// QNH and geoid errors. The pressure altitude on the landing roll replaces it if it is lower, and always for a flight
/// that started in the air, whose reference is only estimated. Adding the field elevation gives the altitude a QNH
/// altimeter shows. Pressure altitude is used when there is one: it matched the tug pilots' altimeters within 100 ft,
/// where the relay's GPS read climbs up to 40% short. GPS altitude stands in without it, from one receiver for the
/// whole flight. If the pressure altitude drops out in flight, the change in GPS altitude since the last pressure
/// altitude stands in until it comes back: GPS reads climbs short, but a frozen height reads them far shorter.
class FlightDetector {
 public:
  FlightDetector() = default;
  explicit FlightDetector(const DetectorSettings &settings) : settings_(settings) {}

  FlightEvent update(const PositionSample &sample);
  void set_field_elevation_ft(float elevation_ft) { this->settings_.field_elevation_ft = elevation_ft; }
  /// Where the aircraft is, kept up to date on the ground: the field the next takeoff is from.
  void set_launch_field(LaunchField field, float elevation_ft = 0.0f) {
    this->launch_field_ = field;
    this->launch_elevation_ft_ = elevation_ft;
  }

  bool is_flying() const { return this->flying_; }
  /// After FLIGHT_EVENT_LANDED: true if the heights are from the pressure altitude on the landing roll.
  bool landing_reference_used() const { return this->landing_reference_used_; }
  /// The elevation of the field the flight's heights are measured from, once it is known after landing.
  void set_flight_field_elevation_ft(float elevation_ft) { this->flight_.field_elevation_ft = elevation_ft; }
  /// The flight in progress, or after FLIGHT_EVENT_LANDED the flight that has just ended.
  const FlightSnapshot &flight() const { return this->flight_; }
  /// When the launch happened on the monotonic clock, for working out its time when the clock is set later.
  uint32_t launch_ms() const { return this->launch_ms_; }
  /// Height above the reference at the last sample, in feet.
  int32_t current_height_ft() const { return this->current_height_ft_; }
  /// The same as an altitude above mean sea level, as a QNH altimeter reads, in feet.
  int32_t current_altitude_ft() const { return this->to_altitude_ft(this->current_height_ft_); }
  /// A height above the field as an altitude above mean sea level, in feet.
  int32_t to_altitude_ft(int32_t height_ft) const {
    return height_ft + int32_t(std::lround(this->flight_.field_elevation_ft));
  }

  /// Carries on a flight that was in progress before a restart.
  void resume(const FlightSnapshot &snapshot, uint32_t now_ms);

 protected:
  void start_flight_(const PositionSample &sample);
  void apply_landing_reference_(uint32_t now_ms);
  void track_flight_(const PositionSample &sample);
  bool altitude_for_(const PositionSample &sample, float &altitude_m) const;
  bool height_for_(const PositionSample &sample, float &height_ft);
  float median_height_(float height_ft);

  DetectorSettings settings_{};
  FlightSnapshot flight_{};
  bool flying_{false};

  // First sample of the run of samples above or below the threshold
  bool crossing_{false};
  uint32_t crossing_ms_{0};
  time_t crossing_epoch_{0};

  uint32_t launch_ms_{0};
  uint32_t last_sample_ms_{0};
  bool has_last_sample_{false};
  int32_t current_height_ft_{0};

  // Altitudes while slow on the ground
  GroundAltitudes ground_geometric_;
  GroundAltitudes ground_pressure_;
  uint8_t ground_geometric_source_{0};
  uint8_t ground_pressure_source_{0};
  LaunchField launch_field_{LaunchField::LAUNCH_FIELD_DEFAULT};
  float launch_elevation_ft_{0.0f};

  // The last pressure altitude in flight, and the height and GPS altitude there, for when the pressure altitude stops
  uint32_t last_pressure_ms_{0};
  bool has_anchor_{false};
  float anchor_height_ft_{0.0f};
  float anchor_geometric_m_{0.0f};
  uint8_t anchor_source_{0};

  // Pressure altitudes on the landing roll, below the landing speed
  GroundAltitudes landing_pressure_;
  bool landing_reference_used_{false};

  // Last three heights; a median rejects a single bad fix
  float heights_[3]{};
  uint8_t height_count_{0};
};

}  // namespace esphome::tug_logger
