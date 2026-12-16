/*
 * =========================================================================================
 * Project: Multi-Node Smart Agriculture & Precision Irrigation System (ELC4015)
 * Component: Node 3 - Central Edge Gateway & Master Controller
 * Microcontroller: ESP32 DevKit
 * Peripherals: 16x2 I2C LCD (0x27), Green/Yellow/Red status LEDs, emergency push-button
 * Protocol: MQTT 3.1.1 over Wi-Fi
 *
 * Role: aggregates Zone A / Zone B telemetry, runs the autonomous rule engine, dispatches
 * valve/pump commands, drives the local MMI and publishes a 5 s heartbeat that the field
 * nodes use as a dead-man signal.
 *
 * Rule priority (highest first):
 *   1. Emergency stop (button or cloud)            -> everything OFF immediately
 *   2. A field node is offline / stale             -> everything OFF (never act on stale data)
 *   3. Reservoir low (<15 %, released >=20 %)      -> everything OFF
 *      or ultrasonic fault
 *   4. MANUAL mode (dashboard override, auto-expires after MANUAL_TIMEOUT_MS)
 *   5. Rain interlock                              -> irrigation OFF
 *   6. Soil moisture hysteresis: start < 35 %, stop >= 65 %
 * Start sequence: valve first, then pump.  Stop sequence: pump first, then valve.
 * =========================================================================================
 */

#include <ArduinoJson.h>
#include <LiquidCrystal_I2C.h>
#include <PubSubClient.h>
#include <WiFi.h>
#include <Wire.h>
#include <esp_task_wdt.h>

// --- Network & MQTT Configuration ---
const char *WIFI_SSID = "Wokwi-GUEST";
const char *WIFI_PASSWORD = "";
const char *MQTT_BROKER = "broker.hivemq.com";
const int MQTT_PORT = 1883;
const char *MQTT_USER = "";
const char *MQTT_PASS = "";

const char *TOPIC_ZONE_A_TELEM = "smartagri_elc4015/zoneA/telemetry";
const char *TOPIC_ZONE_B_TELEM = "smartagri_elc4015/zoneB/telemetry";
const char *TOPIC_ZONE_A_STAT = "smartagri_elc4015/zoneA/status";
const char *TOPIC_ZONE_B_STAT = "smartagri_elc4015/zoneB/status";
const char *TOPIC_OVERRIDE = "smartagri_elc4015/gateway/override";
const char *TOPIC_ZONE_A_CMD = "smartagri_elc4015/zoneA/control";
const char *TOPIC_ZONE_B_CMD = "smartagri_elc4015/zoneB/control";
const char *TOPIC_GATEWAY_STAT = "smartagri_elc4015/gateway/telemetry"; // heartbeat
const char *TOPIC_GATEWAY_LWT = "smartagri_elc4015/gateway/status";

// --- Pins ---
#define LED_GREEN 19
#define LED_YELLOW 18
#define LED_RED 5
#define BTN_EMERG 15

// --- Thresholds / timing ---
const float SOIL_START_PCT = 35.0;
const float SOIL_STOP_PCT = 65.0;
const float TANK_CRITICAL_PCT = 15.0;
const float TANK_RECOVER_PCT = 20.0;
const unsigned long NODE_TIMEOUT_MS = 12000;     // node considered offline after 12 s
const unsigned long DECISION_PERIOD_MS = 1500;
const unsigned long CMD_RETRY_MS = 2500;
const unsigned long MANUAL_TIMEOUT_MS = 10UL * 60UL * 1000UL;
const unsigned long HEARTBEAT_MS = 5000;
const int WDT_TIMEOUT_S = 30;

WiFiClient espClient;
PubSubClient mqttClient(espClient);
LiquidCrystal_I2C lcd(0x27, 16, 2);

struct ZoneAData {
  float temp = NAN, hum = NAN, soilMoisture = 50.0, lightPct = 0.0;
  int valveState = 0;
  bool seen = false, statusOnline = true;
  unsigned long lastSeen = 0;
} zoneA;

