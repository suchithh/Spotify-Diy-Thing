#pragma once

static const char *const albumPath = "/album.jpg";
static const char *const pendingAlbumPath = "/album-next.jpg";

struct DashboardArtRequest {
  QueueHandle_t result;
  char url[200];
};

static bool downloadDashboardArt(const char *url)
{
  bool success = false;
  WiFiClientSecure artClient;
  artClient.setCACert(spotifyTlsRoots);
  artClient.setHandshakeTimeout(6);
  HTTPClient http;
  http.setConnectTimeout(4500);
  http.setTimeout(4500);
  http.useHTTP10(true);
  if (http.begin(artClient, url) && http.GET() == HTTP_CODE_OK) {
    const int size = http.getSize();
    if (size >= 4 && size <= 96 * 1024) {
      fs::File output = SPIFFS.open(pendingAlbumPath, FILE_WRITE);
      if (output) {
        success = http.writeToStream(&output) == size;
        output.close();
        fs::File input = SPIFFS.open(pendingAlbumPath, FILE_READ);
        success = success && input && input.read() == 0xff && input.read() == 0xd8;
        input.close();
      }
    }
  }
  http.end();
  if (!success)
    SPIFFS.remove(pendingAlbumPath);
  return success;
}

static void fetchDashboardArt(void *argument)
{
  const DashboardArtRequest &job = *static_cast<DashboardArtRequest *>(argument);
  const bool success = downloadDashboardArt(job.url);
  Serial.println(success ? "Album art downloaded" : "Album art download failed");
  xQueueOverwrite(job.result, &success);
  vTaskDelete(nullptr);
}
