#include <gtest/gtest.h>

#include "esphome/components/tug_logger/battery.h"

namespace esphome::tug_logger::testing {

TEST(TugBattery, PercentFollowsTheLipoCurve) {
  EXPECT_EQ(battery_percent(4.25f), 100);
  EXPECT_EQ(battery_percent(4.18f), 100);
  EXPECT_EQ(battery_percent(3.84f), 60);
  EXPECT_EQ(battery_percent(3.71f), 25);
  EXPECT_EQ(battery_percent(3.30f), 0);
  EXPECT_EQ(battery_percent(3.00f), 0);
}

TEST(TugBattery, IconShowsChargingLowOrTheLevel) {
  EXPECT_STREQ(battery_icon(50, true, 20), "\U000F0084");
  EXPECT_STREQ(battery_icon(15, false, 20), "\U000F0083");
  EXPECT_STREQ(battery_icon(100, false, 20), "\U000F0079");
  EXPECT_STREQ(battery_icon(84, false, 20), "\U000F0081");
  EXPECT_STREQ(battery_icon(25, false, 20), "\U000F007C");
}

TEST(TugBattery, NoReadingIsMinusOne) { EXPECT_EQ(battery_percent(NAN), -1); }

}  // namespace esphome::tug_logger::testing
