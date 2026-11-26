#include <ArduinoJson.h>
#include <ESP32-HUB75-MatrixPanel-I2S-DMA.h>
#include <HTTPClient.h>
#include <NetworkClient.h>
#include <NetworkClientSecure.h>
#include <StreamString.h>
#include <WiFi.h>
#include <time.h>

#include "animations.h"
#include "radar_display.h"
#include "secrets.h"

constexpr unsigned long localPollIntervalMs = 5000;
constexpr unsigned long cloudPollIntervalMs = 30000;
constexpr unsigned long weatherPollIntervalMs = 60000;
constexpr unsigned long weatherPageIntervalMs = 10000;
constexpr unsigned long forecastHourIntervalMs = 2000;
constexpr unsigned long flightDetailMs = 20000;
constexpr unsigned long flightMapMs = 10000;
constexpr unsigned long wifiRetryIntervalMs = 15000;
constexpr unsigned long animationIntervalMs = 80;
constexpr unsigned long buttonDebounceMs = 35;
constexpr uint8_t modeButtonPin = 0;  // Waveshare's BOOT button is active low.
constexpr int localTimeoutMs = 3000;
constexpr int cloudTimeoutMs = 8000;
constexpr time_t earliestValidTime = 1704067200;  // 2024-01-01 UTC
constexpr uint16_t panelWidth = 64;
constexpr uint16_t panelHeight = 64;
constexpr uint16_t panelCount = 2;  // Set to 1 for single-panel bring-up.
constexpr uint8_t panelBrightness = 64;
constexpr int displayWidth = panelWidth * panelCount;

constexpr int iconSize = 24;
constexpr int iconByteCount = iconSize * iconSize * 2;
constexpr int iconX = 8;
constexpr int iconY = 8;
constexpr int maxJsonBytes = 4096;

// The Arduino ESP32 core links ESP-IDF's public root certificate bundle.
extern const uint8_t rootBundleStart[] asm("_binary_x509_crt_bundle_start");
extern const uint8_t rootBundleEnd[] asm("_binary_x509_crt_bundle_end");
const bool useHttps = strncmp(flightApiUrl, "https://", 8) == 0;

struct FlightCard {
  String iconPath;
  String airline;
  String route;
  String aircraftType;
  String callsign;
  String originName;
  String destinationName;
  String altitude;
  String speed;
  String distance;

  bool operator==(const FlightCard& other) const {
    return iconPath == other.iconPath && airline == other.airline && route == other.route &&
           aircraftType == other.aircraftType && callsign == other.callsign &&
           originName == other.originName && destinationName == other.destinationName &&
           altitude == other.altitude && speed == other.speed && distance == other.distance;
  }
};

// GPIO numbers for the Waveshare board's onboard HUB75 connector.
constexpr HUB75_I2S_CFG::i2s_pins panelPins = {
  4, 5, 6, 7, 15, 16,  // R1, G1, B1, R2, G2, B2
  18, 8, 3, 42, 9,     // A, B, C, D, E
  40, 2, 41            // LAT, OE, CLK
};
// Construct with the actual dimensions so the graphics library and DMA agree.
const HUB75_I2S_CFG panelConfig(panelWidth, panelHeight, panelCount, panelPins);
MatrixPanel_I2S_DMA matrix(panelConfig);
bool matrixReady = false;
bool wifiWasConnected = false;
unsigned long lastWifiAttemptMs = 0;
bool cardDisplayed = false;
FlightCard displayedCard;
uint8_t displayedIcon[iconByteCount];
String displayedWeatherJson;
GFXcanvas16 planeFrame(32, 9);
GFXcanvas16 weatherFrame(20, 20);
GFXcanvas16 radarFrame(displayWidth, radar_display::mapHeight);
constexpr int maxFlightMapTargets = panelCount == 1 ? 4 : 8;
radar_display::Target flightTargets[maxFlightMapTargets];
String radarPayload;
unsigned long radarFetchedMs = 0;
unsigned long flightPageChangedMs = 0;
int flightTargetCount = 0;
int displayedRadarFrame = -1;
bool showingFlightMap = false;
constexpr int forecastIconSize = 30;
uint16_t forecastIconPixels[forecastIconSize * forecastIconSize];
constexpr int forecastColumns = panelCount == 1 ? 3 : 6;

enum class WeatherPage { Now, Trend, Playback, Radar };
struct ForecastHour {
  int time;
  int temperature;
  int chance;
  int wind;
  String condition;
  animation::WeatherScene scene;
  bool daylight;
};
ForecastHour forecast[forecastColumns];
int forecastCount = 0;
int forecastHourIndex = 0;
bool forecastHasScenes = false;
animation::WeatherScene weatherScene = animation::WeatherScene::Cloudy;
bool weatherDaylight = true;
bool weatherMode = false;
WeatherPage weatherPage = WeatherPage::Now;
bool pollNow = true;
bool buttonReading = false;
bool buttonPressed = false;
unsigned long buttonChangedMs = 0;
unsigned long lastPollMs = 0;
unsigned long lastAnimationMs = 0;
unsigned long weatherPageChangedMs = 0;

