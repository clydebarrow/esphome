#include <gtest/gtest.h>

#include "esphome/components/flarm_receiver/own_flarm.h"

namespace esphome::flarm_receiver::testing {

using Result = OwnFlarmFilter::Result;

// Packets every 5 s from 0 to end_ms, at the distance distance_at() gives; returns the last result
template<typename F> Result feed(OwnFlarmFilter &filter, uint32_t address, uint32_t end_ms, F distance_at) {
  Result result = Result::TRAFFIC;
  for (uint32_t t = 0; t <= end_ms; t += 5000) {
    result = filter.on_packet(address, distance_at(t), 1, 0, 0, t);
    if (result == Result::LEARNED)
      return result;
  }
  return result;
}

TEST(OwnFlarm, LearnedAfterAMinuteWithinAFewMeters) {
  OwnFlarmFilter filter;
  EXPECT_EQ(feed(filter, 0xDD1234, 55000, [](uint32_t) { return 3.0f; }), Result::TRAFFIC);
  EXPECT_EQ(filter.on_packet(0xDD1234, 3, 1, 0, 0, 60000), Result::LEARNED);
  EXPECT_EQ(filter.on_packet(0xDD1234, 3, 1, 30, 30, 61000), Result::OWN);
  // Another aircraft nearby is still traffic
  EXPECT_EQ(filter.on_packet(0xDD5678, 200, 1, 0, 0, 61000), Result::TRAFFIC);
}

TEST(OwnFlarm, NotLearnedForAGliderParkedAlongside) {
  OwnFlarmFilter filter;
  // Wing to wing, or nose to tail on the grid
  EXPECT_EQ(feed(filter, 0xDD1234, 600000, [](uint32_t) { return 9.0f; }), Result::TRAFFIC);
  OwnFlarmFilter far;
  EXPECT_EQ(feed(far, 0xDD1234, 600000, [](uint32_t) { return 20.0f; }), Result::TRAFFIC);
}

TEST(OwnFlarm, AllowsSomeGpsNoise) {
  OwnFlarmFilter filter;
  // One packet in six at 8 m: 83% within 5 m
  EXPECT_EQ(feed(filter, 0xDD1234, 60000, [](uint32_t t) { return t % 30000 == 10000 ? 8.0f : 2.0f; }),
            Result::LEARNED);
  // One in three at 8 m is too many
  OwnFlarmFilter noisy;
  EXPECT_EQ(feed(noisy, 0xDD1234, 300000, [](uint32_t t) { return t % 15000 == 0 ? 8.0f : 2.0f; }), Result::TRAFFIC);
  // One packet beyond 15 m starts the wait again
  OwnFlarmFilter jump;
  EXPECT_EQ(feed(jump, 0xDD1234, 60000, [](uint32_t t) { return t == 50000 ? 16.0f : 2.0f; }), Result::TRAFFIC);
}

TEST(OwnFlarm, HeightCounts) {
  OwnFlarmFilter filter;
  for (uint32_t t = 0; t <= 300000; t += 5000)
    EXPECT_EQ(filter.on_packet(0xDD1234, 2, 8, 0, 0, t), Result::TRAFFIC);
}

TEST(OwnFlarm, NotLearnedInFlight) {
  OwnFlarmFilter filter;
  for (uint32_t t = 0; t <= 120000; t += 5000)
    EXPECT_EQ(filter.on_packet(0xDD1234, 2, 1, 25, 25, t), Result::TRAFFIC);
}

TEST(OwnFlarm, NotLearnedAfterAGapOrWithoutAPosition) {
  OwnFlarmFilter filter;
  EXPECT_EQ(filter.on_packet(0xDD1234, 2, 1, 0, 0, 0), Result::TRAFFIC);
  EXPECT_EQ(filter.on_packet(0xDD1234, 2, 1, 0, 0, 25000), Result::TRAFFIC);
  // Not heard for over 30 s, so the minute starts again
  for (uint32_t t = 60000; t < 120000; t += 5000)
    EXPECT_EQ(filter.on_packet(0xDD1234, 2, 1, 0, 0, t), Result::TRAFFIC);
  EXPECT_EQ(filter.on_packet(0xDD1234, 2, 1, 0, 0, 120000), Result::LEARNED);
  OwnFlarmFilter unplaced;
  for (uint32_t t = 0; t <= 120000; t += 5000)
    EXPECT_EQ(unplaced.on_packet(0xDD1234, -1, 0, 0, 0, t), Result::TRAFFIC);
}

TEST(OwnFlarm, ForgottenWhenFarAway) {
  OwnFlarmFilter filter;
  ASSERT_EQ(feed(filter, 0xDD1234, 60000, [](uint32_t) { return 2.0f; }), Result::LEARNED);
  // One far packet, as from a wrong key, is not enough
  EXPECT_EQ(filter.on_packet(0xDD1234, 5000, 1, 0, 0, 61000), Result::OWN);
  EXPECT_EQ(filter.on_packet(0xDD1234, 2, 1, 0, 0, 62000), Result::OWN);
  EXPECT_EQ(filter.on_packet(0xDD1234, 400, 1, 30, 30, 63000), Result::OWN);
  EXPECT_EQ(filter.on_packet(0xDD1234, 450, 1, 30, 30, 64000), Result::OWN);
  EXPECT_EQ(filter.on_packet(0xDD1234, 500, 1, 30, 30, 65000), Result::FORGOTTEN);
  EXPECT_EQ(filter.on_packet(0xDD1234, 500, 1, 30, 30, 66000), Result::TRAFFIC);
}

}  // namespace esphome::flarm_receiver::testing
