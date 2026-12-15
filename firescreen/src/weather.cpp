#include "weather.h"

#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>

#include <cmath>
#include <memory>
#include <new>

#include "net.h"
#include "timeutil.h"

namespace weather {
namespace {

// Current + 4 daily entries (today for H/L, the two forecast rows, and the
// day after, whose midnight ends the second row) +
// the past 170 hours and the current hour of relative humidity, already in
// Fahrenheit/mph. Times come as unix seconds; utc_offset_seconds gives the
// Pacific offset for turning them into local days.
#define WEATHER_QUERY                                                     \
  "https://api.open-meteo.com/v1/forecast"                                \
  "?latitude=" LAT "&longitude=" LON                                      \
  "&current=temperature_2m,weather_code,wind_speed_10m,wind_direction_10m," \
  "is_day,visibility"                                                     \
  "&daily=weather_code,temperature_2m_max,temperature_2m_min,"            \
  "wind_speed_10m_max,wind_direction_10m_dominant"                        \
  "&hourly=relative_humidity_2m&past_hours=170&forecast_hours=1"          \
  "&temperature_unit=fahrenheit&wind_speed_unit=mph"                      \
  "&timezone=America%2FLos_Angeles&forecast_days=4&timeformat=unixtime"

// NOAA's National Blend of Models: bias-corrected against US station
// observations, and what NWS forecasts start from. Open-Meteo's default
// (best_match) is raw HRRR/GFS/ICON output here, which runs warm/cold and
// misses local effects. If the blend comes back unusable the default is the
// fallback.
constexpr const char* kUrls[] = {
    WEATHER_QUERY "&models=ncep_nbm_conus",
    WEATHER_QUERY,
};

// Open-Meteo's separate air-quality service: hourly US AQI forecast, no key.
constexpr const char* kAqiUrl =
    "https://air-quality-api.open-meteo.com/v1/air-quality"
    "?latitude=" LAT "&longitude=" LON
    "&hourly=us_aqi&forecast_days=3&timezone=America%2FLos_Angeles"
    "&timeformat=unixtime";

int64_t floorDiv(int64_t a, int64_t b) {
  return a / b - ((a % b != 0) && ((a < 0) != (b < 0)));
}

// A daily entry's time is local midnight. Round rather than floor, so a DST
// change inside the forecast (the offset is today's) can't shift the day.
int64_t localDayOfMidnight(int64_t t, int32_t utcOffset) {
  return floorDiv(t + utcOffset + 43200, 86400);
}

// Number or NaN: a null (model has no value) must not read as 0 degrees.
float num(JsonVariantConst v) {
  return v.is<float>() ? v.as<float>() : NAN;
}

// Fill each forecast day's max US AQI from the hourly entries inside the
// day's [midnight, next midnight) span. The spans are the forecast's own
// local midnights, so DST days (23 or 25 hours) come out exact.
void fetchAqiForecast(WiFiClientSecure& client, DayForecast days[2],
                      const int64_t bounds[3]) {
  HTTPClient http;
  net::setupHttp(http);
  if (!http.begin(client, kAqiUrl)) return;
  int code = http.GET();
  if (code != HTTP_CODE_OK) {
    Serial.printf("aqi-forecast: HTTP %d\n", code);
    http.end();
    return;
  }
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, http.getStream());
  http.end();
  if (err) {
    Serial.printf("aqi-forecast: json %s\n", err.c_str());
    return;
  }
  JsonArrayConst times = doc["hourly"]["time"];
  JsonArrayConst values = doc["hourly"]["us_aqi"];
  for (size_t i = 0; i < times.size() && i < values.size(); ++i) {
    if (!times[i].is<int64_t>() || !values[i].is<int>()) continue;
    int v = values[i].as<int>();
    if (v < 0) continue;
    int64_t t = times[i].as<int64_t>();
    for (int di = 0; di < 2; ++di)
      if (t >= bounds[di] && t < bounds[di + 1] && v > days[di].aqiMax)
        days[di].aqiMax = static_cast<int16_t>(v < 32767 ? v : 32767);
  }
}

// How usable one forecast response was.
enum Quality { FAILED = 0, PARTIAL, COMPLETE };

struct Forecast {
  CurrentWeather cur;
  DayForecast days[2];
  RhSeries rh;
  int64_t bounds[3] = {0, 0, 0};  // local midnights; all 0 = unknown
  time_t headerNow = 0;
};

// One forecast request into `f`. COMPLETE needs current conditions, both
// forecast rows and mostly-present humidity; PARTIAL has the current
// conditions only (so a model gap can fall back to the next model).
Quality fetchForecast(WiFiClientSecure& client, const char* url,
                      Forecast& f) {
  HTTPClient http;
  net::setupHttp(http);
  const char* dateHeader[] = {"Date"};
  http.collectHeaders(dateHeader, 1);
  if (!http.begin(client, url)) return FAILED;

  int code = http.GET();
  if (code != HTTP_CODE_OK) {
    Serial.printf("weather: HTTP %d\n", code);
    http.end();
    return FAILED;
  }
  if (http.hasHeader("Date"))
    f.headerNow = timeutil::parseHttpDate(http.header("Date").c_str());

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, http.getStream());
  http.end();
  if (err) {
    Serial.printf("weather: json %s\n", err.c_str());
    return FAILED;
  }

