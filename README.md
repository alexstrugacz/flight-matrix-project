# Flight Matrix

A Wi-Fi flight display for a Waveshare ESP32-S3 RGB Matrix driver and two 64×64 P2.5 HUB75 panels. The panels will form a 128×64 display. The ESP32 will poll a small API for the flight to display.

## Where to start

| File | What to read first |
| --- | --- |
| [`api/server.py`](api/server.py) | `do_GET()` answers requests for the current flight or an icon. |
| [`api/flights.py`](api/flights.py) | `flight_card()` defines the fields the board will read. `fetch_current()` fills them from the live feed. |
| [`assets/airlines.json`](assets/airlines.json) | Each airline has a color palette and 24 rows of 24 characters. Every character represents one LED. |
| [`api/airlines.py`](api/airlines.py) | `icon_pixels()` applies the palette, then `rgb565()` packs each pixel into two bytes for the board. |
| [`firmware/flight_matrix/flight_matrix.ino`](firmware/flight_matrix/flight_matrix.ino) | The ESP32 joins Wi-Fi, polls the API about every five seconds, and prints the current flight to Serial. |

## Run the API

From the repo root, start the sample server with Python 3. It uses the standard library and runs offline.

```sh
python3 api/server.py
```

In another terminal, fetch the sample flight.

```sh
curl --fail --silent --show-error http://127.0.0.1:8000/api/current-flight
```

`GET /api/current-flight` returns the same sample on every request.

To use nearby live aircraft, stop the sample server and run the following command. The default location is Chicago O’Hare.

```sh
python3 api/server.py --live --lat 41.9786 --lon -87.9048 --radius-nm 75
```

In live mode, a background thread fetches an ADS-B snapshot and sorts airborne aircraft from the supported airlines by distance. The three-letter callsign prefix identifies the airline. For example, `UAL123` selects United’s globe. ADS-B gives us the callsign and position. A separate adsbdb callsign lookup supplies the airport names and codes. Since a callsign can be reused, the server checks whether the position is geographically consistent with that route. It tries up to three nearby aircraft for a complete route, then falls back to the closest aircraft with blank route fields if none pass. [adsb.lol API](https://www.adsb.lol/docs/open-data/api) · [adsbdb callsign lookup](https://www.adsbdb.com/)

The server reuses one snapshot for five minutes, regardless of how often the board polls. That’s up to 288 position requests per day from one server, within adsb.lol’s documented 500-per-day anonymous limit per IP. If you have a key, export `ADSB_LOL_API_KEY` before starting Python. [adsb.lol quota and data license](https://www.adsb.lol/docs/open-data/api)

### Flight response

| Fields | What the board gets |
| --- | --- |
| `status`, `source`, `observed_at` | `flight` for a selected aircraft, plus `mock` or `adsb.lol` and the UTC position time if available. |
| `callsign`, `airline_icao`, `airline_name`, `aircraft_type` | For the sample, `UAL123`, `UAL`, `United`, `B738`. |
| `origin`, `destination`, `origin_name`, `destination_name`, `route_source` | IATA airport codes where available, otherwise ICAO codes. Route fields are `null` when lookup fails or the position fails the route check. |
| `origin_display_name`, `destination_display_name` | Short ASCII airport labels for the LEDs. The server abbreviates `International` and can use the airport's city when the full name is too wide. |
| `altitude_ft`, `groundspeed_kt`, `distance_nm` | Altitude in feet, speed in knots, distance from the configured point in nautical miles. Unavailable measurements are `null`. |
| `icon_url`, `icon_preview_url` | Paths relative to the same server for the matrix bitmap and the browser preview. |

Live mode also returns `200` with `status: "no_flight"` when there’s no matching aircraft, or `503` with `status: "warming_up"` or `"feed_unavailable"` while the feed loads or on an upstream error. These responses carry `status` and `source`.

### See the icons

With the server running, open [the American icon](http://127.0.0.1:8000/api/airline-icons/AAL.png), [the Delta icon](http://127.0.0.1:8000/api/airline-icons/DAL.png), or [the United icon](http://127.0.0.1:8000/api/airline-icons/UAL.png). The set covers American, Delta, United, Southwest, Alaska, JetBlue, Frontier, SkyWest, Air Canada, British Airways, Lufthansa, and Emirates. `GEN` is the generic plane icon. The drawings are pixel-art interpretations of airline marks and liveries.

The `.rgb565` version of each icon has 576 pixels in row order, starting at the top left. Each pixel uses 5 red bits, 6 green bits, and 5 blue bits, with the high byte first. The board receives exactly 1,152 bytes. A `.` in the source art becomes transparent in PNG and black in RGB565. Try changing one character in the United icon, restarting the server, and opening `UAL.png` again to see which pixel changed.

## Test Wi-Fi on the controller

1. Start the mock API with `python3 api/server.py --host 0.0.0.0` so the controller can reach it on your local network.
2. Copy `firmware/flight_matrix/secrets.example.h` to `firmware/flight_matrix/secrets.h`. Enter the 2.4 GHz Wi-Fi credentials and replace `192.168.1.100` with your Mac’s LAN IP. Git ignores `secrets.h`.
3. Open `firmware/flight_matrix/flight_matrix.ino` in Arduino IDE. Install **esp32 by Espressif Systems 3.3.7** and select **ESP32S3 Dev Module**. Use Waveshare’s settings for the board, including **USB CDC On Boot → Enabled**, **Flash Size → 32MB**, and **PSRAM → OPI PSRAM**. [Waveshare Arduino setup](https://docs.waveshare.com/ESP32-S3-RGB-Matrix/Arduino)
4. Upload and open Serial Monitor at **115200 baud**. The sketch requests the sample flight and prints the JSON about every five seconds.

## Bring up the panels

Run Waveshare’s matrix demo with one panel first, then test both panels in a chain. Once both panels work, add JSON parsing and draw a flight card using the mock response. [Waveshare matrix demos](https://docs.waveshare.com/ESP32-S3-RGB-Matrix/Arduino#3-running-the-examples)
