// EPA AQI math, the NowCast and the SDS011 humidity correction.
// Pure C++ (no Arduino deps) so it is unit-testable on the host.
//
// Breakpoints follow EPA's 2024 PM2.5 NAAQS update (effective 2024-05-06):
// https://www.epa.gov/system/files/documents/2024-02/pm-naaqs-air-quality-index-fact-sheet.pdf
// Concentrations are truncated first (pm2.5 to 0.1, pm10 to 1 ug/m3) as the
// AirNow Technical Assistance Document specifies, so values between table
// rows (9.05) are not a miss. Above the top row the AQI keeps the top row's
// slope instead of failing, so extreme smoke still reads as a number.
//
// The homelab web page (flake/hosts/alechomelab/webserver/page.html) still
// uses the pre-2024 table; it needs the same update to agree with this.
#pragma once

#include <cstdint>

namespace aqi {

// AQI from a pm2.5 concentration (ug/m3). Returns -1 for a negative or
// non-finite concentration.
int fromPm25(float concentration);

// AQI from a pm10 concentration (ug/m3). Returns -1 for a negative or
// non-finite concentration.
int fromPm10(float concentration);

// Headline AQI for a sample: max of both pollutant AQIs (-1 if both invalid).
int fromSample(float pm25, float pm10);

// EPA category label: "Good", "Moderate", "USG", "Unhealthy",
// "Very Unhealthy", "Hazardous". Returns "-" for negative (invalid) AQI.
const char* label(int aqi);

// EPA NowCast over hourly mean concentrations. hourly[0] is the most recent
// hour, hourly[i] the hour i hours before it; a negative value (or NaN) marks
// a missing hour. Uses up to 12 hours. Returns -1 unless at least 2 of the 3
// most recent hours are present (EPA's validity rule). Weight factor is
// min/max over the window, floored at 0.5 (the PM floor).
// https://forum.airnowtech.org/t/the-nowcast-for-pm2-5-and-pm10/172
float nowCast(const float* hourly, int count);

// Divisor that removes the SDS011's humidity over-read (hygroscopic growth
// and fog droplets counted as particles), from Wesseling et al. 2019,
// Atmosphere 10(8):445, fitted to SDS011 data against reference monitors:
//   CF = 2.81 * (100 - RH)^-0.32,  corrected = raw / CF.
// RH is clamped to 95% (CF 1.68) because the fit diverges toward 100%, and
// CF is floored at 1 (crossover ~75% RH) so dry air is never scaled up.
// Returns 1 for an unknown RH (negative or above 100).
float humidityFactor(float rhPercent);

}  // namespace aqi