struct ZoneBData {
  float temp = NAN, hum = NAN, reservoirLevel = 100.0, waterDepthCm = 0.0;
  int rainDetected = 0, pumpState = 0, alarmActive = 0, sensorFault = 0;
  bool seen = false, statusOnline = true;
  unsigned long lastSeen = 0;
} zoneB;

// --- Controller state ---
bool emergencyStop = false;
bool manualMode = false;
int manualValve = 0, manualPump = 0;
unsigned long manualSince = 0;
bool irrigating = false;        // soil-moisture hysteresis state
bool lowWaterLatched = false;   // tank hysteresis state
char statusText[17] = "SYSTEM READY";
char noteText[40] = "";
unsigned long lastDecisionRun = 0, lastDisplayCycle = 0, lastHeartbeat = 0;
unsigned long lastCmdA = 0, lastCmdB = 0, lastMqttAttempt = 0, lastWifiAttempt = 0;
int displayPage = 0;

// Button debounce
int lastButtonReading = HIGH, buttonState = HIGH;
unsigned long lastDebounceTime = 0;

bool nodeOnline(bool seen, bool statusOnline, unsigned long lastSeen) {
  return seen && statusOnline && (millis() - lastSeen < NODE_TIMEOUT_MS);
}
bool zoneAOnline() { return nodeOnline(zoneA.seen, zoneA.statusOnline, zoneA.lastSeen); }
bool zoneBOnline() { return nodeOnline(zoneB.seen, zoneB.statusOnline, zoneB.lastSeen); }

void setStatusLEDs(bool g, bool y, bool r) {
  digitalWrite(LED_GREEN, g);
  digitalWrite(LED_YELLOW, y);
  digitalWrite(LED_RED, r);
}

// --- Command dispatch: only (re)send when the node's reported state differs ---
void cmdValve(int state) {
  if (zoneA.valveState == state) return;
  if (millis() - lastCmdA < CMD_RETRY_MS) return;
  lastCmdA = millis();
  char buf[32];
  snprintf(buf, sizeof(buf), "{\"valve\":%d}", state);
  mqttClient.publish(TOPIC_ZONE_A_CMD, buf);
  Serial.printf("[Gateway -> Zone A] Valve %s\n", state ? "OPEN" : "CLOSE");
}
void cmdPump(int state) {
  if (zoneB.pumpState == state) return;
  if (millis() - lastCmdB < CMD_RETRY_MS) return;
  lastCmdB = millis();
  char buf[32];
  snprintf(buf, sizeof(buf), "{\"pump\":%d}", state);
  mqttClient.publish(TOPIC_ZONE_B_CMD, buf);
  Serial.printf("[Gateway -> Zone B] Pump %s\n", state ? "ON" : "OFF");
}

// Sequenced actuation. urgent = safety stop: no sequencing, everything off at once.
void applyDesired(bool wantValve, bool wantPump, bool urgent) {
  if (!wantPump) cmdPump(0);
  if (!wantValve && (urgent || zoneB.pumpState == 0)) cmdValve(0);
  if (wantValve) cmdValve(1);
  if (wantPump && zoneA.valveState == 1) cmdPump(1);   // pump only against an open valve
}

void setStatus(const char *s) { strncpy(statusText, s, 16); statusText[16] = 0; }

