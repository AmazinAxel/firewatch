// Firetracker — solar/battery SDS011 particulate sensor node (ESP32-C3).
// Wakes on a duty cycle, warms the fan, medians a burst of PM readings and
// posts them to the homelab endpoint that Firescreen renders from.

#include <WiFi.h>
#include <HTTPClient.h>
#include "SdsDustSensor.h"
#include "reading.h"
#include "secrets.h"

// --- Tuning ---------------------------------------------------------------
constexpr int      RX_PIN = 5;     // SDS011 TXD -> ESP32 RX
constexpr int      TX_PIN = 4;     // SDS011 RXD -> ESP32 TX
// Nova specs ~30s for the fan to fully exchange the chamber air; sampling then
// runs through the stable tail. Every sensor command blocks 500 ms inside the
// SDS library (SdsDustSensor::write), so reads land 1.5 s apart and the fan
// runs ~51 s per cycle (0.5 wakeup + 30 warm-up + 14 reads + 13 gaps).
constexpr uint32_t WARMUP_MS = 30000;  // fan spin-up before we trust a reading
constexpr int      DISCARD_COUNT = 2;  // toss the first reads after warm-up
constexpr int      SAMPLE_COUNT = 12;  // readings to median-average per cycle
constexpr uint32_t SAMPLE_GAP_MS = 1000; // + the library's 500 ms per query
constexpr uint32_t MEASURE_INTERVAL_MS = 600000UL; // 10 min between readings
constexpr uint32_t WIFI_CONNECT_TIMEOUT_MS = 15000;

// --- Power-bank keepalive -------------------------------------------------
// This cheap bank uses an *average*-current cutoff: it integrates draw over a
// window and shuts off if the average stays low — so brief pulses can't fool it.
// The only firmware-only defense is a sustained load, so we keep Wi-Fi
// associated with modem-sleep disabled (~80-100mA continuous). That means NO
// deep sleep: the chip stays awake and paces readings with millis() instead.
// This trades battery life for keeping the bank online 100% without hardware.

SdsDustSensor sds(Serial1);

uint32_t lastMeasure = 0;

void waitForWiFi();
void takeAndSendReading();

void setup() {
  setCpuFrequencyMhz(80);

  // Put the sensor into a known state once: query reporting + continuous working
  // period (0) so we own its schedule, then sleep it so the fan stays OFF until
  // a reading. (Wake first — a sleeping sensor silently drops config writes.)
  Serial1.begin(9600, SERIAL_8N1, RX_PIN, TX_PIN);
  sds.wakeup();
  sds.setQueryReportingMode();
  sds.setContinuousWorkingPeriod();
  sds.sleep();

  // Bring Wi-Fi up and hold it: setSleep(false) keeps the radio in continuous RX
  // so the bank always sees a real load. Auto-reconnect keeps that draw alive if
  // the AP blips. This sustained current is the whole point — don't "optimize" it
  // away or the bank will cut off.
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.setSleep(false);
  WiFi.begin(ssid, password);
  waitForWiFi();

  // Take one reading right away, then pace the rest from loop() on a fixed
  // cadence (anchored to the start of each reading, so it doesn't drift).
  lastMeasure = millis();
  takeAndSendReading();
}

void loop() {
  // Block until the next reading is due: one task wakeup per interval instead
  // of a 500 ms poll. The radio keepalive runs in the Wi-Fi task regardless.
  uint32_t elapsed = millis() - lastMeasure;
  if (elapsed < MEASURE_INTERVAL_MS) delay(MEASURE_INTERVAL_MS - elapsed);
  lastMeasure += MEASURE_INTERVAL_MS;
  takeAndSendReading();
}

// Block until associated (or timeout). Auto-reconnect does the reconnecting;
// even while it retries the radio stays powered, so the keepalive load persists.
// Sleeps on the core's Wi-Fi event group: the GOT_IP event wakes this task
// the moment the link is up (the same event that sets WL_CONNECTED), and
// the disconnect events clear the bit again, so there is no status polling.
void waitForWiFi() {
  WiFi.waitStatusBits(STA_HAS_IP_BIT, WIFI_CONNECT_TIMEOUT_MS);
}

void takeAndSendReading() {
  // Auto-reconnect gives up for good after some disconnect reasons in this
  // core (e.g. AUTH_FAIL while the router reboots); kick it here so posting
  // resumes without a power cycle. Overlaps the sampling below.
  if (WiFi.status() != WL_CONNECTED) WiFi.reconnect();

  sds.wakeup();                     // fan on — the only time it runs
  delay(WARMUP_MS);                 // let airflow stabilize

  float pm25[SAMPLE_COUNT], pm10[SAMPLE_COUNT];
  int   good = 0;
  // Take DISCARD_COUNT + SAMPLE_COUNT reads; ignore the first few so a
  // not-quite-settled first reading never enters the median.
  for (int i = 0; i < DISCARD_COUNT + SAMPLE_COUNT; i++) {
    if (i > 0) delay(SAMPLE_GAP_MS);  // gap between reads, none after the last
    PmResult pm = sds.queryPm();
    if (pm.isOk() && i >= DISCARD_COUNT) {
      pm25[good] = pm.pm25;
      pm10[good] = pm.pm10;
      good++;
    }
  }

  // Fan/laser off — this is what saves the sensor. Retry once if the reply
  // was lost, or the fan could run until the next reading.
  if (!sds.sleep().isOk()) sds.sleep();

  if (good == 0) return;            // no valid readings; try again next interval

  // Median rejects the occasional outlier spike better than a plain mean.
  float pm25Med = median(pm25, good);
  float pm10Med = median(pm10, good);

  waitForWiFi();
  if (WiFi.status() == WL_CONNECTED) {
    HTTPClient http;
    http.begin(serverUrl);
    http.addHeader("Content-Type", "application/json");
    if (postToken[0] != '\0')  // homelab's AIRQUALITY_TOKEN; empty sends none
      http.addHeader("Authorization", String("Bearer ") + postToken);
    char payload[PAYLOAD_SIZE];
    int  len = formatPayload(payload, pm25Med, pm10Med);
    http.POST((uint8_t*)payload, len);
    http.end();
  }
}
