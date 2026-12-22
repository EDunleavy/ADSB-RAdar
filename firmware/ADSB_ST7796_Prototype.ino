#include <WiFi.h>
#include <WiFiManager.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <Update.h>
#include <ArduinoJson.h>
#include <Arduino_GFX_Library.h>
#include <Preferences.h>
#include <math.h>
#include <time.h>
#include "mbedtls/md.h"

#define BLACK     0x0000
#define WHITE     0xFFFF
#define RED       0xF800
#define GREEN     0x07E0
#define BLUE      0x001F
#define AIRLINE_BLUE 0x34BF
#define CYAN      0x07FF
#define YELLOW    0xFFE0
#define ORANGE    0xFD20
#define MAGENTA   0xF81F
#define DARKGREEN 0x0320
#define GRAY      0x8410

const char *SETUP_AP_NAME = "ADSB-Radar-Setup";
const char *TIME_ZONE = "CST6CDT,M3.2.0,M11.1.0";
const char *FIRMWARE_VERSION = "2026.12.21.2";
const char *REMOTE_OTA_MANIFEST_URL = "https://raw.githubusercontent.com/EDunleavy/ADSB-RAdar/main/manifest.json";
const bool REMOTE_OTA_ENABLED = true;
const char *REMOTE_OTA_SECRET = "REPLACE_WITH_PRIVATE_OTA_SECRET";
const bool BIRTHDAY_TEST_MODE = false;

struct RadarLocation {
  const char *name;
  double lat;
  double lon;
};

RadarLocation radarLocations[] = {
  {"BNA", 36.1263, -86.6774},
  {"IAH", 29.9902, -95.3368},
  {"SFO", 37.6213, -122.3790},
  {"FCA", 48.3105, -114.2560},
  {"SAT", 29.5337, -98.4698},
  {"DEN", 39.8561, -104.6737},
  {"EWR", 40.6895, -74.1745},
  {"GUM", 13.4839, 144.7973}
};

int locationIndex = 0;
const int LOCATION_COUNT = sizeof(radarLocations) / sizeof(radarLocations[0]);

#define TFT_SCLK 18
#define TFT_MOSI 23
#define TFT_CS   13
#define TFT_DC   16
#define TFT_RST  17
#define TFT_BLK  14
// Display BLK connects to GPIO14 through a 1K resistor.

#define ENCODER_CLK_PIN 26
#define ENCODER_DT_PIN  27
#define ENCODER_SW_PIN  25
// KY-040: + to 3V3, GND to GND, CLK/DT/SW to the pins above.

bool clockReady = false;
bool birthdayActive = false;
bool birthdayDismissed = false;
int birthdayDismissedYear = -1;

Arduino_DataBus *bus = new Arduino_ESP32SPI(
  TFT_DC,
  TFT_CS,
  TFT_SCLK,
  TFT_MOSI,
  GFX_NOT_DEFINED
);

Arduino_GFX *gfx = new Arduino_ST7796(
  bus,
  TFT_RST,
  3,
  false
);

const int SCREEN_W = 480;
const int SCREEN_H = 320;
const int RADAR_PANEL_W = 330;
const int STATUS_PANEL_X = RADAR_PANEL_W;
const int CX = 160;
const int CY = 160;
const int RADAR_R = 145;

const int rangeMilesOptions[] = {5, 25, 50, 100};
const int RANGE_OPTION_COUNT = sizeof(rangeMilesOptions) / sizeof(rangeMilesOptions[0]);
int rangeIndex = 2;

enum AirlineFilter {
  FILTER_ALL,
  FILTER_UNITED,
  FILTER_SOUTHWEST,
  FILTER_AMERICAN
};

AirlineFilter airlineFilter = FILTER_ALL;

enum UpdateChoice {
  UPDATE_CHOICE_NONE,
  UPDATE_CHOICE_DOWNLOAD,
  UPDATE_CHOICE_SKIP
};

enum ScreenMode {
  SCREEN_HOME,
  SCREEN_RADAR,
  SCREEN_SETTINGS
};

enum HomeRow {
  HOME_AIRPORT,
  HOME_RADIUS,
  HOME_AIRLINE,
  HOME_SETTINGS,
  HOME_VIEW_RADAR,
  HOME_ROW_COUNT
};

enum SettingsRow {
  SETTING_BRIGHTNESS,
  SETTING_UNITED_COLOR,
  SETTING_SOUTHWEST_COLOR,
  SETTING_DELTA_COLOR,
  SETTING_AMERICAN_COLOR,
  SETTING_OTHER_COLOR,
  SETTING_REFRESH_RATE,
  SETTING_AIRPORT_MARKERS,
  SETTING_BACK,
  SETTINGS_ROW_COUNT
};

struct ColorOption {
  const char *name;
  uint16_t value;
};

const ColorOption colorOptions[] = {
  {"WHITE", WHITE},
  {"BLUE", AIRLINE_BLUE},
  {"CYAN", CYAN},
  {"GREEN", GREEN},
  {"YELLOW", YELLOW},
  {"ORANGE", ORANGE},
  {"RED", RED},
  {"MAGENTA", MAGENTA}
};

const int COLOR_OPTION_COUNT = sizeof(colorOptions) / sizeof(colorOptions[0]);
const int brightnessOptions[] = {20, 40, 60, 80, 100};
const int BRIGHTNESS_OPTION_COUNT = sizeof(brightnessOptions) / sizeof(brightnessOptions[0]);
const int refreshMinutesOptions[] = {1, 2, 5, 10};
const int REFRESH_OPTION_COUNT = sizeof(refreshMinutesOptions) / sizeof(refreshMinutesOptions[0]);
const int SETTINGS_VISIBLE_ROWS = 6;

ScreenMode screenMode = SCREEN_HOME;
int selectedHomeRow = HOME_AIRPORT;
bool editingHomeValue = false;
int selectedSettingsRow = SETTING_BRIGHTNESS;
int settingsScrollTop = 0;
bool editingSettingsValue = false;
bool radarDrawn = false;

uint8_t brightnessIndex = 4;
uint8_t unitedColorIndex = 1;
uint8_t southwestColorIndex = 5;
uint8_t deltaColorIndex = 6;
uint8_t americanColorIndex = 0;
uint8_t otherColorIndex = 0;
uint8_t refreshRateIndex = 2;
bool showAirportMarkers = true;
Preferences preferences;

unsigned long lastFetchMs = 0;
const unsigned long WEATHER_INTERVAL_MS = 600000;
const unsigned long REMOTE_OTA_INTERVAL_MS = 21600000;
const unsigned long CLOCK_RETRY_INTERVAL_MS = 300000;
unsigned long lastWeatherFetchMs = 0;
unsigned long lastClockRetryMs = 0;
unsigned long lastRemoteOtaCheckMs = 0;
unsigned long rateLimitUntilMs = 0;

enum WeatherIcon {
  WEATHER_UNKNOWN,
  WEATHER_SUN,
  WEATHER_CLOUD,
  WEATHER_RAIN
};

WeatherIcon currentWeatherIcon = WEATHER_UNKNOWN;

struct ButtonState {
  int pin;
  bool lastRaw;
  bool stable;
  unsigned long lastChangeMs;
};

ButtonState encoderButton = {ENCODER_SW_PIN, HIGH, HIGH, 0};
const unsigned long DEBOUNCE_MS = 40;
uint8_t encoderHistory = 0;
int8_t encoderAccumulator = 0;

struct Aircraft {
  char callsign[12];
  double lat;
  double lon;
  double altitudeMeters;
  double speedMs;
  double trackDeg;
  bool valid;
};

struct LabelBox {
  int x;
  int y;
  int w;
  int h;
};

struct DirtyRect {
  int x;
  int y;
  int w;
  int h;
};

struct Airport {
  const char *code;
  double lat;
  double lon;
};