// --- Edge decision engine ---
void executeEdgeDecisions() {
  unsigned long now = millis();
  if (now - lastDecisionRun < DECISION_PERIOD_MS) return;
  lastDecisionRun = now;
  noteText[0] = 0;

  if (manualMode && now - manualSince > MANUAL_TIMEOUT_MS) {
    manualMode = false;
    Serial.println("[Gateway-Logic] Manual mode expired -> AUTO");
  }

  // Rule 1: emergency stop
  if (emergencyStop) {
    applyDesired(false, false, true);
    setStatusLEDs(false, false, true);
    setStatus("E-STOP ACTIVE");
    return;
  }

  // Rule 2: never act on stale data
  if (!zoneAOnline() || !zoneBOnline()) {
    applyDesired(false, false, true);
    setStatusLEDs(false, false, true);
    setStatus(!zoneAOnline() ? "ZONE A OFFLINE" : "ZONE B OFFLINE");
    snprintf(noteText, sizeof(noteText), "field node offline - irrigation halted");
    return;
  }

  // Rule 3: reservoir protection with hysteresis (also covers ultrasonic fault)
  if (zoneB.reservoirLevel < TANK_CRITICAL_PCT || zoneB.alarmActive || zoneB.sensorFault) lowWaterLatched = true;
  else if (zoneB.reservoirLevel >= TANK_RECOVER_PCT) lowWaterLatched = false;
  if (lowWaterLatched) {
    Serial.println("[Gateway-Logic] SAFETY LOCKOUT: reservoir low / sensor fault");
    applyDesired(false, false, true);
    setStatusLEDs(false, false, true);
    setStatus(zoneB.sensorFault ? "TANK SENSOR FLT" : "LOW WATER ALARM");
    return;
  }

  // Rule 4: manual override (safety rules above still win)
  if (manualMode) {
    bool v = manualValve == 1;
    bool p = manualPump == 1;
    if (p && !v) {
      p = false;
      snprintf(noteText, sizeof(noteText), "pump blocked: valve closed");
    }
    applyDesired(v, p, false);
    setStatusLEDs(false, v || p, false);
    setStatus("MANUAL MODE");
    return;
  }

  // Rule 5: rain interlock
  if (zoneB.rainDetected == 1) {
    Serial.println("[Gateway-Logic] RAIN INHIBIT");
    irrigating = false;
    applyDesired(false, false, false);
    setStatusLEDs(false, false, true);
    setStatus("RAIN - NO IRRIG");
    return;
  }

  // Rule 6: soil-moisture hysteresis
  if (zoneA.soilMoisture < SOIL_START_PCT) irrigating = true;
  else if (zoneA.soilMoisture >= SOIL_STOP_PCT) irrigating = false;
  applyDesired(irrigating, irrigating, false);
  if (irrigating) { setStatusLEDs(false, true, false); setStatus("IRRIGATING"); }
  else            { setStatusLEDs(true, false, false); setStatus("SYSTEM READY"); }
}

// --- MQTT callback ---
float numOr(JsonVariant v, float dflt) { return v.isNull() ? dflt : v.as<float>(); }

void mqttCallback(char *topic, byte *payload, unsigned int length) {
  StaticJsonDocument<512> doc;
  if (deserializeJson(doc, payload, length)) return;

  if (!strcmp(topic, TOPIC_ZONE_A_TELEM)) {
    zoneA.temp = numOr(doc["temperature_c"], NAN);
    zoneA.hum = numOr(doc["humidity_pct"], NAN);
    zoneA.soilMoisture = numOr(doc["soil_moisture_pct"], zoneA.soilMoisture);
    zoneA.lightPct = numOr(doc["light_pct"], 0.0);
    zoneA.valveState = doc["valve_state"] | 0;
    zoneA.seen = true; zoneA.statusOnline = true; zoneA.lastSeen = millis();
  } else if (!strcmp(topic, TOPIC_ZONE_B_TELEM)) {
    zoneB.temp = numOr(doc["temperature_c"], NAN);
    zoneB.hum = numOr(doc["humidity_pct"], NAN);
    zoneB.reservoirLevel = numOr(doc["reservoir_level_pct"], 0.0);  // null => treat as empty
    zoneB.waterDepthCm = numOr(doc["water_depth_cm"], 0.0);
    zoneB.rainDetected = doc["rain_detected"] | 0;
    zoneB.pumpState = doc["pump_state"] | 0;
    zoneB.alarmActive = doc["alarm_active"] | 0;
    zoneB.sensorFault = doc["sensor_fault"] | 0;
    zoneB.seen = true; zoneB.statusOnline = true; zoneB.lastSeen = millis();
  } else if (!strcmp(topic, TOPIC_ZONE_A_STAT)) {          // LWT: instant offline detection
    zoneA.statusOnline = strcmp(doc["status"] | "offline", "online") == 0;
  } else if (!strcmp(topic, TOPIC_ZONE_B_STAT)) {
    zoneB.statusOnline = strcmp(doc["status"] | "offline", "online") == 0;
  } else if (!strcmp(topic, TOPIC_OVERRIDE)) {
    if (doc.containsKey("emergency_stop")) {
      emergencyStop = (doc["emergency_stop"] | 0) == 1;
      Serial.printf("[Gateway <- Cloud] Emergency stop = %d\n", emergencyStop);
    }
    if (doc.containsKey("mode")) {
      manualMode = strcmp(doc["mode"] | "auto", "manual") == 0;
      if (manualMode) manualSince = millis();
      Serial.printf("[Gateway <- Cloud] Mode = %s\n", manualMode ? "MANUAL" : "AUTO");
    }
    if (doc.containsKey("valve") || doc.containsKey("pump")) {
      if (!manualMode) { manualMode = true; manualValve = zoneA.valveState; manualPump = zoneB.pumpState; }
      manualSince = millis();
      if (doc.containsKey("valve")) manualValve = (doc["valve"] | 0) == 1;
      if (doc.containsKey("pump"))  manualPump = (doc["pump"] | 0) == 1;
      Serial.printf("[Gateway <- Cloud] Manual valve=%d pump=%d\n", manualValve, manualPump);
    }
    lastDecisionRun = 0;   // act on the new command immediately
  }
}

