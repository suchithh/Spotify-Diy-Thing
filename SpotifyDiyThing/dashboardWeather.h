#pragma once

#include <HTTPClient.h>
#include <Preferences.h>

struct DeskWeather {
  bool valid;
  int temperature;
  int code;
  int today;
  int tonight;
};

static char weatherLocation[48];
static char weatherUnits[4] = "F";

static bool weatherCoordinates(double &latitude, double &longitude)
{
  char extra;
  return sscanf(weatherLocation, " %lf , %lf %c", &latitude, &longitude, &extra) == 2 &&
         latitude >= -90 && latitude <= 90 && longitude >= -180 && longitude <= 180;
}

// Provision an individual board via its USB serial port without a custom build.
static bool updateWeatherLocation()
{
  static char line[64];
  static size_t length = 0;
  static bool overflow = false;
  while (Serial.available()) {
    const char character = Serial.read();
    if (character == '\r')
      continue;
    if (character != '\n') {
      if (length + 1 < sizeof(line))
        line[length++] = character;
      else
        overflow = true;
      continue;
    }
    line[length] = '\0';
    length = 0;
    if (overflow) {
      overflow = false;
      continue;
    }
    double latitude, longitude;
    char unit, extra;
    if (sscanf(line, "WEATHER %lf %lf %c %c", &latitude, &longitude, &unit, &extra) != 3 ||
        latitude < -90 || latitude > 90 || longitude < -180 || longitude > 180 ||
        !isfinite(latitude) || !isfinite(longitude) || (unit != 'F' && unit != 'C'))
      continue;
    char coordinates[sizeof(weatherLocation)];
    snprintf(coordinates, sizeof(coordinates), "%.4f,%.4f", latitude, longitude);
    Preferences dashboard;
    if (!dashboard.begin("dashboard", false))
      return false;
    bool saved = dashboard.putString("weather", coordinates) > 0;
    saved = dashboard.putString("units", String(unit)) > 0 && saved;
    dashboard.end();
    if (!saved)
      return false;
    strlcpy(weatherLocation, coordinates, sizeof(weatherLocation));
    weatherUnits[0] = unit;
    Serial.println("Weather location saved");
    return true;
  }
  return false;
}

static void fetchDeskWeather(void *queue)
{
  DeskWeather result{false, 0, 0, -1, -1};
  double latitude, longitude;
  if (weatherCoordinates(latitude, longitude)) {
    WiFiClientSecure weatherClient;
    weatherClient.setCACert(spotifyTlsRoots);
    weatherClient.setHandshakeTimeout(6);
    HTTPClient http;
    char url[320];
    snprintf(url, sizeof(url),
      "https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f"
      "&current=temperature_2m,weather_code&hourly=precipitation_probability"
      "&timezone=auto&forecast_days=2&temperature_unit=%s",
      latitude, longitude, weatherUnits[0] == 'C' ? "celsius" : "fahrenheit");
    http.setConnectTimeout(4000);
    http.setTimeout(5000);
    http.useHTTP10(true);
    if (http.begin(weatherClient, url) && http.GET() == HTTP_CODE_OK) {
      DynamicJsonDocument data(6144);
      if (!deserializeJson(data, http.getStream())) {
        const char *now = data["current"]["time"] | "";
        result.valid = strlen(now) >= 13 && data["current"]["temperature_2m"].is<float>() &&
                       data["current"]["weather_code"].is<int>();
        if (result.valid) {
          result.temperature = lroundf(data["current"]["temperature_2m"].as<float>());
          result.code = data["current"]["weather_code"].as<int>();
          const JsonArray times = data["hourly"]["time"].as<JsonArray>();
          const JsonArray chances = data["hourly"]["precipitation_probability"].as<JsonArray>();
          for (size_t i = 0; i < times.size() && i < chances.size(); ++i) {
            const char *hour = times[i] | "";
            if (strlen(hour) < 13 || strncmp(hour, now, 13) < 0 || !chances[i].is<int>())
              continue;
            const int localHour = atoi(hour + 11);
            const bool sameDay = strncmp(hour, now, 10) == 0;
            const int chance = chances[i].as<int>();
            if (sameDay && localHour < 18)
              result.today = max(result.today, chance);
            if ((sameDay && localHour >= 18) || (!sameDay && localHour < 6))
              result.tonight = max(result.tonight, chance);
          }
        }
      }
    }
    http.end();
  }
  xQueueOverwrite(static_cast<QueueHandle_t>(queue), &result);
  vTaskDelete(nullptr);
}
