#include "skyecho.h"
#include "threat.h"
#include <cinttypes>

namespace esphome::skyecho {

ESPHOME_LOG_TAG(TAG, "skyecho");

void SkyEcho::setup() {
  this->socket_ = socket::socket_ip(SOCK_DGRAM, IPPROTO_IP);
  // Broadcasts need IPv4; with IPv6 enabled socket_ip() makes an IPv6 socket
  this->ping_socket_ = socket::socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
  int enable = 1;
  int err = this->socket_->setsockopt(SOL_SOCKET, SO_REUSEADDR, &enable, sizeof(int));
  if (err != 0) {
    ESP_LOGW(TAG, "Socket unable to set reuseaddr: errno %d", err);
    // we can still continue
  }
  err = this->ping_socket_->setsockopt(SOL_SOCKET, SO_BROADCAST, &enable, sizeof(int));
  if (err != 0) {
    ESP_LOGW(TAG, "Socket unable to set broadcast: errno %d", errno);
  }
  err = this->socket_->setblocking(false);
  if (err != 0) {
    ESP_LOGW(TAG, "Socket unable to set nonblocking mode: errno %d", err);
    this->mark_failed();
    return;
  }

  struct sockaddr_storage server;

  socklen_t sl = socket::set_sockaddr_any((struct sockaddr *) &server, sizeof(server), PORT);
  if (sl == 0) {
    ESP_LOGW(TAG, "Socket unable to set sockaddr: errno %d", errno);
    this->mark_failed();
    return;
  }

  err = this->socket_->bind((struct sockaddr *) &server, sl);
  if (err != 0) {
    ESP_LOGW(TAG, "Socket unable to bind: errno %d", errno);
    this->mark_failed();
    return;
  }
  this->set_interval("ping", 10000, [this]() { this->ping_(); });
  this->set_interval("traffic_cleanup", 1000, [this]() { this->traffic_manager_.cleanup(); });
}

void SkyEcho::dump_config() {
  ESP_LOGCONFIG(TAG, "SkyEcho:");
  ESP_LOGCONFIG(TAG, "  Port: %d", PORT);
  if (this->flarm_uart_ != nullptr) {
    ESP_LOGCONFIG(TAG, "  FLARM UART: configured");
  }
}

void SkyEcho::loop() {
  if (this->status_port_ != 0 && network::is_connected()) {
    this->status_socket_.set_port(this->status_port_);
    this->status_socket_.loop(this->source_address_);
  }
  // Process GDL90 UDP data
  uint8_t buf[1024];
  if (network::is_connected()) {
    sockaddr_storage from_addr{};
    socklen_t addr_len = sizeof from_addr;
    auto len = this->socket_->recvfrom(buf, sizeof buf, (sockaddr *) &from_addr, &addr_len);
    if (len >= 0) {
      ESP_LOGV(TAG, "Received %d bytes", (int) len);
      in_addr src_addr{};
      if (from_addr.ss_family == AF_INET) {
        src_addr = reinterpret_cast<const sockaddr_in *>(&from_addr)->sin_addr;
#if USE_NETWORK_IPV6
      } else if (from_addr.ss_family == AF_INET6) {
        // An IPv4 sender reaches an IPv6 socket as ::ffff:a.b.c.d
        const auto *addr6 =
            reinterpret_cast<const uint8_t *>(&reinterpret_cast<const sockaddr_in6 *>(&from_addr)->sin6_addr);
        memcpy(&src_addr, addr6 + 12, sizeof(src_addr));
#endif
      }
      this->source_address_ = src_addr.s_addr;
      this->gdl90_data_callback_.call(buf, (size_t) len);
      gdl90GetBlocks(
          buf, len,
          [this](const gdlDataPacket_t *packet, in_addr *src_addr) -> void { this->block_callback(packet, src_addr); },
          &src_addr);
    }
  }

  // Process FLARM UART data
  this->process_flarm_uart_();
}

void SkyEcho::update() {
  // Generate simulated data if no real data is being received
  this->generate_simulated_ownship_();
  this->generate_simulated_traffic_();
  this->assess_threats_();
}

void SkyEcho::assess_threats_() {
  Threat threat{};
  OwnshipT ownship;
  if (this->get_traffic_ownship(&ownship)) {
    const uint32_t now = millis();
    extrapolate_report(ownship.report, std::min((now - ownship.timestampMs) / 1000.0f, MAX_EXTRAPOLATE_S));
    TrafficT traffic[MAX_TRAFFIC_TRACKED];
    this->get_traffic(traffic, MAX_TRAFFIC_TRACKED);
    SignificantTargetSelector selector(ownship.report, this->threat_settings_);
    for (size_t i = 0; i != MAX_TRAFFIC_TRACKED && traffic[i].active; i++) {
      extrapolate_report(traffic[i].report, std::min((now - traffic[i].timestampMs) / 1000.0f, MAX_EXTRAPOLATE_S));
      selector.consider(i, traffic[i].report, !this->tow_watch_.check(ownship.report, traffic[i].report, now));
      threat.targets++;
    }
    if (selector.get_best() >= 0) {
      const gdl90PositionReport_t &best = traffic[selector.get_best()].report;
      threat.valid = true;
      threat.report = best;
      threat.assessment = selector.get_best_assessment();
      threat.north = trafficNorthing(&ownship.report, &best);
      threat.east = trafficEasting(&ownship.report, &best);
      threat.altitude = best.altitude - ownship.report.altitude;
    }
  }
  this->threat_ = threat;
  if (const uint16_t seconds = this->warnings_.check(this->threat_); seconds != 0) {
    ESP_LOGI(TAG, "Threat %s: close proximity in %u s", this->threat_.report.callsign, seconds);
    this->warning_callback_.call(seconds);
  }
  this->threat_callback_.call(this->threat_);
}

bool SkyEcho::get_ownship_position(OwnshipT *position) {
  *position = this->ownship_;
  return this->is_gps_connected_();
}

void SkyEcho::set_external_fix(const ExternalFix &fix) {
  gdl90PositionReport_t report;
  memset(&report, 0, sizeof(report));
  report.latitude = static_cast<float>(fix.latitude);
  report.longitude = static_cast<float>(fix.longitude);
  report.altitude = fix.altitude;
  report.isAltitudeValid = fix.altitude_valid;
  report.groundSpeed = fix.speed_valid ? fix.speed : 0.0f;
  report.isGroundSpeedValid = fix.speed_valid;
  report.track = fix.track;
  report.isTrackValid = fix.track_valid;
  const uint32_t now = millis();
  report.turnRate = this->external_recent_() ? estimate_turn_rate(this->external_.report, report,
                                                                  (now - this->external_.timestampMs) / 1000.0f)
                                             : 0.0f;
  this->external_.report = report;
  this->external_.timestampMs = now;
  this->external_altitude_ = fix.altitude;
  this->external_altitude_valid_ = fix.altitude_valid;
}

bool SkyEcho::get_traffic_ownship(OwnshipT *position) const {
  const bool skyecho = this->is_gps_connected_();
  if (!this->external_recent_()) {
    *position = this->ownship_;
    return skyecho;
  }
  *position = this->external_;
  // The traffic reports' altitudes are pressure altitudes, so the ownship's must be too while the SkyEcho gives one
  if (this->is_pressure_recent_()) {
    position->report.altitude = this->ownship_.report.altitude;
    position->report.isAltitudeValid = true;
  }
  // Only the SkyEcho reports a vertical speed
  if (skyecho) {
    position->report.verticalSpeed = this->ownship_.report.verticalSpeed;
    position->report.isVerticalSpeedValid = this->ownship_.report.isVerticalSpeedValid;
  }
  return true;
}

bool SkyEcho::traffic_geo_altitude_(float *meters) const {
  if (this->external_recent_() && this->external_altitude_valid_) {
    *meters = this->external_altitude_;
    return true;
  }
  return this->get_ownship_geo_altitude(meters);
}

bool SkyEcho::get_pressure_altitude(float *meters) const {
  if (!this->is_pressure_recent_())
    return false;
  *meters = this->ownship_.report.altitude;
  return true;
}

bool SkyEcho::get_ownship_age_ms(uint32_t *age_ms) const {
  if (this->ownship_.timestampMs == 0)
    return false;
  *age_ms = millis() - this->ownship_.timestampMs;
  return true;
}

bool SkyEcho::get_ownship_geo_altitude(float *meters) const {
  if (this->ownship_altitude_ms_ == 0 || millis() - this->ownship_altitude_ms_ >= MAX_POSITION_AGE_MS)
    return false;
  *meters = this->ownship_altitude_.geoAltitude;
  return true;
}

bool SkyEcho::get_heartbeat(gdl90Heartbeat_t *heartbeat) {
  *heartbeat = this->heartbeat_;
  return this->is_gps_connected_();
}

void SkyEcho::get_traffic(TrafficT *buffer, size_t cnt) {
  this->sort_traffic_();
  size_t copy_cnt = std::min(cnt, MAX_TRAFFIC_TRACKED);
  memcpy(buffer, this->traffic_, copy_cnt * sizeof(TrafficT));
}

void SkyEcho::process_packet(gdl90Data_t *packet, struct in_addr *src_addr) {
  switch (packet->id) {
    case GDL90_HEARTBEAT:
      ESP_LOGV(TAG, "Heartbeat @%d GPSvalid %s", (int) packet->heartbeat.timeStamp,
               packet->heartbeat.gpsPosValid ? LOG_STR_LITERAL("true") : LOG_STR_LITERAL("false"));
      this->set_heartbeat_(&packet->heartbeat);
      break;

    case GDL90_OWNSHIP_REPORT:
      ESP_LOGV(TAG, "Ownship report");
      this->set_ownship_position_(&packet->positionReport);
      this->update_ownship_from_gdl90_(packet->positionReport);
      break;

    case GDL90_TRAFFIC_REPORT:
      ESP_LOGV(TAG, "Traffic report");
      this->process_traffic_(&packet->positionReport);
      this->traffic_manager_.update_from_gdl90(packet->positionReport);
      break;

    case GDL90_OWNSHIP_GEO_ALT:
      ESP_LOGV(TAG, "Geo Alt: %.1f m", packet->ownshipAltitude.geoAltitude);
      this->ownship_altitude_ = packet->ownshipAltitude;
      this->ownship_altitude_ms_ = millis();
      break;

    case GDL90_FOREFLIGHT_ID:
      ESP_LOGV(TAG, "Foreflight ID: %s", packet->foreflightId.name);
      break;

    case GDL90_STRATUX_STATUS:
      ESP_LOGV(TAG, "Stratux status: GPS fix %d, sats %d/%d locked, %.1f°C, %d towers", packet->stratuxStatus.gpsFix,
               packet->stratuxStatus.satellitesLocked, packet->stratuxStatus.satellitesTracked,
               packet->stratuxStatus.cpuTemperature, packet->stratuxStatus.towerCount);
      break;

    default:
      ESP_LOGD(TAG, "Received unhandled packet type %d", packet->id);
      break;
  }
}

void SkyEcho::block_callback(const gdlDataPacket_t *packet, in_addr *src_addr) {
  gdl90Data_t data;
  if (packet->err != GDL90_ERR_NONE) {
    ESP_LOGD(TAG, "DecodeBlock failed - %s: id %d, len %d", gdl90ErrorMessage(packet->err), packet->data[0],
             packet->len);
  } else {
    memset(&data, 0, sizeof(data));
    gdl90Err_t err = gdl90DecodeBlock(packet->data, packet->len, &data);
    if (err == GDL90_ERR_NONE) {
      process_packet(&data, src_addr);
    } else {
      ESP_LOGD(TAG, "Decode packet id %d failed with err %s", data.id, gdl90ErrorMessage(err));
    }
  }
}

void SkyEcho::ping_() const {
  if (!network::is_connected())
    return;
  for (int i : PINGPORTS) {
    struct sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(i);
    addr.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    auto err = this->ping_socket_->sendto(PINGPAYLOAD, strlen(PINGPAYLOAD), 0, reinterpret_cast<sockaddr *>(&addr),
                                          sizeof(addr));
    if (err < 0) {
      ESP_LOGD(TAG, "Sendto failed on port %d with err %d", i, (int) err);
    }
  }
}

void SkyEcho::generate_simulated_ownship_() {
  // Only generate if simulation is enabled and we don't have a valid position
  if (!this->simulate_ || this->is_gps_connected_())
    return;

  // Create simulated ownship position (somewhere over Europe as an example)
  gdl90PositionReport_t sim_ownship = {};

  // Simulated location with some variation based on time
  uint32_t now = millis();
  float time_offset = (now / 10000) % 100;  // Changes slowly over time

  sim_ownship.latitude = 46.5f + (time_offset * 0.001f);
  sim_ownship.longitude = 13.5f + (time_offset * 0.001f);
  sim_ownship.altitude = 1500.0f + (time_offset * 2.0f);  // 1500-1700m
  sim_ownship.isAltitudeValid = true;
  sim_ownship.isGroundSpeedValid = true;
  sim_ownship.groundSpeed = 30.0f;  // 30 m/s (~60 knots)
  sim_ownship.track = 90.0f;        // Heading east
  sim_ownship.isTrackValid = true;
  sim_ownship.verticalSpeed = 0.5f;  // Slight climb
  sim_ownship.isVerticalSpeedValid = true;
  sim_ownship.address = 0x123456;
  sim_ownship.addressType = EmitterAdsbIcao;
  sim_ownship.category = Small;
  snprintf(sim_ownship.callsign, sizeof(sim_ownship.callsign), "SIMOWN");
  sim_ownship.isInFlight = true;
  sim_ownship.NACp = 9;

  // Set simulated ownship
  this->set_ownship_position_(&sim_ownship);

  // Also set a simulated heartbeat
  gdl90Heartbeat_t sim_heartbeat = {};
  sim_heartbeat.gpsPosValid = true;
  sim_heartbeat.timeStamp = (now / 1000) % 86400;  // Seconds since midnight
  sim_heartbeat.utcOk = true;
  this->set_heartbeat_(&sim_heartbeat);

  ESP_LOGV(TAG, "Generated simulated ownship position");
}

void SkyEcho::generate_simulated_traffic_() {
  // Only generate simulated traffic if simulation enabled, we have ownship, but no real traffic
  if (!this->simulate_ || !this->is_gps_connected_() || this->get_active_traffic_count_() > 0)
    return;

  // Generate 2 simulated traffic targets
  for (int i = 0; i < 2; i++) {
    gdl90PositionReport_t sim_traffic = {};

    // Position relative to ownship (offset in degrees)
    float lat_offset = (i == 0 ? 0.01f : -0.01f);   // ~1.1 km north/south
    float lon_offset = (i == 0 ? 0.01f : -0.005f);  // ~1.1 km east or 0.5 km west

    sim_traffic.latitude = this->ownship_.report.latitude + lat_offset;
    sim_traffic.longitude = this->ownship_.report.longitude + lon_offset;
    sim_traffic.altitude = this->ownship_.report.altitude + (i == 0 ? 100.0f : -50.0f);  // +100m or -50m
    sim_traffic.groundSpeed = 25.0f + i * 5.0f;                                          // 25 or 30 m/s
    sim_traffic.track = 45.0f + i * 90.0f;                                               // 45° or 135°
    sim_traffic.isTrackValid = true;
    sim_traffic.verticalSpeed = (i == 0 ? 2.0f : -1.0f);  // +2 or -1 m/s
    sim_traffic.isVerticalSpeedValid = true;
    sim_traffic.address = 0xABCD00 + i;  // Simulated addresses
    sim_traffic.addressType = EmitterAdsbIcao;
    sim_traffic.category = (i == 0 ? Small : Glider);
    snprintf(sim_traffic.callsign, sizeof(sim_traffic.callsign), "SIM%d", i + 1);
    sim_traffic.isInFlight = true;
    sim_traffic.NACp = 9;

    // Process as if it were real traffic
    this->process_traffic_(&sim_traffic);
  }
}

void SkyEcho::set_ownship_position_(const gdl90PositionReport_t *position) {
  const uint32_t now = millis();
  const float turn_rate =
      this->ownship_.timestampMs == 0
          ? 0.0f
          : estimate_turn_rate(this->ownship_.report, *position, (now - this->ownship_.timestampMs) / 1000.0f);
  this->ownship_.report = *position;
  this->ownship_.report.turnRate = turn_rate;
  this->ownship_.timestampMs = now;
  ESP_LOGV(TAG, "Ownship: lat=%.4f lon=%.4f alt=%.0fm spd=%.0fm/s", position->latitude, position->longitude,
           position->altitude, position->groundSpeed);
}

void SkyEcho::set_heartbeat_(const gdl90Heartbeat_t *heartbeat) { this->heartbeat_ = *heartbeat; }

bool SkyEcho::is_gps_connected_() const {
  return this->heartbeat_.gpsPosValid && this->ownship_.timestampMs > 0 &&
         (millis() - this->ownship_.timestampMs) < MAX_POSITION_AGE_MS;
}

// The barometer works without a GPS fix: only the report's age and altitude flag count
bool SkyEcho::is_pressure_recent_() const {
  return this->ownship_.timestampMs > 0 && (millis() - this->ownship_.timestampMs) < MAX_POSITION_AGE_MS &&
         this->ownship_.report.isAltitudeValid;
}

int SkyEcho::compare_traffic(const void *tp1, const void *tp2) {
  const TrafficT *t1 = (const TrafficT *) tp1;
  const TrafficT *t2 = (const TrafficT *) tp2;

  if (!t1->active && !t2->active)
    return 0;
  if (!t2->active)
    return -1;
  if (!t1->active)
    return 1;
  return (int) ((t1->distance - t2->distance) * 1000.0f);
}

void SkyEcho::sort_traffic_() {
  uint32_t now = millis();
  uint32_t old_ms = now - MAX_TRAFFIC_AGE_MS;

  // Mark old traffic as inactive
  for (auto &i : this->traffic_) {
    if (i.active && i.timestampMs < old_ms) {
      i.active = false;
    }
  }

  // Sort by active status and distance
  qsort(this->traffic_, MAX_TRAFFIC_TRACKED, sizeof(TrafficT), compare_traffic);
}

TrafficT *SkyEcho::get_entry_() {
  this->sort_traffic_();
  // The last one is the furthest away, or unused
  return &this->traffic_[MAX_TRAFFIC_TRACKED - 1];
}

void SkyEcho::update_traffic_(TrafficT *tp, const gdl90PositionReport_t *report, float distance) {
  const uint32_t now = millis();
  // A slot taken over from another aircraft has no track history to work from.
  const bool same =
      tp->active && tp->report.addressType == report->addressType && tp->report.address == report->address;
  const float turn_rate = same ? estimate_turn_rate(tp->report, *report, (now - tp->timestampMs) / 1000.0f) : 0.0f;
  tp->timestampMs = now;
  tp->report = *report;
  tp->report.turnRate = turn_rate;
  tp->distance = distance;
  tp->active = true;
  ESP_LOGI(TAG, "Traffic: %s dist=%.0fm alt=%.0fm spd=%.0fm/s vs=%.0fm/s", report->callsign, distance, report->altitude,
           report->groundSpeed, report->verticalSpeed);
}

void SkyEcho::process_traffic_(const gdl90PositionReport_t *report) {
  OwnshipT ownship;
  if (!this->get_traffic_ownship(&ownship))
    return;

  float distance = trafficDistance(&ownship.report, report);

  // Check if target is already in our list
  for (auto &i : this->traffic_) {
    if (i.report.addressType == report->addressType && i.report.address == report->address) {
      this->update_traffic_(&i, report, distance);
      return;
    }
  }

  // Get a slot for new traffic
  TrafficT *tp = this->get_entry_();

  // Use the slot if it's outdated or further away than the new target
  if (!tp->active || tp->distance > distance) {
    this->update_traffic_(tp, report, distance);
  }
}

void SkyEcho::add_flarm_target(const FlarmTarget &target) {
  OwnshipT ownship;
  if (!this->get_traffic_ownship(&ownship))
    return;
  float geo_altitude = 0;
  const bool has_geo = this->traffic_geo_altitude_(&geo_altitude);
  gdl90PositionReport_t report = flarm_report(target, ownship.report, has_geo, geo_altitude);
  if (this->filter_own_flarm_) {
    uint32_t own;
    const bool known = this->own_flarm_.get_own_address(&own);
    if (this->own_flarm_.is_own(ownship.report, report, millis())) {
      if (!known && this->own_flarm_.get_own_address(&own)) {
        ESP_LOGI(TAG, "FLARM %06" PRIX32 " is this aircraft's own; it is ignored from now on", own);
      }
      return;
    }
  }
  this->flarm_targets_++;
  // The same aircraft as one the SkyEcho reports, by its address, keeps that entry's type and callsign, so that it
  // stays one target
  for (auto &i : this->traffic_) {
    if (i.active && i.report.address == report.address) {
      report.addressType = i.report.addressType;
      if (i.report.callsign[0] != 0 && i.report.callsign[0] != ' ')
        memcpy(report.callsign, i.report.callsign, sizeof(report.callsign));
      break;
    }
  }
  this->process_traffic_(&report);
}

size_t SkyEcho::get_active_traffic_count_() {
  size_t count = 0;
  uint32_t now = millis();
  uint32_t old_ms = now - MAX_TRAFFIC_AGE_MS;

  for (auto &i : this->traffic_) {
    if (i.active && i.timestampMs >= old_ms) {
      count++;
    }
  }
  return count;
}

// FLARM support methods

void SkyEcho::set_flarm_uart(uart::UARTComponent *uart) {
  this->flarm_uart_ = uart;
  // Set up FLARM parser callbacks
  this->flarm_parser_.set_pflau_callback([this](const FlarmPflau &data) { this->process_flarm_pflau_(data); });
  this->flarm_parser_.set_pflaa_callback([this](const FlarmPflaa &data) { this->process_flarm_pflaa_(data); });
  this->flarm_parser_.set_ownship_callback([this](const OwnshipPosition &data) { this->process_flarm_ownship_(data); });
}

void SkyEcho::process_flarm_uart_() {
  if (this->flarm_uart_ == nullptr)
    return;

  uint8_t buf[128];
  uint8_t idx = 0;
  while (this->flarm_uart_->available()) {
    this->flarm_uart_->read_byte(buf + idx);
    if (++idx == sizeof buf)
      break;
  }
  if (idx != 0) {
    ESP_LOGVV(TAG, "Processing %d bytes from FLARM UART", idx);
    this->flarm_data_callback_.call(buf, (size_t) idx);
    this->flarm_parser_.process_bytes(buf, idx);
  }
}

void SkyEcho::process_flarm_pflau_(const FlarmPflau &data) {
  ESP_LOGD(TAG, "FLARM PFLAU: rx=%d tx=%d gps=%d power=%d alarm=%d", data.rx, data.tx, data.gps, data.power,
           data.alarm_level);
  if (data.id_valid) {
    ESP_LOGD(TAG, "  Target ID: %06" PRIX32 ", bearing=%d, vertical=%" PRId32 ", distance=%" PRIu32, data.id,
             data.relative_bearing, data.relative_vertical, data.relative_distance);
  }
}

void SkyEcho::process_flarm_pflaa_(const FlarmPflaa &data) {
  ESP_LOGD(TAG, "FLARM PFLAA: ID=%06" PRIX32 " alarm=%d N=%" PRId32 " E=%" PRId32 " V=%" PRId32, data.id,
           data.alarm_level, data.relative_north, data.relative_east, data.relative_vertical);
  // Feed to traffic manager for merging
  this->traffic_manager_.update_from_flarm(data);
}

void SkyEcho::process_flarm_ownship_(const OwnshipPosition &data) {
  ESP_LOGD(TAG, "FLARM Ownship: lat=%.6f, lon=%.6f, alt_msl=%.1f m, alt_baro=%.1f m", data.latitude, data.longitude,
           data.altitude_msl, data.altitude_baro);
  if (data.speed_valid) {
    ESP_LOGD(TAG, "  Speed=%.1f m/s, Track=%.1f deg", data.ground_speed, data.track);
  }
  // Update traffic manager with ownship position for relative-to-absolute conversion
  this->traffic_manager_.set_ownship(data);
}

void SkyEcho::update_ownship_from_gdl90_(const gdl90PositionReport_t &report) {
  // Update traffic manager ownship from GDL90 if we don't have FLARM GPS
  const OwnshipPosition &flarm_ownship = this->flarm_parser_.get_ownship();
  if (!flarm_ownship.position_valid) {
    OwnshipPosition ownship{};
    ownship.latitude = report.latitude;
    ownship.longitude = report.longitude;
    ownship.altitude_msl = report.altitude;
    ownship.ground_speed = report.groundSpeed;
    ownship.track = report.track;
    ownship.position_valid = true;
    ownship.altitude_msl_valid = true;
    ownship.speed_valid = true;
    ownship.track_valid = report.isHeading;
    ownship.timestamp_ms = millis();
    this->traffic_manager_.set_ownship(ownship);
  }
}

}  // namespace esphome::skyecho