const Airport airports[] = {
  {"DFW", 32.8998, -97.0403}, {"DAL", 32.8471, -96.8518},
  {"IAH", 29.9902, -95.3368}, {"HOU", 29.6454, -95.2789},
  {"AUS", 30.1975, -97.6664}, {"SAT", 29.5337, -98.4698},
  {"OKC", 35.3931, -97.6007}, {"TUL", 36.1984, -95.8881},
  {"ATL", 33.6407, -84.4277}, {"ORD", 41.9742, -87.9073},
  {"DEN", 39.8561, -104.6737}, {"LAX", 33.9416, -118.4085},
  {"JFK", 40.6413, -73.7781}, {"LGA", 40.7769, -73.8740},
  {"EWR", 40.6895, -74.1745}, {"SFO", 37.6213, -122.3790},
  {"SEA", 47.4502, -122.3088}, {"LAS", 36.0840, -115.1537},
  {"PHX", 33.4342, -112.0116}, {"MIA", 25.7959, -80.2870},
  {"MCO", 28.4312, -81.3081}, {"CLT", 35.2144, -80.9473},
  {"MSP", 44.8848, -93.2223}, {"DTW", 42.2162, -83.3554},
  {"BOS", 42.3656, -71.0096}, {"PHL", 39.8744, -75.2424},
  {"DCA", 38.8512, -77.0402}, {"IAD", 38.9531, -77.4565},
  {"BWI", 39.1774, -76.6684}, {"SLC", 40.7899, -111.9791},
  {"SAN", 32.7338, -117.1933}, {"PDX", 45.5898, -122.5951},
  {"STL", 38.7499, -90.3748}, {"BNA", 36.1263, -86.6774},
  {"RDU", 35.8801, -78.7880}, {"TPA", 27.9755, -82.5332},
  {"FLL", 26.0726, -80.1527}, {"SJC", 37.3639, -121.9289},
  {"OAK", 37.7126, -122.2197}, {"SMF", 38.6951, -121.5908}
};

const int MAX_AIRCRAFT = 30;
Aircraft aircraft[MAX_AIRCRAFT];
LabelBox labelBoxes[MAX_AIRCRAFT];
DirtyRect aircraftDirtyRects[MAX_AIRCRAFT * 2];

int aircraftCount = 0;
int visibleAircraftCount = 0;
int labelBoxCount = 0;
int aircraftDirtyRectCount = 0;
bool statusPanelInitialized = false;

String statusLine = "STARTING";

uint8_t validatedIndex(uint8_t value, int count, uint8_t fallback) {
  return value < count ? value : fallback;
}

void loadSettings() {
  preferences.begin("adsbradar", true);
  brightnessIndex = validatedIndex(preferences.getUChar("bright", 4), BRIGHTNESS_OPTION_COUNT, 4);
  unitedColorIndex = validatedIndex(preferences.getUChar("ualColor", 1), COLOR_OPTION_COUNT, 1);
  southwestColorIndex = validatedIndex(preferences.getUChar("swaColor", 5), COLOR_OPTION_COUNT, 5);
  deltaColorIndex = validatedIndex(preferences.getUChar("dalColor", 6), COLOR_OPTION_COUNT, 6);
  americanColorIndex = validatedIndex(preferences.getUChar("aalColor", 0), COLOR_OPTION_COUNT, 0);
  otherColorIndex = validatedIndex(preferences.getUChar("otherColor", 0), COLOR_OPTION_COUNT, 0);
  refreshRateIndex = validatedIndex(preferences.getUChar("refresh", 2), REFRESH_OPTION_COUNT, 2);
  showAirportMarkers = preferences.getBool("airports", true);
  preferences.end();
}

void saveSettings() {
  preferences.begin("adsbradar", false);
  preferences.putUChar("bright", brightnessIndex);
  preferences.putUChar("ualColor", unitedColorIndex);
  preferences.putUChar("swaColor", southwestColorIndex);
  preferences.putUChar("dalColor", deltaColorIndex);
  preferences.putUChar("aalColor", americanColorIndex);
  preferences.putUChar("otherColor", otherColorIndex);
  preferences.putUChar("refresh", refreshRateIndex);
  preferences.putBool("airports", showAirportMarkers);
  preferences.end();
}

void applyBrightness() {
  int duty = map(brightnessOptions[brightnessIndex], 0, 100, 0, 255);
  analogWrite(TFT_BLK, duty);
}

unsigned long currentFetchIntervalMs() {
  return (unsigned long)refreshMinutesOptions[refreshRateIndex] * 60000UL;
}

double degToRad(double deg) {
  return deg * PI / 180.0;
}

double milesPerDegreeLon(double latDeg) {
  return 69.172 * cos(degToRad(latDeg));
}

double distanceMiles(double lat1, double lon1, double lat2, double lon2) {
  const double R = 3958.8;
  double dLat = degToRad(lat2 - lat1);
  double dLon = degToRad(lon2 - lon1);
  double a = sin(dLat / 2) * sin(dLat / 2) +
             cos(degToRad(lat1)) * cos(degToRad(lat2)) *
             sin(dLon / 2) * sin(dLon / 2);
  double c = 2 * atan2(sqrt(a), sqrt(1 - a));
  return R * c;
}

double bearingDeg(double lat1, double lon1, double lat2, double lon2) {
  double y = sin(degToRad(lon2 - lon1)) * cos(degToRad(lat2));
  double x = cos(degToRad(lat1)) * sin(degToRad(lat2)) -
             sin(degToRad(lat1)) * cos(degToRad(lat2)) * cos(degToRad(lon2 - lon1));
  double b = atan2(y, x) * 180.0 / PI;
  if (b < 0) b += 360.0;
  return b;
}

bool boxesOverlap(int ax, int ay, int aw, int ah, int bx, int by, int bw, int bh) {
  return ax < bx + bw && ax + aw > bx && ay < by + bh && ay + ah > by;
}

void resetLabelBoxes() {
  labelBoxCount = 0;
}

bool reserveLabelBox(int x, int y, int w, int h) {
  for (int i = 0; i < labelBoxCount; i++) {
    if (boxesOverlap(x, y, w, h, labelBoxes[i].x, labelBoxes[i].y, labelBoxes[i].w, labelBoxes[i].h)) {
      return false;
    }
  }

  if (labelBoxCount >= MAX_AIRCRAFT) return false;

  labelBoxes[labelBoxCount].x = x;
  labelBoxes[labelBoxCount].y = y;
  labelBoxes[labelBoxCount].w = w;
  labelBoxes[labelBoxCount].h = h;
  labelBoxCount++;
  return true;
}

void rememberAircraftRect(int x, int y, int w, int h) {
  if (aircraftDirtyRectCount >= MAX_AIRCRAFT * 2) return;

  x = max(0, x);
  y = max(0, y);
  w = min(w, RADAR_PANEL_W - x);
  h = min(h, SCREEN_H - y);
  if (w <= 0 || h <= 0) return;

  aircraftDirtyRects[aircraftDirtyRectCount++] = {x, y, w, h};
}

const char *filterName() {
  switch (airlineFilter) {
    case FILTER_UNITED: return "UNITED";
    case FILTER_SOUTHWEST: return "SOUTHWEST";
    case FILTER_AMERICAN: return "AMERICAN";
    default: return "ALL";
  }
}

const RadarLocation &currentLocation() {
  return radarLocations[locationIndex];
}

const char *filterShortName() {
  switch (airlineFilter) {
    case FILTER_UNITED: return "UAL";
    case FILTER_SOUTHWEST: return "SWA";
    case FILTER_AMERICAN: return "AAL";
    default: return "ALL";
  }
}

const char *weatherName() {
  switch (currentWeatherIcon) {
    case WEATHER_SUN: return "SUNNY";
    case WEATHER_CLOUD: return "CLOUDY";
    case WEATHER_RAIN: return "RAIN";
    default: return "WEATHER?";
  }
}

void drawSunIcon(int x, int y) {
  gfx->fillCircle(x + 12, y + 12, 7, YELLOW);
  for (int angle = 0; angle < 360; angle += 45) {
    double radians = degToRad(angle);
    int x1 = x + 12 + round(cos(radians) * 11);
    int y1 = y + 12 + round(sin(radians) * 11);
    int x2 = x + 12 + round(cos(radians) * 15);
    int y2 = y + 12 + round(sin(radians) * 15);
    gfx->drawLine(x1, y1, x2, y2, YELLOW);
  }
}

