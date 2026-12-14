// Host-side tests for the pure-logic modules (no Arduino/hardware deps).
// Run with: pio test -e native
//
// The .cpp files are included directly because test_build_src is off for
// the native environment (the rest of src/ needs the Arduino framework).
#include "../../src/aqi.cpp"
#include "../../src/pm_parser.cpp"
#include "../../src/timeutil.cpp"

#include <unity.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

void test_aqi_pm25_breakpoints() {
  // EPA 2024 PM2.5 table.
  TEST_ASSERT_EQUAL(0, aqi::fromPm25(0.0f));
  TEST_ASSERT_EQUAL(6, aqi::fromPm25(1.0f));
  TEST_ASSERT_EQUAL(50, aqi::fromPm25(9.0f));
  TEST_ASSERT_EQUAL(51, aqi::fromPm25(9.1f));
  TEST_ASSERT_EQUAL(56, aqi::fromPm25(12.0f));  // was 50 on the old table
  TEST_ASSERT_EQUAL(100, aqi::fromPm25(35.4f));
  TEST_ASSERT_EQUAL(101, aqi::fromPm25(35.5f));
  TEST_ASSERT_EQUAL(150, aqi::fromPm25(55.4f));
  TEST_ASSERT_EQUAL(151, aqi::fromPm25(55.5f));
  TEST_ASSERT_EQUAL(200, aqi::fromPm25(125.4f));
  TEST_ASSERT_EQUAL(201, aqi::fromPm25(125.5f));
  TEST_ASSERT_EQUAL(300, aqi::fromPm25(225.4f));
  TEST_ASSERT_EQUAL(301, aqi::fromPm25(225.5f));
  TEST_ASSERT_EQUAL(500, aqi::fromPm25(325.4f));
}

void test_aqi_beyond_table_extrapolates() {
  // Top row slope is 199/99.9 AQI per ug/m3; the old code returned -1
  // here, so heavy smoke showed "-".
  TEST_ASSERT_EQUAL(700, aqi::fromPm25(425.8f));
  TEST_ASSERT_TRUE(aqi::fromPm25(1000.0f) > aqi::fromPm25(500.0f));
  TEST_ASSERT_EQUAL(500, aqi::fromPm10(604.0f));
  TEST_ASSERT_TRUE(aqi::fromPm10(700.0f) > 500);
  TEST_ASSERT_EQUAL(32767, aqi::fromPm25(1e30f));
  TEST_ASSERT_EQUAL(-1, aqi::fromPm25(-1.0f));
  TEST_ASSERT_EQUAL(-1, aqi::fromPm25(NAN));
}

void test_aqi_pm10_breakpoints() {
  TEST_ASSERT_EQUAL(1, aqi::fromPm10(1.0f));
  TEST_ASSERT_EQUAL(50, aqi::fromPm10(54.0f));
  TEST_ASSERT_EQUAL(51, aqi::fromPm10(55.0f));
  TEST_ASSERT_EQUAL(100, aqi::fromPm10(154.0f));
  TEST_ASSERT_EQUAL(150, aqi::fromPm10(254.0f));
  TEST_ASSERT_EQUAL(200, aqi::fromPm10(354.0f));
  TEST_ASSERT_EQUAL(300, aqi::fromPm10(424.0f));
}

void test_aqi_between_table_rows() {
  TEST_ASSERT_EQUAL(50, aqi::fromPm25(9.05f));
  TEST_ASSERT_EQUAL(50, aqi::fromPm10(54.5f));
  TEST_ASSERT_EQUAL(50, aqi::fromPm10(54.9995f));  // truncates, not rounds
  TEST_ASSERT_EQUAL(300, aqi::fromPm25(225.4f));   // 225.39999f in float
}

void test_aqi_sample_takes_max() {
  // pm10=200 -> AQI ~123 beats pm25=10 -> AQI ~53
  TEST_ASSERT_EQUAL(aqi::fromPm10(200.0f), aqi::fromSample(10.0f, 200.0f));
}

void test_aqi_labels() {
  TEST_ASSERT_EQUAL_STRING("Good", aqi::label(50));
  TEST_ASSERT_EQUAL_STRING("Moderate", aqi::label(100));
  TEST_ASSERT_EQUAL_STRING("USG", aqi::label(150));
  TEST_ASSERT_EQUAL_STRING("Unhealthy", aqi::label(200));
  TEST_ASSERT_EQUAL_STRING("Very Unhealthy", aqi::label(300));
  TEST_ASSERT_EQUAL_STRING("Hazardous", aqi::label(301));
  TEST_ASSERT_EQUAL_STRING("-", aqi::label(-1));
}

