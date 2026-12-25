#include "spotifyDisplay.h"

#include "touchScreen.h"
#include "dashboardGame.h"

#include <TFT_eSPI.h>
// A library for checking if the reset button has been pressed twice
// Can be used to enable config mode
// Can be installed from the library manager (Search for "ESP_DoubleResetDetector")
// https://github.com/khoih-prog/ESP_DoubleResetDetector

#include <JPEGDEC.h>
// Library for decoding Jpegs from the API responses
//
// Can be installed from the library manager (Search for "JPEGDEC")
// https://github.com/bitbank2/JPEGDEC

// -------------------------------
// Putting this stuff outside the class because
// I can't easily pass member functions in as callbacks for jpegdec

// -------------------------------

TFT_eSPI tft = TFT_eSPI();
JPEGDEC jpeg;

const char *ALBUM_ART = "/album.jpg";

// This next function will be called during decoding of the jpeg file to
// render each block to the Matrix.  If you use a different display
// you will need to adapt this function to suit.
int JPEGDraw(JPEGDRAW *pDraw)
{
  // Stop further decoding as image is running off bottom of screen
  if (pDraw->y >= 191)
    return 0;
  const int width = min(pDraw->iWidth, 160 - pDraw->x);
  const int height = min(pDraw->iHeight, 191 - pDraw->y);
  if (width == pDraw->iWidth && height > 0) {
    tft.pushImage(pDraw->x, pDraw->y, width, height, pDraw->pPixels);
  } else if (width > 0) {
    for (int row = 0; row < height; ++row)
      tft.pushImage(pDraw->x, pDraw->y + row, width, 1, pDraw->pPixels + row * pDraw->iWidth);
  }
  return 1;
}

fs::File myfile;

void *myOpen(const char *filename, int32_t *size)
{
  myfile = SPIFFS.open(filename);
  *size = myfile.size();
  return &myfile;
}
void myClose(void *handle)
{
  if (myfile)
    myfile.close();
}
int32_t myRead(JPEGFILE *handle, uint8_t *buffer, int32_t length)
{
  if (!myfile)
    return 0;
  return myfile.read(buffer, length);
}
int32_t mySeek(JPEGFILE *handle, int32_t position)
{
  if (!myfile)
    return 0;
  return myfile.seek(position);
}

class CheapYellowDisplay : public SpotifyDisplay
{
public:
  void displaySetup(SpotifyArduino *spotifyObj)
  {

    spotify_display = spotifyObj;

    touchSetup(spotifyObj);
    ts.setThreshold(230);

    Serial.println("cyd display setup");

    setImageHeight(150);
    setImageWidth(150);

    // Start the tft display and set it to black
    tft.init();
    tft.setRotation(1);
    setWidth(tft.width());
    setHeight(tft.height());
    tft.fillScreen(TFT_BLACK);
  }

  void showDefaultScreen()
  {
    weatherQueue = xQueueCreate(1, sizeof(DeskWeather));
    Preferences displayPrefs;
    if (displayPrefs.begin("dashboard", true)) {
      themeIndex = displayPrefs.getUChar("theme", 0) % 3;
      autoPage = displayPrefs.getBool("autoPage", true);
      gameEnabled = displayPrefs.getBool("game", false);
      displayPrefs.end();
    }
    applyTheme();
    if (gameEnabled)
      gameUdp.begin(42128);
    drawPage();
  }

  void showPlaybackStatus(int status) override
  {
    trackTitle = "";
    albumDisplayed = false;
    progressMs = durationMs = 0;
    playbackStatus = status;
    if (status == 204)
      musicPlaying = false;
    if (page == 0)
      drawPage();
  }

  void updatePlaybackState(bool playing) override
  {
    musicPlaying = playing;
  }

  void displayTrackProgress(long progress, long duration)
  {
    if (duration <= 0)
      return;
    progressMs = constrain(progress, 0L, duration);
    durationMs = duration;
    if (page == 0)
      drawProgress();
  }

