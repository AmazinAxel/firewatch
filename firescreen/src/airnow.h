// AirNow ("gov") AQI for the configured ZIP. Requires AIRNOW_TOKEN in .env;
// without it the fetch is skipped and the row renders a dash.
#pragma once

#include "model.h"

namespace airnow {

void fetch(GovAqi& gov);

// Fill days[i].aqiMax from AirNow's daily forecast, matched on dayNum.
void fetchForecast(DayForecast days[2]);

}  // namespace airnow