void test_nowcast_steady_equals_value() {
  float h[12];
  for (float& v : h) v = 20.0f;
  TEST_ASSERT_FLOAT_WITHIN(1e-4f, 20.0f, aqi::nowCast(h, 12));
}

void test_nowcast_weight_floor() {
  // A sharp change (most recent first): min/max = 10/90 < 0.5, so the
  // weight is floored at 0.5 and recent hours dominate.
  float h[12] = {13.0f, 16.0f, 10.0f, 21.0f, 74.0f, 64.0f,
                 53.0f, 82.0f, 90.0f, 75.0f, 80.0f, 60.0f};
  // min/max = 10/90 -> w floored at 0.5. Sum(0.5^i c_i)/Sum(0.5^i).
  float num = 0, den = 0, w = 1;
  for (int i = 0; i < 12; ++i, w *= 0.5f) {
    num += w * h[i];
    den += w;
  }
  TEST_ASSERT_FLOAT_WITHIN(1e-3f, num / den, aqi::nowCast(h, 12));
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 17.416f, aqi::nowCast(h, 12));
}

void test_nowcast_weight_above_floor() {
  // min/max = 0.8: w = 0.8 is used as is.
  float h[3] = {10.0f, 8.0f, 9.0f};
  float expect = (10.0f + 0.8f * 8.0f + 0.64f * 9.0f) / (1 + 0.8f + 0.64f);
  TEST_ASSERT_FLOAT_WITHIN(1e-4f, expect, aqi::nowCast(h, 3));
}

void test_nowcast_validity() {
  float h[12];
  for (float& v : h) v = 5.0f;
  h[0] = -1;
  TEST_ASSERT_TRUE(aqi::nowCast(h, 12) >= 0);  // 2 of 3 present
  h[1] = -1;
  TEST_ASSERT_EQUAL_FLOAT(-1.0f, aqi::nowCast(h, 12));  // only 1 of 3
  float one[1] = {5.0f};
  TEST_ASSERT_EQUAL_FLOAT(-1.0f, aqi::nowCast(one, 1));
  float zeros[3] = {0, 0, 0};
  TEST_ASSERT_EQUAL_FLOAT(0.0f, aqi::nowCast(zeros, 3));
  // Missing hours are skipped, not counted as zero.
  float gap[4] = {10.0f, 10.0f, -1.0f, 10.0f};
  TEST_ASSERT_FLOAT_WITHIN(1e-4f, 10.0f, aqi::nowCast(gap, 4));
}

void test_humidity_factor() {
  TEST_ASSERT_EQUAL_FLOAT(1.0f, aqi::humidityFactor(50.0f));
  TEST_ASSERT_EQUAL_FLOAT(1.0f, aqi::humidityFactor(74.0f));
  TEST_ASSERT_FLOAT_WITHIN(1e-3f, 1.0775f, aqi::humidityFactor(80.0f));
  TEST_ASSERT_FLOAT_WITHIN(1e-3f, 1.345f, aqi::humidityFactor(90.0f));
  TEST_ASSERT_FLOAT_WITHIN(1e-3f, 1.679f, aqi::humidityFactor(95.0f));
  TEST_ASSERT_FLOAT_WITHIN(1e-3f, 1.679f, aqi::humidityFactor(100.0f));
  TEST_ASSERT_EQUAL_FLOAT(1.0f, aqi::humidityFactor(-1.0f));
  TEST_ASSERT_EQUAL_FLOAT(1.0f, aqi::humidityFactor(255.0f));
  TEST_ASSERT_EQUAL_FLOAT(1.0f, aqi::humidityFactor(NAN));
}

void test_rh_lookup() {
  RhSeries s;
  s.startT = 3600 * 100;
  s.count = 3;
  s.v[0] = 50;
  s.v[1] = 255;
  s.v[2] = 90;
  TEST_ASSERT_EQUAL_FLOAT(50.0f, rhAt(s, 3600 * 100));
  TEST_ASSERT_EQUAL_FLOAT(50.0f, rhAt(s, 3600 * 100 + 1799));
  TEST_ASSERT_EQUAL_FLOAT(-1.0f, rhAt(s, 3600 * 101));  // missing value
  TEST_ASSERT_EQUAL_FLOAT(90.0f, rhAt(s, 3600 * 102));
  TEST_ASSERT_EQUAL_FLOAT(90.0f, rhAt(s, 3600 * 104));  // just past the end
  TEST_ASSERT_EQUAL_FLOAT(-1.0f, rhAt(s, 3600 * 106));  // too far past
  TEST_ASSERT_EQUAL_FLOAT(-1.0f, rhAt(s, 3600 * 99));   // before the start
  RhSeries empty;
  TEST_ASSERT_EQUAL_FLOAT(-1.0f, rhAt(empty, 0));
}