  void printCurrentlyPlayingToScreen(CurrentlyPlaying current)
  {
    trackTitle = current.trackName ? current.trackName : "Unknown track";
    trackArtist = current.artists[0].artistName ? current.artists[0].artistName : "";
    trackAlbum = current.albumName ? current.albumName : "";
    if (page == 0)
      drawTrack();
  }

  void checkForInput()
  {
    if (!weatherBusy) {
      bool enableGame = false;
      const SerialSetting setting = readSerialSetting(enableGame);
      if (setting == SerialSetting::Location) {
        weather = {};
        weatherStale = false;
        weatherDue = 0;
      } else if (setting == SerialSetting::Game && enableGame != gameEnabled) {
        changeSetting(3);
        Serial.println(gameEnabled ? "Game monitor enabled" : "Game monitor disabled");
      }
    }
    updateWeather();
    if (gameEnabled)
      updateGame();
    updateAutoPage();
    if (page == 1 && weather.valid && millis() - weatherFrameAt >= 230)
      drawWeatherCharacter();
    if (!ts.touched()) {
      touchHeld = false;
      return;
    }
    if (touchHeld)
      return;
    touchHeld = true;
    const CYD28_TS_Point point = ts.getPointScaled();
    const int dockTop = screenHeight - 44;
    if (point.y >= dockTop && point.x >= 0 && point.x < screenWidth) {
      const int count = gameEnabled ? 4 : 3;
      int next = point.x * count / screenWidth;
      if (!gameEnabled && next == 2)
        next = 3;
      manualPageAt = millis();
      manualPage = true;
      if (next != page) {
        page = next;
        drawPage();
      }
    } else if (page == 3 && point.y >= 40) {
      changeSetting((point.y - 40) / 38);
    } else if (page == 0 && !trackTitle.isEmpty() && point.y >= 146 && point.x >= 165) {
      if (point.x < 240)
        spotify_display->previousTrack();
      else
        spotify_display->nextTrack();
      requestDueTime = 0;
    }
  }

  // Image Related
  void clearImage()
  {
    if (page == 0)
      drawArtPlaceholder();
  }

  boolean processImageInfo(CurrentlyPlaying current)
  {
    if (current.numImages == 0) {
      _albumArtUrl[0] = '\0';
      albumDisplayed = false;
      clearImage();
      return false;
    }
    const SpotifyImage image = current.albumImages[max(0, (int)current.numImages - 2)];
    if (!image.url || !image.url[0])
      return false;
    if (!isSameAlbum(image.url)) {
      lastArtAttempt = 0;
      setAlbumArtUrl(image.url);
      albumDisplayed = false;
      clearImage();
    }
    return !albumDisplayed;
  }

  int displayImage()
  {
    if (!_albumArtUrl[0] || page != 0)
      return 1;
    if (albumDisplayed)
      return drawImagefromFile(ALBUM_ART);
    if (millis() - lastArtAttempt < 3000 && lastArtAttempt != 0)
      return 0;
    lastArtAttempt = millis();
    const int result = displayImageUsingFile(_albumArtUrl);
    albumDisplayed = result == 1;
    return result;
  }

  void markDisplayAsTagRead()
  {
    if (page == 0)
      tft.drawRect(11, 41, 150, 150, lilac);
  }

  void markDisplayAsTagWritten()
  {
    if (page == 0)
      tft.drawRect(11, 41, 150, 150, peach);
  }

