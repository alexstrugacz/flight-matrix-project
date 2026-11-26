# Assemble and bring up Flight Matrix

Use the Waveshare **ESP32-S3-RGB-Matrix** controller, two Waveshare **P2.5 64×64 HUB75** panels, two regulated **5 V / 5 A** adapters with matching screw-terminal barrel sockets, and a USB-C **data** cable. You also need the panel power leads, one 16-pin ribbon to link the two panels, a small screwdriver, a multimeter and a wire stripper if the leads have fork terminals. Each panel is 160 × 160 mm and calls for 5 V / 4 A through its VH4 power connector. The finished display is 320 × 160 mm before any frame. [Waveshare panel specifications](https://docs.waveshare.com/RGB-Matrix-Px-64x64#specifications) · [Controller ports and buttons](https://docs.waveshare.com/ESP32-S3-RGB-Matrix)

## 1. Start the local mock API

Run this from the project directory on the Mac and leave the terminal open.

```sh
python3 api/server.py --host 0.0.0.0
```

On the same Mac, open [the mock flight](http://127.0.0.1:8000/api/current-flight). It should show `UAL123` and `"source": "mock"`. In **System Settings → Wi-Fi → Details → TCP/IP**, get the Mac's IPv4 address. On your phone, join the same home network and open `http://MAC_IP:8000/api/current-flight`, substituting that address. This tests the path the ESP32 needs. Use the Wi-Fi LAN address in the sketch. If only the Mac can reach it, check whether macOS prompted to allow incoming Python connections and whether the Wi-Fi is a guest network with client isolation.

## 2. Flash the controller by itself

1. In `firmware/flight_matrix/`, create `secrets.h` by copying `secrets.example.h` if you haven't already. Set `wifiSsid` and `wifiPassword` for your 2.4 GHz network and set `flightApiUrl` to the exact HTTP URL you tested on your phone. The file is Git-ignored.
2. Open `firmware/flight_matrix/flight_matrix.ino` in Arduino IDE. Set `panelCount = 1` near the top of the sketch.
3. In Preferences, add `https://espressif.github.io/arduino-esp32/package_esp32_index.json` to **Additional Boards Manager URLs** if needed. Install **esp32 by Espressif Systems 3.3.7** in Boards Manager. In Library Manager install **ArduinoJson 7.4.3**, **ESP32 HUB75 LED MATRIX PANEL DMA Display 3.1.0**, and **Adafruit GFX Library 2.0.0** with their dependencies. [Arduino-ESP32 installation](https://docs.espressif.com/projects/arduino-esp32/en/latest/installing.html) · [HUB75 library](https://github.com/mrcodetastic/ESP32-HUB75-MatrixPanel-DMA/tree/3.1.0)
4. Plug the controller directly into the Mac with the USB-C data cable. Select the new port under **Tools → Port**, apply the settings below, and click **Upload**. If no port appears, hold **BOOT**, tap **RST**, release **BOOT**, and select the port that appears. Tap **RST** after upload if the sketch stays in download mode. [Waveshare programming guide](https://docs.waveshare.com/ESP32-S3-RGB-Matrix/Instructions-For-Use#usb-download-precautions-important)
5. Open Serial Monitor at **115200 baud**. Look for `Wi-Fi connected. ESP32 IP:`, the mock JSON, and `Drew flight card: UAL123`. Seeing the card message confirms the ESP32 downloaded and drew the image in memory. The next step verifies the LEDs.

| Arduino Tools setting | Value |
| --- | --- |
| Board | ESP32S3 Dev Module |
| USB Mode | Hardware CDC and JTAG |
| USB CDC On Boot | Enabled |
| Upload Mode | UART0 / Hardware CDC |
| Flash Mode | **OPI 80MHz** |
| Flash Size | 32MB (256Mb) |
| Partition Scheme | 32M Flash (4.8MB APP/22MB FATFS) |
| PSRAM | OPI PSRAM |

## 3. Wire and test panel 1

1. Unplug the controller USB and **both** panel adapters from power. Lay panel 1 LED-side down on a clean, soft surface. Find its HUB75 input, output and four-pin power socket on the back. Follow the PCB's `IN`/`OUT` markings or the data-direction arrows.
2. Check the adapter label for **5 V DC**. With the adapter's barrel plug inserted into the loose screw terminal and the panel disconnected, plug in the adapter and measure across the terminals. Put the red multimeter probe on `+` and the black probe on `-`. Expect about **+5 V**. If you see a negative reading or the wrong voltage, unplug the adapter and resolve the polarity or part mismatch before connecting the panel. Repeat for the second adapter. [Waveshare polarity check](https://docs.waveshare.com/ESP32-S3-RGB-Matrix/WLED#2-safety-precautions)
3. Unplug the adapter again. The green terminal block clamps wires in the two rectangular openings at its end. The screws on top open and close those clamps. If your panel lead ends in U-shaped metal forks, use a wire stripper to cut off the forks and expose about 5 mm of copper on each wire. Leave the white panel plug intact. Loosen both screws, then insert the lead's **VCC/+5V** wire into **+** and its **GND** wire into **−**. On the expected lead, red is VCC and black is GND. Confirm against the panel markings. Tighten the screws on the copper, check for exposed strands, and tug each wire gently. Seat the keyed VH4 plug in panel 1's power socket.
4. Turn the controller over. The black socket with **two rows of eight holes** on its underside is the HUB75 connector. Seat that socket straight onto panel 1's **IN** pins (`JIN` on some panels), with the blue board and its **BOOT** and **RESET** buttons facing out. Match the orientation in [Waveshare's direct-mount photo](https://docs.waveshare.com/ESP32-S3-RGB-Matrix#interface-introduction) and stop if it takes force or any pins sit outside the socket. If you need the controller mounted elsewhere, use a straight-through **2×8 male-to-female HUB75 extension**. The USB cable powers the controller and adapter 1 powers the panel.
5. Set the panel upright. Plug in the panel adapter, then connect the controller USB. You should see a border, red, green and blue blocks, and **PANEL 1**. When the ESP32 reaches the server, it should switch to a United globe and `ORD>SFO`. The test pattern can transition quickly. Stop the API and reset the controller if you need the pattern to stay on.

## 4. Add panel 2 and mount the display

1. Unplug controller USB and both adapters. Set the panels side by side with the same orientation and **panel 1 on the left as you look at the LEDs**. From the back, that puts panel 1 on your right.
2. Leave the controller seated on panel 1 **IN**. Run the 16-pin ribbon with a keyed plug at each end from panel 1 **OUT** into panel 2 **IN**. Wire adapter 2 to panel 2's power lead using the same polarity check and terminal steps. Keep the adapter **+5 V** outputs separate. The HUB75 ribbon carries the common signal ground. If a supplied power lead has a spare plug, secure it away from the PCB.
3. Power both panels, reconnect the controller to the Mac, change `panelCount` back to **2**, and upload. Expect **PANEL 1** on the left, **PANEL 2** on the right, and then one flight card across both panels. Recheck the chain order if the numbers appear reversed.
4. After the bench test, unplug all power. Fasten the panels through their existing mounting points to a rigid backer with spacers or standoffs. Test screw depth before tightening so the screws cannot reach a PCB or bottom out. Keep the rear electronics and terminals clear of metal, leave space behind the panels for airflow and plugs, and secure the cables to take strain off the connectors. For standalone power, use a 5 V USB charger for the controller and keep the two dedicated panel adapters.

```text
Data:  ESP32 socket → [IN  Panel 1  OUT] ── ribbon ──► [IN  Panel 2]
Power: USB → ESP32       5 V adapter 1 → VH4    5 V adapter 2 → VH4
Front:                         LEFT                    RIGHT
```

## 5. Switch from mock to real flights

Stop the mock server with **Control-C** and restart it on the same port.

```sh
python3 api/server.py --host 0.0.0.0 --live
```

The default is Chicago O'Hare within 75 nautical miles. Override it with `--lat`, `--lon`, and `--radius-nm` if needed. The ESP32 uses the same URL and picks up the next response automatically. You can move the server to the [Windows desktop](../README.md#run-the-live-api-on-the-windows-desktop) or [Render](deployment.md) by updating `flightApiUrl` in `secrets.h` and uploading again.

For everyday use, move the controller's USB cable from the Mac to a 5 V USB wall charger and keep the cable connected to the controller port labeled **USB**. Keep each panel on its own 5 V adapter. The ESP32 fetches cards over Wi-Fi, so keep the local API host awake and on the same network.

Tap **BOOT** while the display is running to switch between flights and weather. The display starts in flight mode after power-up. The flight card shows a moving plane and contrail. Weather switches between current conditions and the hourly forecast every ten seconds. The current conditions icon changes with the weather and uses a moon for clear or partly cloudy skies after dark.

| Symptom | Check |
| --- | --- |
| No new Arduino port | Use a known USB data cable, connect directly, and use **BOOT** + **RST**. |
| Upload succeeds, but the board keeps resetting | Check **OPI 80MHz** for flash, 32 MB flash and **OPI PSRAM**. |
| Wi-Fi connects, but requests fail | Test the exact LAN URL from the phone. Check the Mac's current IP, the terminal running Python, and the firewall. |
| Serial says it drew a card, but a panel is dark | Power off everything. Check +5 V and ground, and verify the controller socket is fully seated on **IN** in the orientation shown by Waveshare. |
| Only the second panel stays dark | Check adapter 2 and the **panel 1 OUT → panel 2 IN** ribbon. Confirm firmware uses `panelCount = 2`. |
| Rows are scrambled or the last column is missing | Confirm the panel is 64×64 and 1/32 scan, and inspect the panel driver's IC marking. Some FM6126A revisions need driver initialization or a clock phase change. [HUB75 panel troubleshooting](https://github.com/mrcodetastic/ESP32-HUB75-MatrixPanel-DMA/tree/3.1.0) |
| Pattern stays on with HTTP 503 | The server is warming up or the upstream flight feed failed. In mock mode, a 503 points to a different server. |