void test_parser_basic_and_chunked() {
  const std::string body =
      R"([{"pm25":1.2,"pm10":1.9,"timestamp":1000},)"
      R"({"pm25":40.0,"pm10":2.0,"timestamp":2000},)"
      R"({"pm25":2.0,"pm10":3.0,"timestamp":3500}])";

  // Feed in awkward 7-byte chunks to prove incremental parsing works.
  PmStreamParser p;
  int16_t buckets[4];
  p.begin(0, 4000, 4);
  for (size_t i = 0; i < body.size(); i += 7)
    p.feed(body.data() + i, std::min<size_t>(7, body.size() - i));
  p.chart(buckets);

  TEST_ASSERT_EQUAL(3, p.sampleCount());
  TEST_ASSERT_EQUAL_FLOAT(2.0f, static_cast<float>(p.last().pm25));
  TEST_ASSERT_EQUAL(3500, (int)p.last().tsMs);

  TEST_ASSERT_EQUAL(aqi::fromSample(1.2f, 1.9f), buckets[1]);   // ts=1000
  TEST_ASSERT_EQUAL(aqi::fromSample(40.0f, 2.0f), buckets[2]);  // ts=2000
  TEST_ASSERT_EQUAL(aqi::fromSample(2.0f, 3.0f), buckets[3]);   // ts=3500
  TEST_ASSERT_EQUAL(-1, buckets[0]);                            // empty
}

void test_parser_bucket_is_mean() {
  // One spike no longer sets the whole bucket: the bucket shows the AQI of
  // the mean concentration (the old code kept the max).
  PmStreamParser p;
  int16_t buckets[1];
  p.begin(0, 1000, 1);
  const char* body =
      R"([{"pm25":5,"pm10":5,"timestamp":100},)"
      R"({"pm25":50,"pm10":5,"timestamp":200},)"
      R"({"pm25":5,"pm10":5,"timestamp":300}])";
  p.feed(body, strlen(body));
  p.chart(buckets);
  TEST_ASSERT_EQUAL(aqi::fromSample(20, 5), buckets[0]);
}

void test_parser_ignores_out_of_range() {
  PmStreamParser p;
  int16_t buckets[2];
  p.begin(1000, 2000, 2);
  const char* body = R"([{"pm25":5,"pm10":5,"timestamp":50}])";
  p.feed(body, strlen(body));
  p.chart(buckets);
  TEST_ASSERT_EQUAL(-1, buckets[0]);
  TEST_ASSERT_EQUAL(-1, buckets[1]);
  TEST_ASSERT_EQUAL(1, p.sampleCount());  // still counted as latest sample
}

void test_parser_drops_bad_samples() {
  PmStreamParser p;
  p.begin(0, 1000, 1);
  std::string longObj = "{\"pm25\":1,\"pm10\":1,\"timestamp\":5,\"x\":\"" +
                        std::string(200, 'a') + "\"}";
  p.feed(longObj.data(), longObj.size());
  const char* neg = R"({"pm25":-3,"pm10":1,"timestamp":6})";
  p.feed(neg, strlen(neg));
  const char* badTs =
      R"({"pm25":1,"pm10":1,"timestamp":0})"
      R"({"pm25":1,"pm10":1,"timestamp":-5})"
      R"({"pm25":1,"pm10":1,"timestamp":99999999999999999999})";
  p.feed(badTs, strlen(badTs));
  TEST_ASSERT_EQUAL(0, p.sampleCount());
  // Zero-width range: no division by zero.
  PmStreamParser q;
  q.begin(500, 500, 4);
  const char* ok = R"({"pm25":1,"pm10":1,"timestamp":500})";
  q.feed(ok, strlen(ok));
  TEST_ASSERT_EQUAL(1, q.sampleCount());
}