  JsonObjectConst c = doc["current"];
  JsonObjectConst daily = doc["daily"];
  if (c.isNull() || daily.isNull() || !c["temperature_2m"].is<float>() ||
      !c["weather_code"].is<int>()) {
    Serial.println("weather: no current conditions");
    return FAILED;
  }
  int32_t off = doc["utc_offset_seconds"] | 0;

  CurrentWeather& w = f.cur;
  w.tempF = num(c["temperature_2m"]);
  w.wmoCode = c["weather_code"].as<int16_t>();
  w.isDay = (c["is_day"] | 1) != 0;
  w.windMph = num(c["wind_speed_10m"]);
  w.windDeg = c["wind_direction_10m"] | 0;
  float visM = num(c["visibility"]);
  w.visMi = visM >= 0 ? visM / 1609.34f : -1;  // NaN compares false
  w.hiF = num(daily["temperature_2m_max"][0]);
  w.loF = num(daily["temperature_2m_min"][0]);
  w.ok = true;

  for (int i = 0; i < 3; ++i) {  // midnights of daily[1..3]
    JsonVariantConst t = daily["time"][i + 1];
    f.bounds[i] = t.is<int64_t>() ? t.as<int64_t>() : 0;
  }
  for (int i = 0; i < 2; ++i) {
    DayForecast& d = f.days[i];
    int idx = i + 1;  // daily[0] is today
    if (f.bounds[i] == 0 || !daily["weather_code"][idx].is<int>()) continue;
    int64_t dayNum = localDayOfMidnight(f.bounds[i], off);
    // 1970-01-01 was a Thursday (4); weekdays count from Sunday = 0.
    int wd = static_cast<int>(((dayNum + 4) % 7 + 7) % 7);
    strncpy(d.name, timeutil::weekdayName(wd), sizeof(d.name) - 1);
    d.wmoCode = daily["weather_code"][idx].as<int16_t>();
    d.hiF = num(daily["temperature_2m_max"][idx]);
    d.loF = num(daily["temperature_2m_min"][idx]);
    d.windMph = num(daily["wind_speed_10m_max"][idx]);
    d.windDeg = daily["wind_direction_10m_dominant"][idx] | 0;
    d.ok = true;
  }

  // Hourly RH, newest RH_HOURS entries (in case more come back).
  JsonArrayConst ht = doc["hourly"]["time"];
  JsonArrayConst hv = doc["hourly"]["relative_humidity_2m"];
  size_t n = ht.size() < hv.size() ? ht.size() : hv.size();
  size_t first = n > RH_HOURS ? n - RH_HOURS : 0;
  uint16_t present = 0;
  if (n > 0 && ht[first].is<int64_t>()) {
    RhSeries& r = f.rh;
    r.startT = static_cast<time_t>(ht[first].as<int64_t>());
    r.count = static_cast<uint16_t>(n - first);
    for (uint16_t i = 0; i < r.count; ++i) {
      float v = num(hv[first + i]);
      bool ok = v >= 0 && v <= 100;
      r.v[i] = ok ? static_cast<uint8_t>(lroundf(v)) : 255;
      present += ok;
    }
  }

  bool complete = f.days[0].ok && f.days[1].ok && present * 2 > RH_HOURS;
  return complete ? COMPLETE : PARTIAL;
}

}  // namespace

void fetch(CurrentWeather& cur, DayForecast days[2], RhSeries& rh,
           time_t& nowOut) {
  WiFiClientSecure client;
  client.setInsecure();  // public weather data; skip cert store to save RAM/time
  // Take the first complete response; if none is complete, the first one
  // that at least has current conditions.
  std::unique_ptr<Forecast> best, f;
  for (const char* url : kUrls) {
    f.reset(new (std::nothrow) Forecast);
    if (!f) break;
    Quality q = fetchForecast(client, url, *f);
    if (q == COMPLETE) {
      best = std::move(f);
      break;
    }
    if (q == PARTIAL && !best) best = std::move(f);
  }
  if (!best) return;

  cur = best->cur;
  days[0] = best->days[0];
  days[1] = best->days[1];
  if (best->rh.count > 0) rh = best->rh;
  if (nowOut == 0 && best->headerNow) nowOut = best->headerNow;
  if (best->bounds[2] != 0) fetchAqiForecast(client, days, best->bounds);
}

}  // namespace weather
