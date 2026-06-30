#include <HX711_ADC.h>
#include <SPI.h>
#include <MFRC522.h>
#include <WiFi.h>
#include <ESPAsyncWebServer.h>   // me-no-dev/ESPAsyncWebServer
#include <AsyncTCP.h>            // me-no-dev/AsyncTCP
#include <Preferences.h>        // NVS — persist saved chips
#include <time.h>
#include "webpage.h"

// ========================================================
//  PET FOOD DISPENSER  (PopFoody) + Wi-Fi web interface
//  - Stepper  : pours food
//  - Actuator : extrudes bowl to the pet (via 2-relay module)
//  - HX711    : weighs food in the bowl
//  - HC-SR04  : ultrasonic distance sensor
//  - RC522    : RFID chip reader
//
//  Web UI (served at the ESP32's IP, port 80):
//    - live bowl weight + distance + status
//    - buttons for every action (mirrors the serial commands)
//    - add/arm RFID chips, view saved chips
//    - transaction history + live log console
//
//  Serial commands still work too (115200 baud, Newline ending):
//    set <grams> | add | scan <grams> | cancel | act | retract |
//    step | weigh | read
// ========================================================

// ---------- Wi-Fi credentials (EDIT THESE) ----------
const char* WIFI_SSID = "YOUR_WIFI_NAME";
const char* WIFI_PASS = "YOUR_WIFI_PASSWORD";
const char* HOSTNAME  = "popfoody";

// ---------- NTP (for transaction timestamps) ----------
const char* NTP_SERVER = "pool.ntp.org";
const long  GMT_OFFSET_SEC      = 0;     // set your timezone offset in seconds
const int   DAYLIGHT_OFFSET_SEC = 0;     // and DST offset if you use it

// ---------- Stepper pins ----------
const int dirPin  = 4;   // direction
const int stepPin = 13;  // step

// ---------- Relay (linear actuator) pins ----------
const int RELAY_A = 16;  // IN1
const int RELAY_B = 17;  // IN2

// ---------- HX711 load cell pins ----------
const int HX711_dout = 18;
const int HX711_sck  = 19;
HX711_ADC LoadCell(HX711_dout, HX711_sck);

// ---------- Ultrasonic (HC-SR04) pins ----------
const int trigPin = 25;
const int echoPin = 26;   // Echo MUST go through a voltage divider to ~3.3V

// ---------- RC522 RFID pins (SPI) ----------
const int RFID_SCK  = 14;
const int RFID_MISO = 32;
const int RFID_MOSI = 27;
const int RFID_SS   = 33;   // SS / SDA
const int RFID_RST  = 21;
MFRC522 mfrc522(RFID_SS, RFID_RST);   // RC522 VCC = 3.3V ONLY, never 5V

// ---------- Calibration value (from your calibration run) ----------
const float CAL_FACTOR = -2039.32;

// ---------- Safety: max time the stepper may pour before aborting ----------
const unsigned long MAX_DISPENSE_MS = 60000UL;  // 60 s — covers jams / empty hopper

// ---------- Saved RFID chips ----------
const int MAX_TAGS = 10;
String knownTags[MAX_TAGS];
int tagCount = 0;

// ---------- Scan-arming state ----------
bool  scanArmed = false;
float scanTargetGrams = 0;

// ========================================================
//  Shared state for the web layer
//  The async web server runs in a different FreeRTOS task than loop().
//  Scalars below are read by handlers and written by loop()/actions;
//  on a 32-bit MCU these word accesses are atomic enough for status.
//  Lists/log/command-queue are guarded by g_lock.
// ========================================================
AsyncWebServer server(80);
Preferences    prefs;
// Guards the log ring, transaction ring, command queue, and status text.
// A FreeRTOS mutex (not portMUX) so we can safely allocate Strings while held.
SemaphoreHandle_t g_lock;
#define LOCK()   xSemaphoreTake(g_lock, portMAX_DELAY)
#define UNLOCK() xSemaphoreGive(g_lock)