bool beginMatrix() {
  if (!matrix.begin()) {
    Serial.println("Could not start the HUB75 display.");
    return false;
  }
  matrix.setBrightness8(panelBrightness);
  matrix.setTextWrap(false);
  matrix.clearScreen();
  return true;
}

void drawStartupPattern() {
  const uint16_t white = matrix.color565(150, 150, 150);
  for (int tile = 0; tile < panelCount; ++tile) {
    const int x = tile * panelWidth;
    matrix.drawRect(x + 1, 1, panelWidth - 2, panelHeight - 2, white);
    matrix.fillRect(x + 10, 12, 12, 12, matrix.color565(255, 0, 0));
    matrix.fillRect(x + 26, 12, 12, 12, matrix.color565(0, 255, 0));
    matrix.fillRect(x + 42, 12, 12, 12, matrix.color565(0, 0, 255));
    matrix.setTextSize(1);
    matrix.setTextColor(white);
    matrix.setCursor(x + 11, 38);
    matrix.print("PANEL ");
    matrix.print(tile + 1);
  }
}

bool fetchBody(const String& url, const char* contentType, int maxBytes, StreamString& body) {
  NetworkClient localClient;
  NetworkClientSecure tlsClient;
  if (useHttps) {
    const size_t bundleSize = reinterpret_cast<uintptr_t>(rootBundleEnd) -
                              reinterpret_cast<uintptr_t>(rootBundleStart);
    tlsClient.setCACertBundle(rootBundleStart, bundleSize);
    tlsClient.setHandshakeTimeout(cloudTimeoutMs / 1000);
  }
  NetworkClient& client = useHttps ? static_cast<NetworkClient&>(tlsClient) : localClient;
  HTTPClient http;
  const int timeoutMs = useHttps ? cloudTimeoutMs : localTimeoutMs;
  http.setConnectTimeout(timeoutMs);
  http.setTimeout(timeoutMs);
  http.setReuse(false);

  if (!http.begin(client, url)) {
    Serial.println("Could not open the server URL. Check flightApiUrl in secrets.h.");
    return false;
  }
  const char* headers[] = {"Content-Type"};
  http.collectHeaders(headers, 1);
  const int status = http.GET();
  if (status < 0) {
    Serial.printf("Request failed: %s\n", HTTPClient::errorToString(status).c_str());
    return false;
  }
  if (status != HTTP_CODE_OK) {
    Serial.printf("Server returned HTTP %d\n", status);
    return false;
  }
  if (!http.header("Content-Type").startsWith(contentType) || http.getSize() > maxBytes) {
    Serial.println("Unexpected API response type or size.");
    return false;
  }
  // HTTPClient splits chunked responses into their original bytes for hosted proxies.
  const int received = http.writeToStream(&body);
  if (received <= 0 || received > maxBytes) {
    Serial.printf("Invalid API response length: %d\n", received);
    return false;
  }
  return true;
}

String formattedMeasure(JsonVariantConst value, const char* unit, unsigned int decimals = 0) {
  return value.is<double>() ? String(value.as<double>(), decimals) + unit : String("--");
}

bool fetchFlight(FlightCard& card) {
  StreamString body;
  if (!fetchBody(flightApiUrl, "application/json", maxJsonBytes, body)) {
    return false;
  }
  Serial.println(body.c_str());

  JsonDocument flight;
  const DeserializationError error = deserializeJson(flight, body.c_str(), body.length());
  if (error) {
    Serial.printf("Could not parse flight JSON: %s\n", error.c_str());
    return false;
  }
  const char* status = flight["status"] | "";
  if (strcmp(status, "no_flight") == 0) {
    card = FlightCard{};
    return true;
  }
  if (strcmp(status, "flight") != 0) {
    Serial.println("Unexpected flight status.");
    return false;
  }
  card.iconPath = flight["icon_url"] | "";
  if (!card.iconPath.startsWith("/api/airline-icons/") || !card.iconPath.endsWith(".rgb565")) {
    Serial.println("Expected a server-relative RGB565 icon path.");
    return false;
  }
  card.airline = flight["airline_name"] | "AIRLINE";
  card.aircraftType = flight["aircraft_type"] | "";
  card.callsign = flight["callsign"] | "";
  card.originName = flight["origin_display_name"] | (flight["origin_name"] | "");
  card.destinationName = flight["destination_display_name"] | (flight["destination_name"] | "");
  card.altitude = formattedMeasure(flight["altitude_ft"], "FT");
  card.speed = formattedMeasure(flight["groundspeed_kt"], "KT");
  card.distance = formattedMeasure(flight["distance_nm"], "NM", 1);

  const char* origin = flight["origin"] | "";
  const char* destination = flight["destination"] | "";
  if (origin[0] || destination[0]) {
    card.route = origin[0] ? origin : "---";
    card.route += '>';
    card.route += destination[0] ? destination : "---";
  }
  return true;
}