  void drawWifiManagerMessage(WiFiManager *myWiFiManager)
  {
    Serial.println("Entered Conf Mode");
    tft.fillScreen(TFT_BLACK);
    tft.setTextColor(TFT_WHITE, TFT_BLACK);
    tft.drawCentreString("Entered Conf Mode:", screenCenterX, 5, 2);
    tft.drawString("Connect to the following WIFI AP:", 5, 28, 2);
    tft.setTextColor(TFT_BLUE, TFT_BLACK);
    tft.drawString(myWiFiManager->getConfigPortalSSID(), 20, 48, 2);
    tft.setTextColor(TFT_WHITE, TFT_BLACK);
    tft.drawString("Password:", 5, 64, 2);
    tft.setTextColor(TFT_BLUE, TFT_BLACK);
    tft.drawString("thing123", 20, 82, 2);
    tft.setTextColor(TFT_WHITE, TFT_BLACK);

    tft.drawString("If it doesn't AutoConnect, use this IP:", 5, 110, 2);
    tft.setTextColor(TFT_BLUE, TFT_BLACK);
    tft.drawString(WiFi.softAPIP().toString(), 20, 128, 2);
    tft.setTextColor(TFT_WHITE, TFT_BLACK);
  }

  void drawRefreshTokenMessage()
  {
    Serial.println("Refresh Token Mode");
    tft.fillScreen(TFT_BLACK);
    tft.setTextColor(TFT_WHITE, TFT_BLACK);
    tft.drawCentreString("Refresh Token Mode:", screenCenterX, 5, 2);
    tft.drawString("You need to authorize this device to use", 5, 28, 2);
    tft.drawString("your spotify account.", 5, 46, 2);

    tft.drawString("Visit the following address and follow", 5, 82, 2);
    tft.drawString("the instrucitons:", 5, 100, 2);
    tft.setTextColor(TFT_BLUE, TFT_BLACK);
    tft.drawString(WiFi.localIP().toString(), 10, 128, 2);
    tft.setTextColor(TFT_WHITE, TFT_BLACK);
  }

private:
  uint16_t ink = 0x18E6;
  uint16_t panel = 0x294B;
  uint16_t paper = 0xFF9A;
  uint16_t muted = 0xBD78;
  uint16_t lilac = 0xCF3F;
  uint16_t peach = 0xFEB2;

  int page = 0;
  WiFiUDP gameUdp;
  DeskGame game{};
  unsigned long gameSeen = 0;
  bool autoPage = true;
  bool gameEnabled = false;
  bool musicPlaying = false;
  bool manualPage = false;
  unsigned long manualPageAt = 0;
  uint8_t themeIndex = 0;
  TFT_eSprite weatherCharacter{&tft};
  unsigned long weatherFrameAt = 0;
  uint8_t weatherFrame = 0;
  bool touchHeld = false;
  int playbackStatus = 0;
  long progressMs = 0;
  long durationMs = 0;
  unsigned long lastArtAttempt = 0;
  String trackTitle, trackArtist, trackAlbum;
  DeskWeather weather{};
  QueueHandle_t weatherQueue = nullptr;
  bool weatherBusy = false;
  bool weatherStale = false;
  unsigned long weatherDue = 0;

  void fitText(const String &value, int x, int y, int width, int font, uint16_t color)
  {
    String fitted = value;
    if (tft.textWidth(fitted, font) > width) {
      while (fitted.length() && tft.textWidth(fitted + "...", font) > width)
        fitted.remove(fitted.length() - 1);
      fitted += "...";
    }
    tft.setTextColor(color, ink);
    tft.drawString(fitted, x, y, font);
  }

  void drawPage()
  {
    tft.fillScreen(ink);
    const char *headings[] = {"Now playing", "Weather", "Game monitor", "Settings"};
    const uint16_t accents[] = {lilac, peach, 0x9F7C, lilac};
    tft.setTextColor(accents[page], ink);
    tft.drawString(headings[page], 12, 9, 4);
    tft.drawFastHLine(12, 34, screenWidth - 24, panel);
    drawDock();
    if (page == 1) {
      drawWeather();
    } else if (page == 2) {
      drawGame();
    } else if (page == 3) {
      drawSettings();
    } else {
      drawArtPlaceholder();
      if (albumDisplayed)
        drawImagefromFile(ALBUM_ART);
      drawTrack();
      drawProgress();
    }
  }

