#include <ArduinoJson.h>
#include <ESP32-HUB75-MatrixPanel-I2S-DMA.h>
#include <Fonts/TomThumb.h>
#include <HTTPClient.h>
#include <NetworkClient.h>
#include <NetworkClientSecure.h>
#include <StreamString.h>
#include <WiFi.h>
#include <time.h>

#include "animations.h"
#include "secrets.h"

constexpr unsigned long localPollIntervalMs = 5000;
constexpr unsigned long cloudPollIntervalMs = 30000;
constexpr unsigned long weatherPollIntervalMs = 60000;
constexpr unsigned long weatherPageIntervalMs = 10000;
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
animation::WeatherScene weatherScene = animation::WeatherScene::Cloudy;
bool weatherDaylight = true;
bool weatherMode = false;
bool showingForecast = false;
bool forecastAvailable = false;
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

  if (!card.originName.isEmpty() || !card.destinationName.isEmpty()) {
    matrix.drawFastHLine(8, 42, displayWidth - 16, matrix.color565(40, 68, 84));
    drawLabel(card.originName, 8, 46, muted, 1);
    drawLabel(card.destinationName, 8, 55, muted, 1);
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

bool drawWeatherAhead(JsonArrayConst hourly) {
  constexpr int columns = panelCount == 1 ? 3 : 6;
  constexpr int columnWidth = displayWidth / columns;
  struct Hour {
    int time;
    int temperature;
    int chance;
  } hours[columns];
  int count = 0;
  for (JsonObjectConst point : hourly) {
    const int hour = point["hour"] | -1;
    if (hour < 0 || hour > 23 || !point["temperature_f"].is<int>()) {
      continue;
    }
    hours[count++] = {hour, point["temperature_f"].as<int>(), point["precip_chance_pct"] | -1};
    if (count == columns) {
      break;
    }
  }
  if (count == 0) {
    return false;
  }

  int low = hours[0].temperature;
  int high = low;
  for (int i = 1; i < count; ++i) {
    low = min(low, hours[i].temperature);
    high = max(high, hours[i].temperature);
  }

  const uint16_t blue = matrix.color565(145, 214, 255);
  const uint16_t white = matrix.color565(239, 244, 230);
  const uint16_t muted = matrix.color565(167, 184, 195);
  const uint16_t divider = matrix.color565(40, 68, 84);
  matrix.clearScreen();
  drawLabel(count == columns ? "NEXT " + String(count) + "H" : String("AHEAD"), 4, 2, blue, 1);
  if (panelCount == 2) {
    drawLabel("TEMP F/PREC%", 54, 2, muted, 1);
  }
  matrix.drawFastHLine(2, 11, displayWidth - 4, divider);
  matrix.drawFastHLine(2, 48, displayWidth - 4, divider);

  int previousY = 0;
  for (int i = 0; i < count; ++i) {
    const Hour& hour = hours[i];
    const int x = i * columnWidth + 2;
    const int center = x + columnWidth / 2 - 1;
    const int chartY = high == low ? 38 : 44 - (hour.temperature - low) * 12 / (high - low);
    const String time = String(hour.time % 12 == 0 ? 12 : hour.time % 12) + (hour.time < 12 ? "A" : "P");
    drawLabel(time, x, 14, muted, 1);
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
  return true;
}

bool drawWeatherCard(const String& body) {
  JsonDocument weather;
  const DeserializationError error = deserializeJson(weather, body.c_str(), body.length());
  const char* status = weather["status"] | "";
  if (error || strcmp(status, "weather") != 0) {
    Serial.println("Invalid weather card.");
    return false;
  }

  const JsonArrayConst hourly = weather["hourly"].as<JsonArrayConst>();
  forecastAvailable = hourly.size() > 0;
  if (showingForecast) {
    if (forecastAvailable && drawWeatherAhead(hourly)) {
      return true;
    }
    showingForecast = false;
    forecastAvailable = false;
  }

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
  const bool hadForecast = forecastAvailable;
  if (displayedWeatherJson != body && drawWeatherCard(body)) {
    displayedWeatherJson = body;
    if (!hadForecast && forecastAvailable) {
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
  showingForecast = false;
  weatherPageChangedMs = now;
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
  if (!matrixReady || !weatherMode || !forecastAvailable || now - weatherPageChangedMs < weatherPageIntervalMs) {
    return;
  }
  showingForecast = !showingForecast;
  weatherPageChangedMs = now;
  if (drawWeatherCard(displayedWeatherJson)) {
    Serial.printf("Weather page: %s\n", showingForecast ? "ahead" : "now");
  }
}

void updateAnimation(unsigned long now) {
  if (!matrixReady || now - lastAnimationMs < animationIntervalMs) {
    return;
  }
  lastAnimationMs = now;
  const uint32_t tick = now / animationIntervalMs;
  if (weatherMode) {
    if (!showingForecast && !displayedWeatherJson.isEmpty() && weatherFrame.getBuffer()) {
      animation::drawWeather(weatherFrame, weatherScene, weatherDaylight, tick);
      matrix.drawRGBBitmap(panelCount == 1 ? 44 : 54, panelCount == 1 ? 0 : 4,
                           weatherFrame.getBuffer(), weatherFrame.width(), weatherFrame.height());
    }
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
  updateAnimation(now);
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
