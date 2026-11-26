# Flight Matrix

A Wi-Fi flight display for a Waveshare ESP32-S3 RGB Matrix driver and two 64×64 P2.5 HUB75 panels. The two panels form a 128×64 display. The ESP32 polls a Python API for flight data and airline artwork.

- [Assemble, flash and test the display](docs/assembly.md)
- [Deploy the live API from GitHub with Render Free](docs/deployment.md)

## Where to start

| File | What to read first |
| --- | --- |
| [`api/server.py`](api/server.py) | `do_GET()` answers requests for the current flight or an icon. |
| [`api/flights.py`](api/flights.py) | `flight_card()` defines the fields the board will read. `fetch_cards()` builds the rotation from the live feed. |
| [`assets/airlines.json`](assets/airlines.json) | Each airline has a color palette and 24 rows of 24 characters. Every character represents one LED. |
| [`api/airlines.py`](api/airlines.py) | `icon_pixels()` applies the palette, then `rgb565()` packs each pixel into two bytes for the board. |
| [`firmware/flight_matrix/flight_matrix.ino`](firmware/flight_matrix/flight_matrix.ino) | `fetchFlight()` reads JSON, `updateCurrentFlight()` fetches a changed icon, and `drawFlightCard()` lays out the text and bitmap. |

## Run the API

From the repo root, start the sample server with Python 3. It uses the standard library and runs offline.

```sh
python3 api/server.py
```

In another terminal, fetch the sample flight. For the ESP32 to reach your computer, add `--host 0.0.0.0` when starting the server and use your computer's LAN IP in `secrets.h`.

```sh
curl --fail --silent --show-error http://127.0.0.1:8000/api/current-flight
```

`GET /api/current-flight` returns the same sample on every request.

To use nearby live aircraft, stop the sample server and run the following command. The default location is Chicago O’Hare.

```sh
python3 api/server.py --live --lat 41.9786 --lon -87.9048 --radius-nm 75
```