// --- Connectivity (non-blocking after boot) ---
void maintainWiFi() {
  if (WiFi.status() == WL_CONNECTED) return;
  if (millis() - lastWifiAttempt < 5000 && lastWifiAttempt != 0) return;
  lastWifiAttempt = millis();
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
}

void maintainMQTT() {
  if (WiFi.status() != WL_CONNECTED || mqttClient.connected()) return;
  if (millis() - lastMqttAttempt < 3000 && lastMqttAttempt != 0) return;
  lastMqttAttempt = millis();
  String clientId = "ESP32-Agri-Gateway-" + String((uint32_t)esp_random(), HEX);
  const char *lwt = "{\"status\":\"offline\",\"node\":\"GATEWAY\"}";
  bool ok = (strlen(MQTT_USER) > 0)
      ? mqttClient.connect(clientId.c_str(), MQTT_USER, MQTT_PASS, TOPIC_GATEWAY_LWT, 1, true, lwt)
      : mqttClient.connect(clientId.c_str(), TOPIC_GATEWAY_LWT, 1, true, lwt);
  if (ok) {
    Serial.println("[Gateway] MQTT connected");
    mqttClient.subscribe(TOPIC_ZONE_A_TELEM);
    mqttClient.subscribe(TOPIC_ZONE_B_TELEM);
    mqttClient.subscribe(TOPIC_ZONE_A_STAT);
    mqttClient.subscribe(TOPIC_ZONE_B_STAT);
    mqttClient.subscribe(TOPIC_OVERRIDE);
    mqttClient.publish(TOPIC_GATEWAY_LWT, "{\"status\":\"online\",\"node\":\"GATEWAY\"}", true);
  } else {
    Serial.printf("[Gateway] MQTT failed rc=%d\n", mqttClient.state());
  }
}

// --- LCD (every string is padded/truncated to exactly 16 characters) ---
void lcdLine(int row, const char *text) {
  char line[17];
  snprintf(line, sizeof(line), "%-16.16s", text);
  lcd.setCursor(0, row);
  lcd.print(line);
}