  void drawDock()
  {
    const char *labels[] = {"Music", "Weather", "Game", "Settings"};
    const int count = gameEnabled ? 4 : 3;
    const int y = screenHeight - 42;
    tft.drawFastHLine(12, y - 2, screenWidth - 24, panel);
    for (int slot = 0; slot < count; ++slot) {
      int tab = !gameEnabled && slot == 2 ? 3 : slot;
      int left = slot * screenWidth / count;
      int right = (slot + 1) * screenWidth / count;
      int x = (left + right) / 2;
      const bool selected = tab == page;
      const uint16_t color = selected ? paper : muted;
      if (selected)
        tft.fillRoundRect(left + 5, y + 2, right - left - 10, 37, 8, panel);
      const int cy = y + 12;
      switch (tab) {
      case 0:
        tft.drawLine(x + 1, cy - 6, x + 1, cy + 4, color);
        tft.drawLine(x + 1, cy - 6, x + 6, cy - 4, color);
        tft.fillCircle(x - 2, cy + 4, 3, color);
        break;
      case 1:
        tft.drawCircle(x - 1, cy, 4, color);
        tft.drawFastHLine(x - 9, cy, 3, color);
        tft.drawFastHLine(x + 5, cy, 3, color);
        tft.drawFastVLine(x - 1, cy - 8, 3, color);
        tft.drawFastVLine(x - 1, cy + 6, 3, color);
        break;
      case 2:
        tft.drawRoundRect(x - 9, cy - 5, 19, 11, 4, color);
        tft.drawFastHLine(x - 6, cy, 5, color);
        tft.drawFastVLine(x - 4, cy - 2, 5, color);
        tft.drawPixel(x + 5, cy, color);
        break;
      default:
        for (int line = -4; line <= 4; line += 4) {
          tft.drawFastHLine(x - 8, cy + line, 17, color);
          tft.fillCircle(x + (line == 0 ? 4 : -3), cy + line, 2, color);
        }
      }
      tft.setTextColor(color);
      tft.drawCentreString(labels[tab], x, y + 23, 1);
    }
  }

  void updateAutoPage()
  {
    if (!autoPage || page == 3)
      return;
    if (manualPage && millis() - manualPageAt < 25000)
      return;
    manualPage = false;
    double latitude, longitude;
    const int destination = gameEnabled && game.name[0] ? 2 :
      musicPlaying ? 0 : weatherCoordinates(latitude, longitude) ? 1 : 0;
    if (destination != page) {
      page = destination;
      drawPage();
    }
  }

  void applyTheme()
  {
    const uint16_t colors[][6] = {
      {0x18E6, 0x294B, 0xFF9A, 0xBD78, 0xCF3F, 0xFEB2},
      {0x10C9, 0x21AF, 0xFFDF, 0xADD8, 0xADBf, 0xF59B},
      {0x2186, 0x32AB, 0xFFDE, 0xBDF7, 0x9F7C, 0xF6F1}
    };
    const uint16_t *palette = colors[themeIndex];
    ink = palette[0]; panel = palette[1]; paper = palette[2];
    muted = palette[3]; lilac = palette[4]; peach = palette[5];
  }

  void drawSettings()
  {
    const char *themes[] = {"Lavender", "Blueberry", "Matcha"};
    const char *labels[] = {"Background", "Temperature", "Auto switch", "Game monitor"};
    const char *values[] = {themes[themeIndex], weatherUnits[0] == 'F' ? "Fahrenheit" : "Celsius",
      autoPage ? "On" : "Off", gameEnabled ? "On" : "Off"};
    for (int row = 0; row < 4; ++row) {
      const int y = 41 + row * 38;
      tft.fillRoundRect(11, y, screenWidth - 22, 32, 6, panel);
      tft.setTextColor(paper, panel);
      tft.drawString(labels[row], 21, y + 7, 2);
      tft.setTextColor(lilac, panel);
      tft.drawRightString(values[row], screenWidth - 25, y + 7, 2);
    }
  }

