#pragma once

#include <cmath>

namespace esphome::tug_logger {

/// Below this the status bar warns that the battery is low.
static constexpr int BATTERY_LOW_PERCENT = 20;

/// The charge left in a single-cell LiPo, in percent, from its voltage at rest; -1 for no reading.
inline int battery_percent(float volts) {
  // Voltage at each 10% of charge, from 0% to 100%
  static constexpr float CURVE[11] = {3.30f, 3.60f, 3.69f, 3.73f, 3.77f, 3.80f, 3.84f, 3.89f, 3.96f, 4.06f, 4.18f};
  if (std::isnan(volts))
    return -1;
  if (volts <= CURVE[0])
    return 0;
  for (int i = 1; i != 11; i++) {
    if (volts < CURVE[i])
      return int(std::lround(10.0f * (i - 1) + 10.0f * (volts - CURVE[i - 1]) / (CURVE[i] - CURVE[i - 1])));
  }
  return 100;
}

/// A Material Design Icons battery glyph in UTF-8 (bold_28's extras): charging, low, or the level to the nearest
/// tenth, as battery-10 to battery for 10% to 100%.
inline const char *battery_icon(int percent, bool charging, int low_percent) {
  static const char *const LEVELS[10] = {
      "\U000F007A", "\U000F007B", "\U000F007C", "\U000F007D", "\U000F007E",
      "\U000F007F", "\U000F0080", "\U000F0081", "\U000F0082", "\U000F0079",
  };
  if (charging)
    return "\U000F0084";
  if (percent < low_percent)
    return "\U000F0083";
  const int tenth = (percent + 5) / 10;
  return LEVELS[tenth < 1 ? 0 : tenth > 10 ? 9 : tenth - 1];
}

}  // namespace esphome::tug_logger
