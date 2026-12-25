// WiFi lifecycle tuned for battery: fast reconnect using the channel/BSSID
// cached in RTC memory from the previous wake (skips the AP scan, typically
// halving connect time), mDNS resolution of the homelab's .local hostname
// with the resulting IP cached in RTC memory, and a hard radio-off.
#pragma once

#include <HTTPClient.h>
#include <IPAddress.h>
#include <WiFiClientSecure.h>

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

// Accept only servers with a certificate for their name from a public CA
// (the Mozilla roots in the Arduino core's mbedtls). Needs no clock: that
// build doesn't check expiry dates.
void checkCertificates(WiFiClientSecure& client);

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