volatile float g_weight   = 0;     // latest smoothed weight (g)
volatile float g_distance = -1;    // latest distance (in), -1 = no echo
volatile float g_target   = 0;     // active pour target (g), 0 = none
volatile bool  g_busy     = false; // a blocking action is running

String g_status = "idle";          // short status text (guarded)
String g_cmdQueue;                 // pending web commands, '\n' separated (guarded)

// ---------- Log ring buffer (mirrors Serial, shown in the web console) ----------
const int LOG_LINES = 30;
String g_log[LOG_LINES];
int    g_logCount = 0;             // total lines ever (guarded)

// ---------- Transaction ring buffer ----------
struct Txn {
  time_t ts;          // epoch seconds (0 if clock not yet synced)
  String type;        // "feed", "scan-feed", "actuator", "stepper", ...
  float  grams;       // -1 if not applicable
  String uid;         // chip UID for scan-feeds, else ""
};
const int MAX_TXN = 30;
Txn  g_txns[MAX_TXN];
int  g_txnCount = 0;  // total ever (guarded); newest = (count-1)

// ========================================================
//  Logging helpers
// ========================================================
void logLine(const String& s) {
  Serial.println(s);
  LOCK();
  g_log[g_logCount % LOG_LINES] = s;
  g_logCount++;
  UNLOCK();
}
void logLine(const char* s) { logLine(String(s)); }

void setStatus(const String& s) {
  LOCK();
  g_status = s;
  UNLOCK();
}

void addTxn(const String& type, float grams, const String& uid) {
  time_t now = time(nullptr);
  if (now < 100000) now = 0;     // clock not synced yet
  LOCK();
  Txn& t = g_txns[g_txnCount % MAX_TXN];
  t.ts = now; t.type = type; t.grams = grams; t.uid = uid;
  g_txnCount++;
  UNLOCK();
}

// ========================================================
//  Relay helpers (active-LOW)
// ========================================================
void setRelays(bool A_on, bool B_on) {
  digitalWrite(RELAY_A, A_on ? LOW : HIGH);
  digitalWrite(RELAY_B, B_on ? LOW : HIGH);
}
void stopBrake() { setRelays(false, false); }
void extend()    { setRelays(true,  false); }
void retract()   { setRelays(false, true ); }

void changeDirection(void (*nextfunc)()) {
  stopBrake();
  delay(150);   // dead-time before reversing
  nextfunc();
}

// ---------- One stepper pulse ----------
void stepOnce() {
  digitalWrite(stepPin, HIGH);
  delayMicroseconds(2000);
  digitalWrite(stepPin, LOW);
  delayMicroseconds(2000);
}

// ---------- Get a fresh smoothed weight ----------
float readWeight() {
  unsigned long start = millis();
  while (millis() - start < 250) {
    LoadCell.update();
  }
  float w = LoadCell.getData();
  g_weight = w;
  return w;
}

// ---------- Ultrasonic distance reading (inches) ----------
float readDistanceInches() {
  digitalWrite(trigPin, LOW);
  delayMicroseconds(2);
  digitalWrite(trigPin, HIGH);
  delayMicroseconds(10);
  digitalWrite(trigPin, LOW);

  long duration = pulseIn(echoPin, HIGH, 30000UL); // timeout ~5 m
  if (duration == 0) {
    g_distance = -1;
    return -1;   // no echo (out of range / nothing detected)
  }
  float d = duration / 148.0;   // round-trip microseconds -> inches
  g_distance = d;
  return d;
}

// ========================================================
//  RFID helpers
// ========================================================
String uidToString() {
  String s = "";
  for (byte i = 0; i < mfrc522.uid.size; i++) {
    if (mfrc522.uid.uidByte[i] < 0x10) s += "0";
    s += String(mfrc522.uid.uidByte[i], HEX);
  }
  s.toUpperCase();
  return s;
}

bool isKnownTag(String uid) {
  for (int i = 0; i < tagCount; i++) {
    if (knownTags[i] == uid) return true;
  }
  return false;
}