void drawCloudIcon(int x, int y) {
  gfx->fillCircle(x + 8, y + 15, 6, YELLOW);
  gfx->fillCircle(x + 15, y + 10, 8, YELLOW);
  gfx->fillCircle(x + 24, y + 15, 6, YELLOW);
  gfx->fillRect(x + 8, y + 14, 17, 8, YELLOW);
}

void drawRainIcon(int x, int y) {
  drawCloudIcon(x, y);
  gfx->drawLine(x + 10, y + 25, x + 7, y + 30, CYAN);
  gfx->drawLine(x + 18, y + 25, x + 15, y + 30, CYAN);
  gfx->drawLine(x + 26, y + 25, x + 23, y + 30, CYAN);
}

void drawWeatherIcon(int x, int y) {
  if (currentWeatherIcon == WEATHER_SUN) {
    drawSunIcon(x, y);
  } else if (currentWeatherIcon == WEATHER_CLOUD) {
    drawCloudIcon(x, y);
  } else if (currentWeatherIcon == WEATHER_RAIN) {
    drawRainIcon(x, y);
  } else {
    gfx->drawCircle(x + 12, y + 12, 10, YELLOW);
    gfx->setTextSize(2);
    gfx->setTextColor(YELLOW);
    gfx->setCursor(x + 7, y + 5);
    gfx->print("?");
  }
}

void drawStatusPanel() {
  if (birthdayActive) return;

  const uint16_t panelColor = 0x0861;

  if (!statusPanelInitialized) {
    gfx->fillRect(STATUS_PANEL_X, 0, SCREEN_W - STATUS_PANEL_X, SCREEN_H, panelColor);
    gfx->drawFastVLine(STATUS_PANEL_X, 0, SCREEN_H, GREEN);

    gfx->setTextSize(1);
    gfx->setTextColor(GRAY);
    gfx->setCursor(344, 67);
    gfx->print("AIRPORT");
    gfx->setCursor(344, 121);
    gfx->print("RADIUS");
    gfx->setCursor(344, 171);
    gfx->print("AIRLINE");
    gfx->setCursor(344, 221);
    gfx->print("AIRCRAFT");
    gfx->drawFastHLine(STATUS_PANEL_X + 1, 274, SCREEN_W - STATUS_PANEL_X - 1, GRAY);
    statusPanelInitialized = true;
  }

  gfx->fillRect(332, 4, 147, 48, panelColor);
  drawWeatherIcon(344, 14);
  gfx->setTextSize(2);
  gfx->setTextColor(WHITE);
  gfx->setCursor(378, 22);
  gfx->print(weatherName());

  gfx->fillRect(342, 79, 136, 30, panelColor);
  gfx->setTextSize(3);
  gfx->setTextColor(WHITE);
  gfx->setCursor(344, 80);
  gfx->print(currentLocation().name);

  gfx->fillRect(342, 135, 136, 24, panelColor);
  gfx->setTextSize(2);
  gfx->setTextColor(WHITE);
  gfx->setCursor(344, 136);
  gfx->print(rangeMilesOptions[rangeIndex]);
  gfx->print(" MI");

  gfx->fillRect(342, 185, 136, 24, panelColor);
  gfx->setTextSize(2);
  gfx->setTextColor(WHITE);
  gfx->setCursor(344, 186);
  gfx->print(filterName());

  gfx->fillRect(342, 235, 136, 24, panelColor);
  gfx->setTextSize(2);
  gfx->setTextColor(GREEN);
  gfx->setCursor(344, 236);
  gfx->print(visibleAircraftCount);
  gfx->print(" LIVE");

  gfx->fillRect(342, 282, 136, 28, panelColor);
  gfx->setTextSize(1);
  gfx->setTextColor(statusLine.startsWith("ERROR") ? RED : CYAN);
  gfx->setCursor(344, 288);
  String shortStatus = statusLine;
  if (shortStatus.length() > 21) shortStatus = shortStatus.substring(0, 21);
  gfx->print(shortStatus);
}

WeatherIcon weatherIconFromCode(int code) {
  if (code == 0) return WEATHER_SUN;
  if (code == 1 || code == 2 || code == 3 || code == 45 || code == 48) return WEATHER_CLOUD;
  if (code >= 51) return WEATHER_RAIN;
  return WEATHER_UNKNOWN;
}

String makeWeatherUrl() {
  const RadarLocation &center = currentLocation();
  String url = "https://api.open-meteo.com/v1/forecast?latitude=";
  url += String(center.lat, 4);
  url += "&longitude=";
  url += String(center.lon, 4);
  url += "&current=weather_code&forecast_days=1";
  return url;
}

void fetchWeather() {
  lastWeatherFetchMs = millis();

  if (WiFi.status() != WL_CONNECTED) {
    currentWeatherIcon = WEATHER_UNKNOWN;
    if (screenMode == SCREEN_RADAR) drawStatusPanel();
    return;
  }

  WiFiClientSecure client;
  client.setInsecure();

  HTTPClient https;
  if (!https.begin(client, makeWeatherUrl())) {
    currentWeatherIcon = WEATHER_UNKNOWN;
    if (screenMode == SCREEN_RADAR) drawStatusPanel();
    return;
  }

  int httpCode = https.GET();
  if (httpCode != 200) {
    https.end();
    currentWeatherIcon = WEATHER_UNKNOWN;
    if (screenMode == SCREEN_RADAR) drawStatusPanel();
    return;
  }

  String payload = https.getString();
  https.end();

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, payload);
  if (err || doc["current"]["weather_code"].isNull()) {
    currentWeatherIcon = WEATHER_UNKNOWN;
    if (screenMode == SCREEN_RADAR) drawStatusPanel();
    return;
  }

  currentWeatherIcon = weatherIconFromCode(doc["current"]["weather_code"].as<int>());
  if (screenMode == SCREEN_RADAR) drawStatusPanel();
}

bool callsignStartsWith(const char *callsign, const char *prefix) {
  String cs = String(callsign);
  cs.trim();
  cs.toUpperCase();
  return cs.startsWith(prefix);
}

bool aircraftPassesFilter(const Aircraft &a) {
  String cs = String(a.callsign);
  cs.trim();

  if (cs.length() == 0) return false;
  if (airlineFilter == FILTER_ALL) return true;
  if (airlineFilter == FILTER_UNITED) return callsignStartsWith(a.callsign, "UAL");
  if (airlineFilter == FILTER_SOUTHWEST) return callsignStartsWith(a.callsign, "SWA");
  if (airlineFilter == FILTER_AMERICAN) return callsignStartsWith(a.callsign, "AAL");
  return true;
}

void drawCenteredText(const char *text, int y, uint16_t color, int size) {
  gfx->setTextSize(size);
  gfx->setTextColor(color);
  int16_t x1, y1;
  uint16_t w, h;
  gfx->getTextBounds(text, 0, y, &x1, &y1, &w, &h);
  gfx->setCursor((SCREEN_W - w) / 2, y);
  gfx->print(text);
}

void drawBirthdayCakeScreen() {
  gfx->fillScreen(BLACK);

  drawCenteredText("HAPPY BIRTHDAY", 24, YELLOW, 3);
  drawCenteredText("MATTHEW", 62, CYAN, 4);

  gfx->fillRoundRect(145, 211, 190, 42, 7, ORANGE);
  gfx->drawRoundRect(145, 211, 190, 42, 7, WHITE);
  gfx->fillRoundRect(170, 169, 140, 46, 7, RED);
  gfx->drawRoundRect(170, 169, 140, 46, 7, WHITE);
  gfx->fillRoundRect(195, 132, 90, 40, 7, BLUE);
  gfx->drawRoundRect(195, 132, 90, 40, 7, WHITE);

  gfx->fillRect(201, 130, 78, 8, WHITE);
  gfx->fillCircle(208, 138, 6, WHITE);
  gfx->fillCircle(240, 138, 6, WHITE);
  gfx->fillCircle(272, 138, 6, WHITE);

  const int candles[] = {215, 240, 265};
  for (int i = 0; i < 3; i++) {
    int x = candles[i];
    gfx->fillRect(x - 2, 108, 5, 24, WHITE);
    gfx->fillTriangle(x, 94, x - 7, 108, x + 7, 108, ORANGE);
    gfx->fillTriangle(x, 98, x - 4, 106, x + 4, 106, YELLOW);
  }

  drawCenteredText("PRESS ANY BUTTON", 286, GRAY, 1);
}

