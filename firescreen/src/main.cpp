// Firescreen — weather + air-quality dashboard for the TRMNL OG DIY Kit.
//
// Lifecycle: the device lives in deep sleep and wakes shortly after each
// new sensor reading (every REFRESH_INTERVAL_S) or on a button (which also
// shows a spinner at the cross intersection), fetches Open-Meteo + homelab
// AQI + AirNow, renders, updates
// the e-ink (fast partial refresh; full every PARTIAL_PER_FULL cycles) and
// goes back to sleep with WiFi and the panel powered down. Every data
// source is optional per cycle — failures render as dashes.

#include <Arduino.h>

#include "airnow.h"
#include "buttons.h"
#include "config.h"
#include "display.h"
#include "homelab.h"
#include "model.h"
#include "net.h"
#include "render.h"
#include "testmode.h"
#include "timeutil.h"
#include "weather.h"

namespace {

RTC_DATA_ATTR uint32_t sRefreshCount = 0;
RTC_DATA_ATTR bool sRange7d = false;

// Slow sources cached across deep sleep (see SLOW_REFRESH_S). time() keeps
// counting through deep sleep on the RTC timer, so it serves as the age
// clock even though it is never set to wall time.
RTC_DATA_ATTR CurrentWeather sCur;
RTC_DATA_ATTR DayForecast sDays[2];
RTC_DATA_ATTR GovAqi sGov;
RTC_DATA_ATTR RhSeries sRh;  // hourly humidity for the AQI correction
RTC_DATA_ATTR time_t sWeatherAt = 0, sGovAt = 0;
RTC_DATA_ATTR time_t sWeatherTried = 0, sGovTried = 0;

bool fresh(bool ok, time_t at) {
  return ok && time(nullptr) - at < static_cast<time_t>(SLOW_REFRESH_S);
}

Battery readBattery() {
  Battery b;
  pinMode(PIN_BATT_EN, OUTPUT);
  digitalWrite(PIN_BATT_EN, HIGH);  // power the voltage divider
  delay(10);
  uint32_t mv = 0;
  for (int i = 0; i < 8; ++i) mv += analogReadMilliVolts(PIN_BATT_ADC);
  digitalWrite(PIN_BATT_EN, LOW);
  float volts = mv / 8 * 2 / 1000.0f;  // 1:2 divider
  if (volts < 2.0f) return b;          // no battery / divider unpowered
  float pct = (volts - 3.3f) / (4.15f - 3.3f) * 100.0f;
  b.pct = constrain(static_cast<int>(pct), 0, 100);
  b.ok = true;
  return b;
}

// Seconds from wake to the next wake. The sensor posts every
// REFRESH_INTERVAL_S, so wake SENSOR_POST_LAG_S after its next expected
// post: every wake then shows a new reading, and none is spent on the same
// one twice. Both times come from the homelab's clock (its Date header and
// the sample's timestamp), so a skewed clock elsewhere can't shift the
// phase. Without both, fall back to a plain interval.
uint32_t nextWakeS(const AirQuality& aq, uint32_t wakeStartMs) {
  if (aq.serverT == 0 || aq.sampleT == 0 || aq.sampleT > aq.serverT + 60)
    return REFRESH_INTERVAL_S;
  int64_t now = static_cast<int64_t>(aq.serverT);
  int64_t next = static_cast<int64_t>(aq.sampleT) + SENSOR_POST_LAG_S;
  if (next <= now + MIN_SLEEP_S) {
    int64_t steps = (now + MIN_SLEEP_S - next) / REFRESH_INTERVAL_S + 1;
    next += steps * REFRESH_INTERVAL_S;
  }
  int64_t s = next - now + (aq.serverMs - wakeStartMs) / 1000;
  // A sensor that stopped posting must not stretch the sleep: cap it.
  return static_cast<uint32_t>(s < REFRESH_INTERVAL_S + SENSOR_POST_LAG_S
                                   ? s
                                   : REFRESH_INTERVAL_S + SENSOR_POST_LAG_S);
}

// A slow source is refetched when its cache is stale, but after a failed
// attempt not again for RETRY_AFTER_FAIL_S, so an outage doesn't cost
// several TLS timeouts on every wake.
bool due(bool ok, time_t at, time_t triedAt) {
  return !fresh(ok, at) &&
         (triedAt == 0 ||
          time(nullptr) - triedAt >= static_cast<time_t>(RETRY_AFTER_FAIL_S));
}

}  // namespace