String serverUrl(const String& path) {
  String url = flightApiUrl;
  const int pathStart = url.indexOf('/', url.indexOf("://") + 3);
  if (pathStart >= 0) {
    url.remove(pathStart);
  }
  return url + path;
}

bool fetchIcon(const String& iconPath, uint8_t (&pixels)[iconByteCount]) {
  StreamString body;
  if (!fetchBody(serverUrl(iconPath), "application/octet-stream", iconByteCount, body)) {
    return false;
  }
  if (body.length() != sizeof(pixels)) {
    Serial.printf("Expected %d icon bytes, received %u\n", iconByteCount, body.length());
    return false;
  }
  memcpy(pixels, body.c_str(), sizeof(pixels));
  return true;
}

void drawIcon(const uint8_t (&pixels)[iconByteCount]) {
  for (int row = 0; row < iconSize; ++row) {
    for (int col = 0; col < iconSize; ++col) {
      const int offset = 2 * (row * iconSize + col);
      // The server sends the high byte first. Shift it up and add the low byte.
      const uint16_t color = (static_cast<uint16_t>(pixels[offset]) << 8) | pixels[offset + 1];
      matrix.drawPixel(iconX + col, iconY + row, color);
    }
  }
}

void drawLabel(String text, int x, int y, uint16_t color, uint8_t scale) {
  // The built-in 5x7 font advances 6 pixels per character, including spacing.
  const int columns = (displayWidth - x - 2) / (6 * scale);
  text.toUpperCase();
  if (text.length() > static_cast<unsigned>(columns)) {
    text.remove(columns - 3);
    text += "...";
  }
  matrix.setTextSize(scale);
  matrix.setTextColor(color);
  matrix.setCursor(x, y);
  matrix.print(text);
}

void drawFlightCard(const FlightCard& card) {
  const uint16_t blue = matrix.color565(145, 214, 255);
  const uint16_t white = matrix.color565(239, 244, 230);
  const uint16_t muted = matrix.color565(167, 184, 195);
  matrix.clearScreen();
  if (card.iconPath.isEmpty()) {
    drawLabel("NO FLIGHT", 8, 28, muted, 1);
    return;
  }
  drawIcon(displayedIcon);

  if (panelCount == 1) {
    drawLabel(card.airline, 8, 34, blue, 1);
    drawLabel(card.route.isEmpty() ? card.callsign : card.route, 8, 44, white, 1);
    drawLabel(card.aircraftType.isEmpty() ? card.callsign : card.aircraftType, 8, 54, muted, 1);
    return;
  }

  constexpr int textX = 36;
  drawLabel(card.airline, textX, 6, blue, 1);
  if (card.route.isEmpty()) {
    const uint8_t scale = card.callsign.length() * 12 <= displayWidth - textX - 2 ? 2 : 1;
    drawLabel(card.callsign, textX, scale == 2 ? 17 : 21, white, scale);
    drawLabel(card.aircraftType, textX, 34, muted, 1);
    matrix.drawFastHLine(8, 42, displayWidth - 16, matrix.color565(40, 68, 84));
    drawLabel("ALT " + card.altitude + "  " + card.speed, 8, 46, muted, 1);
    drawLabel("DIST " + card.distance, 8, 55, muted, 1);
    return;
  }
  const uint8_t routeScale = card.route.length() * 12 <= displayWidth - textX - 2 ? 2 : 1;
  drawLabel(card.route, textX, routeScale == 2 ? 17 : 21, white, routeScale);

  String details = card.aircraftType;
  if (!details.isEmpty() && !card.callsign.isEmpty()) {
    details += "  ";
  }
  details += card.callsign;
  drawLabel(details, textX, 34, muted, 1);

  matrix.drawFastHLine(8, 42, displayWidth - 16, matrix.color565(40, 68, 84));
  if (!card.originName.isEmpty() || !card.destinationName.isEmpty()) {
    drawLabel(card.originName, 8, 46, muted, 1);
    drawLabel(card.destinationName, 8, 55, muted, 1);
  } else {
    drawLabel("ALT " + card.altitude + "  " + card.speed, 8, 46, muted, 1);
    drawLabel("DIST " + card.distance, 8, 55, muted, 1);
  }
}