bool projectToRadar(double lat, double lon, int rangeMiles, int &x, int &y) {
  const RadarLocation &center = currentLocation();
  double dist = distanceMiles(center.lat, center.lon, lat, lon);
  if (dist > rangeMiles) return false;

  double bearing = bearingDeg(center.lat, center.lon, lat, lon);
  double angle = degToRad(bearing - 90.0);
  double radius = (dist / rangeMiles) * RADAR_R;

  x = CX + cos(angle) * radius;
  y = CY + sin(angle) * radius;
  return true;
}

void drawAirports(int rangeMiles) {
  if (!showAirportMarkers) return;

  int airportCount = sizeof(airports) / sizeof(airports[0]);

  for (int i = 0; i < airportCount; i++) {
    int x, y;
    if (!projectToRadar(airports[i].lat, airports[i].lon, rangeMiles, x, y)) continue;

    gfx->fillRect(x - 3, y - 2, 7, 5, GRAY);
    gfx->drawRect(x - 4, y - 3, 9, 7, WHITE);

    int textW = strlen(airports[i].code) * 6;
    int labelX = x - textW / 2;
    int labelY = y + 7;

    if (labelX >= 4 && labelX + textW <= RADAR_PANEL_W - 5 &&
        labelY >= 12 && labelY <= SCREEN_H - 12 &&
        reserveLabelBox(labelX - 1, labelY - 1, textW + 2, 10)) {
      gfx->setTextSize(1);
      gfx->setTextColor(GRAY);
      gfx->setCursor(labelX, labelY);
      gfx->print(airports[i].code);
    }
  }
}

void drawRadarBase() {
  gfx->drawCircle(CX, CY, RADAR_R, GREEN);
  gfx->drawCircle(CX, CY, RADAR_R * 2 / 3, DARKGREEN);
  gfx->drawCircle(CX, CY, RADAR_R / 3, DARKGREEN);

  gfx->drawLine(CX, CY - RADAR_R, CX, CY + RADAR_R, DARKGREEN);
  gfx->drawLine(CX - RADAR_R, CY, CX + RADAR_R, CY, DARKGREEN);

  gfx->setTextSize(1);
  gfx->setTextColor(GREEN);
  gfx->setCursor(CX - 3, 2);
  gfx->print("N");
  gfx->setCursor(CX - 3, SCREEN_H - 10);
  gfx->print("S");
  gfx->setCursor(2, CY - 4);
  gfx->print("W");
  gfx->setCursor(RADAR_PANEL_W - 10, CY - 4);
  gfx->print("E");

  gfx->fillCircle(CX, CY, 3, WHITE);
}

void drawAircraftSymbol(int x, int y, double headingDeg, uint16_t color) {
  double a = degToRad(headingDeg - 90.0);
  double ca = cos(a);
  double sa = sin(a);

  int noseX = x + round(ca * 7);
  int noseY = y + round(sa * 7);
  int leftX = x + round(ca * -5 - sa * -4);
  int leftY = y + round(sa * -5 + ca * -4);
  int rightX = x + round(ca * -5 - sa * 4);
  int rightY = y + round(sa * -5 + ca * 4);

  gfx->fillTriangle(noseX, noseY, leftX, leftY, rightX, rightY, color);
  gfx->drawTriangle(noseX, noseY, leftX, leftY, rightX, rightY, WHITE);
  rememberAircraftRect(x - 9, y - 9, 19, 19);
}

uint16_t aircraftAirlineColor(const char *callsign) {
  if (callsignStartsWith(callsign, "UAL")) return colorOptions[unitedColorIndex].value;
  if (callsignStartsWith(callsign, "SWA")) return colorOptions[southwestColorIndex].value;
  if (callsignStartsWith(callsign, "DAL")) return colorOptions[deltaColorIndex].value;
  if (callsignStartsWith(callsign, "AAL")) return colorOptions[americanColorIndex].value;
  return colorOptions[otherColorIndex].value;
}

void drawAircraftLabel(int x, int y, const char *callsign, uint16_t color) {
  String label = String(callsign);
  label.trim();

  if (label.length() == 0) return;
  if (label.length() > 7) label = label.substring(0, 7);

  int textW = label.length() * 6;
  int textH = 8;

  int positions[6][2] = {
    {x + 8, y - 4},
    {x + 8, y + 6},
    {x - textW - 8, y - 4},
    {x - textW - 8, y + 6},
    {x - textW / 2, y - 15},
    {x - textW / 2, y + 11}
  };

  for (int i = 0; i < 6; i++) {
    int labelX = positions[i][0];
    int labelY = positions[i][1];

    if (labelX < 5 || labelX + textW > RADAR_PANEL_W - 5 ||
        labelY < 10 || labelY + textH > SCREEN_H - 10) continue;
    if (!reserveLabelBox(labelX - 2, labelY - 1, textW + 4, textH + 2)) continue;

    gfx->setTextSize(1);
    gfx->setTextColor(color);
    gfx->setCursor(labelX, labelY);
    gfx->print(label);
    rememberAircraftRect(labelX - 2, labelY - 1, textW + 4, textH + 2);
    return;
  }
}

void drawRadar(bool fullRedraw) {
  if (birthdayActive || screenMode != SCREEN_RADAR) return;

  if (fullRedraw || !radarDrawn) {
    gfx->fillScreen(BLACK);
    statusPanelInitialized = false;
    radarDrawn = true;
  } else {
    for (int i = 0; i < aircraftDirtyRectCount; i++) {
      const DirtyRect &r = aircraftDirtyRects[i];
      gfx->fillRect(r.x, r.y, r.w, r.h, BLACK);
    }
  }

  drawRadarBase();
  resetLabelBoxes();
  aircraftDirtyRectCount = 0;

  int rangeMiles = rangeMilesOptions[rangeIndex];
  drawAirports(rangeMiles);
  visibleAircraftCount = 0;

  for (int i = 0; i < aircraftCount; i++) {
    if (!aircraft[i].valid) continue;
    if (!aircraftPassesFilter(aircraft[i])) continue;

    int x, y;
    if (!projectToRadar(aircraft[i].lat, aircraft[i].lon, rangeMiles, x, y)) continue;

    visibleAircraftCount++;

    uint16_t color = aircraftAirlineColor(aircraft[i].callsign);

    drawAircraftSymbol(x, y, aircraft[i].trackDeg, color);
    drawAircraftLabel(x, y, aircraft[i].callsign, color);
  }

  drawStatusPanel();
}

void drawRadar() {
  drawRadar(false);
}

void showBootScreen(const char *line1, const char *line2) {
  gfx->fillScreen(BLACK);
  drawCenteredText("ADS-B RADAR", 88, GREEN, 4);
  drawCenteredText(line1, 158, WHITE, 2);
  drawCenteredText(line2, 190, CYAN, 2);
}

void drawWiFiSpinner(int frame) {
  const int centerX = SCREEN_W / 2;
  const int centerY = 137;
  const int radius = 27;

  gfx->fillRect(centerX - 38, centerY - 38, 76, 76, BLACK);

  for (int i = 0; i < 12; i++) {
    double angle = degToRad(i * 30.0 - 90.0);
    int x = centerX + (int)round(cos(angle) * radius);
    int y = centerY + (int)round(sin(angle) * radius);
    int distanceBehind = (i - frame + 12) % 12;
    uint16_t color = distanceBehind == 0 ? GREEN :
                     distanceBehind <= 2 ? CYAN : 0x2104;
    gfx->fillCircle(x, y, distanceBehind == 0 ? 5 : 3, color);
  }
}

