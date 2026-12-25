#include "spotifyDisplay.h"

#include "touchScreen.h"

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
    if (displayPrefs.begin("dashboard", false)) {
      themeIndex = displayPrefs.getUChar("theme", 0) % 3;
      autoPage = displayPrefs.getBool("autoPage", true);
      displayPrefs.getString("place", weatherPlace, sizeof(weatherPlace));
      displayPrefs.getString("postal", weatherPostal, sizeof(weatherPostal));
      if (displayPrefs.isKey("game"))
        displayPrefs.remove("game");
      displayPrefs.end();
    }
    applyTheme();
    readyAt = millis();
    drawPage();
  }

  void showPlaybackStatus(int status) override
  {
    trackTitle = "";
    albumDisplayed = false;
    progressMs = durationMs = 0;
    playbackStatus = status;
    playbackObserved = true;
    if (status == 204)
      musicPlaying = false;
    if (page == 0)
      drawPage();
  }

  void updatePlaybackState(bool playing) override
  {
    playbackObserved = true;
    if (musicPlaying != playing) {
      musicPlaying = playing;
      if (page == 0 && controlsVisible && !menuOpen)
        drawPlayerControl();
    }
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
    titleSince = millis();
    titleOffset = -1;
    trackArtist = current.artists[0].artistName ? current.artists[0].artistName : "";
    trackAlbum = current.albumName ? current.albumName : "";
    if (page == 0)
      drawTrack();
  }

  bool allowsPlaybackRequests() override
  {
    return !weatherBusy;
  }

  void checkForInput()
  {
    if (!weatherBusy) {
      const SerialSetting setting = readSerialSetting();
      if (setting == SerialSetting::Location) {
        weather = {};
        weatherStale = false;
        weatherDue = 0;
      } else if (setting == SerialSetting::Label && page == 1) {
        drawPage();
      }
    }
    updateAutoPage();
    updateWeather();
    animate();
    if (!ts.touched()) {
      touchHeld = false;
      return;
    }
    if (touchHeld)
      return;
    touchHeld = true;
    const CYD28_TS_Point point = ts.getPointScaled();
    if (point.x >= screenWidth - 55 && point.y < 44) {
      menuOpen = !menuOpen;
      controlsVisible = false;
      drawPage();
      return;
    }
    if (menuOpen) {
      if (point.x >= screenWidth - 132 && point.y >= 49 && point.y < 181) {
        page = (point.y - 49) / 44;
        manualPageAt = millis();
        manualPage = true;
      }
      menuOpen = false;
      drawPage();
      return;
    }
    if (page == 2 && point.y >= 57) {
      changeSetting((point.y - 57) / 45);
    } else if (page == 0 && !trackTitle.isEmpty() && point.y >= 41) {
      if (controlsVisible && point.x >= 197 && point.x <= 282 && point.y >= 151 && point.y <= 215) {
        if (!weatherBusy) {
          const bool changed = musicPlaying ? spotify_display->pause() : spotify_display->play();
          if (changed)
            updatePlaybackState(!musicPlaying);
          requestDueTime = 0;
        }
      }
      controlsVisible = true;
      controlsSince = millis();
      drawPlayerControl();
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
  bool autoPage = true;
  bool menuOpen = false;
  bool playbackObserved = false;
  bool controlsVisible = false;
  unsigned long readyAt = 0;
  unsigned long controlsSince = 0;
  unsigned long titleSince = 0;
  unsigned long titleFrameAt = 0;
  int titleOffset = -1;
  TFT_eSprite titleSprite{&tft};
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
    const char *headings[] = {"Now playing", "Weather", "Settings"};
    if (page != 0)
      titleSprite.deleteSprite();
    if (page != 1)
      weatherCharacter.deleteSprite();
    const String heading = page == 1 && weatherPlace[0] ? weatherPlace : headings[page];
    fitText(heading, 12, 9, screenWidth - 76, 4, page == 1 ? peach : lilac);
    if (page == 1 && weatherPostal[0])
      fitText(weatherPostal, 12, 37, 200, 2, muted);
    else
      tft.drawFastHLine(12, 35, screenWidth - 24, panel);
    drawMenuButton();
    if (page == 1) {
      drawWeather();
    } else if (page == 2) {
      drawSettings();
    } else {
      drawArtPlaceholder();
      if (albumDisplayed)
        drawImagefromFile(ALBUM_ART);
      drawTrack();
      drawProgress();
      drawPlayerControl();
    }
    if (menuOpen)
      drawSideMenu();
  }

  void drawMenuButton()
  {
    const int x = screenWidth - 49;
    tft.fillRoundRect(x, 8, 37, 30, 9, panel);
    if (menuOpen) {
      tft.drawLine(x + 13, 18, x + 24, 28, paper);
      tft.drawLine(x + 24, 18, x + 13, 28, paper);
    } else {
      for (int y = 17; y <= 27; y += 5)
        tft.drawFastHLine(x + 11, y, 15, paper);
    }
  }

  void drawSideMenu()
  {
    const int x = screenWidth - 132;
    tft.fillRoundRect(x, 46, 124, 140, 10, panel);
    const char *names[] = {"Music", "Weather", "Settings"};
    for (int tab = 0; tab < 3; ++tab) {
      const int y = 49 + tab * 44;
      const uint16_t color = tab == page ? peach : paper;
      if (tab == 0) {
        tft.drawLine(x + 21, y + 14, x + 21, y + 24, color);
        tft.drawLine(x + 21, y + 14, x + 26, y + 16, color);
        tft.fillCircle(x + 18, y + 24, 3, color);
      } else if (tab == 1) {
        tft.drawCircle(x + 20, y + 21, 5, color);
        tft.drawFastHLine(x + 10, y + 21, 3, color);
        tft.drawFastHLine(x + 27, y + 21, 3, color);
      } else {
        for (int line = 16; line <= 26; line += 5) {
          tft.drawFastHLine(x + 12, y + line, 17, color);
          tft.fillCircle(x + (line == 21 ? 25 : 17), y + line, 2, color);
        }
      }
      tft.setTextColor(color, panel);
      tft.drawString(names[tab], x + 37, y + 12, 2);
    }
  }

  void updateAutoPage()
  {
    if (!autoPage || page == 2 || menuOpen || controlsVisible ||
        (!playbackObserved && millis() - readyAt < 8000))
      return;
    if (manualPage && millis() - manualPageAt < 25000)
      return;
    manualPage = false;
    double latitude, longitude;
    const int destination = musicPlaying ? 0 : weatherCoordinates(latitude, longitude) ? 1 : 0;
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
    const char *labels[] = {"Background", "Temperature", "Auto switch"};
    const char *values[] = {themes[themeIndex], weatherUnits[0] == 'F' ? "Fahrenheit" : "Celsius",
      autoPage ? "On" : "Off"};
    for (int row = 0; row < 3; ++row) {
      const int y = 57 + row * 45;
      tft.fillRoundRect(11, y, screenWidth - 22, 32, 6, panel);
      tft.setTextColor(paper, panel);
      tft.drawString(labels[row], 21, y + 7, 2);
      tft.setTextColor(lilac, panel);
      tft.drawRightString(values[row], screenWidth - 25, y + 7, 2);
    }
  }

  void changeSetting(int row)
  {
    if (row < 0 || row > 2)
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
      drawTitle(true);
      fitText(trackArtist, 173, 79, 140, 2, lilac);
      fitText(trackAlbum, 173, 101, 140, 2, muted);
    }
    if (menuOpen)
      drawSideMenu();
  }

  void drawTitle(bool force)
  {
    if (trackTitle.isEmpty() || menuOpen)
      return;
    const int width = screenWidth - 180;
    const int titleWidth = tft.textWidth(trackTitle, 4);
    const unsigned long elapsed = millis() - titleSince;
    const int offset = titleWidth <= width || elapsed < 1500
      ? 0 : ((elapsed - 1500) / 37) % (titleWidth + 28);
    if (!force && offset == titleOffset)
      return;
    titleOffset = offset;
    if (!titleSprite.created() && !titleSprite.createSprite(width, 27)) {
      if (force)
        fitText(trackTitle, 173, 47, width, 4, paper);
      return;
    }
    titleSprite.fillSprite(ink);
    titleSprite.setTextColor(paper, ink);
    titleSprite.drawString(trackTitle, -offset, 0, 4);
    if (titleWidth + 28 - offset < width)
      titleSprite.drawString(trackTitle, titleWidth + 28 - offset, 0, 4);
    titleSprite.pushSprite(173, 47);
  }

  void drawPlayerControl()
  {
    if (menuOpen)
      return;
    tft.fillRect(173, 152, 139, 68, ink);
    if (!controlsVisible || trackTitle.isEmpty())
      return;
    tft.fillCircle(239, 181, 24, lilac);
    if (musicPlaying) {
      tft.fillRoundRect(231, 170, 5, 22, 2, ink);
      tft.fillRoundRect(242, 170, 5, 22, 2, ink);
    } else {
      tft.fillTriangle(232, 169, 232, 193, 250, 181, ink);
    }
  }

  void animate()
  {
    const unsigned long now = millis();
    if (menuOpen)
      return;
    if (page == 0) {
      if (controlsVisible && now - controlsSince >= 6000) {
        controlsVisible = false;
        drawPlayerControl();
      }
      if (now - titleFrameAt >= 38) {
        titleFrameAt = now;
        drawTitle(false);
      }
      if (musicPlaying && !controlsVisible && now - musicFrameAt >= 110)
        drawMusicMotion(now);
    } else if (page == 1 && weather.valid && now - weatherFrameAt >= 150) {
      drawWeatherCharacter();
    }
  }

  unsigned long musicFrameAt = 0;

  void drawMusicMotion(unsigned long now)
  {
    musicFrameAt = now;
    const int phase = (now / 110) % 12;
    tft.fillRect(208, 166, 62, 45, ink);
    for (int i = 0; i < 7; ++i) {
      const int wave = (phase + i * 3) % 12;
      const int height = 5 + 4 * min(wave, 12 - wave);
      tft.fillRoundRect(210 + i * 8, 192 - height / 2, 4, height, 2, i % 2 ? peach : lilac);
    }
  }

  void drawProgress()
  {
    if (menuOpen)
      return;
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
      if (page == 1 && !menuOpen)
        drawWeather();
    }
    double latitude, longitude;
    if (page != 1 || menuOpen || weatherBusy || !weatherCoordinates(latitude, longitude) ||
        (weatherDue && (int32_t)(millis() - weatherDue) < 0))
      return;
    weatherBusy = xTaskCreate(fetchDeskWeather, "forecast", 12288, weatherQueue, 1, nullptr) == pdPASS;
    if (!weatherBusy) {
      weatherStale = true;
      weatherDue = millis() + 60000UL;
    }
    drawWeather();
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
    tft.fillRect(0, 55, screenWidth, screenHeight - 55, ink);
    double latitude, longitude;
    if (!weather.valid) {
      const bool configured = weatherCoordinates(latitude, longitude);
      fitText(!configured ? "Set your location" : weatherStale ? "Forecast unavailable" : "Getting forecast",
        12, 68, 296, 4, paper);
      fitText(!configured ? "Enter coordinates in Wi-Fi setup" :
        weatherStale ? "Retrying in a minute" : "Open-Meteo", 12, 100, 296, 2, muted);
      return;
    }
    fitText(formatTemperature(weather.temperature), 12, 57, 150, 6, peach);
    fitText(weatherDescription(), 148, 63, 87, 2, paper);
    fitText("Feels " + formatTemperature(weather.feelsLike), 148, 88, 91, 2, muted);
    tft.drawFastHLine(12, 131, screenWidth - 24, panel);
    const char *phase = weather.nextPeriod == 18 ? "Tonight" :
      weather.nextPeriod == 12 ? "This afternoon" : "Morning";
    fitText(phase, 12, 144, 150, 2, paper);
    fitText(weather.nextValid ? formatTemperature(weather.nextTemperature) : "--", 12, 167, 130, 4, peach);
    fitText("Precip. peak", 165, 144, 135, 2, muted);
    fitText(weather.nextChance < 0 ? "--" : String(weather.nextChance) + "%", 165, 167, 135, 4, lilac);
    fitText(weatherStale ? "Last forecast" : "Open-Meteo", 12, 214, 156, 1, muted);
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
    if (menuOpen || (!weatherCharacter.created() && !weatherCharacter.createSprite(70, 66)))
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
      if (!snow) {
        const int ripple = 2 + weatherFrame % 4;
        weatherCharacter.drawEllipse(34, 61, ripple + 3, 2, lilac);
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
      const int star = weatherFrame % 8;
      weatherCharacter.drawFastHLine(54, 12, star < 4 ? 5 : 2, peach);
      weatherCharacter.drawFastVLine(56, 10, star < 4 ? 5 : 2, peach);
      weatherCharacter.drawPixel(13, 16 + star / 3, lilac);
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
    weatherCharacter.pushSprite(screenWidth - 77, 55);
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
