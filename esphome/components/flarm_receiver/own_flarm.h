#pragma once

#include <array>
#include <cstdint>

namespace esphome::flarm_receiver {

/**
 * Finds the FLARM in the same aircraft, so its packets are not reported as traffic: one that stays within a few
 * meters of this receiver on the ground for LEARN_MS is taken as it, and forgotten once it is heard far away. The
 * limits allow for the difference between the two GPS fixes: most packets must be within NEAR_M, and none beyond
 * LIMIT_M.
 */
class OwnFlarmFilter {
 public:
  /// Within this horizontal distance and height difference, in meters, a packet counts as beside this receiver
  static constexpr float NEAR_M = 5.0f;
  /// At least NEAR_PERCENT of the packets must be beside this receiver
  static constexpr uint32_t NEAR_PERCENT = 80;
  /// A packet farther than this, horizontally or vertically, starts the wait again
  static constexpr float LIMIT_M = 15.0f;
  /// Both slower than this, in meters per second, counts as on the ground
  static constexpr float GROUND_SPEED_MPS = 8.0f;
  static constexpr uint32_t LEARN_MS = 60000;
  static constexpr uint16_t MIN_PACKETS = 5;
  /// A gap longer than this between packets starts the wait again
  static constexpr uint32_t GAP_MS = 30000;
  /// A FLARM taken as this aircraft's is forgotten after FAR_PACKETS packets in a row farther than this
  static constexpr float FAR_M = 300.0f;
  static constexpr uint8_t FAR_PACKETS = 3;

  enum class Result {
    TRAFFIC,    ///< Report it
    OWN,        ///< This aircraft's own FLARM: drop it
    LEARNED,    ///< Just taken as this aircraft's own FLARM: drop it
    FORGOTTEN,  ///< No longer taken as this aircraft's own: report it
  };

  /// A packet from \p address, \p distance and \p height meters away, with this receiver and the sender moving at
  /// \p own_speed and \p speed. distance is negative when this receiver's position is not known.
  Result on_packet(uint32_t address, float distance, float height, float own_speed, float speed, uint32_t now) {
    for (auto &own : this->own_) {
      if (own.address != address)
        continue;
      if (distance < 0 || distance <= FAR_M) {
        own.far = 0;
        return Result::OWN;
      }
      if (++own.far < FAR_PACKETS)
        return Result::OWN;
      own.address = 0;
      return Result::FORGOTTEN;
    }
    if (distance < 0)
      return Result::TRAFFIC;
    Candidate *candidate = nullptr;
    for (auto &entry : this->candidates_) {
      if (entry.address == address) {
        candidate = &entry;
        break;
      }
    }
    const bool within =
        distance <= LIMIT_M && height <= LIMIT_M && own_speed < GROUND_SPEED_MPS && speed < GROUND_SPEED_MPS;
    if (!within) {
      if (candidate != nullptr)
        candidate->address = 0;
      return Result::TRAFFIC;
    }
    if (candidate == nullptr || now - candidate->last_ms > GAP_MS) {
      if (candidate == nullptr)
        candidate = this->free_candidate_(now);
      *candidate = Candidate{address, now, now, 0, 0};
    }
    candidate->last_ms = now;
    candidate->packets++;
    if (distance < NEAR_M && height < NEAR_M)
      candidate->near++;
    if (now - candidate->first_ms < LEARN_MS || candidate->packets < MIN_PACKETS)
      return Result::TRAFFIC;
    if (uint32_t(candidate->near) * 100 < uint32_t(candidate->packets) * NEAR_PERCENT) {
      // Not beside it often enough in this minute: the next one is counted afresh
      *candidate = Candidate{address, now, now, 0, 0};
      return Result::TRAFFIC;
    }
    candidate->address = 0;
    Own *slot = &this->own_[0];
    for (auto &own : this->own_) {
      if (own.address == 0) {
        slot = &own;
        break;
      }
    }
    *slot = Own{address, 0};
    return Result::LEARNED;
  }

 protected:
  struct Own {
    uint32_t address;
    uint8_t far;
  };
  struct Candidate {
    uint32_t address;
    uint32_t first_ms;
    uint32_t last_ms;
    uint16_t packets;
    uint16_t near;
  };

  /// An empty candidate, or the one heard longest ago
  Candidate *free_candidate_(uint32_t now) {
    Candidate *oldest = &this->candidates_[0];
    for (auto &entry : this->candidates_) {
      if (entry.address == 0)
        return &entry;
      if (now - entry.last_ms > now - oldest->last_ms)
        oldest = &entry;
    }
    return oldest;
  }

  std::array<Own, 2> own_{};
  std::array<Candidate, 4> candidates_{};
};

}  // namespace esphome::flarm_receiver
