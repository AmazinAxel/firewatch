// Incremental parser for the homelab's /getdata JSON:
//   [{"pm25":1.2,"pm10":1.9,"timestamp":1783798508556}, ...]
//
// The 7-day response is ~50 KB; instead of building a JSON document we feed
// the HTTP stream through this parser chunk by chunk. Each sample is
// humidity-corrected (when an RH series is set) and folded straight into
//  - per-bucket concentration sums for the chart (the chart shows the AQI of
//    each bucket's mean, so one spike no longer paints a whole 3 h bucket),
//  - 12 hourly sums ending at the range end, for the EPA NowCast headline.
// The newest corrected sample is kept as a fallback.
//
// Pure C++ (no Arduino deps) so it is unit-testable on the host.
#pragma once

#include <cstddef>
#include <cstdint>

#include "model.h"

class PmStreamParser {
 public:
  static constexpr int kHours = 12;  // NowCast window
  // Timestamps outside (0, 2^50 ms) (year ~37,600) are malformed: dropped,
  // which also keeps all the int64 range math far from overflow.
  static constexpr int64_t kMaxTsMs = int64_t{1} << 50;

  struct Sample {
    double pm25 = 0, pm10 = 0;  // humidity-corrected ug/m3
    int64_t tsMs = 0;
  };

  // Bucket samples into `count` (<= CHART_MAX_BUCKETS) buckets spanning
  // [t0Ms, t1Ms); the NowCast hours are the 12 hours before t1Ms.
  void begin(int64_t t0Ms, int64_t t1Ms, uint16_t count);

  // Optional hourly RH series for the humidity correction (nullptr = none).
  // Must outlive the feed() calls.
  void setHumidity(const RhSeries* rh) { rh_ = rh; }

  void feed(const char* data, size_t len);

  uint32_t sampleCount() const { return samples_; }
  bool hasLast() const { return samples_ > 0; }
  const Sample& last() const { return last_; }

  // Chart values: AQI of each bucket's mean concentration, -1 when empty.
  void chart(int16_t* out) const;

  // Hourly mean concentrations, [0] = the hour ending at t1Ms; -1 = no data.
  void hourMeans(float pm25[kHours], float pm10[kHours]) const;

 private:
  struct Acc {
    float pm25 = 0, pm10 = 0;
    uint16_t n = 0;
    void add(float a, float b) {
      pm25 += a;
      pm10 += b;
      ++n;
    }
  };

  void finishObject();

  // One JSON object is <100 chars; anything longer is malformed and dropped.
  char obj_[128];
  size_t objLen_ = 0;
  bool inObject_ = false;
  bool overflow_ = false;

  Acc buckets_[CHART_MAX_BUCKETS];
  Acc hours_[kHours];
  uint16_t bucketCount_ = 0;
  int64_t t0Ms_ = 0, t1Ms_ = 0;
  const RhSeries* rh_ = nullptr;

  Sample last_;
  uint32_t samples_ = 0;
};