void updateCurrentFlight() {
  FlightCard next;
  if (!fetchFlight(next) || !matrixReady || (cardDisplayed && next == displayedCard)) {
    return;
  }

  if (!next.iconPath.isEmpty() && next.iconPath != displayedCard.iconPath) {
    uint8_t pixels[iconByteCount];
    if (!fetchIcon(next.iconPath, pixels)) {
      return;
    }
    memcpy(displayedIcon, pixels, sizeof(displayedIcon));
  }
  drawFlightCard(next);
  displayedCard = next;
  if (!cardDisplayed) {
    flightPageChangedMs = millis();
  }
  cardDisplayed = true;
  Serial.printf("Drew flight card: %s\n", next.callsign.isEmpty() ? "no flight" : next.callsign.c_str());
}

void drawCondition(const String& condition, int x, int y, uint16_t color) {
  const int columns = (displayWidth - x - 2) / 6;
  const int split = condition.length() > static_cast<unsigned>(columns)
                    ? condition.lastIndexOf(' ', columns) : -1;
  if (split < 0) {
    drawLabel(condition, x, y, color, 1);
    return;
  }
  drawLabel(condition.substring(0, split), x, y, color, 1);
  drawLabel(condition.substring(split + 1), x, y + 9, color, 1);
}

void drawCompactWeatherText(const String& text, int x, int baseline, uint16_t color) {
  matrix.setFont(&TomThumb);
  matrix.setTextSize(1);
  matrix.setTextColor(color);
  matrix.setCursor(x, baseline);
  matrix.print(text);
  matrix.setFont(nullptr);
}

String formatForecastHour(int hour) {
  return String(hour % 12 == 0 ? 12 : hour % 12) + (hour < 12 ? "A" : "P");
}

void readForecast(JsonArrayConst hourly) {
  forecastCount = 0;
  forecastHasScenes = false;
  for (JsonObjectConst point : hourly) {
    const int hour = point["hour"] | -1;
    if (hour < 0 || hour > 23 || !point["temperature_f"].is<int>()) {
      continue;
    }
    const String condition = point["condition"] | "";
    const auto scene = animation::weatherScene(point["weather_code"] | -1, condition);
    forecastHasScenes = forecastHasScenes || !condition.isEmpty();
    forecast[forecastCount++] = {hour, point["temperature_f"].as<int>(), point["precip_chance_pct"] | -1,
                                point["wind_mph"] | -1, condition, scene, (point["is_day"] | 1) == 1};
    if (forecastCount == forecastColumns) {
      break;
    }
  }
}

void drawWeatherAhead() {
  constexpr int columnWidth = displayWidth / forecastColumns;
  int low = forecast[0].temperature;
  int high = low;
  for (int i = 1; i < forecastCount; ++i) {
    low = min(low, forecast[i].temperature);
    high = max(high, forecast[i].temperature);
  }

  const uint16_t blue = matrix.color565(145, 214, 255);
  const uint16_t white = matrix.color565(239, 244, 230);
  const uint16_t muted = matrix.color565(167, 184, 195);
  const uint16_t divider = matrix.color565(40, 68, 84);
  matrix.clearScreen();
  drawLabel(forecastCount == forecastColumns ? "NEXT " + String(forecastCount) + "H" : String("AHEAD"), 4, 2, blue, 1);
  if (panelCount == 2) {
    drawLabel("TEMP F/PREC%", 54, 2, muted, 1);
  }
  matrix.drawFastHLine(2, 11, displayWidth - 4, divider);
  matrix.drawFastHLine(2, 48, displayWidth - 4, divider);

  int previousY = 0;
  for (int i = 0; i < forecastCount; ++i) {
    const ForecastHour& hour = forecast[i];
    const int x = i * columnWidth + 2;
    const int center = x + columnWidth / 2 - 1;
    const int chartY = high == low ? 38 : 44 - (hour.temperature - low) * 12 / (high - low);
    drawLabel(formatForecastHour(hour.time), x, 14, muted, 1);
    const String temperature = String(hour.temperature);
    if (temperature.length() > 3) {
      drawCompactWeatherText(temperature, x, 30, white);
    } else {
      drawLabel(temperature, x, 24, white, 1);
    }
    if (i > 0) {
      matrix.drawLine(center - columnWidth, previousY, center, chartY, blue);
    }
    matrix.fillCircle(center, chartY, 1, white);
    previousY = chartY;

    const String chance = hour.chance >= 0 && hour.chance <= 100 ? String(hour.chance) + "%" : String("--");
    drawCompactWeatherText(chance, x, 59, hour.chance >= 40 ? blue : muted);
  }
}

int playbackIndex(unsigned long now) {
  const auto elapsedHours = (now - weatherPageChangedMs) / forecastHourIntervalMs;
  return min(static_cast<unsigned long>(forecastCount - 1), elapsedHours);
}

