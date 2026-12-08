#pragma once
// Deep sleep for the tug relay while the display sleeps (tug-relay-tracker.yaml): woken by the display's TX line, the
// relay's RX pin, going high as the display starts.

#include <driver/gpio.h>
#include <driver/rtc_io.h>
#include <esp_sleep.h>

namespace relay_sleep {

/// The relay's RX pin from the display, as wired (display_rx_pin)
static constexpr gpio_num_t RX_PIN = GPIO_NUM_4;

/// True after a wake by the display, with the pin given back to the UART
inline bool woken_by_display() {
  if (esp_sleep_get_wakeup_cause() != ESP_SLEEP_WAKEUP_EXT0)
    return false;
  rtc_gpio_deinit(RX_PIN);
  return true;
}

inline bool line_high() { return gpio_get_level(RX_PIN) != 0; }

/// Sleeps until the line goes high; a pull-down keeps it low while the display's pad floats
inline void sleep_until_line_high() {
  rtc_gpio_init(RX_PIN);
  rtc_gpio_set_direction(RX_PIN, RTC_GPIO_MODE_INPUT_ONLY);
  rtc_gpio_pullup_dis(RX_PIN);
  rtc_gpio_pulldown_en(RX_PIN);
  esp_sleep_enable_ext0_wakeup(RX_PIN, 1);
  esp_deep_sleep_start();
}

}  // namespace relay_sleep