void setup() {
  uint32_t wakeStart = millis();
  Serial.begin(115200);
  timeutil::setupTz();

  buttons::Wake wake = buttons::cause();
  net::begin();  // associate in the background while the panel initializes
  bool forceFull = wake == buttons::Wake::FullKey;
  bool forceFetch = wake == buttons::Wake::FullKey ||
                    wake == buttons::Wake::RefreshKey;
  if (wake == buttons::Wake::RangeKey) sRange7d = !sRange7d;
  if (wake == buttons::Wake::RefreshKey && buttons::refreshKeyHeldLong())
    forceFull = true;

  bool restored = display::begin();
  Serial.printf("wake=%d range7d=%d restored=%d\n", static_cast<int>(wake),
                sRange7d, restored);

  if (wake == buttons::Wake::FirstBoot) testmode::maybeRun();

  // The spinner is feedback for a key press; a timer wake has no one
  // waiting on it, so it skips that extra panel refresh.
  bool keyWake = wake != buttons::Wake::Timer &&
                 wake != buttons::Wake::FirstBoot;
  if (keyWake && display::hasContent()) display::showSpinner();

  Dashboard d;
  if (net::connect()) {
    net::rememberConnection();
    // Weather first: it carries the humidity the AQI correction needs.
    // Fetch into temporaries so a failed (forced) refetch keeps the cache.
    if (forceFetch || due(sCur.ok, sWeatherAt, sWeatherTried)) {
      sWeatherTried = time(nullptr);
      CurrentWeather cur;
      DayForecast days[2];
      weather::fetch(cur, days, sRh, d.now);
      if (cur.ok) {
        airnow::fetchForecast(days);
        sCur = cur;
        sDays[0] = days[0];
        sDays[1] = days[1];
        sWeatherAt = time(nullptr);
      }
    }
    homelab::fetch(sRange7d, &sRh, d.hist, d.aq, d.now);
    if (forceFetch || due(sGov.ok, sGovAt, sGovTried)) {
      sGovTried = time(nullptr);
      GovAqi gov;
      airnow::fetch(gov);
      if (gov.ok) {
        sGov = gov;
        sGovAt = time(nullptr);
      }
    }
  } else {
    Serial.println("wifi: connect failed");
  }
  net::off();  // radio off before the (slow) e-ink update

  // Cached data older than SLOW_REFRESH_S (e.g. after failed wifi) renders
  // as dashes, same as a failed fetch.
  if (fresh(sCur.ok, sWeatherAt)) {
    d.cur = sCur;
    d.day[0] = sDays[0];
    d.day[1] = sDays[1];
  }
  if (fresh(sGov.ok, sGovAt)) d.gov = sGov;

  d.hist.range7d = sRange7d;
  d.batt = readBattery();

  render::draw(display::canvas(), d);
  ++sRefreshCount;
  bool full = forceFull || !display::hasContent() ||
              sRefreshCount % PARTIAL_PER_FULL == 0;
  display::push(full);

  // If a USB host is watching (monitor/fake_data.py), stay awake for it —
  // the native USB port vanishes from the host once we deep sleep.
  testmode::interactiveWhileConnected();

  display::finish();

  uint64_t elapsedUs = static_cast<uint64_t>(millis() - wakeStart) * 1000;
  uint64_t intervalUs =
      static_cast<uint64_t>(nextWakeS(d.aq, wakeStart)) * 1000000;
  uint64_t sleepUs =
      elapsedUs < intervalUs ? intervalUs - elapsedUs : 60 * 1000000ULL;
  Serial.printf("cycle %u (%s) took %ums; sleeping %llus\n",
                static_cast<unsigned>(sRefreshCount), full ? "full" : "partial",
                static_cast<unsigned>(millis() - wakeStart),
                sleepUs / 1000000);
  Serial.flush();
  buttons::armAndSleep(sleepUs);
}

void loop() {}  // never reached; setup() ends in deep sleep
