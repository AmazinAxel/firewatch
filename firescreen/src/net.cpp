#include "net.h"

#include <ESPmDNS.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <lwip/sockets.h>

#include <cerrno>
#include <cstring>

#include "config.h"

namespace net {
namespace {

// Survives deep sleep; cleared on power loss or wifi failure.
RTC_DATA_ATTR bool sCacheValid = false;
RTC_DATA_ATTR uint8_t sChannel = 0;
RTC_DATA_ATTR uint8_t sBssid[6] = {};
RTC_DATA_ATTR uint32_t sHomelabIp = 0;

// Sleeps on the core's Wi-Fi event group until the GOT_IP event (the same
// event that sets WL_CONNECTED) or the timeout, instead of polling status().
bool waitConnected(uint32_t timeoutMs) {
  return WiFi.waitStatusBits(STA_HAS_IP_BIT, timeoutMs) != 0;
}

}  // namespace

void begin() {
  WiFi.persistent(false);  // don't wear flash with credential writes
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);  // full speed while awake; radio is cut in off()
  if (sCacheValid)
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD, sChannel, sBssid, true);
  else
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
}

bool connect() {
  if (sCacheValid) {
    if (waitConnected(WIFI_FAST_CONNECT_TIMEOUT_MS)) return true;
    // AP moved channel or roamed — fall back to a full scan.
    sCacheValid = false;
    WiFi.disconnect();
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  }
  return waitConnected(WIFI_CONNECT_TIMEOUT_MS);
}

void setupHttp(HTTPClient& http) {
  http.useHTTP10(true);
  http.setTimeout(HTTP_TIMEOUT_MS);
  http.setConnectTimeout(HTTP_TIMEOUT_MS);
}

bool waitForData(WiFiClient& client, uint32_t timeoutMs) {
  uint32_t start = millis();
  for (;;) {
    if (client.available() > 0) return true;
    int fd = client.fd();
    if (fd < 0) return false;  // already closed
    uint32_t elapsed = millis() - start;
    if (elapsed >= timeoutMs) return false;
    uint32_t left = timeoutMs - elapsed;
    fd_set readable;
    FD_ZERO(&readable);
    FD_SET(fd, &readable);
    timeval tv = {static_cast<time_t>(left / 1000),
                  static_cast<suseconds_t>((left % 1000) * 1000)};
    if (select(fd + 1, &readable, nullptr, nullptr, &tv) <= 0)
      return false;  // idle timeout or socket error
    // Readable means new bytes or the server closed; a peek tells which.
    uint8_t b;
    int n = recv(fd, &b, 1, MSG_PEEK | MSG_DONTWAIT);
    if (n == 0 || (n < 0 && errno != EWOULDBLOCK && errno != EAGAIN))
      return client.available() > 0;  // closed: only buffered bytes are left
    // New bytes: the available() above takes them in. Over TLS a partial
    // record reads as 0 available, so this goes round and sleeps again
    // until the rest of the record arrives.
  }
}

int WaitingStream::read() {
  char c;
  return readBytes(&c, 1) == 1 ? static_cast<uint8_t>(c) : -1;
}

int WaitingStream::peek() {
  if (client_.available() <= 0 && !waitForData(client_, timeoutMs_))
    return -1;
  return client_.peek();
}

size_t WaitingStream::readBytes(char* buffer, size_t length) {
  size_t got = 0;
  while (got < length) {
    int n = client_.read(reinterpret_cast<uint8_t*>(buffer) + got,
                         length - got);
    if (n > 0) {
      got += static_cast<size_t>(n);
    } else if (!waitForData(client_, timeoutMs_)) {
      break;  // closed, or no byte for timeoutMs
    }
  }
  return got;
}

void rememberConnection() {
  if (WiFi.status() != WL_CONNECTED) return;
  sChannel = WiFi.channel();
  std::memcpy(sBssid, WiFi.BSSID(), 6);
  sCacheValid = true;
}

IPAddress homelabIp() {
  if (sHomelabIp != 0) return IPAddress(sHomelabIp);

  const char* host = HOMELAB_HOST;
  IPAddress ip;
  const char* dotLocal = std::strstr(host, ".local");
  if (dotLocal) {
    char name[64];
    size_t n = dotLocal - host;
    if (n >= sizeof(name)) return IPAddress();
    std::memcpy(name, host, n);
    name[n] = '\0';
    if (MDNS.begin("firescreen")) {
      ip = MDNS.queryHost(name, MDNS_QUERY_TIMEOUT_MS);
      MDNS.end();
    }
  } else {
    WiFi.hostByName(host, ip);
  }
  if (ip != IPAddress()) sHomelabIp = static_cast<uint32_t>(ip);
  return ip;
}

void invalidateHomelabIp() { sHomelabIp = 0; }

void off() {
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  esp_wifi_stop();
}

}  // namespace net
