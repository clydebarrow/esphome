#include "flight_detector.h"

#include <algorithm>

namespace esphome::tug_logger {

FlightEvent FlightDetector::update(const PositionSample &sample) {
  // The gap runs from the last sample with data, as samples also arrive without any
  if (this->flying_ && this->has_last_sample_ &&
      sample.now_ms - this->last_sample_ms_ > this->settings_.max_data_gap_ms)
    this->flight_.approximate = true;
  if (sample.speed_valid || sample.geometric_valid || sample.pressure_valid) {
    this->last_sample_ms_ = sample.now_ms;
    this->has_last_sample_ = true;
  }

  if (this->flying_) {
    if (this->flight_.launch == 0 && sample.epoch != 0)
      this->flight_.launch = sample.epoch - time_t((sample.now_ms - this->launch_ms_) / 1000);
    this->track_flight_(sample);
    this->flight_.elapsed_s = (sample.now_ms - this->launch_ms_) / 1000;
  } else {
    // The reference follows the aircraft on the ground, and stops as it accelerates for takeoff
    if (sample.speed_valid && sample.ground_speed_mps < this->settings_.landing_speed_mps) {
      if (sample.geometric_valid) {
        // A change of receiver starts the ground altitudes again, so the reference is from one
        if (sample.geometric_source != this->ground_geometric_source_)
          this->ground_geometric_.clear();
        this->ground_geometric_source_ = sample.geometric_source;
        this->ground_geometric_.add(sample.now_ms, sample.geometric_m);
      }
      if (sample.pressure_valid) {
        // As for GPS: a change of barometer starts again
        if (sample.pressure_source != this->ground_pressure_source_)
          this->ground_pressure_.clear();
        this->ground_pressure_source_ = sample.pressure_source;
        this->ground_pressure_.add(sample.now_ms, sample.pressure_m);
      }
    }
  }

  // Without a speed, neither state changes and a run in progress carries on
  if (!sample.speed_valid)
    return FlightEvent::FLIGHT_EVENT_NONE;

  const bool past_threshold = this->flying_ ? sample.ground_speed_mps < this->settings_.landing_speed_mps
                                            : sample.ground_speed_mps >= this->settings_.takeoff_speed_mps;
  if (!past_threshold) {
    this->crossing_ = false;
    return FlightEvent::FLIGHT_EVENT_NONE;
  }
  if (!this->crossing_) {
    this->crossing_ = true;
    this->crossing_ms_ = sample.now_ms;
    this->crossing_epoch_ = sample.epoch;
    this->landing_pressure_.clear();
  }
  if (this->flying_ && sample.pressure_valid &&
      (this->flight_.pressure_source == 0 || sample.pressure_source == this->flight_.pressure_source))
    this->landing_pressure_.add(sample.now_ms, sample.pressure_m);
  const uint32_t held_ms = sample.now_ms - this->crossing_ms_;
  if (!this->flying_) {
    if (held_ms < this->settings_.takeoff_confirm_ms)
      return FlightEvent::FLIGHT_EVENT_NONE;
    this->start_flight_(sample);
    return FlightEvent::FLIGHT_EVENT_TAKEOFF;
  }
  if (held_ms < this->settings_.landing_confirm_ms)
    return FlightEvent::FLIGHT_EVENT_NONE;
  // The flight ended when the aircraft first slowed, not when that was confirmed
  this->flight_.elapsed_s = (this->crossing_ms_ - this->launch_ms_) / 1000;
  this->flight_.climb_s = std::min(this->flight_.climb_s, this->flight_.elapsed_s);
  this->apply_landing_reference_(sample.now_ms);
  this->flying_ = false;
  this->crossing_ = false;
  return FlightEvent::FLIGHT_EVENT_LANDED;
}

void FlightDetector::start_flight_(const PositionSample &sample) {
  this->flight_ = FlightSnapshot{};
  this->flying_ = true;
  this->crossing_ = false;
  this->launch_ms_ = this->crossing_ms_;
  this->height_count_ = 0;
  this->current_height_ft_ = 0;
  this->has_anchor_ = false;
  this->last_pressure_ms_ = this->launch_ms_;
  this->landing_pressure_.clear();
  this->landing_reference_used_ = false;
  if (this->crossing_epoch_ != 0) {
    this->flight_.launch = this->crossing_epoch_;
  } else if (sample.epoch != 0) {
    this->flight_.launch = sample.epoch - time_t((sample.now_ms - this->launch_ms_) / 1000);
  }
  // Ages are measured from the start of the run: the reference stops updating there. Pressure altitude first: GPS
  // altitude reads climbs short, by up to 40% from the relay's GNSS. The reference is a mean over the window, which
  // smooths GPS altitude's wander on the ground.
  const uint32_t max_age = this->settings_.max_reference_age_ms;
  const uint32_t window = this->settings_.reference_window_ms;
  this->flight_.field_elevation_ft = this->settings_.field_elevation_ft;
  if (this->launch_field_ == LaunchField::LAUNCH_FIELD_KNOWN) {
    this->flight_.field_elevation_ft = this->launch_elevation_ft_;
  } else if (this->launch_field_ == LaunchField::LAUNCH_FIELD_UNKNOWN) {
    // GPS altitude is off by tens of feet, and more from a receiver that gives it above the ellipsoid
    float ground_m;
    if (this->ground_geometric_.mean(this->launch_ms_, window, max_age, ground_m))
      this->flight_.field_elevation_ft = ground_m / METERS_PER_FOOT;
    this->flight_.approximate = true;
  }
  if (this->ground_pressure_.mean(this->launch_ms_, window, max_age, this->flight_.reference_m)) {
    this->flight_.kind = AltitudeKind::ALTITUDE_KIND_PRESSURE;
    this->flight_.pressure_source = this->ground_pressure_source_;
    this->flight_.has_reference = true;
    // Zero height is at the ground GPS altitude too, in case the pressure altitude stops straight after takeoff
    if (this->ground_geometric_.mean(this->launch_ms_, window, max_age, this->anchor_geometric_m_)) {
      this->has_anchor_ = true;
      this->anchor_height_ft_ = 0.0f;
      this->anchor_source_ = this->ground_geometric_source_;
    }
  } else if (this->ground_geometric_.mean(this->launch_ms_, window, max_age, this->flight_.reference_m)) {
    this->flight_.kind = AltitudeKind::ALTITUDE_KIND_GEOMETRIC;
    this->flight_.geometric_source = this->ground_geometric_source_;
    this->flight_.has_reference = true;
  } else {
    this->flight_.approximate = true;
  }
  this->ground_geometric_.clear();
  this->ground_pressure_.clear();
  this->track_flight_(sample);
  this->flight_.elapsed_s = (sample.now_ms - this->launch_ms_) / 1000;
}

bool FlightDetector::altitude_for_(const PositionSample &sample, float &altitude_m) const {
  switch (this->flight_.kind) {
    case AltitudeKind::ALTITUDE_KIND_GEOMETRIC:
      altitude_m = sample.geometric_m;
      // A flight saved before the receiver was kept has none
      return sample.geometric_valid &&
             (this->flight_.geometric_source == 0 || sample.geometric_source == this->flight_.geometric_source);
    case AltitudeKind::ALTITUDE_KIND_PRESSURE:
      altitude_m = sample.pressure_m;
      // A flight saved before the barometer was kept has none
      return sample.pressure_valid &&
             (this->flight_.pressure_source == 0 || sample.pressure_source == this->flight_.pressure_source);
    default:
      return false;
  }
}

void FlightDetector::track_flight_(const PositionSample &sample) {
  // With no reference, the first altitude seen in flight decides the kind, and heights use the field elevation
  if (this->flight_.kind == AltitudeKind::ALTITUDE_KIND_NONE) {
    if (sample.pressure_valid) {
      this->flight_.kind = AltitudeKind::ALTITUDE_KIND_PRESSURE;
      this->flight_.pressure_source = sample.pressure_source;
      // Started in the air: the pressure altitude at the field is estimated from the GPS height above it, which is
      // nearer than taking the pressure altitude as the true one, as on a high or low pressure day that is hundreds of
      // feet out. The landing roll replaces it.
      if (!this->flight_.has_reference && sample.geometric_valid) {
        this->flight_.reference_m =
            sample.pressure_m - (sample.geometric_m - this->flight_.field_elevation_ft * METERS_PER_FOOT);
        this->flight_.has_reference = true;
        this->flight_.reference_estimated = true;
      }
    } else if (sample.geometric_valid) {
      this->flight_.kind = AltitudeKind::ALTITUDE_KIND_GEOMETRIC;
      this->flight_.geometric_source = sample.geometric_source;
    } else {
      return;
    }
  }
  float raw_ft;
  if (!this->height_for_(sample, raw_ft))
    return;
  const float height_ft = this->median_height_(raw_ft);
  this->current_height_ft_ = int32_t(height_ft + (height_ft < 0 ? -0.5f : 0.5f));
  if (this->current_height_ft_ > this->flight_.max_height_ft) {
    this->flight_.max_height_ft = this->current_height_ft_;
    this->flight_.climb_s = (sample.now_ms - this->launch_ms_) / 1000;
  }
}

bool FlightDetector::height_for_(const PositionSample &sample, float &height_ft) {
  const bool pressure = this->flight_.kind == AltitudeKind::ALTITUDE_KIND_PRESSURE;
  float altitude_m;
  if (this->altitude_for_(sample, altitude_m)) {
    const float zero_ft =
        this->flight_.has_reference ? this->flight_.reference_m / METERS_PER_FOOT : this->flight_.field_elevation_ft;
    height_ft = altitude_m / METERS_PER_FOOT - zero_ft;
    if (pressure) {
      this->last_pressure_ms_ = sample.now_ms;
      if (sample.geometric_valid) {
        this->has_anchor_ = true;
        this->anchor_height_ft_ = height_ft;
        this->anchor_geometric_m_ = sample.geometric_m;
        this->anchor_source_ = sample.geometric_source;
      }
    }
    return true;
  }
  // Only the GPS climb since the last pressure altitude counts, from the same receiver: the two kinds read hundreds of
  // feet apart
  if (!pressure || !this->has_anchor_ || !sample.geometric_valid || sample.geometric_source != this->anchor_source_ ||
      sample.now_ms - this->last_pressure_ms_ < this->settings_.pressure_gap_ms)
    return false;
  height_ft = this->anchor_height_ft_ + (sample.geometric_m - this->anchor_geometric_m_) / METERS_PER_FOOT;
  this->flight_.approximate = true;
  return true;
}

void FlightDetector::apply_landing_reference_(uint32_t now_ms) {
  this->landing_reference_used_ = false;
  if (this->flight_.kind != AltitudeKind::ALTITUDE_KIND_PRESSURE)
    return;
  float landing_m;
  if (!this->landing_pressure_.mean(now_ms, this->settings_.reference_window_ms, this->settings_.max_reference_age_ms,
                                    landing_m))
    return;
  const float zero_m =
      this->flight_.has_reference ? this->flight_.reference_m : this->flight_.field_elevation_ft * METERS_PER_FOOT;
  if (this->flight_.has_reference && !this->flight_.reference_estimated && landing_m >= zero_m)
    return;
  const int32_t shift_ft = int32_t(std::lround((zero_m - landing_m) / METERS_PER_FOOT));
  this->flight_.max_height_ft += shift_ft;
  this->current_height_ft_ += shift_ft;
  this->flight_.reference_m = landing_m;
  this->flight_.has_reference = true;
  this->flight_.reference_estimated = false;
  this->landing_reference_used_ = true;
}

void GroundAltitudes::add(uint32_t now_ms, float altitude_m) {
  this->altitudes_[this->next_] = altitude_m;
  this->times_[this->next_] = now_ms;
  this->next_ = (this->next_ + 1) % SIZE;
  if (this->count_ != SIZE)
    this->count_++;
}

bool GroundAltitudes::mean(uint32_t now_ms, uint32_t window_ms, uint32_t max_age_ms, float &mean_m) const {
  if (this->count_ == 0)
    return false;
  const uint32_t newest = this->times_[(this->next_ + SIZE - 1) % SIZE];
  if (now_ms - newest > max_age_ms)
    return false;
  float sum = 0.0f;
  unsigned used = 0;
  for (uint8_t i = 1; i <= this->count_; i++) {
    const uint8_t index = (this->next_ + SIZE - i) % SIZE;
    if (newest - this->times_[index] >= window_ms)
      break;
    sum += this->altitudes_[index];
    used++;
  }
  mean_m = sum / float(used);
  return true;
}

float FlightDetector::median_height_(float height_ft) {
  if (this->height_count_ < 3) {
    this->heights_[this->height_count_++] = height_ft;
  } else {
    this->heights_[0] = this->heights_[1];
    this->heights_[1] = this->heights_[2];
    this->heights_[2] = height_ft;
  }
  // Until there are three, the lowest: a bad first fix must not set the peak
  if (this->height_count_ < 3)
    return *std::min_element(this->heights_, this->heights_ + this->height_count_);
  float sorted[3] = {this->heights_[0], this->heights_[1], this->heights_[2]};
  std::sort(sorted, sorted + 3);
  return sorted[1];
}

void FlightDetector::resume(const FlightSnapshot &snapshot, uint32_t now_ms) {
  this->flight_ = snapshot;
  this->flying_ = true;
  this->crossing_ = false;
  this->height_count_ = 0;
  this->launch_ms_ = now_ms - snapshot.elapsed_s * 1000;
  this->last_sample_ms_ = now_ms;
  this->has_last_sample_ = true;
  // The GPS altitude to carry on from is not saved: the next pressure altitude gives one
  this->has_anchor_ = false;
  this->last_pressure_ms_ = now_ms;
  this->landing_pressure_.clear();
  this->landing_reference_used_ = false;
}

}  // namespace esphome::tug_logger
