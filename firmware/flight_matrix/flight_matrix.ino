#include <ArduinoJson.h>
#include <ESP32-HUB75-MatrixPanel-I2S-DMA.h>
#include <HTTPClient.h>
#include <NetworkClient.h>
#include <NetworkClientSecure.h>
#include <StreamString.h>
#include <WiFi.h>
#include <time.h>

#include "secrets.h"

constexpr unsigned long localPollIntervalMs = 5000;
constexpr unsigned long cloudPollIntervalMs = 30000;
constexpr unsigned long wifiRetryIntervalMs = 15000;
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
constexpr int maxFlightBytes = 4096;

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

  bool operator==(const FlightCard& other) const {
    return iconPath == other.iconPath && airline == other.airline && route == other.route &&
           aircraftType == other.aircraftType && callsign == other.callsign &&
           originName == other.originName && destinationName == other.destinationName;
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

bool fetchFlight(FlightCard& card) {
  StreamString body;
  if (!fetchBody(flightApiUrl, "application/json", maxFlightBytes, body)) {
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

  const char* origin = flight["origin"] | "";
  const char* destination = flight["destination"] | "";
  if (origin[0] || destination[0]) {
    card.route = origin[0] ? origin : "---";
    card.route += '>';
    card.route += destination[0] ? destination : "---";
  }
  return true;
}

bool fetchIcon(const String& iconPath, uint8_t (&pixels)[iconByteCount]) {
  // Keep the scheme, host and port from flightApiUrl, then attach the icon path.
  String iconUrl = flightApiUrl;
  const int pathStart = iconUrl.indexOf('/', iconUrl.indexOf("://") + 3);
  if (pathStart >= 0) {
    iconUrl.remove(pathStart);
  }
  iconUrl += iconPath;

  StreamString body;
  if (!fetchBody(iconUrl, "application/octet-stream", iconByteCount, body)) {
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
    drawLabel(card.route.isEmpty() ? String("NO ROUTE") : card.route, 8, 44, white, 1);
    drawLabel(card.aircraftType.isEmpty() ? card.callsign : card.aircraftType, 8, 54, muted, 1);
    return;
  }

  constexpr int textX = 36;
  drawLabel(card.airline, textX, 6, blue, 1);
  if (card.route.isEmpty()) {
    drawLabel("ROUTE UNKNOWN", textX, 21, muted, 1);
  } else {
    const uint8_t routeScale = card.route.length() * 12 <= displayWidth - textX - 2 ? 2 : 1;
    drawLabel(card.route, textX, routeScale == 2 ? 17 : 21, white, routeScale);
  }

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

void setup() {
  Serial.begin(115200);
  matrixReady = beginMatrix();
  if (matrixReady) {
    drawStartupPattern();
    Serial.printf("HUB75 ready: %dx%d\n", matrix.width(), matrix.height());
  }
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(wifiSsid, wifiPassword);
  lastWifiAttemptMs = millis();
}

void loop() {
  const unsigned long now = millis();
  if (WiFi.status() == WL_CONNECTED) {
    if (!wifiWasConnected) {
      Serial.print("Wi-Fi connected. ESP32 IP: ");
      Serial.println(WiFi.localIP());
      if (useHttps && time(nullptr) < earliestValidTime) {
        configTime(0, 0, "time.google.com", "pool.ntp.org");
      }
      wifiWasConnected = true;
    }
    lastWifiAttemptMs = now;
    if (useHttps && time(nullptr) < earliestValidTime) {
      Serial.println("Waiting for internet time for HTTPS...");
      delay(localPollIntervalMs);
      return;
    }
    updateCurrentFlight();
    delay(useHttps ? cloudPollIntervalMs : localPollIntervalMs);
    return;
  } else {
    wifiWasConnected = false;
    Serial.println("Waiting for Wi-Fi...");
    if (now - lastWifiAttemptMs >= wifiRetryIntervalMs) {
      lastWifiAttemptMs = now;
      Serial.println("Retrying Wi-Fi...");
      WiFi.reconnect();
    }
  }
  delay(localPollIntervalMs);
}
