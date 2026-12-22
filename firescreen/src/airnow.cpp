#include "airnow.h"

#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>

#include <cstdio>
#include <cstring>

#include "net.h"

namespace airnow {

void fetch(GovAqi& gov) {
  if (strlen(AIRNOW_TOKEN) == 0) return;

  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  net::setupHttp(http);
  // The current-generation observation endpoint (the classic zipCode API
  // only reported PM2.5 here; this one returns every pollutant, matching
  // the homelab webserver's AirNow number).
  if (!http.begin(client,
                  "https://www.airnowapi.org/aq/observation/current/"
                  "ziplatlong/?format=application/json&latitude=" LAT
                  "&longitude=" LON "&API_KEY=" AIRNOW_TOKEN))
    return;

  int code = http.GET();
  if (code != HTTP_CODE_OK) {
    Serial.printf("airnow: HTTP %d\n", code);
    http.end();
    return;
  }

  // Only the AQI of each entry is used; skip storing the rest.
  JsonDocument filter;
  filter[0]["nowcastAQI"] = true;
  JsonDocument doc;
  net::WaitingStream body(http.getStream(), HTTP_TIMEOUT_MS);
  DeserializationError err =
      deserializeJson(doc, body, DeserializationOption::Filter(filter));
  http.end();
  if (err || !doc.is<JsonArray>()) {
    Serial.println("airnow: bad json");
    return;
  }

  // One entry per monitor/pollutant (PM2.5, OZONE...); report the worst,
  // matching the AirNow site's headline number.
  int worst = -1;
  for (JsonObject o : doc.as<JsonArray>()) {
    int a = o["nowcastAQI"] | -1;
    if (a > worst) worst = a;
  }
  if (worst >= 0) {
    gov.aqi = worst;
    gov.ok = true;
  }
}

}  // namespace airnow

namespace airnow {
namespace {

// Days since 1970-01-01 for a proleptic Gregorian date (Hinnant's algorithm).
int32_t daysFromCivil(int y, int m, int d) {
  y -= m <= 2;
  int era = (y >= 0 ? y : y - 399) / 400;
  int yoe = y - era * 400;
  int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe - 719468;
}

// Forecasters sometimes publish only a category; use its midpoint.
int categoryMid(int cat) {
  static constexpr int kMid[] = {-1, 25, 75, 125, 175, 250, 400};
  return cat >= 1 && cat <= 6 ? kMid[cat] : -1;
}

}  // namespace

void fetchForecast(DayForecast days[2]) {
  if (strlen(AIRNOW_TOKEN) == 0) return;

  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  net::setupHttp(http);
  if (!http.begin(client,
                  "https://www.airnowapi.org/aq/forecast/current/ziplatlong/"
                  "?format=application/json&latitude=" LAT "&longitude=" LON
                  "&API_KEY=" AIRNOW_TOKEN))
    return;
  int code = http.GET();
  if (code != HTTP_CODE_OK) {
    Serial.printf("airnow-forecast: HTTP %d\n", code);
    http.end();
    return;
  }

  JsonDocument filter;
  filter[0]["dateValid"] = true;
  filter[0]["reportingArea"] = true;
  filter[0]["aqi"] = true;
  filter[0]["categoryNumber"] = true;
  JsonDocument doc;
  net::WaitingStream body(http.getStream(), HTTP_TIMEOUT_MS);
  DeserializationError err =
      deserializeJson(doc, body, DeserializationOption::Filter(filter));
  http.end();
  if (err || !doc.is<JsonArray>()) {
    Serial.println("airnow-forecast: bad json");
    return;
  }

  // Entries come nearest reporting area first; stick to that one area so
  // a distant, smokier area can't inflate the number. Each entry is one
  // pollutant's daily forecast (PM AQI is already a 24 h average); the day's
  // value is the worst pollutant, as AirNow headlines it.
  const char* area = nullptr;
  for (JsonObject o : doc.as<JsonArray>()) {
    const char* a = o["reportingArea"] | "";
    if (!area) area = a;
    if (strcmp(a, area) != 0) continue;
    int y, m, d;
    if (sscanf(o["dateValid"] | "", "%d-%d-%d", &y, &m, &d) != 3) continue;
    int v = o["aqi"] | -1;
    if (v < 0) v = categoryMid(o["categoryNumber"] | 0);
    if (v < 0) continue;
    int32_t day = daysFromCivil(y, m, d);
    for (int i = 0; i < 2; ++i)
      if (days[i].ok && days[i].dayNum == day && v > days[i].aqiMax)
        days[i].aqiMax = static_cast<int16_t>(v < 32767 ? v : 32767);
  }
}

}  // namespace airnow