  void changeSetting(int row)
  {
    if (row < 0 || row > 3)
      return;
    Preferences prefs;
    if (!prefs.begin("dashboard", false))
      return;
    if (row == 0) {
      themeIndex = (themeIndex + 1) % 3;
      prefs.putUChar("theme", themeIndex);
      applyTheme();
    } else if (row == 1) {
      weatherUnits[0] = weatherUnits[0] == 'F' ? 'C' : 'F';
      prefs.putString("units", weatherUnits);
    } else if (row == 2) {
      autoPage = !autoPage;
      prefs.putBool("autoPage", autoPage);
    } else {
      gameEnabled = !gameEnabled;
      prefs.putBool("game", gameEnabled);
      if (gameEnabled)
        gameUdp.begin(42128);
      else {
        gameUdp.stop();
        game = {};
      }
    }
    prefs.end();
    drawPage();
  }

  void drawArtPlaceholder()
  {
    tft.fillRoundRect(11, 41, 150, 150, 7, panel);
    tft.drawCircle(86, 116, 37, muted);
    tft.drawCircle(86, 116, 29, muted);
    tft.drawCircle(86, 116, 19, muted);
    tft.fillCircle(86, 116, 4, lilac);
  }

  void drawTrack()
  {
    tft.fillRect(172, 42, 145, 92, ink);
    if (trackTitle.isEmpty()) {
      const char *message = "Connecting";
      if (playbackStatus == 204) message = "Nothing playing";
      else if (playbackStatus == 401) message = "Sign-in failed";
      else if (playbackStatus == 403) message = "Access denied";
      else if (playbackStatus == 429) message = "Rate limited";
      else if (playbackStatus != 0) message = "Unavailable";
      fitText(message, 173, 52, 140, 4, paper);
      fitText(playbackStatus == 204 ? "Start Spotify playback" :
        playbackStatus == 0 ? "Waiting for Spotify" : String("Status ") + playbackStatus,
        173, 84, 140, 2, muted);
    } else {
      fitText(trackTitle, 173, 47, 140, 4, paper);
      fitText(trackArtist, 173, 79, 140, 2, lilac);
      fitText(trackAlbum, 173, 101, 140, 2, muted);
    }
    for (int index = 0; index < 2; ++index) {
      const int x = 173 + index * 72;
      tft.fillRoundRect(x, 151, 64, 39, 7, panel);
      tft.setTextColor(trackTitle.isEmpty() ? muted : paper, panel);
      tft.drawCentreString(index == 0 ? "Prev" : "Next", x + 32, 161, 2);
    }
  }

  void drawProgress()
  {
    tft.fillRect(173, 134, 136, 9, ink);
    if (!durationMs)
      return;
    tft.fillRoundRect(173, 135, 136, 6, 3, panel);
    const int fill = (int)(136.0f * progressMs / durationMs);
    if (fill > 0)
      tft.fillRoundRect(173, 135, fill, 6, min(3, fill / 2), lilac);
  }

  void updateWeather()
  {
    if (!weatherQueue)
      return;
    DeskWeather result;
    if (xQueueReceive(weatherQueue, &result, 0) == pdTRUE) {
      weatherBusy = false;
      weatherStale = !result.valid;
      if (result.valid)
        weather = result;
      weatherDue = millis() + (result.valid ? 900000UL : 60000UL);
      if (page == 1)
        drawWeather();
    }
    double latitude, longitude;
    if (page != 1 || weatherBusy || !weatherCoordinates(latitude, longitude) ||
        (weatherDue && (int32_t)(millis() - weatherDue) < 0))
      return;
    weatherBusy = xTaskCreate(fetchDeskWeather, "forecast", 12288, weatherQueue, 1, nullptr) == pdPASS;
    if (!weatherBusy) {
      weatherStale = true;
      weatherDue = millis() + 60000UL;
    }
    drawWeather();
  }

