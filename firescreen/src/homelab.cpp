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
constexpr int64_t kMaxTsMs = PmStreamParser::kMaxTsMs;

// Heap scratch for one fetch: the parser's accumulators and the read
// buffer, kept off the loop task's stack.
struct Work {
  PmStreamParser parser;
  char chunk[1024];
};

// Read up to `limit` body bytes through `chunk`, handing each piece to
// `sink`. Returns the number of bytes read.
template <typename Sink>
size_t readBody(HTTPClient& http, size_t limit, char (&chunk)[1024],
                Sink sink) {
  WiFiClient* stream = http.getStreamPtr();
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
      int64_t ts = colon ? strtoll(colon + 1, nullptr, 10) : 0;
      return ts > 0 && ts < kMaxTsMs ? ts : 0;
    }
  }
  return 0;
}

}  // namespace

void fetch(bool range7d, const RhSeries* rh, History& hist, AirQuality& aq,
           time_t& nowOut) {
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
  aq.serverT = headerNow;
  aq.serverMs = millis();
  // The range ends "now": the homelab's own clock, else a clock this wake
  // already read (the weather's Date header). Only with neither does it end
  // at the newest sample, and then staleness can't be judged.
  const time_t clockNow = headerNow ? headerNow : nowOut;

  int size = http.getSize();
  size_t limit = size > 0 && static_cast<size_t>(size) <= MAX_BODY
                     ? static_cast<size_t>(size)
                     : MAX_BODY;  // chunked or oversized: read up to the cap
  const int64_t spanMs = (range7d ? 7 * 24 : 24) * 3600LL * 1000;
  hist.range7d = range7d;
  hist.buckets = range7d ? CHART_BUCKETS_7D : CHART_BUCKETS_24H;

  std::unique_ptr<Work> work(new (std::nothrow) Work);
  if (!work) {
    http.end();
    return;
  }
  PmStreamParser* parser = &work->parser;
  if (HUMIDITY_CORRECTION) parser->setHumidity(rh);
  int64_t endMs = 0;
  auto beginRange = [&](int64_t end) {
    endMs = end;
    hist.startT = static_cast<time_t>((endMs - spanMs) / 1000);
    hist.endT = static_cast<time_t>(endMs / 1000);
    parser->begin(endMs - spanMs, endMs, hist.buckets);
  };

  if (clockNow) {
    // Range known up front: parse straight off the wire, no body buffer.
    // +1 s: the Date header has whole seconds, a sample can carry ms past it.
    beginRange((static_cast<int64_t>(clockNow) + 1) * 1000);
    readBody(http, limit, work->chunk,
             [&](const char* p, size_t n) { parser->feed(p, n); });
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
    readBody(http, limit, work->chunk, [&](const char* p, size_t n) {
      memcpy(body.get() + len, p, n);
      len += n;
    });
    http.end();
    body[len] = '\0';
    int64_t lastMs = lastTimestampMs(body.get(), len);
    if (lastMs == 0) {
      Serial.println("homelab: no usable timestamp");
      return;
    }
    beginRange(lastMs + 1);  // ranges are end-exclusive; keep the last sample
    parser->feed(body.get(), len);
  }

  Serial.printf("homelab: %u samples\n",
                static_cast<unsigned>(parser->sampleCount()));
  if (!parser->hasLast()) return;

  parser->chart(hist.v);
  hist.ok = true;

  // Headline: EPA NowCast of the hourly means, per pollutant. Until there
  // are 2 of the last 3 hours (sensor just started) show the newest sample,
  // but only while it is fresh; a stale reading is not "current".
  float h25[PmStreamParser::kHours], h10[PmStreamParser::kHours];
  parser->hourMeans(h25, h10);
  float n25 = aqi::nowCast(h25, PmStreamParser::kHours);
  float n10 = aqi::nowCast(h10, PmStreamParser::kHours);
  const auto& s = parser->last();
  aq.sampleT = static_cast<time_t>(s.tsMs / 1000);
  if (n25 >= 0 && n10 >= 0) {
    aq.pm25Aqi = aqi::fromPm25(n25);
    aq.pm10Aqi = aqi::fromPm10(n10);
    aq.nowCast = true;
  } else if (s.tsMs > 0 &&
             endMs - s.tsMs <= static_cast<int64_t>(SAMPLE_MAX_AGE_S) * 1000) {
    aq.pm25Aqi = aqi::fromPm25(static_cast<float>(s.pm25));
    aq.pm10Aqi = aqi::fromPm10(static_cast<float>(s.pm10));
  } else {
    aq.pm25Aqi = aq.pm10Aqi = -1;
  }
  aq.aqi = max(aq.pm25Aqi, aq.pm10Aqi);
  aq.ok = aq.aqi >= 0;

  if (nowOut == 0 && headerNow) nowOut = headerNow;
  if (nowOut == 0) nowOut = aq.sampleT;
}

}  // namespace homelab
