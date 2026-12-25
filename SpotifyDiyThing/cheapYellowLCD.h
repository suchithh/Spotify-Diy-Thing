#include "spotifyDisplay.h"

#include "touchScreen.h"

#include <TFT_eSPI.h>
// A library for checking if the reset button has been pressed twice
// Can be used to enable config mode
// Can be installed from the library manager (Search for "ESP_DoubleResetDetector")
// https://github.com/khoih-prog/ESP_DoubleResetDetector

#include <JPEGDEC.h>
#include "dashboardArt.h"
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

static int artRight;
static int artBottom;

// This next function will be called during decoding of the jpeg file to
// render each block to the Matrix.  If you use a different display
// you will need to adapt this function to suit.
int JPEGDraw(JPEGDRAW *pDraw)
{
  // Stop further decoding as image is running off bottom of screen
  if (pDraw->y >= artBottom)
    return 0;
  const int width = min(pDraw->iWidth, artRight - pDraw->x);
  const int height = min(pDraw->iHeight, artBottom - pDraw->y);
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
    artJob.result = xQueueCreate(1, sizeof(bool));
    Preferences displayPrefs;
    if (displayPrefs.begin("dashboard", false)) {
      themeIndex = displayPrefs.getUChar("theme", 0) % 3;
      displayPrefs.getString("place", weatherPlace, sizeof(weatherPlace));
      displayPrefs.getString("postal", weatherPostal, sizeof(weatherPostal));
      if (displayPrefs.isKey("game"))
        displayPrefs.remove("game");
      displayPrefs.end();
    }
    applyTheme();
    drawPage();
  }

  void showPlaybackStatus(int status) override
  {
    const bool wasVisible = miniVisible();
    playbackStatus = status;
    musicPlaying = false;
    trackTitle = "";
    _albumArtUrl[0] = '\0';
    progressMs = durationMs = 0;
    if (page == Player || (page == Home && wasVisible))
      drawPage();
  }

  void updatePlaybackState(bool playing) override
  {
    if (musicPlaying == playing)
      return;
    const bool wasVisible = miniVisible();
    musicPlaying = playing;
    if (page == Home && wasVisible != miniVisible())
      drawPage();
    else if (page == Player)
      drawTransport();
  }

  void displayTrackProgress(long progress, long duration)
  {
    if (duration <= 0)
      return;
    progressMs = constrain(progress, 0L, duration);
    durationMs = duration;
    if (page == Player || (page == Home && miniVisible()))
      drawProgress();
  }

  void printCurrentlyPlayingToScreen(CurrentlyPlaying current)
  {
    const bool wasVisible = miniVisible();
    trackTitle = current.trackName ? current.trackName : "Unknown track";
    trackArtist = current.numArtists > 0 && current.artists[0].artistName ? current.artists[0].artistName : "";
    trackAlbum = current.albumName ? current.albumName : "";
    resetTitle();
    if (page == Player)
      drawTrack();
    else if (page == Home && miniVisible()) {
      if (wasVisible)
        drawMiniPlayer(false);
      else
        drawPage();
    }
  }

  bool allowsPlaybackRequests() override
  {
    return !weatherBusy && !artBusy;
  }

  void checkForInput()
  {
    if (!weatherBusy) {
      const SerialSetting setting = readSerialSetting();
      if (setting == SerialSetting::Location) {
        weather = {};
        weatherStale = false;
        weatherDue = 0;
      }
      if (setting != SerialSetting::None && page == Home)
        drawPage();
    }
    collectArt();
    if (pendingAction != Idle && allowsPlaybackRequests())
      runTransport();
    if (millis() < requestDueTime)
      startArt();
    updateWeather();
    animate();

    if (ts.touched()) {
      if (!touchHeld) {
        touchHeld = true;
        const CYD28_TS_Point point = ts.getPointScaled();
        handleTap(point.x, point.y);
      }
    } else {
      touchHeld = false;
    }
  }

  void clearImage() override
  {
    if (page == Player || (page == Home && miniVisible()))
      drawCover();
  }

  boolean processImageInfo(CurrentlyPlaying current) override
  {
    const char *best = nullptr;
    int largestSmall = 0;
    int smallestLarge = INT_MAX;
    for (int i = 0; i < min(current.numImages, SPOTIFY_NUM_ALBUM_IMAGES); ++i) {
      const SpotifyImage &image = current.albumImages[i];
      if (!image.url || strncmp(image.url, "https://i.scdn.co/", 18) != 0 ||
          strlen(image.url) >= sizeof(_albumArtUrl) || image.width <= 0)
        continue;
      if (image.width >= 128 && image.width < smallestLarge) {
        smallestLarge = image.width;
        best = image.url;
      } else if (smallestLarge == INT_MAX && image.width > largestSmall) {
        largestSmall = image.width;
        best = image.url;
      }
    }
    if (best && !isSameAlbum(best)) {
      setAlbumArtUrl(best);
      lastArtAttempt = 0;
      clearImage();
    } else if (!best && _albumArtUrl[0]) {
      _albumArtUrl[0] = '\0';
      clearImage();
    }
    // The CYD worker owns the download. Other displays keep their existing path.
    return false;
  }

  int displayImage() override
  {
    if (page == Player || (page == Home && miniVisible()))
      drawCover();
    return 1;
  }

  void markDisplayAsTagRead() override
  {
    if (page == Player)
      tft.drawRect(11, 48, 150, 150, lilac);
  }

  void markDisplayAsTagWritten() override
  {
    if (page == Player)
      tft.drawRect(11, 48, 150, 150, peach);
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

  enum Page { Home, Player, Settings };
  enum Transport { Idle, Previous, Toggle, Next };
  enum Icon { BackIcon, SettingsIcon, ExpandIcon, PreviousIcon, PlayIcon, PauseIcon, NextIcon };

  static constexpr int miniTop = 154;
  static constexpr int miniButtonY = 207;
  static constexpr int fullButtonY = 169;
  static constexpr int titleOverhang = 32;
  Page page = Home;
  Page returnPage = Home;
  Transport pendingAction = Idle;
  uint8_t themeIndex = 0;
  bool musicPlaying = false;
  bool touchHeld = false;
  int playbackStatus = 0;
  long progressMs = 0;
  long durationMs = 0;
  String trackTitle, trackArtist, trackAlbum;

  TFT_eSprite titleSprite{&tft};
  unsigned long titleSince = 0;
  unsigned long titleFrameAt = 0;
  int titleOffset = -1;
  unsigned long transportErrorAt = 0;

  DashboardArtRequest artJob{};
  bool artBusy = false;
  unsigned long lastArtAttempt = 0;
  char cachedArtUrl[sizeof(_albumArtUrl)]{};

  TFT_eSprite weatherCharacter{&tft};
  unsigned long weatherFrameAt = 0;
  uint16_t weatherFrame = 0;
  unsigned long playbackFrameAt = 0;
  DeskWeather weather{};
  QueueHandle_t weatherQueue = nullptr;
  bool weatherBusy = false;
  bool weatherStale = false;
  unsigned long weatherDue = 0;

  bool miniVisible() const
  {
    return musicPlaying && !trackTitle.isEmpty();
  }

  void resetTitle()
  {
    titleSince = millis();
    titleOffset = -1;
  }

  void fitText(const String &value, int x, int y, int width, int font, uint16_t color, uint16_t background = 0xFFFF)
  {
    String fitted = value;
    if (tft.textWidth(fitted, font) > width) {
      while (fitted.length() && tft.textWidth(fitted + "...", font) > width)
        fitted.remove(fitted.length() - 1);
      fitted += "...";
    }
    tft.setTextColor(color, background == 0xFFFF ? ink : background);
    tft.drawString(fitted, x, y, font);
  }

  void drawPage()
  {
    tft.fillScreen(ink);
    titleSprite.deleteSprite();
    if (page != Home)
      weatherCharacter.deleteSprite();
    resetTitle();

    if (page == Home) {
      fitText(weatherPlace[0] ? weatherPlace : "Weather", 12, 10, screenWidth - 66, 4, peach);
      if (weatherPostal[0])
        fitText(weatherPostal, 13, 38, 160, 2, muted);
      drawWeather();
      if (miniVisible())
        drawMiniPlayer(true);
    } else {
      drawIconButton(28, 24, BackIcon, true);
      fitText(page == Player ? "Now playing" : "Settings", 54, 10, screenWidth - 110, 4, lilac);
      if (page == Settings)
        drawSettings();
      else {
        drawCover();
        drawTrack();
        drawProgress();
        drawTransport();
      }
    }
    drawIconButton(screenWidth - 28, 24, SettingsIcon, true, page == Settings);
  }

  void setPage(Page destination)
  {
    if (destination == page)
      return;
    page = destination;
    drawPage();
  }

  void handleTap(int x, int y)
  {
    if (x >= screenWidth - 54 && y < 46) {
      if (page == Settings)
        setPage(returnPage);
      else {
        returnPage = page;
        setPage(Settings);
      }
      return;
    }
    if (page != Home && x <= 53 && y < 46) {
      setPage(page == Settings ? returnPage : Home);
      return;
    }
    if (page == Settings) {
      if (y >= 62)
        changeSetting((y - 62) / 53);
      return;
    }
    if (page == Home && miniVisible()) {
      if ((x >= 260 && y >= miniTop && y < 186) || (x < 122 && y >= miniTop && y < 230)) {
        setPage(Player);
      } else if (x >= 134 && x < 299 && y >= 187 && y < 230) {
        queueTransport(x < 191 ? Previous : x < 243 ? Toggle : Next);
      }
    } else if (page == Player && x >= 168 && x < screenWidth && y >= 146 && y < 193) {
      queueTransport(x < 220 ? Previous : x < 267 ? Toggle : Next);
    }
  }

  void drawIconButton(int x, int y, Icon icon, bool enabled, bool active = false)
  {
    const uint16_t surface = active ? lilac : panel;
    const uint16_t color = active ? ink : enabled ? paper : muted;
    tft.fillRoundRect(x - 18, y - 16, 36, 32, 8, surface);
    switch (icon) {
    case BackIcon:
      tft.drawLine(x - 7, y, x, y - 6, color);
      tft.drawLine(x - 7, y, x, y + 6, color);
      tft.drawFastHLine(x - 7, y, 16, color);
      break;
    case SettingsIcon:
      drawGear(x, y, color, surface);
      break;
    case ExpandIcon:
      tft.drawLine(x - 7, y + 2, x, y - 5, color);
      tft.drawLine(x, y - 5, x + 7, y + 2, color);
      break;
    case PreviousIcon:
      tft.fillTriangle(x - 5, y, x + 7, y - 7, x + 7, y + 7, color);
      tft.fillRect(x - 8, y - 7, 2, 15, color);
      break;
    case PlayIcon:
      tft.fillTriangle(x - 5, y - 8, x - 5, y + 8, x + 8, y, color);
      break;
    case PauseIcon:
      tft.fillRoundRect(x - 6, y - 8, 4, 16, 1, color);
      tft.fillRoundRect(x + 2, y - 8, 4, 16, 1, color);
      break;
    case NextIcon:
      tft.fillTriangle(x + 5, y, x - 7, y - 7, x - 7, y + 7, color);
      tft.fillRect(x + 6, y - 7, 2, 15, color);
      break;
    }
  }

  void drawGear(int x, int y, uint16_t color, uint16_t surface)
  {
    tft.fillCircle(x, y, 8, color);
    tft.fillRect(x - 2, y - 11, 5, 23, color);
    tft.fillRect(x - 11, y - 2, 23, 5, color);
    for (int dx = -7; dx <= 7; dx += 14)
      for (int dy = -7; dy <= 7; dy += 14)
        tft.fillCircle(x + dx, y + dy, 2, color);
    tft.fillCircle(x, y, 4, surface);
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
    const char *labels[] = {"Background", "Temperature"};
    const char *values[] = {themes[themeIndex], weatherUnits[0] == 'F' ? "Fahrenheit" : "Celsius"};
    for (int row = 0; row < 2; ++row) {
      const int y = 62 + row * 53;
      tft.fillRoundRect(12, y, screenWidth - 24, 42, 8, panel);
      tft.setTextColor(paper, panel);
      tft.drawString(labels[row], 23, y + 12, 2);
      tft.setTextColor(lilac, panel);
      tft.drawRightString(values[row], screenWidth - 25, y + 12, 2);
    }
  }

  void changeSetting(int row)
  {
    if (row < 0 || row > 1)
      return;
    Preferences prefs;
    if (!prefs.begin("dashboard", false))
      return;
    if (row == 0) {
      themeIndex = (themeIndex + 1) % 3;
      prefs.putUChar("theme", themeIndex);
      applyTheme();
    } else {
      weatherUnits[0] = weatherUnits[0] == 'F' ? 'C' : 'F';
      prefs.putString("units", weatherUnits);
    }
    prefs.end();
    drawPage();
  }

  void drawMiniPlayer(bool full)
  {
    if (full) {
      tft.fillRoundRect(10, miniTop, screenWidth - 20, 77, 10, panel);
      drawCover();
      drawIconButton(screenWidth - 32, miniTop + 17, ExpandIcon, true);
    }
    tft.fillRect(62, 160, 200, 40, panel);
    drawTitle(true);
    fitText(trackArtist, 63, 180, 193, 2, lilac, panel);
    drawTransport();
    drawProgress();
  }

  void drawCover()
  {
    const bool mini = page == Home;
    const int x = mini ? 17 : 11;
    const int y = mini ? 161 : 48;
    const int size = mini ? 40 : 150;
    tft.fillRoundRect(x, y, size, size, mini ? 5 : 8, mini ? ink : panel);
    const int centerX = x + size / 2;
    const int centerY = y + size / 2;
    tft.drawCircle(centerX, centerY, size / 4, muted);
    if (!mini)
      tft.drawCircle(centerX, centerY, size / 5, muted);
    tft.fillCircle(centerX, centerY, mini ? 2 : 4, lilac);
    if (_albumArtUrl[0] && strcmp(cachedArtUrl, _albumArtUrl) == 0)
      drawImagefromFile(x, y, size);
  }

  void drawTrack()
  {
    tft.fillRect(170, 48, 145, 83, ink);
    if (trackTitle.isEmpty()) {
      const char *message = playbackStatus == 204 ? "Nothing playing" :
        playbackStatus == 401 ? "Sign-in failed" : playbackStatus == 403 ? "Access denied" : "Waiting for Spotify";
      fitText(message, 173, 52, 140, 2, paper);
    } else {
      drawTitle(true);
      fitText(trackArtist, 173, 82, 140, 2, lilac);
      fitText(trackAlbum, 173, 103, 140, 2, muted);
    }
    drawTransport();
  }

  void drawTitle(bool force)
  {
    if (trackTitle.isEmpty())
      return;
    const bool mini = page == Home;
    const int x = mini ? 63 : 173;
    const int y = mini ? 163 : 51;
    const int width = mini ? 195 : 136;
    const int height = mini ? 16 : 27;
    const int font = mini ? 2 : 4;
    const uint16_t surface = mini ? panel : ink;
    const int textWidth = tft.textWidth(trackTitle, font);
    if (textWidth <= width) {
      if (force)
        fitText(trackTitle, x, y, width, font, paper, surface);
      return;
    }
    const unsigned long elapsed = millis() - titleSince;
    const int offset = elapsed < 1400 ? 0 : ((elapsed - 1400) / 34) % (textWidth + 28);
    if (!force && offset == titleOffset)
      return;
    titleOffset = offset;
    if (!titleSprite.created() && !titleSprite.createSprite(width + titleOverhang, height)) {
      if (force)
        fitText(trackTitle, x, y, width, font, paper, surface);
      return;
    }

    // Draw a visible suffix at a nonnegative coordinate, then crop at the
    // exact pixel offset. This avoids the library's negative-text clipping.
    int start = 0;
    int advanced = 0;
    while (start < (int)trackTitle.length()) {
      int next = start + 1;
      while (next < (int)trackTitle.length() && (trackTitle[next] & 0xC0) == 0x80)
        ++next;
      const int glyphWidth = tft.textWidth(trackTitle.substring(start, next), font);
      if (advanced + glyphWidth > offset && glyphWidth > 0)
        break;
      advanced += glyphWidth;
      start = next;
    }
    const int crop = constrain(offset - advanced, 0, titleOverhang - 1);
    titleSprite.fillSprite(surface);
    titleSprite.setTextColor(paper, surface);
    titleSprite.drawString(trackTitle.substring(start), 0, 0, font);
    const int wrap = textWidth + 28 - advanced;
    if (wrap < width + titleOverhang)
      titleSprite.drawString(trackTitle, wrap, 0, font);
    titleSprite.pushSprite(x, y, crop, 0, width, height);
  }

  void drawTransport()
  {
    if (page == Settings || (page == Home && !miniVisible()))
      return;
    const bool mini = page == Home;
    const bool enabled = !trackTitle.isEmpty();
    const int y = mini ? miniButtonY : fullButtonY;
    const int center = mini ? 217 : 244;
    const int step = mini ? 53 : 47;
    drawIconButton(center - step, y, PreviousIcon, enabled, pendingAction == Previous);
    drawIconButton(center, y, musicPlaying ? PauseIcon : PlayIcon, enabled, pendingAction == Toggle);
    drawIconButton(center + step, y, NextIcon, enabled, pendingAction == Next);
  }

  void queueTransport(Transport action)
  {
    if (trackTitle.isEmpty())
      return;
    pendingAction = action;
    drawTransport();
    if (allowsPlaybackRequests())
      runTransport();
  }

  void runTransport()
  {
    const Transport action = pendingAction;
    pendingAction = Idle;
    bool ok = false;
    if (action == Previous)
      ok = spotify_display->previousTrack();
    else if (action == Next)
      ok = spotify_display->nextTrack();
    else if (action == Toggle) {
      ok = musicPlaying ? spotify_display->pause() : spotify_display->play();
      if (ok)
        updatePlaybackState(!musicPlaying);
    }
    requestDueTime = 0;
    drawTransport();
    if (!ok && page != Settings) {
      transportErrorAt = millis();
      const bool mini = page == Home;
      fitText("Couldn't control Spotify", mini ? 18 : 173, mini ? 209 : 203,
        mini ? 123 : 138, 1, peach, mini ? panel : ink);
    }
  }

  void animate()
  {
    const unsigned long now = millis();
    if (page == Home) {
      if (weather.valid && now - weatherFrameAt >= 120)
        drawWeatherCharacter();
      if (miniVisible() && !transportErrorAt && now - playbackFrameAt >= 110)
        drawPlaybackPulse(now);
    }
    if ((page == Player || (page == Home && miniVisible())) && now - titleFrameAt >= 40) {
      titleFrameAt = now;
      drawTitle(false);
    }
    if (transportErrorAt && now - transportErrorAt >= 2200) {
      transportErrorAt = 0;
      if (page == Player)
        tft.fillRect(173, 202, 138, 10, ink);
      else if (page == Home && miniVisible())
        tft.fillRect(18, 208, 123, 10, panel);
    }
  }

  void drawPlaybackPulse(unsigned long now)
  {
    playbackFrameAt = now;
    tft.fillRect(64, 204, 47, 16, panel);
    for (int bar = 0; bar < 6; ++bar) {
      const int phase = (now / 110 + bar * 3) % 12;
      const int height = 3 + min(phase, 12 - phase) * 2;
      tft.fillRoundRect(65 + bar * 7, 219 - height, 4, height, 2, bar % 2 ? peach : lilac);
    }
  }

  String timeLabel(long milliseconds)
  {
    const long seconds = milliseconds / 1000;
    char label[16];
    snprintf(label, sizeof(label), "%ld:%02ld", seconds / 60, seconds % 60);
    return label;
  }

  void drawProgress()
  {
    const bool mini = page == Home;
    const int x = mini ? 18 : 173;
    const int y = mini ? 225 : 129;
    const int width = mini ? screenWidth - 36 : 135;
    const uint16_t base = mini ? ink : panel;
    tft.fillRoundRect(x, y, width, 4, 2, base);
    if (durationMs > 0) {
      const int fill = (int)(width * (float)progressMs / durationMs);
      if (fill > 0)
        tft.fillRoundRect(x, y, fill, 4, min(fill / 2, 2), lilac);
      if (!mini) {
        tft.fillRect(173, 137, 139, 12, ink);
        fitText(timeLabel(progressMs), 173, 138, 61, 1, muted);
        tft.setTextColor(muted, ink);
        tft.drawRightString(timeLabel(durationMs), 308, 138, 1);
      }
    }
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
      if (page == Home)
        drawWeather();
    }
    double latitude, longitude;
    if (page != Home || weatherBusy || artBusy || pendingAction != Idle || millis() >= requestDueTime ||
        !weatherCoordinates(latitude, longitude) ||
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
    const bool compact = miniVisible();
    const int bottom = compact ? miniTop - 4 : screenHeight;
    tft.fillRect(0, 54, screenWidth, bottom - 54, ink);
    double latitude, longitude;
    if (!weather.valid) {
      const bool configured = weatherCoordinates(latitude, longitude);
      fitText(!configured ? "Set your location" : weatherStale ? "Forecast unavailable" : "Getting forecast",
        12, 65, 296, 4, paper);
      fitText(!configured ? "Enter coordinates in Wi-Fi setup" :
        weatherStale ? "Retrying in a minute" : "Open-Meteo", 12, 99, 296, 2, muted);
      return;
    }
    fitText(formatTemperature(weather.temperature), 12, 54, 135, 6, peach);
    fitText(weatherDescription(), 146, 57, 87, 2, paper);
    fitText("Feels " + formatTemperature(weather.feelsLike), 146, 79, 91, 2, muted);
    const int forecastY = compact ? 113 : 133;
    tft.drawFastHLine(12, forecastY - 6, 218, panel);
    const char *phase = weather.nextPeriod == 18 ? "Tonight" :
      weather.nextPeriod == 12 ? "This afternoon" : "Morning";
    fitText(phase, 12, forecastY, 123, 2, paper);
    fitText(weather.nextValid ? formatTemperature(weather.nextTemperature) : "--", 12,
      forecastY + 18, 113, compact ? 2 : 4, peach);
    fitText("Precip. peak", 146, forecastY, 90, 2, muted);
    fitText(weather.nextChance < 0 ? "--" : String(weather.nextChance) + "%", 146,
      forecastY + 18, 90, compact ? 2 : 4, lilac);
    if (!compact)
      fitText(weatherStale ? "Last forecast" : "Open-Meteo", 12, 211, 156, 1, muted);
    else if (weatherStale)
      fitText("Last forecast", 244, 131, 72, 1, muted);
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
    const bool fog = weather.code == 45 || weather.code == 48;
    const bool storm = weather.code >= 95;
    const int driftPhase = weatherFrame % 24;
    const int drift = min(driftPhase, 24 - driftPhase) / 3 - 2;
    const int center = !sun && !moon ? 35 + drift : 35;
    uint16_t face = sun ? 0xFE6F : moon ? lilac : paper;
    if (wet) {
      for (int i = 0; i < 6; ++i) {
        const int fall = (weatherFrame * (snow ? 1 : 4) + i * 5) % 24;
        const int sway = (weatherFrame + i * 4) % 10;
        const int x = 10 + i * 10 + (snow ? min(sway, 10 - sway) : -fall / 5);
        const int y = 37 + fall;
        if (snow) {
          weatherCharacter.drawFastHLine(x - 1, y, 3, lilac);
          weatherCharacter.drawFastVLine(x, y - 1, 3, lilac);
        } else {
          weatherCharacter.drawLine(x, y, x - 3, y + 4, i % 2 ? lilac : muted);
        }
      }
      if (!snow) {
        const int ripple = 3 + weatherFrame % 6;
        weatherCharacter.drawEllipse(21, 62, ripple, 2, muted);
        weatherCharacter.drawEllipse(47, 61, 11 - ripple, 2, lilac);
      }
    }
    if (sun) {
      const int ray = weatherFrame % 3;
      weatherCharacter.drawFastVLine(35, 3 + ray, 6, peach);
      weatherCharacter.drawFastVLine(35, 49 - ray, 6, peach);
      weatherCharacter.drawFastHLine(7 + ray, 29, 6, peach);
      weatherCharacter.drawFastHLine(57 - ray, 29, 6, peach);
      weatherCharacter.fillCircle(35, 29, 16, face);
      const int bird = 3 + (weatherFrame / 2) % 17;
      weatherCharacter.drawLine(bird, 13, bird + 3, 16, muted);
      weatherCharacter.drawLine(bird + 3, 16, bird + 6, 13, muted);
      weatherCharacter.drawLine(bird + 9, 8, bird + 11, 10, peach);
      weatherCharacter.drawLine(bird + 11, 10, bird + 13, 8, peach);
    } else if (moon) {
      weatherCharacter.fillCircle(35, 29, 17, face);
      weatherCharacter.fillCircle(44, 22, 13, ink);
      const int star = weatherFrame % 8;
      weatherCharacter.drawFastHLine(54, 12, star < 4 ? 5 : 2, peach);
      weatherCharacter.drawFastVLine(56, 10, star < 4 ? 5 : 2, peach);
      weatherCharacter.drawPixel(13, 16 + star / 3, lilac);
      weatherCharacter.fillCircle(16, 48, star < 4 ? 1 : 2, muted);
      weatherCharacter.drawPixel(53, 46 - star / 2, paper);
    } else {
      weatherCharacter.fillRoundRect(4 - drift, 14, 18, 4, 2, muted);
      weatherCharacter.fillRoundRect(48 - drift, 11, 17, 4, 2, muted);
      weatherCharacter.fillCircle(center - 12, 29, 10, face);
      weatherCharacter.fillCircle(center + 1, 24, 14, face);
      weatherCharacter.fillCircle(center + 13, 31, 9, face);
      weatherCharacter.fillRoundRect(center - 19, 28, 39, 13, 5, face);
    }
    if (fog) {
      for (int i = 0; i < 3; ++i)
        weatherCharacter.fillRoundRect(9 + i * 5 + (i % 2 ? -drift : drift),
          47 + i * 5, 31 - i * 4, 2, 1, muted);
    }
    if (storm && weatherFrame % 32 < 5) {
      weatherCharacter.fillTriangle(44, 40, 52, 40, 45, 50, peach);
      weatherCharacter.fillTriangle(42, 49, 50, 49, 40, 59, peach);
    }
    const int eye = weatherFrame % 17 == 0 ? 1 : 3;
    weatherCharacter.drawFastVLine(center - 7, 29, eye, ink);
    weatherCharacter.drawFastVLine(center + 3, 29, eye, ink);
    weatherCharacter.drawFastHLine(center - 3, 34, 3, ink);
    weatherCharacter.fillCircle(center - 11, 34, 2, 0xF4B6);
    weatherCharacter.fillCircle(center + 7, 34, 2, 0xF4B6);
    weatherCharacter.pushSprite(screenWidth - 77, miniVisible() ? 55 : 68);
  }

  void startArt()
  {
    if (!artJob.result || artBusy || weatherBusy || pendingAction != Idle ||
        (page != Player && !miniVisible()) || !_albumArtUrl[0] ||
        strcmp(cachedArtUrl, _albumArtUrl) == 0 ||
        (lastArtAttempt && millis() - lastArtAttempt < 30000))
      return;
    lastArtAttempt = millis();
    strlcpy(artJob.url, _albumArtUrl, sizeof(artJob.url));
    artBusy = xTaskCreate(fetchDashboardArt, "album", 10240, &artJob, 1, nullptr) == pdPASS;
  }

  void collectArt()
  {
    bool downloaded;
    if (!artJob.result || xQueueReceive(artJob.result, &downloaded, 0) != pdTRUE)
      return;
    artBusy = false;
    if (downloaded && strcmp(artJob.url, _albumArtUrl) == 0) {
      SPIFFS.remove(albumPath);
      cachedArtUrl[0] = '\0';
      if (SPIFFS.rename(pendingAlbumPath, albumPath))
        strlcpy(cachedArtUrl, artJob.url, sizeof(cachedArtUrl));
      if (page == Player || (page == Home && miniVisible()))
        drawCover();
    } else {
      SPIFFS.remove(pendingAlbumPath);
    }
  }

  int drawImagefromFile(int x, int y, int size)
  {
    if (!jpeg.open(albumPath, myOpen, myClose, myRead, mySeek, JPEGDraw))
      return 0;
    jpeg.setPixelType(1);
    const int source = max(jpeg.getWidth(), jpeg.getHeight());
    const int divisor = source > size * 4 ? 8 : source > size * 2 ? 4 : source > size ? 2 : 1;
    const int flags = divisor == 8 ? JPEG_SCALE_EIGHTH :
      divisor == 4 ? JPEG_SCALE_QUARTER : divisor == 2 ? JPEG_SCALE_HALF : 0;
    artRight = x + size;
    artBottom = y + size;
    const int left = x + max(0, (size - jpeg.getWidth() / divisor) / 2);
    const int top = y + max(0, (size - jpeg.getHeight() / divisor) / 2);
    const int result = jpeg.decode(left, top, flags);
    jpeg.close();
    return result;
  }
};
