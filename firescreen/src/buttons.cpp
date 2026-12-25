#include "buttons.h"

#include <Arduino.h>
#include <driver/rtc_io.h>
#include <esp_sleep.h>

#include "config.h"

namespace buttons {
namespace {

constexpr uint64_t kWakeMask = (1ULL << PIN_KEY_REFRESH) |
                               (1ULL << PIN_KEY_RANGE) |
                               (1ULL << PIN_KEY_FULL);

// Pads armAndSleep() latches with an RTC pad hold for deep sleep.
constexpr int kHeldPins[] = {PIN_BATT_EN, PIN_KEY_REFRESH, PIN_KEY_RANGE,
                             PIN_KEY_FULL};

// Given by the refresh key's release edge while refreshKeyHeldLong() waits.
SemaphoreHandle_t sRefreshReleased = nullptr;

void ARDUINO_ISR_ATTR onRefreshKeyReleased() {
  BaseType_t woken = pdFALSE;
  xSemaphoreGiveFromISR(sRefreshReleased, &woken);
  if (woken) portYIELD_FROM_ISR();
}

}  // namespace

Wake cause() {
  // A pad hold survives the wake reset. Release them all so pinMode() and
  // digitalWrite() take effect again (readBattery() drives PIN_BATT_EN; the
  // key pads are also held by ESP-IDF itself for EXT1 wakeup).
  for (int pin : kHeldPins) rtc_gpio_hold_dis(static_cast<gpio_num_t>(pin));
  switch (esp_sleep_get_wakeup_cause()) {
    case ESP_SLEEP_WAKEUP_EXT1: {
      uint64_t status = esp_sleep_get_ext1_wakeup_status();
      if (status & (1ULL << PIN_KEY_RANGE)) return Wake::RangeKey;
      if (status & (1ULL << PIN_KEY_FULL)) return Wake::FullKey;
      return Wake::RefreshKey;
    }
    case ESP_SLEEP_WAKEUP_TIMER:
      return Wake::Timer;
    default:
      return Wake::FirstBoot;
  }
}

// Sleeps until the key's release edge (GPIO interrupt) or the hold time,
// instead of sampling the pin every few ms. A contact bounce that wakes the
// wait while the key still reads low just goes back to sleep for the rest.
bool refreshKeyHeldLong() {
  pinMode(PIN_KEY_REFRESH, INPUT_PULLUP);
  if (!sRefreshReleased) sRefreshReleased = xSemaphoreCreateBinary();
  if (!sRefreshReleased) return false;
  xSemaphoreTake(sRefreshReleased, 0);  // drop a stale release
  attachInterrupt(PIN_KEY_REFRESH, onRefreshKeyReleased, RISING);
  uint32_t start = millis();
  bool held = false;
  // The pin is read after the interrupt is armed, so a release just before
  // it is seen here, and one after it gives the semaphore.
  while (digitalRead(PIN_KEY_REFRESH) == LOW) {
    uint32_t elapsed = millis() - start;
    if (elapsed >= KEY_HOLD_FULL_MS) {
      held = true;
      break;
    }
    xSemaphoreTake(sRefreshReleased,
                   pdMS_TO_TICKS(KEY_HOLD_FULL_MS - elapsed) + 1);
  }
  detachInterrupt(PIN_KEY_REFRESH);
  return held;
}

void armAndSleep(uint64_t sleepUs) {
  // Keep the battery divider switched off while asleep. Digital outputs are
  // not kept in deep sleep (the pad would float and could leave the divider
  // half on), and RTC IO pulls are dropped because RTC_PERIPH powers down
  // (we only use timer + EXT1 wakeups). Drive it low and latch that with the
  // RTC pad hold, which lives in the always-on domain; cause() releases it.
  pinMode(PIN_BATT_EN, OUTPUT);
  digitalWrite(PIN_BATT_EN, LOW);
  rtc_gpio_hold_en(static_cast<gpio_num_t>(PIN_BATT_EN));
  // Buttons short to GND; keep their pullups alive through deep sleep.
  for (int pin : {PIN_KEY_REFRESH, PIN_KEY_RANGE, PIN_KEY_FULL}) {
    rtc_gpio_pullup_en(static_cast<gpio_num_t>(pin));
    rtc_gpio_pulldown_dis(static_cast<gpio_num_t>(pin));
  }
  esp_sleep_enable_ext1_wakeup(kWakeMask, ESP_EXT1_WAKEUP_ANY_LOW);
  esp_sleep_enable_timer_wakeup(sleepUs);
  esp_deep_sleep_start();
  __builtin_unreachable();
}

}  // namespace buttons