String waitForTag(unsigned long timeoutMs) {
  unsigned long start = millis();
  while (millis() - start < timeoutMs) {
    if (mfrc522.PICC_IsNewCardPresent() && mfrc522.PICC_ReadCardSerial()) {
      String uid = uidToString();
      mfrc522.PICC_HaltA();
      mfrc522.PCD_StopCrypto1();
      return uid;
    }
  }
  return "";
}

// ---------- Persist saved chips to NVS so they survive reboots ----------
void saveTags() {
  prefs.begin("popfoody", false);
  prefs.putInt("tagCount", tagCount);
  for (int i = 0; i < tagCount; i++) {
    prefs.putString(("tag" + String(i)).c_str(), knownTags[i]);
  }
  prefs.end();
}

void loadTags() {
  prefs.begin("popfoody", true);
  tagCount = prefs.getInt("tagCount", 0);
  if (tagCount > MAX_TAGS) tagCount = MAX_TAGS;
  for (int i = 0; i < tagCount; i++) {
    knownTags[i] = prefs.getString(("tag" + String(i)).c_str(), "");
  }
  prefs.end();
}

// ========================================================
//  Actions  (all blocking — they set g_busy while running)
// ========================================================
void runAddTag() {
  if (tagCount >= MAX_TAGS) {
    logLine("Tag list is full - can't add more.");
    return;
  }
  setStatus("waiting for chip…");
  logLine("ADD: hold a chip to the reader (10 s)...");
  String uid = waitForTag(10000);
  if (uid == "") {
    logLine("No chip detected. Add cancelled.");
    return;
  }
  if (isKnownTag(uid)) {
    logLine("Chip already saved: " + uid);
    return;
  }
  knownTags[tagCount] = uid;
  tagCount++;
  saveTags();
  logLine("Saved chip: " + uid);
  logLine("Total saved chips: " + String(tagCount));
}

void runActuatorCycle() {
  setStatus("actuator: extending…");
  logLine("Actuator: extending...");
  changeDirection(extend);
  delay(2000);                 // time to fully extend — adjust to your stroke
  stopBrake();
  delay(500);

  setStatus("actuator: retracting…");
  logLine("Actuator: retracting...");
  changeDirection(retract);
  delay(2500);                 // time to fully retract — adjust to your stroke
  stopBrake();
  logLine("Actuator: done.");
  addTxn("actuator", -1, "");
}

void runRetractOnly() {
  setStatus("retracting…");
  logLine("Actuator: retracting...");
  changeDirection(retract);
  delay(2500);
  stopBrake();
  logLine("Actuator: retract done.");
  addTxn("retract", -1, "");
}

void runStepperFor20s() {
  setStatus("stepper: 20 s…");
  logLine("Stepper: running 20s...");
  digitalWrite(dirPin, LOW);   // pour direction
  unsigned long start = millis();
  while (millis() - start < 20000UL) {
    stepOnce();
  }
  logLine("Stepper: done.");
  addTxn("stepper", -1, "");
}

