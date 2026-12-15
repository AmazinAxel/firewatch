#pragma once

// Copy to secrets.h (gitignored). constexpr arrays have internal linkage, so
// this header can't cause duplicate-symbol link errors if a second .cpp ever
// includes it, and they need no pointer variables in RAM.
constexpr char ssid[] = "YOUR_WIFI_SSID";
constexpr char password[] = "YOUR_WIFI_PASSWORD";
constexpr char serverUrl[] = "http://alechomelab.local/";
constexpr char postToken[] = ""; // homelab AIRQUALITY_TOKEN, "" sends no Authorization header
