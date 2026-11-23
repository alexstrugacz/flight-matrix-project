# Flight Matrix

A Wi-Fi flight display for a Waveshare ESP32-S3 RGB Matrix driver and two 64×64 P2.5 HUB75 panels. The panels will form a 128×64 display. The ESP32 will poll a small API for the flight to display.

## Run the mock API

From the repo root, start the server with Python 3. It uses the standard library.

```sh
python3 api/server.py
```

In another terminal, fetch the sample flight.

```sh
curl --fail --silent --show-error http://127.0.0.1:8000/api/current-flight
```

`GET /api/current-flight` returns the same sample on every request.

```json
{
  "callsign": "UAL123",
  "origin": "ORD",
  "destination": "SFO",
  "altitude_ft": 28000,
  "groundspeed_kt": 462
}
```

## Test Wi-Fi on the controller

1. Start the mock API with `python3 api/server.py --host 0.0.0.0` so the controller can reach it on your local network.
2. Copy `firmware/flight_matrix/secrets.example.h` to `firmware/flight_matrix/secrets.h`. Enter the 2.4 GHz Wi-Fi credentials and replace `192.168.1.100` with your Mac’s LAN IP. Git ignores `secrets.h`.
3. Open `firmware/flight_matrix/flight_matrix.ino` in Arduino IDE. Install **esp32 by Espressif Systems 3.3.7** and select **ESP32S3 Dev Module**. Use Waveshare’s settings for the board, including **USB CDC On Boot → Enabled**, **Flash Size → 32MB**, and **PSRAM → OPI PSRAM**. [Waveshare Arduino setup](https://docs.waveshare.com/ESP32-S3-RGB-Matrix/Arduino)
4. Upload and open Serial Monitor at **115200 baud**. The sketch requests the sample flight and prints the JSON about every five seconds.

## Bring up the panels

Run Waveshare’s matrix demo with one panel first, then test both panels in a chain. Once both panels work, add JSON parsing and draw a flight card using the mock response. Live aircraft selection and route lookup will live in the API. [Waveshare matrix demos](https://docs.waveshare.com/ESP32-S3-RGB-Matrix/Arduino#3-running-the-examples)
