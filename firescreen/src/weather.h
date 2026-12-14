// Open-Meteo fetch: current conditions, a 3-day daily forecast and the past
// week's hourly relative humidity for the configured LAT/LON, in
// Fahrenheit/mph. Free API, no key required.
#pragma once

#include "model.h"

namespace weather {

// Fills `cur` (current + today's H/L), `days[0..1]` (next two days) and
// `rh` (hourly RH, for the air-quality humidity correction). On failure the
// ok flags stay false and `rh` is left as it was. If `nowOut` is unset (0)
// and the response carries a usable Date header, it is filled as a clock
// fallback.
void fetch(CurrentWeather& cur, DayForecast days[2], RhSeries& rh,
           time_t& nowOut);

// Map an Open-Meteo WMO weather code to an icon.
WeatherIcon iconFor(int wmoCode, bool isDay);

}  // namespace weather