// ---------- THE MAIN FEED ROUTINE ----------
// source: "feed" for manual, "scan-feed" for RFID-triggered; uid optional.
void runSetWeight(float targetGrams, const String& source, const String& uid) {
  g_target = targetGrams;
  setStatus("taring…");
  logLine("Feed cycle started. Target: " + String(targetGrams, 1) + " g");

  // 1) Zero the scale so we measure only the food we're about to pour.
  logLine("Taring scale...");
  LoadCell.tareNoDelay();
  while (!LoadCell.getTareStatus()) {
    LoadCell.update();
  }
  logLine("Tare complete. Pouring...");
  setStatus("pouring…");

  // 2) Pour: step the motor while watching the weight climb.
  digitalWrite(dirPin, LOW);   // pour direction
  float weight = 0;
  unsigned long startTime = millis();
  unsigned long lastPrint = 0;
  bool aborted = false;

  while (weight < targetGrams) {
    stepOnce();

    if (LoadCell.update()) {          // grab a new reading when one is ready
      weight = LoadCell.getData();
      g_weight = weight;              // live progress to the web UI
    }

    // live progress update (twice a second)
    if (millis() - lastPrint > 500) {
      logLine("  " + String(weight, 1) + " / " + String(targetGrams, 1) + " g");
      lastPrint = millis();
    }

    // safety timeout (jam, empty hopper, or threshold set too high)
    if (millis() - startTime > MAX_DISPENSE_MS) {
      aborted = true;
      break;
    }
  }

  // stepper stops here regardless
  if (aborted) {
    logLine("!! TIMEOUT - stopped pouring. Check hopper/jam or lower target.");
    setStatus("timeout — not served");
    addTxn(source + "-timeout", weight, uid);
    g_target = 0;
    return;   // do NOT serve a partial/failed bowl automatically
  }

  // 3) Let any food still falling settle, then take a final reading.
  setStatus("settling…");
  delay(5000);                 // 5-second settle pause after target reached
  float finalWeight = readWeight();
  logLine("Target reached. Poured ~" + String(finalWeight, 1) + " g.");

  // 4) Serve: extrude the bowl out to the pet.
  setStatus("serving…");
  logLine("Serving: extruding bowl...");
  changeDirection(extend);
  delay(2500);                 // adjust to your stroke length
  stopBrake();
  logLine("Done. Bowl served. (Send 'retract' to bring it back.)");

  addTxn(source, finalWeight, uid);
  g_target = 0;
}

// ========================================================
//  Command processing — single parser shared by serial + web
// ========================================================
void processCommand(String cmd) {
  cmd.trim();
  if (cmd.length() == 0) return;

  String lower = cmd;
  lower.toLowerCase();

  g_busy = true;

  if (lower.startsWith("set")) {
    String numPart = cmd.substring(3); numPart.trim();
    float target = numPart.toFloat();
    if (target > 0) runSetWeight(target, "feed", "");
    else            logLine("Usage: set <grams>, e.g. 'set 50'");

  } else if (lower == "add") {
    runAddTag();

  } else if (lower.startsWith("scan")) {
    String numPart = cmd.substring(4); numPart.trim();
    float g = numPart.toFloat();
    if (g > 0) {
      if (tagCount == 0) {
        logLine("No saved chips yet. Use 'add' first.");
      } else {
        scanTargetGrams = g;
        scanArmed = true;
        logLine("Armed. Present a saved chip to dispense " + String(g, 1) + " g. (send 'cancel' to abort)");
        setStatus("scan armed");
      }
    } else {
      logLine("Usage: scan <grams>, e.g. 'scan 50'");
    }

  } else if (lower == "cancel") {
    scanArmed = false;
    logLine("Scan disarmed.");
    setStatus("idle");

  } else if (lower == "act") {
    runActuatorCycle();

  } else if (lower == "retract") {
    runRetractOnly();

  } else if (lower == "step") {
    runStepperFor20s();

  } else if (lower == "weigh") {
    logLine("Current weight: " + String(readWeight(), 1) + " g");

  } else if (lower == "read") {
    float d = readDistanceInches();
    if (d < 0) logLine("Ultrasonic: no echo (out of range or nothing detected).");
    else       logLine("Distance: " + String(d, 1) + " inches");

  } else {
    logLine("Unknown command: " + cmd);
    logLine("Try: set, add, scan, cancel, act, retract, step, weigh, read");
  }

  g_busy = false;
  if (!scanArmed) setStatus("idle");
}

// ---------- Pull one queued web command (FIFO), or "" ----------
String dequeueCommand() {
  String out = "";
  LOCK();
  int nl = g_cmdQueue.indexOf('\n');
  if (nl >= 0) {
    out = g_cmdQueue.substring(0, nl);
    g_cmdQueue = g_cmdQueue.substring(nl + 1);
  }
  UNLOCK();
  return out;
}

void enqueueCommand(const String& cmd) {
  LOCK();
  g_cmdQueue += cmd;
  g_cmdQueue += '\n';
  UNLOCK();
}

