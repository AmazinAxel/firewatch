#include "aqi.h"

#include <cmath>

namespace aqi {
namespace {

struct Breakpoint {
  float cLow, cHigh;
  int iLow, iHigh;
};

// EPA 2024 PM2.5 table (Good now ends at 9.0, Unhealthy at 125.4, Very
// Unhealthy at 225.4, Hazardous 301-500 spans 225.5-325.4).
constexpr Breakpoint kPm25[] = {
    {0.0f, 9.0f, 0, 50},         {9.1f, 35.4f, 51, 100},
    {35.5f, 55.4f, 101, 150},    {55.5f, 125.4f, 151, 200},
    {125.5f, 225.4f, 201, 300},  {225.5f, 325.4f, 301, 500},
};
// PM10 is unchanged by the 2024 update.
constexpr Breakpoint kPm10[] = {
    {0, 54, 0, 50},       {55, 154, 51, 100},
    {155, 254, 101, 150}, {255, 354, 151, 200},
    {355, 424, 201, 300}, {425, 604, 301, 500},
};

template <int N>
int interpolate(float c, const Breakpoint (&table)[N]) {
  if (!(c >= 0.0f)) return -1;  // negative or NaN
  for (const auto& bp : table) {
    if (c <= bp.cHigh) {
      float t = (bp.iHigh - bp.iLow) / (bp.cHigh - bp.cLow);
      return static_cast<int>(std::lround(t * (c - bp.cLow) + bp.iLow));
    }
  }
  // Beyond the table: extend the top row's line (EPA leaves AQI > 500
  // unbounded; AirNow shows these as "Beyond the AQI").
  const Breakpoint& top = table[N - 1];
  float t = (top.iHigh - top.iLow) / (top.cHigh - top.cLow);
  float a = t * (c - top.cLow) + top.iLow;
  return a < 32767.0f ? static_cast<int>(std::lround(a)) : 32767;
}

}  // namespace

// EPA truncates before the lookup (pm2.5 to 0.1, pm10 to whole ug/m3), which
// is what makes the tables gapless: 9.05 reads as 9.0, not a miss between
// rows. The epsilons absorb float error so 225.4f (225.39999) doesn't
// truncate to 225.3, without rounding a real 54.9995 up to 55.
int fromPm25(float c) {
  return interpolate(std::floor(c * 10.0f + 1e-3f) / 10.0f, kPm25);
}
int fromPm10(float c) {
  return interpolate(std::floor(c * (1.0f + 1e-6f)), kPm10);
}

int fromSample(float pm25, float pm10) {
  int a = fromPm25(pm25), b = fromPm10(pm10);
  return a > b ? a : b;
}

const char* label(int aqi) {
  if (aqi < 0) return "-";
  if (aqi <= 50) return "Good";
  if (aqi <= 100) return "Moderate";
  if (aqi <= 150) return "USG";
  if (aqi <= 200) return "Unhealthy";
  if (aqi <= 300) return "Very Unhealthy";
  return "Hazardous";
}

float nowCast(const float* hourly, int count) {
  if (count > 12) count = 12;
  auto valid = [&](int i) { return i < count && hourly[i] >= 0.0f; };
  if (valid(0) + valid(1) + valid(2) < 2) return -1.0f;

  float cMin = 0, cMax = 0;
  bool any = false;
  for (int i = 0; i < count; ++i) {
    if (!valid(i)) continue;
    if (!any || hourly[i] < cMin) cMin = hourly[i];
    if (!any || hourly[i] > cMax) cMax = hourly[i];
    any = true;
  }
  float w = cMax > 0.0f ? cMin / cMax : 1.0f;
  if (w < 0.5f) w = 0.5f;

  float num = 0, den = 0, wi = 1;
  for (int i = 0; i < count; ++i, wi *= w) {
    if (!valid(i)) continue;
    num += wi * hourly[i];
    den += wi;
  }
  return num / den;
}

float humidityFactor(float rh) {
  if (!(rh >= 0.0f && rh <= 100.0f)) return 1.0f;
  if (rh > 95.0f) rh = 95.0f;
  float cf = 2.81f * std::pow(100.0f - rh, -0.32f);
  return cf > 1.0f ? cf : 1.0f;
}

}  // namespace aqi