void test_parser_hours_and_nowcast() {
  // Samples every 10 minutes for 3 hours ending at t1: 30 ug/m3 two and
  // three hours ago, 10 in the last hour.
  const int64_t H = 3600000, t1 = 100 * H;
  PmStreamParser p;
  p.begin(t1 - 24 * H, t1, 44);
  char buf[96];
  for (int m = 175; m >= 5; m -= 10) {
    int64_t ts = t1 - m * 60000LL;
    float c = m < 60 ? 10.0f : 30.0f;
    int n = snprintf(buf, sizeof(buf),
                     "{\"pm25\":%.1f,\"pm10\":%.1f,\"timestamp\":%lld}", c, c,
                     static_cast<long long>(ts));
    p.feed(buf, static_cast<size_t>(n));
  }
  float h25[12], h10[12];
  p.hourMeans(h25, h10);
  TEST_ASSERT_EQUAL_FLOAT(10.0f, h25[0]);
  TEST_ASSERT_EQUAL_FLOAT(30.0f, h25[1]);
  TEST_ASSERT_EQUAL_FLOAT(30.0f, h25[2]);
  TEST_ASSERT_EQUAL_FLOAT(-1.0f, h25[3]);
  // w = 10/30 -> floored to 0.5: (10 + 15 + 7.5) / 1.75 = 18.57
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 18.571f, aqi::nowCast(h25, 12));
}

void test_parser_humidity_correction() {
  RhSeries rh;
  rh.startT = 0;
  rh.count = 2;
  rh.v[0] = 90;  // CF 1.345
  rh.v[1] = 50;  // CF 1
  PmStreamParser p;
  p.setHumidity(&rh);
  p.begin(0, 7200000, 2);
  const char* body =
      R"([{"pm25":13.45,"pm10":26.9,"timestamp":60000},)"
      R"({"pm25":20,"pm10":30,"timestamp":3660000}])";
  p.feed(body, strlen(body));
  int16_t b[2];
  p.chart(b);
  TEST_ASSERT_EQUAL(aqi::fromSample(10.0f, 20.0f), b[0]);
  TEST_ASSERT_EQUAL(aqi::fromSample(20.0f, 30.0f), b[1]);
  TEST_ASSERT_FLOAT_WITHIN(1e-3f, 20.0f, static_cast<float>(p.last().pm25));
}

void test_http_date_parse() {
  // 2026-07-12 19:03:12 UTC
  time_t t = timeutil::parseHttpDate("Sun, 12 Jul 2026 19:03:12 GMT");
  TEST_ASSERT_EQUAL(1783882992, (long)t);
  TEST_ASSERT_EQUAL(0, (long)timeutil::parseHttpDate("garbage"));
  TEST_ASSERT_EQUAL(0, (long)timeutil::parseHttpDate(
                           "Sun, 12 anF 2026 19:03:12 GMT"));
  TEST_ASSERT_EQUAL(0, (long)timeutil::parseHttpDate(
                           "Sun, 12 Jul 2026 25:03:12 GMT"));
}

void test_weekday() {
  TEST_ASSERT_EQUAL(0, timeutil::weekdayFromYmd(2026, 7, 12));  // Sunday
  TEST_ASSERT_EQUAL_STRING("Sun", timeutil::weekdayName(0));
  TEST_ASSERT_EQUAL_STRING("Sat", timeutil::weekdayName(6));
}

void test_hour_format() {
  char buf[8];
  timeutil::fmtHour12(0, buf);
  TEST_ASSERT_EQUAL_STRING("12am", buf);
  timeutil::fmtHour12(1, buf);
  TEST_ASSERT_EQUAL_STRING("1am", buf);
  timeutil::fmtHour12(12, buf);
  TEST_ASSERT_EQUAL_STRING("12pm", buf);
  timeutil::fmtHour12(23, buf);
  TEST_ASSERT_EQUAL_STRING("11pm", buf);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_aqi_pm25_breakpoints);
  RUN_TEST(test_aqi_beyond_table_extrapolates);
  RUN_TEST(test_aqi_pm10_breakpoints);
  RUN_TEST(test_aqi_between_table_rows);
  RUN_TEST(test_aqi_sample_takes_max);
  RUN_TEST(test_aqi_labels);
  RUN_TEST(test_nowcast_steady_equals_value);
  RUN_TEST(test_nowcast_weight_floor);
  RUN_TEST(test_nowcast_weight_above_floor);
  RUN_TEST(test_nowcast_validity);
  RUN_TEST(test_humidity_factor);
  RUN_TEST(test_rh_lookup);
  RUN_TEST(test_parser_basic_and_chunked);
  RUN_TEST(test_parser_bucket_is_mean);
  RUN_TEST(test_parser_ignores_out_of_range);
  RUN_TEST(test_parser_drops_bad_samples);
  RUN_TEST(test_parser_hours_and_nowcast);
  RUN_TEST(test_parser_humidity_correction);
  RUN_TEST(test_http_date_parse);
  RUN_TEST(test_weekday);
  RUN_TEST(test_hour_format);
  return UNITY_END();
}
