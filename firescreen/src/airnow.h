// AirNow ("gov") AQI and daily AQI forecast for the configured LAT/LON.
// Requires AIRNOW_TOKEN in .env; without it both fetches are skipped, the row
// renders a dash and the forecast rows no AQI.
#pragma once

#include "model.h"

namespace airnow {

void fetch(GovAqi& gov);

// Fill days[i].aqiMax from AirNow's daily forecast, matched on dayNum.
void fetchForecast(DayForecast days[2]);

}  // namespace airnow