void drawForecastPlayback(int index) {
  forecastHourIndex = index;
  const ForecastHour& hour = forecast[index];
  const uint16_t white = matrix.color565(239, 244, 230);
  const uint16_t muted = matrix.color565(167, 184, 195);
  const uint16_t cyan = matrix.color565(109, 229, 247);
  const uint16_t divider = matrix.color565(32, 57, 77);
  const String time = formatForecastHour(hour.time);
  const String temperature = String(hour.temperature) + "F";
  const String chance = hour.chance >= 0 && hour.chance <= 100 ? String(hour.chance) + "%" : String("--");
  const String wind = hour.wind >= 0 ? String(hour.wind) + "MPH" : String("--");
  const bool wide = panelCount == 2;
  matrix.clearScreen();
  drawLabel(wide ? "HOUR BY HOUR" : "AHEAD", 4, 2, cyan, 1);
  drawLabel(time, displayWidth - time.length() * 6 - 4, 2, white, 1);
  matrix.drawFastHLine(4, 11, displayWidth - 8, divider);
  drawLabel(temperature, wide ? 38 : 26, 15, white, wide && temperature.length() <= 3 ? 2 : 1);
  drawCompactWeatherText("PREC " + chance, wide ? 84 : 26, wide ? 21 : 30, cyan);
  if (wide) {
    drawCompactWeatherText("WIND " + wind, 84, 31, muted);
  }
  drawCompactWeatherText(hour.condition.isEmpty() ? String("NO WEATHER CODE") : hour.condition,
                         wide ? 38 : 4, wide ? 41 : 42, muted);

  constexpr int columnWidth = displayWidth / forecastColumns;
  for (int i = 0; i < forecastCount; ++i) {
    const int x = i * columnWidth + 2;
    const int probability = forecast[i].chance;
    const uint16_t fill = probability >= 60 ? matrix.color565(55, 180, 255) : matrix.color565(47, 111, 167);
    matrix.fillRect(x, 46, columnWidth - 3, 8, divider);
    if (probability > 0 && probability <= 100) {
      const int height = max(1, (probability * 6 + 50) / 100);
      matrix.fillRect(x + 1, 53 - height, columnWidth - 5, height, fill);
    }
    if (i == index) {
      matrix.drawRect(x, 46, columnWidth - 3, 8, cyan);
    }
    drawCompactWeatherText(formatForecastHour(forecast[i].time), x + 2, 62, i == index ? white : muted);
  }
}

void drawForecastIcon(uint32_t tick) {
  const ForecastHour& hour = forecast[forecastHourIndex];
  if (!weatherFrame.getBuffer() || hour.condition.isEmpty()) {
    return;
  }
  animation::drawWeather(weatherFrame, hour.scene, hour.daylight, tick);
  if (panelCount == 1) {
    matrix.drawRGBBitmap(3, 14, weatherFrame.getBuffer(), weatherFrame.width(), weatherFrame.height());
    return;
  }

  const uint16_t* pixels = weatherFrame.getBuffer();
  for (int y = 0; y < forecastIconSize; ++y) {
    const int sourceRow = (y * weatherFrame.height() / forecastIconSize) * weatherFrame.width();
    for (int x = 0; x < forecastIconSize; ++x) {
      const int sourceX = x * weatherFrame.width() / forecastIconSize;
      forecastIconPixels[y * forecastIconSize + x] = pixels[sourceRow + sourceX];
    }
  }
  matrix.drawRGBBitmap(4, 13, forecastIconPixels, forecastIconSize, forecastIconSize);
}

void drawRadarHeader(const String& title, const String& age, const String& footer) {
  matrix.fillRect(0, 0, displayWidth, 10, 0);
  matrix.fillRect(0, 56, displayWidth, 8, 0);
  drawLabel(title, 2, 1, radar_display::bright, 1);
  drawLabel(age, displayWidth - age.length() * 6 - 2, 1, radar_display::pale, 1);
  drawCompactWeatherText(footer, 2, 63, radar_display::pale);
  drawCompactWeatherText("HOME", displayWidth - 18, 63, radar_display::amber);
}

