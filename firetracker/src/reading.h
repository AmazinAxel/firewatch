// Pure helpers for one reading cycle. No Arduino dependencies, so they can be
// compiled and tested on the host.
#pragma once

#include <stdio.h>

// Median of n >= 1 values; sorts arr in place. Insertion sort: n is at most
// SAMPLE_COUNT (12), so this is cheap.
inline float median(float* arr, int n) {
  for (int i = 1; i < n; i++) {
    float key = arr[i];
    int j = i - 1;
    while (j >= 0 && arr[j] > key) {
      arr[j + 1] = arr[j];
      j--;
    }
    arr[j + 1] = key;
  }
  if (n & 1) return arr[n / 2];
  return (arr[n / 2 - 1] + arr[n / 2]) / 2.0f;
}

// Longest body: both values at the largest SDS011 frame value, 6553.5.
constexpr unsigned PAYLOAD_SIZE = sizeof("{\"pm25\": 6553.5, \"pm10\": 6553.5}");

// The homelab JSON body. pm25 and pm10 must be in [0, 6553.5]: every
// checksum-valid SDS011 frame is (16-bit tenths), and so is a median of them,
// so the text always fits PAYLOAD_SIZE. GCC can't see that range for a float
// and assumes up to 312 digits, hence the silenced -Wformat-truncation.
// Returns the body length.
inline int formatPayload(char (&buf)[PAYLOAD_SIZE], float pm25, float pm10) {
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-truncation"
  return snprintf(buf, sizeof(buf), "{\"pm25\": %.1f, \"pm10\": %.1f}",
                  (double)pm25, (double)pm10);
#pragma GCC diagnostic pop
}