void showWiFiStartupScreen(bool setupMode, int frame, bool fullRedraw) {
  if (fullRedraw) {
    gfx->fillScreen(BLACK);
    drawCenteredText("ADS-B RADAR", 18, GREEN, 4);
    drawCenteredText(setupMode ? "WIFI SETUP MODE" : "CONNECTING TO WIFI",
                     76, setupMode ? YELLOW : WHITE, 2);
    drawCenteredText("To configure a new network:", 191, GRAY, 1);
    drawCenteredText("Connect to WiFi", 214, WHITE, 2);
    drawCenteredText(SETUP_AP_NAME, 240, CYAN, 2);
    drawCenteredText("Then open 192.168.4.1", 276, WHITE, 2);
  }

  drawWiFiSpinner(frame);
}

void showWiFiSetupInstructions() {
  gfx->fillScreen(BLACK);
  drawCenteredText("WIFI SETUP MODE", 48, YELLOW, 3);
  drawCenteredText("Connect your phone to WiFi:", 112, WHITE, 2);
  drawCenteredText(SETUP_AP_NAME, 146, CYAN, 3);
  drawCenteredText("Then open 192.168.4.1", 202, WHITE, 2);
  drawCenteredText("Choose the new WiFi network", 238, GRAY, 1);
}

String homeRowValue(int row) {
  if (row == HOME_AIRPORT) return String(currentLocation().name);
  if (row == HOME_RADIUS) return String(rangeMilesOptions[rangeIndex]) + " MI";
  if (row == HOME_AIRLINE) return String(filterName());
  return "OPEN";
}

void drawHomeRow(int row) {
  const int rowY = 54 + row * 44;
  const bool selected = row == selectedHomeRow;
  const bool editing = selected && editingHomeValue;
  const uint16_t rowColor = selected ? 0x10A2 : BLACK;

  gfx->fillRect(24, rowY, 432, 38, rowColor);
  gfx->drawRect(24, rowY, 432, 38, editing ? YELLOW : (selected ? GREEN : 0x2945));

  if (row == HOME_SETTINGS || row == HOME_VIEW_RADAR) {
    drawCenteredText(row == HOME_SETTINGS ? "SETTINGS" : "VIEW RADAR",
                     rowY + 11, selected ? GREEN : WHITE, 2);
    return;
  }

  const char *labels[] = {"AIRPORT", "RADIUS", "AIRLINE"};
  gfx->setTextSize(2);
  gfx->setTextColor(selected ? WHITE : GRAY);
  gfx->setCursor(42, rowY + 11);
  gfx->print(labels[row]);

  String value = homeRowValue(row);
  int valueX = max(250, 438 - (int)value.length() * 12);
  gfx->setTextColor(editing ? YELLOW : CYAN);
  gfx->setCursor(valueX, rowY + 11);
  gfx->print(value);
}

void drawHomeFooter() {
  gfx->fillRect(0, 278, SCREEN_W, 42, BLACK);
  gfx->drawFastHLine(24, 278, 432, 0x2945);
  drawCenteredText(editingHomeValue ? "TURN TO CHANGE  PRESS TO SAVE" : "TURN TO SELECT  PRESS TO OPEN",
                   294, editingHomeValue ? YELLOW : GRAY, 1);
}

void drawHomeScreen() {
  screenMode = SCREEN_HOME;
  radarDrawn = false;
  statusPanelInitialized = false;
  gfx->fillScreen(BLACK);
  drawCenteredText("ADS-B RADAR", 15, GREEN, 4);
  for (int row = 0; row < HOME_ROW_COUNT; row++) drawHomeRow(row);
  drawHomeFooter();
}

void changeHomeValue(int direction) {
  if (selectedHomeRow == HOME_AIRPORT) {
    locationIndex = (locationIndex + direction + LOCATION_COUNT) % LOCATION_COUNT;
    currentWeatherIcon = WEATHER_UNKNOWN;
    lastWeatherFetchMs = 0;
  } else if (selectedHomeRow == HOME_RADIUS) {
    rangeIndex = (rangeIndex + direction + RANGE_OPTION_COUNT) % RANGE_OPTION_COUNT;
  } else if (selectedHomeRow == HOME_AIRLINE) {
    airlineFilter = (AirlineFilter)(((int)airlineFilter + direction + 4) % 4);
  }

  lastFetchMs = 0;
  drawHomeRow(selectedHomeRow);
}

bool isColorSettingRow(int row) {
  return row >= SETTING_UNITED_COLOR && row <= SETTING_OTHER_COLOR;
}

uint8_t colorIndexForSettingRow(int row) {
  if (row == SETTING_UNITED_COLOR) return unitedColorIndex;
  if (row == SETTING_SOUTHWEST_COLOR) return southwestColorIndex;
  if (row == SETTING_DELTA_COLOR) return deltaColorIndex;
  if (row == SETTING_AMERICAN_COLOR) return americanColorIndex;
  return otherColorIndex;
}

const char *settingsRowLabel(int row) {
  switch (row) {
    case SETTING_BRIGHTNESS: return "BRIGHTNESS";
    case SETTING_UNITED_COLOR: return "UNITED";
    case SETTING_SOUTHWEST_COLOR: return "SOUTHWEST";
    case SETTING_DELTA_COLOR: return "DELTA";
    case SETTING_AMERICAN_COLOR: return "AMERICAN";
    case SETTING_OTHER_COLOR: return "OTHER";
    case SETTING_REFRESH_RATE: return "REFRESH";
    case SETTING_AIRPORT_MARKERS: return "AIRPORTS";
    default: return "BACK";
  }
}

String settingsRowValue(int row) {
  if (row == SETTING_BRIGHTNESS) return String(brightnessOptions[brightnessIndex]) + "%";
  if (isColorSettingRow(row)) return String(colorOptions[colorIndexForSettingRow(row)].name);
  if (row == SETTING_REFRESH_RATE) return String(refreshMinutesOptions[refreshRateIndex]) + " MIN";
  if (row == SETTING_AIRPORT_MARKERS) return showAirportMarkers ? "ON" : "OFF";
  return "OPEN";
}

void drawSettingsRow(int row) {
  if (row < settingsScrollTop || row >= settingsScrollTop + SETTINGS_VISIBLE_ROWS) return;

  const int visibleIndex = row - settingsScrollTop;
  const int rowY = 44 + visibleIndex * 40;
  const bool selected = row == selectedSettingsRow;
  const bool editing = selected && editingSettingsValue;
  const uint16_t rowColor = selected ? 0x10A2 : BLACK;

  gfx->fillRect(18, rowY, 444, 36, rowColor);
  gfx->drawRect(18, rowY, 444, 36, editing ? YELLOW : (selected ? GREEN : 0x2945));

  if (row == SETTING_BACK) {
    drawCenteredText("BACK", rowY + 10, selected ? GREEN : WHITE, 2);
    return;
  }

  gfx->setTextSize(2);
  gfx->setTextColor(selected ? WHITE : GRAY);
  gfx->setCursor(30, rowY + 10);
  gfx->print(settingsRowLabel(row));

  String value = settingsRowValue(row);
  uint16_t valueColor = editing ? YELLOW : CYAN;

  if (isColorSettingRow(row)) {
    uint16_t swatchColor = colorOptions[colorIndexForSettingRow(row)].value;
    gfx->fillRect(292, rowY + 8, 20, 20, swatchColor);
    gfx->drawRect(291, rowY + 7, 22, 22, WHITE);
    gfx->setTextColor(valueColor);
    gfx->setCursor(326, rowY + 10);
    gfx->print(value);
  } else {
    int valueX = max(300, 438 - (int)value.length() * 12);
    gfx->setTextColor(valueColor);
    gfx->setCursor(valueX, rowY + 10);
    gfx->print(value);
  }
}

