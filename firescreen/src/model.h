// Plain data model shared between the fetchers, the renderer and the USB
// test mode. Every section carries its own `ok` flag: a failed fetch leaves
// ok=false and the renderer shows dashes for that section instead of
// aborting the refresh.
#pragma once

#include <cstdint>
#include <ctime>

#include "config.h"

// Icon identity for a weather condition (indexes the generated icon tables).
enum WeatherIcon : uint8_t {
  ICO_SUN = 0,
  ICO_MOON,
  ICO_PARTLY_DAY,
  ICO_PARTLY_NIGHT,
  ICO_CLOUD,
  ICO_FOG,
  ICO_DRIZZLE,
  ICO_RAIN,
  ICO_SNOW,
  ICO_THUNDER,
  WEATHER_ICON_COUNT,
};

struct CurrentWeather {
  bool ok = false;
  float tempF = 0;
  float hiF = 0, loF = 0;  // today's forecast high/low
  float windMph = 0;
  int16_t windDeg = 0;  // meteorological: direction the wind blows FROM
  int16_t wmoCode = 0;
  bool isDay = true;
  float visMi = -1;  // current visibility in miles; <0 = unknown
};

struct DayForecast {
  bool ok = false;
  char name[4] = "";  // "Sat"
  float hiF = 0, loF = 0;
  float windMph = 0;
  int16_t windDeg = 0;
  int16_t wmoCode = 0;
  int16_t aqiMax = -1;  // AirNow forecast AQI (worst pollutant); <0 = unknown
  int32_t dayNum = 0;   // local days since 1970-01-01, matches AirNow dates
};

struct AirQuality {
  bool ok = false;
  int aqi = 0;      // headline: max(pm25Aqi, pm10Aqi)
  int pm25Aqi = 0;  // EPA NowCast AQI (or the newest sample's, see nowCast)
  int pm10Aqi = 0;
  bool nowCast = false;  // false = fallback to a fresh single sample
  time_t sampleT = 0;    // newest sensor sample, homelab server clock
  time_t serverT = 0;    // homelab's Date header (same clock); 0 = none
  uint32_t serverMs = 0; // millis() when serverT was read
};

struct GovAqi {  // AirNow observation for the configured LAT/LON
  bool ok = false;
  int aqi = 0;
};

// Downsampled AQI history. v[i] is the AQI of the mean concentration within
// bucket i covering
// [startT + i*bucketSec, startT + (i+1)*bucketSec); -1 marks an empty bucket.
struct History {
  bool ok = false;
  bool range7d = false;
  uint16_t buckets = 0;
  time_t startT = 0, endT = 0;
  int16_t v[CHART_MAX_BUCKETS] = {};
};

// Hourly relative humidity (%) at the sensor's location, for the SDS011
// humidity correction. v[i] is the value at startT + i hours; 255 = missing.
struct RhSeries {
  time_t startT = 0;
  uint16_t count = 0;
  uint8_t v[RH_HOURS] = {};
};

// RH at epoch second t from the nearest hourly value; -1 when unknown. A
// time up to 2.5 hours past the last value still uses it (the series is
// refetched every SLOW_REFRESH_S, so the newest samples run past it).
inline float rhAt(const RhSeries& s, int64_t t) {
  if (s.count == 0 || t < static_cast<int64_t>(s.startT) - 1800) return -1;
  int64_t i = (t - static_cast<int64_t>(s.startT) + 1800) / 3600;
  if (i >= s.count) i = i <= s.count + 1 ? s.count - 1 : -1;
  if (i < 0 || s.v[i] > 100) return -1;
  return s.v[i];
}

struct Battery {
  bool ok = false;
  int pct = 0;
};

struct Dashboard {
  CurrentWeather cur;
  DayForecast day[2];  // next two days
  AirQuality aq;
  GovAqi gov;
  History hist;
  Battery batt;
  time_t now = 0;  // epoch; 0 = unknown (renders "--:--" stamp)
};