  void updateGame()
  {
    DeskGame sample;
    if (readDeskGame(gameUdp, sample)) {
      game = sample;
      gameSeen = millis();
      if (page == 2)
        drawGame();
    }
    if (game.name[0] && millis() - gameSeen > 10000) {
      game = {};
      if (page == 2)
        drawGame();
    }
  }

  void drawGame()
  {
    tft.fillRect(0, 39, 320, 159, ink);
    if (!game.name[0]) {
      fitText("Waiting for a game", 12, 57, 296, 4, paper);
      fitText("Enable the display in Game Monitor", 12, 91, 296, 2, muted);
      return;
    }
    fitText(game.name, 12, 45, 296, 4, paper);
    drawGameReading("CPU", game.cpu, "%", 12);
    drawGameReading("GPU", game.gpu, "%", 114);
    drawGameReading("GPU temp", game.temperature, " C", 216);
  }

  void drawGameReading(const char *label, int value, const char *unit, int x)
  {
    fitText(label, x, 91, 92, 2, muted);
    fitText(value < 0 ? "--" : String(value) + unit, x, 114, 92, 4, paper);
    tft.fillRoundRect(x, 151, 88, 5, 2, panel);
    if (value > 0) {
      const int filled = map(min(value, 100), 0, 100, 0, 88);
      if (filled > 0)
        tft.fillRoundRect(x, 151, filled, 5, min(2, filled / 2), 0x9F7C);
    }
  }

  const char *weatherDescription() const
  {
    if (weather.code == 0) return "Clear";
    if (weather.code <= 3) return "Cloudy";
    if (weather.code <= 48) return "Fog";
    if (weather.code <= 57) return "Drizzle";
    if (weather.code <= 67) return "Rain";
    if (weather.code <= 77) return "Snow";
    if (weather.code <= 82) return "Showers";
    if (weather.code <= 86) return "Snow showers";
    return "Thunderstorms";
  }

  void drawWeather()
  {
    tft.fillRect(0, 39, 320, 159, ink);
    double latitude, longitude;
    if (!weather.valid) {
      const bool configured = weatherCoordinates(latitude, longitude);
      fitText(!configured ? "Set your location" : weatherStale ? "Forecast unavailable" : "Getting forecast",
        12, 56, 296, 4, paper);
      fitText(!configured ? "Enter coordinates in Wi-Fi setup" :
        weatherStale ? "Retrying in a minute" : "Open-Meteo", 12, 88, 296, 2, muted);
      return;
    }
    fitText(formatTemperature(weather.temperature), 12, 43, 150, 6, peach);
    fitText(weatherDescription(), 149, 48, 82, 2, paper);
    fitText("Feels " + formatTemperature(weather.feelsLike), 149, 74, 91, 2, muted);
    tft.drawFastHLine(12, 116, screenWidth - 24, panel);
    const char *phase = weather.nextPeriod == 18 ? "Tonight" :
      weather.nextPeriod == 12 ? "This afternoon" : "Morning";
    fitText(phase, 12, 124, 190, 2, paper);
    fitText(weather.nextValid ? formatTemperature(weather.nextTemperature) : "--", 12, 146, 130, 4, peach);
    fitText("Precip. peak", 165, 124, 135, 2, muted);
    fitText(weather.nextChance < 0 ? "--" : String(weather.nextChance) + "%", 165, 146, 135, 4, lilac);
    fitText(weatherStale ? "Last forecast" : "Open-Meteo", 12, 178, 156, 1, muted);
    drawWeatherCharacter();
  }

  String formatTemperature(float celsius) const
  {
    const bool fahrenheit = weatherUnits[0] == 'F';
    return String(lroundf(fahrenheit ? celsius * 1.8f + 32 : celsius)) + weatherUnits[0];
  }