void drawSettingsFooter() {
  gfx->fillRect(0, 286, SCREEN_W, 34, BLACK);
  gfx->drawFastHLine(18, 286, 444, 0x2945);
  drawCenteredText(editingSettingsValue ? "TURN TO CHANGE  PRESS TO SAVE" : "TURN TO SELECT  PRESS TO OPEN",
                   302, editingSettingsValue ? YELLOW : GRAY, 1);
}

void drawSettingsList() {
  gfx->fillRect(0, 41, SCREEN_W, 244, BLACK);
  for (int row = settingsScrollTop;
       row < min(settingsScrollTop + SETTINGS_VISIBLE_ROWS, (int)SETTINGS_ROW_COUNT);
       row++) {
    drawSettingsRow(row);
  }
}

bool ensureSettingsSelectionVisible() {
  int previousTop = settingsScrollTop;

  if (selectedSettingsRow < settingsScrollTop) {
    settingsScrollTop = selectedSettingsRow;
  } else if (selectedSettingsRow >= settingsScrollTop + SETTINGS_VISIBLE_ROWS) {
    settingsScrollTop = selectedSettingsRow - SETTINGS_VISIBLE_ROWS + 1;
  }

  settingsScrollTop = constrain(settingsScrollTop, 0, SETTINGS_ROW_COUNT - SETTINGS_VISIBLE_ROWS);
  return previousTop != settingsScrollTop;
}

void drawSettingsScreen() {
  screenMode = SCREEN_SETTINGS;
  editingHomeValue = false;
  radarDrawn = false;
  statusPanelInitialized = false;
  ensureSettingsSelectionVisible();

  gfx->fillScreen(BLACK);
  drawCenteredText("SETTINGS", 10, GREEN, 3);
  drawSettingsList();
  drawSettingsFooter();
}

void changeSettingValue(int direction) {
  if (selectedSettingsRow == SETTING_BRIGHTNESS) {
    brightnessIndex = (brightnessIndex + direction + BRIGHTNESS_OPTION_COUNT) % BRIGHTNESS_OPTION_COUNT;
    applyBrightness();
  } else if (isColorSettingRow(selectedSettingsRow)) {
    uint8_t next = (colorIndexForSettingRow(selectedSettingsRow) + direction + COLOR_OPTION_COUNT) % COLOR_OPTION_COUNT;
    if (selectedSettingsRow == SETTING_UNITED_COLOR) unitedColorIndex = next;
    else if (selectedSettingsRow == SETTING_SOUTHWEST_COLOR) southwestColorIndex = next;
    else if (selectedSettingsRow == SETTING_DELTA_COLOR) deltaColorIndex = next;
    else if (selectedSettingsRow == SETTING_AMERICAN_COLOR) americanColorIndex = next;
    else otherColorIndex = next;
    radarDrawn = false;
  } else if (selectedSettingsRow == SETTING_REFRESH_RATE) {
    refreshRateIndex = (refreshRateIndex + direction + REFRESH_OPTION_COUNT) % REFRESH_OPTION_COUNT;
  } else if (selectedSettingsRow == SETTING_AIRPORT_MARKERS) {
    showAirportMarkers = !showAirportMarkers;
    radarDrawn = false;
  }

  drawSettingsRow(selectedSettingsRow);
}

String makeOpenSkyUrl() {
  int rangeMiles = rangeMilesOptions[rangeIndex];
  const RadarLocation &center = currentLocation();
  double latDelta = rangeMiles / 69.0;
  double lonDelta = rangeMiles / milesPerDegreeLon(center.lat);

  double lamin = center.lat - latDelta;
  double lamax = center.lat + latDelta;
  double lomin = center.lon - lonDelta;
  double lomax = center.lon + lonDelta;

  String url = "https://opensky-network.org/api/states/all?lamin=";
  url += String(lamin, 4);
  url += "&lomin=";
  url += String(lomin, 4);
  url += "&lamax=";
  url += String(lamax, 4);
  url += "&lomax=";
  url += String(lomax, 4);
  return url;
}

void clearAircraft() {
  aircraftCount = 0;
  visibleAircraftCount = 0;
  for (int i = 0; i < MAX_AIRCRAFT; i++) {
    aircraft[i].valid = false;
    aircraft[i].callsign[0] = '\0';
  }
}

void fetchAircraft() {
  if ((long)(rateLimitUntilMs - millis()) > 0) {
    statusLine = "RATE LIMITED";
    if (screenMode == SCREEN_RADAR) drawStatusPanel();
    return;
  }

  if (WiFi.status() != WL_CONNECTED) {
    statusLine = "ERROR: WIFI OFFLINE";
    if (screenMode == SCREEN_RADAR) drawStatusPanel();
    return;
  }

  statusLine = "LOADING TRAFFIC";
  if (screenMode == SCREEN_RADAR) drawStatusPanel();

  WiFiClientSecure client;
  client.setInsecure();

  HTTPClient https;
  String url = makeOpenSkyUrl();

  if (!https.begin(client, url)) {
    statusLine = "ERROR: REQUEST START";
    if (screenMode == SCREEN_RADAR) drawStatusPanel();
    return;
  }

  const char *responseHeaders[] = {"X-Rate-Limit-Retry-After-Seconds"};
  https.collectHeaders(responseHeaders, 1);
  int httpCode = https.GET();
  if (httpCode == 429) {
    unsigned long retrySeconds = https.header("X-Rate-Limit-Retry-After-Seconds").toInt();
    if (retrySeconds == 0) retrySeconds = 3600;
    rateLimitUntilMs = millis() + retrySeconds * 1000UL;
    https.end();
    statusLine = "RATE LIMITED";
    if (screenMode == SCREEN_RADAR) drawStatusPanel();
    return;
  }
  if (httpCode != 200) {
    https.end();
    statusLine = "ERROR: HTTP " + String(httpCode);
    if (screenMode == SCREEN_RADAR) drawStatusPanel();
    return;
  }

  String payload = https.getString();
  https.end();

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, payload);
  if (err) {
    statusLine = "ERROR: BAD TRAFFIC DATA";
    if (screenMode == SCREEN_RADAR) drawStatusPanel();
    return;
  }

  clearAircraft();

  JsonArray states = doc["states"].as<JsonArray>();
  if (states.isNull()) {
    statusLine = "ERROR: NO STATE LIST";
    if (screenMode == SCREEN_RADAR) drawStatusPanel();
    return;
  }

  for (JsonArray row : states) {
    if (aircraftCount >= MAX_AIRCRAFT) break;
    if (row[5].isNull() || row[6].isNull()) continue;

    const char *cs = row[1] | "";
    String trimmed = String(cs);
    trimmed.trim();
    if (trimmed.length() == 0) continue;

    aircraft[aircraftCount].lon = row[5].as<double>();
    aircraft[aircraftCount].lat = row[6].as<double>();
    aircraft[aircraftCount].altitudeMeters = row[7].isNull() ? 0 : row[7].as<double>();
    aircraft[aircraftCount].speedMs = row[9].isNull() ? 0 : row[9].as<double>();
    aircraft[aircraftCount].trackDeg = row[10].isNull() ? 0 : row[10].as<double>();
    aircraft[aircraftCount].valid = true;

    trimmed.toUpperCase();
    strncpy(aircraft[aircraftCount].callsign, trimmed.c_str(), sizeof(aircraft[aircraftCount].callsign) - 1);
    aircraft[aircraftCount].callsign[sizeof(aircraft[aircraftCount].callsign) - 1] = '\0';

    aircraftCount++;
  }

  statusLine = "LIVE DATA";
  drawRadar();
}

bool buttonPressed(ButtonState &button) {
  bool raw = digitalRead(button.pin);

  if (raw != button.lastRaw) {
    button.lastChangeMs = millis();
    button.lastRaw = raw;
  }

  if ((millis() - button.lastChangeMs) > DEBOUNCE_MS && raw != button.stable) {
    button.stable = raw;
    return button.stable == LOW;
  }

  return false;
}

