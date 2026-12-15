#include "pm_parser.h"

#include <cstdlib>
#include <cstring>

#include "aqi.h"

void PmStreamParser::begin(int64_t t0Ms, int64_t t1Ms, uint16_t count) {
  t0Ms_ = t0Ms;
  t1Ms_ = t1Ms;
  bucketCount_ = count < CHART_MAX_BUCKETS ? count : CHART_MAX_BUCKETS;
  for (auto& b : buckets_) b = {};
  for (auto& h : hours_) h = {};
}

void PmStreamParser::feed(const char* data, size_t len) {
  for (size_t i = 0; i < len; ++i) {
    char c = data[i];
    if (!inObject_) {
      if (c == '{') {
        inObject_ = true;
        overflow_ = false;
        objLen_ = 0;
      }
      continue;
    }
    if (c == '}') {
      inObject_ = false;
      obj_[objLen_] = '\0';
      if (!overflow_) finishObject();
    } else if (objLen_ < sizeof(obj_) - 1) {
      obj_[objLen_++] = c;
    } else {
      overflow_ = true;  // malformed: drop the whole object
    }
  }
}

void PmStreamParser::finishObject() {
  // Keys always appear as "pm25":, "pm10":, "timestamp": — locate each and
  // parse the number that follows.
  auto value = [&](const char* key) -> const char* {
    const char* p = std::strstr(obj_, key);
    if (!p) return nullptr;
    p = std::strchr(p + std::strlen(key), ':');
    return p ? p + 1 : nullptr;
  };

  const char *v25 = value("\"pm25\""), *v10 = value("\"pm10\""),
             *vts = value("\"timestamp\"");
  if (!v25 || !v10 || !vts) return;

  Sample s;
  s.pm25 = std::strtod(v25, nullptr);
  s.pm10 = std::strtod(v10, nullptr);
  s.tsMs = std::strtoll(vts, nullptr, 10);
  if (!(s.pm25 >= 0) || !(s.pm10 >= 0)) return;  // negative or NaN
  if (s.tsMs <= 0 || s.tsMs >= kMaxTsMs) return;

  if (rh_) {
    float cf = aqi::humidityFactor(rhAt(*rh_, s.tsMs / 1000));
    s.pm25 /= static_cast<double>(cf);
    s.pm10 /= static_cast<double>(cf);
  }
  last_ = s;
  ++samples_;

  if (t1Ms_ <= t0Ms_ || s.tsMs < t0Ms_ || s.tsMs >= t1Ms_) return;
  const float a = static_cast<float>(s.pm25), b = static_cast<float>(s.pm10);
  int64_t idx = (s.tsMs - t0Ms_) * bucketCount_ / (t1Ms_ - t0Ms_);
  if (idx >= 0 && idx < bucketCount_) buckets_[idx].add(a, b);
  int64_t h = (t1Ms_ - 1 - s.tsMs) / 3600000;
  if (h >= 0 && h < kHours) hours_[h].add(a, b);
}

void PmStreamParser::chart(int16_t* out) const {
  for (uint16_t i = 0; i < bucketCount_; ++i) {
    const Acc& b = buckets_[i];
    if (b.n == 0) {
      out[i] = -1;
      continue;
    }
    int v = aqi::fromSample(b.pm25 / b.n, b.pm10 / b.n);
    out[i] = static_cast<int16_t>(v < 32767 ? v : 32767);
  }
}

void PmStreamParser::hourMeans(float pm25[kHours], float pm10[kHours]) const {
  for (int i = 0; i < kHours; ++i) {
    const Acc& h = hours_[i];
    pm25[i] = h.n ? h.pm25 / h.n : -1.0f;
    pm10[i] = h.n ? h.pm10 / h.n : -1.0f;
  }
}