bool loadFlightMap() {
  StreamString body;
  if (!fetchBody(serverUrl("/api/flight-map"), "application/json", maxJsonBytes, body)) {
    return false;
  }
  JsonDocument snapshot;
  if (deserializeJson(snapshot, body.c_str(), body.length())) {
    return false;
  }
  const int age = snapshot["age_seconds"] | -1;
  const int radius = snapshot["radius_nm"] | 0;
  const JsonArrayConst aircraft = snapshot["aircraft"].as<JsonArrayConst>();
  if (age < 0 || age > 420 || radius <= 0 || aircraft.isNull()) {
    return false;
  }
  flightTargetCount = 0;
  for (JsonObjectConst plane : aircraft) {
    const String callsign = plane["callsign"] | "";
    const int east = plane["east"] | 2000;
    const int north = plane["north"] | 2000;
    if (callsign.isEmpty() || callsign.length() > 8 || east < -1000 || east > 1000 || north < -1000 || north > 1000) {
      continue;
    }
    flightTargets[flightTargetCount++] = {callsign, east, north, plane["heading"] | (plane["track"] | -1)};
    if (flightTargetCount == maxFlightMapTargets) {
      break;
    }
  }
  matrix.clearScreen();
  drawRadarHeader(displayWidth == 128 ? "AIR TRAFFIC" : "AIR", String(age / 60) + "M",
                  "N UP  " + String(radius) + "NM");
  Serial.printf("Flight page: map (%d aircraft)\n", flightTargetCount);
  return true;
}

bool loadWeatherRadar() {
  StreamString body;
  if (!fetchBody(serverUrl("/api/radar"), "application/octet-stream",
                 radar_display::weatherHeaderBytes + radar_display::maxWeatherFrames * radar_display::weatherFrameBytes, body)) {
    return false;
  }
  if (body.length() < radar_display::weatherHeaderBytes || memcmp(body.c_str(), "RDR1", 4) != 0) {
    return false;
  }
  const auto* payload = reinterpret_cast<const uint8_t*>(body.c_str());
  const int count = payload[4];
  if (count < 1 || count > radar_display::maxWeatherFrames || payload[5] >= radar_display::weatherWidth ||
      payload[6] >= radar_display::weatherHeight ||
      body.length() != radar_display::weatherHeaderBytes + count * radar_display::weatherFrameBytes) {
    return false;
  }
  radarPayload = std::move(body);
  radarFetchedMs = millis();
  displayedRadarFrame = -1;
  matrix.clearScreen();
  Serial.printf("Weather page: radar (%d observations)\n", count);
  return true;
}

void drawWeatherRadar(unsigned long now, uint32_t tick) {
  const auto* payload = reinterpret_cast<const uint8_t*>(radarPayload.c_str());
  const int index = (now - weatherPageChangedMs) / radar_display::weatherFrameMs % payload[4];
  const uint8_t* frame = payload + radar_display::weatherHeaderBytes + index * radar_display::weatherFrameBytes;
  if (index != displayedRadarFrame) {
    const int age = *frame + (now - radarFetchedMs) / 60000;
    drawRadarHeader("RADAR", String(age) + "M", displayWidth == 128 ? "N UP  160MI  IEM NEXRAD" : "IEM NEXRAD");
    displayedRadarFrame = index;
  }
  radar_display::drawWeather(radarFrame, frame + 1, payload[5], payload[6], tick);
  matrix.drawRGBBitmap(0, 10, radarFrame.getBuffer(), radarFrame.width(), radarFrame.height());
}

bool drawWeatherCard(const String& body) {
  JsonDocument weather;
  const DeserializationError error = deserializeJson(weather, body.c_str(), body.length());
  const char* status = weather["status"] | "";
  if (error || strcmp(status, "weather") != 0) {
    Serial.println("Invalid weather card.");
    return false;
  }

  readForecast(weather["hourly"].as<JsonArrayConst>());
  if (weatherPage == WeatherPage::Radar) {
    return true;
  }
  if (weatherPage == WeatherPage::Trend && forecastCount > 0) {
    drawWeatherAhead();
    return true;
  }
  if (weatherPage == WeatherPage::Playback && forecastHasScenes) {
    drawForecastPlayback(playbackIndex(millis()));
    return true;
  }
  weatherPage = WeatherPage::Now;

  const uint16_t blue = matrix.color565(145, 214, 255);
  const uint16_t white = matrix.color565(239, 244, 230);
  const uint16_t muted = matrix.color565(167, 184, 195);
  const String temperature = formattedMeasure(weather["temperature_f"], "F");
  const String humidity = formattedMeasure(weather["humidity_pct"], "%");
  const String high = formattedMeasure(weather["high_f"], "F");
  const String low = formattedMeasure(weather["low_f"], "F");
  const String chance = formattedMeasure(weather["precip_chance_pct"], "%");
  String condition = weather["condition"] | "Unknown";
  weatherScene = animation::weatherScene(weather["weather_code"] | -1, condition);
  weatherDaylight = (weather["is_day"] | 1) != 0;
  if (condition == "Thunderstorm") condition = "T-storm";
  if (condition == "Storm with hail") condition = "Hail storm";
  matrix.clearScreen();

  if (panelCount == 1) {
    drawLabel(temperature, 4, 3, white, temperature.length() <= 3 ? 2 : 1);
    drawCondition(condition, 4, 21, blue);
    drawLabel("HUM " + humidity, 4, 39, muted, 1);
    drawLabel("H" + high + " L" + low, 4, 48, white, 1);
    drawLabel("POP " + chance, 4, 57, muted, 1);
    return true;
  }

  const String feelsLike = formattedMeasure(weather["feels_like_f"], "F");
  const String wind = formattedMeasure(weather["wind_mph"], "MPH");
  const uint8_t temperatureScale = temperature.length() <= 2 ? 3 : (temperature.length() <= 4 ? 2 : 1);
  drawLabel(temperature, 4, 7, white, temperatureScale);
  drawLabel("FEELS " + feelsLike, 4, 30, muted, 1);
  drawCondition(condition, 78, 7, blue);
  drawLabel("HUM " + humidity, 78, 30, muted, 1);
  matrix.drawFastHLine(4, 40, displayWidth - 8, matrix.color565(40, 68, 84));
  drawLabel("TODAY H " + high + " L " + low, 4, 44, white, 1);
  drawLabel("PREC " + chance, 4, 54, muted, 1);
  drawLabel("WIND " + wind, 60, 54, muted, 1);
  return true;
}