void updateLCDDisplay() {
  unsigned long now = millis();
  if (now - lastDisplayCycle < 2500) return;
  lastDisplayCycle = now;
  char l1[24], l2[24];

  if (emergencyStop) { lcdLine(0, "!! E-STOP !!"); lcdLine(1, "SYSTEM HALTED"); return; }

  displayPage = (displayPage + 1) % 3;
  if (displayPage == 0) {
    snprintf(l1, sizeof(l1), "ZnA Moist:%4.1f%%", zoneA.soilMoisture);
    snprintf(l2, sizeof(l2), "T:%2.0fC Vlv:%s", isnan(zoneA.temp) ? 0.0 : zoneA.temp, zoneA.valveState ? "ON" : "OFF");
  } else if (displayPage == 1) {
    snprintf(l1, sizeof(l1), "Tank Lvl:%4.1f%%", zoneB.reservoirLevel);
    snprintf(l2, sizeof(l2), "Rain:%s Pmp:%s", zoneB.rainDetected ? "YES" : "NO", zoneB.pumpState ? "ON" : "OFF");
  } else {
    snprintf(l1, sizeof(l1), "EDGE GATEWAY HUB");
    snprintf(l2, sizeof(l2), "%s", statusText);
  }
  lcdLine(0, l1);
  lcdLine(1, l2);
}

// --- Heartbeat + diagnostics (nodes use this as their dead-man signal) ---
void publishGatewayTelemetry() {
  unsigned long now = millis();
  if (now - lastHeartbeat < HEARTBEAT_MS || !mqttClient.connected()) return;
  lastHeartbeat = now;

  StaticJsonDocument<384> doc;
  doc["gateway_id"] = "GATEWAY_CENTRAL";
  doc["emergency_stop"] = emergencyStop ? 1 : 0;
  doc["mode"] = manualMode ? "manual" : "auto";
  doc["zoneA_online"] = zoneAOnline() ? 1 : 0;
  doc["zoneB_online"] = zoneBOnline() ? 1 : 0;
  doc["active_irrigation"] = (zoneA.valveState && zoneB.pumpState) ? 1 : 0;
  doc["status"] = statusText;
  doc["note"] = noteText;
  doc["uptime_sec"] = (int)(now / 1000);
  char buffer[384];
  serializeJson(doc, buffer);
  mqttClient.publish(TOPIC_GATEWAY_STAT, buffer);
}

void handleEmergencyButton() {
  int reading = digitalRead(BTN_EMERG);
  if (reading != lastButtonReading) lastDebounceTime = millis();
  if ((millis() - lastDebounceTime) > 50 && reading != buttonState) {
    buttonState = reading;
    if (buttonState == LOW) {
      emergencyStop = !emergencyStop;
      lastDecisionRun = 0;
      Serial.printf("[Gateway] Emergency button: stop = %s\n", emergencyStop ? "ACTIVE" : "CLEARED");
    }
  }
  lastButtonReading = reading;
}

void startWatchdog() {
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  esp_task_wdt_config_t cfg = {WDT_TIMEOUT_S * 1000, 0, true};
  if (esp_task_wdt_reconfigure(&cfg) != ESP_OK) esp_task_wdt_init(&cfg);
#else
  esp_task_wdt_init(WDT_TIMEOUT_S, true);
#endif
  esp_task_wdt_add(NULL);
}

void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("\n=============================================");
  Serial.println("  Smart Agriculture - Node 3 (Edge Gateway)  ");
  Serial.println("=============================================");

  pinMode(LED_GREEN, OUTPUT); pinMode(LED_YELLOW, OUTPUT); pinMode(LED_RED, OUTPUT);
  pinMode(BTN_EMERG, INPUT_PULLUP);
  setStatusLEDs(false, false, true);                 // red while booting

  lcd.init();
  lcd.backlight();
  lcdLine(0, "IoT Agri Gateway");
  lcdLine(1, "Connecting WiFi");

  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  while (WiFi.status() != WL_CONNECTED) { delay(300); Serial.print("."); }
  Serial.println("\n[Gateway] WiFi connected, IP: " + WiFi.localIP().toString());
  lcdLine(0, "WiFi Connected!");
  lcdLine(1, WiFi.localIP().toString().c_str());
  delay(1000);

  mqttClient.setServer(MQTT_BROKER, MQTT_PORT);
  mqttClient.setCallback(mqttCallback);
  mqttClient.setBufferSize(768);
  startWatchdog();
}

void loop() {
  esp_task_wdt_reset();
  maintainWiFi();
  maintainMQTT();
  mqttClient.loop();
  handleEmergencyButton();
  executeEdgeDecisions();
  updateLCDDisplay();
  publishGatewayTelemetry();
}
