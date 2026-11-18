#include "homelab.h"

#include <HTTPClient.h>
#include <WiFiClient.h>

#include <algorithm>
#include <memory>

#include "aqi.h"
#include "net.h"
#include "pm_parser.h"
#include "timeutil.h"

namespace homelab {
namespace {

constexpr size_t MAX_BODY = 256 * 1024;  // 7d is ~50 KB; hard safety cap

// Read up to `limit` body bytes, handing each chunk to `sink`. Returns the
// number of bytes read.
template <typename Sink>
size_t readBody(HTTPClient& http, size_t limit, Sink sink) {
  WiFiClient* stream = http.getStreamPtr();
  char chunk[1024];
  size_t got = 0;
  uint32_t deadline = millis() + HTTP_TIMEOUT_MS;
  while (http.connected() && got < limit && millis() < deadline) {
    int avail = stream->available();
    if (avail <= 0) {
      delay(5);
      continue;
    }
    int n = stream->readBytes(
        chunk, std::min({static_cast<size_t>(avail), sizeof(chunk), limit - got}));
    if (n <= 0) break;
    sink(chunk, static_cast<size_t>(n));
    got += n;
    deadline = millis() + HTTP_TIMEOUT_MS;
  }
  return got;
}

// Timestamp of the last sample: scan backwards for the final "timestamp" key.
int64_t lastTimestampMs(const char* body, size_t len) {
  for (const char* p = body + len; p > body; --p) {
    if (strncmp(p, "\"timestamp\"", 11) == 0) {
      const char* colon = strchr(p, ':');
      return colon ? strtoll(colon + 1, nullptr, 10) : 0;
    }
  }
  return 0;
}

}  // namespace

void fetch(bool range7d, History& hist, AirQuality& aq, time_t& nowOut) {
  IPAddress ip = net::homelabIp();
  if (ip == IPAddress()) {
    Serial.println("homelab: resolve failed");
    return;
  }

  char url[64];
  snprintf(url, sizeof(url), "http://%s%s", ip.toString().c_str(),
           range7d ? "/getdataFrom7Days" : "/getdata");

  WiFiClient client;
  HTTPClient http;
  net::setupHttp(http);
  const char* dateHeader[] = {"Date"};
  http.collectHeaders(dateHeader, 1);
  if (!http.begin(client, url)) return;

  int code = http.GET();
  if (code != HTTP_CODE_OK) {
    Serial.printf("homelab: HTTP %d\n", code);
    http.end();
    net::invalidateHomelabIp();  // stale cached IP? re-resolve next wake
    return;
  }

  time_t headerNow = 0;
  if (http.hasHeader("Date"))
    headerNow = timeutil::parseHttpDate(http.header("Date").c_str());

  int size = http.getSize();
  size_t limit = size > 0 && static_cast<size_t>(size) <= MAX_BODY
                     ? static_cast<size_t>(size)
                     : MAX_BODY;  // chunked or oversized: read up to the cap
  const int64_t spanMs = (range7d ? 7 * 24 : 24) * 3600LL * 1000;
  hist.range7d = range7d;
  hist.buckets = range7d ? CHART_BUCKETS_7D : CHART_BUCKETS_24H;

  PmStreamParser parser;
  auto beginRange = [&](int64_t endMs) {
    hist.startT = static_cast<time_t>((endMs - spanMs) / 1000);
    hist.endT = static_cast<time_t>(endMs / 1000);
    parser.beginBuckets(endMs - spanMs, endMs, hist.buckets, hist.v);
  };

  if (headerNow) {
    // Range known up front: parse straight off the wire, no body buffer.
    beginRange(static_cast<int64_t>(headerNow) * 1000);
    readBody(http, limit,
             [&](const char* p, size_t n) { parser.feed(p, n); });
    http.end();
  } else {
    // No Date header: the range ends at the *last* sample, so the body has
    // to be buffered before bucketing can start.
    std::unique_ptr<char[]> body(new (std::nothrow) char[limit + 1]);
    if (!body) {
      http.end();
      return;
    }
    size_t len = 0;
    readBody(http, limit, [&](const char* p, size_t n) {
      memcpy(body.get() + len, p, n);
      len += n;
    });
    http.end();
    body[len] = '\0';
    int64_t endMs = lastTimestampMs(body.get(), len);
    if (endMs == 0) {
      Serial.println("homelab: no usable timestamp");
      return;
    }
    beginRange(endMs);
    parser.feed(body.get(), len);
  }

  Serial.printf("homelab: %u samples\n", parser.sampleCount());
  if (!parser.hasLast()) return;

  hist.ok = true;
  const auto& s = parser.last();
  aq.pm25Aqi = aqi::fromPm25(static_cast<float>(s.pm25));
  aq.pm10Aqi = aqi::fromPm10(static_cast<float>(s.pm10));
  aq.aqi = max(aq.pm25Aqi, aq.pm10Aqi);
  aq.ok = aq.aqi >= 0;

  if (nowOut == 0 && headerNow) nowOut = headerNow;
  if (nowOut == 0) nowOut = static_cast<time_t>(s.tsMs / 1000);
}

}  // namespace homelab
