#pragma once
// The D1001's green button as the wake from sleep (tug-d1001.yaml): it reads high while pressed.

#include <cstdint>

#include <driver/gpio.h>
#include <driver/rtc_io.h>
#include <esp_sleep.h>
#include <esp_timer.h>

#include "esphome/core/application.h"
#include "esphome/core/hal.h"
#include "esphome/core/preferences.h"
#include "esphome/components/safe_mode/safe_mode.h"

namespace d1001_power {

static constexpr gpio_num_t BUTTON = GPIO_NUM_3;

/// True when the button woke the device and was let go before hold_ms from the start, which counts the time taken
/// to boot
inline bool woken_but_not_held(uint32_t hold_ms) {
  if (esp_sleep_get_wakeup_cause() != ESP_SLEEP_WAKEUP_EXT1)
    return false;
  while (rtc_gpio_get_level(BUTTON) != 0 && esp_timer_get_time() < int64_t(hold_ms) * 1000) {
    esphome::delay(10);
    esphome::App.feed_wdt();
  }
  if (rtc_gpio_get_level(BUTTON) == 0)
    return true;
  // Back to a plain GPIO, for the binary sensor
  rtc_gpio_deinit(BUTTON);
  return false;
}

/// Holds the backlight off for the sleep, and the C6 in reset at the last moment: esp_hosted aborts if it sees the C6
/// go away
inline void hold_for_sleep() {
  gpio_reset_pin(GPIO_NUM_14);
  gpio_set_direction(GPIO_NUM_14, GPIO_MODE_OUTPUT);
  gpio_set_level(GPIO_NUM_14, 0);
  gpio_hold_en(GPIO_NUM_14);
  esp_deep_sleep_register_hook(+[]() {
    gpio_set_direction(GPIO_NUM_13, GPIO_MODE_OUTPUT);
    gpio_set_level(GPIO_NUM_13, 0);
    gpio_hold_en(GPIO_NUM_13);
  });
}

/// Clears safe_mode's count of failed starts, which a start that sleeps again at once would add to
inline void clear_boot_count() {
  auto pref = esphome::global_preferences->make_preference<uint32_t>(esphome::safe_mode::RTC_KEY, true);
  uint32_t zero = 0;
  pref.save(&zero);
  esphome::global_preferences->sync();
}

/// Sleeps until the button is pressed, with the pads held as they were
inline void sleep_until_pressed() {
  esp_sleep_enable_ext1_wakeup(1ULL << BUTTON, ESP_EXT1_WAKEUP_ANY_HIGH);
  esp_deep_sleep_start();
}

}  // namespace d1001_power