In live mode, a background thread fetches an ADS-B snapshot and ranks airborne aircraft from the supported airlines by distance from the configured center. The server cycles through up to ten distinct nearby flights, showing each for 30 seconds. The three-letter callsign prefix identifies the airline. For example, `UAL123` selects United’s globe. Live cards show callsign, aircraft type, altitude, groundspeed, and distance using ADS-B position data. The sample card includes an example origin and destination. [adsb.lol API](https://www.adsb.lol/docs/open-data/api)

The server reuses one snapshot for five minutes, regardless of how often the board polls. That’s up to 288 position requests per day from one server, within adsb.lol’s documented 500-per-day anonymous limit per IP. If you have a key, export `ADSB_LOL_API_KEY` before starting Python. [adsb.lol quota and data license](https://www.adsb.lol/docs/open-data/api)

### Flight response

| Fields | What the board gets |
| --- | --- |
| `status`, `source`, `observed_at` | `flight` for a selected aircraft, plus `mock` or `adsb.lol` and the UTC position time if available. |
| `callsign`, `airline_icao`, `airline_name`, `aircraft_type` | For the sample, `UAL123`, `UAL`, `United`, `B738`. |
| `origin`, `destination`, `origin_name`, `destination_name`, `route_source` | Route fields used by the sample card. Live ADS-B cards leave them blank. |
| `origin_display_name`, `destination_display_name` | Short ASCII airport labels for the LEDs. The server abbreviates `International` and can use the airport's city when the full name is too wide. |
| `altitude_ft`, `groundspeed_kt`, `distance_nm` | Altitude in feet, speed in knots, distance from the configured point in nautical miles. Unavailable measurements are `null`. |
| `icon_url`, `icon_preview_url` | Paths relative to the same server for the matrix bitmap and the browser preview. |

`GET /healthz` checks the HTTP process independently of the upstream flight feed.

Live mode also returns `200` with `status: "no_flight"` when the snapshot yields no matching aircraft, or `503` with `status: "warming_up"` or `"feed_unavailable"` while the feed loads or on an upstream error. These responses carry `status` and `source`.

### Weather mode

While the display is running, tap **BOOT** once to show the weather, and tap it again to return to flights. Weather alternates every ten seconds between current conditions and the next six hours. The current page shows the temperature, feels-like temperature, humidity, and wind, plus today's high, low, and peak hourly precipitation probability. The forecast page shows local hours, a temperature trend, and hourly precipitation chances. The weather uses the same configured area, rounded to two decimal places for the weather request. `GET /api/weather` returns the conditions and hourly forecast, with sample data when the server runs without `--live`. Weather data by [Open-Meteo](https://open-meteo.com/).

### See the icons

With the server running, open [the American icon](http://127.0.0.1:8000/api/airline-icons/AAL.png), [the Delta icon](http://127.0.0.1:8000/api/airline-icons/DAL.png), or [the United icon](http://127.0.0.1:8000/api/airline-icons/UAL.png). The set covers American, Delta, United, Southwest, Alaska, JetBlue, Frontier, SkyWest, Air Canada, British Airways, Lufthansa, and Emirates. `GEN` is the generic plane icon. The drawings are pixel-art interpretations of airline marks and liveries.

The `.rgb565` version of each icon has 576 pixels in row order, starting at the top left. Each pixel uses 5 red bits, 6 green bits, and 5 blue bits, with the high byte first. The board receives exactly 1,152 bytes. A `.` in the source art becomes transparent in PNG and black in RGB565. Try changing one character in the United icon, restarting the server, and opening `UAL.png` again to see which pixel changed.

## What the ESP32 does with the response

1. `fetchFlight()` parses the JSON into a `FlightCard`. `fetchIcon()` adds the card's `icon_url` path to the server address and reads exactly 1,152 bytes. A new flight on the same airline can reuse the bitmap already in memory.
2. `drawIcon()` loops through 24 rows and 24 columns. At row 1, column 0, we’ve already passed 24 pixels, so the next color starts at byte `2 × 24 = 48`. Its two bytes are `pixels[48]` and `pixels[49]`.
3. The server puts the high byte first. If the pair were `F8 00`, the left shift turns `0xF8` into `0xF800` and the bitwise OR adds `0x00` in the low byte. The finished value has red at 31, green at 0, and blue at 0.
4. `matrix.drawPixel(8, 9, color)` puts that color at column 8, row 9 on the panel. The library updates its display buffer. The ESP32’s DMA hardware keeps feeding the panel data while the sketch waits for the next Wi-Fi poll. [HUB75 driver](https://github.com/mrcodetastic/ESP32-HUB75-MatrixPanel-DMA/tree/3.1.0)

## Run the live API on the Windows desktop

The desktop can run the Python server on Windows. The setup script copies the API and artwork into `Program Files`, schedules it at startup under Windows' Local Service account, and allows inbound traffic on the local subnet on Private networks. [Task Scheduler service accounts](https://learn.microsoft.com/en-us/powershell/module/scheduledtasks/new-scheduledtaskprincipal) · [Windows Firewall rule settings](https://learn.microsoft.com/en-us/powershell/module/netsecurity/new-netfirewallrule)

1. Copy or extract the project onto the desktop. If Windows marks the script as a download, open its **Properties** and select **Unblock**. Install a **machine-wide Python 3.10 or newer** so Local Service can run it. For a python.org installer with a **Customize installation** screen, select **Install for all users**. [Python on Windows](https://docs.python.org/3/using/windows.html#the-full-installer) · [PowerShell script policy](https://learn.microsoft.com/en-us/powershell/module/microsoft.powershell.core/about/about_execution_policies/)
2. On the desktop, open PowerShell as Administrator in the project directory. Run the command below with the actual path to the installed `python.exe`. The installer starts the task, checks the API, and prints the desktop's LAN URL. Re-running it updates the task and installed files.

   ```powershell
   powershell.exe -NoProfile -ExecutionPolicy RemoteSigned -File .\deploy\install-windows-task.ps1 -PythonPath 'C:\Program Files\Python314\python.exe'
   ```

3. Open the printed URL from your Mac while both machines are on the same private network. Use that URL for `flightApiUrl` in your local `secrets.h` and upload the sketch. The task uses the same Chicago-area default as the Mac server. Pass `-Latitude`, `-Longitude`, and `-RadiusNm` to target a different area.
4. Set the desktop's sleep timeout to **Never** while plugged in. The monitor can turn off normally. Reserve the desktop's LAN IP in your router to keep the ESP32's URL stable across reboots. Stop the Mac's live server when the desktop takes over so only one server uses the upstream quota. [Windows sleep settings](https://support.microsoft.com/en-us/windows/experience/power-battery/power-settings-in-windows-11)

Check the task in Task Scheduler under **Flight Matrix API**, or run `Get-ScheduledTaskInfo -TaskName 'Flight Matrix API'` in PowerShell.

## Check outage recovery

The ESP32 retries Wi-Fi every 15 seconds while disconnected and resumes API polls when it gets an IP address. A failed API request leaves the last complete card on the display. When the Windows PC loses access to the live feed, the server retries after 30 seconds, then increases the delay up to five minutes for continued failures. A successful refresh restores the normal five-minute interval. The server honors longer `Retry-After` delays from the provider. [adsb.lol API limits](https://www.adsb.lol/docs/open-data/api)

Once the display works, stop **Flight Matrix API** in Task Scheduler and watch Serial report a request failure. Start the task again and watch the JSON return without rebooting the ESP32. To check Wi-Fi recovery independently, turn a test access point off and back on and watch for a new `Wi-Fi connected. ESP32 IP:` line.
