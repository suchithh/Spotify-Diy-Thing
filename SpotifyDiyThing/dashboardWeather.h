#pragma once

#include <HTTPClient.h>
#include <Preferences.h>

struct DeskWeather {
  bool valid;
  float temperature;
  float feelsLike;
  float nextTemperature;
  int code;
  int nextPeriod;
  int nextChance;
  bool nextValid;
  bool daylight;
};

static char weatherLocation[48];
static char weatherUnits[4] = "F";
static char weatherPlace[38];
static char weatherPostal[12];

static bool weatherCoordinates(double &latitude, double &longitude)
{
  char extra;
  return sscanf(weatherLocation, " %lf , %lf %c", &latitude, &longitude, &extra) == 2 &&
         latitude >= -90 && latitude <= 90 && longitude >= -180 && longitude <= 180;
}

// Provision an individual board via its USB serial port without a custom build.
enum class SerialSetting { None, Location, Label };

static SerialSetting readSerialSetting()
{
  static char line[96];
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
    if (strncmp(line, "PLACE ", 6) == 0) {
      char *postal = strchr(line + 6, '|');
      if (!postal || postal == line + 6)
        continue;
      *postal++ = '\0';
      if (strlen(line + 6) >= sizeof(weatherPlace) || strlen(postal) >= sizeof(weatherPostal))
        continue;
      Preferences dashboard;
      if (!dashboard.begin("dashboard", false))
        return SerialSetting::None;
      const bool saved = dashboard.putString("place", line + 6) > 0 &&
        dashboard.putString("postal", postal) > 0;
      dashboard.end();
      if (!saved)
        return SerialSetting::None;
      strlcpy(weatherPlace, line + 6, sizeof(weatherPlace));
      strlcpy(weatherPostal, postal, sizeof(weatherPostal));
      Serial.println("Weather label saved");
      return SerialSetting::Label;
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
      return SerialSetting::None;
    bool saved = dashboard.putString("weather", coordinates) > 0;
    saved = dashboard.putString("units", String(unit)) > 0 && saved;
    dashboard.end();
    if (!saved)
      return SerialSetting::None;
    strlcpy(weatherLocation, coordinates, sizeof(weatherLocation));
    weatherUnits[0] = unit;
    Serial.println("Weather location saved");
    return SerialSetting::Location;
  }
  return SerialSetting::None;
}

static void fetchDeskWeather(void *queue)
{
  DeskWeather result{};
  result.nextChance = -1;
  double latitude, longitude;
  if (weatherCoordinates(latitude, longitude)) {
    WiFiClientSecure weatherClient;
    weatherClient.setCACert(spotifyTlsRoots);
    weatherClient.setHandshakeTimeout(14);
    HTTPClient http;
    char url[320];
    snprintf(url, sizeof(url),
      "https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f"
      "&current=temperature_2m,apparent_temperature,weather_code,is_day"
      "&hourly=temperature_2m,precipitation_probability&timezone=auto&forecast_days=2",
      latitude, longitude);
    http.setConnectTimeout(9000);
    http.setTimeout(8500);
    http.useHTTP10(true);
    const int status = http.begin(weatherClient, url) ? http.GET() : -1;
    Serial.printf("Weather HTTP status: %d\n", status);
    if (status == HTTP_CODE_OK) {
      DynamicJsonDocument data(8192);
      const DeserializationError parsed = deserializeJson(data, http.getStream());
      if (parsed)
        Serial.printf("Weather JSON: %s\n", parsed.c_str());
      if (!parsed) {
        const char *now = data["current"]["time"] | "";
        result.valid = strlen(now) >= 13 && data["current"]["temperature_2m"].is<float>() &&
                       data["current"]["weather_code"].is<int>();
        if (result.valid) {
          result.temperature = data["current"]["temperature_2m"].as<float>();
          result.feelsLike = data["current"]["apparent_temperature"] | result.temperature;
          result.code = data["current"]["weather_code"].as<int>();
          result.daylight = (data["current"]["is_day"] | 1) != 0;
          const int nowHour = atoi(now + 11);
          const int phaseStart = nowHour < 6 ? 6 : nowHour < 12 ? 12 : nowHour < 18 ? 18 : 6;
          const int phaseEnd = phaseStart == 18 ? 24 : phaseStart + 6;
          result.nextPeriod = phaseStart;
          const JsonArray times = data["hourly"]["time"].as<JsonArray>();
          const JsonArray chances = data["hourly"]["precipitation_probability"].as<JsonArray>();
          const JsonArray temperatures = data["hourly"]["temperature_2m"].as<JsonArray>();
          float nextTotal = 0;
          int count = 0;
          for (size_t i = 0; i < times.size(); ++i) {
            const char *hour = times[i] | "";
            if (strlen(hour) < 13 || strncmp(hour, now, 13) < 0)
              continue;
            const int localHour = atoi(hour + 11);
            const bool sameDay = strncmp(hour, now, 10) == 0;
            const bool inWindow = phaseStart == 18
              ? ((sameDay && localHour >= 18) || (!sameDay && localHour < 6))
              : (sameDay == (nowHour < 18) && localHour >= phaseStart && localHour < phaseEnd);
            if (!inWindow)
              continue;
            if (chances[i].is<int>())
              result.nextChance = max(result.nextChance, chances[i].as<int>());
            if (temperatures[i].is<float>()) {
              nextTotal += temperatures[i].as<float>();
              ++count;
            }
          }
          result.nextValid = count > 0;
          if (count)
            result.nextTemperature = nextTotal / count;
        }
      }
    }
    http.end();
  }
  Serial.println(result.valid ? "Weather forecast loaded" : "Weather forecast unavailable");
  xQueueOverwrite(static_cast<QueueHandle_t>(queue), &result);
  vTaskDelete(nullptr);
}
