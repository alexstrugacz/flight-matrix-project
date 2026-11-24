#include <ArduinoJson.h>
#include <ESP32-HUB75-MatrixPanel-I2S-DMA.h>
#include <HTTPClient.h>
#include <NetworkClient.h>
#include <WiFi.h>

#include "secrets.h"

constexpr unsigned long pollIntervalMs = 5000;
constexpr unsigned long wifiRetryIntervalMs = 15000;
constexpr int requestTimeoutMs = 3000;
constexpr uint16_t panelWidth = 64;
constexpr uint16_t panelHeight = 64;
constexpr uint16_t panelCount = 2;  // Set to 1 for single-panel bring-up.
constexpr uint8_t panelBrightness = 64;
constexpr int displayWidth = panelWidth * panelCount;

constexpr int iconSize = 24;
constexpr int iconByteCount = iconSize * iconSize * 2;
constexpr int iconX = 8;
constexpr int iconY = 8;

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

MatrixPanel_I2S_DMA matrix;
bool matrixReady = false;
bool wifiWasConnected = false;
unsigned long lastWifiAttemptMs = 0;
bool cardDisplayed = false;
FlightCard displayedCard;
uint8_t displayedIcon[iconByteCount];

bool beginMatrix() {
  // GPIO numbers for the Waveshare board's onboard HUB75 connector.
  HUB75_I2S_CFG::i2s_pins pins = {
    4, 5, 6, 7, 15, 16,  // R1, G1, B1, R2, G2, B2
    18, 8, 3, 42, 9,     // A, B, C, D, E
    40, 2, 41           // LAT, OE, CLK
  };
  HUB75_I2S_CFG config(panelWidth, panelHeight, panelCount, pins);
  if (!matrix.begin(config)) {
    Serial.println("Could not start the HUB75 display.");
    return false;
  }
  matrix.setBrightness8(panelBrightness);
  matrix.setTextWrap(false);
  matrix.clearScreen();
  return true;
}

bool getResponse(HTTPClient& http, NetworkClient& client, const String& url) {
  http.setConnectTimeout(requestTimeoutMs);
  http.setTimeout(requestTimeoutMs);

  if (!http.begin(client, url)) {
    Serial.println("Could not open the server URL. Check flightApiUrl in secrets.h.");
    return false;
  }
  const int status = http.GET();
  if (status == HTTP_CODE_OK) {
    return true;
  }
  if (status < 0) {
    Serial.printf("Request failed: %s\n", HTTPClient::errorToString(status).c_str());
  } else {
    Serial.printf("Server returned HTTP %d\n", status);
  }
  return false;
}

bool fetchFlight(FlightCard& card) {
  NetworkClient client;
  HTTPClient http;
  if (!getResponse(http, client, flightApiUrl)) {
    return false;
  }
  const String body = http.getString();
  http.end();
  Serial.println(body);

  JsonDocument flight;
  const DeserializationError error = deserializeJson(flight, body);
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

  NetworkClient client;
  HTTPClient http;
  if (!getResponse(http, client, iconUrl)) {
    return false;
  }
  if (http.getSize() != iconByteCount) {
    Serial.printf("Expected %d icon bytes, got Content-Length %d\n", iconByteCount, http.getSize());
    return false;
  }

  const size_t received = http.getStream().readBytes(pixels, sizeof(pixels));
  http.end();
  if (received != sizeof(pixels)) {
    Serial.printf("Incomplete icon: received %u bytes\n", static_cast<unsigned>(received));
    return false;
  }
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
      wifiWasConnected = true;
    }
    lastWifiAttemptMs = now;
    updateCurrentFlight();
  } else {
    wifiWasConnected = false;
    Serial.println("Waiting for Wi-Fi...");
    if (now - lastWifiAttemptMs >= wifiRetryIntervalMs) {
      lastWifiAttemptMs = now;
      Serial.println("Retrying Wi-Fi...");
      WiFi.reconnect();
    }
  }
  delay(pollIntervalMs);
}
