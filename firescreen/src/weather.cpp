#include "weather.h"

#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>

#include <cmath>

#include "net.h"
#include "timeutil.h"

namespace weather {
namespace {

// Current + 3 daily entries (today for H/L, then the two forecast rows) +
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
  "&timezone=America%2FLos_Angeles&forecast_days=3&timeformat=unixtime"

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

// Local day number of a unix time (days since 1970-01-01 local).
int64_t localDay(int64_t t, int32_t utcOffset) {
  return floorDiv(t + utcOffset, 86400);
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

// Fill each forecast day's max US AQI by matching hourly entries to the
// day's local date.
void fetchAqiForecast(WiFiClientSecure& client, DayForecast days[2],
                      const int64_t dayNums[2]) {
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
  int32_t off = doc["utc_offset_seconds"] | 0;
  JsonArrayConst times = doc["hourly"]["time"];
  JsonArrayConst values = doc["hourly"]["us_aqi"];
  for (size_t i = 0; i < times.size() && i < values.size(); ++i) {
    if (!times[i].is<int64_t>() || !values[i].is<int>()) continue;
    int v = values[i].as<int>();
    if (v < 0) continue;
    int64_t day = localDay(times[i].as<int64_t>(), off);
    for (int di = 0; di < 2; ++di)
      if (day == dayNums[di] && v > days[di].aqiMax)
        days[di].aqiMax = static_cast<int16_t>(v < 32767 ? v : 32767);
  }
}

// One forecast request. Returns false (leaving the outputs untouched) on any
// failure or when the current conditions are missing.
bool fetchForecast(WiFiClientSecure& client, const char* url,
                   CurrentWeather& cur, DayForecast days[2], RhSeries& rh,
                   int64_t dayNums[2], time_t& nowOut) {
  HTTPClient http;
  net::setupHttp(http);
  const char* dateHeader[] = {"Date"};
  http.collectHeaders(dateHeader, 1);
  if (!http.begin(client, url)) return false;

  int code = http.GET();
  if (code != HTTP_CODE_OK) {
    Serial.printf("weather: HTTP %d\n", code);
    http.end();
    return false;
  }
  time_t headerNow = 0;
  if (http.hasHeader("Date"))
    headerNow = timeutil::parseHttpDate(http.header("Date").c_str());

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, http.getStream());
  http.end();
  if (err) {
    Serial.printf("weather: json %s\n", err.c_str());
    return false;
  }

  JsonObjectConst c = doc["current"];
  JsonObjectConst daily = doc["daily"];
  if (c.isNull() || daily.isNull() || !c["temperature_2m"].is<float>() ||
      !c["weather_code"].is<int>()) {
    Serial.println("weather: no current conditions");
    return false;
  }
  int32_t off = doc["utc_offset_seconds"] | 0;

  CurrentWeather w;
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

  DayForecast f[2];
  for (int i = 0; i < 2; ++i) {
    DayForecast& d = f[i];
    int idx = i + 1;  // daily[0] is today
    JsonVariantConst t = daily["time"][idx];
    dayNums[i] = INT64_MIN;
    if (!t.is<int64_t>() || !daily["weather_code"][idx].is<int>()) continue;
    dayNums[i] = localDayOfMidnight(t.as<int64_t>(), off);
    // 1970-01-01 was a Thursday (4); weekdays count from Sunday = 0.
    int wd = static_cast<int>(((dayNums[i] + 4) % 7 + 7) % 7);
    strncpy(d.name, timeutil::weekdayName(wd), sizeof(d.name) - 1);
    d.wmoCode = daily["weather_code"][idx].as<int16_t>();
    d.hiF = num(daily["temperature_2m_max"][idx]);
    d.loF = num(daily["temperature_2m_min"][idx]);
    d.windMph = num(daily["wind_speed_10m_max"][idx]);
    d.windDeg = daily["wind_direction_10m_dominant"][idx] | 0;
    d.ok = true;
  }

  JsonArrayConst ht = doc["hourly"]["time"];
  JsonArrayConst hv = doc["hourly"]["relative_humidity_2m"];
  if (ht.size() > 0 && ht[0].is<int64_t>()) {
    RhSeries r;
    r.startT = static_cast<time_t>(ht[0].as<int64_t>());
    size_t n = ht.size() < hv.size() ? ht.size() : hv.size();
    r.count = static_cast<uint16_t>(n < RH_HOURS ? n : RH_HOURS);
    for (uint16_t i = 0; i < r.count; ++i) {
      float v = num(hv[i]);
      r.v[i] = v >= 0 && v <= 100 ? static_cast<uint8_t>(lroundf(v)) : 255;
    }
    rh = r;
  }

  cur = w;
  days[0] = f[0];
  days[1] = f[1];
  if (nowOut == 0 && headerNow) nowOut = headerNow;
  return true;
}

}  // namespace

void fetch(CurrentWeather& cur, DayForecast days[2], RhSeries& rh,
           time_t& nowOut) {
  WiFiClientSecure client;
  client.setInsecure();  // public weather data; skip cert store to save RAM/time
  int64_t dayNums[2] = {INT64_MIN, INT64_MIN};
  bool ok = false;
  for (const char* url : kUrls)
    if ((ok = fetchForecast(client, url, cur, days, rh, dayNums, nowOut)))
      break;
  if (ok) fetchAqiForecast(client, days, dayNums);
}

}  // namespace weather
