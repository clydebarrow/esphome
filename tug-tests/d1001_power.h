#pragma once
// The D1001's green button as the wake from sleep (tug-d1001.yaml): it reads high while pressed.

#include <cstdint>

#include <driver/gpio.h>
#include <driver/rtc_io.h>
#include <esp_sleep.h>

#include "esphome/core/application.h"
#include "esphome/core/hal.h"

namespace d1001_power {

static constexpr gpio_num_t BUTTON = GPIO_NUM_3;

/// True when the button woke the device and was let go within hold_ms of now
inline bool woken_but_not_held(uint32_t hold_ms) {
  if (esp_sleep_get_wakeup_cause() != ESP_SLEEP_WAKEUP_EXT1)
    return false;
  const uint32_t start = esphome::millis();
  while (rtc_gpio_get_level(BUTTON) != 0 && esphome::millis() - start < hold_ms) {
    esphome::delay(10);
    esphome::App.feed_wdt();
  }
  if (rtc_gpio_get_level(BUTTON) == 0)
    return true;
  // Back to a plain GPIO, for the binary sensor
  rtc_gpio_deinit(BUTTON);
  return false;
}

/// Sleeps until the button is pressed, with the pads held as they were
inline void sleep_until_pressed() {
  esp_sleep_enable_ext1_wakeup(1ULL << BUTTON, ESP_EXT1_WAKEUP_ANY_HIGH);
  esp_deep_sleep_start();
}

}  // namespace d1001_power