void updateWeather() {
  if (!matrixReady) {
    return;
  }
  StreamString body;
  if (!fetchBody(serverUrl("/api/weather"), "application/json", maxJsonBytes, body)) {
    if (displayedWeatherJson.isEmpty()) {
      matrix.clearScreen();
      drawLabel("WEATHER", 4, 20, matrix.color565(145, 214, 255), 1);
      drawLabel("WAITING", 4, 31, matrix.color565(167, 184, 195), 1);
    }
    return;
  }
  const bool hadForecast = forecastCount > 0;
  if (displayedWeatherJson != body && drawWeatherCard(body)) {
    displayedWeatherJson = body;
    if (!hadForecast && forecastCount > 0) {
      weatherPageChangedMs = millis();
    }
    Serial.println("Drew weather card");
    Serial.println(body.c_str());
  }
}

void checkModeButton(unsigned long now) {
  const bool pressed = digitalRead(modeButtonPin) == LOW;
  if (pressed != buttonReading) {
    buttonReading = pressed;
    buttonChangedMs = now;
  }
  if (pressed == buttonPressed || now - buttonChangedMs < buttonDebounceMs) {
    return;
  }
  buttonPressed = pressed;
  if (!buttonPressed) {
    return;
  }

  weatherMode = !weatherMode;
  weatherPage = WeatherPage::Now;
  showingFlightMap = false;
  weatherPageChangedMs = now;
  flightPageChangedMs = now;
  pollNow = true;
  Serial.printf("Display mode: %s\n", weatherMode ? "weather" : "flights");
  if (!matrixReady) {
    return;
  }
  matrix.clearScreen();
  if (weatherMode) {
    if (displayedWeatherJson.isEmpty()) {
      drawLabel("WEATHER", 4, 27, matrix.color565(145, 214, 255), 1);
    } else {
      drawWeatherCard(displayedWeatherJson);
    }
  } else if (cardDisplayed) {
    drawFlightCard(displayedCard);
  } else {
    drawStartupPattern();
  }
}

void updateWeatherPage(unsigned long now) {
  if (!matrixReady || !weatherMode) {
    return;
  }
  const unsigned long duration = weatherPage == WeatherPage::Playback
                                 ? forecastCount * forecastHourIntervalMs : weatherPageIntervalMs;
  if (now - weatherPageChangedMs < duration) {
    return;
  }
  const char* pageName = "now";
  if (weatherPage == WeatherPage::Now && forecastCount > 0) {
    weatherPage = WeatherPage::Trend;
    pageName = "ahead";
  } else if (weatherPage == WeatherPage::Trend && forecastHasScenes) {
    weatherPage = WeatherPage::Playback;
    pageName = "hour by hour";
  } else if (weatherPage != WeatherPage::Radar && radarFrame.getBuffer() &&
             WiFi.status() == WL_CONNECTED && loadWeatherRadar()) {
    weatherPage = WeatherPage::Radar;
    weatherPageChangedMs = millis();
    return;
  } else {
    weatherPage = WeatherPage::Now;
  }
  weatherPageChangedMs = now;
  if (displayedWeatherJson.isEmpty()) {
    matrix.clearScreen();
    drawLabel("WEATHER", 4, 20, radar_display::bright, 1);
    drawLabel("WAITING", 4, 31, radar_display::pale, 1);
  } else if (drawWeatherCard(displayedWeatherJson)) {
    Serial.printf("Weather page: %s\n", pageName);
  }
}