void resetButtonState(ButtonState &button) {
  button.lastRaw = digitalRead(button.pin);
  button.stable = button.lastRaw;
  button.lastChangeMs = millis();
}

UpdateChoice waitForUpdateChoice() {
  resetButtonState(encoderButton);
  bool downloadSelected = true;

  while (true) {
    int step = readEncoderStep();
    if (step != 0) {
      downloadSelected = !downloadSelected;
      showRemoteOtaChoicePrompt(downloadSelected);
    }
    if (buttonPressed(encoderButton)) {
      return downloadSelected ? UPDATE_CHOICE_DOWNLOAD : UPDATE_CHOICE_SKIP;
    }
    delay(10);
  }
}

int8_t readEncoderStep() {
  static const int8_t transitions[16] = {
     0, -1,  1,  0,
     1,  0,  0, -1,
    -1,  0,  0,  1,
     0,  1, -1,  0
  };

  uint8_t now = (digitalRead(ENCODER_CLK_PIN) << 1) | digitalRead(ENCODER_DT_PIN);
  encoderHistory = ((encoderHistory << 2) | now) & 0x0F;
  encoderAccumulator += transitions[encoderHistory];

  if (encoderAccumulator >= 4) {
    encoderAccumulator = 0;
    return 1;
  }
  if (encoderAccumulator <= -4) {
    encoderAccumulator = 0;
    return -1;
  }
  return 0;
}

void openRadarScreen() {
  editingHomeValue = false;
  screenMode = SCREEN_RADAR;
  radarDrawn = false;
  statusPanelInitialized = false;
  statusLine = "LOADING TRAFFIC";
  drawRadar(true);
  fetchWeather();
  fetchAircraft();
  lastFetchMs = millis();
}

void handleEncoder() {
  int step = readEncoderStep();

  if (screenMode == SCREEN_HOME && step != 0) {
    if (editingHomeValue) {
      changeHomeValue(step);
    } else {
      int previousRow = selectedHomeRow;
      selectedHomeRow = (selectedHomeRow + step + HOME_ROW_COUNT) % HOME_ROW_COUNT;
      drawHomeRow(previousRow);
      drawHomeRow(selectedHomeRow);
    }
  } else if (screenMode == SCREEN_SETTINGS && step != 0) {
    if (editingSettingsValue) {
      changeSettingValue(step);
    } else {
      int previousRow = selectedSettingsRow;
      selectedSettingsRow = (selectedSettingsRow + step + SETTINGS_ROW_COUNT) % SETTINGS_ROW_COUNT;

      if (ensureSettingsSelectionVisible()) {
        drawSettingsList();
      } else {
        drawSettingsRow(previousRow);
        drawSettingsRow(selectedSettingsRow);
      }
    }
  }

  if (!buttonPressed(encoderButton)) return;

  if (screenMode == SCREEN_RADAR) {
    editingHomeValue = false;
    drawHomeScreen();
    return;
  }

  if (screenMode == SCREEN_SETTINGS) {
    if (selectedSettingsRow == SETTING_BACK && !editingSettingsValue) {
      saveSettings();
      drawHomeScreen();
      return;
    }

    editingSettingsValue = !editingSettingsValue;
    if (!editingSettingsValue) saveSettings();
    drawSettingsRow(selectedSettingsRow);
    drawSettingsFooter();
    return;
  }

  if (screenMode == SCREEN_HOME) {
    if (selectedHomeRow == HOME_VIEW_RADAR) {
      openRadarScreen();
      return;
    }

    if (selectedHomeRow == HOME_SETTINGS) {
      editingHomeValue = false;
      editingSettingsValue = false;
      drawSettingsScreen();
      return;
    }

    editingHomeValue = !editingHomeValue;
    drawHomeRow(selectedHomeRow);
    drawHomeFooter();
  }
}

void connectWiFi() {
  WiFiManager wm;
  bool forceSetup = digitalRead(ENCODER_SW_PIN) == LOW;
  bool connected = false;
  int spinnerFrame = 0;
  unsigned long lastSpinnerMs = 0;

  wm.setConnectTimeout(15);
  wm.setConfigPortalBlocking(false);

  if (forceSetup) wm.resetSettings();

  if (!forceSetup && wm.getWiFiIsSaved()) {
    showWiFiStartupScreen(false, spinnerFrame, true);
    WiFi.mode(WIFI_STA);
    WiFi.begin();

    unsigned long connectStartedMs = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - connectStartedMs < 15000) {
      if (millis() - lastSpinnerMs >= 100) {
        lastSpinnerMs = millis();
        spinnerFrame = (spinnerFrame + 1) % 12;
        drawWiFiSpinner(spinnerFrame);
      }
      delay(10);
    }

    connected = WiFi.status() == WL_CONNECTED;
  }

  if (!connected) {
    spinnerFrame = 0;
    showWiFiStartupScreen(true, spinnerFrame, true);
    wm.startConfigPortal(SETUP_AP_NAME);

    while (WiFi.status() != WL_CONNECTED) {
      wm.process();
      if (millis() - lastSpinnerMs >= 100) {
        lastSpinnerMs = millis();
        spinnerFrame = (spinnerFrame + 1) % 12;
        drawWiFiSpinner(spinnerFrame);
      }
      delay(10);
    }

    connected = true;
  }

  if (connected) {
    showBootScreen("WiFi connected", WiFi.localIP().toString().c_str());
  }

  delay(1200);
}

void syncClock() {
  lastClockRetryMs = millis();
  setenv("TZ", TIME_ZONE, 1);
  tzset();
  configTime(0, 0, "pool.ntp.org", "time.nist.gov");

  struct tm timeInfo;
  clockReady = getLocalTime(&timeInfo, 8000);
}

void retryClockIfNeeded() {
  if (clockReady || WiFi.status() != WL_CONNECTED) return;
  if (millis() - lastClockRetryMs < CLOCK_RETRY_INTERVAL_MS) return;
  syncClock();
}

bool isBirthdayToday(int &year) {
  if (BIRTHDAY_TEST_MODE) {
    year = 2026;
    return true;
  }

  if (!clockReady) return false;

  struct tm timeInfo;
  if (!getLocalTime(&timeInfo, 200)) return false;

  year = timeInfo.tm_year + 1900;
  return timeInfo.tm_mon == 9 && timeInfo.tm_mday == 6;
}

bool anyBirthdayDismissButtonPressed() {
  return buttonPressed(encoderButton);
}

void showBirthdayMode() {
  birthdayActive = true;
  drawBirthdayCakeScreen();
}

void dismissBirthdayMode(int year) {
  birthdayActive = false;
  birthdayDismissed = true;
  birthdayDismissedYear = year;
  drawHomeScreen();
}

void checkBirthdayMode() {
  int year = -1;
  bool today = isBirthdayToday(year);

  if (!today) {
    birthdayActive = false;
    birthdayDismissed = false;
    birthdayDismissedYear = -1;
    return;
  }

  if (birthdayActive) {
    if (anyBirthdayDismissButtonPressed()) {
      dismissBirthdayMode(year);
    }
    return;
  }

  if (!birthdayDismissed || birthdayDismissedYear != year) {
    showBirthdayMode();
  }
}

String bytesToHex(const unsigned char *bytes, size_t length) {
  const char hexChars[] = "0123456789abcdef";
  String out = "";
  out.reserve(length * 2);

  for (size_t i = 0; i < length; i++) {
    out += hexChars[(bytes[i] >> 4) & 0x0F];
    out += hexChars[bytes[i] & 0x0F];
  }

  return out;
}

String hmacSha256Hex(const String &message, const char *secret) {
  unsigned char hmac[32];
  const mbedtls_md_info_t *mdInfo = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);

  mbedtls_md_hmac(
    mdInfo,
    (const unsigned char *)secret,
    strlen(secret),
    (const unsigned char *)message.c_str(),
    message.length(),
    hmac
  );

  return bytesToHex(hmac, sizeof(hmac));
}

bool stringsEqualIgnoreCase(String a, String b) {
  a.trim();
  b.trim();
  a.toLowerCase();
  b.toLowerCase();
  return a == b;
}

