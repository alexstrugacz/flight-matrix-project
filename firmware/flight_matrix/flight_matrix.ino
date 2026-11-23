#include <HTTPClient.h>
#include <NetworkClient.h>
#include <WiFi.h>

#include "secrets.h"

constexpr unsigned long pollIntervalMs = 5000;
constexpr int requestTimeoutMs = 3000;

void printCurrentFlight() {
  NetworkClient client;
  HTTPClient http;
  http.setConnectTimeout(requestTimeoutMs);
  http.setTimeout(requestTimeoutMs);

  if (!http.begin(client, flightApiUrl)) {
    Serial.println("Could not open the flight API URL. Check secrets.h.");
    return;
  }

  const int status = http.GET();
  if (status == HTTP_CODE_OK) {
    Serial.println(http.getString());
  } else if (status < 0) {
    Serial.printf("Flight API request failed: %s\n", HTTPClient::errorToString(status).c_str());
  } else {
    Serial.printf("Flight API returned HTTP %d\n", status);
  }
  http.end();
}

void setup() {
  Serial.begin(115200);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(wifiSsid, wifiPassword);
}

void loop() {
  if (WiFi.status() == WL_CONNECTED) {
    printCurrentFlight();
  } else {
    Serial.println("Waiting for Wi-Fi...");
  }
  delay(pollIntervalMs);
}
