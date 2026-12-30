#pragma once

static bool provisionOverUsb(char *refreshToken, bool firstSetup)
{
  Serial.setTimeout(firstSetup ? 6000 : 1200);
  Serial.println("USB setup available");
  char command[20];
  size_t length = Serial.readBytesUntil('\n', command, sizeof(command) - 1);
  command[length] = '\0';
  if (strcmp(command, "USB_SETUP") != 0)
    return false;

  Serial.println("USB setup ready");
  Serial.setTimeout(10000);
  char payload[1024];
  length = Serial.readBytesUntil('\n', payload, sizeof(payload) - 1);
  payload[length] = '\0';
  StaticJsonDocument<384> data;
  if (!length || length == sizeof(payload) - 1 || deserializeJson(data, payload, length)) {
    Serial.println("USB setup rejected: malformed input");
    return false;
  }
  const char *ssid = data["ssid"] | "";
  const char *password = data["password"] | "";
  const char *id = data["clientId"] | "";
  const char *secret = data["clientSecret"] | "";
  const char *token = data["refreshToken"] | "";
  if (!*ssid || strlen(ssid) > 32 || strlen(password) > 63 ||
      !*id || strlen(id) > 40 || !*secret || strlen(secret) > 40 ||
      !*token || strlen(token) > 399) {
    Serial.println("USB setup rejected: invalid credential length");
    return false;
  }

  WiFi.mode(WIFI_STA);
  WiFi.persistent(false);
  WiFi.begin(ssid, password);
  const unsigned long started = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - started < 25000)
    delay(100);
  if (WiFi.status() != WL_CONNECTED) {
    WiFi.disconnect();
    WiFi.persistent(true);
    Serial.println("USB setup rejected: Wi-Fi connection failed");
    return false;
  }

  wifi_config_t station{};
  WiFi.persistent(true);
  if (esp_wifi_get_config(WIFI_IF_STA, &station) != ESP_OK ||
      esp_wifi_set_storage(WIFI_STORAGE_FLASH) != ESP_OK ||
      esp_wifi_set_config(WIFI_IF_STA, &station) != ESP_OK) {
    Serial.println("USB setup rejected: Wi-Fi flash write failed");
    return false;
  }
  strlcpy(clientId, id, sizeof(clientId));
  strlcpy(clientSecret, secret, sizeof(clientSecret));
  strlcpy(refreshToken, token, 400);
  if (!storeSpotifyConfig(refreshToken, clientId, clientSecret)) {
    Serial.println("USB setup rejected: Spotify flash write failed");
    return false;
  }
  Serial.println("USB setup saved");
  return true;
}