// ========================================================
//  JSON helpers (built by hand to avoid extra deps)
// ========================================================
String jsonEscape(const String& s) {
  String o; o.reserve(s.length() + 4);
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '"' || c == '\\') { o += '\\'; o += c; }
    else if (c == '\n') o += "\\n";
    else if (c == '\r') {}
    else o += c;
  }
  return o;
}

String buildStatusJson() {
  String j = "{";
  j += "\"weight\":"   + String(g_weight, 1) + ",";
  j += "\"distance\":" + String(g_distance, 1) + ",";
  j += "\"target\":"   + String(g_target, 1) + ",";
  j += "\"busy\":"     + String(g_busy ? "true" : "false") + ",";
  j += "\"armed\":"    + String(scanArmed ? "true" : "false") + ",";
  j += "\"armGrams\":" + String(scanTargetGrams, 1) + ",";
  j += "\"ip\":\""     + WiFi.localIP().toString() + "\",";

  LOCK();
  String status = g_status;
  int logCount = g_logCount;
  int start = (logCount > LOG_LINES) ? (logCount - LOG_LINES) : 0;
  String logArr = "[";
  for (int i = start; i < logCount; i++) {
    if (i > start) logArr += ",";
    logArr += "\"" + jsonEscape(g_log[i % LOG_LINES]) + "\"";
  }
  logArr += "]";
  UNLOCK();

  j += "\"status\":\"" + jsonEscape(status) + "\",";
  j += "\"log\":" + logArr + ",";

  // saved tags
  String tagArr = "[";
  for (int i = 0; i < tagCount; i++) {
    if (i > 0) tagArr += ",";
    tagArr += "\"" + jsonEscape(knownTags[i]) + "\"";
  }
  tagArr += "]";
  j += "\"tags\":" + tagArr;

  j += "}";
  return j;
}

String buildTxnsJson() {
  LOCK();
  int count = g_txnCount;
  int shown = (count > MAX_TXN) ? MAX_TXN : count;
  // copy out under lock
  Txn snap[MAX_TXN];
  for (int i = 0; i < shown; i++) snap[i] = g_txns[(count - shown + i) % MAX_TXN];
  UNLOCK();

  String j = "[";
  // newest first
  for (int i = shown - 1, n = 0; i >= 0; i--, n++) {
    if (n > 0) j += ",";
    Txn& t = snap[i];
    j += "{";
    j += "\"ts\":"    + String((unsigned long)t.ts) + ",";
    j += "\"type\":\"" + jsonEscape(t.type) + "\",";
    j += "\"grams\":" + String(t.grams, 1) + ",";
    j += "\"uid\":\"" + jsonEscape(t.uid) + "\"";
    j += "}";
  }
  j += "]";
  return j;
}

// ========================================================
//  Web server routes
// ========================================================
void setupRoutes() {
  server.on("/", HTTP_GET, [](AsyncWebServerRequest* req) {
    req->send_P(200, "text/html", INDEX_HTML);
  });

  server.on("/api/status", HTTP_GET, [](AsyncWebServerRequest* req) {
    req->send(200, "application/json", buildStatusJson());
  });

  server.on("/api/transactions", HTTP_GET, [](AsyncWebServerRequest* req) {
    req->send(200, "application/json", buildTxnsJson());
  });

  // POST /api/command?cmd=set%2050  — enqueue a command for loop() to run.
  server.on("/api/command", HTTP_POST, [](AsyncWebServerRequest* req) {
    if (!req->hasParam("cmd")) { req->send(400, "application/json", "{\"error\":\"missing cmd\"}"); return; }
    String cmd = req->getParam("cmd")->value();
    // "cancel" is handled immediately so it works even while busy/armed.
    String lower = cmd; lower.trim(); lower.toLowerCase();
    if (lower == "cancel") {
      scanArmed = false;
      logLine("Scan disarmed.");
      if (!g_busy) setStatus("idle");   // leave status alone if mid-action
    } else {
      enqueueCommand(cmd);
    }
    req->send(200, "application/json", "{\"ok\":true}");
  });

  server.onNotFound([](AsyncWebServerRequest* req) {
    req->send(404, "text/plain", "Not found");
  });

  server.begin();
}

