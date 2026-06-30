# 🐾 PopFoody — ESP32 Pet Food Dispenser + Web Interface

An ESP32-controlled pet food dispenser with a built-in Wi-Fi web page. Open the
device's IP address in any browser on the same network to:

- See the **live bowl weight** and **ultrasonic distance**
- Press buttons to **pour & serve**, run the **actuator**, **retract** the bowl,
  run the **stepper**, weigh, or read distance
- **Add RFID chips** and **arm a scan** so a recognized chip dispenses food
- Browse the **transaction history** and watch a **live log console**

The serial command interface still works exactly as before — the web buttons
just enqueue the same commands.

## Hardware

| Part | Purpose | Pins |
|------|---------|------|
| Stepper driver | pours food | DIR=4, STEP=13 |
| 2-relay module | linear actuator (extrude/retract bowl) | IN1=16, IN2=17 (active-LOW) |
| HX711 + load cell | weighs the bowl | DOUT=18, SCK=19 |
| HC-SR04 | distance sensor | TRIG=25, ECHO=26 ⚠️ |
| RC522 RFID | chip reader (SPI) | SCK=14, MISO=32, MOSI=27, SS=33, RST=21 |

> ⚠️ The HC-SR04 **ECHO** pin is 5 V — run it through a voltage divider down to
> ~3.3 V before the ESP32. The RC522 is **3.3 V only**, never 5 V.

## Software setup (Arduino IDE)

1. Install the **ESP32 board package** (Boards Manager → "esp32" by Espressif).
2. Install these libraries (Library Manager / GitHub):
   - `HX711_ADC` (Olav Kallhovd)
   - `MFRC522` (RFID)
   - `ESPAsyncWebServer` (me-no-dev)
   - `AsyncTCP` (me-no-dev) — required by ESPAsyncWebServer on ESP32
   - `SPI`, `WiFi`, `Preferences` ship with the ESP32 core
3. Open the `popfoody/` folder (`popfoody.ino` + `webpage.h` must stay together).
4. **Edit your Wi-Fi credentials** near the top of `popfoody.ino`:
   ```cpp
   const char* WIFI_SSID = "YOUR_WIFI_NAME";
   const char* WIFI_PASS = "YOUR_WIFI_PASSWORD";
   ```
   Optionally set `GMT_OFFSET_SEC` for your timezone so transaction timestamps
   show local time.
5. Select your ESP32 board + port and **Upload**.

## Using it

1. Open the **Serial Monitor** at **115200 baud** after flashing. It prints the
   assigned IP address, e.g. `Open http://192.168.1.42 in a browser.`
2. Browse to that IP on a phone/laptop on the **same Wi-Fi**. The page updates
   live (polls once per second).
3. The hostname is set to `popfoody`, so `http://popfoody.local` may also work
   if your network supports mDNS.

### Web API (if you want to script it)

| Method | Endpoint | Notes |
|--------|----------|-------|
| GET  | `/` | the web page |
| GET  | `/api/status` | JSON: weight, distance, busy, armed, status, log[], tags[] |
| GET  | `/api/transactions` | JSON array, newest first |
| POST | `/api/command?cmd=set%2050` | enqueue a command (URL-encoded) |

Commands accepted by `cmd`: `set <g>`, `add`, `scan <g>`, `cancel`, `act`,
`retract`, `step`, `weigh`, `read` — identical to the serial commands.

## Notes & limits

- **Saved RFID chips persist** across reboots (stored in NVS/Preferences).
  Transaction history lives in RAM (last 30) and resets on power cycle.
- While a blocking action runs (pouring, 20 s stepper, actuator), the web
  buttons are disabled and the status shows what it's doing; live pour progress
  still streams to the weight display and log. `Cancel` always works.
- Only the **station (STA)** mode is implemented — the ESP32 joins your existing
  Wi-Fi. If it can't connect, the web UI is unavailable but serial still works.