void updateFlightPage(unsigned long now) {
  if (!matrixReady || weatherMode || !cardDisplayed || !radarFrame.getBuffer()) {
    return;
  }
  const auto duration = showingFlightMap ? flightMapMs : flightDetailMs;
  if (now - flightPageChangedMs < duration) {
    return;
  }
  if (showingFlightMap) {
    showingFlightMap = false;
    drawFlightCard(displayedCard);
    pollNow = true;
  } else if (WiFi.status() == WL_CONNECTED) {
    showingFlightMap = loadFlightMap();
  }
  flightPageChangedMs = millis();
}

void updateAnimation(unsigned long now) {
  if (!matrixReady || now - lastAnimationMs < animationIntervalMs) {
    return;
  }
  lastAnimationMs = now;
  const uint32_t tick = now / animationIntervalMs;
  if (weatherMode) {
    if (weatherPage == WeatherPage::Radar) {
      drawWeatherRadar(now, tick);
    } else if (weatherPage == WeatherPage::Playback) {
      const int index = playbackIndex(now);
      if (index != forecastHourIndex) {
        drawForecastPlayback(index);
      }
      drawForecastIcon(tick);
      constexpr int columnWidth = displayWidth / forecastColumns;
      const unsigned long progress = (now - weatherPageChangedMs) % forecastHourIntervalMs;
      const int playhead = index * columnWidth + progress * (columnWidth - 3) / forecastHourIntervalMs;
      matrix.drawFastHLine(2, 44, forecastCount * columnWidth - 2, matrix.color565(32, 57, 77));
      matrix.drawFastHLine(playhead + 2, 44, 3, matrix.color565(109, 229, 247));
    } else if (weatherPage == WeatherPage::Now && !displayedWeatherJson.isEmpty() && weatherFrame.getBuffer()) {
      animation::drawWeather(weatherFrame, weatherScene, weatherDaylight, tick);
      matrix.drawRGBBitmap(panelCount == 1 ? 44 : 54, panelCount == 1 ? 0 : 4,
                           weatherFrame.getBuffer(), weatherFrame.width(), weatherFrame.height());
    }
  } else if (showingFlightMap) {
    radar_display::drawTraffic(radarFrame, flightTargets, flightTargetCount, displayedCard.callsign, tick);
    matrix.drawRGBBitmap(0, 10, radarFrame.getBuffer(), radarFrame.width(), radarFrame.height());
  } else if (cardDisplayed && !displayedCard.iconPath.isEmpty() && planeFrame.getBuffer()) {
    animation::drawPlane(planeFrame, tick);
    matrix.drawRGBBitmap(panelCount == 1 ? 32 : 2, panelCount == 1 ? 20 : 33,
                         planeFrame.getBuffer(), planeFrame.width(), planeFrame.height());
  }
}

void setup() {
  Serial.begin(115200);
  pinMode(modeButtonPin, INPUT_PULLUP);
  matrixReady = beginMatrix();
  if (matrixReady) {
    drawStartupPattern();
    Serial.printf("HUB75 ready: %dx%d\n", matrix.width(), matrix.height());
  }
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(wifiSsid, wifiPassword);
  lastWifiAttemptMs = millis();
  Serial.println("Waiting for Wi-Fi...");
}

void loop() {
  delay(10);
  const unsigned long now = millis();
  checkModeButton(now);
  updateWeatherPage(now);
  updateFlightPage(now);
  updateAnimation(millis());
  if (WiFi.status() != WL_CONNECTED) {
    if (wifiWasConnected) {
      wifiWasConnected = false;
      Serial.println("Waiting for Wi-Fi...");
    }
    if (now - lastWifiAttemptMs >= wifiRetryIntervalMs) {
      lastWifiAttemptMs = now;
      Serial.println("Retrying Wi-Fi...");
      WiFi.reconnect();
    }
    return;
  }

  if (!wifiWasConnected) {
    Serial.print("Wi-Fi connected. ESP32 IP: ");
    Serial.println(WiFi.localIP());
    if (useHttps && time(nullptr) < earliestValidTime) {
      configTime(0, 0, "time.google.com", "pool.ntp.org");
      Serial.println("Waiting for internet time for HTTPS...");
    }
    wifiWasConnected = true;
    pollNow = true;
  }
  lastWifiAttemptMs = now;
  if (useHttps && time(nullptr) < earliestValidTime) {
    return;
  }
  if (!weatherMode && showingFlightMap) {
    return;
  }

  const unsigned long interval = weatherMode && !displayedWeatherJson.isEmpty() ? weatherPollIntervalMs :
                                 (useHttps ? cloudPollIntervalMs : localPollIntervalMs);
  if (!pollNow && now - lastPollMs < interval) {
    return;
  }
  pollNow = false;
  lastPollMs = now;
  if (weatherMode) {
    updateWeather();
  } else {
    updateCurrentFlight();
  }
}