// ========================================================
//  Wi-Fi
// ========================================================
void connectWiFi() {
  WiFi.mode(WIFI_STA);
  WiFi.setHostname(HOSTNAME);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  logLine("Connecting to Wi-Fi: " + String(WIFI_SSID));

  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 20000UL) {
    delay(250);
  }
  if (WiFi.status() == WL_CONNECTED) {
    logLine("Wi-Fi connected. IP: " + WiFi.localIP().toString());
    configTime(GMT_OFFSET_SEC, DAYLIGHT_OFFSET_SEC, NTP_SERVER);
  } else {
    logLine("Wi-Fi FAILED — web UI unavailable. Check SSID/password.");
  }
}

// ========================================================
//  Setup
// ========================================================
void setup() {
  Serial.begin(115200);
  delay(10);

  g_lock = xSemaphoreCreateMutex();

  pinMode(dirPin, OUTPUT);
  pinMode(stepPin, OUTPUT);
  pinMode(RELAY_A, OUTPUT);
  pinMode(RELAY_B, OUTPUT);

  pinMode(trigPin, OUTPUT);
  pinMode(echoPin, INPUT);
  digitalWrite(trigPin, LOW);

  stopBrake();                 // safe default
  digitalWrite(dirPin, LOW);

  // HX711 startup
  logLine("Starting load cell...");
  LoadCell.begin();
  LoadCell.start(2000, true);  // 2 s stabilize + tare
  if (LoadCell.getTareTimeoutFlag() || LoadCell.getSignalTimeoutFlag()) {
    logLine("HX711 timeout - check wiring (dout=18, sck=19).");
  } else {
    LoadCell.setCalFactor(CAL_FACTOR);
    logLine("Load cell ready.");
  }

  // RC522 startup (custom SPI pins)
  SPI.begin(RFID_SCK, RFID_MISO, RFID_MOSI, RFID_SS);
  mfrc522.PCD_Init();
  logLine("RFID reader ready.");

  loadTags();
  logLine("Loaded " + String(tagCount) + " saved chip(s).");

  connectWiFi();
  setupRoutes();
  logLine("Web server started.");

  logLine("Ready. Open http://" + WiFi.localIP().toString() + " in a browser.");
  setStatus("idle");
}

// ========================================================
//  Main loop
// ========================================================
void loop() {
  // Keep the cached weight fresh for the web UI when idle.
  static unsigned long lastWeighMs = 0;
  static unsigned long lastDistMs  = 0;
  LoadCell.update();
  if (!g_busy && millis() - lastWeighMs > 300) {
    g_weight = LoadCell.getData();
    lastWeighMs = millis();
  }
  // Refresh distance occasionally (pulseIn is blocking, so keep it slow).
  if (!g_busy && millis() - lastDistMs > 2000) {
    readDistanceInches();
    lastDistMs = millis();
  }

  // --- typed serial commands ---
  if (Serial.available()) {
    String cmd = Serial.readStringUntil('\n');
    processCommand(cmd);
  }

  // --- queued web commands (one per loop pass) ---
  String webCmd = dequeueCommand();
  if (webCmd.length() > 0) {
    processCommand(webCmd);
  }

  // --- if armed, watch for a recognized chip ---
  if (scanArmed) {
    if (mfrc522.PICC_IsNewCardPresent() && mfrc522.PICC_ReadCardSerial()) {
      String uid = uidToString();
      mfrc522.PICC_HaltA();
      mfrc522.PCD_StopCrypto1();

      if (isKnownTag(uid)) {
        logLine("Recognized chip: " + uid);
        scanArmed = false;                 // disarm before dispensing
        g_busy = true;
        runSetWeight(scanTargetGrams, "scan-feed", uid);   // full feed + serve
        g_busy = false;
        setStatus("idle");
      } else {
        logLine("Unknown chip ignored: " + uid);
        // stays armed — waiting for a recognized chip
      }
    }
  }
}