  void drawWeatherCharacter()
  {
    weatherFrameAt = millis();
    ++weatherFrame;
    if (!weatherCharacter.created() && !weatherCharacter.createSprite(70, 66))
      return;
    weatherCharacter.fillSprite(ink);
    const bool wet = weather.code >= 51;
    const bool snow = (weather.code >= 71 && weather.code <= 77) ||
      (weather.code >= 85 && weather.code <= 86);
    const bool sun = weather.code <= 1 && weather.daylight;
    const bool moon = weather.code <= 1 && !weather.daylight;
    uint16_t face = sun ? 0xFE6F : moon ? lilac : paper;
    if (wet) {
      for (int i = 0; i < 4; ++i) {
        int x = 15 + i * 13;
        int y = 42 + (weatherFrame * 3 + i * 5) % 16;
        if (snow)
          weatherCharacter.fillCircle(x, y, 1, lilac);
        else
          weatherCharacter.drawLine(x, y, x - 3, y + 5, lilac);
      }
    }
    if (sun) {
      const int ray = weatherFrame % 3;
      weatherCharacter.drawFastVLine(35, 3 + ray, 6, peach);
      weatherCharacter.drawFastVLine(35, 49 - ray, 6, peach);
      weatherCharacter.drawFastHLine(7 + ray, 29, 6, peach);
      weatherCharacter.drawFastHLine(57 - ray, 29, 6, peach);
      weatherCharacter.fillCircle(35, 29, 16, face);
    } else if (moon) {
      weatherCharacter.fillCircle(35, 29, 17, face);
      weatherCharacter.fillCircle(44, 22, 13, ink);
      weatherCharacter.drawPixel(56, 11 + (weatherFrame % 2), peach);
    } else {
      weatherCharacter.fillCircle(23, 29, 10, face);
      weatherCharacter.fillCircle(36, 24, 14, face);
      weatherCharacter.fillCircle(48, 31, 9, face);
      weatherCharacter.fillRoundRect(16, 28, 39, 13, 5, face);
    }
    const int eye = weatherFrame % 17 == 0 ? 1 : 3;
    weatherCharacter.drawFastVLine(28, 29, eye, ink);
    weatherCharacter.drawFastVLine(38, 29, eye, ink);
    weatherCharacter.drawFastHLine(32, 34, 3, ink);
    weatherCharacter.fillCircle(24, 34, 2, 0xF4B6);
    weatherCharacter.fillCircle(42, 34, 2, 0xF4B6);
    weatherCharacter.pushSprite(screenWidth - 77, 40);
  }

  int displayImageUsingFile(char *albumArtUrl)
  {

    // In this example I reuse the same filename
    // over and over, maybe saving the art using
    // the album URI as the name would be better
    // as you could save having to download them each
    // time, but this seems to work fine.
    if (SPIFFS.exists(ALBUM_ART) == true)
    {
      Serial.println("Removing existing image");
      SPIFFS.remove(ALBUM_ART);
    }

    fs::File f = SPIFFS.open(ALBUM_ART, "w+");
    if (!f)
    {
      Serial.println("file open failed");
      return -1;
    }

    bool gotImage = spotify_display->getImage(albumArtUrl, &f);


    // Make sure to close the file!
    f.close();

    if (gotImage)
    {
      return drawImagefromFile(ALBUM_ART);
    }
    else
    {
      return -2;
    }
  }

  int drawImagefromFile(const char *imageFileUri)
  {
    if (!jpeg.open(imageFileUri, myOpen, myClose, myRead, mySeek, JPEGDraw))
      return 0;
    jpeg.setPixelType(1);
    const int size = max(jpeg.getWidth(), jpeg.getHeight());
    const int divisor = size > 300 ? 4 : size > 150 ? 2 : 1;
    const int flags = divisor == 4 ? JPEG_SCALE_QUARTER : divisor == 2 ? JPEG_SCALE_HALF : 0;
    const int x = 11 + max(0, (149 - jpeg.getWidth() / divisor) / 2);
    const int y = 41 + max(0, (150 - jpeg.getHeight() / divisor) / 2);
    const int result = jpeg.decode(x, y, flags);
    jpeg.close();
    return result;
  }
};
