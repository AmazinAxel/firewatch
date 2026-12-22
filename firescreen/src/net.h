// WiFi lifecycle tuned for battery: fast reconnect using the channel/BSSID
// cached in RTC memory from the previous wake (skips the AP scan, typically
// halving connect time), mDNS resolution of the homelab's .local hostname
// with the resulting IP cached in RTC memory, and a hard radio-off.
#pragma once

#include <HTTPClient.h>
#include <IPAddress.h>

namespace net {

// Start associating with WIFI_SSID in the background (returns immediately),
// so the connection comes up while the panel initializes.
void begin();

// Wait for the association started by begin(). Returns false on timeout
// (dashboard still renders).
bool connect();

// Shared request settings: HTTP/1.0 (no chunked framing — bodies are parsed
// straight off the stream) and HTTP_TIMEOUT_MS for connect and reads.
void setupHttp(HTTPClient& http);

// Sleep until `client` has bytes to read, the server closes, or timeoutMs
// passes without data. The task blocks in lwIP's select() on the socket and
// is woken by the packet itself, instead of polling available(). Works for
// plain and TLS clients. True when there is something to read.
bool waitForData(WiFiClient& client, uint32_t timeoutMs);

// Response-body stream for parsers that pull bytes through
// Stream::readBytes() (ArduinoJson). The stock path waits for the next
// packet in Stream::timedRead(), which spins the CPU flat out for the whole
// gap between TLS records; this one sleeps in waitForData() instead.
class WaitingStream : public Stream {
 public:
  WaitingStream(WiFiClient& client, uint32_t timeoutMs)
      : client_(client), timeoutMs_(timeoutMs) {}

  int available() override { return client_.available(); }
  int read() override;
  int peek() override;
  size_t readBytes(char* buffer, size_t length) override;
  size_t write(uint8_t) override { return 0; }  // read-only

 private:
  WiFiClient& client_;
  uint32_t timeoutMs_;
};

// Resolve HOMELAB_HOST. Uses the RTC-cached IP when present; falls back to
// an mDNS query for *.local names or DNS otherwise. Returns INADDR_NONE on
// failure. Call invalidateHomelabIp() if a request to the cached IP fails.
IPAddress homelabIp();
void invalidateHomelabIp();

// Cache the current connection's channel/BSSID for the next wake.
void rememberConnection();

// Disconnect and power the radio down completely.
void off();

}  // namespace net
