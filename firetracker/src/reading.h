// Pure helpers for one reading cycle. No Arduino dependencies, so they can be
// compiled and tested on the host.
#pragma once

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