bool parseFirmwareVersion(const String &version, long parts[4]) {
  int start = 0;

  for (int part = 0; part < 4; part++) {
    int end = part < 3 ? version.indexOf('.', start) : version.length();
    if (end <= start) return false;

    for (int i = start; i < end; i++) {
      if (version[i] < '0' || version[i] > '9') return false;
    }

    parts[part] = version.substring(start, end).toInt();
    start = end + 1;
  }

  return start == version.length() + 1;
}

bool isFirmwareVersionNewer(const String &remoteVersion, const String &installedVersion) {
  long remoteParts[4];
  long installedParts[4];

  if (!parseFirmwareVersion(remoteVersion, remoteParts) ||
      !parseFirmwareVersion(installedVersion, installedParts)) {
    return false;
  }

  for (int i = 0; i < 4; i++) {
    if (remoteParts[i] > installedParts[i]) return true;
    if (remoteParts[i] < installedParts[i]) return false;
  }

  return false;
}

void showRemoteOtaMessage(const char *line1, const char *line2) {
  showBootScreen(line1, line2);
}

void showRemoteOtaChoicePrompt(bool downloadSelected) {
  gfx->fillScreen(BLACK);
  drawCenteredText("UPDATE READY", 62, GREEN, 4);
  drawCenteredText(downloadSelected ? "> DOWNLOAD <" : "DOWNLOAD", 146,
                   downloadSelected ? YELLOW : GRAY, 2);
  drawCenteredText(downloadSelected ? "SKIP" : "> SKIP <", 188,
                   downloadSelected ? GRAY : GREEN, 2);
  drawCenteredText("TURN AND PRESS KNOB", 244, WHITE, 1);
}

void showRemoteOtaChoicePrompt() {
  showRemoteOtaChoicePrompt(true);
}

bool downloadAndApplyFirmware(const String &firmwareUrl, const String &firmwareMd5) {
  WiFiClientSecure client;
  client.setInsecure();

  HTTPClient https;
  if (!https.begin(client, firmwareUrl)) {
    showRemoteOtaMessage("Remote OTA", "Firmware URL fail");
    return false;
  }

  int httpCode = https.GET();
  if (httpCode != HTTP_CODE_OK) {
    https.end();
    showRemoteOtaMessage("Remote OTA", "Firmware GET fail");
    return false;
  }

  int contentLength = https.getSize();
  if (contentLength <= 0) {
    https.end();
    showRemoteOtaMessage("Remote OTA", "Bad firmware size");
    return false;
  }

  if (!Update.begin(contentLength)) {
    https.end();
    showRemoteOtaMessage("Remote OTA", "No update space");
    return false;
  }

  if (!Update.setMD5(firmwareMd5.c_str())) {
    Update.abort();
    https.end();
    showRemoteOtaMessage("Remote OTA", "Bad MD5 format");
    return false;
  }

  showRemoteOtaMessage("Remote OTA", "Downloading");

  WiFiClient *stream = https.getStreamPtr();
  uint8_t buffer[1024];
  int written = 0;

  while (https.connected() && written < contentLength) {
    size_t available = stream->available();
    if (available) {
      int readLen = stream->readBytes(buffer, min(available, sizeof(buffer)));
      if (readLen > 0) {
        if (Update.write(buffer, readLen) != readLen) {
          Update.abort();
          https.end();
          showRemoteOtaMessage("Remote OTA", "Write failed");
          return false;
        }

        written += readLen;

        int percent = (written * 100) / contentLength;
        gfx->fillRect(60, 224, 360, 20, BLACK);
        gfx->drawRect(60, 224, 360, 20, GREEN);
        gfx->fillRect(62, 226, (356 * percent) / 100, 16, CYAN);
      }
    }

    delay(1);
  }

  https.end();

  if (!Update.end()) {
    showRemoteOtaMessage("Remote OTA", "Update failed");
    return false;
  }

  if (!Update.isFinished()) {
    showRemoteOtaMessage("Remote OTA", "Incomplete");
    return false;
  }

  showRemoteOtaMessage("Remote OTA", "Rebooting");
  delay(1200);
  ESP.restart();
  return true;
}

void checkRemoteOta(bool forceCheck) {
  if (!REMOTE_OTA_ENABLED) return;

  if (!forceCheck && millis() - lastRemoteOtaCheckMs < REMOTE_OTA_INTERVAL_MS) return;
  lastRemoteOtaCheckMs = millis();

  if (WiFi.status() != WL_CONNECTED) return;

  WiFiClientSecure client;
  client.setInsecure();

  HTTPClient https;
  if (!https.begin(client, REMOTE_OTA_MANIFEST_URL)) return;

  int httpCode = https.GET();
  if (httpCode != HTTP_CODE_OK) {
    https.end();
    return;
  }

  String payload = https.getString();
  https.end();

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, payload);
  if (err) return;

  bool enabled = doc["enabled"] | false;
  String version = doc["version"] | "";
  String firmwareUrl = doc["url"] | "";
  String firmwareMd5 = doc["md5"] | "";
  String signature = doc["signature"] | "";

  if (!enabled || version.length() == 0 || firmwareUrl.length() == 0 ||
      firmwareMd5.length() == 0 || signature.length() == 0) {
    return;
  }

  if (!isFirmwareVersionNewer(version, FIRMWARE_VERSION)) return;

  String signedMessage = version + "|" + firmwareUrl + "|" + firmwareMd5;
  String expectedSignature = hmacSha256Hex(signedMessage, REMOTE_OTA_SECRET);

  if (!stringsEqualIgnoreCase(signature, expectedSignature)) {
    showRemoteOtaMessage("Remote OTA", "Bad signature");
    delay(1200);
    if (screenMode == SCREEN_RADAR) drawRadar(true);
    else if (screenMode == SCREEN_SETTINGS) drawSettingsScreen();
    else drawHomeScreen();
    return;
  }

  showRemoteOtaChoicePrompt();

  UpdateChoice choice = waitForUpdateChoice();

  if (choice != UPDATE_CHOICE_DOWNLOAD) {
    showRemoteOtaMessage("Remote OTA", "Skipped");
    delay(1200);
    if (screenMode == SCREEN_RADAR) drawRadar(true);
    else if (screenMode == SCREEN_SETTINGS) drawSettingsScreen();
    else drawHomeScreen();
    return;
  }

  showRemoteOtaMessage("Remote OTA", "Confirmed");
  delay(500);
  downloadAndApplyFirmware(firmwareUrl, firmwareMd5);
}

void setup() {
  pinMode(TFT_BLK, OUTPUT);
  loadSettings();
  applyBrightness();

  pinMode(ENCODER_CLK_PIN, INPUT_PULLUP);
  pinMode(ENCODER_DT_PIN, INPUT_PULLUP);
  pinMode(ENCODER_SW_PIN, INPUT_PULLUP);
  encoderHistory = (digitalRead(ENCODER_CLK_PIN) << 1) | digitalRead(ENCODER_DT_PIN);
  resetButtonState(encoderButton);

  Serial.begin(115200);

  if (!gfx->begin()) {
    Serial.println("Display begin failed");
    while (true) delay(100);
  }
  gfx->invertDisplay(false);

  gfx->fillScreen(BLACK);
  connectWiFi();
  syncClock();
  checkRemoteOta(true);
  fetchWeather();

  drawHomeScreen();
  checkBirthdayMode();
}

void loop() {
  retryClockIfNeeded();
  checkBirthdayMode();
  if (birthdayActive) {
    delay(10);
    return;
  }

  handleEncoder();

  if (screenMode == SCREEN_RADAR &&
      (lastFetchMs == 0 || millis() - lastFetchMs > currentFetchIntervalMs())) {
    fetchAircraft();
    lastFetchMs = millis();
  }

  if (screenMode == SCREEN_RADAR && millis() - lastWeatherFetchMs > WEATHER_INTERVAL_MS) {
    fetchWeather();
  }

  checkRemoteOta(false);

  delay(10);
}
